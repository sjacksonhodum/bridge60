// Bridge60 menu bar app: status, settings and plugin management for the Bridge60 OBS plugin.
//
// It never touches USB itself. The OBS plugin owns the HD60 S; this app talks to it through
//   ~/Library/Application Support/Bridge60/settings.json  (written here, watched by the plugin)
//   ~/Library/Application Support/Bridge60/status.json    (written by the plugin twice a second)
import SwiftUI
import AppKit
import ServiceManagement

// MARK: - Paths

enum Paths {
    static let support = FileManager.default.homeDirectoryForCurrentUser
        .appendingPathComponent("Library/Application Support/Bridge60")
    static let settings = support.appendingPathComponent("settings.json")
    static let status = support.appendingPathComponent("status.json")
    static let obsPlugins = FileManager.default.homeDirectoryForCurrentUser
        .appendingPathComponent("Library/Application Support/obs-studio/plugins")
    static let installedPlugin = obsPlugins.appendingPathComponent("bridge60.plugin")
    static var bundledPlugin: URL? { Bundle.main.url(forResource: "bridge60", withExtension: "plugin") }
    static let obsLogs = FileManager.default.homeDirectoryForCurrentUser
        .appendingPathComponent("Library/Application Support/obs-studio/logs")
}

// MARK: - Models

struct B60Settings: Codable, Equatable {
    var enabled = true
    var color_range = "standard"   // "standard" (16-235) | "expanded" (0-255)
    var fps_limit = 60             // 60 | 30
    var audio = true
    var crop_mode = "none"         // "none" | "4:3" | "custom"
    var deinterlace = "auto"       // "auto" (Yadif 2x for interlaced input) | "off"
    var crop_left = 0, crop_right = 0, crop_top = 0, crop_bottom = 0

    static func load() -> B60Settings {
        guard let d = try? Data(contentsOf: Paths.settings) else { return B60Settings() }
        // Decode leniently: missing keys keep their defaults.
        guard let obj = (try? JSONSerialization.jsonObject(with: d)) as? [String: Any] else { return B60Settings() }
        var s = B60Settings()
        if let v = obj["enabled"] as? Bool { s.enabled = v }
        if let v = obj["color_range"] as? String { s.color_range = v }
        if let v = obj["fps_limit"] as? Int { s.fps_limit = v }
        if let v = obj["audio"] as? Bool { s.audio = v }
        if let v = obj["crop_mode"] as? String { s.crop_mode = v }
        if let v = obj["deinterlace"] as? String { s.deinterlace = v }
        if let v = obj["crop_left"] as? Int { s.crop_left = v }
        if let v = obj["crop_right"] as? Int { s.crop_right = v }
        if let v = obj["crop_top"] as? Int { s.crop_top = v }
        if let v = obj["crop_bottom"] as? Int { s.crop_bottom = v }
        return s
    }

    func save() {
        try? FileManager.default.createDirectory(at: Paths.support, withIntermediateDirectories: true)
        let enc = JSONEncoder(); enc.outputFormatting = [.prettyPrinted, .sortedKeys]
        if let d = try? enc.encode(self) { try? d.write(to: Paths.settings, options: .atomic) }
    }
}

struct B60Status: Decodable, Equatable {
    var version = ""
    var state = "unknown"
    var updated: Double = 0
    var pid: Int = 0
    var input_width = 0, input_height = 0
    var interlaced = false
    var input_colorspace = ""
    var fps: Double = 0
    var output_width = 0, output_height = 0, output_fps = 0
    var audio_enabled = true
    var audio_peak_db: Double = -120
    var frames: Int = 0, bad_lines: Int = 0, sources: Int = 0
    var last_error = ""

    var isFresh: Bool { Date().timeIntervalSince1970 - updated < 3 && pidAlive }
    var pidAlive: Bool { pid > 0 && kill(pid_t(pid), 0) == 0 }

