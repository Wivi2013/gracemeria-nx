@echo off
setlocal EnableExtensions DisableDelayedExpansion
for %%I in ("%~dp0..") do set "ROOT=%%~fI"
set "BUILD_DIR=%ROOT%\app\out\switch"
set "CACHE=%BUILD_DIR%\CMakeCache.txt"
set "OUTPUT_DIR=%ROOT%\outputs\switch-gpu-shaders"
set "BUILD_LOG=%OUTPUT_DIR%\build.log"

if not exist "%CACHE%" (
    >&2 echo Missing Switch CMake cache at "%CACHE%".
    >&2 echo Configure the Switch build in app\out\switch before running this script.
    exit /b 1
)

set "CMAKE_EXE="
for /f "usebackq tokens=1,* delims==" %%A in ("%CACHE%") do if "%%A"=="CMAKE_COMMAND:INTERNAL" set "CMAKE_EXE=%%B"
set "CMAKE_EXE=%CMAKE_EXE:/=\%"
if not exist "%CMAKE_EXE%" (
    >&2 echo Could not find the CMake executable recorded in "%CACHE%".
    exit /b 1
)

if not exist "%OUTPUT_DIR%\." (
    mkdir "%OUTPUT_DIR%"
    if errorlevel 1 exit /b 1
)
if not defined JOBS set "JOBS=10"
echo Building Switch NRO. Build log: "%BUILD_LOG%"
"%CMAKE_EXE%" --build "%BUILD_DIR%" --parallel "%JOBS%" --target renut >"%BUILD_LOG%" 2>&1
set "BUILD_STATUS=%errorlevel%"
if not "%BUILD_STATUS%"=="0" (
    type "%BUILD_LOG%"
    >&2 echo Switch build failed. See "%BUILD_LOG%".
    exit /b %BUILD_STATUS%
)

if not exist "%BUILD_DIR%\ac6.nro" (
    >&2 echo Switch build finished without producing "%BUILD_DIR%\ac6.nro". See "%BUILD_LOG%".
    exit /b 1
)

"%CMAKE_EXE%" -E copy "%BUILD_DIR%\ac6.nro" "%OUTPUT_DIR%\ac6.nro"
if errorlevel 1 exit /b %errorlevel%
echo NRO ready at "%OUTPUT_DIR%\ac6.nro".
