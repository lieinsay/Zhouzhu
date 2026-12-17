@echo off
setlocal
cd /d "%~dp0..\.."
if /i "%~1"=="--visits" goto visits
set "SAMPLE=island-body-6068"
if /i "%~1"=="--phase1" set "SAMPLE=island-body-6068-phase1"
if /i "%~1"=="--phase2" set "SAMPLE=island-body-6068-phase2"
if /i "%~1"=="--phase4" set "SAMPLE=island-body-6068-phase4"
if /i "%~1"=="--phase5" set "SAMPLE=island-body-6068-phase5"
if /i "%~1"=="--phase6" set "SAMPLE=island-body-6068-phase6"
if /i "%~1"=="--hydro1" set "SAMPLE=island-body-6068-hydro1"
if /i "%~1"=="--hydro2" set "SAMPLE=island-body-6068-hydro2"
set "PKG=%CD:\=/%/build/%SAMPLE%/game/groups/6068"
set "STEADY="
if /i "%SAMPLE:~0,22%"=="island-body-6068-hydro" (
    if /i "%~2"=="--hydro-steady" set "STEADY=--hydro-steady"
    if not exist "%PKG%/watershed/island-1.zib" goto missing_hydro
    if not exist "%PKG%/watershed/island-1.hydro" goto missing_hydro
)
if not exist "build\%SAMPLE%\game\groups\6068\watershed\island-1.zib" (
    echo [错误] 未找到 %PKG%/watershed/island-1.zib，请先运行 tools\terrain-sample\prepare_body3d_game.py 并选用对应样板
    pause
    exit /b 1
)
"D:/Program Files/Godot/Godot_v4.4.1-stable_win64.exe" --path game res://terrain_review/terrain_sample.tscn -- "--terrain-package=%PKG%" %STEADY%
exit /b %errorlevel%

:missing_hydro
echo [%SAMPLE%] Missing island-1.zib or island-1.hydro. See tools\terrain-sample\README.md.
exit /b 1

:visits
"D:/Program Files/Godot/Godot_v4.4.1-stable_win64.exe" --path game --script res://terrain_review/paged_visits.gd -- "%CD:\=/%/build/island-body-6068-phase4/visits-v5/play"
exit /b %errorlevel%
