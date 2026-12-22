@echo off
setlocal
set "BUILD_DIR=%~dp0..\app\out\switch-pgo-use"
set "CMAKE_EXTRA=-DBANJO_PGO=use -DBANJO_SWITCH_LTO=ON -DBANJO_RENUT_RELEASE_SHADERS=ON"
if "%GUARD_FORMS%"=="" set "GUARD_FORMS=OFF"
if "%IN_PLACE%"=="" if /i not "%GUARD_FORMS%"=="ON" set "IN_PLACE=ON"
if "%JOBS%"=="" set "JOBS=10"
call "%~dp0build_switch.bat" %*
