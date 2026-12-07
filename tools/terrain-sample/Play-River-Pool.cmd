@echo off
setlocal
set "river_variant=receiver"
if /i "%~1"=="coarse" set "river_variant=coarse"
if /i "%~1"=="fine" set "river_variant=fine"
if /i "%~1"=="receiver" set "river_variant=receiver"
if /i "%~1"=="revised" set "river_variant=revised"
"%LOCALAPPDATA%\venvs\skyisle\Scripts\python.exe" -B -X utf8 "%~dp0game_review.py" --review "%~dp0river-review-paths.json" --variant "%river_variant%"
if errorlevel 1 pause
