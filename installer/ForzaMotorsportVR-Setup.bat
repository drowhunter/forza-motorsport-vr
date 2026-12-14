@echo off
rem ForzaMotorsportVR install / uninstall.
rem Finds the Steam copy of Forza Motorsport, or asks for its folder, and
rem copies the mod (dxgi.dll, which must sit next to this file), PureDark AFW
rem and OFXR-Bridge into it. Run it again once the mod is installed to
rem uninstall or update.
rem
rem   ForzaMotorsportVR-Setup.bat           interactive
rem   ForzaMotorsportVR-Setup.bat /detect   only print the game folder it found

setlocal EnableExtensions EnableDelayedExpansion
set "DETECT=%~1"
rem Windows' own tools by full path: a different "find" earlier in PATH (Git, Cygwin)
rem would otherwise be picked up.
set "GAME=Forza Motorsport"
set "MOD=ForzaMotorsportVR"
set "FOLDER=Forza Motorsport"
set "EXE=forza_steamworks_release_final.exe"
set "SETUP=ForzaMotorsportVR-Setup.bat"
title %MOD% - Setup

set "MARKER=forzavr.installed"
rem Another dxgi.dll that was already there (ReShade, another mod): kept under
rem this name and put back on uninstall.
set "ORIGINAL=dxgi.dll.fmvr-original"
rem Lists the PureDark AFW files this installer placed, so uninstall removes only those.
set "AFWMARKER=forzavr-bundled.installed"
rem Marks an OFXR folder this installer created, so uninstall removes only that one.
set "OFXRMARKER=forzavr-bundled.installed"
rem The game's graphics settings; the mod keeps the untouched file as *.fmvr-backup.
set "CFG=%LOCALAPPDATA%\Microsoft.ForzaMotorsport\User_SteamLocalStorageDirectory\ConnectedStorage\ForzaUserConfigSelections\UserConfigSelections"
rem FMVR_TEST_CFG points uninstall at a scratch copy (for testing in a fake folder).
if defined FMVR_TEST_CFG set "CFG=%FMVR_TEST_CFG%"

echo.
echo   %MOD%
echo   =================
echo.

rem --- the mod's DLL: next to this file, or in the build folder of a checkout
set "SRC=%~dp0dxgi.dll"
if not exist "!SRC!" set "SRC=%~dp0..\build\Release\forza\dxgi.dll"
if not exist "!SRC!" (
    echo   dxgi.dll is missing. It has to be in the same folder as this file.
    goto :fail
)
set "PKG=%~dp0"
if not exist "!PKG!THIRD_PARTY" set "PKG=%~dp0..\"

rem --- find the game
set "GAMEDIR="
rem FMVR_NO_STEAM=1 skips the search (for testing the manual path).
if not defined FMVR_NO_STEAM call :find_steam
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
rem Another dxgi.dll in the game folder (ReShade, some other mod): keep it for
rem uninstall. A copy of this mod put there by hand is simply replaced.
if exist "!GAMEDIR!\dxgi.dll" if not exist "!GAMEDIR!\%MARKER%" if not exist "!GAMEDIR!\%ORIGINAL%" (
    "%SystemRoot%\System32\findstr.exe" /m /c:"see forzavr.log" "!GAMEDIR!\dxgi.dll" >nul 2>&1
    if errorlevel 1 (
        echo   Keeping the dxgi.dll that was already there ^(ReShade or another mod^)
        echo   as %ORIGINAL%. It is put back when you uninstall.
        move /y "!GAMEDIR!\dxgi.dll" "!GAMEDIR!\%ORIGINAL%" >nul
    )
)
copy /y "!SRC!" "!GAMEDIR!\dxgi.dll" >nul
if errorlevel 1 (
    echo   Could not copy dxgi.dll into the game folder.
    echo   If the game is installed under Program Files, right-click this file and
    echo   choose "Run as administrator".
    goto :fail
)
> "!GAMEDIR!\%MARKER%" echo !MOD!. Installed %DATE% %TIME%. Run !SETUP! again to uninstall.
rem Starting settings (logging off). An existing forzavr.ini is the user's: kept.
if not exist "!GAMEDIR!\forzavr.ini" if exist "%~dp0forzavr.ini" (
    copy /y "%~dp0forzavr.ini" "!GAMEDIR!\forzavr.ini" >nul
)

echo   Installed.
call :install_afw
call :install_ofxr
echo.
echo   How to use it:
echo     - Connect your headset and make sure its OpenXR runtime is active,
echo       then start !GAME! from Steam.
echo     - F10, or both thumbsticks pressed in, opens the VR menu.
echo     - F5 recentres. F6 sets home position. F7 resets it. F8 hides the HUD.
echo     - Ctrl+Up/Down raise/lower the seat, Alt+Up/Down move it forward/back,
echo       Ctrl+Left/Right move it side to side.
echo     - Menus appear on a virtual screen; in the cockpit the view is in stereo.
echo     - Frame generation (VR menu, Settings): PureDark AFW needs DLSS on in
echo       the game; OFXR AER needs a game restart and the game's own DLSS
echo       frame generation off.
echo.
echo   The mod runs the game windowed with motion blur off. Your original
echo   graphics settings are kept and put back when you uninstall.
goto :done

