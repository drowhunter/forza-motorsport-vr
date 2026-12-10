@echo off
rem Shared GRID Legends / GRID (2019) install / uninstall.
rem Called by the game's setup entry point with legends or grid2019, then /detect.
rem Finds the Steam copy of the game, or asks for its folder, and copies the
rem mod (d3d12.dll, which must sit next to this file) into it. Run it again
rem once the mod is installed to uninstall or update.
rem
rem   GridLegendsVR-Setup.bat           interactive
rem   GridLegendsVR-Setup.bat /detect   only print the game folder it found

setlocal EnableExtensions EnableDelayedExpansion
set "PROFILE=%~1"
set "DETECT=%~2"
rem Windows' own tools by full path: a different "find" earlier in PATH (Git, Cygwin)
rem would otherwise be picked up.
set "GAME=GRID Legends"
set "MOD=GridLegendsVR"
set "FOLDER=GRID Legends"
set "EXE=GridLegends.exe"
set "SETUP=GridLegendsVR-Setup.bat"
if /i "%PROFILE%"=="grid2019" (
    set "GAME=GRID (2019)"
    set "MOD=Grid2019VR"
    set "FOLDER=GRID (2019)"
    set "EXE=Grid_dx12.exe"
    set "SETUP=Grid2019VR-Setup.bat"
) else if /i not "%PROFILE%"=="legends" (
    echo   Run GridLegendsVR-Setup.bat or Grid2019VR-Setup.bat instead.
    exit /b 1
)
title %MOD% - Setup

set "MARKER=gridvr12.installed"
set "ORIGINAL=d3d12.dll.gridvr-original"
rem Lists the PureDark AFW files this installer placed, so uninstall removes only those.
set "AFWMARKER=codiesvr-bundled.installed"
rem Marks the app-local plugin copy, which is separate from the bundled folder.
set "AFWROOTMARKER=codiesvr-bundled-root.installed"
set "CFGREL=My Games\%FOLDER%\hardwaresettings\hardware_settings_config.xml"

echo.
echo   %MOD%
echo   =============
echo.

rem --- the mod's DLL: next to this file, or in the build folder of a checkout
set "SRC=%~dp0d3d12.dll"
if not exist "!SRC!" set "SRC=%~dp0..\build\Release\legends\d3d12.dll"
if not exist "!SRC!" (
    echo   d3d12.dll is missing. It has to be in the same folder as this file.
    goto :fail
)

rem --- find the game
set "GAMEDIR="
rem GRIDVR_NO_STEAM=1 skips the search (for testing the manual path).
if not defined GRIDVR_NO_STEAM call :find_steam
if /i "%DETECT%"=="/detect" (
    if defined GAMEDIR (echo   Found: !GAMEDIR!) else (echo   Not found.)
    exit /b 0
)
if defined GAMEDIR (
    echo   Found !GAME! in:
    echo     !GAMEDIR!
    echo.
) else (
    call :ask_folder
)
if not defined GAMEDIR goto :fail

rem --- the game must not be running: its files are in use
"%SystemRoot%\System32\tasklist.exe" /fi "imagename eq %EXE%" 2>nul | "%SystemRoot%\System32\find.exe" /i "%EXE%" >nul
if not errorlevel 1 (
    echo   !GAME! is running. Close the game and run this again.
    goto :fail
)

rem --- the game's settings file (the mod adjusts it every time the game starts)
rem Ask Windows for Documents: it may be redirected to another drive or OneDrive.
setlocal DisableDelayedExpansion
set "DOCUMENTS="
for /f "usebackq delims=" %%D in (`%SystemRoot%\System32\WindowsPowerShell\v1.0\powershell.exe -NoProfile -NonInteractive -Command "[Environment]::GetFolderPath([Environment+SpecialFolder]::MyDocuments, [Environment+SpecialFolderOption]::DoNotVerify)"`) do set "DOCUMENTS=%%D"
set "CFG="
if defined DOCUMENTS set "CFG=%DOCUMENTS%\%CFGREL%"
setlocal EnableDelayedExpansion

