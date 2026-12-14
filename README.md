# 007: Nightfire - XBE Recomp
An unofficial native PC port of the original Xbox version of 007: Nightfire, with extended graphics options, keyboard and mouse support, and other enhancements.

This port was created using the [Xbox XBE Recomp](https://github.com/TGP482/XboxXBE-Recomp) tool.

> [!NOTE]
> This project does not include any game assets. You must provide the files from your own legally acquired copy of the game to install or build.

## Installation
### Windows
The latest version of [007Nightfire-XBERecomp](https://github.com/TGP482/007Nightfire-XBERecomp/releases) can be found in the Releases page.

- Place your game files in the `assets` folder. This can be an ISO, or the extracted data files. The USA and Europe releases are supported.
- Run `nightfire.exe`. The first start compiles the game's code for your PC, this only happens once.
- Recomp Settings can be adjusted in the in-game options menu while the game is running, or through the Settings overlay, which is opened with <kbd>F10</kbd> by default.

### macOS (Apple Silicon)
- Install Xcode Command Line Tools (`xcode-select --install`) — required once on first launch to compile the game's code natively for Apple Silicon.
- Place your game files (`.iso` or extracted `default.xbe` / `Driving.xbe` and folders) in the `assets` folder beside `007 Nightfire.app` (or beside `nightfire`).
- Open `007 Nightfire.app` (or run `./out/build/macos-release/nightfire`). First launch translates and compiles both game images to native ARM64 (`nightfire.dylib` and `driving.dylib`) in ~30 seconds, then starts the game with Vulkan (MoltenVK / Metal), FSR 3 upscaling, and SDL3 CoreAudio.
- Recomp Settings can be opened with <kbd>F10</kbd> (or from the in-game pause menu).
- Desktop switching shortcuts: <kbd>Cmd</kbd>+<kbd>Tab</kbd> (switch apps seamlessly on the same desktop Space), <kbd>Cmd</kbd>+<kbd>H</kbd> (hide), <kbd>Cmd</kbd>+<kbd>M</kbd> (minimize), <kbd>Cmd</kbd>+<kbd>Return</kbd> (toggle Borderless / Windowed), and <kbd>Cmd</kbd>+<kbd>Q</kbd> (quit).
<img width="1920" height="1080" alt="{2E9B3714-033E-4572-A951-EBC7EEA5EE87}" src="https://github.com/user-attachments/assets/820f864a-ac8d-4ab6-a5d6-f497eeb799a5" />

## Features
### Display
- **Monitor** - Picks the monitor the game shows on, for Fullscreen and Borderless (and where Windowed opens). Lists every connected monitor by its Windows number and desktop resolution.
- **Display Mode** - Switch between Fullscreen, Borderless and Windowed.
- **Resolution** - Lists every mode your monitor reports and defaults to your desktop resolution, replacing the original 640x480 resolution.
- **Render Resolution** - Renders the game at 20% to 200% of the output resolution, allowing supersampling or downscaling independent of the window size.
- **Field of View** - Sets the horizontal field of view during gameplay from 45 to 140 degrees, with 75 being the game's default. Cutscenes, other cameras and the zoom keep the original.
- **Viewmodel Field of View** - Adjusts the first-person weapon and arms field of view, from 45 to 140 degrees, with 75 being the game's default.
- **Max Frame Rate** - Caps the frame rate to your monitor's refresh rate or a custom value, or removes the cap entirely, replacing the Xbox's 30 FPS limiter.
- **V-Sync** - Reduces screen tearing.
- **HDR Output** - Enables HDR10 output on displays with Windows HDR turned on, detected automatically. Highlights extend up to the display's peak brightness.
- **FPS Counter** - Displays the frame rate on screen.
- **FMV Scale** - Choose between Fill, which makes the FMVs fill widescreen displays, and 4:3, which shows them in a 4:3 frame as on the original Xbox.
- **Colour Blind Mode** - Adjusts the colours for Protanopia, Deuteranopia or Tritanopia.

### Graphics
- **Renderer** - Choose between DirectX 12, DirectX 11 and Vulkan, which can be switched while the game is running.
- **Ambient Occlusion** - Adds screen space ambient occlusion, creating soft contact shadows where surfaces meet. Choose between SSAO and GTAO.
- **Multisample Antialiasing (MSAA)** - Enables 2x, 4x or 8x MSAA to smooth jagged edges while preserving a sharp image, or Temporal Antialiasing (TAA).
- **Subpixel Morphological Antialiasing (SMAA)** - Enables SMAA to smooth jagged edges across the whole frame with a softer image. SMAA also smooths alpha-tested edges such as fences and foliage, and can be combined with MSAA.
- **Anisotropic Filtering** - Forces the selected anisotropic filtering level on all textures.

### Textures
- **Texture Replacement** - Replaces the game's textures with the `.dds` or `.png` images in the `textures\replacement` folder beside the exe.
- **Texture Dumping** - Saves every texture the game uses into the `textures\dumps` folder beside the exe as you play.
- **Dump Format** - Choose between PNG or DDS, which keeps the original compression and mipmaps.

### Input
- **Mouse and Keyboard** - Full keyboard and mouse support with raw input.
- **Controller** - Controller with SDL3 support.
- **Gyro Aiming** - Adds gyro aiming for controllers with motion sensors, such as the DualSense, DualShock 4 and Switch Pro Controller. Works together with the right stick.

### General
- **Skip Intro** - Skips the intro logos and the intro movie.
- **Pause On Focus Loss** - Pauses the game and its sound while the window is in the background or minimized.
- **Audio Output** - Choose between Automatic, which follows your speakers, Mono, 2.0 Stereo and 5.1 Surround. 5.1 Surround places sounds behind you on the rear speakers.

### Miscellaneous
- **Boot Splash** - Place a `splash.png` (or `.bmp`) beside the exe to display a splash screen at launch.
- **Custom Menu Cursor** - Place a `cursor.png` (or `cursor.dds`) beside the exe to replace the Windows arrow in the game's menus.

## System Requirements
### Minimum (Windows)
- **OS**
  - Windows 10 64-bit
- **CPU** with 2 cores and support for SSE4.2 and POPCNT
  - Intel Nehalem (Intel Core 1st Generation)
  - AMD Bulldozer (AMD FX series)
- **GPU** with support for Direct3D 11 or Direct3D 12
  - NVIDIA GeForce GT 630 (Kepler)
  - AMD Radeon HD 7750
  - Intel HD Graphics 510 (Skylake)
- **Memory**
  - 4 GB
- **Storage**
  - 3 GB for the game files, the compiled game code, saves and shader cache

### Minimum (macOS)
- **OS**
  - macOS 13.0 (Ventura) or newer
- **Hardware**
  - Apple Silicon Mac (M1 or newer, native ARM64 via Metal / MoltenVK)
- **Memory & Storage**
  - 8 GB RAM, 3 GB free storage

## Building
### Windows
#### 1. Clone the Repository
Clone this repository using [Git](https://git-scm.com/).
```
git clone https://github.com/jakeypiez/007Nightfire-XBERecomp.git
```

#### 2. Add the Required Game Files
Place your extracted game data files in the `assets` folder. `default.xbe` must be there, with `Driving.xbe` and the `driving` and `eurocom` folders beside it.

> [!NOTE]
> On Windows, building with `build.bat` requires extracted files. ISOs work when playing.

#### 3. Install Dependencies
Install [Visual Studio 2022](https://visualstudio.microsoft.com/downloads/) and select the following **Workloads** and **Individual components**:
- Desktop development with C++
- C++ Clang tools for Windows
- C++ CMake tools for Windows

> [!TIP]
> `build.bat` offers to install the Clang and CMake components for you if they're missing.

#### 4. Build the Project
- Run `build.bat`. The first build recompiles the entire game and can take 30 to 90 minutes on weaker systems.
- When it finishes, run `out\build\release\nightfire.exe`.

### macOS (Apple Silicon)
#### 1. Install Dependencies
```bash
xcode-select --install
brew install cmake ninja molten-vk vulkan-loader
```

#### 2. Clone & Build
```bash
git clone https://github.com/jakeypiez/007Nightfire-XBERecomp.git
cd 007Nightfire-XBERecomp
./build.sh
```
`build.sh` automatically fetches `libdxcompiler.dylib` (if not already installed), builds the native ARM64 launcher, runtimes, recompiler (`compiler/xbe_recomp`), and FidelityFX FSR 3 shaders.

#### 3. Add Game Files & Play
Place your legally acquired Xbox Nightfire `.iso` (or extracted game files) into `./assets/`, then run:
```bash
./out/build/macos-release/nightfire
```
To package a standalone `007 Nightfire.app` bundle (with bundled Vulkan/MoltenVK and DXC, requiring no Homebrew installation on other Macs):
```bash
./release_macos.sh
```
