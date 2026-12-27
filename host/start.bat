@echo off
title PadMonitor - Laptop Host
color 0B
cd /d "%~dp0"
if exist "C:\platform-tools\adb.exe" set "PATH=C:\platform-tools;%PATH%"

adb start-server >nul 2>&1
adb forward tcp:27183 tcp:27183 >nul 2>&1

echo.
echo  Choose the mode for the Pad:
echo    1) 2560x1600 @ 120 Hz  (native, default)
echo    2) 2560x1600 @ 60 Hz
echo    3) 1920x1200 @ 120 Hz
echo    4) 1280x800 @ 60 Hz
set /p M=Mode [1]: 
if "%M%"=="" set M=1
set W=2560& set H=1600& set F=120
if "%M%"=="2" set F=60
if "%M%"=="3" (set W=1920& set H=1200& set F=120)
if "%M%"=="4" (set W=1280& set H=800& set F=60)

echo.
echo  Choose the encoder:
echo    1) NVIDIA NVENC  (default, uses the RTX GPU)
echo    2) Intel Quick Sync
echo    3) Auto
set /p E=Encoder [1]: 
if "%E%"=="" set E=1
set ENC=nvenc
if "%E%"=="2" set ENC=intel
if "%E%"=="3" set ENC=auto

if not exist "PadMonitorHost.exe" (
    echo [!] PadMonitorHost.exe not found. Extract the whole bundle first.
    pause
    exit /b 1
)

"PadMonitorHost.exe" --width %W% --height %H% --fps %F% --bitrate 40000 --encoder %ENC%
pause
