@echo off
cd /d %~dp0
idf.py set-target esp32
if errorlevel 1 exit /b %errorlevel%
idf.py build
