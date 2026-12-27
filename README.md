# ❄️ Taskbar Snow

Turn your Windows desktop into a little winter scene. Taskbar Snow is a lightweight, native C++ overlay that lets snow collect on the taskbar and visible window edges—then lets you brush it, roll it, throw snowballs, and watch the weather change.

It uses Direct3D 11 for rendering and DirectComposition for the transparent desktop overlay. There are no third-party runtime packages to install.

## Highlights

- Animated snowfall, wind, blizzards, rain, and freezing rain
- Snow that accumulates on surfaces, drifts, melts, and can avalanche
- Snowballs you can gather from loose snow, roll along a surface, drag, and throw
- Colliding snowballs, snowmen, splashes, and other small weather effects
- Adjustable snowfall, wind, realism, and weather presets
- Optional day/night lighting, moonlight, aurora, reduced motion, and battery-saver mode
- Pause, clear, undo/redo, save/load a snow scene, and check estimated snow depth
- Optional screenshots and interaction replay
- A system-tray menu and global keyboard shortcuts

## Controls

| Input | Action |
| --- | --- |
| `Ctrl` + `Alt` + `S` | Open the settings menu |
| `Ctrl` + `Alt` + `Q` | Quit |
| Move the pointer across loose snow | Brush snow together to form a snowball |
| Move the pointer behind a resting snowball | Push and roll it along the surface |
| Left-drag a snowball | Grab and throw it; the recent drag direction sets the throw |
| Right-click a snowball | Smash it |
| Left- or right-click the tray icon | Open the settings menu |

The menu includes snowfall and wind levels, direction, precipitation, weather presets, realism quality, motion and battery options, scene save/load, pause, clear, and quit. Some visual effects and weather modes are optional and can be disabled from the menu.

## Build

### Requirements

- Windows with the Direct3D 11 and DirectComposition components of the Windows SDK
- Visual Studio 2022 or Visual Studio Build Tools with **Desktop development with C++** and the x64 compiler
- The MSVC v14.44 toolset, which the included build script explicitly requests

### Build from source

1. Open a **x64 Native Tools Command Prompt for Visual Studio** or a regular command prompt with the Visual Studio C++ tools installed.
2. From this directory, run:

   ```bat
   build.cmd
   ```

3. The script builds the Release-style x64 executable as `TaskbarSnow.exe` in this directory. Press a key when prompted to close the build script.

The script locates the latest Visual Studio installation with the required C++ tools and invokes MSVC with C++17 and optimization enabled. If it reports that Visual Studio is missing, install the workload above and retry. If the requested 14.44 compiler toolset is not installed, add that MSVC toolset through the Visual Studio Installer.

## Run

Run `TaskbarSnow.exe`. The snow overlay and tray icon start automatically. Use the tray menu or shortcuts above to change settings, pause the scene, or exit. A second launch closes the older instance.

## Notes and limitations

- This is a Windows desktop application; it is not a cross-platform screensaver or a taskbar modification.
- The overlay depends on Windows desktop composition and a working Direct3D 11 device. It attempts to fall back to the software WARP renderer if hardware device creation fails, but that may be slower.
- Full-screen foreground applications are treated specially, and Windows, DPI settings, multi-monitor layouts, drivers, and desktop composition can affect how the overlay appears.
- Visual quality and resource use vary with display resolution and selected particle/quality settings. Use **Battery saver**, **Reduce motion**, or a lower realism setting if desired. No universal frame-rate or power-use guarantee is made.
- Scene files and other generated data are stored by the application in its per-user application-data folder; they are not part of the source tree.
- Hotkeys are global and may be unavailable if another application has already registered the same combination.

## Project files

- `main.cpp` — application, simulation, shaders, and Windows integration
- `TaskbarSnow.vcxproj` — Visual Studio project
- `build.cmd` — command-line MSVC build script
