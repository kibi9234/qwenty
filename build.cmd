@echo off
rem Qwenty build entry point. Usage: build.cmd [x64|x86|all]  (default: all)
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0build.ps1" %*
exit /b %errorlevel%
