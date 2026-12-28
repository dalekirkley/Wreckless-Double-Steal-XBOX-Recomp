@echo off
rem First build, from your own disc image: setup.cmd [path to .iso]
setlocal
set "ISO=%~f1"
if "%~1"=="" set "ISO=%~dp0..\Wreckless.iso"
if not exist "%ISO%" echo Disc image not found: %ISO% & exit /b 1
cd /d "%~dp0"
python -c "import capstone" 2>nul || (echo Python or its capstone package is missing. Run: python -m pip install -r requirements.txt & exit /b 1)
echo Taking the US program from the disc image...
python tools\xiso.py "%ISO%" private\xbe --only DSTEAL_US || exit /b 1
if not exist private\xbe\DSTEAL_US.xbe echo DSTEAL_US.xbe is not on this disc & exit /b 1
echo Translating it to C...
python tools\recomp.py private/xbe/DSTEAL_US.xbe private/gen --overrides config/us.txt || exit /b 1
echo Building...
call "%~dp0build.cmd" wreckless || exit /b 1
echo Done. Start the game with play.cmd
