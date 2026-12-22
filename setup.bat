@echo off
rem Gets everything ready and builds the game. Drop your disc (an .iso or its folder) on this file, or run it and be asked.
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0tools\setup.ps1" %*
pause
