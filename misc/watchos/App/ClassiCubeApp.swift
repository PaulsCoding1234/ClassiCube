import SwiftUI
import WatchKit

@main
struct ClassiCubeApp: App {
    @Environment(\.scenePhase) private var scenePhase

    var body: some Scene {
        WindowGroup {
            GameView()
        }
        .onChange(of: scenePhase) { _, phase in
            // The wrist being lowered makes the app inactive, so pause and save the world then
            if phase == .active {
                Engine.shared.resume()
            } else {
                Engine.shared.pause()
            }
        }
    }
}
