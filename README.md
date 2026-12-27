# PadMonitor: Xiaomi Pad 5 as a second monitor

## Step 1: Get the files (one time, about 10 minutes)
1. Unzip the project and drag all of it into your GitHub repository, then click **Commit changes**.
2. Open the **Actions** tab on GitHub and wait for the green check on "Build PadMonitor V4".
3. Click that run, scroll to **Artifacts**, and download **PadMonitor-V4-Windows-Host**. Unzip it.
   It already contains the Pad app, so you don't download anything else.

## Step 2: Set up the laptop (one time)
1. Double-click **Setup.bat** and click **Yes** when Windows asks for permission.
2. Plug the Pad in with the USB-C cable. Unlock it and tap **Allow** on the USB debugging prompt.
3. The Settings window opens. Set the new display to **Extend these displays**.
Setup installs everything else for you.

## Step 3: Use it (every time)
1. Open **Pad Monitor** on the Pad.
2. Double-click **start.bat** on the laptop, press Enter for the recommended default (1280x800 at 60 Hz, Auto/Intel-first).
3. Drag windows onto the Pad's screen.

## Changing the mode or encoder
Run **start.bat** and type 2, 3 or 4 at the mode prompt (60 Hz or smaller) or 2 or 3 at the encoder prompt (Intel or Auto).

## If something goes wrong
- **Pad not found:** check the cable, unlock the Pad, and run Setup.bat again.
- **No second screen:** make sure the driver is installed and the display is set to Extend, then reconnect the cable.
- **Stutter at 120 Hz:** choose the 60 Hz mode, or select Intel Quick Sync. On hybrid laptops where the virtual display is attached to Intel UHD, Quick Sync is preferred because it uses the same GPU as capture.
