# Lenovo Power Tools

A small Windows tray app for switching your Lenovo laptop's charging and thermal modes.

## Download

[Download LenovoPowerTools_v1.3.exe](https://github.com/dp-sys/Lenovo-Ideapad-Tools/releases/download/1.3/LenovoPowerTools.v1.3.exe)
from the latest release, or [view all releases](https://github.com/dp-sys/Lenovo-Ideapad-Tools/releases).

![Lenovo Power Tools tray menu showing charging and thermal modes](assets/lenovo-power-tools-tray.png)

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
- Choose **Quiet**, **Balance**, or **Performance** thermal mode from the same
  menu on systems that expose Lenovo's GameZone WMI interface. Performance mode
  requires the AC adapter. This app requires administrator access and displays
  a Windows UAC prompt every time it starts; availability varies by model.
- Remembers your last selected charging mode and reapplies it when the app starts.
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

![Task Manager showing LenovoPowerTools.exe at 0% CPU and 1.1 MB memory in this snapshot](assets/resource-usage-task-manager.png)

## Install and use

1. Copy `LenovoPowerTools.exe` to a permanent folder, for example
   `C:\Program Files\Lenovo Power Tools`. Windows may ask for permission to
   copy files into Program Files. Keeping the app there helps avoid deleting it
   accidentally.
2. Run `LenovoPowerTools.exe` and approve the Windows UAC prompt. Find its
   battery icon in the taskbar corner; if it is hidden, select the **^** arrow.
3. Right-click the icon and choose a charging mode or thermal mode (**Quiet**,
   **Balance**, or **Performance**).
4. To start the app automatically when you sign in, check **Start on boot** in
   the menu. This registers a Task Scheduler logon task with highest
   privileges so the app starts automatically at sign-in without a UAC prompt.
   Uncheck **Start on boot** to turn this off.

If you move the app after enabling startup, uncheck and recheck **Start on boot**
from its new location so Windows starts the correct copy. Turn it off before
removing the app. Thermal controls use Lenovo's undocumented GameZone WMI
interface and may not be available on every model.
Lenovo's charging-control driver must be installed for charging modes to be
available.
