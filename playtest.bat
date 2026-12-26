@echo off
rem Starts a local server with bots in its own console, then a client connected to it.
rem
rem Usage: playtest.bat [ffa^|tdm^|ctf] [bots] [map] [debug^|release]
rem   Defaults: ctf, 7 bots, twin_bases, release.
rem   Examples: playtest.bat
rem             playtest.bat tdm 11
rem             playtest.bat ffa 5 proving_ground debug
rem
rem Extra flags go through environment variables, for example:
rem   set SERVER_ARGS=--time-limit 5 --friendly-fire
rem   set CLIENT_ARGS=--preset sniper
rem   set PORT=27651
rem Close the server console (or press Ctrl+C in it) to stop the server.
setlocal
cd /d "%~dp0"

set "MODE=ffa"
set "BOTS=2"
set "MAP=twin_bases"
set "CONFIG=Release"
if not "%~1"=="" set "MODE=%~1"
if not "%~2"=="" set "BOTS=%~2"
if not "%~3"=="" set "MAP=%~3"
if /i "%~4"=="debug" set "CONFIG=Debug"
if not defined PORT set "PORT=27650"

if /i not "%MODE%"=="ffa" if /i not "%MODE%"=="tdm" if /i not "%MODE%"=="ctf" (
    echo Unknown mode "%MODE%": use ffa, tdm or ctf.
    exit /b 2
)

set "BIN=%~dp0bin\windows-%CONFIG%"
if not exist "%BIN%\server.exe" goto notbuilt
if not exist "%BIN%\client.exe" goto notbuilt

set "PLAYER=%USERNAME%"
if not defined PLAYER set "PLAYER=player"

echo Starting the %CONFIG% server: %MODE% on %MAP% with %BOTS% bots, port %PORT%
start "TankGame server - %MODE% on %MAP%" /d "%BIN%" cmd /k .\server.exe --port %PORT% --map %MAP% --mode %MODE% --bots %BOTS% %SERVER_ARGS%

rem Give the server a moment to load the map and start listening.
ping -n 3 127.0.0.1 >nul

echo Starting the client as "%PLAYER%"
start "TankGame client" /d "%BIN%" "%BIN%\client.exe" --connect 127.0.0.1:%PORT% --name "%PLAYER%" %CLIENT_ARGS%
exit /b 0

:notbuilt
echo %CONFIG% binaries not found in bin\windows-%CONFIG%. Run: build.bat %CONFIG%
exit /b 1