if exist "!GAMEDIR!\%MARKER%" goto :already_installed
goto :install

rem ==========================================================================
:already_installed
echo   !MOD! is already installed in this folder.
echo.
"%SystemRoot%\System32\choice.exe" /c URC /n /m "  [U]ninstall, [R]einstall / update, or [C]ancel? "
if errorlevel 3 goto :cancelled
if errorlevel 2 goto :install
goto :uninstall

rem ==========================================================================
:install
if defined CFG if exist "!CFG!" goto :install_files
echo   The game's settings file does not exist yet:
if defined CFG (echo     !CFG!) else (echo     Could not resolve the Windows Documents folder.)
echo.
echo   !GAME! creates it the first time it runs, and the mod needs it:
echo   on every start it switches off vsync and the frame-rate cap and sets a
echo   square render resolution in that file, before the game reads it.
echo.
echo   Start !GAME! once, go as far as the main menu, quit, and then run
echo   this installer again.
echo.
"%SystemRoot%\System32\choice.exe" /c YN /n /m "  Install anyway (the first VR start will not be set up correctly)? [Y/N] "
if errorlevel 2 goto :cancelled
echo.

:install_files
rem Another d3d12.dll in the game folder (some other mod): keep it for uninstall.
if exist "!GAMEDIR!\d3d12.dll" if not exist "!GAMEDIR!\%MARKER%" if not exist "!GAMEDIR!\%ORIGINAL%" (
    echo   Keeping the d3d12.dll that was already there as %ORIGINAL%
    move /y "!GAMEDIR!\d3d12.dll" "!GAMEDIR!\%ORIGINAL%" >nul
)
copy /y "!SRC!" "!GAMEDIR!\d3d12.dll" >nul
if errorlevel 1 (
    echo   Could not copy d3d12.dll into the game folder.
    echo   If the game is installed under Program Files, right-click this file and
    echo   choose "Run as administrator".
    goto :fail
)
> "!GAMEDIR!\%MARKER%" echo !MOD!. Installed %DATE% %TIME%. Run !SETUP! again to uninstall.
if exist "!GAMEDIR!\d3d12.dll.old" del /q "!GAMEDIR!\d3d12.dll.old" >nul 2>&1

echo   Installed.
if /i "!PROFILE!"=="legends" call :install_afw
if /i "!PROFILE!"=="legends" (
    echo.
    echo   OptiScaler is optional. PureDark AFW is included and works with the
    echo   game's own XeSS. Install OptiScaler only if you also want FSR or DLSS.
	echo 
    set "GRIDVR_SETUP_FILE=%~f0"
    set "GRIDVR_HELPER=%~dp0Install-OptiScaler.ps1"
    "%SystemRoot%\System32\WindowsPowerShell\v1.0\powershell.exe" -NoProfile -ExecutionPolicy Bypass -Command "$ErrorActionPreference='Stop'; if (Test-Path -LiteralPath $env:GRIDVR_HELPER) { & $env:GRIDVR_HELPER -GameDir $env:GAMEDIR } else { $text=[IO.File]::ReadAllText($env:GRIDVR_SETUP_FILE); $marker='# CODIESVR_OPTIONAL_INSTALLER_BEGIN'; $at=$text.LastIndexOf($marker); if ($at -lt 0) { throw 'Embedded optional installer is missing.' }; & ([scriptblock]::Create($text.Substring($at+$marker.Length))) -GameDir $env:GAMEDIR }"
    if errorlevel 1 (
        echo   CodiesVR was installed, but optional component setup failed.
        goto :fail
    )
)
echo.
echo   How to use it:
echo     - Connect your headset and make sure its OpenXR runtime is active,
echo       then start !GAME! from Steam using DirectX 12.
echo     - F10, or both thumbsticks pressed in, opens the VR menu.
echo     - F5 recentres. F6 sets home position. F7 resets it. F8 hides the HUD.
echo     - Menus appear on a virtual screen; on track the view is in stereo.
echo.
echo   The mod changes these game settings each time the game starts (vsync off,
echo   no frame-rate cap, motion blur off, reflections updated every frame, a square windowed
echo   render resolution). Your original settings file is kept and is put back
echo   when you uninstall.
goto :done

