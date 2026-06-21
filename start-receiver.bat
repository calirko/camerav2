@echo off
REM Launcher for the camerav2 UDP->MJPEG receiver (for ETVR).
REM Double-clicked from the Desktop shortcut; window stays open so logs are visible
REM and Ctrl+C / closing the window stops the receiver.
cd /d "%~dp0"
title camerav2 receiver
python3-64.exe receiver.py
echo.
echo receiver exited. Press any key to close.
pause >nul
