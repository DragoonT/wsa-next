# SPDX-License-Identifier: GPL-3.0-only
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$SourceRepo,
    [Parameter(Mandatory)][string]$OutputDirectory,
    [switch]$Test
)
$ErrorActionPreference = 'Stop'
$commit = 'aa3db8b82c4cb5071fd31bc54211606c70886912' # dorssel/usbipd-win v5.3.0
$repo = (Resolve-Path -LiteralPath $SourceRepo).Path
$out = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($OutputDirectory)
$stage = Join-Path $PSScriptRoot ('..\..\obj\usb-build\export-' + [guid]::NewGuid().ToString('N'))
$stage = [IO.Directory]::CreateDirectory($stage).FullName
$archive = Join-Path $stage 'upstream.zip'
$source = Join-Path $stage 'src'
# Never compile the caller's working tree or run upstream build targets.
git --no-replace-objects -C $repo archive --format=zip -o $archive $commit -- COPYING.md Usbipd/NativeMethods.txt 'Usbipd/*.cs' 'Usbipd.Automation/*.cs'
if ($LASTEXITCODE) { throw "Cannot read usbipd-win $commit" }
Expand-Archive -LiteralPath $archive -DestinationPath $source
$project = Join-Path $PSScriptRoot 'WsaUsbHost.csproj'
if ($Test) {
    $testOut = Join-Path $stage 'tests'
    dotnet build $project -c Debug -o $testOut "-p:UsbIpSource=$source" -p:OfflineTests=true -p:PublishAot=false
    if ($LASTEXITCODE) { throw 'Exporter test build failed.' }
    dotnet (Join-Path $testOut 'WsaUsbHost.dll')
    if ($LASTEXITCODE) { throw 'Exporter tests failed.' }
}
$publish = Join-Path $stage 'publish'
dotnet publish $project -r win-x64 -c Release -o $publish "-p:UsbIpSource=$source"
if ($LASTEXITCODE) { throw 'Exporter publish failed.' }
[void][IO.Directory]::CreateDirectory($out)
Copy-Item -LiteralPath (Join-Path $publish 'WsaUsbHost.exe') -Destination $out
Copy-Item -LiteralPath (Join-Path $source 'COPYING.md') -Destination (Join-Path $out 'WsaUsbHost-COPYING.md')
