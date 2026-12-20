@echo off
rem Double-click: runs _snap_inner.cmd elevated (UAC prompt), read-only snapshot of app.exe.
powershell -NoProfile -Command "Start-Process -FilePath '%~dp0_snap_inner.cmd' -Verb RunAs -Wait"
