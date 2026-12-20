# Lenovo IdeaPad Charging Tray

A small native Win32 tray utility for selecting Normal, Rapid Charge, and
Conservation modes through Lenovo's `\\.\EnergyDrv` device.

## Important hardware warning

The Lenovo EnergyDrv IOCTL (`0x831020F8`) and command values used here are
reverse-engineered community findings, not a Lenovo-published interface. Their
behavior is not confirmed for every IdeaPad model or firmware. The app first
reads and decodes the device state. It will not issue charging-mode commands
unless the driver responds with a recognized state. Compare the reported state
with Lenovo Vantage on this exact laptop before relying on mode changes.
The 82K101B6IN has not been verified by the cited community implementations.
The IOCTL and transition sequence follow public implementations such as
[LenovoController's BatteryFeature](https://github.com/csvancea/LenovoController/blob/master/source/Features/BatteryFeature.cs);
that is evidence of prior use, not a guarantee of compatibility with this
model.

The app does not request administrator privileges. If Windows denies access to
the driver, it reports the Win32 error rather than trying to elevate itself.

## Build

Install Visual Studio Build Tools with the **Desktop development with C++**
workload, then run `build.bat` from an **x64 Native Tools Command Prompt**.
The output is `LenovoIdeaPadChargingTray.exe`.

## Use

Start the executable. Right-click its tray icon to select a mode or exit. The
selected mode is saved under the current user's registry settings and reapplied
once on the next launch, but only after a valid state has been read from the
driver. Rapid Charge is disabled while Conservation mode is active.

The app refreshes the hardware state when its menu opens and after Windows
resumes; it does not poll while idle. It recreates the tray icon when Explorer
restarts. It uses the version-4 tray callback format and explicitly enables
the standard hover tooltip. It does not configure automatic startup.

## Local verification checklist

1. Start the app and check that its tray tooltip reports the same mode as
   Lenovo Vantage. If the driver is unavailable or the state is unrecognized,
   the mode controls remain disabled.
2. Test Normal to Rapid Charge and back, confirming each resulting state in Lenovo
   Vantage.
3. Switch from Rapid Charge to Conservation. Confirm Conservation is active
   and Rapid Charge is disabled in the tray menu.
4. Switch from Conservation to Normal, then to Rapid Charge.
5. Restart the app and verify that it restores the last successfully selected
   mode.

The battery protocol is undocumented; stop testing if the app and Lenovo
Vantage disagree. No firmware or driver is installed or modified by this app.