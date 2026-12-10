#!/usr/bin/env python3
"""EXPERIMENTAL - Linux support is untested on real hardware; do not use until testing is complete.

bridge60 tray app for Linux: status, settings and plugin management for the bridge60 OBS plugin.

Like the macOS menu bar app, it never touches USB. The OBS plugin owns the HD60 S; this app talks
to it through two files in the bridge60 config directory:
  settings.json  written here, watched by the plugin (changes apply instantly)
  status.json    written by the plugin twice a second

Native OBS uses ~/.config/bridge60. Flatpak OBS (com.obsproject.Studio) has its own config dir,
~/.var/app/com.obsproject.Studio/config/bridge60, so settings are written to both and status is read
from whichever is fresher.

Usage: bridge60 [--status | --settings | --welcome] [--autostart]
Works with PyQt6, PySide6 or PyQt5.
"""
import json
import os
import shutil
import sys
import time

try:
    from PyQt6 import QtCore, QtGui, QtWidgets, QtNetwork
    QT = "PyQt6"
except ImportError:
    try:
        from PySide6 import QtCore, QtGui, QtWidgets, QtNetwork
        QT = "PySide6"
    except ImportError:
        try:
            from PyQt5 import QtCore, QtGui, QtWidgets, QtNetwork
            QT = "PyQt5"
        except ImportError:
            sys.stderr.write("bridge60: needs PyQt6, PySide6 or PyQt5 (e.g. 'sudo pacman -S python-pyqt6',\n"
                             "'sudo apt install python3-pyqt6' or 'sudo dnf install python3-pyqt6').\n")
            sys.exit(1)

Qt = QtCore.Qt
QAction = getattr(QtGui, "QAction", None) or QtWidgets.QAction

APP_ID = "com.bridge60.tray"
OBS_FLATPAK = "com.obsproject.Studio"
HOME = os.path.expanduser("~")
XDG_CONFIG = os.environ.get("XDG_CONFIG_HOME") or os.path.join(HOME, ".config")
XDG_DATA = os.environ.get("XDG_DATA_HOME") or os.path.join(HOME, ".local", "share")
FLATPAK_CONFIG = os.path.join(HOME, ".var", "app", OBS_FLATPAK, "config")
HERE = os.path.dirname(os.path.realpath(__file__))

WELCOME_TITLE = "Thanks for using bridge60!"
WELCOME_TEXT = "Know anyone who uses these capture cards? Be sure to tell them about this program. Enjoy!"


def exec_(obj):
    return obj.exec() if hasattr(obj, "exec") else obj.exec_()


# --------------------------------------------------------------------------- paths

def flatpak_obs_present():
    return os.path.isdir(os.path.join(HOME, ".var", "app", OBS_FLATPAK))


def native_obs_present():
    return bool(shutil.which("obs")) or os.path.isdir(os.path.join(XDG_CONFIG, "obs-studio"))


def support_dirs():
    """bridge60 config dirs, native first. BRIDGE60_DIR overrides (testing)."""
    if os.environ.get("BRIDGE60_DIR"):
        return [os.environ["BRIDGE60_DIR"]]
    dirs = [os.path.join(XDG_CONFIG, "bridge60")]
    if flatpak_obs_present():
        dirs.append(os.path.join(FLATPAK_CONFIG, "bridge60"))
    return dirs


def obs_config_dirs():
    """(label, obs-studio config dir) for each OBS install we can find."""
    out = []
    if native_obs_present() or not flatpak_obs_present():
        out.append(("OBS", os.path.join(XDG_CONFIG, "obs-studio")))
    if flatpak_obs_present():
        out.append(("Flatpak OBS", os.path.join(FLATPAK_CONFIG, "obs-studio")))
    return out


def bundled_plugin_dir():
    """The built plugin (bridge60/bin/64bit/bridge60.so + data) that Install copies from."""
    cands = [os.environ.get("BRIDGE60_PLUGIN_SRC", ""),
             os.path.join(XDG_DATA, "bridge60", "obs-plugin", "bridge60"),
             os.path.join(HERE, "..", "build", "obs-plugin", "bridge60"),
             os.path.join(HERE, "..", "share", "bridge60", "obs-plugin", "bridge60")]
    for c in cands:
        if c and os.path.isfile(os.path.join(c, "bin", "64bit", "bridge60.so")):
            return os.path.normpath(c)
    return None


def system_plugin_path():
    for d in ("/usr/lib/obs-modules/plugins", "/usr/lib64/obs-modules/plugins", "/usr/lib/obs-plugins", "/usr/lib64/obs-plugins", "/usr/local/lib/obs-plugins",
              "/usr/lib/x86_64-linux-gnu/obs-plugins", "/usr/lib/aarch64-linux-gnu/obs-plugins",
              "/usr/local/lib64/obs-plugins"):
        p = os.path.join(d, "bridge60.so")
        if os.path.isfile(p):
            return p
    return None


