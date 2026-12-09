@echo off
rem Simple Camera (ViceHook) - build SimpleCamera.asi (a ViceHook plugin) with MSVC.
rem   build.bat            build into build\SimpleCamera.asi
rem   build.bat deploy     build, then copy into the Larp mods folder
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
if not exist build\ViceHook.lib (
  lib /nologo /def:"%SDK%\ViceHook.def" /machine:x64 /out:build\ViceHook.lib >nul || exit /b 1
)

cl /nologo /std:c++17 /O2 /EHsc /MT /LD /utf-8 /W3 /D_CRT_SECURE_NO_WARNINGS /DNOMINMAX ^
   /I"%SDK%\inc" /Isrc /Fobuild\ src\*.cpp ^
   /link /LIBPATH:build ViceHook.lib user32.lib psapi.lib /IMPLIB:build\SimpleCamera.lib /OUT:build\SimpleCamera.asi
if errorlevel 1 exit /b 1
echo Built build\SimpleCamera.asi

if /i "%~1"=="deploy" (
  copy /y build\SimpleCamera.asi "%LARP_MODS%\SimpleCamera.asi" >nul || exit /b 1
  echo Deployed to %LARP_MODS%\SimpleCamera.asi
)
exit /b 0
