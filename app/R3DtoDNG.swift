// R3D to DNG - a small Mac front end for the r3d2dng command-line tool.
//
// Open (or drop) an .R3D clip, scrub to a frame, optionally adjust white balance and ISO, and
// export that frame as a DNG. All decoding and DNG writing is done by the bundled r3d2dng tool;
// this file is only the user interface.

import AppKit
import SwiftUI
import UniformTypeIdentifiers

// MARK: - The command-line tool

struct ClipInfo: Decodable {
    let path: String
    let camera: String
    let codec: String
    let lens: String
    let aperture: String
    let focalLength: String
    let shutter: String
    let width: Int
    let height: Int
    let frames: Int
    let fps: Double
    let iso: Double
    let kelvin: Double
    let tint: Double
    let pixelAspect: Double?   // anamorphic squeeze recorded in the clip, 1 for spherical
    let timecodes: [String]
}

struct ToolResult {
    let status: Int32
    let output: String

    /// The tool's error text without its "r3d2dng: " prefix.
    var message: String {
        let text = output.trimmingCharacters(in: .whitespacesAndNewlines)
        return text.hasPrefix("r3d2dng: ") ? String(text.dropFirst(9)) : text
    }
}

enum Tool {
    static var url: URL {
        Bundle.main.url(forAuxiliaryExecutable: "r3d2dng")
            ?? Bundle.main.bundleURL.deletingLastPathComponent().appendingPathComponent("r3d2dng")
    }

    static func run(_ arguments: [String]) async -> ToolResult {
        await withCheckedContinuation { continuation in
            DispatchQueue.global(qos: .userInitiated).async {
                let process = Process()
                let pipe = Pipe()
                process.executableURL = url
                process.arguments = arguments
                process.standardOutput = pipe
                process.standardError = pipe
                process.standardInput = FileHandle.nullDevice
                do {
                    try process.run()
                } catch {
                    continuation.resume(returning: ToolResult(status: -1, output: "The r3d2dng tool could not be started: \(error.localizedDescription)"))
                    return
                }
                let data = pipe.fileHandleForReading.readDataToEndOfFile()
                process.waitUntilExit()
                continuation.resume(returning: ToolResult(status: process.terminationStatus, output: String(decoding: data, as: UTF8.self)))
            }
        }
    }
}

// MARK: - Model

/// The settings a frame is developed with.
struct Develop: Hashable {
    var iso: Int
    var kelvin: Int
    var tint: Double

    var arguments: [String] {
        ["--iso", "\(iso)", "--kelvin", "\(kelvin)", "--tint", String(format: "%g", tint)]
    }
}

private struct PreviewKey: Hashable {
    var frame: Int
    var develop: Develop
    var desqueeze: Double
    var half: Bool   // half-resolution (sharp) rather than quarter-resolution (fast)
}

enum Status: Equatable {
    case idle
    case working(String)
    case exported(URL)
    case failed(String)
}

@MainActor
final class AppModel: ObservableObject {
    static let shared = AppModel()

    @Published private(set) var clipURL: URL?
    @Published private(set) var info: ClipInfo?
    @Published private(set) var asShot = Develop(iso: 800, kelvin: 5600, tint: 0)
    @Published private(set) var preview: NSImage?
    @Published private(set) var previewError: String?
    @Published private(set) var isOpening = false
    @Published private(set) var isRendering = false
    @Published private(set) var isExporting = false
    @Published var status: Status = .idle

    @Published var frame = 0 { didSet { if frame != oldValue { settingsChanged() } } }
    @Published var develop = Develop(iso: 800, kelvin: 5600, tint: 0) { didSet { if develop != oldValue { settingsChanged() } } }

    /// Anamorphic squeeze factor of the lens; 1 means no desqueeze. It is a property of the lens,
    /// not of the development, so "As Shot" leaves it alone and it carries over to the next clip.
    @Published var desqueeze = 1.0 { didSet { if desqueeze != oldValue { settingsChanged() } } }

    private var desqueezeArguments: [String] {
        desqueeze > 1 ? ["--desqueeze", String(format: "%g", desqueeze)] : []
    }

    /// True while a slider is being dragged: previews are rendered smaller and faster, and a sharp
    /// one follows as soon as the slider is released.
    var isScrubbing = false { didSet { if oldValue && !isScrubbing { requestPreview() } } }