rem ==========================================================================
:uninstall
echo.
del /q "!GAMEDIR!\d3d12.dll" >nul 2>&1
if exist "!GAMEDIR!\d3d12.dll" (
    echo   Could not remove d3d12.dll from the game folder.
    goto :fail
)
if exist "!GAMEDIR!\%ORIGINAL%" (
    move /y "!GAMEDIR!\%ORIGINAL%" "!GAMEDIR!\d3d12.dll" >nul
    echo   Put back the d3d12.dll that was there before !MOD!.
)
for %%F in ("%MARKER%" "gridvr12.ini" "gridvr_origin.ini" "gridvr_origin.ini.tmp" "gridvr12_hidden_shaders.txt" "codiesVR.log" "gridvr.log" "d3d12.dll.old") do (
    if exist "!GAMEDIR!\%%~F" del /q "!GAMEDIR!\%%~F" >nul 2>&1
)
del /q "!GAMEDIR!\gridvr_mark_*.bmp" >nul 2>&1
call :uninstall_afw

rem The game's own settings, as they were before the mod first touched them.
if defined CFG if exist "!CFG!.gridvr-backup" (
    copy /y "!CFG!.gridvr-backup" "!CFG!" >nul
    del /q "!CFG!.gridvr-backup" >nul 2>&1
    echo   Put back the game's original graphics settings.
)
echo   !MOD! has been removed.
goto :done

rem ==========================================================================
:find_steam
rem Steam's own folder from the registry, then every library it knows about.
set "STEAM="
for /f "tokens=2,*" %%A in ('%SystemRoot%\System32\reg.exe query "HKCU\Software\Valve\Steam" /v SteamPath 2^>nul ^| %SystemRoot%\System32\find.exe /i "SteamPath"') do set "STEAM=%%B"
if not defined STEAM for /f "tokens=2,*" %%A in ('%SystemRoot%\System32\reg.exe query "HKLM\SOFTWARE\WOW6432Node\Valve\Steam" /v InstallPath 2^>nul ^| %SystemRoot%\System32\find.exe /i "InstallPath"') do set "STEAM=%%B"
if not defined STEAM exit /b
set "STEAM=!STEAM:/=\!"
call :check_library "!STEAM!"
if defined GAMEDIR exit /b
set "VDF=!STEAM!\steamapps\libraryfolders.vdf"
if not exist "!VDF!" exit /b
rem Lines look like:    "path"    "G:\\SteamLibrary"
for /f usebackq^ tokens^=2^,4^ delims^=^" %%A in ("!VDF!") do (
    if /i "%%A"=="path" if not defined GAMEDIR (
        set "LIB=%%B"
        set "LIB=!LIB:\\=\!"
        call :check_library "!LIB!"
    )
)
exit /b

:check_library
if exist "%~1\steamapps\common\%FOLDER%\%EXE%" set "GAMEDIR=%~1\steamapps\common\%FOLDER%"
exit /b

rem ==========================================================================
:ask_folder
echo   Could not find !GAME! automatically.
echo.
echo   Drag the !GAME! game folder (the one that contains %EXE%)
echo   onto this window and press Enter. Press Enter on its own to cancel.
echo.
:ask_again
set "INPUT="
set /p "INPUT=  > "
if not defined INPUT exit /b
set "INPUT=!INPUT:"=!"
rem The exe itself was dropped: use its folder.
for %%F in ("!INPUT!") do if /i "%%~nxF"=="%EXE%" set "INPUT=%%~dpF"
if "!INPUT:~-1!"=="\" set "INPUT=!INPUT:~0,-1!"
if exist "!INPUT!\%EXE%" (
    set "GAMEDIR=!INPUT!"
    echo.
    exit /b
)
echo   %EXE% is not in that folder. Try again, or press Enter to cancel.
goto :ask_again

