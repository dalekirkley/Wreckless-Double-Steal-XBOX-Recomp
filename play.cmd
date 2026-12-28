@echo off
rem Plays the game from your own disc image: play.cmd [30 or 60] [path to .iso]
rem Screen mode, frame rate, resolution and effects are in the game: pause menu, Display, or the Back button in the menus.
rem Giving 30 or 60 here sets the frame rate for this run only.
setlocal
set RT_FPS=
if "%~1"=="30" set RT_FPS=30& shift
if "%~1"=="60" set RT_FPS=60& shift
set "ISO=%~f1"
if "%~1"=="" set "ISO=%~dp0..\Wreckless.iso"
if not exist "%ISO%" echo Disc image not found: %ISO% & pause & exit /b 1
if not exist "%~dp0build\wreckless.exe" echo Build it first with regen.sh & pause & exit /b 1
if not exist "%~dp0private\run" mkdir "%~dp0private\run"
cd /d "%~dp0private\run"
"%~dp0build\wreckless.exe" "%ISO%" > play.log 2>&1
if errorlevel 1 echo The game stopped. Details are in private\run\play.log & pause
