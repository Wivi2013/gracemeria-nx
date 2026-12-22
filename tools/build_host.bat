@echo off
call "%~dp0pc_env.bat" || exit /b 1
if not exist "%~dp0..\out\host\build.ninja" call "%~dp0cfg_host.bat" || exit /b 1
set "HOST_TARGET=%~1"
if not defined HOST_TARGET set "HOST_TARGET=rexglue"
cmake --build "%~dp0..\out\host" --target %HOST_TARGET% -j 14
