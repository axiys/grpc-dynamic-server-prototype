@echo off
REM bootstrap.bat - Build the Rocky Linux dev container image
REM Works on: Windows
REM
REM NOTE: First build takes ~15 min (gRPC compiled from source).
REM       Subsequent builds are cached by Docker.

set IMAGE_NAME=rocky-cpp-dev
set SCRIPT_DIR=%~dp0
set PROJECT_DIR=%SCRIPT_DIR%..

echo ==^> Building Docker image '%IMAGE_NAME%' from Rocky Linux 9...
echo     (first build compiles gRPC from source - ~15 min, cached thereafter)
echo.
docker build -t %IMAGE_NAME% -f "%PROJECT_DIR%\.devcontainer\Dockerfile" "%PROJECT_DIR%"

if %ERRORLEVEL% NEQ 0 (
    echo ==^> ERROR: Docker build failed.
    exit /b 1
)

echo.
echo ==^> Done. Image '%IMAGE_NAME%' is ready.
echo.
echo Next steps:
echo   scripts\run-container.bat   - Launch the container
echo   scripts\build.bat           - Build ^& run inside the container
