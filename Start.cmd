@echo off
setlocal
cd /d "%~dp0"
if not exist bin\VectorBlur.exe (
  call Build.cmd --no-pause
  if errorlevel 1 (
    pause
    exit /b 1
  )
)
start "VectorBlur" "%~dp0bin\VectorBlur.exe"
