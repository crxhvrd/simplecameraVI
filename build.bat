@echo off
rem Simple Camera - build SimpleCamera.asi with MSVC, for ViceHook or VISE.
rem   build.bat            ViceHook plugin: build\SimpleCamera.asi (goes in ViceHook's mods folder)
rem   build.bat deploy     the same, then copy into %%LARP_MODS%%
rem   build.bat vise       VISE plugin: build\vise\SimpleCamera.asi (goes in VISE's plugins folder)
rem   build.bat addon      ReShade add-on: build\SimpleCamera.addon64 (goes next to ReShade; hides the game's HUD)
setlocal EnableExtensions
cd /d "%~dp0"

set "SDK=%~dp0external\vicehook"
if "%LARP_MODS%"=="" set "LARP_MODS=C:\Games\VILaunch\Larp\mods"

where cl >nul 2>&1
if not errorlevel 1 goto have_cl
set "VCVARS="
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" goto no_vswhere
setlocal EnableDelayedExpansion
for /f "usebackq delims=" %%I in (`""!VSWHERE!" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath"`) do if exist "%%I\VC\Auxiliary\Build\vcvars64.bat" set "VCVARS=%%I\VC\Auxiliary\Build\vcvars64.bat"
endlocal & set "VCVARS=%VCVARS%"
:no_vswhere
if not defined VCVARS (
  echo Visual Studio C++ compiler not found.
  exit /b 1
)
call "%VCVARS%" >nul
:have_cl

if not exist build mkdir build
if /i "%~1"=="vise" goto build_vise
if /i "%~1"=="addon" goto build_addon
if not exist build\ViceHook.lib (
  lib /nologo /def:"%SDK%\ViceHook.def" /machine:x64 /out:build\ViceHook.lib >nul || exit /b 1
)

cl /nologo /std:c++17 /O2 /EHsc /MT /LD /utf-8 /W3 /D_CRT_SECURE_NO_WARNINGS /DNOMINMAX ^
   /I"%SDK%\inc" /Iexternal\reshade /Iexternal\imgui /Isrc /Fobuild\ src\*.cpp ^
   /link /LIBPATH:build ViceHook.lib user32.lib psapi.lib /IMPLIB:build\SimpleCamera.lib /OUT:build\SimpleCamera.asi
if errorlevel 1 exit /b 1
echo Built build\SimpleCamera.asi

if /i "%~1"=="deploy" (
  copy /y build\SimpleCamera.asi "%LARP_MODS%\SimpleCamera.asi" >nul || exit /b 1
  echo Deployed to %LARP_MODS%\SimpleCamera.asi
)
exit /b 0

:build_vise
rem Same sources; src\vise provides the ViceHook functions on VISE's C ABI.
if not exist build\vise mkdir build\vise
cl /nologo /std:c++17 /O2 /EHsc /MT /LD /utf-8 /W3 /D_CRT_SECURE_NO_WARNINGS /DNOMINMAX /DSC_HOST_VISE ^
   /I"%SDK%\inc" /I"%~dp0external\vise\include" /Iexternal\reshade /Iexternal\imgui /Isrc /Isrc\vise /Fobuild\vise\ src\*.cpp src\vise\*.cpp ^
   /link user32.lib gdi32.lib psapi.lib ole32.lib /IMPLIB:build\vise\SimpleCamera.lib /OUT:build\vise\SimpleCamera.asi
if errorlevel 1 exit /b 1
echo Built build\vise\SimpleCamera.asi
exit /b 0

:build_addon
if not exist build\addon mkdir build\addon
cl /nologo /std:c++17 /O2 /EHsc /MT /LD /utf-8 /W3 /D_CRT_SECURE_NO_WARNINGS /DNOMINMAX ^
   /Iexternal\reshade /Iexternal\imgui /Fobuild\addon\ addon\hud_addon.cpp ^
   /link /IMPLIB:build\addon\SimpleCamera_addon.lib /OUT:build\SimpleCamera.addon64
if errorlevel 1 exit /b 1
echo Built build\SimpleCamera.addon64
exit /b 0
