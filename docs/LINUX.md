# bridge60 on Linux

The same driver and OBS plugin as on macOS, plus a tray app in place of the menu bar app. It works on any x86_64 or ARM64 distro with OBS Studio 30 or later, whether OBS is a distro package or the Flatpak.

> Tested with a real HD60 S on CachyOS (Arch-based), and the installer is tested on Arch, Ubuntu 24.04, Debian 12 and Fedora 43. Other distros should work too: please [report how it goes](https://github.com/sjacksonhodum/bridge60/issues/new?template=linux-support.yml), working or not.

## Install

```sh
git clone https://github.com/sjacksonhodum/bridge60.git
cd bridge60
./scripts/install-linux.sh
```

Run it as your normal user, not with `sudo`. It asks for your password only to install packages and the udev rule. The script:

1. Installs the build dependencies with your package manager: a C compiler, CMake, pkg-config, the libusb headers and PyQt6. It knows pacman (Arch, CachyOS, Manjaro, EndeavourOS), apt (Debian, Ubuntu, Mint, Pop!_OS), dnf (Fedora, Nobara), zypper (openSUSE), xbps (Void), apk (Alpine), eopkg (Solus) and emerge (Gentoo).
2. Builds the plugin. It uses your installed OBS headers if there are any; otherwise it downloads them. No `obs-studio-devel` package is needed.
3. Installs the plugin for your user, for native OBS (`~/.config/obs-studio/plugins/bridge60`) and/or Flatpak OBS (`~/.var/app/com.obsproject.Studio/config/obs-studio/plugins/bridge60`).
4. Installs the tray app as `~/.local/bin/bridge60`, with a launcher entry and icon.
5. Installs a udev rule (`/etc/udev/rules.d/60-bridge60.rules`) so your user can open the card without root.

Then:

1. Restart OBS.
2. **Sources → + → Elgato HD60 S (bridge60)**.
3. Run **bridge60** from your app launcher for the tray icon.

If you've already installed the dependencies yourself, use `./scripts/install-linux.sh --no-deps`. To update, `git pull` and run the script again. To remove everything, run `./scripts/install-linux.sh --uninstall`.

## Tray app

Click the tray icon to open **Status**. Right-click it for the menu:

* **Capture Enabled:** release the card without closing OBS.
* **Status…:** input format (e.g. `1080p60`), output to OBS, input colour, audio level meter, frame and line-error counts.
* **Settings…:** colour range, 60/30 fps, deinterlacing, crop and audio. These are the same settings as on macOS (see the [README](../README.md#settings)), and changes apply instantly.
* **OBS Plugin:** install, update or uninstall the plugin, and open the plugins or logs folder.
* **Launch at Login**, **Welcome…**, **Quit**.

The tray icon gets a green dot while streaming, orange when there's no device or signal, and grey when capture is disabled.

On **GNOME**, tray icons need the *AppIndicator and KStatusNotifierItem Support* extension (Ubuntu ships it already). Without a tray, `bridge60` opens the Status window instead. KDE Plasma, Cinnamon, XFCE, MATE, Budgie and most tiling-WM bars (waybar, polybar) work out of the box.

You can open a window directly with `bridge60 --status` or `bridge60 --settings`. The **Open bridge60 settings** button in the OBS source properties does the same.

The tray app is optional, because the plugin works on its own. Settings live in `~/.config/bridge60/settings.json` (Flatpak OBS: `~/.var/app/com.obsproject.Studio/config/bridge60/settings.json`). The plugin reloads the file when it changes and writes `status.json` next to it twice a second.

## Testing without OBS

`hd60s-test` streams for a few seconds, prints the frame rate, and saves the last frame plus the audio:

```sh
hd60s-test 5 /tmp/hd60s
ffmpeg -f rawvideo -pix_fmt yuyv422 -s 1920x1080 -i /tmp/hd60s/frame_1920x1080.yuyv /tmp/hd60s/frame.png
```

If that works but OBS doesn't, the problem is in the plugin or OBS setup, not USB.

## Troubleshooting

**"permission denied (install the udev rule)" or `LIBUSB_ERROR_ACCESS`.** The udev rule isn't active yet. Unplug and replug the card. Check with `ls -l /dev/bus/usb/$( (lsusb -d 0fd9:005e; lsusb -d 0fd9:0074) | awk '{print $2"/"substr($4,1,3)}')`: it should be `crw-rw-rw-`, or have a `+` for your user's ACL.

**"HD60 S not found".** Check `lsusb -d 0fd9:005e` (or `lsusb -d 0fd9:0074` on some units). If there's no output, try another cable or port.

**USB 2 warning, or a black screen at 1080p60.** The card needs a USB 3 port (blue, or marked SS). Run `lsusb -t` and look for `5000M` on the card's line.

**"claim interface failed: LIBUSB_ERROR_BUSY".** Another program has the card, for example a second OBS instance or a VM with USB passthrough.

**Choppy video or `submit failed: LIBUSB_ERROR_NO_MEM`.** The kernel's usbfs memory limit is too low. bridge60 needs about 9 MB, and the default is 16 MB, but other USB apps share it. Raise the limit:

```sh
echo 64 | sudo tee /sys/module/usbcore/parameters/usbfs_memory_mb
```

To keep it, add `usbcore.usbfs_memory_mb=64` to your kernel command line.

**Flatpak OBS doesn't list the source.** The plugin is built against your distro's glibc. If your distro is much newer than the Flatpak runtime, the plugin may fail to load; OBS's log will show `GLIBC_2.xx not found`. Use the distro's OBS package instead, or build inside the Flatpak SDK. Please report it either way.

**Logs.** OBS writes everything with a `[bridge60]` prefix: *Help → Log Files → View Current Log*, or tray menu → *OBS Plugin → Show OBS Logs*.

## Packaging

For distro packages (AUR, etc.):

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX=/usr
cmake --build build
DESTDIR="$pkgdir" cmake --install build
```

This installs:

* `bridge60.so` → `lib/obs-plugins`
* data → `share/obs/obs-plugins/bridge60`
* the tray app → `bin/bridge60`
* `hd60s-test`
* the udev rule → `lib/udev/rules.d`
* the desktop file and icons

On Debian-style multiarch layouts, override the plugin directory with `-DBRIDGE60_OBS_PLUGIN_DIR=lib/x86_64-linux-gnu/obs-plugins`. Runtime dependencies are libusb-1.0, OBS, and Python 3 with PyQt6 (or PySide6/PyQt5) for the tray app.
