# WSA-Next © 2026 Marek Wesołowski - wesmar
#Requires -Version 7.0
# Builds WSA-Next.vcxproj - GUI and command line in one executable, C++23 - and WsaApkThumb.vcxproj -
# Explorer's thumbnails of Android app files - for x64 (bin\), or for Windows on ARM with
# -Platform ARM64 (bin\arm64\). Releases are x64 unless ARM64 is asked for.
#
# Nothing is hard-coded: the toolchain is chosen by evidence on this machine.
#   * Visual Studio: every instance vswhere reports (-all -products *: SQL Server Management Studio is
#     listed too, so products without the C++ tools are skipped) plus a scan of "Microsoft Visual Studio";
#     usable = MSBuild.exe + the platform toolset named in the project for the target platform + an MSVC
#     with bin\Host<arch>\<target>\cl.exe.
#   * MSVC and Windows SDK: the newest version (sorted as [version]) whose files are really there -
#     cl.exe, and for the SDK <arch>\rc.exe, um\Windows.h and um\<target>\kernel32.lib.
#   * Host: on ARM64 Windows the ARM64-hosted tools (MSBuild\Current\Bin\arm64, bin\Hostarm64\<target>,
#     SDK bin\<version>\arm64) come first, the x64-hosted ones under emulation second.
# Afterwards build-receipt.json next to the executable records toolchain, input hashes and output hashes.
[CmdletBinding()]
param(
    [ValidateSet('Release', 'Debug')][string]$Configuration = 'Release',
    [ValidateSet('x64', 'ARM64')][string]$Platform = 'x64',
    [switch]$Rebuild,
    [switch]$Clean
)
$ErrorActionPreference = 'Stop'

$project = Join-Path $PSScriptRoot 'WSA-Next.vcxproj'
$projects = @($project, (Join-Path $PSScriptRoot 'WsaApkThumb.vcxproj'))
$target = $Platform.ToLowerInvariant()  # x64, arm64: MSVC bin\Host*\<target>, SDK Lib\um\<target>
$bin = if ($Platform -eq 'ARM64') { Join-Path $PSScriptRoot 'bin\arm64' } else { Join-Path $PSScriptRoot 'bin' }
$obj = Join-Path $PSScriptRoot "obj\$Platform"

if ($Clean) {
    Remove-Item -LiteralPath $obj -Recurse -Force -ErrorAction SilentlyContinue
    Remove-Item -Path (Join-Path $bin 'WSA-Next*'), (Join-Path $bin 'WsaApkThumb*'), (Join-Path $bin 'build-receipt.json') -Force -ErrorAction SilentlyContinue
    Remove-Item -LiteralPath (Join-Path $bin 'language') -Recurse -Force -ErrorAction SilentlyContinue
    Write-Host "Cleaned obj\$Platform\ and the build output in $([IO.Path]::GetRelativePath($PSScriptRoot, $bin))\." -ForegroundColor Green
    return
}

function Get-Inputs {
    $paths = @(Get-ChildItem -LiteralPath (Join-Path $PSScriptRoot 'src'), (Join-Path $PSScriptRoot 'third_party') -Recurse -File | Select-Object -ExpandProperty FullName)
    $paths += @($projects) + @($projects | ForEach-Object { "$_.filters" } | Where-Object { Test-Path -LiteralPath $_ }) + $PSCommandPath
    # The NFC controller supplies both the Windows bridge and Android's idle HAL.
    $nfc = Join-Path $PSScriptRoot 'android/device/wsa/wsa_x86_64/nfc'
    $paths += (Join-Path $nfc 'NciController.cpp'), (Join-Path $nfc 'NciController.h')
    @($paths | Sort-Object | ForEach-Object {
        [pscustomobject]@{ path = [IO.Path]::GetRelativePath($PSScriptRoot, $_); sha256 = (Get-FileHash -LiteralPath $_).Hash }
    })
}

