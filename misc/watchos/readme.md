# ClassiCube for Apple Watch

An experimental, standalone, singleplayer port. Requires watchOS 10 and Xcode.

## Building
1. Open `ClassiCubeWatch.xcodeproj` in Xcode
2. For the simulator, pick a watch simulator and press Run
3. For a real watch, create `Signing.local.xcconfig` as described in `Signing.xcconfig`,
   then pick your watch and press Run. (watch must be in Developer Mode)

## Controls
| Input | Action |
| --- | --- |
| Drag on the world | Look around |
| Tap anywhere on the world | Place a block at the crosshair |
| Hold anywhere on the world | Break the block at the crosshair |
| Cube/hammer button | Swap what tapping and holding do |
| Stick | Up/down walks, left/right turns |
| Digital Crown, or drag the hotbar | Change the held block |
| Tap a block on the hotbar | Hold that block |
| Tap the middle block (`...`) | Inventory |
| Plane | Toggle flying |

## Differences from other platforms
- No multiplayer: watchOS blocks ordinary network sockets on real watches
- No launcher, custom fonts, plugins or file dialogs
- Music (15 MB) is downloaded from Mojang's server the first time the game is played, same as the launcher
  does on other platforms. It's copyrighted, so never add it to this repository
- Sounds and music follow silent mode, and are played by `Audio_watchOS.c` and `App/Speaker.swift`
- Everything is drawn on the CPU (`Graphics_SoftGPU.c`), as watchOS has no public Metal or OpenGL.
  The world is drawn at half resolution, and the frame rate is limited to 30 FPS
- The world is saved to `maps/autosave.cw` when leaving the app, and loaded again at the next launch
