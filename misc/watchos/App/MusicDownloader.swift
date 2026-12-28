import CryptoKit
import Foundation

/// Downloads the same music as the ClassiCube launcher does on other platforms. (see Resources.c)
/// The music is copyrighted by Mojang, so it can't be bundled with the app. Must only be used on the main thread
final class MusicDownloader {
    /// Name of each song, and the SHA-1 hash of its contents
    private static let songs = [
        ("calm1.ogg", "50a59a4f56e4046701b758ddbb1c1587efa4cadf"),
        ("calm2.ogg", "74da65c99aa578486efa7b69983d3533e14c0d6e"),
        ("calm3.ogg", "14ae57a6bce3d4254daa8be2b098c2d99743cc3f"),
        ("hal1.ogg",  "df1ff11b79757432c5c3f279e5ecde7b63ceda64"),
        ("hal2.ogg",  "ceaaaa1d57dfdfbb0bd4da5ea39628b42897a687"),
        ("hal3.ogg",  "dd85fb564e96ee2dbd4754f711ae9deb08a169f9"),
        ("hal4.ogg",  "5e7d63e75c6e042f452bc5e151276911ef92fed8")
    ]
    private let folder = FileManager.default.urls(for: .documentDirectory, in: .userDomainMask)[0]
        .appendingPathComponent("audio")
    private var wanted = false
    private var announced = false
    private var task: Task<Void, Never>?

    func start() {
        wanted = true
        resume()
    }

    /// Downloads get interrupted when the wrist is lowered, so must be tried again afterwards
    func resume() {
        if !wanted || task != nil || missing.isEmpty { return }
        task = Task { @MainActor in
            await downloadMissing()
            task = nil
        }
    }

    private var missing: [(String, String)] {
        Self.songs.filter { !FileManager.default.fileExists(atPath: folder.appendingPathComponent($0.0).path) }
    }

    @MainActor private func downloadMissing() async {
        let total = Self.songs.count
        if !announced && missing.count == total { CCWatch_MusicProgress(0, Int32(total)) }
        announced = true

        for (name, hash) in missing {
            do {
                try await download(name, hash)
                log("Downloaded \(name)")
                CCWatch_MusicProgress(Int32(total - missing.count), Int32(total))
            } catch {
                // Most likely there's no internet connection, so wait until the app is next opened
                log("Failed to download \(name): \(error)")
                return
            }
        }
    }

    private func download(_ name: String, _ hash: String) async throws {
        let url = URL(string: "https://resources.download.minecraft.net/\(hash.prefix(2))/\(hash)")!
        let (data, _) = try await URLSession.shared.data(from: url)

        let actual = Insecure.SHA1.hash(data: data).map { String(format: "%02x", $0) }.joined()
        if actual != hash { throw URLError(.cannotDecodeContentData) }
        // Atomic, so that a partially written song never gets played
        try data.write(to: folder.appendingPathComponent(name), options: .atomic)
    }

    private func log(_ message: String) {
        FileHandle.standardError.write(Data((message + "\n").utf8))
    }
}