rem ==========================================================================
:install_afw
rem PureDark AFW from this package, unless the user already has a plugin.
set "AFWSRC=%~dp0THIRD_PARTY\PureDarkAFW"
set "AFWDST=!GAMEDIR!\THIRD_PARTY\PureDarkAFW"
if not exist "!AFWSRC!\PDAFWPlugin.dll" exit /b 0
if not exist "!AFWDST!\%AFWMARKER%" if not exist "!GAMEDIR!\%AFWROOTMARKER%" (
    if exist "!AFWDST!\PDAFWPlugin.dll" (
        echo   Keeping the PDAFWPlugin.dll already in THIRD_PARTY\PureDarkAFW.
        exit /b 0
    )
    if exist "!GAMEDIR!\PDAFWPlugin.dll" (
        echo   Keeping the PDAFWPlugin.dll already in the game folder.
        exit /b 0
    )
)
if not exist "!AFWDST!" mkdir "!AFWDST!" >nul 2>&1
> "!AFWDST!\%AFWMARKER%" echo %AFWMARKER%
for %%F in ("!AFWSRC!\*") do (
    copy /y "%%~fF" "!AFWDST!\%%~nxF" >nul
    if errorlevel 1 (
        echo   Could not copy %%~nxF into THIRD_PARTY\PureDarkAFW.
        exit /b 0
    )
    >> "!AFWDST!\%AFWMARKER%" echo %%~nxF
)
if exist "!GAMEDIR!\%AFWROOTMARKER%" (
    copy /y "!AFWSRC!\PDAFWPlugin.dll" "!GAMEDIR!\PDAFWPlugin.dll" >nul
    if errorlevel 1 (
        echo   Could not copy PDAFWPlugin.dll into the game folder.
        exit /b 0
    )
) else if exist "!GAMEDIR!\PDAFWPlugin.dll" (
    echo   Keeping the PDAFWPlugin.dll already in the game folder.
) else (
    copy /y "!AFWSRC!\PDAFWPlugin.dll" "!GAMEDIR!\PDAFWPlugin.dll" >nul
    if errorlevel 1 (
        echo   Could not copy PDAFWPlugin.dll into the game folder.
        exit /b 0
    )
    > "!GAMEDIR!\%AFWROOTMARKER%" echo %AFWROOTMARKER%
)
echo   Installed PureDark AFW ^(PDAFWPlugin.dll in the game folder and THIRD_PARTY\PureDarkAFW^).
exit /b 0

:uninstall_afw
set "AFWDST=!GAMEDIR!\THIRD_PARTY\PureDarkAFW"
set "AFWREMOVED="
if exist "!AFWDST!\%AFWMARKER%" (
    for /f "usebackq delims=" %%F in ("!AFWDST!\%AFWMARKER%") do (
        if /i not "%%F"=="%AFWMARKER%" if exist "!AFWDST!\%%F" del /q "!AFWDST!\%%F" >nul 2>&1
    )
    del /q "!AFWDST!\%AFWMARKER%" >nul 2>&1
    set "AFWREMOVED=1"
)
if exist "!GAMEDIR!\%AFWROOTMARKER%" (
    del /q "!GAMEDIR!\PDAFWPlugin.dll" >nul 2>&1
    del /q "!GAMEDIR!\%AFWROOTMARKER%" >nul 2>&1
    set "AFWREMOVED=1"
)
if defined AFWREMOVED (
    rd "!AFWDST!" >nul 2>&1
    rd "!GAMEDIR!\THIRD_PARTY" >nul 2>&1
    echo   Removed the bundled PureDark AFW files.
)
exit /b 0

rem ==========================================================================
:cancelled
echo.
echo   Nothing was changed.
goto :done

:fail
echo.
echo   Setup did not complete.
echo.
pause
exit /b 1

:done
echo.
pause
exit /b 0
