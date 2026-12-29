@echo off
REM ---------------------------------------------------------------------------
REM Configure, build and run the SciRender regression suite using the `tests`
REM preset. Extra arguments are passed to ctest.
REM ---------------------------------------------------------------------------
setlocal

set "ROOT=%~dp0.."

where cmake >nul 2>nul
if errorlevel 1 (
    echo [error] cmake was not found on PATH.
    exit /b 1
)

echo [configure] tests preset
cmake --preset tests -S "%ROOT%"
if errorlevel 1 exit /b 1

echo [build] test binaries
cmake --build --preset tests -S "%ROOT%"
if errorlevel 1 exit /b 1

echo [test] ctest
ctest --preset tests %*
exit /b %errorlevel%