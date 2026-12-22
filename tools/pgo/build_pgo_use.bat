@echo off
setlocal
set "VSROOT=C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools"
set "CMAKE_EXE=%VSROOT%\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe"
set "PATH=%VSROOT%\Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja;%PATH%;C:\devkitPro\msys2\usr\bin"
set "DEVKITPRO=C:/devkitPro"
for %%I in ("%~dp0..\..") do set "ROOT=%%~fI"
set "BUILD_DIR=%ROOT%\app\out\switch-pgo-use"
set "OUT_DIR=%ROOT%\outputs\switch-pgo-use"
set "PY=C:/Users/Wivi2013/AppData/Local/Programs/Python/Python310/python.exe"
if not exist "%BUILD_DIR%\CMakeCache.txt" (
  "%CMAKE_EXE%" -S "%ROOT%\app" -B "%BUILD_DIR%" -G Ninja -DCMAKE_BUILD_TYPE=Release ^
    "-DCMAKE_TOOLCHAIN_FILE=%ROOT%\tools\switch\cmake\switch-devkitA64.cmake" ^
    -C "%ROOT%\tools\pgo\switch_options.cmake" "-DREXSDK_DIR=%ROOT%\sdk" ^
    "-DPYTHON_EXECUTABLE=%PY%" "-DPython3_EXECUTABLE=%PY%" ^
    -DBANJO_PGO=use -DBANJO_SWITCH_LTO=ON -DSASRT_HOT_IN_PLACE=ON -DSASRT_HOT_GUARD_FORMS=OFF || exit /b 1
)
if not exist "%OUT_DIR%" mkdir "%OUT_DIR%"
if not exist "%ROOT%\pgo-inplace\*.gcda" (echo No profile in "%ROOT%\pgo-inplace": run tools\pgo_merge.py first & exit /b 1)
"%PY%" -c "import glob,hashlib,os,sys; h=hashlib.sha1(); [h.update(os.path.basename(f).encode() + open(f, 'rb').read()) for f in sorted(glob.glob(os.path.join(sys.argv[1], '*.gcda')))]; print(h.hexdigest())" "%ROOT%\pgo-inplace" >"%BUILD_DIR%\pgo-profile.new" || exit /b 1
fc /b "%BUILD_DIR%\pgo-profile.new" "%BUILD_DIR%\pgo-profile.stamp" >nul 2>&1
if errorlevel 1 (
  echo Profile changed or first build: cleaning "%BUILD_DIR%"
  del /q "%BUILD_DIR%\pgo-profile.stamp" >nul 2>&1
  "%CMAKE_EXE%" --build "%BUILD_DIR%" --target clean >nul 2>&1
) else (
  echo Profile unchanged: incremental build
)
echo Building the PGO use NRO. Log: "%OUT_DIR%\build.log"
"%CMAKE_EXE%" --build "%BUILD_DIR%" --parallel 10 --target renut >"%OUT_DIR%\build.log" 2>&1
if errorlevel 1 (echo Build failed: see "%OUT_DIR%\build.log" & exit /b 1)
copy /y "%BUILD_DIR%\ac6.nro" "%OUT_DIR%\ac6.nro" >nul || exit /b 1
move /y "%BUILD_DIR%\pgo-profile.new" "%BUILD_DIR%\pgo-profile.stamp" >nul
echo Done: "%OUT_DIR%\ac6.nro"