def read_version(plugin_dir):
    try:
        with open(os.path.join(plugin_dir, "VERSION")) as f:
            return f.read().strip() or "?"
    except OSError:
        return "?" if os.path.isfile(os.path.join(plugin_dir, "bin", "64bit", "bridge60.so")) else None


# --------------------------------------------------------------------------- model

DEFAULTS = {"enabled": True, "color_range": "standard", "fps_limit": 60, "audio": True,
            "crop_mode": "none", "deinterlace": "auto",
            "crop_left": 0, "crop_right": 0, "crop_top": 0, "crop_bottom": 0}


def load_json(path):
    try:
        with open(path) as f:
            d = json.load(f)
        return d if isinstance(d, dict) else None
    except (OSError, ValueError):
        return None


def mtime(path):
    try:
        return os.stat(path).st_mtime_ns
    except OSError:
        return None


def obs_running():
    try:
        for pid in os.listdir("/proc"):
            if pid.isdigit():
                try:
                    with open("/proc/%s/comm" % pid) as f:
                        if f.read().strip() == "obs":
                            return True
                except OSError:
                    pass
    except OSError:
        pass
    return False


class Status:
    def __init__(self, d=None):
        d = d or {}
        self.raw = d
        g = d.get
        self.version = g("version", "")
        self.state = g("state", "unknown")
        self.updated = float(g("updated", 0) or 0)
        self.input_width, self.input_height = int(g("input_width", 0)), int(g("input_height", 0))
        self.interlaced = bool(g("interlaced", False))
        self.input_colorspace = g("input_colorspace", "")
        self.fps = float(g("fps", 0) or 0)
        self.output_width, self.output_height = int(g("output_width", 0)), int(g("output_height", 0))
        self.output_fps = int(g("output_fps", 0))
        self.audio_peak_db = float(g("audio_peak_db", -120))
        self.frames, self.bad_lines, self.sources = int(g("frames", 0)), int(g("bad_lines", 0)), int(g("sources", 0))
        self.last_error = g("last_error", "")

    @property
    def fresh(self):
        # Only the timestamp: Flatpak OBS runs in its own PID namespace, so its pid means nothing here.
        return time.time() - self.updated < 3

    @property
    def rounded_fps(self):
        for r in (24, 25, 30, 50, 60):
            if abs(self.fps - r) < 1.5:
                return r
        return int(round(self.fps))

    @property
    def short_format(self):
        if self.state != "streaming" or self.input_height <= 0:
            return ""
        return "%d%s%d" % (self.input_height, "i" if self.interlaced else "p", self.rounded_fps)


