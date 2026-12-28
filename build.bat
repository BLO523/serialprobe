@echo off
rem Build serialprobe.exe (GUI + CLI) with MSVC, static CRT, size optimized.
rem Default target is x86 (smallest single-file exe; runs on 64-bit Windows via WOW64).
rem Pass "x64" to build a native 64-bit exe instead:  build.bat x64
setlocal
cd /d "%~dp0"

set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
set "VSROOT="
if not exist "%VSWHERE%" goto :no_vs
for /f "usebackq tokens=*" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSROOT=%%i"
if not defined VSROOT goto :no_vs

set "ARCH=x86"
set "VCVARS=%VSROOT%\VC\Auxiliary\Build\vcvars32.bat"
if /i "%~1"=="x64" goto :use_x64
goto :have_vcvars
:use_x64
set "ARCH=x64"
set "VCVARS=%VSROOT%\VC\Auxiliary\Build\vcvars64.bat"
:have_vcvars
if not exist "%VCVARS%" goto :no_vcvars

call "%VCVARS%" >nul
if errorlevel 1 exit /b 1

rc /nologo /fo serialprobe.res serialprobe.rc
if errorlevel 1 exit /b 1

cl /nologo /utf-8 /O1 /Os /MT /GL /W4 /DUNICODE /D_UNICODE serialprobe.c gui.c serialprobe.res /Fe:serialprobe.exe ^
  /link /SUBSYSTEM:WINDOWS /ENTRY:mainCRTStartup /LTCG /OPT:REF /OPT:ICF ^
  /MANIFEST:EMBED /MANIFESTINPUT:serialprobe.manifest /MANIFESTUAC:"level='asInvoker' uiAccess='false'" ^
  setupapi.lib advapi32.lib comctl32.lib comdlg32.lib dwmapi.lib gdi32.lib user32.lib
if errorlevel 1 exit /b 1

del /q *.obj serialprobe.res >nul 2>nul
echo [build] OK: serialprobe.exe (%ARCH%)
exit /b 0

:no_vs
echo [build] MSVC Build Tools not found.
exit /b 1

:no_vcvars
echo [build] vcvars not found: %VCVARS%
exit /b 1
