import SwiftUI

struct GameView: View {
    @ObservedObject private var engine = Engine.shared
    @State private var crown = 0.0
    @State private var lastCrownStep = 0
    @FocusState private var crownFocused: Bool
    @State private var topInset: CGFloat = 0

    var body: some View {
        ZStack {
            FrameView(frames: engine.frames)
                .gesture(lookGesture)
                .onChange(of: fingerDown) { _, down in if !down { endTouch() } }
                .accessibilityLabel("Game")

            if engine.hasQuit {
                quitOverlay
            } else if !engine.has(CCWATCH_IN_MENU) && !engine.has(CCWATCH_LOADING) {
                ControlsView(engine: engine, topInset: topInset)
                    .frame(width: engine.screen.width, height: engine.screen.height)
            }
        }
        // Always exactly cover the whole screen, no matter what size the controls want to be
        .frame(width: engine.screen.width, height: engine.screen.height)
        .ignoresSafeArea()
        .background(GeometryReader { area in
            Color.black.ignoresSafeArea()
                .onAppear { topInset = area.safeAreaInsets.top }
                .onChange(of: area.safeAreaInsets.top) { _, top in topInset = top }
        })
        .focusable()
        .focused($crownFocused)
        .digitalCrownRotation($crown, from: -100_000, through: 100_000, by: 1,
                              sensitivity: .low, isContinuous: false, isHapticFeedbackEnabled: true)
        .onChange(of: crown) { _, value in
            let step = Int(value.rounded())
            if step != lastCrownStep {
                engine.lastCrownTurn = Date()
                CCWatch_Scroll(Int32(lastCrownStep - step))
            }
            lastCrownStep = step
        }
        .onAppear {
            crownFocused = true
            engine.start()
        }
        .sheet(item: $engine.textRequest, onDismiss: {
            CCWatch_CancelText()
            crownFocused = true
        }) { request in
            TextEntryView(request: request)
        }
        .alert(engine.message?.title ?? "", isPresented: messageShown) {
            Button("OK") { }
        } message: {
            Text(engine.message?.text ?? "")
        }
    }

    private var messageShown: Binding<Bool> {
        Binding(get: { engine.message != nil }, set: { shown in
            if shown || engine.message == nil { return }
            engine.message = nil
            CCWatch_DialogClosed()
        })
    }

    @State private var touching = false
    @State private var lastTouch = CGPoint.zero
    // onEnded isn't called when a gesture gets cancelled, e.g. by the text entry sheet appearing.
    // However gesture state is always reset, so use that to detect when the finger is gone.
    @GestureState private var fingerDown = false

    private var lookGesture: some Gesture {
        DragGesture(minimumDistance: 0, coordinateSpace: .local)
            .updating($fingerDown) { _, down, _ in down = true }
            .onChanged { drag in
                lastTouch = drag.location
                if touching {
                    engine.touchMove(drag.location)
                } else {
                    touching = true
                    engine.touchDown(drag.startLocation)
                }
            }
            .onEnded { drag in
                lastTouch = drag.location
                endTouch()
            }
    }

    private func endTouch() {
        if !touching { return }
        touching = false
        engine.touchUp(lastTouch)
    }

    private var quitOverlay: some View {
        ZStack {
            Color.black.opacity(0.7)
            Button("Play") { engine.playAgain() }
                .frame(width: 110)
        }
    }
}

struct FrameView: View {
    @ObservedObject var frames: FrameStore

    var body: some View {
        if let image = frames.image {
            Image(decorative: image, scale: 1)
                .resizable()
                .interpolation(.none)
        } else {
            ZStack {
                Color.black
                ProgressView()
            }
        }
    }
}

struct TextEntryView: View {
    let request: Engine.TextRequest
    @State private var text = ""
    @Environment(\.dismiss) private var dismiss

    var body: some View {
        VStack {
            TextField(request.placeholder.isEmpty ? "Text" : request.placeholder, text: $text)
                .onSubmit(done)
            Button("Done", action: done)
        }
        .onAppear { text = request.text }
    }

    private func done() {
        CCWatch_SubmitText(text)
        dismiss()
    }
}
