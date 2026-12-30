@echo off
rem Builds the browser version and serves it at http://localhost:8080/play/
rem (docs/WEB.md). Needs Emscripten; the first run says how to get it.
setlocal
cd /d "%~dp0"
set "PYTHON=python"
where python >nul 2>nul || set "PYTHON=py -3"
%PYTHON% tools\bootstrap.py --web --build release --serve
if errorlevel 1 pause