    private var shownKey: PreviewKey?
    private var rendering = false
    private let cache = NSCache<NSString, NSImage>()
    private let scratch: URL

    private init() {
        scratch = FileManager.default.temporaryDirectory.appendingPathComponent("R3DtoDNG-\(ProcessInfo.processInfo.processIdentifier)")
        try? FileManager.default.createDirectory(at: scratch, withIntermediateDirectories: true)
        cache.countLimit = 24
    }

    func cleanUp() { try? FileManager.default.removeItem(at: scratch) }

    var frameCount: Int { info?.frames ?? 0 }
    var lastFrame: Int { max(frameCount - 1, 0) }

    var timecode: String {
        guard let info, info.timecodes.indices.contains(frame) else { return "" }
        return info.timecodes[frame]
    }

    // MARK: Opening

    func chooseClip() {
        let panel = NSOpenPanel()
        panel.title = "Open R3D Clip"
        panel.allowsMultipleSelection = false
        panel.canChooseDirectories = false
        if let type = UTType(filenameExtension: "r3d") { panel.allowedContentTypes = [type] }
        if panel.runModal() == .OK, let url = panel.url { open(url) }
    }

    func open(_ url: URL) {
        guard !isOpening else { return }
        isOpening = true
        status = .idle
        Task {
            let result = await Tool.run([url.path, "--info", "--json"])
            isOpening = false
            guard result.status == 0, let info = try? JSONDecoder().decode(ClipInfo.self, from: Data(result.output.utf8)) else {
                status = .failed(result.message.isEmpty ? "This clip could not be read." : result.message)
                return
            }
            cache.removeAllObjects()
            shownKey = nil
            preview = nil
            previewError = nil
            clipURL = url
            self.info = info
            asShot = Develop(iso: info.iso > 0 ? Int(info.iso.rounded()) : 800,
                             kelvin: info.kelvin > 0 ? Int(info.kelvin.rounded()) : 5600,
                             tint: info.tint)
            develop = asShot
            if let recorded = info.pixelAspect, recorded > 1, recorded <= 4 { desqueeze = recorded }
            frame = 0
            requestPreview()
            NSDocumentController.shared.noteNewRecentDocumentURL(url)
        }
    }

    // MARK: Preview

    private func settingsChanged() {
        // "Saved ..." refers to the previous frame or settings; go back to the clip summary.
        if case .exported = status { status = .idle }
        if case .failed = status { status = .idle }
        requestPreview()
    }

    private var wantedKey: PreviewKey? {
        info == nil ? nil : PreviewKey(frame: frame, develop: develop, desqueeze: desqueeze, half: !isScrubbing)
    }

    /// Renders whatever is currently wanted, one preview at a time. Requests made while a render is
    /// running are not queued: when it finishes, only the latest state is rendered.
    func requestPreview() {
        guard !rendering else { return }
        rendering = true
        Task {
            while let key = wantedKey, key != shownKey, let url = clipURL {
                isRendering = true
                let (image, error) = await render(key, clip: url)
                guard clipURL == url else { continue }   // another clip was opened meanwhile
                shownKey = key
                if let image { preview = image }
                previewError = error
            }
            isRendering = false
            rendering = false
        }
    }

    private func render(_ key: PreviewKey, clip: URL) async -> (NSImage?, String?) {
        func cacheKey(half: Bool) -> NSString {
            "\(key.frame)|\(key.develop.iso)|\(key.develop.kelvin)|\(key.develop.tint)|\(key.desqueeze)|\(half)" as NSString
        }
        if let hit = cache.object(forKey: cacheKey(half: true)) ?? cache.object(forKey: cacheKey(half: key.half)) {
            return (hit, nil)
        }
        let file = scratch.appendingPathComponent("\(UUID().uuidString).tif")
        defer { try? FileManager.default.removeItem(at: file) }
        let result = await Tool.run([clip.path, "--frame", "\(key.frame)", "--preview", file.path,
                                     "--preview-res", key.half ? "half" : "quarter"] + key.develop.arguments
                                    + (key.desqueeze > 1 ? ["--desqueeze", String(format: "%g", key.desqueeze)] : []))
        guard result.status == 0, let data = try? Data(contentsOf: file), let image = NSImage(data: data) else {
            return (nil, result.message.isEmpty ? "This frame could not be decoded." : result.message)
        }
        cache.setObject(image, forKey: cacheKey(half: key.half))
        return (image, nil)
    }