    var roundedFPS: Int {
        // Snap to common rates for display (59.94 -> 60 etc.)
        let f = fps
        for r in [24.0, 25, 30, 50, 60] where abs(f - r) < 1.5 { return Int(r) }
        return Int(f.rounded())
    }
    var shortFormat: String {
        guard state == "streaming", input_height > 0 else { return "" }
        return "\(input_height)\(interlaced ? "i" : "p")\(roundedFPS)"
    }
}

// MARK: - Controller

@MainActor
final class Bridge60: ObservableObject {
    @Published var settings = B60Settings.load() { didSet { if settings != oldValue { settings.save() } } }
    @Published var status = B60Status()
    @Published var obsRunning = false
    @Published var pluginInstalledVersion: String? = nil
    @Published var launchAtLogin = SMAppService.mainApp.status == .enabled
    private var timer: Timer?
    private var settingsMTime: Date? = try? Paths.settings.resourceValues(forKeys: [.contentModificationDateKey]).contentModificationDate

    init() {
        if !FileManager.default.fileExists(atPath: Paths.settings.path) { settings.save() }
        refresh()
        timer = Timer.scheduledTimer(withTimeInterval: 0.5, repeats: true) { [weak self] _ in
            Task { @MainActor in self?.refresh() }
        }
    }

    func refresh() {
        // Pick up settings edited elsewhere (OBS button, text editor, scripts) so we never
        // overwrite them with a stale in-memory copy.
        let mt = (try? Paths.settings.resourceValues(forKeys: [.contentModificationDateKey]))?.contentModificationDate
        if mt != settingsMTime {
            settingsMTime = mt
            let disk = B60Settings.load()
            if disk != settings { settings = disk }
        }
        // Keep idle cost near zero: only publish when a window is showing live numbers,
        // or when something the menu bar displays has changed.
        if let d = try? Data(contentsOf: Paths.status), let s = try? JSONDecoder().decode(B60Status.self, from: d) {
            let windowOpen = NSApp.windows.contains { $0.isVisible && $0.styleMask.contains(.titled) }
            let summaryChanged = s.state != status.state || s.shortFormat != status.shortFormat
                || s.isFresh != status.isFresh || s.last_error != status.last_error
            if s != status && (windowOpen || summaryChanged) { status = s }
        }
        let running = !NSRunningApplication.runningApplications(withBundleIdentifier: "com.obsproject.obs-studio").isEmpty
        if running != obsRunning { obsRunning = running }
        let pv = Self.pluginVersion(at: Paths.installedPlugin)
        if pv != pluginInstalledVersion { pluginInstalledVersion = pv }
    }

    // What the menu bar shows.
    var headline: String {
        if !settings.enabled { return "Capture disabled" }
        if pluginInstalledVersion == nil { return "OBS plugin not installed" }
        if !obsRunning || !status.isFresh { return "Waiting for OBS" }
        switch status.state {
        case "streaming": return "Streaming \(status.input_width)×\(status.input_height) @ \(status.roundedFPS)"
        case "no_signal": return "No HDMI signal"
        case "no_device": return status.last_error.contains("claim") ? "HD60 S busy (close Game Capture HD)" : "HD60 S not connected"
        case "starting": return "Starting…"
        case "idle": return "Add the HD60 S source in OBS"
        default: return status.state.capitalized
        }
    }
    var symbol: String {
        if !settings.enabled { return "video.slash" }
        if obsRunning && status.isFresh && status.state == "streaming" { return "video.fill" }
        if obsRunning && status.isFresh && (status.state == "no_device" || status.state == "no_signal") { return "exclamationmark.triangle" }
        return "video"
    }

    // MARK: plugin management
    static func pluginVersion(at url: URL) -> String? {
        let plist = url.appendingPathComponent("Contents/Info.plist")
        guard let d = NSDictionary(contentsOf: plist) else { return nil }
        return d["CFBundleShortVersionString"] as? String ?? "?"
    }
    var bundledVersion: String? { Paths.bundledPlugin.flatMap(Self.pluginVersion) }

