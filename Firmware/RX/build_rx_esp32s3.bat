@echo off
cd /d %~dp0
idf.py set-target esp32s3
if errorlevel 1 exit /b %errorlevel%
idf.py build
