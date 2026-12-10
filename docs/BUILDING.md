# Building

## macOS

Requirements: Xcode (or the Command Line Tools with Swift 5.9+) and CMake 3.20+ (`brew install cmake`).

```sh
./scripts/build-macos.sh
```

This produces:

* `dist/bridge60.app`: menu bar app (universal), with the OBS plugin embedded in `Contents/Resources/bridge60.plugin`
* `dist/bridge60-<version>-macOS.zip`: release archive

The build fetches libusb (v1.0.29, compiled in statically) and the libobs headers for OBS 31.0.0. The plugin doesn't link against libobs; its symbols are resolved when OBS loads it, so one universal binary works with both Apple Silicon and Intel OBS. To install the plugin manually:

```sh
cp -R dist/bridge60.app/Contents/Resources/bridge60.plugin ~/Library/Application\ Support/obs-studio/plugins/
```

### Test tool

`build/hd60s-test [seconds] [outdir]` streams without OBS, prints fps, and saves the last frame (`frame_WxH.yuyv`) and the audio (`audio.wav`):

```sh
./build/hd60s-test 5 /tmp
ffmpeg -f rawvideo -pix_fmt yuyv422 -s 1920x1080 -i /tmp/frame_1920x1080.yuyv /tmp/frame.png
```

### Regenerating icons

```sh
swift scripts/render-icons.swift "$PWD" && iconutil -c icns build/AppIcon.iconset -o menubar/AppIcon.icns
```

## Linux

Use the installer, which handles dependencies, the build, the per-user install and the udev rule. See [LINUX.md](LINUX.md):

```sh
./scripts/install-linux.sh
```

To build manually, you need a C compiler, CMake 3.20+, pkg-config and the libusb-1.0 headers:

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
# -> build/obs-plugin/bridge60/{bin/64bit/bridge60.so,data/,VERSION}  (OBS per-user plugin layout)
# -> build/hd60s-test
cp -R build/obs-plugin/bridge60 ~/.config/obs-studio/plugins/
```

The plugin doesn't link against libobs: OBS resolves its symbols at load time, just like on macOS. It uses your installed OBS headers (`/usr/include/obs`) if present, or downloads OBS 31.0.0's. The tray app (`linux/bridge60-tray.py`) is plain Python and needs PyQt6, PySide6 or PyQt5.

For a system-wide install (packagers), see the Packaging section in [LINUX.md](LINUX.md#packaging).

## Layout

| Path | |
|---|---|
| `src/hd60s.c/.h` | Core driver: init, isochronous streaming, BT.656/audio parser (portable C + libusb) |
| `src/init_seq.h` | Recorded init sequence (generated) |
| `src/obs/bridge60-obs.c` | OBS source plugin; reads `settings.json`, writes `status.json` |
| `menubar/` | SwiftUI menu bar app (macOS) |
| `linux/` | Tray app (Python/Qt), udev rule, desktop entry, icons |
| `scripts/install-linux.sh` | Linux installer (deps, build, per-user install, udev rule) |
| `tools/` | USB call logger and log-to-sequence converter used for reverse engineering |
