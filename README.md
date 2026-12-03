# SyberiaVR

A Windows OpenXR mod for **Syberia – Remastered**. It renders both eyes through the game's HDRP renderer within the same game frame, with headset position, rotation, and per-eye projections.

- Switch between first person and the game's original scene camera. Scripted actions and object close-ups can take over the camera automatically.
- Play with the game's keyboard, mouse, or gamepad controls. In first person, the left stick walks and the right stick turns smoothly.
- Use menus, inventory, and item-placement views in the headset. F3 opens a virtual screen for the desktop view.
- NVIDIA RTX users can cycle DLSS presets in game. A headset label shows the applied preset and both resolutions.

## Download and launch

1. Download `SyberiaVR-0.1.0.zip` from [Releases](https://github.com/farmerarmor/SyberiaVR/releases) and extract it to a writable folder.
2. Connect your headset and start your OpenXR runtime. Install the [Microsoft Visual C++ x64 Redistributable](https://learn.microsoft.com/en-us/cpp/windows/latest-supported-vc-redist?view=msvc-170) if needed.
3. Close Syberia. Run `Launch Syberia VR.cmd` and enter the path to `SyberiaHD.exe`. You can also drag the executable onto the script.
4. Wait for the mod to load, then load your save. Press **F2** or **L3** while looking forward to recenter.

The mod runs from the extracted folder. For ordinary desktop play, launch Syberia from your game library as usual.

**Compatibility** is limited to the tested GOG x64 build and Direct3D 11. The launcher checks the game executable, UnityPlayer, GameAssembly, and IL2CPP metadata. Oculus OpenXR was tested. The tested game executable SHA-256 is `D0D1ED7DEC8AD205A20F5B065D1AB21AEA119B80734EEF7719139F737DAF763C`.

## Controls

| Input | Action |
| --- | --- |
| F2 or L3 | Recenter the headset |
| F5 or R3 | Switch between first person and the original camera |
| F3 | Toggle the desktop view inside the headset |
| Shift+F3 | Cycle DLSS Quality, Balanced, Performance, and Ultra Performance |
| Ctrl+F3 | Toggle DLSS at the selected preset |
| Ctrl+F10 | Toggle the gameplay shortcut icons |
| F4 | Save the current eye images locally |
| F8 | Toggle depth of field |
| F11 | Toggle the fog-card fix |

DLSS starts in Quality mode. The game uses native rendering when DLSS is unavailable.

## Settings

Edit `SyberiaVR.ini` beside the mod DLL and relaunch.

- `[Render] ResolutionPercent` scales the runtime's recommended output resolution. `100` uses that recommendation.
- `[FirstPerson] Enabled` sets the starting camera. `SmoothTurnDegreesPerSecond` sets the right-stick turning speed.
- `[DLSS] Enabled` sets the startup state. `Quality` selects `0` Performance, `1` Balanced, `2` Quality, or `3` Ultra Performance.
- The `Disable...` entries under `[Render]` control the optional post effects in stereo. Set a value to `0` to restore that effect.

The included shader profile handles three known stereo artifacts. Run `Shader Hunter.cmd` while the mod is running to open the optional shader controls. With Num Lock on, **Num1** resets usage counts, **Num4/Num6** preview shaders, **Num5** toggles the selection, and **Num8** undoes a change. **Num9** flags an effect. Use the panel's save button to keep flagged shader identities across launches.

For updates, extract to a fresh folder and copy any settings you want to keep. To remove the mod, close Syberia and remove the extracted mod folder.

## Build from source

Use Visual Studio 2022 with the Desktop development with C++ workload, the Windows SDK, CMake 3.24 or newer, and Python 3 for OpenXR header generation. Check out the OpenXR and NVIDIA DLSS SDK revisions listed in the [dependency notes](THIRD-PARTY.md).

```powershell
cmake -S . -B build -G "Visual Studio 17 2022" -A x64 `
    -DOPENXR_SDK_SOURCE="C:/SDKs/OpenXR-SDK-Source" -DSYBERIAVR_DLSS_SDK_DIR="C:/SDKs/DLSS"
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
.\scripts\package.ps1
```

The SDK checkout supplies `include/`, `lib/Windows_x86_64/x64/nvsdk_ngx_d.lib`, and `lib/Windows_x86_64/rel/nvngx_dlss.dll`. The built payload is under `build/bin/Release`. The package script writes the release ZIP and a SHA-256 sidecar under `dist`.
