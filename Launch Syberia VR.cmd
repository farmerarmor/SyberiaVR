@echo off
setlocal EnableExtensions DisableDelayedExpansion
set "syberiaModDir=%~dp0"
set "syberiaGame=%~1"
if not defined syberiaGame set /p "syberiaGame=Path to SyberiaHD.exe: "
if not defined syberiaGame exit /b 2
setlocal EnableDelayedExpansion
set "syberiaGame=!syberiaGame:"=!"
if exist "!syberiaGame!\SyberiaHD.exe" set "syberiaGame=!syberiaGame!\SyberiaHD.exe"
set "CHEEKY_OPENXR_LAYER_DISABLE=1"
"!syberiaModDir!SyberiaVRLauncher.exe" "!syberiaGame!" "!syberiaModDir!SyberiaVR.dll" --shader-filter "!syberiaModDir!SyberiaShaderHunter.dll"
set "syberiaResult=!errorlevel!"
if not "!syberiaResult!"=="0" pause
exit /b !syberiaResult!
