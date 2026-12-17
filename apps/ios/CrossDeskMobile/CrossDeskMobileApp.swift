import CoreMotion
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

enum SessionOrientation: String, Codable {
    case automatic, portrait, landscapeLeft, landscapeRight

    @MainActor static var current: Self {
        let scene = UIApplication.shared.connectedScenes
            .compactMap { $0 as? UIWindowScene }
            .first { $0.activationState == .foregroundActive && $0.session.role == .windowApplication && $0.keyWindow != nil }
        switch scene?.effectiveGeometry.interfaceOrientation {
        case .landscapeLeft: return .landscapeLeft
        case .landscapeRight: return .landscapeRight
        default: return .portrait
        }
    }

    static func fromAcceleration(_ acceleration: CMAcceleration) -> Self? {
        let x = acceleration.x, y = acceleration.y, z = acceleration.z
        // Ignore sudden movement, a nearly flat phone and ambiguous diagonal angles.
        let magnitudeSquared = x * x + y * y + z * z
        guard (0.8...1.2).contains(magnitudeSquared),
              max(abs(x), abs(y)) > 0.6, abs(abs(x) - abs(y)) > 0.15 else { return nil }
        if abs(x) > abs(y) {
            // Interface and device landscape orientations have opposite names.
            return x < 0 ? .landscapeRight : .landscapeLeft
        }
        return y < 0 ? .portrait : nil
    }

    var mask: UIInterfaceOrientationMask {
        switch self {
        case .automatic: return .allButUpsideDown
        case .portrait: return .portrait
        case .landscapeLeft: return .landscapeLeft
        case .landscapeRight: return .landscapeRight
        }
    }
}

@MainActor
enum AppOrientation {
    private static var sessionOrientation: SessionOrientation?
    private static var motion: CMMotionManager?

    nonisolated static func setSessionOrientation(_ orientation: SessionOrientation) {
        DispatchQueue.main.async {
            guard sessionOrientation != orientation else { return }
            sessionOrientation = orientation
            update()
        }
    }

    nonisolated static func endSession() {
        DispatchQueue.main.async {
            sessionOrientation = nil
            update()
        }
    }

    nonisolated static func resume() {
        DispatchQueue.main.async { update() }
    }

    static func suspend() {
        motion?.stopAccelerometerUpdates()
        motion = nil
    }

    private static func update() {
        // iPad keeps every orientation available, including in resizable windows.
        guard UIDevice.current.userInterfaceIdiom != .pad else { return }
        guard sessionOrientation == .automatic, UIDevice.current.userInterfaceIdiom == .phone else {
            suspend()
            apply(to: sessionOrientation?.mask ?? .portrait)
            return
        }
        guard UIApplication.shared.applicationState == .active, motion == nil else { return }
        let manager = CMMotionManager()
        guard manager.isAccelerometerAvailable else {
            apply(to: .allButUpsideDown)
            return
        }

        // UIKit's automatic rotation honors Portrait Orientation Lock. Request one
        // orientation at a time without changing the saved automatic preference.
        motion = manager
        apply(to: SessionOrientation.current.mask)
        var previous: SessionOrientation?
        manager.accelerometerUpdateInterval = 0.1
        manager.startAccelerometerUpdates(to: .main) { [weak manager] sample, error in
            guard let manager, manager === motion, UIApplication.shared.applicationState == .active else { return }
            if error != nil {
                suspend()
                apply(to: .allButUpsideDown)
                return
            }
            let next = sample.flatMap { SessionOrientation.fromAcceleration($0.acceleration) }
            defer { previous = next }
            // Require two consecutive readings before requesting a rotation.
            guard let next, next == previous, next.mask != CrossDeskAppDelegate.supportedOrientations else { return }
            apply(to: next.mask)
        }
    }

    private static func apply(to orientations: UIInterfaceOrientationMask) {
        CrossDeskAppDelegate.supportedOrientations = orientations
        guard UIApplication.shared.applicationState == .active else { return }
        for case let scene as UIWindowScene in UIApplication.shared.connectedScenes
            where scene.activationState == .foregroundActive && scene.session.role == .windowApplication {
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
