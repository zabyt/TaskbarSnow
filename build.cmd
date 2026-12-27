@echo off
setlocal
cd /d "%~dp0"
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" goto :novs
for /f "usebackq delims=" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VS=%%i"
if not defined VS goto :novs
set "VSCMD_ARG_TGT_ARCH="
set "VSCMD_ARG_HOST_ARCH="
set "__VSCMD_PREINIT_PATH="
set "PATH=%SystemRoot%\system32;%SystemRoot%;%SystemRoot%\System32\Wbem"
set "INCLUDE="
set "LIB="
set "LIBPATH="
call "%VS%\VC\Auxiliary\Build\vcvars64.bat" -vcvars_ver=14.44 >nul
cl /nologo /std:c++17 /O2 /MT /EHsc /utf-8 /Zi /W3 /DUNICODE /D_UNICODE main.cpp /Fe:TaskbarSnow.exe /link /SUBSYSTEM:WINDOWS /DEBUG /OPT:REF /OPT:ICF
if errorlevel 1 (echo. & echo Build failed. & pause & exit /b 1)
echo.
echo Built TaskbarSnow.exe
pause
exit /b 0
:novs
echo Install "Visual Studio Build Tools" with the "Desktop development with C++" workload, then run this again.
pause
exit /b 1