    func installPlugin() {
        guard let src = Paths.bundledPlugin else { alert("This copy of bridge60 doesn't contain the OBS plugin."); return }
        do {
            try FileManager.default.createDirectory(at: Paths.obsPlugins, withIntermediateDirectories: true)
            if FileManager.default.fileExists(atPath: Paths.installedPlugin.path) {
                try FileManager.default.removeItem(at: Paths.installedPlugin)
            }
            try FileManager.default.copyItem(at: src, to: Paths.installedPlugin)
            refresh()
            alert(obsRunning ? "Plugin installed. Restart OBS to load it, then add the \"Elgato HD60 S (bridge60)\" source."
                             : "Plugin installed. Open OBS and add the \"Elgato HD60 S (bridge60)\" source.")
        } catch { alert("Install failed: \(error.localizedDescription)") }
    }

    func uninstallPlugin() {
        do { try FileManager.default.removeItem(at: Paths.installedPlugin); refresh() }
        catch { alert("Uninstall failed: \(error.localizedDescription)") }
    }

    func openOBS() {
        if let url = NSWorkspace.shared.urlForApplication(withBundleIdentifier: "com.obsproject.obs-studio") {
            NSWorkspace.shared.openApplication(at: url, configuration: .init())
        } else { alert("OBS isn't installed.") }
    }

    func setLaunchAtLogin(_ on: Bool) {
        do { if on { try SMAppService.mainApp.register() } else { try SMAppService.mainApp.unregister() } }
        catch { alert("Couldn't change login item: \(error.localizedDescription)") }
        launchAtLogin = SMAppService.mainApp.status == .enabled
    }

    func alert(_ msg: String) {
        let a = NSAlert(); a.messageText = "bridge60"; a.informativeText = msg
        NSApp.activate(ignoringOtherApps: true); a.runModal()
    }
}

// MARK: - Images

enum Art {
    static let menuIcon: NSImage = {
        let img = NSImage(named: "MenuIcon") ?? NSImage(systemSymbolName: "video", accessibilityDescription: nil)!
        img.isTemplate = true
        return img
    }()
    static let logo: NSImage? = {
        guard let img = NSImage(named: "Logo") else { return nil }
        img.isTemplate = true
        return img
    }()
}

// MARK: - Views

struct MenuContent: View {
    @EnvironmentObject var b: Bridge60
    @Environment(\.openWindow) private var openWindow

    var body: some View {
        Text(b.headline)
        Toggle("Capture Enabled", isOn: $b.settings.enabled)
        Divider()
        Button("Status…") { openWindow(id: "status"); NSApp.activate(ignoringOtherApps: true) }
            .keyboardShortcut("i")
        Button("Settings…") { openWindow(id: "settings"); NSApp.activate(ignoringOtherApps: true) }
            .keyboardShortcut(",")
        Divider()
        Menu("OBS Plugin") {
            if let v = b.pluginInstalledVersion {
                Text("Installed: v\(v)")
                if let bv = b.bundledVersion, bv != v { Button("Update to v\(bv)") { b.installPlugin() } }
                else { Button("Reinstall") { b.installPlugin() } }
                Button("Uninstall") { b.uninstallPlugin() }
            } else {
                Text("Not installed")
                Button("Install") { b.installPlugin() }
            }
            Divider()
            Button("Show Plugins Folder") { NSWorkspace.shared.open(Paths.obsPlugins) }
            Button("Show OBS Logs") { NSWorkspace.shared.open(Paths.obsLogs) }
        }
        Button(b.obsRunning ? "Show OBS" : "Open OBS") { b.openOBS() }
        Toggle("Launch at Login", isOn: Binding(get: { b.launchAtLogin }, set: { b.setLaunchAtLogin($0) }))
        Divider()
        Button("Welcome…") { openWindow(id: "welcome"); NSApp.activate(ignoringOtherApps: true) }
        Button("Quit bridge60") { NSApp.terminate(nil) }.keyboardShortcut("q")
    }
}

