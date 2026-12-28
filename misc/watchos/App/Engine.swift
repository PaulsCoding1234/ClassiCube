import SwiftUI
import WatchKit

/// The most recently rendered frame. Separate from `Engine`, so that new frames don't cause the controls to be redrawn
final class FrameStore: ObservableObject {
    @Published var image: CGImage?
}

/// Swift side of the bridge to the ClassiCube engine, which runs on its own thread
final class Engine: ObservableObject {
    static let shared = Engine()

    struct TextRequest: Identifiable {
        let id = UUID()
        let text: String
        let placeholder: String
    }
    struct Message {
        let title: String
        let text: String
    }

    let frames = FrameStore()
    private let speaker = Speaker()
    private let music   = MusicDownloader()
    /// Turning the crown already provides its own feedback
    var lastCrownTurn = Date.distantPast
    @Published private(set) var flags: Int32 = CCWATCH_LOADING
    @Published var textRequest: TextRequest?
    @Published var message: Message?
    @Published private(set) var hasQuit = false

    let screen = WKInterfaceDevice.current().screenBounds.size
    private let scale  = WKInterfaceDevice.current().screenScale
    private var started = false
    private let frameLock = NSLock()
    private var nextFrame: CGImage?

    func has(_ flag: Int32) -> Bool { flags & flag != 0 }

    func start() {
        if started { return }
        started = true

        let documents = FileManager.default.urls(for: .documentDirectory, in: .userDomainMask)[0]
        let textures  = Bundle.main.path(forResource: "cc_textures", ofType: "zip") ?? ""
        let sounds    = Bundle.main.path(forResource: "cc_audio", ofType: "zip") ?? ""

        // NOTE: C function pointers can't capture anything, so these must go through the shared instance
        let callbacks = CCWatchCallbacks(
            OnFrame: { image, flags in
                if let image { Engine.shared.show(image, flags) }
            },
            OnOpenKeyboard: { text, placeholder in
                let request = TextRequest(text: text.map { String(cString: $0) } ?? "",
                                          placeholder: placeholder.map { String(cString: $0) } ?? "")
                DispatchQueue.main.async { Engine.shared.textRequest = request }
            },
            OnCloseKeyboard: {
                DispatchQueue.main.async { Engine.shared.textRequest = nil }
            },
            OnDialog: { title, text in
                let message = Message(title: title.map { String(cString: $0) } ?? "",
                                      text: text.map { String(cString: $0) } ?? "")
                DispatchQueue.main.async { Engine.shared.message = message }
            },
            OnQuit: {
                DispatchQueue.main.async { Engine.shared.hasQuit = true }
            },
            OnAudioEnabled: { Engine.shared.speaker.setEnabled($0) },
            OnMusicNeeded: { DispatchQueue.main.async { Engine.shared.music.start() } })

        CCWatch_Start(documents.path, textures, sounds,
                      Int32(screen.width * scale), Int32(screen.height * scale), Int32(10 * scale), callbacks)
    }

    /// Called on the engine's thread
    private func show(_ image: CGImage, _ newFlags: Int32) {
        frameLock.lock()
        let alreadyQueued = nextFrame != nil
        nextFrame = image
        frameLock.unlock()
        // If the main thread is falling behind, just replace the frame it hasn't shown yet
        if alreadyQueued { return }

        DispatchQueue.main.async { [self] in
            frameLock.lock()
            let frame = nextFrame
            nextFrame = nil
            frameLock.unlock()

            frames.image = frame
            if flags == newFlags { return }
            let slotChanged = flags >> CCWATCH_SLOT_SHIFT != newFlags >> CCWATCH_SLOT_SHIFT
            let wasLoading  = has(CCWATCH_LOADING)
            flags = newFlags
            if slotChanged && !wasLoading && lastCrownTurn.timeIntervalSinceNow < -0.5 { feedback() }
        }
    }

    func playAgain() {
        hasQuit = false
        CCWatch_Resume()
    }

    func resume() {
        CCWatch_SetActive(true)
        speaker.setActive(true)
        music.resume()
    }

    func pause() {
        CCWatch_SetStick(0, 0)
        CCWatch_SetActive(false)
        speaker.setActive(false)
        // Ask watchOS for a little extra time to finish saving, before it suspends the app
        ProcessInfo.processInfo.performExpiringActivity(withReason: "Saving world") { expired in
            if !expired { _ = CCWatch_WaitSaved(5000) }
        }
    }

    // MARK: Input
    private func pixel(_ value: CGFloat) -> Int32 { Int32(value * scale) }

    func touchDown(_ p: CGPoint) { CCWatch_TouchDown(pixel(p.x), pixel(p.y)) }
    func touchMove(_ p: CGPoint) { CCWatch_TouchMove(pixel(p.x), pixel(p.y)) }
    func touchUp(_ p: CGPoint)   { CCWatch_TouchUp(pixel(p.x),   pixel(p.y)) }

    func feedback() { WKInterfaceDevice.current().play(.click) }

    func press(_ button: CCWatchButton) {
        feedback()
        CCWatch_SetButton(button, true)
        CCWatch_SetButton(button, false)
    }
}
