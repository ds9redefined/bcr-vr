@echo off
rem Removes Bionic Commando Rearmed VR from the game folder and undoes the
rem SteamVR registration (close SteamVR first).
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0bcrvr_setup.ps1" -Mode uninstall %*
pause
