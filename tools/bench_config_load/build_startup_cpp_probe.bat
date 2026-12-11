@echo off
setlocal
set "GCC=C:\MinGW\bin\gcc.exe"
set "SRC=%~dp0startup_cpp_probe.c"
set "OUT=%~dp0..\..\build\generated\startup_cpp_probe.dll"
set "GAME=E:\YZST\startup_cpp_probe.dll"
if not exist "%GCC%" (
  echo [ERROR] gcc not found: %GCC%
  exit /b 1
)
"%GCC%" -m32 -O2 -shared -o "%OUT%" "%SRC%" -I"%~dp0..\..\common" -static-libgcc
if errorlevel 1 exit /b 1
copy /Y "%OUT%" "%GAME%" >nul
echo [OK] %OUT%
echo [OK] %GAME%
endlocal
