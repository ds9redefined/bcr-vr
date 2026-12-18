# Builds the release zip: dist\bcr-vr-<version>.zip
#   powershell -ExecutionPolicy Bypass -File package\make_release.ps1 -Version 1.0.0
param([Parameter(Mandatory = $true)] [string]$Version)
$ErrorActionPreference = "Stop"
$root = Split-Path -Parent (Split-Path -Parent $MyInvocation.MyCommand.Path)
$name = "bcr-vr-$Version"
$out = Join-Path $root "dist\$name"
$dll = Join-Path $root "build\Release\d3d9.dll"
if (-not (Test-Path $dll)) { throw "Build first: cmake --build build --config Release" }
$openxrLicense = Join-Path $root "build\_deps\openxr-src\LICENSE"

if (Test-Path $out) { Remove-Item $out -Recurse -Force }
New-Item -ItemType Directory -Force (Join-Path $out "files"), (Join-Path $out "licenses") | Out-Null
Copy-Item $dll (Join-Path $out "files")
Copy-Item (Join-Path $root "lua\bcrvr.lua"), (Join-Path $root "bcrvr.ini"), (Join-Path $root "steamvr\bcrvr.vrmanifest") (Join-Path $out "files")
Copy-Item (Join-Path $root "package\install.bat"), (Join-Path $root "package\uninstall.bat"), (Join-Path $root "package\bcrvr_setup.ps1") $out
Copy-Item (Join-Path $root "README.md"), (Join-Path $root "LICENSE"), (Join-Path $root "THIRD_PARTY_NOTICES.md") $out
Copy-Item $openxrLicense (Join-Path $out "licenses\OpenXR-SDK-LICENSE.txt")

$zip = Join-Path $root "dist\$name.zip"
if (Test-Path $zip) { Remove-Item $zip -Force }
Compress-Archive -Path $out -DestinationPath $zip
Write-Host "Created $zip"
