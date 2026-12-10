<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="assets/bridge60-white.svg">
    <img src="assets/bridge60-black.svg" alt="bridge60" width="180">
  </picture>
</p>

<h3 align="center">Use your Elgato HD60 S directly in OBS on macOS, no Game Capture HD needed (Linux in development).</h3>

---

**bridge60** is an open-source macOS (Linux support is in development) driver for the **Elgato Game Capture HD60 S**. It talks to the card over USB and puts its video and audio straight into OBS as a normal source. You don't need Elgato's Game Capture HD app running, and you don't need to screen-capture its preview window.

* **Native OBS source:** "Elgato HD60 S (bridge60)", with HDMI audio included.
* **Full quality:** the HD60 S sends uncompressed 1080p60 YUV 4:2:2, and bridge60 passes it to OBS untouched. There's no extra compression step and no screen-capture lag.
* **Virtual camera for free:** click **Start Virtual Camera** in OBS and the card shows up in Zoom, Discord, FaceTime, Meet and so on. No Apple developer account or system extension needed.
* **Menu bar app:** live status (e.g. `1080p60`), settings, and one-click install, update and uninstall of the OBS plugin.
* **Light:** about 25 MB of RAM for the driver and ~12% of one CPU core at 1080p60 (it's moving 250 MB/s of raw video). The menu bar app idles at ~1% CPU.
* **Universal:** native on Apple Silicon and Intel Macs.
* **Linux (experimental, untested, do not use yet):** the same plugin for any distro, native or Flatpak OBS, with a tray app. See [docs/LINUX.md](docs/LINUX.md).

## Install

1. Download `bridge60-x.y.z-macOS.zip` from [Releases](https://github.com/sjacksonhodum/bridge60/releases), unzip, and move **bridge60.app** to Applications.
2. Open it. The first time, macOS may block it because it isn't notarized. Right-click → **Open** → **Open**, or run `xattr -dr com.apple.quarantine /Applications/bridge60.app`.
3. In the welcome window, click **Install OBS Plugin**. You can also find it later under the menu bar icon → *OBS Plugin* → *Install*.
4. **Quit Elgato Game Capture HD**, because only one app can use the card at a time.
5. In OBS: **Sources → + → Elgato HD60 S (bridge60)**.

Requirements: macOS 13 or later (the plugin alone works on 12+), and OBS Studio 30 or later (built and tested against 31.0).

## Settings

Open them from the menu bar icon → **Settings…**, or the *Open bridge60 settings* button in the OBS source properties. Changes apply instantly, without restarting OBS.

| Setting | What it does |
|---|---|
| Capture enabled | Turn off to release the card (e.g. to run Game Capture HD) without closing OBS. |
| HDMI Color Range | *Standard* (16–235, most consoles) or *Expanded* (0–255, PCs and consoles set to "Full" RGB). Pick whichever doesn't make blacks look grey or crushed. |
| Allow 60 fps | Off = 30 fps output (every other frame). |
| Crop | *None*, *4:3* (removes side bars from 4:3 content) or *Custom* pixel crop. |
| Deinterlacing | *Automatic* (default) turns on OBS's Yadif 2x deinterlacer when the input is interlaced (1080i), so moving edges don't show comb lines and motion plays at 60 fps. *Off* leaves it to you (right-click the source → Deinterlacing). |
| Capture HDMI audio | 48 kHz stereo PCM, sent as the source's audio track. |

Elgato's *Quality*, *Profile/bitrate* and *Hardware encoder* settings don't exist here because bridge60 hands OBS uncompressed video. Encoding is set in **OBS → Settings → Output**. For picture adjustments use OBS filters (Color Correction, Scale/Aspect), and for A/V sync use OBS's Advanced Audio Properties.

## Status window

Menu bar icon → **Status…** shows the input format (e.g. `1920×1080, 60.00 fps progressive`), what's sent to OBS, the colour range, the audio format with a live level meter, frame count, line-error count and plugin version.

## Compatibility

| Device | Status |
|---|---|
| **Elgato Game Capture HD60 S** (USB `0fd9:005e`) | ✅ Supported. Tested at 1080p60. |
| HD60 S+, HD60 X, Cam Link 4K, 4K60 S+, 4K X | Not needed: these are standard UVC devices and already work in OBS's built-in *Video Capture Device* source. |
| Game Capture HD (original), HD60 (non-S) | ❌ Not supported. These cards compress video to H.264 on the card using a different chip and protocol. Possible future work. |
| HD60 Pro, 4K60 Pro (PCIe) | ❌ Not supported. |

Inputs tested so far: 1080p60 RGB (Mac) and 1080i60 YCbCr 4:4:4 (HDMI microscope camera). The colour space and audio timing adapt to the source automatically. If you have a card or source that doesn't work, please [open an issue](https://github.com/sjacksonhodum/bridge60/issues) and include your OBS log (menu bar icon → *OBS Plugin* → *Show OBS Logs*).

## Linux (experimental, not ready for use)

> [!WARNING]
> **Linux support is experimental and untested on real hardware. Do not use it yet.** It has only been verified in containers (build, install, and loading into OBS). Wait until testing with an actual HD60 S on Linux is complete and this notice is removed.


```sh
git clone https://github.com/sjacksonhodum/bridge60.git && cd bridge60 && ./scripts/install-linux.sh
```

The installer handles Arch/CachyOS, Debian/Ubuntu, Fedora, openSUSE, Void, Alpine, Solus and Gentoo. It builds the plugin, installs it for native and/or Flatpak OBS, adds the udev rule for USB access, and installs the **bridge60** tray app (status, settings, plugin updates). Full guide and troubleshooting: [docs/LINUX.md](docs/LINUX.md).

Linux support is new and hasn't had much hardware testing yet. **[Tell us how it went](https://github.com/sjacksonhodum/bridge60/issues/new?template=linux-support.yml)**, whether it worked or not, along with your distro.

Have a different legacy capture card? [Request support for it here](https://github.com/sjacksonhodum/bridge60/issues/new?template=card-support.yml).

## How it works

The HD60 S isn't a standard webcam-class (UVC) device, which is why only Elgato's software could read it on a Mac. bridge60 replaces that software:

1. **Init:** bridge60 replays the vendor control-request sequence that Game Capture HD sends: I2C writes to the HDMI receiver and bridge-chip register setup. No Elgato firmware is uploaded or included; the card keeps its own firmware.
2. **Stream:** it switches to the isochronous video endpoint and reads ~250 MB/s of raw data.
3. **Parse:** the stream is BT.656-style YUY2 with `FF 00 00 XY` line sync codes, plus 48 kHz audio packets embedded as `FF 00 FF 02` + 8 bytes. bridge60 rebuilds frames and audio from it and hands them to OBS.

For the full write-up, see [docs/PROTOCOL.md](docs/PROTOCOL.md). To learn how the USB traffic was captured, or to capture it again for a different firmware version, see [docs/CAPTURING.md](docs/CAPTURING.md).

## Building from source

```sh
brew install cmake          # Xcode or the Command Line Tools are also needed
./scripts/build-macos.sh    # -> dist/bridge60.app and dist/bridge60-x.y.z-macOS.zip
```

More detail, including the standalone test tool and the Linux build: [docs/BUILDING.md](docs/BUILDING.md).

## FAQ

**Does it work on Intel Macs?** Yes. The app and plugin are universal binaries (arm64 + x86_64), and the plugin loads in both the Apple Silicon and Intel builds of OBS. Development and testing happened on Apple Silicon, so Intel reports are welcome.

**OBS says the source is black / "HD60 S busy".** Another app has the card. Quit Game Capture HD (check that it isn't still in the Dock), then wait a few seconds; bridge60 retries automatically.

**Can I use the card without OBS?** Today the plugin runs inside OBS, and OBS's Virtual Camera makes it available everywhere else. A standalone system camera would need a signed CoreMediaIO extension (and a paid Apple Developer account), which may come later.

**Is this affiliated with Elgato/Corsair?** No. bridge60 is an independent project for interoperability with hardware you own. "Elgato", "Game Capture" and "HD60 S" are trademarks of Corsair, used here only to describe compatibility.

## License

[MIT](LICENSE)
