#!/bin/sh
# bridge60 Linux installer: builds the OBS plugin from source and installs it for the current user.
#
#   ./scripts/install-linux.sh              install (asks for sudo only for packages + the udev rule)
#   ./scripts/install-linux.sh --no-deps    skip installing build dependencies
#   ./scripts/install-linux.sh --uninstall  remove everything this script installed
#
# Works on Arch/CachyOS/Manjaro/EndeavourOS, Debian/Ubuntu/Mint/Pop!_OS, Fedora/Nobara/RHEL,
# openSUSE, Void, Alpine, Solus and Gentoo; on anything else it tells you what to install.
# Supports native OBS and Flatpak OBS (com.obsproject.Studio).
set -eu

ROOT=$(cd "$(dirname "$0")/.." && pwd)
BUILD="$ROOT/build-linux"
CONFIG="${XDG_CONFIG_HOME:-$HOME/.config}"
DATA="${XDG_DATA_HOME:-$HOME/.local/share}"
BIN="$HOME/.local/bin"
SHARE="$DATA/bridge60"
FLATPAK_OBS="$HOME/.var/app/com.obsproject.Studio"
RULE=/etc/udev/rules.d/60-bridge60.rules

bold() { printf '\033[1m%s\033[0m\n' "$*"; }
info() { printf '  %s\n' "$*"; }
warn() { printf '\033[33m  ! %s\033[0m\n' "$*"; }
die()  { printf '\033[31merror: %s\033[0m\n' "$*" >&2; exit 1; }
have() { command -v "$1" >/dev/null 2>&1; }

SUDO=""
if [ "$(id -u)" -ne 0 ]; then
  if have sudo; then SUDO=sudo; elif have doas; then SUDO=doas; fi
fi
asroot() { if [ -n "$SUDO" ] || [ "$(id -u)" -eq 0 ]; then $SUDO "$@"; else die "need root for: $*"; fi; }

obs_targets() {
  # OBS config dirs to install the plugin into.
  if have obs || [ -d "$CONFIG/obs-studio" ] || [ ! -d "$FLATPAK_OBS" ]; then echo "$CONFIG/obs-studio"; fi
  if [ -d "$FLATPAK_OBS" ]; then echo "$FLATPAK_OBS/config/obs-studio"; fi
}

# ------------------------------------------------------------------ uninstall
if [ "${1:-}" = "--uninstall" ]; then
  bold "Removing bridge60"
  for t in "$CONFIG/obs-studio" "$FLATPAK_OBS/config/obs-studio"; do
    [ -d "$t/plugins/bridge60" ] && rm -rf "$t/plugins/bridge60" && info "removed $t/plugins/bridge60"
  done
  rm -f "$BIN/bridge60" "$BIN/hd60s-test" "$DATA/applications/com.bridge60.tray.desktop" \
        "$DATA/icons/hicolor/256x256/apps/bridge60.png" "$DATA/icons/hicolor/scalable/apps/bridge60.svg" \
        "$CONFIG/autostart/com.bridge60.tray.desktop"
  rm -rf "$SHARE"
  if [ -f "$RULE" ]; then asroot rm -f "$RULE" && info "removed $RULE"; fi
  info "settings kept in $CONFIG/bridge60 (delete it if you like)"
  bold "Done."
  exit 0
fi

# ------------------------------------------------------------------ dependencies
. /etc/os-release 2>/dev/null || true
IDS=" ${ID:-} ${ID_LIKE:-} "
install_deps() {
  bold "Installing build dependencies"
  case "$IDS" in
    *" arch "*|*" cachyos "*|*" manjaro "*|*" endeavouros "*|*" garuda "*|*" artix "*)
      asroot pacman -S --needed --noconfirm base-devel cmake pkgconf libusb python-pyqt6 ;;
    *" debian "*|*" ubuntu "*|*" linuxmint "*|*" pop "*|*" elementary "*|*" zorin "*|*" raspbian "*)
      asroot apt-get update
      asroot apt-get install -y build-essential cmake pkg-config libusb-1.0-0-dev
      asroot apt-get install -y python3-pyqt6 || asroot apt-get install -y python3-pyqt5 \
        || warn "couldn't install PyQt; the tray app won't run (the OBS plugin still works)" ;;
    *" fedora "*|*" rhel "*|*" centos "*|*" rocky "*|*" almalinux "*|*" nobara "*|*" ultramarine "*)
      asroot dnf install -y gcc make cmake pkgconf-pkg-config libusb1-devel python3-pyqt6 ;;
    *" opensuse"*|*" suse "*|*" sles "*)
      asroot zypper --non-interactive install gcc make cmake pkg-config libusb-1_0-devel python3-PyQt6 ;;
    *" void "*)
      asroot xbps-install -Sy base-devel cmake pkg-config libusb-devel python3-PyQt6 ;;
    *" alpine "*)
      asroot apk add build-base cmake pkgconf libusb-dev py3-pyqt6 ;;
    *" solus "*)
      asroot eopkg install -y -c system.devel cmake libusb-devel python-qt6 ;;
    *" gentoo "*)
      asroot emerge --noreplace dev-build/cmake virtual/pkgconfig dev-libs/libusb dev-python/pyqt6 ;;
    *" nixos "*)
      die "On NixOS, run: nix-shell -p cmake pkg-config libusb1 python3Packages.pyqt6 gcc --run './scripts/install-linux.sh --no-deps'" ;;
    *)
      warn "Unknown distro '${ID:-?}'. Install these yourself, then rerun with --no-deps:"
      warn "  C compiler, cmake (>= 3.20), pkg-config, libusb-1.0 development headers, PyQt6 (or PySide6/PyQt5)"
      exit 1 ;;
  esac
}

