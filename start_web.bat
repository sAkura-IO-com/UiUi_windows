@echo off
rem Starts the UiUi KitGallery web build (WebGL 2) on http://127.0.0.1:8780/ and opens it in the browser.
cd /d "%~dp0"
python script\web\build.py --serve-only --port 8780 --open
pause
