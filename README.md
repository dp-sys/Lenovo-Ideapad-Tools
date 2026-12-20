# Lenovo Power Tools

A small Windows tray app for switching your Lenovo laptop's charging mode.

## Download

[Download LenovoPowerTools.exe](https://github.com/dp-sys/Lenovo-Ideapad-Tools/releases/latest/download/LenovoPowerTools.exe)
from the latest release, or [view all releases](https://github.com/dp-sys/Lenovo-Ideapad-Tools/releases).

![Lenovo Power Tools tray menu](assets/lenovo-power-tools-tray.png)

## Laptop compatibility

- **Tested on:** Lenovo IdeaPad Gaming 3 15IHU6, machine type 82K1, model
  82K101B6IN.
- **Other Lenovo laptops:** not yet verified. The laptop must have a compatible
  Lenovo charging-control driver. Support can vary by model and firmware.
- **Windows:** 64-bit Windows 10 or 11.

This app uses an undocumented Lenovo interface. Check that the mode shown here
matches Lenovo Vantage, and stop using the app if they disagree.

## Features

- Choose **Normal charging**, **Rapid charging**, or **Conservation mode** from
  the tray icon's right-click menu.
- Rapid charging is disabled while Conservation mode is on.
- Remembers your last selected mode and reapplies it when the app starts.
- **Start on boot** adds or removes a startup entry for your Windows account.
- Recreates its tray icon if Explorer restarts.

## Low resource use

Designed to stay in the system tray 24/7 with a small memory footprint. It uses
native C++ and Windows APIs, has no heavy runtime, and does not poll the battery
or run a periodic timer. While idle it waits for Windows messages, so CPU usage
is typically **0% in Task Manager** (a brief CPU wake-up can occur when you open
the menu, change a mode, or Windows resumes). Actual RAM and CPU readings vary
with Windows and the way Task Manager measures them; a specific memory amount
is not guaranteed.

## Install and use

1. Copy `LenovoPowerTools.exe` to a permanent folder, for example
   `C:\Program Files\Lenovo Power Tools`. Windows may ask for permission to
   copy files into Program Files. Keeping the app there helps avoid deleting it
   accidentally.
2. Run `LenovoPowerTools.exe`. Find its battery icon in the taskbar corner; if
   it is hidden, select the **^** arrow.
3. Right-click the icon and choose a charging mode.
4. To start the app automatically when you sign in, check **Start on boot** in
   the menu. Uncheck it to turn this off. This setting is per Windows account
   and does not require administrator rights.

If you move the app after enabling startup, uncheck and recheck **Start on boot**
from its new location so Windows starts the correct copy. Turn it off before
removing the app. Running the app does not require administrator rights.
Lenovo's charging-control driver must be installed for charging modes to be
available.