bold "bridge60 for Linux (EXPERIMENTAL)"
warn "Linux support is untested on real hardware and not ready for use yet."
warn "Continue only if you are helping test it. Press Ctrl+C to cancel, or Enter to continue."
if [ -t 0 ] && [ "${BRIDGE60_YES:-}" != 1 ]; then read -r _; fi
if [ "$(id -u)" -eq 0 ] && [ -n "${SUDO_USER:-}" ]; then
  die "run this as your normal user, not with sudo (it asks for root only when needed)"
fi
[ "$(uname -s)" = Linux ] || die "this script is for Linux"
if [ "${1:-}" != "--no-deps" ]; then install_deps; fi
for t in cmake cc pkg-config; do have "$t" || die "$t not found (install build tools, or drop --no-deps)"; done
pkg-config --exists libusb-1.0 || die "libusb-1.0 development headers not found"

# ------------------------------------------------------------------ build
bold "Building"
cmake -S "$ROOT" -B "$BUILD" -DCMAKE_BUILD_TYPE=Release >/dev/null
cmake --build "$BUILD" -j"$(nproc 2>/dev/null || echo 4)"
STAGED="$BUILD/obs-plugin/bridge60"
[ -f "$STAGED/bin/64bit/bridge60.so" ] || die "build did not produce bridge60.so"

# ------------------------------------------------------------------ install (user)
bold "Installing"
mkdir -p "$SHARE/obs-plugin" "$BIN"
rm -rf "$SHARE/obs-plugin/bridge60"
cp -R "$STAGED" "$SHARE/obs-plugin/"          # kept so the tray app can (re)install the plugin
FOUND_OBS=0
for t in $(obs_targets); do
  mkdir -p "$t/plugins"
  rm -rf "$t/plugins/bridge60"
  cp -R "$STAGED" "$t/plugins/"
  info "OBS plugin -> $t/plugins/bridge60"
  FOUND_OBS=1
done

cp "$BUILD/hd60s-test" "$BIN/hd60s-test"
cp "$ROOT/linux/bridge60-tray.py" "$BIN/bridge60"
chmod +x "$BIN/bridge60"
rm -rf "$SHARE/icons" && cp -R "$ROOT/linux/icons" "$SHARE/icons"
mkdir -p "$DATA/applications" "$DATA/icons/hicolor/256x256/apps" "$DATA/icons/hicolor/scalable/apps"
sed "s|^Exec=bridge60|Exec=$BIN/bridge60|" "$ROOT/linux/com.bridge60.tray.desktop" > "$DATA/applications/com.bridge60.tray.desktop"
cp "$ROOT/linux/icons/bridge60.png" "$DATA/icons/hicolor/256x256/apps/bridge60.png"
cp "$ROOT/linux/icons/bridge60.svg" "$DATA/icons/hicolor/scalable/apps/bridge60.svg"
have update-desktop-database && update-desktop-database "$DATA/applications" 2>/dev/null || true
have gtk-update-icon-cache && gtk-update-icon-cache -q "$DATA/icons/hicolor" 2>/dev/null || true
info "tray app    -> $BIN/bridge60 (also in your app launcher as \"bridge60\")"
info "test tool   -> $BIN/hd60s-test"

# ------------------------------------------------------------------ USB permissions
bold "USB permissions (udev rule, needs root)"
if [ -f "$RULE" ] && cmp -s "$ROOT/linux/60-bridge60.rules" "$RULE"; then
  info "udev rule already installed"
else
  asroot mkdir -p "$(dirname "$RULE")"
  asroot install -m 0644 "$ROOT/linux/60-bridge60.rules" "$RULE"
  if have udevadm; then
    asroot udevadm control --reload-rules || true
    asroot udevadm trigger --subsystem-match=usb --attr-match=idVendor=0fd9 || true
  fi
  info "installed $RULE (unplug and replug the HD60 S if it was already connected)"
fi

# ------------------------------------------------------------------ checks
bold "Checks"
if have lsusb; then
  if lsusb -d 0fd9:005e >/dev/null 2>&1; then info "HD60 S detected on USB"; else warn "HD60 S not detected (plug it into a USB 3 port)"; fi
fi
[ "$FOUND_OBS" = 1 ] || warn "OBS not found; install OBS Studio (package or Flathub), then rerun this script"
case ":$PATH:" in *":$BIN:"*) ;; *) warn "$BIN is not on your PATH; run the tray app as $BIN/bridge60" ;; esac
MEM=$(cat /sys/module/usbcore/parameters/usbfs_memory_mb 2>/dev/null || echo 16)
if [ "$MEM" != 0 ] && [ "$MEM" -lt 16 ]; then
  warn "usbfs_memory_mb is $MEM; bridge60 needs ~9 MB. Raise it: echo 64 | sudo tee /sys/module/usbcore/parameters/usbfs_memory_mb"
fi

bold "Done!"
cat <<EOF
  1. Start (or restart) OBS.
  2. Sources -> + -> "Elgato HD60 S (bridge60)".
  3. Run "bridge60" for the tray icon: status, settings and plugin updates.
  Quick hardware test without OBS:  hd60s-test 5 /tmp/hd60s   (saves a frame + audio.wav)
EOF
