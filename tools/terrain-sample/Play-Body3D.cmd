@echo off
setlocal
cd /d "%~dp0..\.."
set "PKG=%CD:\=/%/build/island-body-6068/game/groups/6068"
if not exist "build\island-body-6068\game\groups\6068\watershed\island-1.zib" (
    echo [错误] 未找到 build\island-body-6068\game\groups\6068\watershed\island-1.zib，请先运行 tools\terrain-sample\prepare_body3d_game.py
    pause
    exit /b 1
)
"D:/Program Files/Godot/Godot_v4.4.1-stable_win64.exe" --path game res://terrain_review/terrain_sample.tscn -- "--terrain-package=%PKG%"
