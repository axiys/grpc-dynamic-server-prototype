@echo off
REM build.bat - Configure, build, and optionally run benchmarks
REM Works on: Windows (requires CMake and a C++ compiler in PATH)
REM
REM Usage:
REM   scripts\build.bat              - Build all targets (Debug)
REM   scripts\build.bat Release      - Build in Release mode
REM   scripts\build.bat --benchmark  - Build + run Catch2 benchmarks

set SCRIPT_DIR=%~dp0
set PROJECT_DIR=%SCRIPT_DIR%..
set BUILD_DIR=%PROJECT_DIR%\build
set BUILD_TYPE=Debug
set RUN_BENCHMARK=0

:parse_args
if "%~1"=="" goto done_args
if "%~1"=="--benchmark" set RUN_BENCHMARK=1
if "%~1"=="Release" set BUILD_TYPE=Release
if "%~1"=="Debug" set BUILD_TYPE=Debug
if "%~1"=="RelWithDebInfo" set BUILD_TYPE=RelWithDebInfo
shift
goto parse_args
:done_args

echo ==^> Configuring CMake (%BUILD_TYPE%)...
cmake -S "%PROJECT_DIR%" -B "%BUILD_DIR%" -DCMAKE_BUILD_TYPE=%BUILD_TYPE%
if %ERRORLEVEL% NEQ 0 (
    echo ==^> ERROR: CMake configure failed.
    exit /b 1
)

echo ==^> Building all targets...
cmake --build "%BUILD_DIR%" --config %BUILD_TYPE%
if %ERRORLEVEL% NEQ 0 (
    echo ==^> ERROR: Build failed.
    exit /b 1
)

echo.
echo ==^> Build complete. Binaries in %BUILD_DIR%\
echo     pricing-server     - gRPC server (listens on :50051)
echo     pricing-client     - CLI client (get / subscribe)
echo     pricing-benchmarks - Catch2 benchmarks
echo     hello-world        - Hello World

if %RUN_BENCHMARK%==1 (
    echo.
    echo ==^> Running benchmarks...
    echo ---
    "%BUILD_DIR%\%BUILD_TYPE%\pricing-benchmarks.exe" --benchmark-samples 10
    echo ---
)
