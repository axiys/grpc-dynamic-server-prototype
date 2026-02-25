@echo off
REM run-container.bat - Launch the Rocky Linux dev container interactively
REM Works on: Windows

set IMAGE_NAME=rocky-cpp-dev
set CONTAINER_NAME=rocky-cpp-dev-session
set SCRIPT_DIR=%~dp0
set PROJECT_DIR=%SCRIPT_DIR%..

echo ==^> Launching Rocky Linux dev container...
echo     Workspace mounted at /workspace
echo.

docker run -it --rm ^
    --name %CONTAINER_NAME% ^
    -v "%PROJECT_DIR%:/workspace" ^
    -w /workspace ^
    %IMAGE_NAME% ^
    /bin/bash
