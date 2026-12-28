import SwiftUI

/// Movement controls, drawn on top of the game
struct ControlsView: View {
    @ObservedObject var engine: Engine
    /// Height of the clock. Finger taps there go to watchOS, instead of to the app
    let topInset: CGFloat
    /// Hotbar is drawn by the engine, and its size depends on the width of the screen
    private var hotbarHeight: CGFloat { 10 + engine.screen.width * 0.163 }

    var body: some View {
        let flying   = engine.has(CCWATCH_FLYING)
        let deleting = engine.has(CCWATCH_DELETING)

        // The rows are separate layers, so that one being too tall can never push the other one out of place
        ZStack {
            HStack(spacing: 0) {
                TapButton(icon: "line.3.horizontal", label: "Menu") { engine.press(CCWATCH_BTN_MENU) }
                TapButton(icon: "airplane", label: "Fly", highlighted: flying) { engine.press(CCWATCH_BTN_FLY) }
                TapButton(icon: deleting ? "hammer.fill" : "cube.fill",
                          label: deleting ? "Tap breaks blocks" : "Tap places blocks",
                          highlighted: deleting) { engine.press(CCWATCH_BTN_MODE) }
            }
            .padding(.leading, 4)
            .padding(.top, max(topInset, 26))
            .frame(maxWidth: .infinity, maxHeight: .infinity, alignment: .topLeading)

            HStack(alignment: .bottom) {
                StickView()
                Spacer()
                VStack(spacing: 6) {
                    HoldButton(icon: "chevron.up", label: flying ? "Up" : "Jump", button: CCWATCH_BTN_UP)
                    if flying {
                        HoldButton(icon: "chevron.down", label: "Down", button: CCWATCH_BTN_DOWN)
                    }
                }
            }
            .padding(.horizontal, 6)
            .padding(.bottom, hotbarHeight + 6)
            .frame(maxWidth: .infinity, maxHeight: .infinity, alignment: .bottom)
        }
    }
}

private struct ButtonFace: View {
    let icon: String
    var highlighted = false
    var pressed = false
    var size: CGFloat = 32

    var body: some View {
        Image(systemName: icon)
            .font(.system(size: 14, weight: .bold))
            .foregroundStyle(highlighted ? Color.yellow : Color.white)
            .frame(width: size, height: size)
            .background(Circle().fill(Color.black.opacity(pressed ? 0.7 : 0.35)))
            .contentShape(Circle())
    }
}

struct TapButton: View {
    let icon: String
    let label: String
    var highlighted = false
    let action: () -> Void
    @GestureState private var fingerDown = false

    var body: some View {
        ButtonFace(icon: icon, highlighted: highlighted, pressed: fingerDown, size: 38)
            // Area that can be touched is bigger than what is visible
            .frame(width: 48, height: 46)
            .contentShape(Rectangle())
            // A normal button ignores the tap when the finger slightly moves, so react to it going down instead
            .gesture(DragGesture(minimumDistance: 0)
                .updating($fingerDown) { _, down, _ in down = true })
            .onChange(of: fingerDown) { _, down in if down { action() } }
            .accessibilityLabel(label)
            .accessibilityAddTraits(.isButton)
            .accessibilityAction(.default, action)
    }
}

/// A button that stays pressed for as long as it is held down
struct HoldButton: View {
    let icon: String
    let label: String
    let button: CCWatchButton
    @State private var pressed = false
    @GestureState private var fingerDown = false

    var body: some View {
        ButtonFace(icon: icon, pressed: pressed, size: 38)
            .gesture(DragGesture(minimumDistance: 0)
                .updating($fingerDown) { _, down, _ in down = true })
            .onChange(of: fingerDown) { _, down in set(down) }
            .onDisappear { set(false) }
            .accessibilityLabel(label)
            .accessibilityAddTraits(.isButton)
    }

    private func set(_ value: Bool) {
        if pressed == value { return }
        pressed = value
        CCWatch_SetButton(button, value)
    }
}

/// Up and down walks, left and right turns. (so that only one finger is needed to get around)
struct StickView: View {
    private let radius: CGFloat = 32
    @State private var offset = CGSize.zero
    @GestureState private var fingerDown = false

    var body: some View {
        ZStack {
            Circle().fill(Color.black.opacity(0.3))
            Circle().strokeBorder(Color.white.opacity(0.4), lineWidth: 1.5)
            Circle().fill(Color.white.opacity(0.6))
                .frame(width: 26, height: 26)
                .offset(offset)
        }
        .frame(width: radius * 2, height: radius * 2)
        .contentShape(Circle())
        .gesture(DragGesture(minimumDistance: 0, coordinateSpace: .local)
            .updating($fingerDown) { _, down, _ in down = true }
            .onChanged { move(to: $0.location) })
        .onChange(of: fingerDown) { _, down in if !down { release() } }
        .onDisappear(perform: release)
        .accessibilityLabel("Movement stick")
    }

    private func move(to point: CGPoint) {
        var x = point.x - radius, y = point.y - radius
        let length = (x * x + y * y).squareRoot(), limit = radius - 8
        if length > limit { x *= limit / length; y *= limit / length }

        offset = CGSize(width: x, height: y)
        CCWatch_SetStick(axis(x / limit), axis(-y / limit))
    }

    private func release() {
        offset = .zero
        CCWatch_SetStick(0, 0)
    }

    /// Ignores small movements, so that it's easy to walk in a straight line
    private func axis(_ value: CGFloat) -> Float {
        let deadzone: CGFloat = 0.25
        if abs(value) < deadzone { return 0 }
        let amount = (abs(value) - deadzone) / (1 - deadzone)
        return Float(value < 0 ? -amount : amount)
    }
}
