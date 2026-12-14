@echo off
setlocal
"%~dp0runtime\python.exe" -B "%~dp0tools\veloren\cloud_v09.py" %*
exit /b %errorlevel%
