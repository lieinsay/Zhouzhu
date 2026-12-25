@echo off
setlocal
cd /d "%~dp0..\.."
chcp 65001 >nul

set "PORT=4194"
set "PKG="

if not exist "build\island-body-6068-hydro2\game\groups\6068\watershed\island-1.zib" goto check_p1
if not exist "build\island-body-6068-hydro2\game\groups\6068\watershed\island-1.hydro" goto check_p1
set "PKG=%CD:\=/%/build/island-body-6068-hydro2/game/groups/6068"
goto found_pkg

:check_p1
if not exist "build\p1-review-20261224\all\watershed\island-1.zib" goto missing_pkg
if not exist "build\p1-review-20261224\all\watershed\island-1.hydro" goto missing_pkg
set "PKG=%CD:\=/%/build/p1-review-20261224/all"
goto found_pkg

:missing_pkg
echo [错误] 未找到 6068-1 四件套数据包（watershed\island-1.zib 与 watershed\island-1.hydro）。
echo        请确认以下任一路径已就绪：
echo          1. build\island-body-6068-hydro2\game\groups\6068
echo          2. build\p1-review-20261224\all
pause
exit /b 1

:found_pkg
set "GODOT_EXE=%GODOT_BIN%"
if "%GODOT_EXE%"=="" set "GODOT_EXE=D:\Program Files\Godot\Godot_v4.4.1-stable_win64.exe"
if /i "%GODOT_EXE%"=="echo" goto run_godot
if exist "%GODOT_EXE%" goto run_godot

echo [错误] 未找到 Godot 可执行文件：%GODOT_EXE%
echo        可通过环境变量 GODOT_BIN 指定 Godot 4.4 路径。
pause
exit /b 1

:run_godot
echo [启动] 6068-1 纯容器液态水零旧水样板
echo        数据包：%PKG%
echo        只读观察口：http://127.0.0.1:%PORT%
if /i "%GODOT_EXE%"=="echo" (
    echo "%GODOT_EXE%" --path game res://container_water_sample/sample_6068.tscn -- "--terrain-package=%PKG%" "--live-port=%PORT%" %*
    exit /b 0
)
"%GODOT_EXE%" --path game res://container_water_sample/sample_6068.tscn -- "--terrain-package=%PKG%" "--live-port=%PORT%" %*
set "RC=%errorlevel%"
if not "%RC%"=="0" (
    echo [错误] 样板启动或运行失败，退出码：%RC%
    pause
)
exit /b %RC%