    // MARK: Frame navigation

    func step(_ delta: Int) {
        guard info != nil else { return }
        frame = min(max(frame + delta, 0), lastFrame)
    }

    // MARK: Export

    func export() {
        guard let clipURL, info != nil, !isExporting else { return }
        let frame = self.frame
        let develop = self.develop
        let desqueezeArguments = self.desqueezeArguments

        let panel = NSSavePanel()
        panel.title = "Export Frame as DNG"
        panel.nameFieldStringValue = String(format: "%@_%06d.dng", clipURL.deletingPathExtension().lastPathComponent, frame)
        panel.canCreateDirectories = true
        if let type = UTType(filenameExtension: "dng") { panel.allowedContentTypes = [type] }
        if let folder = UserDefaults.standard.url(forKey: "exportFolder") { panel.directoryURL = folder }

        let finish: (NSApplication.ModalResponse) -> Void = { [weak self] response in
            guard let self, response == .OK, let destination = panel.url else { return }
            UserDefaults.standard.set(destination.deletingLastPathComponent(), forKey: "exportFolder")
            self.isExporting = true
            self.status = .working("Exporting frame \(frame)…")
            Task {
                // The save panel has already asked about replacing an existing file.
                let result = await Tool.run([clipURL.path, "--frame", "\(frame)", "-o", destination.path, "--force", "--quiet"] + develop.arguments + desqueezeArguments)
                self.isExporting = false
                self.status = result.status == 0 ? .exported(destination) : .failed(result.message.isEmpty ? "The export failed." : result.message)
            }
        }
        if let window = NSApp.keyWindow ?? NSApp.mainWindow {
            panel.beginSheetModal(for: window, completionHandler: finish)
        } else {
            finish(panel.runModal())
        }
    }
}

// MARK: - Views

struct ContentView: View {
    @EnvironmentObject private var model: AppModel
    @State private var dropTargeted = false

    var body: some View {
        VStack(spacing: 0) {
            ViewerView()
                .frame(maxWidth: .infinity, maxHeight: .infinity)
            if model.info != nil {
                Divider()
                ControlsView()
            }
        }
        .frame(minWidth: 1000, minHeight: 560)
        .navigationTitle(model.clipURL?.lastPathComponent ?? "R3D to DNG")
        .overlay {
            if dropTargeted {
                RoundedRectangle(cornerRadius: 10)
                    .strokeBorder(Color.accentColor, lineWidth: 3)
                    .padding(6)
                    .allowsHitTesting(false)
            }
        }
        .onDrop(of: [.fileURL], isTargeted: $dropTargeted) { providers in
            guard let provider = providers.first else { return false }
            _ = provider.loadObject(ofClass: URL.self) { url, _ in
                guard let url else { return }
                Task { @MainActor in model.open(url) }
            }
            return true
        }
    }
}

struct ViewerView: View {
    @EnvironmentObject private var model: AppModel

    var body: some View {
        ZStack {
            Color.black
            if let image = model.preview {
                Image(nsImage: image)
                    .resizable()
                    .interpolation(.high)
                    .aspectRatio(contentMode: .fit)
                    .accessibilityLabel("Frame \(model.frame) preview")
            } else if model.isOpening || (model.info != nil && model.previewError == nil) {
                ProgressView()
                    .controlSize(.large)
                    .colorScheme(.dark)
            } else if model.info == nil {
                emptyState
            }
            if let error = model.previewError {
                Label(error, systemImage: "exclamationmark.triangle.fill")
                    .foregroundStyle(.white)
                    .padding(12)
                    .background(.black.opacity(0.7), in: RoundedRectangle(cornerRadius: 8))
                    .padding()
            }
        }
        .overlay(alignment: .topTrailing) {
            if model.isRendering && model.preview != nil {
                ProgressView()
                    .controlSize(.small)
                    .colorScheme(.dark)
                    .padding(10)
            }
        }
    }

