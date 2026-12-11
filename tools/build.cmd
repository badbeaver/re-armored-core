@echo off
rem Configure and build with clang-cl inside a VS 2022 x64 developer environment.
rem Usage: tools\build.cmd [debug|release|watch]
setlocal
set CONFIG=%1
if "%CONFIG%"=="" set CONFIG=debug
set OUR_VCPKG=%VCPKG_ROOT%
if "%OUR_VCPKG%"=="" set OUR_VCPKG=C:\Tools\vcpkg
call "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1
rem vcvars points VCPKG_ROOT at Visual Studio's bundled (older) vcpkg; use ours.
set VCPKG_ROOT=%OUR_VCPKG%
cd /d "%~dp0.."
if /i "%CONFIG%"=="watch" (cmake --preset clang-cl-watch || exit /b 1) else (cmake --preset clang-cl || exit /b 1)
cmake --build --preset %CONFIG% || exit /b 1