struct StatusView: View {
    @EnvironmentObject var b: Bridge60

    var body: some View {
        let s = b.status
        let live = b.obsRunning && s.isFresh
        VStack(alignment: .leading, spacing: 14) {
            HStack(spacing: 14) {
                Group {
                    if let logo = Art.logo {
                        Image(nsImage: logo).resizable().aspectRatio(contentMode: .fit)
                    } else {
                        Image(systemName: b.symbol).font(.system(size: 34))
                    }
                }
                .foregroundStyle(.primary)
                .frame(width: 64, height: 52)
                .overlay(alignment: .bottomTrailing) {
                    Circle().fill(live && s.state == "streaming" ? Color.green : (live ? Color.orange : Color.gray))
                        .frame(width: 10, height: 10).offset(x: 6, y: 2)
                }
                VStack(alignment: .leading, spacing: 3) {
                    Text("Elgato Game Capture HD60 S").font(.headline)
                    Text(b.headline).foregroundStyle(.secondary)
                }
                Spacer()
                if live && s.state == "streaming" {
                    Text(s.shortFormat)
                        .font(.system(size: 22, weight: .semibold, design: .rounded))
                        .padding(.horizontal, 10).padding(.vertical, 4)
                        .background(.green.opacity(0.15), in: RoundedRectangle(cornerRadius: 8))
                }
            }
            Divider()
            Grid(alignment: .leading, horizontalSpacing: 16, verticalSpacing: 7) {
                row("Input", live && s.state == "streaming"
                    ? "\(s.input_width)×\(s.input_height), \(String(format: "%.2f", s.fps)) fps \(s.interlaced ? "interlaced" : "progressive")" : "—")
                row("Output to OBS", live && s.state == "streaming"
                    ? "\(s.output_width)×\(s.output_height), \(s.output_fps) fps, YUY2 uncompressed" : "—")
                if live && s.state == "streaming" && s.interlaced {
                    row("Deinterlacing", b.settings.deinterlace == "auto" ? "Yadif 2x in OBS (30 frames → 60 fps)" : "Off (combing on motion)")
                }
                row("Input color", live && !s.input_colorspace.isEmpty ? s.input_colorspace : "—")
                row("Color range", b.settings.color_range == "expanded" ? "Expanded (0–255)" : "Standard (16–235)")
                row("Audio", !b.settings.audio ? "Disabled" : (live ? "48 kHz stereo PCM" : "—"))
                GridRow {
                    Text("Level").foregroundStyle(.secondary)
                    LevelMeter(db: live && b.settings.audio ? s.audio_peak_db : -120)
                }
                row("Frames", live ? "\(s.frames)" : "—")
                row("Line errors", live ? "\(s.bad_lines)" : "—")
                row("OBS plugin", b.pluginInstalledVersion.map { "v\($0)" + (live ? ", \(s.sources) source(s)" : "") } ?? "not installed")
                if live && !s.last_error.isEmpty { row("Last error", s.last_error) }
            }
            .font(.system(.body, design: .default))
        }
        .padding(20)
        .frame(width: 460)
    }

    @ViewBuilder func row(_ k: String, _ v: String) -> some View {
        GridRow {
            Text(k).foregroundStyle(.secondary)
            Text(v).textSelection(.enabled)
        }
    }
}

struct LevelMeter: View {
    var db: Double
    var body: some View {
        let frac = max(0, min(1, (db + 60) / 60))
        GeometryReader { g in
            ZStack(alignment: .leading) {
                RoundedRectangle(cornerRadius: 3).fill(.quaternary)
                RoundedRectangle(cornerRadius: 3)
                    .fill(LinearGradient(colors: [.green, .green, .yellow, .red], startPoint: .leading, endPoint: .trailing))
                    .frame(width: g.size.width * frac)
                    .animation(.linear(duration: 0.2), value: frac)
            }
        }
        .frame(height: 8)
        .frame(maxWidth: 220)
    }
}

