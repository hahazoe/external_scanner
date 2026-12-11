@echo off
setlocal
cd /d "%~dp0"
set "PYTHON=E:\msys64\mingw64\bin\python.exe"
"%PYTHON%" "%~dp0restore_official_bc_backup.py" %*
exit /b %ERRORLEVEL%
