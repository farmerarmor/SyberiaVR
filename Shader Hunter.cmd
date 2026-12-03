@echo off
setlocal
"%~dp0SyberiaShaderHunterLauncher.exe" --reload-controls
if errorlevel 1 pause