struct SettingsView: View {
    @EnvironmentObject var b: Bridge60
    var body: some View {
        VStack(spacing: 0) {
            TabView {
                CaptureTab().tabItem { Text("Capture") }
                PictureTab().tabItem { Text("Picture") }
                AudioTab().tabItem { Text("Audio") }
            }
            .padding()
            HStack {
                Button("Reset Defaults") { b.settings = B60Settings() }
                Spacer()
                Text("Changes apply instantly").font(.caption).foregroundStyle(.secondary)
            }
            .padding([.horizontal, .bottom])
        }
        .frame(width: 520, height: 400)
    }
}

struct CaptureTab: View {
    @EnvironmentObject var b: Bridge60
    var body: some View {
        Form {
            Toggle("Capture enabled", isOn: $b.settings.enabled)
            Text("Turn off to release the HD60 S so Game Capture HD can use it.")
                .font(.caption).foregroundStyle(.secondary)
            LabeledContent("Input") { Text("HDMI") }
            Picker("HDMI Color Range", selection: $b.settings.color_range) {
                Text("Standard").tag("standard")
                Text("Expanded").tag("expanded")
            }
            .pickerStyle(.radioGroup).horizontalRadioGroupLayout()
            Toggle("Allow 60 fps", isOn: Binding(get: { b.settings.fps_limit == 60 },
                                                 set: { b.settings.fps_limit = $0 ? 60 : 30 }))
            Text("Encoding quality, bitrate and hardware encoder are set in OBS (Settings → Output), since bridge60 hands OBS uncompressed video.")
                .font(.caption).foregroundStyle(.secondary)
        }
        .formStyle(.grouped)
    }
}

struct PictureTab: View {
    @EnvironmentObject var b: Bridge60
    var body: some View {
        Form {
            Picker("Deinterlacing", selection: $b.settings.deinterlace) {
                Text("Automatic (Yadif 2x)").tag("auto")
                Text("Off").tag("off")
            }
            Text("Interlaced sources (1080i) show combing on moving edges. Automatic turns on OBS's deinterlacer for them, giving smooth 60 fps motion. You can also change it in OBS: right-click the source → Deinterlacing.")
                .font(.caption).foregroundStyle(.secondary)
            Picker("Crop", selection: $b.settings.crop_mode) {
                Text("None").tag("none")
                Text("4:3 (remove side bars)").tag("4:3")
                Text("Custom").tag("custom")
            }
            if b.settings.crop_mode == "custom" {
                Stepper("Left: \(b.settings.crop_left) px", value: $b.settings.crop_left, in: 0...800, step: 2)
                Stepper("Right: \(b.settings.crop_right) px", value: $b.settings.crop_right, in: 0...800, step: 2)
                Stepper("Top: \(b.settings.crop_top) px", value: $b.settings.crop_top, in: 0...500, step: 2)
                Stepper("Bottom: \(b.settings.crop_bottom) px", value: $b.settings.crop_bottom, in: 0...500, step: 2)
            }
            Text("Brightness, contrast, saturation and scaling: use OBS filters on the source (right-click → Filters → Color Correction).")
                .font(.caption).foregroundStyle(.secondary)
        }
        .formStyle(.grouped)
    }
}

struct AudioTab: View {
    @EnvironmentObject var b: Bridge60
    var body: some View {
        Form {
            Toggle("Capture HDMI audio", isOn: $b.settings.audio)
            LabeledContent("Format") { Text("48 kHz, stereo, 16-bit PCM (uncompressed)") }
            LabeledContent("Level") { LevelMeter(db: b.status.isFresh ? b.status.audio_peak_db : -120) }
            Text("Volume and A/V sync offset are in OBS: Audio Mixer → ⋮ → Advanced Audio Properties.")
                .font(.caption).foregroundStyle(.secondary)
        }
        .formStyle(.grouped)
    }
}