    private var emptyState: some View {
        VStack(spacing: 14) {
            Image(systemName: "film")
                .font(.system(size: 46, weight: .light))
                .foregroundStyle(.white.opacity(0.55))
            Text("Drop an R3D clip here")
                .font(.title2)
                .foregroundStyle(.white.opacity(0.9))
            Button("Open Clip…") { model.chooseClip() }
                .controlSize(.large)
            if case .failed(let message) = model.status {
                Label(message, systemImage: "exclamationmark.triangle.fill")
                    .foregroundStyle(.yellow)
                    .multilineTextAlignment(.center)
                    .frame(maxWidth: 520)
                    .padding(.top, 6)
            }
        }
        .padding()
    }
}

struct ControlsView: View {
    @EnvironmentObject private var model: AppModel

    private static let isoStops = [100, 125, 160, 200, 250, 320, 400, 500, 640, 800, 1000, 1280, 1600,
                                   2000, 2500, 3200, 4000, 5000, 6400, 8000, 10000, 12800, 25600]

    var body: some View {
        VStack(alignment: .leading, spacing: 12) {
            transport
            develop
            Divider()
            footer
        }
        .padding(.horizontal, 16)
        .padding(.vertical, 12)
    }

    // Frame scrubber.
    private var transport: some View {
        HStack(spacing: 10) {
            Button { model.step(-1) } label: { Image(systemName: "chevron.left") }
                .keyboardShortcut(.leftArrow, modifiers: [])
                .help("Previous frame (←)")
                .disabled(model.frame <= 0)
            Button { model.step(1) } label: { Image(systemName: "chevron.right") }
                .keyboardShortcut(.rightArrow, modifiers: [])
                .help("Next frame (→)")
                .disabled(model.frame >= model.lastFrame)

            Slider(value: Binding(get: { Double(model.frame) },
                                  set: { model.frame = min(max(Int($0.rounded()), 0), model.lastFrame) }),
                   in: 0...Double(max(model.lastFrame, 1)),
                   onEditingChanged: { model.isScrubbing = $0 })
                .accessibilityLabel("Frame")

            Text("Frame")
                .foregroundStyle(.secondary)
            TextField("Frame", value: Binding(get: { model.frame },
                                              set: { model.frame = min(max($0, 0), model.lastFrame) }),
                      format: .number.grouping(.never))
                .textFieldStyle(.roundedBorder)
                .multilineTextAlignment(.trailing)
                .frame(width: 64)
            Text(verbatim: "of \(model.lastFrame)")
                .foregroundStyle(.secondary)
                .monospacedDigit()
            if !model.timecode.isEmpty {
                Text(model.timecode)
                    .font(.system(.body, design: .monospaced))
                    .frame(minWidth: 96, alignment: .trailing)
                    .help("Timecode of this frame")
            }
        }
        // Shift-arrow jumps ten frames.
        .background {
            Group {
                Button("") { model.step(-10) }.keyboardShortcut(.leftArrow, modifiers: .shift)
                Button("") { model.step(10) }.keyboardShortcut(.rightArrow, modifiers: .shift)
            }
            .opacity(0)
            .accessibilityHidden(true)
        }
    }

    // White balance and ISO.
    private var develop: some View {
        HStack(spacing: 10) {
            Text("White balance")
                .foregroundStyle(.secondary)
            Slider(value: Binding(get: { Double(model.develop.kelvin) },
                                  set: { model.develop.kelvin = Int(($0 / 50).rounded()) * 50 }),
                   in: 2000...10000,
                   onEditingChanged: { model.isScrubbing = $0 })
                .frame(minWidth: 120)
                .accessibilityLabel("White balance temperature")
            Text(verbatim: "\(model.develop.kelvin) K")
                .monospacedDigit()
                .frame(width: 62, alignment: .trailing)

            Text("Tint")
                .foregroundStyle(.secondary)
                .padding(.leading, 8)
            Slider(value: Binding(get: { model.develop.tint },
                                  set: { model.develop.tint = $0.rounded() }),
                   in: -50...50,
                   onEditingChanged: { model.isScrubbing = $0 })
                .frame(minWidth: 80, maxWidth: 140)
                .accessibilityLabel("White balance tint")
            Text(String(format: "%+.0f", model.develop.tint))
                .monospacedDigit()
                .frame(width: 30, alignment: .trailing)

            Picker("ISO", selection: $model.develop.iso) {
                ForEach(isoChoices, id: \.self) { Text(verbatim: String($0)).tag($0) }
            }
            .frame(width: 130)
            .padding(.leading, 8)

            Picker("Desqueeze", selection: $model.desqueeze) {
                ForEach(squeezeChoices, id: \.self) { factor in
                    Text(verbatim: factor == 1 ? "Off" : String(format: "%g×", factor)).tag(factor)
                }
            }
            .frame(width: 168)
            .padding(.leading, 8)
            .help("For anamorphic lenses: stretch the image horizontally by the lens's squeeze factor")

            Button("As Shot") { model.develop = model.asShot }
                .disabled(model.develop == model.asShot)
                .help("Back to the white balance and ISO recorded in the clip")
        }
    }

