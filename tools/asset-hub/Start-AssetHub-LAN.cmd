@echo off
chcp 65001 >nul
cd /d "%~dp0..\.."
python tools\asset-hub\server.py --network-address 10.144.144.3 --allow-network 10.144.144.0/24
pause
