import SwiftUI
import UIKit

final class CrossDeskAppDelegate: NSObject, UIApplicationDelegate {
    static var supportedOrientations: UIInterfaceOrientationMask =
        UIDevice.current.userInterfaceIdiom == .pad ? .all : .portrait

    func application(_ application: UIApplication,
                     supportedInterfaceOrientationsFor window: UIWindow?)
        -> UIInterfaceOrientationMask {
        Self.supportedOrientations
    }
}

@MainActor
enum AppOrientation {
    private static var sessionOrientations: UIInterfaceOrientationMask?

    private static func lockedLandscape() -> UIInterfaceOrientationMask {
        // A single orientation keeps the current side even when the phone turns upside down.
        let scene = UIApplication.shared.connectedScenes
            .compactMap { $0 as? UIWindowScene }
            .first { $0.activationState == .foregroundActive && $0.keyWindow != nil }
        return scene?.effectiveGeometry.interfaceOrientation == .landscapeLeft ? .landscapeLeft : .landscapeRight
    }

    nonisolated static func setSessionAutoRotate(_ enabled: Bool) {
        DispatchQueue.main.async {
            let orientations: UIInterfaceOrientationMask = enabled ? .allButUpsideDown : lockedLandscape()
            guard sessionOrientations != orientations else { return }
            sessionOrientations = orientations
            apply(to: orientations)
        }
    }

    nonisolated static func endSession() {
        DispatchQueue.main.async {
            sessionOrientations = nil
            apply(to: .portrait)
        }
    }

    nonisolated static func resume() {
        DispatchQueue.main.async {
            apply(to: sessionOrientations ?? .portrait)
        }
    }

    private static func apply(to orientations: UIInterfaceOrientationMask) {
        // iPad keeps every orientation available, including in resizable windows.
        guard UIDevice.current.userInterfaceIdiom != .pad else { return }
        CrossDeskAppDelegate.supportedOrientations = orientations
        guard UIApplication.shared.applicationState == .active else { return }
        for case let scene as UIWindowScene in UIApplication.shared.connectedScenes {
            scene.windows.forEach {
                $0.rootViewController?.setNeedsUpdateOfSupportedInterfaceOrientations()
            }
            scene.requestGeometryUpdate(.iOS(interfaceOrientations: orientations)) { error in
                NSLog("CrossDesk orientation update failed: %@", error.localizedDescription)
            }
        }
    }
}

@main
struct CrossDeskMobileApp: App {
    @UIApplicationDelegateAdaptor(CrossDeskAppDelegate.self) private var appDelegate
    @StateObject private var session = RemoteSessionModel()

    init() {
        MobileTheme.configureSegments()
    }

    var body: some Scene {
        WindowGroup {
            ContentView(session: session)
        }
    }
}
