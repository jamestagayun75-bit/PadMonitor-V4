# PadMonitor one-click setup: checks the laptop, installs adb, guides the driver install, installs the Pad app.
$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
Set-Location $here

function Step($t) { Write-Host "`n==> $t" -ForegroundColor Cyan }
function Ok($t)   { Write-Host "    OK: $t" -ForegroundColor Green }
function Note($t) { Write-Host "    $t" -ForegroundColor Yellow }

Write-Host "PadMonitor setup - takes about 5 minutes." -ForegroundColor White

# ---- 1. adb (talks to the Pad over USB)
Step "1/4  Android tools (adb)"
$adb = (Get-Command adb -ErrorAction SilentlyContinue).Source
if (-not $adb) {
    $adb = 'C:\platform-tools\adb.exe'
    if (-not (Test-Path $adb)) {
        $zip = Join-Path $env:TEMP 'platform-tools.zip'
        Invoke-WebRequest 'https://dl.google.com/android/repository/platform-tools-latest-windows.zip' -OutFile $zip
        Expand-Archive $zip -DestinationPath 'C:\' -Force
    }
}
Ok "adb ready"

# ---- 2. Virtual display driver (creates the second screen)
Step "2/4  Virtual second-screen driver"
$driver = Get-PnpDevice -Class Display -ErrorAction SilentlyContinue |
    Where-Object { $_.FriendlyName -match 'Virtual|Indirect|IddSample' }
if ($driver) {
    Ok "driver found: $($driver[0].FriendlyName)"
} else {
    Note "The driver is not installed yet. Do this now:"
    Note "  1. A browser page opens. Under the newest release, download the Virtual Driver Control file (.zip or .exe)."
    Note "  2. Extract it if it is a zip, then right-click 'Virtual Driver Control' and choose Run as administrator."
    Note "  3. Click Install driver (accept any Windows prompt)."
    Note "  4. Under Displays, add a display: 2560 x 1600 at 120 Hz (and 60 Hz if you want it)."
    Start-Process 'https://github.com/VirtualDrivers/Virtual-Display-Driver/releases'
    Read-Host "When the driver is installed and the display is added, press Enter here"
    $driver = Get-PnpDevice -Class Display -ErrorAction SilentlyContinue |
        Where-Object { $_.FriendlyName -match 'Virtual|Indirect|IddSample' }
    if ($driver) { Ok "driver found" } else { Note "Driver not detected yet. Continuing; check Device Manager > Display adapters." }
}

# ---- 3. Pad app
Step "3/4  PadMonitor app on the Xiaomi Pad 5"
& $adb start-server | Out-Null
$connected = (& $adb devices) | Where-Object { $_ -match '\tdevice$' }
$apk = Get-ChildItem $here -Filter '*.apk' | Select-Object -First 1
if (-not $connected) {
    Note "Pad not found. Plug it in with the USB-C cable, unlock it, and tap ALLOW on the USB debugging prompt."
    Note "Then run Setup.bat again to install the app. The other steps are already done."
} elseif ($apk) {
    & $adb install -r $apk.FullName | Out-Null
    Ok "app installed on the Pad"
} else {
    Note "No app file found next to Setup.bat. Install the Pad app manually."
}

# ---- 4. Display setting
Step "4/4  Turn on the second screen"
Start-Process 'ms-settings:display'
Note "In the Settings window that opened: pick the new display (Virtual Display Driver) and set Multiple displays to 'Extend these displays'."

Write-Host "`nSetup complete." -ForegroundColor Green
$go = Read-Host "Start the connection now? (Y/N)"
if ($go -match '^[Yy]') { Start-Process (Join-Path $here 'start.bat') }
