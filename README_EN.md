<p align="center">
  <img src="resources/icons/app.png" alt="MiaCode avatar" width="128">
</p>

<h1 align="center">MiaCode</h1>

<p align="center">
  <a href="https://miacode.net/en/"><img src="https://img.shields.io/badge/Website-miacode.net-3178C6?style=for-the-badge" alt="Website"></a>
  <a href="https://github.com/Team-MiaCode/MiaCode/releases/latest"><img src="https://img.shields.io/github/v/release/Team-MiaCode/MiaCode?style=for-the-badge&amp;label=Release&amp;logo=github&amp;color=24292F" alt="Latest release"></a>
  <a href="https://github.com/Team-MiaCode/MiaCode/actions/workflows/package.yml?query=branch%3Adev"><img src="https://img.shields.io/badge/Nightly-CI-2088FF?style=for-the-badge&amp;logo=githubactions&amp;logoColor=white" alt="Nightly CI"></a>
  <a href="https://github.com/Team-MiaCode/MiaCode/stargazers"><img src="https://img.shields.io/github/stars/Team-MiaCode/MiaCode?style=for-the-badge&amp;label=Stars" alt="GitHub stars"></a>
  <a href="LICENSE"><img src="https://img.shields.io/badge/License-GPLv3-blue?style=for-the-badge" alt="Source code license: GPLv3"></a>
</p>

<p align="center">
  <a href="README.md">中文</a> | <a href="README_EN.md">English</a>
</p>

MiaCode is a maimai chart authoring tool built with Qt 6 / C++ / QML, with editing, live preview, syntax and Muri checks, video export, and cover creation for Windows, Apple Silicon macOS, and Linux.

<table align="center" width="100%">
  <tr>
    <td align="center" width="50%"><img src="resources/screenshots/main-dark.png" alt="MiaCode dark theme with multiple tabs" width="640"></td>
    <td align="center" width="50%"><img src="resources/screenshots/main-light.png" alt="MiaCode light theme with efficient sidebar and detached preview" width="640"></td>
  </tr>
  <tr>
    <td align="center">Dark theme</td>
    <td align="center">Light theme</td>
  </tr>
</table>

## Quick Start

### Download

<p align="center">
  <a href="https://miacode.net/en/download.html"><img src="resources/readme/download-website-en.svg" alt="Official Download" width="264" height="88"></a>
  <a href="https://github.com/Team-MiaCode/MiaCode/releases"><img src="resources/readme/download-release.svg" alt="GitHub Releases" width="264" height="88"></a>
  <a href="https://github.com/Team-MiaCode/MiaCode/actions/workflows/package.yml?query=branch%3Adev"><img src="resources/readme/download-nightly.svg" alt="Nightly CI" width="264" height="88"></a>
</p>

Packages are available for Windows and macOS.

