@echo off
setlocal
call "D:\Games\VSBuildTools\VC\Auxiliary\Build\vcvars64.bat" >nul
if errorlevel 1 (echo VCVARS_FAILED & exit /b 1)
if not exist "D:\KimiData\run" mkdir "D:\KimiData\run"
if "%~1"=="" (set "OUT=D:\KimiData\run\LightTouchEmu.exe") else (set "OUT=%~1")
cl /nologo /std:c++20 /O2 /MT /EHsc /utf-8 /DUNICODE /D_UNICODE ^
   /Fo"D:\KimiData\host\main.obj" ^
   "D:\KimiData\host\main.cpp" ^
   /Fe"%OUT%" ^
   /link /SUBSYSTEM:WINDOWS user32.lib gdi32.lib gdiplus.lib ole32.lib comdlg32.lib shell32.lib dwmapi.lib advapi32.lib shlwapi.lib ws2_32.lib
if errorlevel 1 (echo BUILD_FAILED & exit /b 1)
echo BUILD_OK %OUT%
