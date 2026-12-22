@echo off
setlocal
set "VSROOT=C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools"
set "CMAKE_EXE=%VSROOT%\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe"
set "PATH=%VSROOT%\Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja;%PATH%;C:\devkitPro\msys2\usr\bin"
set "DEVKITPRO=C:/devkitPro"
for %%I in ("%~dp0..\..") do set "ROOT=%%~fI"
set "BUILD_DIR=%ROOT%\app\out\switch-clang-spike"
set "OUT_DIR=%ROOT%\outputs\switch-clang-spike"
set "PY=C:/Users/Wivi2013/AppData/Local/Programs/Python/Python310/python.exe"
set "SHADERS=%ROOT%\app\out\renut_switch"
set "SHADER_TOOL=%ROOT%\tools\payload\shader_package.py"
"%PY%" "%SHADER_TOOL%" empty "%ROOT%\app\out\renut_switch_release\shader_cache_switch.cpp" || exit /b 1
"%PY%" "%SHADER_TOOL%" package "%SHADERS%\deko3d_glsl.bin" "%SHADERS%\shader_cache_switch.cpp" "%OUT_DIR%\shaders\deko3d_glsl.bin" || exit /b 1
if not exist "%BUILD_DIR%\CMakeCache.txt" (
  "%CMAKE_EXE%" -S "%ROOT%\app" -B "%BUILD_DIR%" -G Ninja -DCMAKE_BUILD_TYPE=Release ^
    "-DCMAKE_TOOLCHAIN_FILE=%ROOT%\tools\switch\cmake\switch-devkitA64.cmake" ^
    -C "%ROOT%\tools\pgo\switch_options.cmake" "-DREXSDK_DIR=%ROOT%\sdk" ^
    "-DPYTHON_EXECUTABLE=%PY%" "-DPython3_EXECUTABLE=%PY%" ^
    -DBANJO_PGO=use -DBANJO_SWITCH_LTO=ON -DSASRT_HOT_IN_PLACE=ON -DSASRT_HOT_GUARD_FORMS=OFF ^
    -DBANJO_GAME_CLANG=ON || exit /b 1
)
"%CMAKE_EXE%" -DBANJO_RENUT_RELEASE_SHADERS=ON "%BUILD_DIR%" >nul || exit /b 1
if not exist "%OUT_DIR%" mkdir "%OUT_DIR%"
echo Building the Clang game-code NRO. Log: "%OUT_DIR%\build.log"
"%CMAKE_EXE%" --build "%BUILD_DIR%" --parallel 10 --target renut >"%OUT_DIR%\build.log" 2>&1
if errorlevel 1 (echo Build failed: see "%OUT_DIR%\build.log" & exit /b 1)
copy /y "%BUILD_DIR%\ac6.nro" "%OUT_DIR%\ac6.nro" >nul || exit /b 1
echo Done: "%OUT_DIR%\ac6.nro" and "%OUT_DIR%\shaders\deko3d_glsl.bin" (copy both to the console)
