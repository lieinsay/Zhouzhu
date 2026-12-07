@echo off
"%LOCALAPPDATA%\venvs\skyisle\Scripts\python.exe" -B -X utf8 "%~dp0prepare_island_review.py" --play
if errorlevel 1 pause
