@echo off
setlocal
pushd "%~dp0" || exit /b 1

set "build_dir=%~2"
if not defined build_dir set "build_dir=build"

if not "%~1"=="" (
    cmake -S . -B "%build_dir%" -G "%~1" -A x64
) else if exist "%build_dir%\CMakeCache.txt" (
    cmake -S . -B "%build_dir%"
) else (
    cmake -S . -B "%build_dir%" -G "Visual Studio 17 2022" -A x64
)

set "configure_result=%errorlevel%"
popd
if "%~1"=="" if "%~2"=="" pause
exit /b %configure_result%
