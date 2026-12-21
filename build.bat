@echo off
setlocal

where cl.exe >nul 2>nul
if errorlevel 1 (
    echo Run this from an MSVC x64 Native Tools Command Prompt.
    exit /b 1
)

where rc.exe >nul 2>nul
if errorlevel 1 (
    echo Windows Resource Compiler rc.exe was not found.
    exit /b 1
)

set "OUTPUT=LenovoPowerTools.exe"
if not "%~1"=="" set "OUTPUT=%~1"

rc.exe /nologo /fo app.res app.rc
if errorlevel 1 exit /b %errorlevel%

cl.exe /nologo /std:c++17 /O1 /MT /W4 /DUNICODE /D_UNICODE main.cpp app.res ^
    /link /OUT:"%OUTPUT%" /SUBSYSTEM:WINDOWS /MANIFEST:NO /OPT:REF /OPT:ICF ^
    shell32.lib user32.lib gdi32.lib advapi32.lib ole32.lib oleaut32.lib wbemuuid.lib taskschd.lib
if errorlevel 1 exit /b %errorlevel%

del /q app.res main.obj >nul 2>nul
echo Built %OUTPUT%
