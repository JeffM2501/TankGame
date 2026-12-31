@echo off
rem Builds TankGame, then starts the client on the public master server
rem (https://tanks.realmsofslop.com): sign in, then pick a server from the list.
rem
rem Usage: play_online.bat [debug^|release]
rem   Default: release.
rem
rem Extra flags go through environment variables, for example:
rem   set CLIENT_ARGS=--connect tanks.realmsofslop.com:27650
rem   set CENTRAL=http://127.0.0.1:5080
rem The client remembers the master server it was last started with.
setlocal
cd /d "%~dp0"

set "CONFIG=Release"
if /i "%~1"=="debug" set "CONFIG=Debug"
if not "%~1"=="" if /i not "%~1"=="debug" if /i not "%~1"=="release" (
    echo Unknown option "%~1". Usage: play_online.bat [debug^|release]
    exit /b 2
)
if not defined CENTRAL set "CENTRAL=https://tanks.realmsofslop.com"

call "%~dp0build.bat" %CONFIG%
if errorlevel 1 (
    echo Not starting the client. If a file was in use, close the game and try again.
    pause
    exit /b 1
)

set "BIN=%~dp0bin\windows-%CONFIG%"
echo Starting the %CONFIG% client on %CENTRAL%
start "TankGame client" /d "%BIN%" "%BIN%\client.exe" --central %CENTRAL% %CLIENT_ARGS%
exit /b 0
