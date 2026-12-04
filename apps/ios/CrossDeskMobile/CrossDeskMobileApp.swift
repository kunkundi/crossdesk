import SwiftUI
import UIKit

final class RemoteSessionWindowState: ObservableObject {
    @Published fileprivate(set) var isPointerLocked = false
    @Published fileprivate(set) var scenePhase: ScenePhase?
    var requestPointerLock: ((Bool) -> Void)?

    init(scenePhase: ScenePhase? = nil) {
        self.scenePhase = scenePhase
    }
}

// A presented hosting controller lets UIKit consult the remote session for
// pointer lock without changing the SwiftUI app's root window or home screen.
struct RemoteSessionPresentation: UIViewControllerRepresentable {
    let session: RemoteSessionModel
    @Environment(\.scenePhase) private var scenePhase

    func makeUIViewController(context: Context) -> Presenter {
        Presenter(session: session, scenePhase: scenePhase)
    }

    func updateUIViewController(_ controller: Presenter, context: Context) {
        controller.updateScenePhase(scenePhase)
    }

    static func dismantleUIViewController(_ controller: Presenter, coordinator: ()) {
        controller.endPresentation()
    }

    final class Presenter: UIViewController {
        private let session: RemoteSessionModel
        private var scenePhase: ScenePhase
        private weak var host: SessionHost?
        private var ended = false

        init(session: RemoteSessionModel, scenePhase: ScenePhase) {
            self.session = session
            self.scenePhase = scenePhase
            super.init(nibName: nil, bundle: nil)
        }

        required init?(coder: NSCoder) { fatalError("init(coder:) has not been implemented") }

        override func viewDidAppear(_ animated: Bool) {
            super.viewDidAppear(animated)
            guard !ended, session.sessionVisible, host == nil else { return }
            let host = SessionHost(session: session, scenePhase: scenePhase)
            self.host = host
            present(host, animated: false)
        }

        override func viewDidLoad() {
            super.viewDidLoad()
            view.backgroundColor = .black
        }

        func updateScenePhase(_ phase: ScenePhase) {
            guard scenePhase != phase else { return }
            scenePhase = phase
            host?.updateScenePhase(phase)
        }

        func endPresentation() {
            ended = true
            guard let host else { return }
            host.requestPointerLock(false)
            if let presenter = host.presentingViewController, presenter.presentedViewController === host {
                presenter.dismiss(animated: false)
            }
        }
    }

    private final class SessionHost: UIHostingController<RemoteSessionView> {
        private let windowState: RemoteSessionWindowState
        private var wantsPointerLock = false

        init(session: RemoteSessionModel, scenePhase: ScenePhase) {
            let windowState = RemoteSessionWindowState(scenePhase: scenePhase)
            self.windowState = windowState
            super.init(rootView: RemoteSessionView(session: session, windowState: windowState))
            modalPresentationStyle = .fullScreen
            overrideUserInterfaceStyle = .dark
            windowState.requestPointerLock = { [weak self] enabled in self?.requestPointerLock(enabled) }
            NotificationCenter.default.addObserver(self, selector: #selector(updatePointerLock),
                                                   name: UIPointerLockState.didChangeNotification, object: nil)
        }

        required dynamic init?(coder: NSCoder) { fatalError("init(coder:) has not been implemented") }

        override var prefersPointerLocked: Bool { wantsPointerLock }

        func updateScenePhase(_ phase: ScenePhase) {
            windowState.scenePhase = phase
        }

        func requestPointerLock(_ enabled: Bool) {
            guard wantsPointerLock != enabled else { return }
            wantsPointerLock = enabled
            setNeedsUpdateOfPrefersPointerLocked()
        }

        @objc private func updatePointerLock() {
            let isLocked = viewIfLoaded?.window?.windowScene?.pointerLockState?.isLocked == true
            if windowState.isPointerLocked != isLocked { windowState.isPointerLocked = isLocked }
        }
    }
}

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
    nonisolated static let autoLandscapeKey = "crossdesk.mobile.auto-landscape"
    private static var sessionOrientations: UIInterfaceOrientationMask?

    nonisolated static func beginSession(autoLandscape: Bool) {
        DispatchQueue.main.async { beginSessionOnMain(autoLandscape: autoLandscape) }
    }

    private static func beginSessionOnMain(autoLandscape: Bool) {
        // Preserve the selected policy through repeated transport-ready callbacks.
        guard sessionOrientations == nil else { return }
        let orientations: UIInterfaceOrientationMask = autoLandscape ? .landscape : .allButUpsideDown
        sessionOrientations = orientations
        apply(to: orientations)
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

    var body: some Scene {
        WindowGroup {
            ContentView(session: session)
        }
    }
}
