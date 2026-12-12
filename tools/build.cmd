@echo off
rem Configure and build with clang-cl inside a VS 2022 x64 developer environment.
rem Usage: tools\build.cmd [debug|release|dev|watch]
setlocal
set CONFIG=%1
if "%CONFIG%"=="" set CONFIG=debug
set OUR_VCPKG=%VCPKG_ROOT%
if "%OUR_VCPKG%"=="" set OUR_VCPKG=C:\Tools\vcpkg
call "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1
rem vcvars points VCPKG_ROOT at Visual Studio's bundled (older) vcpkg; use ours.
set VCPKG_ROOT=%OUR_VCPKG%
cd /d "%~dp0.."
set PRESET=clang-cl
if /i "%CONFIG%"=="watch" set PRESET=clang-cl-watch
if /i "%CONFIG%"=="dev" set PRESET=clang-cl-dev
cmake --preset %PRESET% || exit /b 1
cmake --build --preset %CONFIG% || exit /b 1
rem The release build also puts the player's program next to game\ and saves\.
if /i not "%CONFIG%"=="release" exit /b 0
copy /y "build\clang-cl\Release\Armored Core.exe" . >nul || exit /b 1
copy /y "build\clang-cl\Release\SDL3.dll" . >nul || exit /b 1
echo Built "Armored Core.exe"