class Bridge60(QtCore.QObject):
    changed = (getattr(QtCore, "pyqtSignal", None) or QtCore.Signal)()

    def __init__(self):
        super().__init__()
        self.settings = dict(DEFAULTS)
        self.settings_mtime = None
        self.status = Status()
        self.obs_running = False
        self.plugin_installs = []   # [(label, dir, version)]
        self._last_proc_scan = 0
        self.load_settings(force=True)
        if not any(os.path.exists(os.path.join(d, "settings.json")) for d in support_dirs()):
            self.save_settings()
        self.refresh()
        self.timer = QtCore.QTimer(self)
        self.timer.timeout.connect(self.refresh)
        self.timer.start(500)

    # settings ------------------------------------------------------------
    def settings_path(self):
        return os.path.join(support_dirs()[0], "settings.json")

    def load_settings(self, force=False):
        p = self.settings_path()
        mt = mtime(p)
        if not force and mt == self.settings_mtime:
            return False
        self.settings_mtime = mt
        d = load_json(p)
        s = dict(DEFAULTS)
        if d:
            for k, v in DEFAULTS.items():
                if k in d and type(d[k]) is type(v):
                    s[k] = d[k]
        if s != self.settings:
            self.settings = s
            return True
        return False

    def save_settings(self):
        data = json.dumps(self.settings, indent=2, sort_keys=True) + "\n"
        for d in support_dirs():
            try:
                os.makedirs(d, exist_ok=True)
                tmp = os.path.join(d, ".settings.json.tmp")
                with open(tmp, "w") as f:
                    f.write(data)
                os.replace(tmp, os.path.join(d, "settings.json"))
            except OSError as e:
                sys.stderr.write("bridge60: could not write settings to %s: %s\n" % (d, e))
        self.settings_mtime = mtime(self.settings_path())

    def set(self, key, value):
        if self.settings.get(key) != value:
            self.settings[key] = value
            self.save_settings()
            self.changed.emit()

    def reset(self):
        self.settings = dict(DEFAULTS)
        self.save_settings()
        self.changed.emit()

    # polling -------------------------------------------------------------
    def refresh(self):
        changed = self.load_settings()
        best = None
        for d in support_dirs():
            s = load_json(os.path.join(d, "status.json"))
            if s is not None and (best is None or float(s.get("updated", 0) or 0) > best.updated):
                best = Status(s)
        best = best or Status()
        if best.raw != self.status.raw:
            self.status = best
            changed = True
        now = time.time()
        if now - self._last_proc_scan > 2:      # scanning /proc is cheap but not free
            self._last_proc_scan = now
            running = obs_running()
            installs = self.find_installs()
            if running != self.obs_running or installs != self.plugin_installs:
                self.obs_running, self.plugin_installs = running, installs
                changed = True
        if changed:
            self.changed.emit()

    @property
    def live(self):
        return self.status.fresh

    def find_installs(self):
        out = []
        for label, cfg in obs_config_dirs():
            d = os.path.join(cfg, "plugins", "bridge60")
            v = read_version(d)
            if v:
                out.append((label, d, v))
        sp = system_plugin_path()
        if sp:
            out.append(("system", sp, "system"))
        return out

    @property
    def plugin_installed(self):
        return bool(self.plugin_installs)

    def headline(self):
        s = self.status
        if not self.settings["enabled"]:
            return "Capture disabled"
        if not self.plugin_installed:
            return "OBS plugin not installed"
        if not self.live:
            return "Waiting for OBS"
        if s.state == "streaming":
            return "Streaming %d×%d @ %d" % (s.input_width, s.input_height, s.rounded_fps)
        if s.state == "no_signal":
            return "No HDMI signal"
        if s.state == "no_device":
            e = s.last_error
            if "permission" in e:
                return "No permission for HD60 S (install the udev rule)"
            if "claim" in e:
                return "HD60 S busy (another app is using it)"
            return "HD60 S not connected"
        if s.state == "starting":
            return "Starting…"
        if s.state == "idle":
            return "Add the HD60 S source in OBS"
        return s.state.capitalize()

    def level(self):
        """'ok' | 'warn' | 'off' | 'idle' for the tray badge."""
        if not self.settings["enabled"]:
            return "off"
        if self.live and self.status.state == "streaming":
            return "ok"
        if self.live and self.status.state in ("no_device", "no_signal"):
            return "warn"
        return "idle"

    # plugin management ---------------------------------------------------
    def install_plugin(self, parent=None):
        src = bundled_plugin_dir()
        if not src:
            return alert(parent, "This copy of bridge60 doesn't include a built plugin.\n\n"
                                 "Run ./scripts/install-linux.sh from the bridge60 source folder.")
        done = []
        try:
            for label, cfg in obs_config_dirs():
                dst = os.path.join(cfg, "plugins", "bridge60")
                if os.path.isdir(dst):
                    shutil.rmtree(dst)
                shutil.copytree(src, dst)
                done.append(label)
        except OSError as e:
            return alert(parent, "Install failed: %s" % e)
        self._last_proc_scan = 0
        self.refresh()
        where = " and ".join(done)
        alert(parent, ("Plugin installed for %s. Restart OBS to load it, then add the \"Elgato HD60 S (bridge60)\" source."
                       if self.obs_running else
                       "Plugin installed for %s. Open OBS and add the \"Elgato HD60 S (bridge60)\" source.") % where)

    def uninstall_plugin(self, parent=None):
        try:
            for label, d, v in self.plugin_installs:
                if label != "system":
                    shutil.rmtree(d)
        except OSError as e:
            alert(parent, "Uninstall failed: %s" % e)
        self._last_proc_scan = 0
        self.refresh()
        if system_plugin_path():
            alert(parent, "bridge60 is also installed system-wide (%s). Remove it with your package manager." % system_plugin_path())

    def bundled_version(self):
        d = bundled_plugin_dir()
        return read_version(d) if d else None

    def open_obs(self, parent=None):
        if shutil.which("obs") and not (flatpak_obs_present() and not native_obs_present()):
            ok = QtCore.QProcess.startDetached("obs", [])
        elif shutil.which("flatpak") and flatpak_obs_present():
            ok = QtCore.QProcess.startDetached("flatpak", ["run", OBS_FLATPAK])
        else:
            ok = False
        if isinstance(ok, tuple):
            ok = ok[0]
        if not ok:
            alert(parent, "Couldn't find OBS. Install it from your package manager or Flathub.")

    def logs_dir(self):
        for label, cfg in obs_config_dirs():
            p = os.path.join(cfg, "logs")
            if os.path.isdir(p):
                return p
        return os.path.join(XDG_CONFIG, "obs-studio", "logs")

    # autostart -----------------------------------------------------------
    AUTOSTART = os.path.join(XDG_CONFIG, "autostart", APP_ID + ".desktop")

    def launch_at_login(self):
        return os.path.isfile(self.AUTOSTART)

    def set_launch_at_login(self, on, parent=None):
        try:
            if on:
                os.makedirs(os.path.dirname(self.AUTOSTART), exist_ok=True)
                exe = shutil.which("bridge60") or os.path.realpath(sys.argv[0])
                with open(self.AUTOSTART, "w") as f:
                    f.write("[Desktop Entry]\nType=Application\nName=bridge60\nIcon=bridge60\n"
                            "Comment=HD60 S capture for OBS\nExec=\"%s\" --autostart\nTerminal=false\n"
                            "X-GNOME-Autostart-enabled=true\n" % exe)
            elif os.path.exists(self.AUTOSTART):
                os.remove(self.AUTOSTART)
        except OSError as e:
            alert(parent, "Couldn't change autostart: %s" % e)


