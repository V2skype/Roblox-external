@echo off
rem Stops and removes the MOCHA kernel service.
rem Close the overlay first: its handle keeps the device open and sc stop then fails with 1051.
setlocal
sc query Mocha >nul 2>&1
if errorlevel 1 (
    echo Service not installed.
    exit /b 0
)
sc stop Mocha >nul 2>&1
sc delete Mocha
if errorlevel 1 (
    echo sc delete failed. Run this script as administrator.
    exit /b 1
)
echo Driver service removed.
endlocal
