@echo off
rem Builds with the newest Visual Studio 2022 (or Build Tools) that has the C++ tools: build.cmd [target]
setlocal
set "VSW=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSW%" echo Visual Studio 2022 or its Build Tools were not found & exit /b 1
set "VS="
for /f "usebackq tokens=*" %%i in (`"%VSW%" -products * -latest -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VS=%%i"
if not defined VS echo Visual Studio is installed without its C++ tools & exit /b 1
set "PATH=%PATH%;%ProgramFiles(x86)%\Microsoft Visual Studio\Installer"
call "%VS%\VC\Auxiliary\Build\vcvars64.bat" >nul
set "N=%VS%\Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja\ninja.exe"
if not exist "%N%" echo Ninja was not found: add "C++ CMake tools for Windows" to Visual Studio & exit /b 1
cd /d "%~dp0"
if not exist build\build.ninja cmake -S . -B build -G Ninja -DCMAKE_MAKE_PROGRAM="%N%" -DCMAKE_BUILD_TYPE=Release || exit /b 1
"%N%" -C build -j %NUMBER_OF_PROCESSORS% -k 0 %*
