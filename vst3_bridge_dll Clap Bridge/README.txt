# Universal CLAP & VST3 to VST2 Bridge (Windows XP / Win32)

A lightweight, single-hop C++ **VST 2.4 wrapper** that hosts modern **CLAP (`.clap`)** and **VST 3.6.6 (`.vst3`)** instruments and audio effects inside legacy VST2-only DAWs (such as Ableton Live 9 on Windows XP).

Built with **Visual Studio 2010 Pro (`v100` toolset)** using pure Win32 APIs and zero external UI framework dependencies.

---

## Features

- **Dual Format Hosting:** Loads both `.clap` and `.vst3` binaries from a single `"Load Plugin..."` file dialog.
- **Instrument & Audio FX Modes:** Compile as either a MIDI Instrument (`IS_FX_BRIDGE 0`) or an Audio Effect (`IS_FX_BRIDGE 1`) from the same source file.
- **Native Win32 GUI Embedding:** Hosts native `CLAP_WINDOW_API_WIN32` and VST3 `kPlatformTypeHWND` plugin editors directly inside the bridge window.
- **Automatic 64-Slider Fallback:** If a `.clap` or `.vst3` plugin does not provide a custom GUI, the bridge automatically generates up to 64 native Win32 trackbar sliders mapped to host automation.
- **Zero-Click `.ini` Auto-Load:** Place a `.ini` file with the same filename next to the bridge DLL (e.g., `MySynth.dll` + `MySynth.ini`) containing the full path to a `.clap` or `.vst3` binary on line 1 to auto-load it on startup.
- **Windows XP Compatibility Diagnostics:** Reports clear Win32 `LoadLibraryA` error codes (such as `Error 127` when a third-party binary requires Windows 7+ kernel exports).

---

## Repository Structure

```text
Universal-CLAP-VST3-to-VST2-Bridge/
├── .gitignore
├── README.md
├── src/
│   └── main.cpp                  # Universal VST2 -> CLAP & VST3 bridge implementation
├── examples/
│   └── ClapSawDemoXP.cpp         # VS 2010 / Windows XP backport of Surge's Clap Saw Demo Synth
└── win/
    ├── Vst3Bridge.def            # VST2 DLL module exports (VSTPluginMain / main)
    ├── vstvalidator_vc10.sln     # Visual Studio 2010 Pro solution
    ├── vstvalidator_vc10.vcxproj
    └── vstvalidator_vc10.vcxproj.filters
```

---

## Prerequisites & SDK Paths

To compile from source in **Visual Studio 2010 Pro**, you will need local copies of the following SDKs (not included in this repository):

1. **CLAP C Headers (`free-audio/clap`):** [https://github.com](https://github.com) (e.g., `C:\clap-main\include`)
2. **Steinberg VST 2.4 SDK:** (e.g., `C:\vstsdk2.4`)
3. **Steinberg VST 3.6.6 SDK:** (e.g., `C:\vstsdk366`)

---

## Building in Visual Studio 2010 Pro

1. Open `win/vstvalidator_vc10.sln` in **Visual Studio 2010 Pro**.
2. Open **Project Properties (`Alt + F7`) -> Configuration Properties -> C/C++ -> General -> Additional Include Directories** and ensure paths to your local `clap/include`, `vstsdk2.4`, and `vstsdk366` folders are listed.
3. **Build the Instrument Bridge:**
   - In `src/main.cpp`, set `#define IS_FX_BRIDGE 0`.
   - Select **Release | Win32** and press **F7** (Build Solution).
   - Copy `Win32\Release\Vst3Bridge.dll` to your DAW's VST2 folder and rename it to `ClapVst3Bridge.dll`.
4. **Build the Audio FX Bridge:**
   - In `src/main.cpp`, change line 5 to `#define IS_FX_BRIDGE 1`.
   - Press **F7** again.
   - Copy `Win32\Release\Vst3Bridge.dll` to your DAW's VST2 folder and rename it to `ClapVst3FxBridge.dll`.

---

## Building Native Windows XP `.clap` Plugins

Many pre-compiled 32-bit `.clap` binaries on the web are built with modern MSVC toolsets that depend on Windows 7+ APIs (`Error 127` on XP). You can compile your own XP-native `.clap` instruments and effects in Visual Studio 2010 Pro:

1. Create a new **Win32 Project -> DLL -> Empty Project** in VS 2010 Pro (`v100` platform toolset).
2. In **Project Properties -> General**, set **Target Extension** to `.clap`.
3. In **C/C++ -> General -> Additional Include Directories**, add `C:\clap-main\include`.
4. Add `examples/ClapSawDemoXP.cpp` (a C++03 backport of the 7-voice unison saw + Cytomic SVF filter synthesizer) and press **F7**.

---

## License

- Bridge wrapper source code (`src/main.cpp`): MIT License.
- `ClapSawDemoXP.cpp` example DSP derived from `surge-synthesizer/clap-saw-demo` (MIT License).
