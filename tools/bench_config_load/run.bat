@echo off
setlocal
cd /d "%~dp0"

set "LUA_EXE=%~dp0..\..\..\Lua_5_1_4\src\lua.exe"
set "LUAC_EXE=%~dp0..\..\..\Lua_5_1_4\src\luac.exe"

if not exist "%LUA_EXE%" (
  echo [ERROR] lua.exe not found:
  echo   %LUA_EXE%
  echo Build Lua 5.1.4 first, or set LUA_EXE to your lua.exe path.
  exit /b 1
)
if not exist "%LUAC_EXE%" (
  echo [ERROR] luac.exe not found:
  echo   %LUAC_EXE%
  echo Build Lua 5.1.4 luac first.
  exit /b 1
)

echo Using lua:  %LUA_EXE%
echo Using luac: %LUAC_EXE%
set "LUAC_EXE=%LUAC_EXE%"

echo.
echo === Step 1: compile stripped bytecode ===
"%LUA_EXE%" compile_bytecode.lua
if errorlevel 1 (
  echo [X] compile_bytecode failed
  exit /b 1
)

echo.
echo === Step 2: bench source vs bytecode ===
"%LUA_EXE%" bench_config_load.lua
exit /b %ERRORLEVEL%
