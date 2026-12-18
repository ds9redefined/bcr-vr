# Bionic Commando Rearmed VR - install / uninstall.
# Run through install.bat or uninstall.bat (this folder can be anywhere).
#   install:   finds the game in your Steam libraries, copies the mod files next
#              to bcr.exe and registers the game with SteamVR (name + poster art)
#   uninstall: removes them again and undoes the SteamVR registration
param(
    [ValidateSet("install", "uninstall")] [string]$Mode = "install",
    [string]$GameDir = ""
)
$ErrorActionPreference = "Stop"
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$modFiles = @("d3d9.dll", "bcrvr.lua", "bcrvr.ini", "bcrvr.vrmanifest")
$manifestName = "bcrvr.vrmanifest"

function Find-Game {
    $steam = (Get-ItemProperty "HKCU:\Software\Valve\Steam" -ErrorAction SilentlyContinue).SteamPath
    if (-not $steam) { return $null }
    $libs = @($steam)
    $vdf = Join-Path $steam "steamapps\libraryfolders.vdf"
    if (Test-Path $vdf) {
        foreach ($m in [regex]::Matches((Get-Content -Raw $vdf), '"path"\s+"([^"]+)"')) {
            $libs += $m.Groups[1].Value -replace '\\\\', '\'
        }
    }
    foreach ($lib in ($libs | Select-Object -Unique)) {
        $dir = Join-Path $lib "steamapps\common\Bionic Commando Rearmed"
        if (Test-Path (Join-Path $dir "bcr.exe")) { return (Resolve-Path $dir).Path }
    }
    return $null
}

function Get-SteamVR {
    $vrpath = Join-Path $env:LOCALAPPDATA "openvr\openvrpaths.vrpath"
    if (-not (Test-Path $vrpath)) { return $null }
    $j = Get-Content -Raw $vrpath | ConvertFrom-Json
    $config = @($j.config)[0]
    $runtime = @($j.runtime)[0]
    return @{ Config = $config; Vrcmd = (Join-Path $runtime "bin\win64\vrcmd.exe") }
}

function SteamVR-Running { return [bool](Get-Process vrserver -ErrorAction SilentlyContinue) }

# SteamVR keeps the list of app manifests in <config>\appconfig.json. While it
# runs, it must be told through vrcmd (it rewrites the file); when it is closed
# the file can be edited directly.
function Set-ManifestRegistered([string]$manifest, [bool]$register) {
    $vr = Get-SteamVR
    if (-not $vr) { Write-Host "SteamVR not found: skipped the SteamVR registration."; return }
    $appconfig = Join-Path $vr.Config "appconfig.json"
    if ($register -and (SteamVR-Running) -and (Test-Path $vr.Vrcmd)) {
        & $vr.Vrcmd --appmanifest $manifest | Out-Null
        Write-Host "Registered with SteamVR (name and poster art)."
        return
    }
    if (SteamVR-Running) {
        Write-Host "Close SteamVR and run this again to undo the SteamVR registration."
        return
    }
    $paths = @()
    if (Test-Path $appconfig) {
        $j = Get-Content -Raw $appconfig | ConvertFrom-Json
        if ($j.manifest_paths) { $paths = @($j.manifest_paths) }
    }
    $paths = @($paths | Where-Object { $_ -and ($_ -ne $manifest) })
    if ($register) { $paths += $manifest }
    $items = ($paths | ForEach-Object { '"' + ($_ -replace '\\', '\\') + '"' }) -join ", "
    Set-Content -Path $appconfig -Value "{`r`n   `"manifest_paths`" : [ $items ]`r`n}`r`n" -Encoding ASCII
    if ($register) { Write-Host "Registered with SteamVR (name and poster art)." }
    else { Write-Host "SteamVR registration removed." }
}

if (-not $GameDir) { $GameDir = Find-Game }
if (-not $GameDir -or -not (Test-Path (Join-Path $GameDir "bcr.exe"))) {
    Write-Host "Bionic Commando Rearmed was not found in your Steam libraries."
    $GameDir = Read-Host "Paste the game folder (the one with bcr.exe)"
    $GameDir = $GameDir.Trim('"', ' ')
    if (-not (Test-Path (Join-Path $GameDir "bcr.exe"))) { throw "bcr.exe not found in '$GameDir'." }
}
Write-Host "Game folder: $GameDir"
$manifest = Join-Path $GameDir $manifestName

if ($Mode -eq "install") {
    $src = Join-Path $here "files"
    foreach ($f in $modFiles) {
        if (-not (Test-Path (Join-Path $src $f))) { throw "Missing $f in '$src'. Extract the whole zip first." }
    }
    $dll = Join-Path $GameDir "d3d9.dll"
    $ours = Test-Path (Join-Path $GameDir "bcrvr.lua")
    if ((Test-Path $dll) -and -not $ours) {
        Copy-Item $dll "$dll.bcrvr-backup" -Force
        Write-Host "Another d3d9.dll was there: saved as d3d9.dll.bcrvr-backup."
    }
    foreach ($f in $modFiles) {
        $dest = Join-Path $GameDir $f
        if ($f -eq "bcrvr.ini" -and (Test-Path $dest)) {
            Copy-Item (Join-Path $src $f) (Join-Path $GameDir "bcrvr.ini.new") -Force
            Write-Host "Kept your bcrvr.ini (the new default is bcrvr.ini.new)."
            continue
        }
        Copy-Item (Join-Path $src $f) $dest -Force
        Write-Host "Copied $f"
    }
    Set-ManifestRegistered $manifest $true
    Write-Host ""
    Write-Host "Done. Start SteamVR, then start the game from Steam."
}
else {
    Set-ManifestRegistered $manifest $false
    foreach ($f in $modFiles + @("bcrvr.ini.new")) {
        $p = Join-Path $GameDir $f
        if (Test-Path $p) { Remove-Item $p -Force; Write-Host "Removed $f" }
    }
    $backup = Join-Path $GameDir "d3d9.dll.bcrvr-backup"
    if (Test-Path $backup) { Move-Item $backup (Join-Path $GameDir "d3d9.dll") -Force; Write-Host "Restored the previous d3d9.dll." }
    Write-Host ""
    Write-Host "Done. The mod is removed (bcrvr.log files are left in the game folder)."
}