struct WelcomeView: View {
    @EnvironmentObject var b: Bridge60

    var body: some View {
        VStack(spacing: 18) {
            if let logo = Art.logo {
                Image(nsImage: logo).resizable().aspectRatio(contentMode: .fit).frame(height: 90)
            }
            Text("Thanks for using bridge60!")
                .font(.system(size: 22, weight: .semibold))
            Text("Know anyone who uses these capture cards? Be sure to tell them about this program. Enjoy!")
                .multilineTextAlignment(.center)
                .foregroundStyle(.secondary)
                .fixedSize(horizontal: false, vertical: true)
            Divider()
            VStack(alignment: .leading, spacing: 8) {
                Label(b.pluginInstalledVersion == nil ? "Install the OBS plugin (button below)" : "OBS plugin installed",
                      systemImage: b.pluginInstalledVersion == nil ? "1.circle" : "checkmark.circle.fill")
                Label("Quit Elgato Game Capture HD if it's open", systemImage: "2.circle")
                Label("In OBS: Sources → + → \"Elgato HD60 S (bridge60)\"", systemImage: "3.circle")
                Label("For Zoom/Discord/FaceTime: OBS → Start Virtual Camera", systemImage: "4.circle")
            }
            .frame(maxWidth: .infinity, alignment: .leading)
            HStack {
                if b.pluginInstalledVersion == nil {
                    Button("Install OBS Plugin") { b.installPlugin() }
                }
                Spacer()
                Button("Get Started") { NSApp.keyWindow?.close() }.keyboardShortcut(.defaultAction)
            }
        }
        .padding(26)
        .frame(width: 440)
    }
}

// Opens the welcome window once, on first launch.
final class AppDelegate: NSObject, NSApplicationDelegate {
    static var openWelcome: (() -> Void)?
    func applicationDidFinishLaunching(_ n: Notification) {
        let key = "welcomeShown"
        guard !UserDefaults.standard.bool(forKey: key) else { return }
        UserDefaults.standard.set(true, forKey: key)
        DispatchQueue.main.asyncAfter(deadline: .now() + 0.5) {
            AppDelegate.openWelcome?()
            NSApp.activate(ignoringOtherApps: true)
        }
    }
}

// Captures SwiftUI's openWindow action so the app delegate can use it.
struct WindowOpenerBridge: View {
    @Environment(\.openWindow) private var openWindow
    var body: some View {
        Color.clear.frame(width: 0, height: 0).onAppear { AppDelegate.openWelcome = { openWindow(id: "welcome") } }
    }
}

// MARK: - App

@main
struct Bridge60App: App {
    @NSApplicationDelegateAdaptor(AppDelegate.self) private var delegate
    @StateObject private var b = Bridge60()

    var body: some Scene {
        MenuBarExtra {
            MenuContent().environmentObject(b)
        } label: {
            HStack(spacing: 3) {
                WindowOpenerBridge()
                Image(nsImage: Art.menuIcon)
                if b.symbol == "video.slash" || b.symbol == "exclamationmark.triangle" {
                    Image(systemName: b.symbol == "video.slash" ? "pause.circle" : "exclamationmark.triangle.fill")
                }
                if !b.status.shortFormat.isEmpty && b.obsRunning && b.status.isFresh && b.settings.enabled {
                    Text(b.status.shortFormat)
                }
            }
        }
        Window("bridge60 Status", id: "status") {
            StatusView().environmentObject(b)
        }
        .windowResizability(.contentSize)
        Window("bridge60 Settings", id: "settings") {
            SettingsView().environmentObject(b)
        }
        .windowResizability(.contentSize)
        Window("Welcome to bridge60", id: "welcome") {
            WelcomeView().environmentObject(b)
        }
        .windowResizability(.contentSize)
    }
}
