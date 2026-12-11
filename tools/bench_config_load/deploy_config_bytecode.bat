@echo off
setlocal
cd /d "%~dp0"

set "PYTHON=E:\msys64\mingw64\bin\python.exe"
set "LUAC32_EXE=%~dp0..\..\..\Lua_5_1_4\src\luac32.exe"

if not exist "%LUAC32_EXE%" (
  echo [ERROR] luac32.exe missing: %LUAC32_EXE%
  exit /b 1
)
if not exist "%PYTHON%" (
  echo [ERROR] python missing: %PYTHON%
  exit /b 1
)

echo === deploy config bytecode to E:\YZST ===
"%PYTHON%" "%~dp0deploy_config_bytecode.py"
exit /b %ERRORLEVEL%
