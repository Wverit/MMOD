@echo off
rem Builds MMOD and runs the tests.  Usage:  scripts\build.cmd [debug|release]
setlocal
set "PRESET=%~1"
if "%PRESET%"=="" set "PRESET=debug"

set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
for /f "usebackq tokens=*" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSDIR=%%i"
if not defined VSDIR (
    echo Visual Studio with the C++ tools was not found.
    exit /b 1
)
rem vcvars64.bat looks for vswhere.exe on PATH, so put the installer folder there first.
set "PATH=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer;%PATH%"
call "%VSDIR%\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1

cd /d "%~dp0.."
cmake --preset %PRESET% || exit /b 1
cmake --build --preset %PRESET% || exit /b 1
ctest --preset %PRESET% || exit /b 1

echo.
echo Built: build\%PRESET%\bin\MMOD.exe
