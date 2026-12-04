@echo off
setlocal
cd /d "%~dp0"
where cl.exe >nul 2>nul
if errorlevel 1 (
  if not exist "%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe" goto missing
  for /f "usebackq tokens=*" %%i in (`"%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSROOT=%%i"
  if not defined VSROOT goto missing
)
if defined VSROOT call "%VSROOT%\VC\Auxiliary\Build\vcvars64.bat"
where cl.exe >nul 2>nul
if errorlevel 1 goto missing
if not defined WindowsSdkDir goto missing
if not defined WindowsSDKVersion goto missing
if not exist "%WindowsSdkDir%Include\%WindowsSDKVersion%cppwinrt\winrt\Windows.Graphics.Capture.h" goto sdkmissing
if not exist bin mkdir bin
cl.exe /nologo /std:c++17 /EHsc /O2 /MT /utf-8 /DUNICODE /D_UNICODE /D_WIN32_WINNT=0x0A00 /DWINVER=0x0A00 /I"%WindowsSdkDir%Include\%WindowsSDKVersion%cppwinrt" src\main.cpp /Fo:bin\main.obj /Fe:bin\VectorBlur.exe /link /SUBSYSTEM:WINDOWS d3d11.lib dxgi.lib d3dcompiler.lib windowsapp.lib user32.lib shell32.lib ole32.lib
if errorlevel 1 goto fail
copy /y src\blur.hlsl bin\blur.hlsl >nul
if errorlevel 1 goto fail
echo Build complete: bin\VectorBlur.exe
if /i "%~1"=="--no-pause" exit /b 0
pause
exit /b 0
:missing
echo Install Visual Studio 2022 Build Tools with Desktop development with C++ and Windows 11 SDK.
goto fail
:sdkmissing
echo Windows SDK C++/WinRT headers were not found. Install Windows 11 SDK in Visual Studio Installer.
:fail
echo Build failed. No new working executable is confirmed.
if /i not "%~1"=="--no-pause" pause
exit /b 1
