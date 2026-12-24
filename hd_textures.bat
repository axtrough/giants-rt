@echo off
rem Makes HD textures and material maps from your own disc. Close it whenever you like; opened again it goes on where it was.
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0tools\hd_textures.ps1" %*
pause
