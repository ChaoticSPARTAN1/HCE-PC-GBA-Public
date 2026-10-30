@echo off
rem HCE+PC GBA owned-media installer (GUI). Needs Python 3 with Pillow and numpy.
cd /d "%~dp0.."
python -B -m installer %*
if errorlevel 1 pause
