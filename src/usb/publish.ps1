# Build the optional x64 USB directory only; never install or attach during packaging.
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$HostDirectory,
    # Explicit trusted build input, never resolve a user-controlled adb via PATH in an elevated GUI.
    [Parameter(Mandatory)][string]$AdbDirectory,
    [string]$Guest = "$PSScriptRoot\..\..\android\tools\usbip",
    [string]$Output = "$PSScriptRoot\..\..\bin\USB",
    [switch]$AllowUnsigned
)
$ErrorActionPreference = 'Stop'
$Exporter = (Get-Item -LiteralPath (Join-Path $HostDirectory 'WsaUsbHost.exe')).FullName
$ExporterLicense = (Get-Item -LiteralPath (Join-Path $HostDirectory 'WsaUsbHost-COPYING.md')).FullName
if (!$AllowUnsigned -and (Get-AuthenticodeSignature -LiteralPath $Exporter).Status -ne 'Valid') {
    throw 'Sign the restricted exporter before embedding its identity.'
}
$build = Join-Path $PSScriptRoot ('..\..\obj\bundle-' + [guid]::NewGuid().ToString('N'))
$stage = Join-Path $build 'publish'
New-Item -ItemType Directory -Path $stage -Force | Out-Null
$parts = [ordered]@{
    'WsaUsbHost.exe' = $Exporter
    'usbip-core.ko' = Join-Path $Guest 'modules\usbip-core.ko'
    'vhci-hcd.ko' = Join-Path $Guest 'modules\vhci-hcd.ko'
    'attach' = Join-Path $Guest 'attach'
    'adb.exe' = Join-Path $AdbDirectory 'adb.exe'
    'AdbWinApi.dll' = Join-Path $AdbDirectory 'AdbWinApi.dll'
    'AdbWinUsbApi.dll' = Join-Path $AdbDirectory 'AdbWinUsbApi.dll'
}
$manifest = Join-Path $build 'payload.txt'
$parts.GetEnumerator() | ForEach-Object {
    $file = Join-Path $stage $_.Key
    Copy-Item -LiteralPath $_.Value -Destination $file
    (Get-FileHash -LiteralPath $file -Algorithm SHA256).Hash
} | Set-Content -LiteralPath $manifest -Encoding ascii
dotnet publish "$PSScriptRoot\WsaUsb.csproj" -c Release -r win-x64 --self-contained true -o $stage `
    -p:PublishAot=true "-p:UsbPayload=$manifest"
if ($LASTEXITCODE) { throw 'WsaUsb publish failed' }
New-Item -ItemType Directory -Path $Output -Force | Out-Null
Copy-Item -LiteralPath $ExporterLicense -Destination (Join-Path $Output 'WsaUsbHost-COPYING.md') -Force
foreach ($name in @($parts.Keys) + 'WsaUsb.dll') {
    Copy-Item -LiteralPath (Join-Path $stage $name) -Destination (Join-Path $Output $name) -Force
}
Write-Host "Built $Output. Sign WsaUsb.dll before release packaging."
