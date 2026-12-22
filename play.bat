@echo off
rem Starts the game that setup.bat built.
cd /d "%~dp0"
if not exist "out\build\win-amd64-release\giantsrecompiled.exe" (
  echo Not built yet: run setup.bat first.
  pause
  exit /b 1
)
start "" "out\build\win-amd64-release\giantsrecompiled.exe" %*