def alert(parent, msg):
    box = QtWidgets.QMessageBox(parent)
    box.setWindowTitle("bridge60")
    box.setText(msg)
    box.setIconPixmap(app_icon().pixmap(48, 48))
    exec_(box)


# --------------------------------------------------------------------------- art

def icon_dir():
    for c in (os.path.join(HERE, "icons"), os.path.join(HERE, "..", "share", "bridge60", "icons"),
              os.path.join(XDG_DATA, "bridge60", "icons"), "/usr/share/bridge60/icons", "/usr/local/share/bridge60/icons"):
        if os.path.isfile(os.path.join(c, "tray-light.png")):
            return c
    return None


def dark_theme():
    pal = QtWidgets.QApplication.palette()
    return pal.color(QtGui.QPalette.ColorRole.Window).lightness() < 128


def app_icon():
    d = icon_dir()
    if d:
        return QtGui.QIcon(os.path.join(d, "bridge60.png"))
    return QtGui.QIcon.fromTheme("bridge60", QtGui.QIcon.fromTheme("camera-video"))


def logo_pixmap(height):
    d = icon_dir()
    if not d:
        return None
    pm = QtGui.QPixmap(os.path.join(d, "logo-light.png" if dark_theme() else "logo-dark.png"))
    return pm.scaledToHeight(height, Qt.TransformationMode.SmoothTransformation) if not pm.isNull() else None


BADGE = {"ok": "#34c759", "warn": "#ff9f0a", "off": "#8e8e93"}


def tray_icon(level):
    d = icon_dir()
    base = QtGui.QPixmap(os.path.join(d, "tray-light.png" if dark_theme() else "tray-dark.png")) if d else QtGui.QPixmap()
    if base.isNull():
        return QtGui.QIcon.fromTheme("camera-video")
    pm = QtGui.QPixmap(base)
    if level in BADGE:
        p = QtGui.QPainter(pm)
        p.setRenderHint(QtGui.QPainter.RenderHint.Antialiasing)
        p.setPen(Qt.PenStyle.NoPen)
        p.setBrush(QtGui.QColor(BADGE[level]))
        r = pm.width() * 0.34
        p.drawEllipse(QtCore.QRectF(pm.width() - r, pm.height() - r, r, r))
        p.end()
    return QtGui.QIcon(pm)


# --------------------------------------------------------------------------- widgets

class LevelMeter(QtWidgets.QWidget):
    def __init__(self):
        super().__init__()
        self.db = -120.0
        self.setFixedHeight(8)
        self.setMinimumWidth(180)
        self.setMaximumWidth(220)

    def set_db(self, db):
        if db != self.db:
            self.db = db
            self.update()

    def paintEvent(self, e):
        frac = max(0.0, min(1.0, (self.db + 60) / 60))
        p = QtGui.QPainter(self)
        p.setRenderHint(QtGui.QPainter.RenderHint.Antialiasing)
        p.setPen(Qt.PenStyle.NoPen)
        r = QtCore.QRectF(self.rect())
        bg = self.palette().color(QtGui.QPalette.ColorRole.WindowText)
        bg.setAlpha(40)
        p.setBrush(bg)
        p.drawRoundedRect(r, 3, 3)
        if frac > 0:
            g = QtGui.QLinearGradient(r.topLeft(), r.topRight())
            g.setColorAt(0, QtGui.QColor("#34c759"))
            g.setColorAt(0.6, QtGui.QColor("#34c759"))
            g.setColorAt(0.8, QtGui.QColor("#ffcc00"))
            g.setColorAt(1, QtGui.QColor("#ff3b30"))
            p.setBrush(QtGui.QBrush(g))
            p.drawRoundedRect(QtCore.QRectF(r.x(), r.y(), r.width() * frac, r.height()), 3, 3)
        p.end()


def caption(text, wrap=True):
    l = QtWidgets.QLabel(text)
    l.setWordWrap(wrap)
    if wrap:
        l.setMinimumWidth(420)
        l.setSizePolicy(QtWidgets.QSizePolicy.Policy.Preferred, QtWidgets.QSizePolicy.Policy.MinimumExpanding)
    f = l.font()
    f.setPointSizeF(f.pointSizeF() * 0.9)
    l.setFont(f)
    l.setEnabled(False)   # theme's secondary text colour
    return l


