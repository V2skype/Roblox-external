@echo off
rem Installs and starts the ILLUMINATI driver as a legacy kernel service.
rem Must run from an elevated prompt. Non-PnP driver: no INF, no pnputil.
setlocal
set SYS=%~dp0Illuminati.sys

if not exist "%SYS%" (
    echo Illuminati.sys not found next to this script.
    echo Build it first: msbuild IlluminatiDriver.vcxproj /p:Configuration=Release /p:Platform=x64
    exit /b 1
)

sc query Illuminati >nul 2>&1
if not errorlevel 1 (
    echo Service already exists. Run uninstall.cmd first if the binary changed.
    exit /b 1
)

sc create Illuminati type= kernel start= demand binPath= "%SYS%" DisplayName= "ILLUMINATI memory driver"
if errorlevel 1 (
    echo sc create failed. Run this script as administrator.
    exit /b 1
)

sc start Illuminati
if errorlevel 1 (
    echo.
    echo sc start failed. The usual cause on a machine without a signing certificate is the
    echo driver signature requirement (error 577). See README.md, section "Loading it".
    exit /b 1
)

echo.
echo Driver started. The loader's kernel mode card should now show the driver as ready.
endlocal
