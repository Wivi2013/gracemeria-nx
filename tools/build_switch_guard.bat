@echo off
setlocal
set "BUILD_DIR=%~dp0..\app\out\switch-guard"
set "CMAKE_EXTRA=-DSASRT_HOT_GUARD_FORMS=ON -DSASRT_HOT_IN_PLACE=OFF -DRENUT_FIXED_CTX=OFF %CMAKE_EXTRA%"
set "GUARD_FORMS=ON"
set "IN_PLACE=OFF"
call "%~dp0build_switch.bat" %*