rem ==========================================================================
:uninstall
echo.
del /q "!GAMEDIR!\dxgi.dll" >nul 2>&1
if exist "!GAMEDIR!\dxgi.dll" (
    echo   Could not remove dxgi.dll from the game folder.
    goto :fail
)
if exist "!GAMEDIR!\%ORIGINAL%" (
    move /y "!GAMEDIR!\%ORIGINAL%" "!GAMEDIR!\dxgi.dll" >nul
    echo   Put back the dxgi.dll that was there before !MOD!.
)
for %%F in ("%MARKER%" "forzavr.ini" "forzavr_origin.ini" "forzavr_origin.ini.tmp" "forzavr.log") do (
    if exist "!GAMEDIR!\%%~F" del /q "!GAMEDIR!\%%~F" >nul 2>&1
)
del /q "!GAMEDIR!\forzavr_mark_*.bmp" >nul 2>&1
call :uninstall_afw
call :uninstall_ofxr

rem The game's own settings, as they were before the mod first touched them.
if exist "!CFG!.fmvr-backup" (
    copy /y "!CFG!.fmvr-backup" "!CFG!" >nul
    if errorlevel 1 (
        echo   Could not put back the game's original graphics settings; kept them in
        echo     !CFG!.fmvr-backup
    ) else (
        del /q "!CFG!.fmvr-backup" >nul 2>&1
        echo   Put back the game's original graphics settings.
    )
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
rem PureDark AFW from this package, unless the user already has a plugin. The
rem mod loads THIRD_PARTY\PureDarkAFW\PDAFWPlugin.dll first, so this is the
rem only copy placed (none next to the game's exe, none in the OFXR folder).
set "AFWSRC=!PKG!THIRD_PARTY\PureDarkAFW"
set "AFWDST=!GAMEDIR!\THIRD_PARTY\PureDarkAFW"
if not exist "!AFWSRC!\PDAFWPlugin.dll" exit /b 0
if not exist "!AFWDST!\%AFWMARKER%" (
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
    if /i not "%%~xF"==".bat" (
        copy /y "%%~fF" "!AFWDST!\%%~nxF" >nul
        if errorlevel 1 (
            echo   Could not copy %%~nxF into THIRD_PARTY\PureDarkAFW.
            exit /b 0
        )
        >> "!AFWDST!\%AFWMARKER%" echo %%~nxF
    )
)
echo   Installed PureDark AFW ^(THIRD_PARTY\PureDarkAFW^).
exit /b 0

:uninstall_afw
set "AFWDST=!GAMEDIR!\THIRD_PARTY\PureDarkAFW"
if not exist "!AFWDST!\%AFWMARKER%" exit /b 0
for /f "usebackq delims=" %%F in ("!AFWDST!\%AFWMARKER%") do (
    if /i not "%%F"=="%AFWMARKER%" if exist "!AFWDST!\%%F" del /q "!AFWDST!\%%F" >nul 2>&1
)
del /q "!AFWDST!\%AFWMARKER%" >nul 2>&1
rd "!AFWDST!" >nul 2>&1
rd "!GAMEDIR!\THIRD_PARTY" >nul 2>&1
echo   Removed the bundled PureDark AFW files.
exit /b 0

rem ==========================================================================
:install_ofxr
rem OFXR-Bridge from this package, for OFXR AER frame generation (Frame
rem generation in the VR menu). It goes in the OFXR folder beside dxgi.dll; the
rem OFXR tray is not needed and is left alone. A folder the user put there
rem themselves is kept. PDAFWPlugin.dll is not part of it.
set "OFXRSRC=!PKG!THIRD_PARTY\OFXR-Bridge"
set "OFXRDST=!GAMEDIR!\OFXR"
if not exist "!OFXRSRC!\XR_APILAYER_XRFrameBridge_diagnostic.dll" exit /b 0
if exist "!OFXRDST!" if not exist "!OFXRDST!\%OFXRMARKER%" (
    echo   Keeping the OFXR folder already in the game folder.
    exit /b 0
)
rem Update: start from the new release's files only.
if exist "!OFXRDST!\%OFXRMARKER%" rd /s /q "!OFXRDST!" >nul 2>&1
"%SystemRoot%\System32\xcopy.exe" "!OFXRSRC!" "!OFXRDST!\" /e /i /y /q >nul
if errorlevel 1 (
    echo   Could not copy OFXR-Bridge into the OFXR folder. OFXR AER will not be available.
    exit /b 0
)
rem Run from a checkout: the manifest lives in support\ofxr.
if not exist "!OFXRDST!\ofxr_explicit.json" if exist "!PKG!support\ofxr\ofxr_explicit.json" (
    copy /y "!PKG!support\ofxr\ofxr_explicit.json" "!OFXRDST!\" >nul
)
if exist "!OFXRDST!\PDAFWPlugin.dll" del /q "!OFXRDST!\PDAFWPlugin.dll" >nul 2>&1
> "!OFXRDST!\%OFXRMARKER%" echo %OFXRMARKER%
echo   Installed OFXR-Bridge for OFXR AER frame generation ^(OFXR^).
exit /b 0

:uninstall_ofxr
set "OFXRDST=!GAMEDIR!\OFXR"
if not exist "!OFXRDST!\%OFXRMARKER%" exit /b 0
rd /s /q "!OFXRDST!" >nul 2>&1
if exist "!OFXRDST!" (
    echo   Could not remove the OFXR folder.
) else (
    echo   Removed the bundled OFXR-Bridge files.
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