class StatusWindow(QtWidgets.QWidget):
    def __init__(self, b):
        super().__init__()
        self.b = b
        self.setWindowTitle("bridge60 Status")
        self.setWindowIcon(app_icon())
        self.setFixedWidth(500)
        v = QtWidgets.QVBoxLayout(self)
        v.setContentsMargins(20, 20, 20, 20)
        v.setSpacing(14)

        top = QtWidgets.QHBoxLayout()
        self.logo = QtWidgets.QLabel()
        self.logo.setFixedSize(70, 56)
        self.logo.setAlignment(Qt.AlignmentFlag.AlignCenter)
        top.addWidget(self.logo)
        tv = QtWidgets.QVBoxLayout()
        title = QtWidgets.QLabel("Elgato Game Capture HD60 S")
        f = title.font(); f.setBold(True); f.setPointSizeF(f.pointSizeF() * 1.15); title.setFont(f)
        self.headline = QtWidgets.QLabel()
        self.headline.setEnabled(False)
        tv.addWidget(title)
        tv.addWidget(self.headline)
        top.addLayout(tv, 1)
        self.badge = QtWidgets.QLabel()
        f = self.badge.font(); f.setPointSizeF(f.pointSizeF() * 1.6); f.setBold(True); self.badge.setFont(f)
        self.badge.setStyleSheet("padding: 3px 10px; border-radius: 8px; background: rgba(52,199,89,0.18);")
        top.addWidget(self.badge)
        v.addLayout(top)

        line = QtWidgets.QFrame()
        line.setFrameShape(QtWidgets.QFrame.Shape.HLine)
        line.setFrameShadow(QtWidgets.QFrame.Shadow.Sunken)
        v.addWidget(line)

        self.grid = QtWidgets.QGridLayout()
        self.grid.setHorizontalSpacing(16)
        self.grid.setVerticalSpacing(7)
        self.rows = {}
        for i, k in enumerate(["Input", "Output to OBS", "Deinterlacing", "Input color", "Color range", "Audio",
                               "Level", "Frames", "Line errors", "OBS plugin", "Last error"]):
            kl = QtWidgets.QLabel(k)
            kl.setEnabled(False)
            if k == "Level":
                val = self.meter = LevelMeter()
            else:
                val = QtWidgets.QLabel()
                val.setTextInteractionFlags(Qt.TextInteractionFlag.TextSelectableByMouse)
                val.setWordWrap(k == "Last error")
            self.grid.addWidget(kl, i, 0, Qt.AlignmentFlag.AlignLeft | Qt.AlignmentFlag.AlignVCenter)
            self.grid.addWidget(val, i, 1, Qt.AlignmentFlag.AlignLeft | Qt.AlignmentFlag.AlignVCenter)
            self.rows[k] = (kl, val)
        self.grid.setColumnStretch(1, 1)
        v.addLayout(self.grid)
        b.changed.connect(self.update_view)
        self.update_view()

    def row(self, k, text, show=True):
        kl, val = self.rows[k]
        kl.setVisible(show)
        val.setVisible(show)
        if isinstance(val, QtWidgets.QLabel):
            val.setText(text)

    def update_view(self):
        if not self.isVisible():
            return   # refreshed in showEvent; keeps idle CPU near zero
        b, s = self.b, self.b.status
        live = b.live
        streaming = live and s.state == "streaming"
        pm = logo_pixmap(52)
        if pm:
            self.logo.setPixmap(pm)
        self.headline.setText(b.headline())
        self.badge.setText(s.short_format)
        self.badge.setVisible(streaming and bool(s.short_format))
        self.row("Input", "%d×%d, %.2f fps %s" % (s.input_width, s.input_height, s.fps,
                                                   "interlaced" if s.interlaced else "progressive") if streaming else "—")
        self.row("Output to OBS", "%d×%d, %d fps, YUY2 uncompressed" % (s.output_width, s.output_height, s.output_fps)
                 if streaming else "—")
        self.row("Deinterlacing", "Yadif 2x in OBS (30 frames → 60 fps)" if b.settings["deinterlace"] == "auto"
                 else "Off (combing on motion)", streaming and s.interlaced)
        self.row("Input color", s.input_colorspace if live and s.input_colorspace else "—")
        self.row("Color range", "Expanded (0–255)" if b.settings["color_range"] == "expanded" else "Standard (16–235)")
        self.row("Audio", "Disabled" if not b.settings["audio"] else ("48 kHz stereo PCM" if live else "—"))
        self.meter.set_db(s.audio_peak_db if live and b.settings["audio"] else -120)
        self.row("Frames", str(s.frames) if live else "—")
        self.row("Line errors", str(s.bad_lines) if live else "—")
        inst = ", ".join("%s v%s" % (l, v) if l != "system" else "system-wide" for l, d, v in b.plugin_installs)
        self.row("OBS plugin", (inst + (", %d source(s)" % s.sources if live else "")) if inst else "not installed")
        self.row("Last error", s.last_error, live and bool(s.last_error))

    def showEvent(self, e):
        super().showEvent(e)
        self.update_view()