    private static let squeezeFactors: [Double] = [1, 1.25, 1.3, 1.33, 1.5, 1.6, 1.65, 1.8, 2]

    private var squeezeChoices: [Double] {
        Array(Set(Self.squeezeFactors + [model.desqueeze])).sorted()
    }

    private var isoChoices: [Int] {
        Array(Set(Self.isoStops + [model.asShot.iso, model.develop.iso])).sorted()
    }

    // Clip details, status and the export button.
    private var footer: some View {
        HStack(spacing: 12) {
            statusView
                .frame(maxWidth: .infinity, alignment: .leading)
            Button("Open Clip…") { model.chooseClip() }
            Button("Export DNG…") { model.export() }
                .buttonStyle(.borderedProminent)
                .disabled(model.isExporting)
        }
    }

    @ViewBuilder private var statusView: some View {
        switch model.status {
        case .idle:
            Text(clipSummary)
                .foregroundStyle(.secondary)
                .lineLimit(1)
                .truncationMode(.tail)
        case .working(let message):
            HStack(spacing: 8) {
                ProgressView().controlSize(.small)
                Text(message)
            }
        case .exported(let url):
            HStack(spacing: 8) {
                Image(systemName: "checkmark.circle.fill").foregroundStyle(.green)
                Text("Saved \(url.lastPathComponent)")
                    .lineLimit(1)
                    .truncationMode(.middle)
                Button("Show in Finder") { NSWorkspace.shared.activateFileViewerSelecting([url]) }
                    .buttonStyle(.link)
            }
        case .failed(let message):
            Label(message, systemImage: "exclamationmark.triangle.fill")
                .foregroundStyle(.red)
                .lineLimit(2)
        }
    }

    private var clipSummary: String {
        guard let info = model.info else { return "" }
        var parts = [info.camera, "\(info.width) × \(info.height)", String(format: "%.2f fps", info.fps)]
        if !info.lens.isEmpty { parts.append(info.lens) }
        let exposure = [info.shutter.isEmpty ? "" : "\(info.shutter) s", info.aperture].filter { !$0.isEmpty }.joined(separator: " ")
        if !exposure.isEmpty { parts.append(exposure) }
        return parts.filter { !$0.isEmpty }.joined(separator: "  ·  ")
    }
}

// MARK: - App

final class AppDelegate: NSObject, NSApplicationDelegate {
    func applicationShouldTerminateAfterLastWindowClosed(_ sender: NSApplication) -> Bool { true }

    func applicationWillTerminate(_ notification: Notification) {
        MainActor.assumeIsolated { AppModel.shared.cleanUp() }
    }
}

@main
struct R3DtoDNGApp: App {
    @NSApplicationDelegateAdaptor(AppDelegate.self) private var delegate
    @StateObject private var model = AppModel.shared

    var body: some Scene {
        Window("R3D to DNG", id: "main") {
            ContentView()
                .environmentObject(model)
                // Clips opened from Finder ("Open With", or dropped on the Dock icon).
                .onOpenURL { model.open($0) }
                .onAppear {
                    // A clip path given on the command line is opened at launch.
                    if model.clipURL == nil,
                       let path = CommandLine.arguments.dropFirst().first(where: { $0.lowercased().hasSuffix(".r3d") }) {
                        model.open(URL(fileURLWithPath: path))
                    }
                }
        }
        .defaultSize(width: 1100, height: 760)
        .commands {
            CommandGroup(replacing: .newItem) {
                Button("Open Clip…") { model.chooseClip() }
                    .keyboardShortcut("o")
                Button("Export Frame as DNG…") { model.export() }
                    .keyboardShortcut("e")
                    .disabled(model.info == nil || model.isExporting)
            }
        }
    }
}
