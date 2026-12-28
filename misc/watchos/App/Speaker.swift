import AVFoundation

/// Plays the sounds mixed by the engine through the watch's speaker (or connected headphones)
final class Speaker {
    private let queue  = DispatchQueue(label: "ClassiCube speaker")
    private let engine = AVAudioEngine()
    // These are only accessed on the queue
    private var connected = false
    private var enabled = false
    private var active  = true

    init() {
        let center = NotificationCenter.default
        // The system stops the engine when e.g. headphones get connected, or after an alarm has gone off
        for name in [Notification.Name.AVAudioEngineConfigurationChange, AVAudioSession.interruptionNotification] {
            center.addObserver(forName: name, object: nil, queue: nil) { [weak self] _ in
                self?.queue.async { self?.update() }
            }
        }
    }

    /// Whether sounds are turned on in the game's options
    func setEnabled(_ value: Bool) { queue.async { self.enabled = value; self.update() } }
    /// Whether the app is currently being used
    func setActive(_ value: Bool)  { queue.async { self.active  = value; self.update() } }

    private func update() {
        let session = AVAudioSession.sharedInstance()
        if !enabled || !active {
            if !engine.isRunning { return }
            engine.stop()
            try? session.setActive(false)
            return
        }
        if engine.isRunning { return }

        do {
            // Ambient follows silent mode, and doesn't stop music that's already playing
            try session.setCategory(.ambient)
            try session.setActive(true)
            connect()
            try engine.start()
            let outputs = session.currentRoute.outputs.map { $0.portType.rawValue }
            log("Audio started, output: \(outputs.joined(separator: ", ")), volume: \(session.outputVolume)")
        } catch {
            log("Audio failed to start: \(error)")
        }
    }

    private func connect() {
        if connected { return }
        connected = true

        let format = AVAudioFormat(standardFormatWithSampleRate: Double(CCWATCH_SAMPLE_RATE), channels: 2)!
        let source = AVAudioSourceNode(format: format) { isSilence, _, frames, output in
            let buffers = UnsafeMutableAudioBufferListPointer(output)
            guard buffers.count == 2,
                  let left  = buffers[0].mData?.assumingMemoryBound(to: Float.self),
                  let right = buffers[1].mData?.assumingMemoryBound(to: Float.self) else { return noErr }
            if !CCWatch_MixAudio(left, right, Int32(frames)) { isSilence.pointee = true }
            return noErr
        }
        engine.attach(source)
        engine.connect(source, to: engine.mainMixerNode, format: format)
    }

    private func log(_ message: String) {
        FileHandle.standardError.write(Data((message + "\n").utf8))
    }
}