class SettingsWindow(QtWidgets.QWidget):
    def __init__(self, b):
        super().__init__()
        self.b = b
        self.setWindowTitle("bridge60 Settings")
        self.setWindowIcon(app_icon())
        self.setMinimumSize(560, 470)
        self._updating = False
        v = QtWidgets.QVBoxLayout(self)
        tabs = QtWidgets.QTabWidget()
        v.addWidget(tabs)

        # Capture
        w = QtWidgets.QWidget(); f = QtWidgets.QFormLayout(w)
        self.enabled = QtWidgets.QCheckBox("Capture enabled")
        self.enabled.toggled.connect(lambda on: self.set("enabled", on))
        f.addRow(self.enabled)
        f.addRow(caption("Turn off to release the HD60 S so another app can use it."))
        f.addRow("Input:", QtWidgets.QLabel("HDMI"))
        rr = QtWidgets.QHBoxLayout()
        self.range_std = QtWidgets.QRadioButton("Standard")
        self.range_exp = QtWidgets.QRadioButton("Expanded")
        self.range_std.toggled.connect(lambda on: on and self.set("color_range", "standard"))
        self.range_exp.toggled.connect(lambda on: on and self.set("color_range", "expanded"))
        rr.addWidget(self.range_std); rr.addWidget(self.range_exp); rr.addStretch(1)
        f.addRow("HDMI Color Range:", rr)
        self.fps60 = QtWidgets.QCheckBox("Allow 60 fps")
        self.fps60.toggled.connect(lambda on: self.set("fps_limit", 60 if on else 30))
        f.addRow(self.fps60)
        f.addRow(caption("Encoding quality, bitrate and hardware encoder are set in OBS (Settings → Output), "
                         "since bridge60 hands OBS uncompressed video."))
        tabs.addTab(w, "Capture")

        # Picture
        w = QtWidgets.QWidget(); f = QtWidgets.QFormLayout(w)
        self.deint = QtWidgets.QComboBox()
        self.deint.addItem("Automatic (Yadif 2x)", "auto")
        self.deint.addItem("Off", "off")
        self.deint.currentIndexChanged.connect(lambda i: self.set("deinterlace", self.deint.itemData(i)))
        f.addRow("Deinterlacing:", self.deint)
        f.addRow(caption("Interlaced sources (1080i) show combing on moving edges. Automatic turns on OBS's "
                         "deinterlacer for them, giving smooth 60 fps motion. You can also change it in OBS: "
                         "right-click the source → Deinterlacing."))
        self.crop = QtWidgets.QComboBox()
        for label, val in (("None", "none"), ("4:3 (remove side bars)", "4:3"), ("Custom", "custom")):
            self.crop.addItem(label, val)
        self.crop.currentIndexChanged.connect(lambda i: self.set("crop_mode", self.crop.itemData(i)))
        f.addRow("Crop:", self.crop)
        self.crop_spins = {}
        for key, label, mx in (("crop_left", "Left:", 800), ("crop_right", "Right:", 800),
                               ("crop_top", "Top:", 500), ("crop_bottom", "Bottom:", 500)):
            sp = QtWidgets.QSpinBox()
            sp.setRange(0, mx); sp.setSingleStep(2); sp.setSuffix(" px")
            sp.valueChanged.connect(lambda val, k=key: self.set(k, int(val)))
            f.addRow(label, sp)
            self.crop_spins[key] = (f.labelForField(sp), sp)
        f.addRow(caption("Brightness, contrast, saturation and scaling: use OBS filters on the source "
                         "(right-click → Filters → Color Correction)."))
        tabs.addTab(w, "Picture")

        # Audio
        w = QtWidgets.QWidget(); f = QtWidgets.QFormLayout(w)
        self.audio = QtWidgets.QCheckBox("Capture HDMI audio")
        self.audio.toggled.connect(lambda on: self.set("audio", on))
        f.addRow(self.audio)
        f.addRow("Format:", QtWidgets.QLabel("48 kHz, stereo, 16-bit PCM (uncompressed)"))
        self.meter = LevelMeter()
        f.addRow("Level:", self.meter)
        f.addRow(caption("Volume and A/V sync offset are in OBS: Audio Mixer → ⋮ → Advanced Audio Properties."))
        tabs.addTab(w, "Audio")

        bottom = QtWidgets.QHBoxLayout()
        reset = QtWidgets.QPushButton("Reset Defaults")
        reset.clicked.connect(b.reset)
        bottom.addWidget(reset)
        bottom.addStretch(1)
        bottom.addWidget(caption("Changes apply instantly", wrap=False))
        v.addLayout(bottom)
        b.changed.connect(self.update_view)
        self.update_view()

    def set(self, k, val):
        if not self._updating:
            self.b.set(k, val)

    def update_view(self):
        s = self.b.settings
        self._updating = True
        try:
            self.enabled.setChecked(s["enabled"])
            (self.range_exp if s["color_range"] == "expanded" else self.range_std).setChecked(True)
            self.fps60.setChecked(s["fps_limit"] == 60)
            self.deint.setCurrentIndex(max(0, self.deint.findData(s["deinterlace"])))
            self.crop.setCurrentIndex(max(0, self.crop.findData(s["crop_mode"])))
            for k, (lbl, sp) in self.crop_spins.items():
                sp.setValue(int(s[k]))
                lbl.setVisible(s["crop_mode"] == "custom")
                sp.setVisible(s["crop_mode"] == "custom")
            self.audio.setChecked(s["audio"])
            self.meter.set_db(self.b.status.audio_peak_db if self.b.live else -120)
        finally:
            self._updating = False


