@echo off
rem Stops and removes the ILLUMINATI kernel service.
rem Close the overlay first: its handle keeps the device open and sc stop then fails with 1051.
setlocal
sc query Illuminati >nul 2>&1
if errorlevel 1 (
    echo Service not installed.
    exit /b 0
)
sc stop Illuminati >nul 2>&1
sc delete Illuminati
if errorlevel 1 (
    echo sc delete failed. Run this script as administrator.
    exit /b 1
)
echo Driver service removed.
endlocal
