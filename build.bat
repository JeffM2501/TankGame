@echo off
rem Builds TankGame with MSVC.
rem First generates the solution with tools\bootstrap.py (building the
rem vendored SDL3 with CMake the first time), then builds it with MSBuild.
rem
rem Usage: build.bat [debug^|release^|all] [rebuild] [test]
rem   debug    (default) bin\windows-Debug
rem   release  bin\windows-Release
rem   all      both
rem   rebuild  clean build instead of an incremental one
rem   test     run the unit tests after building
setlocal
cd /d "%~dp0"

set "CONFIGS=Debug"
set "TARGET=Build"
set "RUNTESTS="
:args
if "%~1"=="" goto argsdone
if /i "%~1"=="debug"   set "CONFIGS=Debug"         & shift & goto args
if /i "%~1"=="release" set "CONFIGS=Release"       & shift & goto args
if /i "%~1"=="all"     set "CONFIGS=Debug Release" & shift & goto args
if /i "%~1"=="rebuild" set "TARGET=Rebuild"        & shift & goto args
if /i "%~1"=="test"    set "RUNTESTS=1"            & shift & goto args
echo Unknown option "%~1".
echo Usage: build.bat [debug^|release^|all] [rebuild] [test]
exit /b 2
:argsdone

rem Find MSBuild through vswhere (installed with Visual Studio).
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" goto novs
set "MSBUILD="
for /f "usebackq delims=" %%i in (`"%VSWHERE%" -latest -prerelease -products * -requires Microsoft.Component.MSBuild -find MSBuild\**\Bin\MSBuild.exe`) do if not defined MSBUILD set "MSBUILD=%%i"
if not defined MSBUILD goto novs

rem Python runs the bootstrap (SDL3 + Premake).
set "PYTHON=python"
where python >nul 2>nul || set "PYTHON=py -3"

echo === Generating the Visual Studio solution
%PYTHON% tools\bootstrap.py || goto failed

rem Visual Studio 2026 makes TankGame.slnx; 2022 makes TankGame.sln.
set "SOLUTION=build\TankGame.slnx"
if not exist "%SOLUTION%" set "SOLUTION=build\TankGame.sln"

for %%c in (%CONFIGS%) do (
    echo === Building %%c
    "%MSBUILD%" "%SOLUTION%" /t:%TARGET% /p:Configuration=%%c /p:Platform=x64 /m:1 /v:minimal /nologo || goto failed
    if defined RUNTESTS (
        echo === Testing %%c
        pushd bin\windows-%%c
        .\tests.exe || (popd & goto failed)
        popd
    )
)

echo.
echo Build succeeded: %CONFIGS%. Binaries are in bin\windows-^<config^>.
exit /b 0

:novs
echo Visual Studio with the C++ workload (MSBuild) was not found.
exit /b 1

:failed
echo.
echo Build FAILED.
exit /b 1
