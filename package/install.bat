@echo off
rem Installs Bionic Commando Rearmed VR into the game folder (found through Steam)
rem and registers it with SteamVR. Run it from the extracted zip, from anywhere.
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0bcrvr_setup.ps1" -Mode install %*
pause
