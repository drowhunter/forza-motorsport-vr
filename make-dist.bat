@echo off
rem Builds the ForzaMotorsportVR Release DLL and packages it into build\dist:
rem   build\dist\ForzaMotorsportVR\                 the package folder
rem   build\dist\ForzaMotorsportVR-<version>.zip    the hand-out zip
rem The package holds the installer (ForzaMotorsportVR-Setup.bat), dxgi.dll,
rem PureDark AFW, OFXR-Bridge and a forzavr.ini with logging off.
rem Release builds also default to no log when the ini has no "log" line.
rem
rem A first configure needs the OpenXR and Dear ImGui sources (see AGENTS.md):
rem   set FMVR_OPENXR_SRC=<openxr-src>  and  set FMVR_IMGUI_SRC=<imgui-src>
setlocal
cd /d "%~dp0"

if exist build\CMakeCache.txt goto :build
set "EXTRA="
if defined FMVR_OPENXR_SRC set "EXTRA=%EXTRA% -DFETCHCONTENT_SOURCE_DIR_OPENXR=%FMVR_OPENXR_SRC%"
if defined FMVR_IMGUI_SRC set "EXTRA=%EXTRA% -DFETCHCONTENT_SOURCE_DIR_IMGUI=%FMVR_IMGUI_SRC%"
cmake -B build -A x64 %EXTRA% || goto :fail

:build
cmake --build build --config Release --target dist || goto :fail

echo.
echo   ForzaMotorsportVR package is in %~dp0build\dist
dir /b build\dist\*.zip
if not defined FMVR_NO_PAUSE pause
exit /b 0

:fail
echo.
echo   Build failed.
if not defined FMVR_NO_PAUSE pause
exit /b 1
