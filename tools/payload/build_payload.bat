@echo off
setlocal
for %%I in ("%~dp0..\..") do set "ROOT=%%~fI"
set "BUILD_DIR=%ROOT%\app\out\switch-clang-spike"
set "WORK_DIR=%ROOT%\out\payload"
set "OUT_DIR=%ROOT%\outputs\payload"
set "TOOLCHAIN=%ROOT%\outputs\toolchain\ac6-toolchain.zip"
if not exist "%BUILD_DIR%\renut" (echo No finished build in "%BUILD_DIR%": run tools\pgo\build_clang_spike.bat first & exit /b 1)
if not exist "%TOOLCHAIN%" (echo No "%TOOLCHAIN%": put the released toolchain there first & exit /b 1)
if not exist "%WORK_DIR%" mkdir "%WORK_DIR%"
if not exist "%OUT_DIR%" mkdir "%OUT_DIR%"
echo [1/3] Joining the finished port code and packing the payload. Log: "%OUT_DIR%\build.log"
py -3.13 "%ROOT%\tools\payload\build_payload.py" --build-dir "%BUILD_DIR%" --make-port-object --port-object "%WORK_DIR%\port.o" --toolchain "%TOOLCHAIN%" --out "%OUT_DIR%\ac6-payload.zip" >"%OUT_DIR%\build.log" 2>&1
if errorlevel 1 (echo Failed: see "%OUT_DIR%\build.log" & exit /b 1)
echo [2/3] Checking the payload for game files
py -3.13 "%ROOT%\tools\payload\check_payload.py" "%OUT_DIR%\ac6-payload.zip" || exit /b 1
echo [3/3] Building a test NRO from the payload with native LLVM. Log: "%OUT_DIR%\reference.log"
py -3.13 "%ROOT%\tools\payload\reference_build.py" --payload "%OUT_DIR%\ac6-payload.zip" --out "%WORK_DIR%\reference" >"%OUT_DIR%\reference.log" 2>&1
if errorlevel 1 (echo Failed: see "%OUT_DIR%\reference.log" & exit /b 1)
copy /y "%WORK_DIR%\reference\ac6.nro" "%OUT_DIR%\ac6.nro" >nul || exit /b 1
echo Done: "%OUT_DIR%\ac6-payload.zip" and "%OUT_DIR%\ac6.nro"