class WelcomeWindow(QtWidgets.QWidget):
    def __init__(self, b):
        super().__init__()
        self.b = b
        self.setWindowTitle("Welcome to bridge60")
        self.setWindowIcon(app_icon())
        self.setFixedWidth(460)
        v = QtWidgets.QVBoxLayout(self)
        v.setContentsMargins(26, 26, 26, 26)
        v.setSpacing(16)
        self.logo = QtWidgets.QLabel()
        self.logo.setAlignment(Qt.AlignmentFlag.AlignCenter)
        v.addWidget(self.logo)
        t = QtWidgets.QLabel(WELCOME_TITLE)
        f = t.font(); f.setPointSizeF(f.pointSizeF() * 1.6); f.setBold(True); t.setFont(f)
        t.setAlignment(Qt.AlignmentFlag.AlignCenter)
        v.addWidget(t)
        m = QtWidgets.QLabel(WELCOME_TEXT)
        m.setWordWrap(True)
        m.setAlignment(Qt.AlignmentFlag.AlignCenter)
        v.addWidget(m)
        warn = QtWidgets.QLabel("⚠ Linux support is experimental and still being tested. Expect problems.")
        warn.setWordWrap(True)
        warn.setAlignment(Qt.AlignmentFlag.AlignCenter)
        warn.setStyleSheet("color: #ff9f0a;")
        v.addWidget(warn)
        line = QtWidgets.QFrame(); line.setFrameShape(QtWidgets.QFrame.Shape.HLine)
        v.addWidget(line)
        self.steps = QtWidgets.QLabel()
        self.steps.setTextFormat(Qt.TextFormat.RichText)
        self.steps.setWordWrap(True)
        v.addWidget(self.steps)
        h = QtWidgets.QHBoxLayout()
        self.install = QtWidgets.QPushButton("Install OBS Plugin")
        self.install.clicked.connect(lambda: b.install_plugin(self))
        h.addWidget(self.install)
        h.addStretch(1)
        go = QtWidgets.QPushButton("Get Started")
        go.setDefault(True)
        go.clicked.connect(self.close)
        h.addWidget(go)
        v.addLayout(h)
        b.changed.connect(self.update_view)
        self.update_view()

    def update_view(self):
        pm = logo_pixmap(90)
        if pm:
            self.logo.setPixmap(pm)
        inst = self.b.plugin_installed
        steps = [("✓ OBS plugin installed" if inst else "1. Install the OBS plugin (button below)"),
                 "2. Close any other app using the HD60 S",
                 "3. In OBS: Sources → + → \"Elgato HD60 S (bridge60)\"",
                 "4. For Zoom/Discord/Meet: OBS → Start Virtual Camera"]
        self.steps.setText("<br>".join(s.replace("<", "&lt;") for s in steps))
        self.install.setVisible(not inst and bundled_plugin_dir() is not None)


# --------------------------------------------------------------------------- tray