Linux users can [build from source](#build).

- **Windows**: Double-click `MiaCode.exe` in the extracted folder.
- **macOS**: Double-click `MiaCode.app`, or drag it into Applications. If macOS displays a security prompt, open Terminal in the extracted folder and run `xattr -dr com.apple.quarantine "MiaCode.app"`, then launch the app.

See the [Quick Start](https://miacode.net/en/miacode/quick-start) for usage instructions.

## Features

### Highlights

- Adjustable panel widths, with interchangeable editor and preview positions.

- Dark and light themes, with Chinese, English, and Japanese interfaces and automatic system matching.

- Preview updates as you type. Scrub through the chart at any time, including while paused.

- Difficulty tabs, a source overview ruler, and customizable completion candidates.

- Detachable preview windows and interface zoom.

### Visual chart editor

Open a chart, choose a difficulty, and click **Visual editor** in the preview. All three columns and the bottom code drawer can be resized via split handles: the left timeline shows the live measure/beat/BPM badge, lanes 1–8, touch lane `T`, and the audio waveform, with the red line marking the current beat. Pick a tool in the middle inspector or place notes on the right-hand ring. Use **Show simai code** to compare or edit the text, or **Classic editor** to return to the text layout. Press `?` for shortcuts. While a note is selected, the panel title shows what you will place next and the properties show what you are editing.

1. **Navigate and set tempo.** Enter a subdivision from `1` to `384` (or press `[` / `]` to step along musical subdivisions). Scroll or press `Up` / `Down` to step through grid lines, Ctrl-scroll to zoom, or Shift-scroll / drag the BPM rail to browse without moving the playhead (press `Home` or click **Back to playhead** whenever the red line leaves the viewport). Empty grid lines accept notes. Under **Rhythm and BPM**, set the starting BPM and offset in seconds (`&first`), or set a tempo change at the red line. Click a BPM label to jump to it, double-click to edit, or right-click an intermediate change to remove it. Playback locks editing. Scrolling or dragging to navigate pauses playback. Click the BPM value above the lanes to jump to the tempo controls. Press Esc to return to your previous position.
2. **Place notes.** Press `1`–`4` to switch **Tap / Hold / Slide / Touch** (press `4` again to toggle **Touch** and **Touch Hold**), or `V` to toggle **Place / Box select**. Choose **Place** and **Tap**, click an empty key to add a note, click an existing note to select it, or right-click / press `Delete` to remove it. For a **Hold**, drag from the head to the tail or click the two beats in turn. Choosing the same beat twice creates a short Hold such as `1h[384:1]`. Drag the tail to resize it and press `B` / `X` or use the panel for Break or Ex. For **Touch / Touch Hold**, click an empty spot in the `T` lane to choose the beat, then click the actual sensor on the ring (press `F` for fireworks). Select existing touches in the `T` lane or expand a group of simultaneous touches.
3. **Draw Slides.** Drag between keys on the timeline or outer ring, or click the start and end separately. The gap between the star and the arrows is the launch delay. Select a Slide to change its shape, keys, duration, or modifiers. **+ Branch** adds a path sharing the star, and **Add segment** extends the selected branch. Scroll the path horizontally to reach later segments. Unsupported custom wait syntax stays read-only. For shared heads, **Delete branch** or `Delete` removes the current branch. **Delete slide** removes all branches.
4. **Select and undo.** Choose **Box select** or Shift-drag across notes to copy, cut, delete, mirror, or rotate them across beats. After Ctrl+V, move the mouse or use `↑` / `↓` to adjust the target beat. The disc follows the red line. Amber badges flag notes that overlap on the same key or sensor at the target beat. Left-click or press Enter to confirm and keep both notes. Esc or right-click cancels. During a drag or paste preview, Ctrl+Z cancels the preview. After confirmation, one Ctrl+Z undoes the whole edit.

### Syntax and Muri Checks

<table align="center" width="100%">
  <tr>
    <td align="center" width="50%"><img src="resources/screenshots/syntax.png" alt="Syntax check results" width="640"></td>
    <td align="center" width="50%"><img src="resources/screenshots/muri.png" alt="Muri detection results" width="640"></td>
  </tr>
  <tr>
    <td align="center">Syntax check</td>
    <td align="center">Muri detection</td>
  </tr>
</table>

Check chart syntax and detect Muri (physically unplayable patterns), with navigation to the relevant lines.

### Video and Cover Export

#### Export

<p align="center">
  <img src="resources/screenshots/video-export.png" alt="Video export interface" width="1280">
</p>

Export chart preview videos with an intro and full-background PV.

Set a custom export range, or select a section in the editor and use it as the export range.

Supports range playback, MP4 / WAV / MP4 + WAV output, and batch export of videos with preset covers.

#### Covers

<p align="center">
  <img src="resources/screenshots/cover-editor.png" alt="Cover editor interface" width="1280">
</p>

Create covers for publishing chart videos.

Customize fonts, backgrounds, and other visual elements, and overlay chart frame screenshots to showcase patterns.

Supports difficulty card, chart frame, image, and text layers, with reusable layout presets.

### Net Chart Download and Upload

<p align="center">
  <img src="resources/screenshots/net-download.png" alt="Net chart search results and online preview" width="1280">
</p>

Filter Majdata Net charts by user ID, tag, song title, and upload date. Select charts to download in batches to a chosen folder, with optional ZIP archives.

Supports online preview, PV downloads, and batch upload of local charts after signing in to Majdata Net.

### More Tools

<table align="center" width="100%">
  <tr>
    <td align="center" width="50%"><img src="resources/screenshots/completion.png" alt="Note duration completion" width="640"></td>
    <td align="center" width="50%"><img src="resources/screenshots/normalize.png" alt="Chart formatting" width="640"></td>
  </tr>
  <tr>
    <td align="center">Note duration completion</td>
    <td align="center">Chart formatting</td>
  </tr>
  <tr>
    <td align="center" colspan="2"><img src="resources/screenshots/media-tools.png" alt="Audio and video tools" width="1280"></td>
  </tr>
  <tr>
    <td align="center" colspan="2">Audio and video tools</td>
  </tr>
  <tr>
    <td align="center" colspan="2"><img src="resources/screenshots/latency.png" alt="BPM and latency detection" width="960"></td>
  </tr>
  <tr>
    <td align="center" colspan="2">BPM and latency detection</td>
  </tr>
</table>

- Custom backgrounds

- Disable IME input or convert full-width characters
- Bookmark navigation
- Quick Touch note authoring
- Drag in audio to create a chart
- Display the beat count of a selection
- Reset tap note positions to lane 1
- Note duration completion
- One-click chart formatting

- Audio and video tools
- BPM and latency detection

<details>
<summary><h2 id="build">Build</h2></summary>

### Requirements

- CMake 3.21+
- C++20 compiler
- Qt 6.10+ with Qt Quick, Quick Controls 2, Multimedia, Shader Tools, Linguist Tools, and Gui and Multimedia private development headers

See [scripts/README_EN.md](scripts/README_EN.md) for packaging details.

### Windows

Install the following build tools:

- Visual Studio 2022 or Build Tools 2022 with the Desktop development with C++ workload
- CMake 3.21+
- Python 3 with pip

Run the script to install Qt, prepare dependencies, build, and package the application:

```powershell
powershell -ExecutionPolicy Bypass -File .\scripts\build\build-win.ps1 -Toolchain msvc -BuildJobs 4
```

On an ARM64 host, use `-Toolchain msvc-arm64` with a separate build directory; see [scripts/README_EN.md](scripts/README_EN.md).

### macOS

Use an Apple Silicon Mac running macOS 13 or later. Install Xcode Command Line Tools, then install CMake and Python 3 with [Homebrew](https://brew.sh/):

```bash
xcode-select --install
brew install cmake python
```

Install Qt 6.11.1 with Multimedia and Shader Tools, prepare the preview SDK and export FFmpeg, then build and package:

```bash
python3 -m pip install aqtinstall
python3 -m aqt install-qt mac desktop 6.11.1 clang_64 --outputdir .qt \
  --modules qtmultimedia qtshadertools
bash scripts/ffmpeg/ensure-macos-ffmpeg-dev.sh
bash scripts/ffmpeg/ensure-macos-ffmpeg.sh
bash scripts/build/build-macos-local.sh
```

Set `QT_ROOT` to reuse an existing Qt installation. The local script reuses dependencies and writes packages to `dist/`.

### Linux (Advanced Users)

Linux builds require manual setup. Install CMake 3.21+, a C++20 compiler, pkg-config, and Qt 6.10+ (including Qt Quick, Quick Controls 2, Multimedia, the Gui and Multimedia private development headers, Shader Tools, and Linguist Tools), along with development libraries for FFmpeg, VA-API, DRM, and OpenGL / EGL. The FFmpeg development libraries must include `libavfilter`, `libavcodec`, `libavformat`, `libavutil`, `libswresample`, and `libswscale`.

Run the following commands from the repository root, replacing `[/path/to/Qt/6.x/gcc_64]` with your Qt installation directory:

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_PREFIX_PATH="[/path/to/Qt/6.x/gcc_64]"
cmake --build build --target MiaCode --parallel 4
./build/bin/MiaCode
```

Audio/video processing and export use a separate `ffmpeg` executable. Install FFmpeg with H.264 / AAC encoding support.

</details>

<details>
<summary><h2 id="repository-layout">Repository Layout</h2></summary>

- [src](src): application source
- [assets](assets): runtime assets and generated data
- [resources](resources): Qt resource collections
- [scripts](scripts): build and maintenance scripts
- [third_party](third_party): third-party dependencies
- [docs](docs): documentation
- [samples](samples): sample resources for specification tests

</details>

<details>
<summary><h2 id="license">License</h2></summary>

Project code is licensed under [GPLv3](LICENSE). Third-party licenses are listed in [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).

</details>

## Maintenance and Feedback

Browse [existing issues](https://github.com/Team-MiaCode/MiaCode/issues), or share errors and unexpected behavior there.

When opening an [issue](https://github.com/Team-MiaCode/MiaCode/issues), include the state of the error or unexpected behavior, the preceding actions, reproduction steps, MiaCode version, environment, observed behavior, and relevant information.

Logs and diagnostic information are important to us. See the [debugging guide](docs/ops/DEBUG_INDEX.md) for collection details.

Code and documentation improvements are welcome through pull requests. Larger feature or architecture changes can be discussed in an issue first.

## Acknowledgements

Thanks to [Minepig/MaiMuriDX](https://github.com/Minepig/MaiMuriDX) for the Muri detection reference.

Thanks to [gfdfdxc/maimai-transition](https://github.com/gfdfdxc/maimai-transition) for the intro animation reference.

Thanks to [Majdata Net](https://majdata.net/) for the community chart platform.

Thanks to [MaiViewer](https://www.maiviewer.net/) for the official chart transcription download site.

Special thanks to hitomi for drawing the MiaCode logo free of charge.

Thanks to everyone who offered suggestions, reproduced issues, and helped with debugging during internal testing; see [ACKNOWLEDGEMENTS.md](ACKNOWLEDGEMENTS.md).

## Community

Join the official MiaCode QQ group: 1095435375

<p align="center">
  <img src="resources/community/qq-group.png" alt="MiaCode QQ group QR code" width="360">
</p>
