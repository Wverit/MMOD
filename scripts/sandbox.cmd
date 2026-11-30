@echo off
rem Tries a release zip on a clean Windows: opens Windows Sandbox (a throwaway Windows with nothing
rem installed, wiped when closed) with the zip unpacked on its desktop.
rem   scripts\sandbox.cmd                 the newest zip in build\release\package
rem   scripts\sandbox.cmd path\to\MMOD-x.y.z-win64.zip
rem Needs Windows 10/11 Pro or Enterprise with "Windows Sandbox" turned on (Windows Features).
setlocal
if not exist "%windir%\System32\WindowsSandbox.exe" (
    echo Windows Sandbox isn't turned on. Turn it on in "Turn Windows features on or off", then restart.
    exit /b 1
)
set "ZIP=%~f1"
if "%ZIP%"=="" for /f "delims=" %%z in ('dir /b /o:d "%~dp0..\build\release\package\MMOD-*-win64.zip" 2^>nul') do set "ZIP=%~dp0..\build\release\package\%%z"
if not exist "%ZIP%" (
    echo No release zip found: run scripts\package.cmd first, or give the zip's path.
    exit /b 1
)
for %%z in ("%ZIP%") do (
    set "FOLDER=%%~dpz"
    set "NAME=%%~nxz"
)
set "FOLDER=%FOLDER:~0,-1%"
set "WSB=%TEMP%\mmod-sandbox.wsb"
rem The zip's folder is shared read-only; at logon the zip is unpacked to the sandbox's desktop.
(
    echo ^<Configuration^>
    echo   ^<MappedFolders^>
    echo     ^<MappedFolder^>
    echo       ^<HostFolder^>%FOLDER%^</HostFolder^>
    echo       ^<SandboxFolder^>C:\Release^</SandboxFolder^>
    echo       ^<ReadOnly^>true^</ReadOnly^>
    echo     ^</MappedFolder^>
    echo   ^</MappedFolders^>
    echo   ^<Networking^>Disable^</Networking^>
    echo   ^<LogonCommand^>
    echo     ^<Command^>powershell -NoProfile -ExecutionPolicy Bypass -Command "Expand-Archive -LiteralPath 'C:\Release\%NAME%' -DestinationPath ([Environment]::GetFolderPath('Desktop')); explorer.exe ([Environment]::GetFolderPath('Desktop'))"^</Command^>
    echo   ^</LogonCommand^>
    echo ^</Configuration^>
) > "%WSB%"
echo Opening Windows Sandbox with %NAME% ...
start "" "%WSB%"
