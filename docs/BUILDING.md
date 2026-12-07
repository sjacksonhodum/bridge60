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

## Linux (experimental, untested)

Not officially supported yet. [Request Linux support](https://github.com/sjacksonhodum/bridge60/issues/new?template=linux-support.yml) to help it happen.

```sh
sudo apt install cmake libusb-1.0-0-dev libobs-dev   # or your distro's equivalents
cmake -S . -B build && cmake --build build
sudo cmake --install build
```

You'll also need a udev rule so your user can open the device:

```
SUBSYSTEM=="usb", ATTR{idVendor}=="0fd9", ATTR{idProduct}=="005e", MODE="0666"
```

There's no menu bar app on Linux yet. Settings live in `~/.config/bridge60/settings.json`, and the plugin writes `status.json` next to it.

## Layout

| Path | |
|---|---|
| `src/hd60s.c/.h` | Core driver: init, isochronous streaming, BT.656/audio parser (portable C + libusb) |
| `src/init_seq.h` | Recorded init sequence (generated) |
| `src/obs/bridge60-obs.c` | OBS source plugin; reads `settings.json`, writes `status.json` |
| `menubar/` | SwiftUI menu bar app |
| `tools/` | USB call logger and log-to-sequence converter used for reverse engineering |