class Tray(QtCore.QObject):
    def __init__(self, b, app):
        super().__init__()
        self.b, self.app = b, app
        self.windows = {}
        self.has_tray = QtWidgets.QSystemTrayIcon.isSystemTrayAvailable()
        self.icon = QtWidgets.QSystemTrayIcon(app_icon())
        self.menu = QtWidgets.QMenu()
        self.menu.aboutToShow.connect(self.build_menu)
        self.build_menu()
        self.icon.setContextMenu(self.menu)
        self.icon.activated.connect(self.activated)
        self._level = None
        b.changed.connect(self.update_icon)
        self.update_icon()
        if self.has_tray:
            self.icon.show()

    def window(self, name):
        if name not in self.windows:
            self.windows[name] = {"status": StatusWindow, "settings": SettingsWindow, "welcome": WelcomeWindow}[name](self.b)
        return self.windows[name]

    def show(self, name):
        w = self.window(name)
        w.show()
        w.raise_()
        w.activateWindow()

    def activated(self, reason):
        if reason == QtWidgets.QSystemTrayIcon.ActivationReason.Trigger:
            self.show("status")

    def update_icon(self):
        lvl = self.b.level()
        if lvl != self._level:
            self._level = lvl
            self.icon.setIcon(tray_icon(lvl))
        tip = "bridge60: " + self.b.headline()
        if self.icon.toolTip() != tip:
            self.icon.setToolTip(tip)

    def build_menu(self):
        b, m = self.b, self.menu
        m.clear()
        h = m.addAction(b.headline())
        h.setEnabled(False)
        a = m.addAction("Capture Enabled")
        a.setCheckable(True)
        a.setChecked(b.settings["enabled"])
        a.toggled.connect(lambda on: b.set("enabled", on))
        m.addSeparator()
        m.addAction("Status…", lambda: self.show("status"))
        m.addAction("Settings…", lambda: self.show("settings"))
        m.addSeparator()
        pm = m.addMenu("OBS Plugin")
        bv = b.bundled_version()
        if b.plugin_installs:
            for label, d, v in b.plugin_installs:
                x = pm.addAction("Installed system-wide" if label == "system" else "Installed (%s): v%s" % (label, v))
                x.setEnabled(False)
            user_versions = [v for l, d, v in b.plugin_installs if l != "system"]
            if bv and user_versions and any(v != bv for v in user_versions):
                pm.addAction("Update to v%s" % bv, lambda: b.install_plugin())
            elif bv:
                pm.addAction("Reinstall", lambda: b.install_plugin())
            if user_versions:
                pm.addAction("Uninstall", lambda: b.uninstall_plugin())
        else:
            x = pm.addAction("Not installed")
            x.setEnabled(False)
            ia = pm.addAction("Install", lambda: b.install_plugin())
            ia.setEnabled(bv is not None)
        pm.addSeparator()
        pm.addAction("Show Plugins Folder", lambda: open_path(os.path.join(obs_config_dirs()[0][1], "plugins")))
        pm.addAction("Show OBS Logs", lambda: open_path(b.logs_dir()))
        m.addAction("Show OBS" if b.obs_running else "Open OBS", lambda: b.open_obs())
        la = m.addAction("Launch at Login")
        la.setCheckable(True)
        la.setChecked(b.launch_at_login())
        la.toggled.connect(lambda on: b.set_launch_at_login(on))
        m.addSeparator()
        m.addAction("Welcome…", lambda: self.show("welcome"))
        m.addAction("Quit bridge60", self.app.quit)


def open_path(p):
    os.makedirs(p, exist_ok=True)
    QtGui.QDesktopServices.openUrl(QtCore.QUrl.fromLocalFile(p))


# --------------------------------------------------------------------------- main

def welcome_flag():
    return os.path.join(support_dirs()[0], ".welcome-shown")


def main():
    args = sys.argv[1:]
    if "--help" in args or "-h" in args:
        print(__doc__.strip())
        return 0
    want = next((a[2:] for a in args if a in ("--status", "--settings", "--welcome")), None)

    QtCore.QCoreApplication.setApplicationName("bridge60")
    if hasattr(QtGui.QGuiApplication, "setDesktopFileName"):
        QtGui.QGuiApplication.setDesktopFileName(APP_ID)
    app = QtWidgets.QApplication(sys.argv)
    app.setWindowIcon(app_icon())

    # Single instance: hand the request to a running copy (e.g. the OBS "Open bridge60 settings" button).
    name = "bridge60-tray-%d" % os.getuid()
    sock = QtNetwork.QLocalSocket()
    sock.connectToServer(name)
    if sock.waitForConnected(300):
        sock.write((want or "status").encode())
        sock.waitForBytesWritten(300)
        sock.disconnectFromServer()
        return 0
    QtNetwork.QLocalServer.removeServer(name)
    server = QtNetwork.QLocalServer()
    server.listen(name)

    b = Bridge60()
    tray = Tray(b, app)

    def on_conn():
        c = server.nextPendingConnection()
        def read():
            cmd = bytes(c.readAll()).decode(errors="ignore").strip()
            tray.show(cmd if cmd in ("status", "settings", "welcome") else "status")
        c.readyRead.connect(read)
    server.newConnection.connect(on_conn)

    app.setQuitOnLastWindowClosed(not tray.has_tray)
    if not tray.has_tray:
        sys.stderr.write("bridge60: no system tray found (on GNOME, enable the AppIndicator extension). "
                         "Showing the status window instead.\n")
        want = want or "status"

    first = not os.path.exists(welcome_flag())
    if first and "--autostart" not in args:
        try:
            os.makedirs(os.path.dirname(welcome_flag()), exist_ok=True)
            open(welcome_flag(), "w").close()
        except OSError:
            pass
        QtCore.QTimer.singleShot(400, lambda: tray.show("welcome"))
    if want:
        QtCore.QTimer.singleShot(200, lambda: tray.show(want))

    # Let Ctrl+C quit when run from a terminal.
    import signal
    signal.signal(signal.SIGINT, lambda *a: app.quit())
    t = QtCore.QTimer(); t.start(500); t.timeout.connect(lambda: None)
    return exec_(app)


if __name__ == "__main__":
    sys.exit(main())
