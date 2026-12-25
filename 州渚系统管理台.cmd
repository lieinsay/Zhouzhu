@echo off
setlocal
cd /d "%~dp0"
chcp 65001 >nul
python -X utf8 tools\system-hub\hub.py open
if errorlevel 1 pause
