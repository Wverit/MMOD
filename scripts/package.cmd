@echo off
rem Makes a release zip: builds the release preset, runs every test, then packages MMOD with
rem CPack (see cmake\package.cmake).  Output: build\release\package\MMOD-<version>-win64.zip
setlocal
call "%~dp0build.cmd" release || exit /b 1

set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
for /f "usebackq tokens=*" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSDIR=%%i"
set "PATH=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer;%PATH%"
call "%VSDIR%\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1

cd /d "%~dp0..\build\release" || exit /b 1
cpack -G ZIP || exit /b 1
echo.
dir /b package\*.zip
