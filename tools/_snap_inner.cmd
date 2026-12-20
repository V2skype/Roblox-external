@echo off
setlocal
cd /d "%~dp0.."
if not exist dadad_live mkdir dadad_live
set "PY=%LOCALAPPDATA%\Programs\Python\Python315\python.exe"
if not exist "%PY%" set "PY=python"
echo dumping pid 32308 > dadad_live\snap_log.txt
"%PY%" tools\proc_dump.py 32308 --out dadad_live\proc --min-len 6 >> dadad_live\snap_log.txt 2>&1
echo exit=%ERRORLEVEL% >> dadad_live\snap_log.txt
