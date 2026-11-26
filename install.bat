@echo off
REM XPU-TOP installer wrapper (Windows) - runs install.ps1 next to this file.
REM   install.bat              install for the current user and add it to PATH
REM   install.bat -Uninstall   remove it again
REM Copyright 2026 Circulus Inc
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0install.ps1" %*
exit /b %errorlevel%