# --- Toolchain --------------------------------------------------------------------
$toolset = ([xml](Get-Content -LiteralPath $project)).Project.PropertyGroup.PlatformToolset | Where-Object { $_ } | Select-Object -First 1
$programFilesX86 = [Environment]::GetEnvironmentVariable('ProgramFiles(x86)')
$candidates = @()
$vswhere = Join-Path $programFilesX86 'Microsoft Visual Studio\Installer\vswhere.exe'
if (Test-Path -LiteralPath $vswhere) {
    $candidates += & $vswhere -all -products '*' -prerelease -format value -property installationPath
}
foreach ($base in $env:ProgramFiles, $programFilesX86) {
    $vsBase = Join-Path $base 'Microsoft Visual Studio'
    if (Test-Path -LiteralPath $vsBase) {
        $candidates += Get-ChildItem -LiteralPath $vsBase -Directory |
            ForEach-Object { Get-ChildItem -LiteralPath $_.FullName -Directory } | Select-Object -ExpandProperty FullName
    }
}
# The machine's architecture comes from the registry: a process under x64 emulation sees AMD64.
$hostArm64 = (Get-ItemProperty -LiteralPath 'HKLM:\SYSTEM\CurrentControlSet\Control\Session Manager\Environment').PROCESSOR_ARCHITECTURE -eq 'ARM64'
$hosts = @(if ($hostArm64) { 'arm64', 'x64' } else { 'x64' })
$found = foreach ($vs in ($candidates | Where-Object { $_ } | Select-Object -Unique)) {
    $hasToolset = Get-ChildItem -LiteralPath (Join-Path $vs 'MSBuild\Microsoft\VC') -Directory -ErrorAction SilentlyContinue |
        Where-Object { Test-Path -LiteralPath (Join-Path $_.FullName "Platforms\$Platform\PlatformToolsets\$toolset") }
    if (-not $hasToolset) { continue }
    for ($rank = 0; $rank -lt $hosts.Count; $rank++) {
        $arch = $hosts[$rank]
        $msbuild = Join-Path $vs "MSBuild\Current\Bin\$(if ($arch -eq 'x64') { 'amd64' } else { $arch })\MSBuild.exe"
        if (-not (Test-Path -LiteralPath $msbuild)) { continue }
        Get-ChildItem -LiteralPath (Join-Path $vs 'VC\Tools\MSVC') -Directory -ErrorAction SilentlyContinue |
            Where-Object { $_.Name -as [version] -and (Test-Path -LiteralPath (Join-Path $_.FullName "bin\Host$arch\$target\cl.exe")) } |
            ForEach-Object { [pscustomobject]@{ msbuild = $msbuild; msvc = $_.Name; vs = $vs; host = $arch; rank = $rank } }
    }
}
# The newest MSVC; of one version, the tools native to this machine.
$toolchain = $found | Sort-Object @{ Expression = { [version]$_.msvc }; Descending = $true }, @{ Expression = 'rank'; Ascending = $true } |
    Select-Object -First 1
if (-not $toolchain) { throw "No Visual Studio with MSBuild, the $toolset toolset and a C++ compiler for $Platform ($($hosts -join ' or ') host) was found." }

$kits = Join-Path $programFilesX86 'Windows Kits\10'
$sdk = Get-ChildItem -LiteralPath (Join-Path $kits 'bin') -Directory -ErrorAction SilentlyContinue |
    Where-Object { $_.Name -as [version] -and
        (Test-Path -LiteralPath (Join-Path $_.FullName "$($toolchain.host)\rc.exe")) -and
        (Test-Path -LiteralPath (Join-Path $kits "Include\$($_.Name)\um\Windows.h")) -and
        (Test-Path -LiteralPath (Join-Path $kits "Lib\$($_.Name)\um\$target\kernel32.lib")) } |
    Sort-Object { [version]$_.Name } -Descending | Select-Object -First 1
if (-not $sdk) { throw "No complete Windows SDK ($($toolchain.host) rc.exe, headers and $target libraries) was found." }
Write-Host "MSVC $($toolchain.msvc)  |  Windows SDK $($sdk.Name)  |  toolset $toolset  |  $Configuration $Platform  |  $($toolchain.host) tools" -ForegroundColor Cyan

# --- Build ------------------------------------------------------------------------
$inputs = Get-Inputs
foreach ($p in $projects) {
    $arguments = @(
        $p, "/p:Configuration=$Configuration", "/p:Platform=$Platform", "/p:PlatformToolset=$toolset",
        "/p:VCToolsVersion=$($toolchain.msvc)", "/p:WindowsTargetPlatformVersion=$($sdk.Name)",
        "/p:PreferredToolArchitecture=$($toolchain.host)",
        "/t:$(if ($Rebuild) { 'Rebuild' } else { 'Build' })", '/m', '/nologo', '/v:minimal', '/clp:Summary'
    )
    & $toolchain.msbuild @arguments
    if ($LASTEXITCODE) { throw "Build of $(Split-Path -Leaf $p) failed ($LASTEXITCODE)." }
}
if ((ConvertTo-Json $inputs -Compress) -ne (ConvertTo-Json (Get-Inputs) -Compress)) {
    throw 'Sources changed while compiling - build again.'
}

# --- Result -----------------------------------------------------------------------
$names = if ($Configuration -eq 'Debug') { 'WSA-Next_debug.exe', 'WsaApkThumb_debug.dll' } else { 'WSA-Next.exe', 'WsaApkThumb.dll' }
$outputs = @($names | ForEach-Object { Get-Item -LiteralPath (Join-Path $bin $_) }) + @(Get-ChildItem -LiteralPath (Join-Path $bin 'language') -Filter *.lng -ErrorAction SilentlyContinue)
$outputs = @($outputs | ForEach-Object {
    [pscustomobject]@{ path = [IO.Path]::GetRelativePath($bin, $_.FullName); length = $_.Length; sha256 = (Get-FileHash -LiteralPath $_.FullName).Hash }
})
[pscustomobject]@{
    configuration = $Configuration; platform = $Platform; msvc = $toolchain.msvc; sdk = $sdk.Name; toolset = $toolset; toolHost = $toolchain.host
    visualStudio = $toolchain.vs; inputs = $inputs; outputs = $outputs
} | ConvertTo-Json -Depth 5 | Set-Content -LiteralPath (Join-Path $bin 'build-receipt.json') -Encoding utf8
$outputs | Format-Table -AutoSize
$hardening = if ($Platform -eq 'x64') { '/guard:cf, CET' } else { '/guard:cf' }
Write-Host "Build succeeded ($Platform, /W4 /WX /sdl $hardening, /Brepro). Receipt: $([IO.Path]::GetRelativePath($PSScriptRoot, $bin))\build-receipt.json" -ForegroundColor Green
