@echo off
rem Configure and build with clang-cl inside a Visual Studio 2022 x64 developer environment.
rem Usage: tools\build.cmd [debug|release|dev|watch]
rem Needs Visual Studio 2022 or its Build Tools with "Desktop development with C++" and
rem "C++ Clang tools for Windows" (see README). SDL3 and Dear ImGui are downloaded by the build.
setlocal
set CONFIG=%1
if "%CONFIG%"=="" set CONFIG=debug
set VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe
set VSDIR=
if exist "%VSWHERE%" for /f "usebackq delims=" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Llvm.Clang -property installationPath`) do set VSDIR=%%i
if "%VSDIR%"=="" (
  echo Visual Studio 2022 with "C++ Clang tools for Windows" was not found. See README, Setup.
  exit /b 1
)
call "%VSDIR%\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1
cd /d "%~dp0.."
set PRESET=clang-cl
if /i "%CONFIG%"=="watch" set PRESET=clang-cl-watch
if /i "%CONFIG%"=="dev" set PRESET=clang-cl-dev
rem A build folder made with the vcpkg setup of before is set up afresh.
if exist "build\%PRESET%\CMakeCache.txt" findstr /c:"vcpkg.cmake" "build\%PRESET%\CMakeCache.txt" >nul && del "build\%PRESET%\CMakeCache.txt"
cmake --preset %PRESET% || exit /b 1
cmake --build --preset %CONFIG% || exit /b 1
rem The release build also puts the player's program next to game\ and saves\.
if /i not "%CONFIG%"=="release" exit /b 0
copy /y "build\clang-cl\Release\Armored Core.exe" . >nul || exit /b 1
echo Built "Armored Core.exe"
if not exist "src\recomp\generated\acpp-us" exit /b 0
copy /y "build\clang-cl\Release\Project Phantasma.exe" . >nul || exit /b 1
echo Built "Project Phantasma.exe"
