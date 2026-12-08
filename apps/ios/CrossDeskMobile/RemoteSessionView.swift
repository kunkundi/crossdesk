import SwiftUI
import UIKit
import UniformTypeIdentifiers

private enum RemoteKeyboardPalette {
    static let background = adaptive(light: .systemGray4,
                                     dark: .secondarySystemBackground)
    static let characterKey = adaptive(light: .white,
                                       dark: UIColor(white: 0.36, alpha: 1))
    static let specialKey = adaptive(light: .systemGray2,
                                     dark: UIColor(white: 0.22, alpha: 1))
    static let pressedKey = adaptive(light: .systemGray3,
                                     dark: UIColor(white: 0.48, alpha: 1))
    static let keyText = Color(uiColor: .label)
    static let keyShadow = Color.black.opacity(0.3)

    private static func adaptive(light: UIColor, dark: UIColor) -> Color {
        Color(uiColor: UIColor { traits in
            traits.userInterfaceStyle == .dark ? dark : light
        })
    }
}

private enum RemoteKeyboardMetrics {
    static let keySpacing: CGFloat = 5
    static let rowSpacing: CGFloat = 6
    static let cornerRadius: CGFloat = 7
    static let panelPadding: CGFloat = 6
}

private enum RemoteKeyboardMode: String {
    case system
    case computer
    case shortcuts
}

private struct RemoteViewportState: Equatable {
    var scale: CGFloat = 1
    var offset = CGSize.zero
}

private extension EnvironmentValues {
    var hasVerticalSystemBar: Bool {
        // The vertical bar environment value ships with the iOS 27.1 SDK.
        #if canImport(SwiftUI, _version: 8.0.85)
        if #available(iOS 27.1, *) { return toolbarVerticalEdge != nil }
        #endif
        return false
    }
}

struct RemoteSessionView: View {
    @ObservedObject var session: RemoteSessionModel
    @Environment(\.scenePhase) private var scenePhase
    @Environment(\.displayScale) private var displayScale
    @Environment(\.layoutDirection) private var layoutDirection
    @Environment(\.hasVerticalSystemBar) private var hasVerticalSystemBar
    @StateObject private var mouseInput = RemoteMouseInput()
    @State private var draggedMouseBarCenter: CGPoint?
    @State private var gameActive = false
    @State private var editingGameControls = false
    @State private var surfaceFrame = CGRect.zero
    @State private var controlsFrame = CGRect.zero
    @StateObject private var systemKeyboardContext = RemoteKeyboardInputContext()
    @StateObject private var keyboardGeometry = RemoteKeyboardGeometry()
    @StateObject private var shortcutStore = RemoteShortcutStore()
    @State private var shortcutManagerVisible = false
    @State private var shortcutManagerPlatform = "unknown"
    @State private var previousKeyboardMode: RemoteKeyboardMode = .computer
    @State private var keyboardInputVisible = false
    @State private var keyboardAnchor: CGPoint?
    @State private var keyboardGestureLift: CGFloat?
    @State private var keyboardMode: RemoteKeyboardMode = .system
    @State private var animateSystemKeyboardPresentation = true
    @State private var waitingForSystemKeyboard = false
    @State private var viewport = RemoteViewportState()
    @State private var videoBottom: CGFloat?
    @State private var privacyControlFrames: [CGRect] = []
    @State private var showingFileImporter = false
    @State private var disconnectConfirmationVisible = false
    @State private var cursorPosition: CGPoint?
    @State private var statusMenuVisible = false
    @State private var menuRailWidth: CGFloat = 0
    private static let orbDiameter: CGFloat = 54
    @State private var statusOrbIdle = false
    @State private var statusOrbHovered = false
    @GestureState private var statusOrbPressed = false
    @State private var statusOrbDragTranslation: CGSize?

    var body: some View {
        let isPhone = UIDevice.current.userInterfaceIdiom == .phone
        let videoEdges: Edge.Set = hasVerticalSystemBar ? .all : (isPhone ? .bottom : [])
        let menuDocksRight = statusMenuVisible && menuRailWidth > 0
        let visibleViewport = menuDocksRight ? RemoteViewportState() : viewport
        let mouseLayout = virtualMouseLayout
        let mousePan = menuDocksRight ? nil : mouseLayout?.pan
        let lift = menuDocksRight ? 0 : keyboardLift(mousePan: mousePan ?? .zero)
        ZStack {
            Color.black.ignoresSafeArea()
            GeometryReader { proxy in
                ZStack(alignment: .topLeading) {
                    if let videoRect = RemoteVideoGeometry.aspectFitRect(
                        containerSize: proxy.size,
                        videoSize: session.displayGeometrySize
                    ) {
                        ZStack(alignment: .topLeading) {
                            NativeVideoView(
                                frames: session.videoFrames,
                                onFrameSubmitted: session.recordVideoFrameSubmission,
                                pictureInPicture: session.pictureInPicture
                            )

                            if (mouseLayout == nil && (!session.nativeTouchEnabled || gameActive)) || mouseInput.showsHardwareCursor,
                               !gameActive || !session.supportsRelativeMouse, let cursorPosition = session.viewOnly ? session.remoteCursorPosition : cursorPosition,
                               session.hasVideoFrame, session.remoteCursorShape != 1 {
                                RemoteCursorOverlay(
                                    normalizedPosition: cursorPosition,
                                    normalizedVisualOffset:
                                        session.remoteCursorVisualOffset,
                                    contentSize: videoRect.size,
                                    viewportScale: visibleViewport.scale,
                                    bitmap: cursorBitmap(in: proxy.size),
                                    shape: session.remoteCursorShape
                                )
                                .allowsHitTesting(false)
                            }
                        }
                            .frame(width: videoRect.width,
                                   height: videoRect.height)
                            .onGeometryChange(for: CGFloat.self) { $0.frame(in: .global).maxY } action: { videoBottom = $0 }
                            .position(x: videoRect.midX, y: videoRect.midY)
                            .scaleEffect(visibleViewport.scale, anchor: .center)
                            .offset(x: visibleViewport.offset.width + (mousePan?.width ?? 0),
                                    y: visibleViewport.offset.height + (mousePan?.height ?? 0) - lift)
                    }

                    RemoteTouchInputView(
                        mouseInput: mouseInput,
                        keyboardGeometry: keyboardInputVisible ? keyboardGeometry : nil,
                        keyboardLift: lift,
                        keyboardViewportChanged: keyboardInputVisible ? updateKeyboardViewport : nil,
                        hardwareInputEnabled: !session.viewOnly && session.isConnected && session.hasVideoFrame && scenePhase == .active
                            && !gameActive && !statusMenuVisible && !disconnectConfirmationVisible
                            && !showingFileImporter && !shortcutManagerVisible && !session.privacyScreen.unlockNotice
                            && session.remoteUpdateMessage == nil,
                        captureKeyboard: !keyboardInputVisible || keyboardMode != .system,
                        sendKey: session.sendKeyState,
                        sendLayoutText: session.supportsTextInput ? session.sendSystemTextEdit : nil,
                        keyboardInputContext: systemKeyboardContext,
                        videoSize: session.displayGeometrySize,
                        viewOnly: session.viewOnly,
                        nativeTouch: session.nativeTouchEnabled && scenePhase == .active,
                        nativePen: session.supportsNativePen,
                        sendTouch: { session.bridge.sendTouch(contacts: $0, display: session.selectedDisplay) },
                        fixedPicture: session.preferences.fixedPicture,
                        virtualMousePan: mousePan,
                        controlMode: session.preferences.mouseControlMode,
                        remoteCursorPosition: session.remoteCursorPosition,
                        remoteCursorPositionRevision: session.remoteCursorPositionRevision,
                        viewportScale: visibleViewport.scale,
                        viewportOffset: visibleViewport.offset,
                        viewportChanged: { scale, offset in
                            guard !menuDocksRight else { return }
                            // Scale and offset describe one affine transform.
                            // Publish them atomically so all layers observe the
                            // same viewport.
                            viewport = RemoteViewportState(scale: scale,
                                                           offset: offset)
                        },
                        move: { x, y in
                            mouseInput.position(x: x, y: y)
                            cursorPosition = CGPoint(x: CGFloat(x), y: CGFloat(y))
                            session.bridge.sendPointer(x: x, y: y, action: .move)
                        },
                        leftDown: { x, y in
                            mouseInput.position(x: x, y: y)
                            mouseInput.setGestureLeft(true)
                        },
                        leftUp: { x, y in
                            mouseInput.position(x: x, y: y)
                            mouseInput.setGestureLeft(false)
                        },
                        rightClick: { x, y in
                            mouseInput.position(x: x, y: y)
                            mouseInput.clickRight()
                        },
                        scroll: { x, y, dx, dy in
                            mouseInput.position(x: x, y: y)
                            cursorPosition = CGPoint(x: CGFloat(x), y: CGFloat(y))
                            session.bridge.sendScrollX(x, y: y,
                                                       deltaX: dx, deltaY: dy)
                        }
                    )
                    .frame(width: proxy.size.width, height: proxy.size.height)
                    .allowsHitTesting(!statusMenuVisible && !gameActive && session.hasVideoFrame)

                }
                .frame(width: proxy.size.width, height: proxy.size.height)
                .clipped()
                .onAppear { surfaceFrame = proxy.frame(in: .global) }
                .onValueChange(of: proxy.frame(in: .global)) { surfaceFrame = $0 }
            }
            // Fit the entire frame beside the rail without changing the saved zoom and pan.
            .padding(.trailing, menuDocksRight ? menuRailWidth + 16 : 0)
            // Remote pointer coordinates are measured from the left edge of the video.
            .environment(\.layoutDirection, .leftToRight)
            // Video and input can use the home indicator area together.
            // Floating controls still use the safe area around the display cutout.
            .ignoresSafeArea(.container, edges: menuDocksRight ? videoEdges.intersection(.vertical) : videoEdges)
            .ignoresSafeArea(.keyboard)
            .transaction { transaction in
                transaction.animation = nil
                transaction.disablesAnimations = true
            }

            if !session.hasVideoFrame {
                VStack(spacing: 12) {
                    ProgressView()
                        .tint(.white)
                    Text(session.videoStatus)
                        .font(.callout.monospacedDigit())
                        .foregroundStyle(.white)
                }
                .padding(20)
                .background(.black.opacity(0.55), in: RoundedRectangle(cornerRadius: 14))
                .allowsHitTesting(true)
            }

            if keyboardInputVisible {
                ZStack {
                    if keyboardMode == .system {
                        RemoteSystemKeyboard(session: session,
                            inputContext: systemKeyboardContext,
                            geometry: keyboardGeometry,
                            animatePresentation: animateSystemKeyboardPresentation,
                            didPresent: { waitingForSystemKeyboard = false },
                            shortcuts: shortcutStore.pinned(platform: session.remotePlatform.rawValue),
                            sendShortcut: session.sendShortcut,
                            showShortcuts: { previousKeyboardMode = .shortcuts; keyboardMode = .shortcuts },
                            switchKeyboard: { keyboardMode = .computer },
                            dismiss: { keyboardInputVisible = false })
                    }
                    if keyboardMode != .system || waitingForSystemKeyboard {
                        dockedKeyboard
                    }
                }
                .zIndex(20)
            }

            floatingStatusControls(mouseLayout: mouseLayout, keyboardLift: lift)
                .zIndex(30)

            if session.isConnected && session.privacyScreen.unlockNotice {
                privacyUnlockOverlay.zIndex(60)
            }
            if disconnectConfirmationVisible {
                disconnectConfirmationOverlay
                    .zIndex(50)
            }
        }
        .background {
            Color.clear
                .onGeometryChange(for: CGFloat.self) { proxy in
                    let size = proxy.size
                    guard size.width >= 560 && size.width > size.height else { return 0 }
                    return min(304, max(268, size.width * 0.4))
                } action: { menuRailWidth = $0 }
                .ignoresSafeArea(.keyboard)
        }
        .onPreferenceChange(PrivacyControlFrames.self) { privacyControlFrames = $0 }
        .statusBarHidden(isPhone || hasVerticalSystemBar)
        .persistentSystemOverlays(isPhone ? .hidden : .automatic)
        .alert(NSLocalizedString("升级提示", comment: ""), isPresented: Binding(
            get: { !session.privacyScreen.unlockNotice && session.remoteUpdateMessage != nil },
            set: { if !$0 && !session.privacyScreen.unlockNotice { session.dismissRemoteUpdate() } }
        )) {
            Button(NSLocalizedString("知道了", comment: ""), role: .cancel) { session.dismissRemoteUpdate() }
        } message: {
            Text(session.remoteUpdateMessage ?? "")
        }
        .onValueChange(of: session.privacyScreen.unlockNotice) { visible in
            if visible {
                gameActive = false
                mouseInput.releaseAll()
                keyboardInputVisible = false
                shortcutManagerVisible = false
            }
        }
        .onAppear {
            gameActive = !session.viewOnly && session.preferences.gameMode && !session.privacyScreen.unlockNotice
            mouseInput.send = { x, y, flag, wheel in
                cursorPosition = CGPoint(x: CGFloat(x), y: CGFloat(y))
                if flag == 1 || flag == 3 || flag == 5 { systemKeyboardContext.remoteFocusWillChange() }
                switch flag {
                case 0: session.bridge.sendPointer(x: x, y: y, action: .move)
                case 1: session.bridge.sendPointer(x: x, y: y, action: .leftDown)
                case 2: session.bridge.sendPointer(x: x, y: y, action: .leftUp)
                case 3: session.bridge.sendPointer(x: x, y: y, action: .rightDown)
                case 4: session.bridge.sendPointer(x: x, y: y, action: .rightUp)
                case 5: session.bridge.sendPointer(x: x, y: y, action: .middleDown)
                case 6: session.bridge.sendPointer(x: x, y: y, action: .middleUp)
                case 7: session.bridge.sendScrollX(x, y: y, deltaX: 0, deltaY: wheel)
                default: break
                }
            }
            if let point = session.remoteCursorPosition {
                mouseInput.position(x: Float(point.x), y: Float(point.y))
            }
        }
        .onDisappear {
            editingGameControls = false
            mouseInput.releaseAll()
            mouseInput.send = nil
            mouseInput.lastPrimaryInput = nil
            keyboardInputVisible = false
            viewport = RemoteViewportState()
            cursorPosition = nil
            statusMenuVisible = false
            statusOrbDragTranslation = nil
            statusOrbHovered = false
            statusOrbIdle = false
        }
        .onValueChange(of: session.selectedDisplay) { _ in
            gameActive = false
            mouseInput.lastPrimaryInput = nil
            keyboardAnchor = nil
            keyboardGestureLift = nil
            systemKeyboardContext.remoteFocusWillChange()
            mouseInput.releaseAll()
            mouseInput.position(x: 0.5, y: 0.5)
            cursorPosition = nil
            viewport = RemoteViewportState()
        }
        .onValueChange(of: session.nativeTouchEnabled) { _ in
            mouseInput.showsHardwareCursor = false
        }
        .onValueChange(of: gameActive) { active in
            if !active { editingGameControls = false }
        }
        .onValueChange(of: session.preferences.mouseControlMode) { _ in
            mouseInput.releaseAll()
            cursorPosition = session.remoteCursorPosition
            if let point = cursorPosition {
                mouseInput.position(x: Float(point.x), y: Float(point.y))
            }
        }
        .onValueChange(of: scenePhase) { phase in
            if phase != .active { mouseInput.releaseAll() }
            if phase == .background { keyboardInputVisible = false }
        }
        .onValueChange(of: keyboardInputVisible) { visible in
            keyboardGestureLift = nil
            keyboardAnchor = visible ? mouseInput.lastPrimaryInput : nil
            if !visible {
                animateSystemKeyboardPresentation = true
                waitingForSystemKeyboard = false
            }
        }
        .onValueChange(of: session.isConnected) { connected in
            if !connected {
                gameActive = false
                mouseInput.releaseAll()
                keyboardInputVisible = false
                shortcutManagerVisible = false
            }
        }
        .onValueChange(of: session.remoteCursorPositionRevision) { _ in
            guard !mouseInput.hasVirtualButton, mouseInput.hardwareButtons == 0, let position = session.remoteCursorPosition else { return }
            mouseInput.position(x: Float(position.x), y: Float(position.y))
            cursorPosition = position
        }
        .fileImporter(isPresented: $showingFileImporter,
                      allowedContentTypes: [.item],
                      allowsMultipleSelection: false) { result in
            if case let .success(urls) = result, let url = urls.first {
                session.sendFile(url)
            } else if case .failure = result {
                session.fileImportFailed()
            }
        }
        .fullScreenCover(isPresented: $shortcutManagerVisible, onDismiss: {
            if session.isConnected && scenePhase == .active && !session.privacyScreen.unlockNotice {
                keyboardMode = .shortcuts
                keyboardInputVisible = true
            }
        }) {
            RemoteShortcutManager(store: shortcutStore, platform: shortcutManagerPlatform)
        }
    }

    private var privacyUnlockOverlay: some View {
        ZStack {
            Color.black.opacity(0.28).ignoresSafeArea().contentShape(Rectangle()).onTapGesture { }
            VStack(spacing: 0) {
                VStack(spacing: 12) {
                    Text(NSLocalizedString("隐私屏已被解锁", comment: "")).font(.headline)
                    Text(NSLocalizedString("被控端已通过组合键解除隐私屏。点击“锁定”将重新开启隐私屏，并禁止本机使用组合键解锁。", comment: ""))
                        .font(.subheadline).foregroundStyle(.secondary)
                    let feedback = session.privacyScreen.feedback(at: session.privacyClock)
                    if !feedback.isEmpty { Text(feedback).font(.caption).foregroundStyle(.secondary) }
                }.padding(24)
                Divider()
                HStack(spacing: 0) {
                    Button(NSLocalizedString("确认", comment: "")) { session.privacyScreen.unlockNotice = false }
                        .frame(maxWidth: .infinity, minHeight: 48)
                    Divider().frame(height: 48)
                    Button(NSLocalizedString("锁定", comment: "")) { session.lockPrivacyScreen() }
                        .fontWeight(.semibold).frame(maxWidth: .infinity, minHeight: 48)
                        .disabled(session.viewOnly || !session.privacyScreen.canLock(at: session.privacyClock))
                }
            }
            .background(.regularMaterial, in: RoundedRectangle(cornerRadius: 16))
            .clipShape(RoundedRectangle(cornerRadius: 16))
            .shadow(color: .black.opacity(0.2), radius: 18, y: 7)
            .frame(maxWidth: 380).padding(20)
        }
        .accessibilityAddTraits(.isModal)
    }

    private var disconnectConfirmationOverlay: some View {
        GeometryReader { proxy in
            ZStack {
                Color.black.opacity(0.28)
                    .ignoresSafeArea()
                    .contentShape(Rectangle())
                    .onTapGesture {
                        withAnimation(.easeOut(duration: 0.16)) {
                            disconnectConfirmationVisible = false
                        }
                    }

                VStack(spacing: 0) {
                    VStack(spacing: 4) {
                        Text(NSLocalizedString("断开远程连接？", comment: ""))
                            .font(.headline)
                            .foregroundStyle(Color.black.opacity(0.9))

                        Text(NSLocalizedString("断开后将返回首页", comment: ""))
                            .font(.subheadline)
                            .foregroundStyle(Color.black.opacity(0.55))
                    }
                    .frame(maxWidth: .infinity)
                    .padding(.vertical, 14)

                    Divider()

                    Button {
                        disconnectConfirmationVisible = false
                        session.disconnect()
                    } label: {
                        Text(NSLocalizedString("断开连接", comment: ""))
                            .font(.body.weight(.semibold))
                            .foregroundStyle(Color.red)
                            .frame(maxWidth: .infinity)
                            .frame(height: 45)
                    }

                    Divider()

                    Button {
                        withAnimation(.easeOut(duration: 0.16)) {
                            disconnectConfirmationVisible = false
                        }
                    } label: {
                        Text(NSLocalizedString("取消", comment: ""))
                            .font(.body.weight(.semibold))
                            .foregroundStyle(Color.blue)
                            .frame(maxWidth: .infinity)
                            .frame(height: 45)
                    }
                }
                .background(
                    Color.white,
                    in: RoundedRectangle(cornerRadius: 16,
                                         style: .continuous)
                )
                .clipShape(RoundedRectangle(cornerRadius: 16,
                                            style: .continuous))
                .shadow(color: .black.opacity(0.2), radius: 18, y: 7)
                .frame(width: min(250, max(220, proxy.size.width - 32)))
                .position(x: proxy.size.width / 2,
                          y: proxy.size.height / 2)
                .transition(.scale(scale: 0.96).combined(with: .opacity))
            }
            .frame(width: proxy.size.width, height: proxy.size.height)
        }
        .ignoresSafeArea()
    }

    private func floatingStatusControls(mouseLayout: VirtualMouseLayout?, keyboardLift: CGFloat) -> some View {
        // Keep the orb and expanded menu inside the safe area so their initial
        // positions and drag bounds clear the Dynamic Island in either orientation.
        GeometryReader { proxy in
            let containerSize = proxy.size
            let radius = Self.orbDiameter / 2
            let placement = session.preferences.statusOrbPlacement
            let dockedLeading = placement?.dockedLeading ?? false
            let restingOrbCenter = constrainedOrbCenter(
                CGPoint(x: dockedLeading ? radius : containerSize.width - radius, y: placement?.y ?? 44),
                in: containerSize
            )
            let orbCenter = constrainedOrbCenter(restingOrbCenter, in: containerSize,
                                                 translation: statusOrbDragTranslation ?? .zero)
            let panelWidth = min(max(1, containerSize.width - 16), menuRailWidth > 0 ? menuRailWidth : 375)

            ZStack(alignment: .topLeading) {
                if gameActive && !statusMenuVisible && !disconnectConfirmationVisible && !showingFileImporter
                    && session.remoteUpdateMessage == nil && scenePhase == .active && session.hasVideoFrame {
                    GamePadView(bridge: session.bridge, mouse: mouseInput,
                                supportsRelativeMouse: session.supportsRelativeMouse, supportsNativeTouch: session.supportsNativeTouch,
                                nativeTouch: session.nativeTouchEnabled, editing: $editingGameControls)
                        .environment(\.layoutDirection, .leftToRight)
                }
                if session.isConnected && !session.visiblePrivacyWarning.isEmpty {
                    privacyBanner(in: proxy, orb: orbCenter)
                }
                if statusMenuVisible {
                    Color.clear
                        .contentShape(Rectangle())
                        .onTapGesture {
                            withAnimation(.easeOut(duration: 0.14)) {
                                statusMenuVisible = false
                            }
                        }
                }
                if !statusMenuVisible, let mouseLayout {
                    let barLift = session.preferences.mouseBarFollowsPointer
                        ? min(keyboardLift, max(0, mouseLayout.center.y - VirtualMouseBar.size.height / 2)) : 0
                    VirtualMouseBar(input: mouseInput,
                        shape: mouseInput.showsHardwareCursor ? 1 : session.remoteCursorShape,
                        bitmap: cursorBitmap(in: surfaceFrame.size),
                        center: CGPoint(x: mouseLayout.center.x, y: mouseLayout.center.y - barLift),
                        arrowOffset: CGSize(width: mouseLayout.arrowOffset.width,
                                            height: mouseLayout.arrowOffset.height - keyboardLift + barLift),
                        dragGrip: dragMouseGrip,
                        finishGripDrag: finishMouseGripDrag)
                        .onAppear {
                            mouseInput.setVirtualPointerBounds(mouseLayout.targetBounds, initial: mouseLayout.target)
                        }
                        .onValueChange(of: mouseLayout.targetBounds) { bounds in
                            mouseInput.setVirtualPointerBounds(bounds, initial: mouseLayout.target)
                        }
                        .onDisappear { draggedMouseBarCenter = nil }
                }

                FloatingMenuLayout(orbCenter: orbCenter, panelWidth: panelWidth,
                                   dockedEdge: menuRailWidth > 0 ? (layoutDirection == .rightToLeft ? .leading : .trailing) : nil) {
                    if statusMenuVisible {
                        FloatingSessionMenu(
                            session: session,
                            width: panelWidth,
                            fillsHeight: menuRailWidth > 0,
                            gameActive: gameActive,
                            canResetZoom: viewport != RemoteViewportState(),
                            toggleViewOnly: {
                                mouseInput.releaseAll()
                                keyboardInputVisible = false
                                session.viewOnly.toggle()
                                if session.viewOnly { statusMenuVisible = false }
                                gameActive = !session.viewOnly && session.preferences.gameMode
                            },
                            toggleGame: {
                                mouseInput.releaseAll()
                                keyboardInputVisible = false
                                gameActive.toggle()
                                session.editSessionPreferences { $0.gameMode = gameActive }
                                statusMenuVisible = false
                            },
                            editGameControls: {
                                editingGameControls = true
                                statusMenuVisible = false
                            },
                            toggleMouse: {
                                mouseInput.releaseAll()
                                session.editSessionPreferences { $0.virtualMouseVisible.toggle() }
                                statusMenuVisible = false
                            },
                            releaseMouse: mouseInput.releaseAll,
                            resetZoom: { viewport = RemoteViewportState() },
                            showKeyboard: {
                                statusMenuVisible = false
                                keyboardInputVisible.toggle()
                            },
                            chooseFile: {
                                statusMenuVisible = false
                                keyboardInputVisible = false
                                showingFileImporter = true
                            },
                            close: {
                                withAnimation(.easeOut(duration: 0.14)) {
                                    statusMenuVisible = false
                                }
                            },
                            disconnect: {
                                mouseInput.releaseAll()
                                statusMenuVisible = false
                                keyboardInputVisible = false
                                withAnimation(.easeOut(duration: 0.18)) {
                                    disconnectConfirmationVisible = true
                                }
                            }
                        )
                        .transition(.opacity)
                    }
                }
                .frame(width: containerSize.width, height: containerSize.height)
                .allowsHitTesting(statusMenuVisible)

                let statusOrb = CrossDeskStatusOrb()
                    .frame(width: Self.orbDiameter, height: Self.orbDiameter)
                    .opacity(statusOrbIdle ? 0.5 : 1)
                    .offset(x: statusOrbIdle ? (dockedLeading ? -radius : radius) : 0)
                    .animation(.easeOut(duration: 0.16), value: statusOrbIdle)
                    // Only the artwork retracts. Keep the touch target still as it wakes.
                    .contentShape(Rectangle())
                    .onHover { statusOrbHovered = $0 }
                    .gesture(orbGesture(from: restingOrbCenter, in: containerSize))
                    .onValueChange(of: statusOrbPressed) { pressed in
                        // A cancelled touch resets GestureState without calling onEnded.
                        if !pressed { statusOrbDragTranslation = nil }
                    }
                    .accessibilityAddTraits(.isButton)
                    .accessibilityAction { toggleStatusMenu() }
                    .position(orbCenter)
                    .frame(width: containerSize.width, height: containerSize.height)
                    .clipped()
                if !statusMenuVisible { statusOrb }
            }
            .frame(width: containerSize.width, height: containerSize.height)
            .onAppear { controlsFrame = proxy.frame(in: .global) }
            .onValueChange(of: proxy.frame(in: .global)) { controlsFrame = $0 }
            .onValueChange(of: containerSize) { _ in mouseInput.releaseAll() }
        }
        .task(id: orbCanIdle) {
            statusOrbIdle = false
            guard orbCanIdle else { return }
            do { try await Task.sleep(nanoseconds: 3_000_000_000) } catch { return }
            if !Task.isCancelled { statusOrbIdle = true }
        }
    }

    private var orbCanIdle: Bool {
        scenePhase == .active && !statusMenuVisible && !statusOrbHovered && !statusOrbPressed
    }

    private func toggleStatusMenu() {
        mouseInput.releaseAll()
        statusOrbHovered = false
        withAnimation(.spring(response: 0.24, dampingFraction: 0.84)) { statusMenuVisible.toggle() }
    }

    private func orbGesture(from center: CGPoint, in size: CGSize) -> some Gesture {
        DragGesture(minimumDistance: 0, coordinateSpace: .global)
            .updating($statusOrbPressed) { _, pressed, _ in pressed = true }
            .onChanged { value in
                if statusOrbDragTranslation == nil {
                    guard isOrbDrag(value.translation) else { return }
                    mouseInput.releaseAll()
                    statusMenuVisible = false
                }
                statusOrbDragTranslation = value.translation
            }
            .onEnded { value in
                guard statusOrbDragTranslation != nil || isOrbDrag(value.translation) else {
                    toggleStatusMenu()
                    return
                }
                statusOrbDragTranslation = nil
                statusMenuVisible = false
                let end = constrainedOrbCenter(center, in: size, translation: value.translation)
                session.editSessionPreferences {
                    $0.statusOrbPlacement = .init(dockedLeading: end.x < size.width / 2, y: end.y)
                }
            }
    }

    private func isOrbDrag(_ translation: CGSize) -> Bool {
        hypot(translation.width, translation.height) >= 10
    }

    private func cursorBitmap(in surface: CGSize) -> RemoteCursorBitmapView? {
        RemoteCursorBitmapView(bitmap: session.remoteCursorBitmap, desktop: session.displayGeometrySize,
                               surface: surface, displayScale: displayScale)
    }

    private func keyboardLift(mousePan: CGSize) -> CGFloat {
        guard keyboardInputVisible, !session.preferences.fixedPicture else { return 0 }
        if let keyboardGestureLift { return keyboardGestureLift }
        guard let keyboardAnchor, !keyboardGeometry.coveredFrames.isEmpty,
              let rect = RemoteVideoGeometry.transformedRect(containerSize: surfaceFrame.size,
                  videoSize: session.displayGeometrySize, scale: viewport.scale, offset: viewport.offset)
        else { return 0 }
        return RemoteVideoGeometry.keyboardLift(anchor: keyboardAnchor,
            video: rect.offsetBy(dx: mousePan.width, dy: mousePan.height),
            surfaceSize: surfaceFrame.size, coveredFrames: keyboardGeometry.coveredFrames)
    }

    private func updateKeyboardViewport(_ change: KeyboardViewportChange) {
        switch change {
        case .holdLift(let lift):
            keyboardGestureLift = lift
        case .followInput:
            keyboardAnchor = mouseInput.lastPrimaryInput
            keyboardGestureLift = nil
        case .keepViewport:
            keyboardAnchor = nil
            keyboardGestureLift = nil
        }
    }

    private func dragMouseGrip(by delta: CGSize) {
        if session.preferences.mouseBarFollowsPointer {
            mouseInput.moveVirtualPointer(by: delta)
        } else if let center = virtualMouseLayout?.center {
            draggedMouseBarCenter = CGPoint(x: center.x + delta.width, y: center.y + delta.height)
        }
    }

    private func finishMouseGripDrag(completed: Bool) {
        guard draggedMouseBarCenter != nil else { return }
        defer { draggedMouseBarCenter = nil }
        guard completed, !session.preferences.mouseBarFollowsPointer,
              let center = virtualMouseLayout?.center else { return }
        session.editSessionPreferences { $0.manualMouseBarCenter = center }
    }

    private var virtualMouseLayout: VirtualMouseLayout? {
        guard !session.viewOnly, !gameActive, session.preferences.virtualMouseVisible, session.hasVideoFrame,
              !controlsFrame.isEmpty,
              let rect = RemoteVideoGeometry.transformedRect(containerSize: surfaceFrame.size,
                    videoSize: session.displayGeometrySize, scale: viewport.scale, offset: viewport.offset)
        else { return nil }
        // Controls respect the safe area. The video can extend under the system bars.
        let video = rect.offsetBy(dx: surfaceFrame.minX - controlsFrame.minX,
                                  dy: surfaceFrame.minY - controlsFrame.minY)
        var keyboard: CGRect?
        if keyboardInputVisible && keyboardMode != .system {
            let size = keyboardPanelSize(in: controlsFrame.size)
            let center = keyboardCenter(in: controlsFrame.size, panelSize: size)
            keyboard = CGRect(x: center.x - size.width / 2, y: center.y - size.height / 2,
                              width: size.width, height: size.height)
        }
        let targetBounds = session.nativeTouchEnabled
            ? RemoteVideoGeometry.visiblePointerBounds(video: rect.offsetBy(dx: 0, dy: -keyboardLift(mousePan: .zero)),
                                                       surfaceSize: surfaceFrame.size)
            : RemoteMouseInput.desktopBounds
        return VirtualMouseLayout(video: video, controls: controlsFrame.size, keyboard: keyboard,
                                  target: mouseInput.virtualPointer,
                                  fixedPicture: session.nativeTouchEnabled || session.preferences.fixedPicture,
                                  followsPointer: session.preferences.mouseBarFollowsPointer,
                                  manualCenter: draggedMouseBarCenter ?? session.preferences.manualMouseBarCenter,
                                  targetBounds: targetBounds)
    }

    private var dockedKeyboard: some View {
        GeometryReader { proxy in
            let containerSize = CGSize(width: proxy.size.width,
                                       height: proxy.size.height + proxy.safeAreaInsets.bottom)
            let windowSize = CGSize(
                width: proxy.size.width + proxy.safeAreaInsets.leading + proxy.safeAreaInsets.trailing,
                height: containerSize.height + proxy.safeAreaInsets.top)
            let panelSize = keyboardPanelSize(in: containerSize,
                                             bottomInset: proxy.safeAreaInsets.bottom,
                                             windowSize: windowSize)
            remoteKeyboardPanel(bottomInset: proxy.safeAreaInsets.bottom)
                .frame(width: panelSize.width, height: panelSize.height)
                .reportPrivacyControlFrame()
                .background(RemoteKeyboardPanelFrame(geometry: keyboardGeometry))
                .onGeometryChange(for: CGRect.self) { $0.frame(in: .global) } action: { _ in
                    keyboardGeometry.refreshCoveredFrames()
                }
                .onDisappear { keyboardGeometry.refreshCoveredFrames() }
                .position(keyboardCenter(in: containerSize, panelSize: panelSize))
                .transaction { transaction in
                    transaction.animation = nil
                }
        }
        .ignoresSafeArea(.keyboard)
    }

    private func returnToSystemKeyboard() {
        previousKeyboardMode = keyboardMode
        animateSystemKeyboardPresentation = false
        waitingForSystemKeyboard = true
        keyboardMode = .system
    }

    private func remoteKeyboardPanel(bottomInset: CGFloat) -> some View {
        Group {
            if keyboardMode == .shortcuts || (waitingForSystemKeyboard && previousKeyboardMode == .shortcuts) {
                RemoteShortcutPanel(store: shortcutStore, session: session,
                    systemKeyboard: returnToSystemKeyboard,
                    dismiss: { keyboardInputVisible = false },
                    manage: {
                        mouseInput.releaseAll()
                        keyboardInputVisible = false
                        statusMenuVisible = false
                        shortcutManagerPlatform = session.remotePlatform.rawValue
                        shortcutManagerVisible = true
                    })
            } else {
                RemoteComputerKeyboard(session: session, inputContext: systemKeyboardContext,
                    switchKeyboard: returnToSystemKeyboard,
                    showShortcuts: { previousKeyboardMode = .shortcuts; keyboardMode = .shortcuts },
                    dismiss: { keyboardInputVisible = false })
            }
        }
        .padding(.bottom, bottomInset)
        .background(RemoteKeyboardPalette.background)
    }

    private func keyboardPanelSize(in containerSize: CGSize,
                                   bottomInset: CGFloat = 0,
                                   windowSize: CGSize? = nil) -> CGSize {
        CGSize(width: min(780, max(0, containerSize.width)),
               height: min(containerSize.height,
                           keyboardGeometry.panelHeight(in: windowSize ?? containerSize,
                                                        bottomInset: bottomInset)))
    }

    private func keyboardCenter(in containerSize: CGSize,
                                panelSize: CGSize) -> CGPoint {
        CGPoint(x: containerSize.width / 2,
                y: containerSize.height - panelSize.height / 2)
    }

    private func constrainedOrbCenter(_ point: CGPoint, in size: CGSize,
                                      translation: CGSize = .zero) -> CGPoint {
        // Global touch coordinates are physical, while SwiftUI mirrors placement in RTL.
        let dx = layoutDirection == .rightToLeft ? -translation.width : translation.width
        let horizontalMargin = min(Self.orbDiameter / 2, size.width / 2)
        let verticalMargin = min(39, size.height / 2)
        return CGPoint(
            x: min(max(point.x + dx, horizontalMargin), size.width - horizontalMargin),
            y: min(max(point.y + translation.height, verticalMargin), size.height - verticalMargin)
        )
    }

    private func privacyBanner(in proxy: GeometryProxy, orb: CGPoint) -> some View {
        let frame = proxy.frame(in: .global)
        let bottom = session.hasVideoFrame ? videoBottom.map { $0 - frame.minY } : nil
        var limit = proxy.size.height
        if keyboardInputVisible && keyboardMode == .system && !waitingForSystemKeyboard {
            // The safe area ends at the system keyboard. Its input bar sits above it.
            limit -= keyboardGeometry.systemInputBar?.intrinsicContentSize.height ?? RemoteKeyboardInputBar.barHeight
        }
        var controls = privacyControlFrames.map { $0.offsetBy(dx: -frame.minX, dy: -frame.minY) }
        controls.append(CGRect(x: orb.x - 27, y: orb.y - 27, width: 54, height: 54))
        let warning = session.visiblePrivacyWarning
        return PrivacyWarningLayout(videoBottom: bottom, limit: limit, controls: controls) {
            HStack(spacing: 0) {
                Image(systemName: "eye").font(.system(size: 18))
                    .foregroundStyle(Color(red: 1, green: 0.77, blue: 0.43)).accessibilityHidden(true)
                Text(warning).font(.subheadline).foregroundStyle(.white)
                    .fixedSize(horizontal: false, vertical: true)
                    .padding(.leading, 10).padding(.vertical, 9)
                Button(action: session.dismissPrivacyWarning) {
                    Image(systemName: "xmark").font(.system(size: 14, weight: .medium))
                        .foregroundStyle(.white.opacity(0.8))
                        .frame(width: 48, height: 48).contentShape(Rectangle())
                }
                .buttonStyle(.plain).accessibilityLabel(NSLocalizedString("知道了", comment: ""))
            }
            .padding(.leading, 14)
            .background {
                RoundedRectangle(cornerRadius: 14).fill(Color(red: 0.14, green: 0.15, blue: 0.17).opacity(0.95))
                    .onTapGesture {} // Consume taps on the banner before they reach the remote desktop.
            }
            .overlay { RoundedRectangle(cornerRadius: 14).strokeBorder(.white.opacity(0.16)).allowsHitTesting(false) }
            .id(warning)
            .onAppear { UIAccessibility.post(notification: .announcement, argument: warning) }
        }
    }

}

private enum RemoteKeyboardKeyStyle {
    case character
    case special
}

private struct RemoteKeyboardKeyCap: View {
    @Environment(\.verticalSizeClass) private var verticalSizeClass
    let title: String?
    let symbol: String?
    let style: RemoteKeyboardKeyStyle
    let active: Bool
    let action: () -> Void

    var body: some View {
        Button(action: action) {
            Group {
                if let symbol {
                    Image(systemName: symbol)
                        .font(.system(size: 17, weight: .regular))
                } else if let title, title.contains("\n") {
                    let legends = title.components(separatedBy: "\n")
                    if verticalSizeClass == .compact {
                        HStack(spacing: 3) {
                            Text(legends[1]).font(.system(size: 17))
                            Text(legends[0]).font(.system(size: 10))
                                .foregroundStyle(.secondary)
                        }
                    } else {
                        VStack(spacing: 0) {
                            Text(legends[0])
                                .font(.system(size: 10))
                                .foregroundStyle(.secondary)
                            Text(legends[1])
                                .font(.system(size: 18))
                        }
                    }
                } else {
                    Text(title ?? "")
                        .font(.system(size: labelFontSize,
                                      weight: .regular))
                        .multilineTextAlignment(.center)
                        .lineLimit(1)
                        .minimumScaleFactor(0.62)
                }
            }
            .foregroundStyle(active ? Color.black : RemoteKeyboardPalette.keyText)
            .frame(maxWidth: .infinity, maxHeight: .infinity)
            .contentShape(Rectangle())
        }
        .buttonStyle(RemoteKeyboardPressStyle(backgroundColor: backgroundColor))
        .accessibilityAddTraits(active ? .isSelected : [])
    }

    private var labelFontSize: CGFloat {
        guard let title else { return 14 }
        switch title.count {
        case 0...1: return 20
        case 2...3: return 14
        default: return 14
        }
    }

    private var backgroundColor: Color {
        // Match the system keyboard's latched Shift appearance.
        if active { return .white }
        switch style {
        case .character: return RemoteKeyboardPalette.characterKey
        case .special: return RemoteKeyboardPalette.specialKey
        }
    }
}

/// Tracks the original finger until it lifts or leaves the key. The SwiftUI
/// button underneath remains the single-press action for accessibility.
private struct RemoteDeleteKeyTouch: UIViewRepresentable {
    let changed: (Bool) -> Void

    final class Surface: UIControl {
        var changed: ((Bool) -> Void)?
        private var pressed = false

        override func beginTracking(_ touch: UITouch, with event: UIEvent?) -> Bool {
            pressed = true
            backgroundColor = UIColor.label.withAlphaComponent(0.16)
            changed?(true)
            return true
        }

        override func continueTracking(_ touch: UITouch, with event: UIEvent?) -> Bool {
            if bounds.contains(touch.location(in: self)) { return true }
            finishPress()
            return false
        }

        override func endTracking(_ touch: UITouch?, with event: UIEvent?) { finishPress() }
        override func cancelTracking(with event: UIEvent?) { finishPress() }
        override func didMoveToWindow() {
            super.didMoveToWindow()
            if window == nil { finishPress() }
        }

        private func finishPress() {
            guard pressed else { return }
            pressed = false
            backgroundColor = .clear
            changed?(false)
        }
    }

    func makeUIView(context: Context) -> Surface {
        let view = Surface()
        view.layer.cornerRadius = RemoteKeyboardMetrics.cornerRadius
        view.isAccessibilityElement = false
        return view
    }

    func updateUIView(_ view: Surface, context: Context) { view.changed = changed }
}

private struct RemoteKeyboardPressStyle: ButtonStyle {
    let backgroundColor: Color

    func makeBody(configuration: Configuration) -> some View {
        configuration.label
            .background {
                RoundedRectangle(cornerRadius: RemoteKeyboardMetrics.cornerRadius,
                                 style: .continuous)
                    .fill(configuration.isPressed
                          ? RemoteKeyboardPalette.pressedKey : backgroundColor)
                    .shadow(color: RemoteKeyboardPalette.keyShadow, radius: 0, y: 1)
            }
    }
}

private final class RemoteKeyboardFeedback: ObservableObject {
    private var generator: UIImpactFeedbackGenerator?

    func prepare() {
        if generator == nil { generator = UIImpactFeedbackGenerator(style: .light) }
        generator?.prepare()
    }

    func keyPressed() {
        let generator = generator ?? UIImpactFeedbackGenerator(style: .light)
        self.generator = generator
        generator.impactOccurred(intensity: 1.0)
        // Keep rapid typing responsive without repeatedly allocating generators.
        generator.prepare()
    }

    func stop() {
        generator = nil
    }
}

private enum RemoteComputerKeyAction {
    case stroke(UInt)
    case modifier(UInt)
    case windowsStart
    case switchKeyboard
    case dismiss
}

private struct RemoteComputerKey {
    let title: String?
    let symbol: String?
    let width: CGFloat
    let style: RemoteKeyboardKeyStyle
    let action: RemoteComputerKeyAction

    init(_ title: String,
         _ keyCode: UInt,
         width: CGFloat = 1,
         isModifier: Bool = false,
         style: RemoteKeyboardKeyStyle? = nil) {
        self.title = title
        self.symbol = nil
        self.width = width
        self.style = style ?? (isModifier ? .special : .character)
        self.action = isModifier ? .modifier(keyCode) : .stroke(keyCode)
    }

    init(_ title: String,
         width: CGFloat = 1,
         style: RemoteKeyboardKeyStyle = .special,
         action: RemoteComputerKeyAction) {
        self.title = title
        self.symbol = nil
        self.width = width
        self.style = style
        self.action = action
    }

    init(symbol: String,
         _ keyCode: UInt,
         width: CGFloat = 1,
         isModifier: Bool = false,
         style: RemoteKeyboardKeyStyle? = nil) {
        self.title = nil
        self.symbol = symbol
        self.width = width
        self.style = style ?? (isModifier ? .special : .character)
        self.action = isModifier ? .modifier(keyCode) : .stroke(keyCode)
    }

    init(symbol: String,
         width: CGFloat = 1,
         style: RemoteKeyboardKeyStyle = .special,
         action: RemoteComputerKeyAction) {
        self.title = nil
        self.symbol = symbol
        self.width = width
        self.style = style
        self.action = action
    }

    var accessibilityLabel: String {
        if let title { return title.replacingOccurrences(of: "\n", with: " ") }
        switch symbol {
        case "shift": return "Shift"
        case "delete.left": return NSLocalizedString("退格", comment: "")
        default: return NSLocalizedString("键盘操作", comment: "")
        }
    }

    func character(shift: Bool) -> String? {
        guard case let .stroke(code) = action, let title else { return nil }
        if (0x41...0x5A).contains(code) { return shift ? title : title.lowercased() }
        let labels = title.components(separatedBy: "\n")
        return labels.count == 2 ? labels[shift ? 0 : 1] : nil
    }

    var modifierCode: UInt? {
        if case let .modifier(keyCode) = action { return keyCode }
        return nil
    }
}

private enum RemoteComputerKeyboardPage: String, CaseIterable {
    case input = "字母数字"
    case controls = "符号功能"

    var rows: [[RemoteComputerKey]] {
        let shift = RemoteComputerKey(symbol: "shift", 0x10, isModifier: true)
        let backspace = RemoteComputerKey(symbol: "delete.left", 0x08, style: .special)
        switch self {
        case .input:
            return [
                [.init("!\n1", 0x31), .init("@\n2", 0x32), .init("#\n3", 0x33),
                 .init("$\n4", 0x34), .init("%\n5", 0x35), .init("^\n6", 0x36),
                 .init("&\n7", 0x37), .init("*\n8", 0x38), .init("(\n9", 0x39),
                 .init(")\n0", 0x30)],
                [.init("Q", 0x51), .init("W", 0x57), .init("E", 0x45),
                 .init("R", 0x52), .init("T", 0x54), .init("Y", 0x59),
                 .init("U", 0x55), .init("I", 0x49), .init("O", 0x4F),
                 .init("P", 0x50)],
                [.init("A", 0x41), .init("S", 0x53), .init("D", 0x44),
                 .init("F", 0x46), .init("G", 0x47), .init("H", 0x48),
                 .init("J", 0x4A), .init("K", 0x4B), .init("L", 0x4C)],
                [shift, .init("Z", 0x5A), .init("X", 0x58), .init("C", 0x43),
                 .init("V", 0x56), .init("B", 0x42), .init("N", 0x4E),
                 .init("M", 0x4D), backspace]
            ]
        case .controls:
            return [
                [.init("~\n`", 0xC0), .init("_\n-", 0xBD), .init("+\n=", 0xBB),
                 .init("{\n[", 0xDB), .init("}\n]", 0xDD), .init("|\n\\", 0xDC),
                 .init(":\n;", 0xBA), .init("\"\n'", 0xDE),
                 .init("<\n,", 0xBC), .init(">\n.", 0xBE), .init("?\n/", 0xBF)],
                [.init("F1", 0x70), .init("F2", 0x71), .init("F3", 0x72),
                 .init("F4", 0x73), .init("F5", 0x74), .init("F6", 0x75)],
                [.init("F7", 0x76), .init("F8", 0x77), .init("F9", 0x78),
                 .init("F10", 0x79), .init("F11", 0x7A), .init("F12", 0x7B)],
                [.init("Esc", 0x1B, style: .special), .init("Tab", 0x09, style: .special),
                 .init("Caps", 0x14), .init("Ins", 0x2D), .init("Del", 0x2E),
                 .init("Home", 0x24), .init("End", 0x23)],
                [shift, .init("←", 0x25), .init("↑", 0x26), .init("↓", 0x28),
                 .init("→", 0x27), .init("PgUp", 0x21), .init("PgDn", 0x22), backspace]
            ]
        }
    }

    func rows(compact: Bool) -> [[RemoteComputerKey]] {
        let rows = self.rows
        guard compact, self == .controls else { return rows }
        // Landscape has room for one full function-key row, leaving the same
        // five-row height budget as the input page (including common keys).
        return [rows[0], rows[1] + rows[2], rows[3], rows[4]]
    }
}

private struct RemoteComputerKeyboard: View {
    @ObservedObject var session: RemoteSessionModel
    let inputContext: RemoteKeyboardInputContext
    @Environment(\.verticalSizeClass) private var verticalSizeClass
    @Environment(\.scenePhase) private var scenePhase
    @State private var deleteRepeat: (code: UInt, task: Task<Void, Never>)?
    @StateObject private var feedback = RemoteKeyboardFeedback()
    let switchKeyboard: () -> Void
    let showShortcuts: () -> Void
    let dismiss: () -> Void
    @State private var activeModifiers: Set<UInt> = []
    @State private var page: RemoteComputerKeyboardPage = .input

    private var commonRow: [RemoteComputerKey] {
        let platform = session.remotePlatform.rawValue
        var keys = [RemoteComputerKey("Ctrl", 0x11, isModifier: true)]
        if session.remotePlatform == .windows {
            keys.append(.init("Win", action: .windowsStart))
            keys.append(.init("Win+", 0x5B, isModifier: true))
        } else {
            keys.append(.init(RemoteShortcut.modifierName(91, platform: platform), 0x5B, isModifier: true))
        }
        return keys + [
            .init(RemoteShortcut.modifierName(18, platform: platform), 0x12, isModifier: true),
            .init(NSLocalizedString("空格", comment: ""), 0x20, width: 2.6),
            .init(NSLocalizedString("回车", comment: ""), 0x0D, width: 1.4, style: .special)
        ]
    }

    var body: some View {
        VStack(spacing: 0) {
            RemoteKeyboardToolbar(
                switchKeyboard: {
                    feedback.keyPressed()
                    releaseModifiers()
                    switchKeyboard()
                },
                more: {
                    releaseModifiers()
                    showShortcuts()
                },
                dismiss: {
                    feedback.keyPressed()
                    releaseModifiers()
                    dismiss()
                },
                dismissAccessibilityLabel: NSLocalizedString("收起电脑键盘", comment: "")
            ) {
                if verticalSizeClass == .compact {
                    pageTabs
                } else {
                    Spacer(minLength: 0)
                }
            }

            if verticalSizeClass != .compact {
                pageTabs
                    .padding(.horizontal, RemoteKeyboardMetrics.panelPadding)
            }

            GeometryReader { proxy in
                // Anchor both bottom rows to the input page's dimensions so
                // shared controls keep their size and position across pages.
                let inputRows = RemoteComputerKeyboardPage.input
                    .rows(compact: verticalSizeClass == .compact)
                let rows = page.rows(compact: verticalSizeClass == .compact)
                let inputRowCount = CGFloat(inputRows.count)
                let sharedRowHeight = max(0, (proxy.size.height -
                    inputRowCount * RemoteKeyboardMetrics.rowSpacing) / (inputRowCount + 1))
                let inputEdgeRow = inputRows.last ?? []
                let edgeKeyWidth = max(0, proxy.size.width -
                    CGFloat(max(0, inputEdgeRow.count - 1)) * RemoteKeyboardMetrics.keySpacing) /
                    max(1, inputEdgeRow.reduce(CGFloat.zero) { $0 + $1.width })

                VStack(spacing: RemoteKeyboardMetrics.rowSpacing) {
                    VStack(spacing: RemoteKeyboardMetrics.rowSpacing) {
                        ForEach(Array(rows.dropLast().enumerated()), id: \.offset) { _, row in
                            RemoteComputerKeyboardRow(
                                keys: row,
                                activeModifiers: activeModifiers,
                                action: handleKey, deleteTouch: handleDeleteTouch
                            )
                        }
                    }
                    .frame(maxHeight: .infinity)

                    if let row = rows.last {
                        RemoteComputerKeyboardRow(
                            keys: row,
                            activeModifiers: activeModifiers,
                            action: handleKey, deleteTouch: handleDeleteTouch,
                            fixedEdgeWidth: edgeKeyWidth
                        )
                        .frame(height: sharedRowHeight)
                    }

                    RemoteComputerKeyboardRow(
                        keys: commonRow,
                        activeModifiers: activeModifiers,
                        action: handleKey, deleteTouch: handleDeleteTouch
                    )
                    .frame(height: sharedRowHeight)
                }
                .frame(width: proxy.size.width, height: proxy.size.height)
            }
            .padding(RemoteKeyboardMetrics.panelPadding)
        }
        .foregroundStyle(RemoteKeyboardPalette.keyText)
        .buttonStyle(.plain)
        .background(RemoteKeyboardPalette.background)
        .onValueChange(of: scenePhase) { if $0 != .active { stopDeleteRepeat() } }
        .onAppear { feedback.prepare() }
        .onDisappear {
            releaseModifiers()
            feedback.stop()
        }
    }

    private var pageTabs: some View {
        HStack(spacing: 6) {
            ForEach(RemoteComputerKeyboardPage.allCases, id: \.self) { item in
                Button {
                    guard page != item else { return }
                    feedback.keyPressed()
                    stopDeleteRepeat()
                    page = item
                } label: {
                    Text(NSLocalizedString(item.rawValue, comment: ""))
                        .font(.system(size: 14, weight: page == item ? .semibold : .regular))
                        .frame(maxWidth: .infinity, maxHeight: .infinity)
                        .background(page == item ? RemoteKeyboardPalette.specialKey : .clear,
                                    in: RoundedRectangle(cornerRadius: 6))
                        .contentShape(Rectangle())
                }
                .accessibilityLabel(String(format: NSLocalizedString("%1$@键盘页", comment: ""), NSLocalizedString(item.rawValue, comment: "")))
                .accessibilityAddTraits(page == item ? .isSelected : [])
            }
        }
        .frame(height: 36)
    }

    private func handleKey(_ key: RemoteComputerKey) {
        feedback.keyPressed()
        switch key.action {
        case .windowsStart:
            activeModifiers.removeAll()
            session.sendKeyStroke(0x5B)
        case let .modifier(keyCode):
            if activeModifiers.contains(keyCode) {
                activeModifiers.remove(keyCode)
            } else {
                activeModifiers.insert(keyCode)
            }
        case let .stroke(keyCode):
            inputContext.remoteFocusWillChange()
            if session.supportsTextInput && !session.preferences.gameMode && activeModifiers.isSubset(of: [0x10]),
               inputContext.hardwareSurface?.keyboard.shortcutHeld != true,
               let text = key.character(shift: activeModifiers.contains(0x10)) {
                _ = session.sendSystemTextEdit(deleting: 0, inserting: text)
            } else {
                session.sendKeyChord(keyCode, modifiers: Array(activeModifiers))
            }
            activeModifiers.removeAll()
        case .switchKeyboard:
            releaseModifiers()
            switchKeyboard()
        case .dismiss:
            releaseModifiers()
            dismiss()
        }
    }

    private func handleDeleteTouch(_ code: UInt, _ pressed: Bool) {
        guard pressed else {
            if deleteRepeat?.code == code { stopDeleteRepeat() }
            return
        }
        stopDeleteRepeat()
        let modifiers = Array(activeModifiers)
        activeModifiers.removeAll()
        feedback.keyPressed()
        session.sendKeyChord(code, modifiers: modifiers)
        let task = Task { @MainActor [session] in
            try? await Task.sleep(nanoseconds: 400_000_000)
            while !Task.isCancelled {
                session.sendKeyChord(code, modifiers: modifiers)
                try? await Task.sleep(nanoseconds: 60_000_000)
            }
        }
        deleteRepeat = (code, task)
    }

    private func stopDeleteRepeat() {
        deleteRepeat?.task.cancel()
        deleteRepeat = nil
    }

    private func releaseModifiers() {
        stopDeleteRepeat()
        activeModifiers.removeAll()
    }
}

private struct RemoteComputerKeyboardRow: View {
    let keys: [RemoteComputerKey]
    let activeModifiers: Set<UInt>
    let action: (RemoteComputerKey) -> Void
    let deleteTouch: (UInt, Bool) -> Void
    var fixedEdgeWidth: CGFloat? = nil

    var body: some View {
        GeometryReader { proxy in
            let spacing = RemoteKeyboardMetrics.keySpacing
            let edgeWidth = keys.count > 2 ? fixedEdgeWidth : nil
            let flexibleKeys = edgeWidth == nil ? keys[...] : keys.dropFirst().dropLast()
            let totalWidth = flexibleKeys.reduce(CGFloat.zero) { $0 + $1.width }
            let keySpace = max(0, proxy.size.width -
                               2 * (edgeWidth ?? 0) -
                               CGFloat(max(0, keys.count - 1)) * spacing)
            let unitWidth = keySpace / totalWidth

            HStack(spacing: spacing) {
                ForEach(Array(keys.enumerated()), id: \.offset) { index, key in
                    let width = index == 0 || index == keys.count - 1
                        ? (edgeWidth ?? unitWidth * key.width) : unitWidth * key.width
                    let isActive = key.modifierCode.map(activeModifiers.contains) ?? false
                    let visibleSymbol = isActive && key.symbol == "shift"
                        ? "shift.fill" : key.symbol
                    RemoteKeyboardKeyCap(
                        title: key.title,
                        symbol: visibleSymbol,
                        style: key.style,
                        active: isActive
                    ) {
                        action(key)
                    }
                    .frame(width: width)
                    .overlay {
                        if case let .stroke(code) = key.action, code == 0x08 || code == 0x2E {
                            RemoteDeleteKeyTouch { deleteTouch(code, $0) }
                                .accessibilityHidden(true)
                        }
                    }
                    .accessibilityLabel(key.accessibilityLabel)
                }
            }
            .frame(width: proxy.size.width, height: proxy.size.height)
        }
        // These rows reproduce the physical PC keyboard layout.
        .environment(\.layoutDirection, .leftToRight)
        .frame(maxHeight: .infinity)
    }
}

private struct CrossDeskStatusOrb: View {
    private static let appIcon: UIImage? = {
        let primaryIcon = (Bundle.main.infoDictionary?["CFBundleIcons"]
            as? [String: Any])?["CFBundlePrimaryIcon"] as? [String: Any]
        let iconName = primaryIcon?["CFBundleIconName"] as? String
        let iconFiles = primaryIcon?["CFBundleIconFiles"] as? [String]
        return iconName.flatMap(UIImage.init(named:))
            ?? iconFiles?.last.flatMap(UIImage.init(named:))
            ?? UIImage(named: "AppIcon")
    }()

    var body: some View {
        ZStack(alignment: .bottomTrailing) {
            Circle()
                .fill(Color(.secondarySystemBackground).opacity(0.96))

            if let icon = Self.appIcon {
                Image(uiImage: icon)
                    .resizable()
                    .scaledToFill()
                    .clipShape(Circle())
                    .padding(4)
            } else {
                Image(systemName: "desktopcomputer")
                    .font(.system(size: 22, weight: .semibold))
                    .foregroundStyle(.blue)
                    .frame(maxWidth: .infinity, maxHeight: .infinity)
            }
        }
        .overlay {
            Circle().stroke(Color.white.opacity(0.65), lineWidth: 1)
        }
        .compositingGroup()
        .accessibilityLabel(NSLocalizedString("展开远程控制菜单", comment: ""))
    }
}

/// Measure the menu before positioning it; no fixed height or later-frame
/// preference update is needed when changing pages, text size or orientation.
private struct FloatingMenuLayout: Layout {
    let orbCenter: CGPoint
    let panelWidth: CGFloat
    let dockedEdge: HorizontalEdge?

    func sizeThatFits(proposal: ProposedViewSize, subviews: Subviews,
                     cache: inout ()) -> CGSize {
        proposal.replacingUnspecifiedDimensions()
    }

    func placeSubviews(in bounds: CGRect, proposal: ProposedViewSize,
                       subviews: Subviews, cache: inout ()) {
        guard let menu = subviews.first else { return }
        let size = menu.sizeThatFits(ProposedViewSize(
            width: panelWidth, height: max(0, bounds.height - 16)))
        if let dockedEdge {
            let margin = 8 + size.width / 2
            let x = dockedEdge == .leading ? bounds.minX + margin : bounds.maxX - margin
            menu.place(at: CGPoint(x: x, y: bounds.minY + 8 + size.height / 2), anchor: .center,
                       proposal: ProposedViewSize(size))
            return
        }
        let preferredX = orbCenter.x > bounds.width / 2
            ? orbCenter.x - 39 - size.width / 2
            : orbCenter.x + 39 + size.width / 2
        let center = CGPoint(
            x: bounds.minX + min(max(preferredX, size.width / 2 + 8),
                                bounds.width - size.width / 2 - 8),
            y: bounds.minY + min(max(orbCenter.y, size.height / 2 + 8),
                                bounds.height - size.height / 2 - 8))
        menu.place(at: center, anchor: .center, proposal: ProposedViewSize(size))
    }
}

private struct PrivacyControlFrames: PreferenceKey {
    static let defaultValue: [CGRect] = []
    static func reduce(value: inout [CGRect], nextValue: () -> [CGRect]) {
        value.append(contentsOf: nextValue())
    }
}

extension View {
    func reportPrivacyControlFrame() -> some View {
        background {
            GeometryReader { proxy in
                Color.clear.preference(key: PrivacyControlFrames.self, value: [proxy.frame(in: .global)])
            }
        }
    }
}

private struct PrivacyWarningLayout: Layout {
    let videoBottom: CGFloat?
    let limit: CGFloat
    let controls: [CGRect]

    func sizeThatFits(proposal: ProposedViewSize, subviews: Subviews, cache: inout ()) -> CGSize {
        proposal.replacingUnspecifiedDimensions()
    }

    func placeSubviews(in bounds: CGRect, proposal: ProposedViewSize, subviews: Subviews, cache: inout ()) {
        guard let banner = subviews.first else { return }
        let gap: CGFloat = 12
        let size = banner.sizeThatFits(ProposedViewSize(width: min(500, max(1, bounds.width - 2 * gap)), height: nil))
        let lowest = min(bounds.height, limit) - size.height - gap
        let y = videoBottom.map { min($0 + gap, lowest) } ?? lowest
        var rect = CGRect(origin: CGPoint(x: (bounds.width - size.width) / 2, y: y), size: size)
        for control in controls.sorted(by: { $0.minY > $1.minY }) where rect.intersects(control) {
            rect.origin.y = control.minY - rect.height - gap
        }
        banner.place(at: CGPoint(x: bounds.midX, y: bounds.minY + max(0, rect.minY)),
                     anchor: .top, proposal: ProposedViewSize(size))
    }
}

private struct FloatingSessionMenu: View {
    private enum Page {
        case controls, display, security, system, more

        var title: String {
            switch self {
            case .controls: return ""
            case .display: return NSLocalizedString("显示设置", comment: "")
            case .security: return NSLocalizedString("安全选项", comment: "")
            case .system: return NSLocalizedString("系统", comment: "")
            case .more: return NSLocalizedString("更多操作", comment: "")
            }
        }
    }

    @ObservedObject var session: RemoteSessionModel
    @ObservedObject private var pictureInPicture: RemotePictureInPicture
    let width: CGFloat
    let fillsHeight: Bool
    let gameActive: Bool
    let canResetZoom: Bool
    let toggleViewOnly: () -> Void
    let toggleGame: () -> Void
    let editGameControls: () -> Void
    let toggleMouse: () -> Void
    let releaseMouse: () -> Void
    let resetZoom: () -> Void
    let showKeyboard: () -> Void
    let chooseFile: () -> Void
    let close: () -> Void
    let disconnect: () -> Void

    @State private var page: Page = .controls
    @State private var endpointsExpanded = false
    @State private var displayedNetworkSnapshot: RemoteNetworkSnapshot
    @State private var displayedFrameSize: CGSize
    private let horizontalPadding: CGFloat = 12

    init(session: RemoteSessionModel,
         width: CGFloat,
         fillsHeight: Bool,
         gameActive: Bool,
         canResetZoom: Bool,
         toggleViewOnly: @escaping () -> Void,
         toggleGame: @escaping () -> Void,
         editGameControls: @escaping () -> Void,
         toggleMouse: @escaping () -> Void,
         releaseMouse: @escaping () -> Void,
         resetZoom: @escaping () -> Void,
         showKeyboard: @escaping () -> Void,
         chooseFile: @escaping () -> Void,
         close: @escaping () -> Void,
         disconnect: @escaping () -> Void) {
        self.session = session
        self.pictureInPicture = session.pictureInPicture
        self.width = width
        self.fillsHeight = fillsHeight
        self.gameActive = gameActive
        self.canResetZoom = canResetZoom
        self.toggleViewOnly = toggleViewOnly
        self.toggleGame = toggleGame
        self.editGameControls = editGameControls
        self.toggleMouse = toggleMouse
        self.releaseMouse = releaseMouse
        self.resetZoom = resetZoom
        self.showKeyboard = showKeyboard
        self.chooseFile = chooseFile
        self.close = close
        self.disconnect = disconnect
        _displayedNetworkSnapshot = State(initialValue: session.networkSnapshot)
        _displayedFrameSize = State(initialValue: session.frameSize)
    }

    var body: some View {
        VStack(spacing: 4) {
            menuHeader
            ViewThatFits(in: .vertical) {
                menuContent.fixedSize(horizontal: false, vertical: true)
                ScrollView { menuContent }.id(page)
            }
        }
        .padding(.horizontal, horizontalPadding)
        .padding(.bottom, 12)
        .frame(maxHeight: fillsHeight ? .infinity : nil, alignment: .top)
        .background(Color.white,
                    in: RoundedRectangle(cornerRadius: 18, style: .continuous))
        .overlay {
            RoundedRectangle(cornerRadius: 18, style: .continuous)
                .stroke(Color(.separator).opacity(0.24), lineWidth: 1)
                .allowsHitTesting(false)
        }
        .shadow(color: .black.opacity(0.34), radius: 18, y: 7)
        .environment(\.colorScheme, .light)
        .onValueChange(of: pictureInPicture.isActive) { active in
            if active { close() }
        }
        .task(id: session.selectedDisplay) {
            // Sample while the menu is open, including when video is idle.
            while !Task.isCancelled {
                displayedNetworkSnapshot = session.networkSnapshot
                if displayedNetworkSnapshot.report?.hasDirectEndpoints != true {
                    endpointsExpanded = false
                }
                displayedFrameSize = session.frameSize
                do {
                    try await Task.sleep(nanoseconds: 1_000_000_000)
                } catch {
                    return
                }
            }
        }
    }

    private var menuHeader: some View {
        HStack(spacing: 4) {
            if page == .controls {
                Circle()
                    .fill(session.isConnected ? Color.green : Color.orange)
                    .frame(width: 9, height: 9)
                    .accessibilityHidden(true)
                Text(session.connectionStatus)
                    .lineLimit(1)
            } else {
                Button {
                    page = .controls
                } label: {
                    Image(systemName: "chevron.backward")
                        .frame(width: 44, height: 44)
                        .contentShape(Rectangle())
                }
                .buttonStyle(.plain)
                .padding(.leading, -8)
                .accessibilityLabel(NSLocalizedString("返回控制栏", comment: ""))
                Text(page.title)
                    .accessibilityAddTraits(.isHeader)
            }
            Spacer(minLength: 0)
            Button(action: close) {
                Image(systemName: "xmark.circle.fill")
                    .font(.title3)
                    .foregroundStyle(.secondary)
                    .frame(width: 44, height: 44)
                    .contentShape(Rectangle())
            }
            .buttonStyle(.plain)
            .padding(.trailing, -8)
            .accessibilityLabel(NSLocalizedString("关闭控制栏", comment: ""))
        }
        .font(.subheadline.weight(.semibold))
    }

    @ViewBuilder private var menuContent: some View {
        switch page {
        case .controls: controlsPage
        case .display: displayPage
        case .security: securityPage
        case .system: systemPage
        case .more: morePage
        }
    }

    private var controlsPage: some View {
        let spacing: CGFloat = 5
        let minimumWidth = FloatingControlButton<Image>.minimumWidth
        let availableWidth = width - 2 * horizontalPadding
        let availableColumns = max(1, Int((availableWidth + spacing) / (minimumWidth + spacing)))
        let quickActionCount = session.isConnected ? 5 : 4
        let columns = Array(repeating: GridItem(.flexible(minimum: minimumWidth), spacing: spacing),
                            count: min(quickActionCount, availableColumns))

        return VStack(spacing: 6) {
            LazyVGrid(columns: columns, spacing: spacing) {
                quickActions
            }

            if session.isConnected && !session.viewOnly {
                Button(action: toggleGame) {
                    rowLabel(gameActive ? NSLocalizedString("退出游戏模式", comment: "") : NSLocalizedString("游戏模式", comment: ""),
                             symbol: "gamecontroller", selected: gameActive)
                }
                .buttonStyle(.plain)
                .accessibilityAddTraits(gameActive ? .isSelected : [])
                if gameActive {
                    actionRow(NSLocalizedString("编辑游戏按键", comment: ""), symbol: "gearshape", action: editGameControls)
                }
            }

            VStack(spacing: 2) {
                categoryButton(.display, symbol: "display")
                if canShowPrivacyControls {
                    categoryButton(.security, symbol: "shield")
                }
                categoryButton(.system, symbol: "gearshape")
                if !session.viewOnly {
                    categoryButton(.more, symbol: "ellipsis.circle")
                }
            }
            if !canShowPrivacyControls {
                statusText(session.privacyScreen.feedback(at: session.privacyClock))
            }
            statusText(session.controlStatus)
            statusText(session.clipboardStatus)
            transferStatus
        }
    }

    @ViewBuilder private var quickActions: some View {
        FloatingControlButton(title: NSLocalizedString("断开连接", comment: ""), icon: Image(systemName: "phone.down"),
                              role: .destructive, action: disconnect)
        FloatingControlButton(title: NSLocalizedString("自动旋转屏幕", comment: ""), icon: Image(systemName: "rotate.right"),
                              selected: session.preferences.autoRotate) {
            session.editSessionPreferences { $0.autoRotate.toggle() }
        }
        FloatingControlButton(title: session.audioEnabled ? NSLocalizedString("声音", comment: "") : NSLocalizedString("静音", comment: ""),
                              icon: Image(systemName: session.audioEnabled ? "speaker.wave.2" : "speaker.slash"),
                              selected: session.audioEnabled, action: session.toggleAudio)
        if session.isConnected {
            FloatingControlButton(title: NSLocalizedString("仅观看", comment: ""),
                                  icon: Image(systemName: "display").overlay {
                                      Image(systemName: "eye.fill")
                                          .font(.system(size: 8))
                                          .offset(y: -1.25)
                                  },
                                  selected: session.viewOnly, action: toggleViewOnly)
        }
        FloatingControlButton(title: NSLocalizedString("画中画", comment: ""), icon: Image(systemName: "pip"),
                              selected: pictureInPicture.isActive, action: pictureInPicture.toggle)
        .disabled(!canTogglePictureInPicture)
        .opacity(canTogglePictureInPicture ? 1 : 0.45)
    }

    private var canTogglePictureInPicture: Bool {
        session.isConnected && session.hasVideoFrame && pictureInPicture.canToggle
    }

    private var canShowPrivacyControls: Bool {
        !session.viewOnly && session.privacyScreen.desktopAvailable
    }

    private var displayPage: some View {
        VStack(spacing: 8) {
            Menu {
                ForEach(Array(session.displays.enumerated()), id: \.offset) { index, name in
                    Button {
                        releaseMouse()
                        session.selectDisplay(index)
                    } label: {
                        if index == session.selectedDisplay {
                            Label(name, systemImage: "checkmark")
                        } else {
                            Text(name)
                        }
                    }
                }
            } label: {
                rowLabel(NSLocalizedString("显示器", comment: ""), symbol: "display", trailingSymbol: "chevron.up.chevron.down")
            }
            .buttonStyle(.plain)

            actionRow(NSLocalizedString("重置缩放", comment: ""), symbol: "arrow.down.right.and.arrow.up.left", action: resetZoom)
                .disabled(!canResetZoom)
                .opacity(canResetZoom ? 1 : 0.45)

            if !session.videoSettingsFeedback.isEmpty {
                if session.videoSettings.failed {
                    Button(session.videoSettingsFeedback, action: session.retryVideoSettings)
                        .font(.caption)
                        .frame(maxWidth: .infinity, alignment: .leading)
                } else {
                    statusText(session.videoSettingsFeedback)
                }
            }
            FloatingVideoSettings(session: session)
        }
    }

    private var securityPage: some View {
        VStack(spacing: 8) {
            if canShowPrivacyControls {
                let enabled = session.privacyScreen.enabled(at: session.privacyClock)
                let canToggle = session.isConnected && session.privacyScreen.canToggle(at: session.privacyClock)
                Button(action: session.togglePrivacyScreen) {
                    rowLabel(session.privacyScreen.buttonTitle(at: session.privacyClock),
                             symbol: enabled ? "eye.slash" : "eye", selected: enabled)
                }
                .buttonStyle(.plain)
                .disabled(!canToggle)
                .opacity(canToggle ? 1 : 0.45)
                .accessibilityLabel(NSLocalizedString("隐私屏", comment: ""))
                .accessibilityValue(session.privacyScreen.status(at: session.privacyClock))
                .accessibilityHint(session.privacyScreen.active ? NSLocalizedString("关闭隐私屏", comment: "") : NSLocalizedString("开启隐私屏", comment: ""))
            }
            statusText(session.privacyScreen.feedback(at: session.privacyClock))
        }
    }

    private var systemPage: some View {
        VStack(alignment: .leading, spacing: 8) {
            Text(NSLocalizedString("网络状态", comment: ""))
                .font(.subheadline.weight(.semibold))
                .accessibilityAddTraits(.isHeader)
            FloatingNetworkStatistics(snapshot: displayedNetworkSnapshot,
                                      frameSize: displayedFrameSize,
                                      endpointsExpanded: $endpointsExpanded)
        }
    }

    @ViewBuilder private var morePage: some View {
        if !session.viewOnly {
            VStack(spacing: 4) {
                if !gameActive {
                    actionRow(NSLocalizedString("键盘", comment: ""), symbol: "keyboard", action: showKeyboard)
                }
                if session.supportsNativeTouch {
                    Button {
                        releaseMouse()
                        session.editSessionPreferences { $0.nativeTouch.toggle() }
                    } label: {
                        rowLabel(NSLocalizedString("原生触控", comment: ""), symbol: "hand.point.up.left",
                                 selected: session.nativeTouchEnabled)
                    }
                    .buttonStyle(.plain)
                    .accessibilityAddTraits(session.nativeTouchEnabled ? .isSelected : [])
                }
                if !gameActive {
                    actionRow(session.preferences.virtualMouseVisible ? NSLocalizedString("收起鼠标", comment: "") : NSLocalizedString("虚拟鼠标", comment: ""),
                              symbol: "computermouse", action: toggleMouse)
                    if !session.nativeTouchEnabled {
                        actionRow(session.preferences.mouseControlMode == .relative ? NSLocalizedString("相对鼠标", comment: "") : NSLocalizedString("绝对鼠标", comment: ""),
                                  symbol: "computermouse") {
                            session.editSessionPreferences {
                                $0.mouseControlMode = $0.mouseControlMode == .relative ? .absolute : .relative
                            }
                        }
                    }
                }
                actionRow(NSLocalizedString("发送文件", comment: ""), symbol: "folder.badge.plus", action: chooseFile)
                actionRow(NSLocalizedString("剪贴板", comment: ""), symbol: "doc.on.clipboard", action: session.sendClipboard)
                statusText(session.clipboardStatus)
            }
        }
    }

    @ViewBuilder private var transferStatus: some View {
        if !session.transferStatus.isEmpty {
            HStack(spacing: 8) {
                Text(session.transferStatus)
                    .font(.caption2)
                    .foregroundStyle(.secondary)
                    .lineLimit(1)
                Spacer(minLength: 0)
                if session.transferProgress > 0 && session.transferProgress < 1 {
                    ProgressView(value: session.transferProgress)
                        .frame(width: 60)
                }
                if let file = session.receivedFileURL {
                    ShareLink(item: file) {
                        Image(systemName: "square.and.arrow.up")
                    }
                }
            }
        }
    }

    private func categoryButton(_ destination: Page, symbol: String) -> some View {
        Button {
            endpointsExpanded = false
            page = destination
        } label: {
            rowLabel(destination.title, symbol: symbol, trailingSymbol: "chevron.forward")
        }
        .buttonStyle(.plain)
    }

    private func actionRow(_ title: String, symbol: String, action: @escaping () -> Void) -> some View {
        Button(action: action) {
            rowLabel(title, symbol: symbol)
        }
        .buttonStyle(.plain)
    }

    private func rowLabel(_ title: String, symbol: String, selected: Bool = false, trailingSymbol: String? = nil) -> some View {
        HStack(spacing: 9) {
            Image(systemName: symbol)
                .frame(width: 20)
                .accessibilityHidden(true)
            Text(title)
            Spacer(minLength: 0)
            if let trailingSymbol {
                Image(systemName: trailingSymbol)
                    .font(.caption)
                    .foregroundStyle(.secondary)
                    .accessibilityHidden(true)
            }
        }
        .font(.subheadline.weight(.medium))
        .foregroundStyle(selected ? Color.accentColor : Color.primary)
        .padding(.horizontal, 10)
        .frame(minHeight: 44)
        .background(selected ? Color.accentColor.opacity(0.16) : Color.primary.opacity(0.07),
                    in: RoundedRectangle(cornerRadius: 8))
        .contentShape(Rectangle())
    }

    @ViewBuilder private func statusText(_ value: String) -> some View {
        if !value.isEmpty {
            Text(value)
                .font(.caption2)
                .foregroundStyle(.secondary)
                .frame(maxWidth: .infinity, alignment: .leading)
        }
    }
}

private struct ScrollingCodecName: View {
    let value: String
    @State private var textWidth: CGFloat = 0
    @State private var startedAt = Date()
    @ScaledMetric(relativeTo: .caption) private var lineHeight = 16.0

    var body: some View {
        GeometryReader { bounds in
            TimelineView(.animation(minimumInterval: 1.0 / 30, paused: textWidth <= bounds.size.width)) { context in
                Text(value)
                    .lineLimit(1)
                    .fixedSize()
                    .background {
                        GeometryReader { text in
                            Color.clear
                                .onAppear { textWidth = text.size.width }
                                .onValueChange(of: text.size.width) { textWidth = $0; startedAt = Date() }
                        }
                    }
                    .offset(x: offset(in: bounds.size.width, at: context.date))
                    .frame(width: bounds.size.width, height: bounds.size.height, alignment: .leading)
                    .clipped()
            }
            .onAppear { startedAt = Date() }
            .onValueChange(of: value) { _ in startedAt = Date() }
            .onValueChange(of: bounds.size.width) { _ in startedAt = Date() }
        }
        .frame(height: lineHeight)
        .accessibilityElement(children: .ignore)
        .accessibilityLabel(value)
    }

    private func offset(in width: CGFloat, at time: Date) -> CGFloat {
        let distance = max(0, textWidth - width)
        guard distance > 0 else { return width - textWidth }
        // Pause for one second at each end, then repeat at 30 points/second.
        let phase = max(0, time.timeIntervalSince(startedAt)).truncatingRemainder(dividingBy: Double(distance) / 30 + 2)
        return -min(distance, CGFloat(max(0, phase - 1) * 30))
    }
}

private struct FloatingNetworkStatistics: View {
    let snapshot: RemoteNetworkSnapshot
    let frameSize: CGSize
    @Binding var endpointsExpanded: Bool

    var body: some View {
        VStack(spacing: 10) {
            VStack(spacing: 0) {
                trafficRow("", inbound: NSLocalizedString("接收", comment: ""), outbound: NSLocalizedString("发送", comment: ""), loss: NSLocalizedString("丢包率", comment: ""))
                    .foregroundStyle(.secondary)
                trafficRow(NSLocalizedString("视频", comment: ""), statistics: snapshot.report?.video)
                trafficRow(NSLocalizedString("音频", comment: ""), statistics: snapshot.report?.audio)
                trafficRow(NSLocalizedString("数据", comment: ""), statistics: snapshot.report?.data)
                trafficRow(NSLocalizedString("合计", comment: ""), statistics: snapshot.report?.total)
                    .fontWeight(.semibold)
                    .background(Color.blue.opacity(0.07), in: RoundedRectangle(cornerRadius: 5))
            }
            .font(.caption2.monospacedDigit())

            Divider()

            VStack(spacing: 7) {
                detail(NSLocalizedString("帧率", comment: ""), value: "\(snapshot.framesPerSecond) FPS")
                detail(NSLocalizedString("分辨率", comment: ""), value: resolution)
                detail(NSLocalizedString("画面延时", comment: ""), value: RemoteNetworkSnapshot.latency(snapshot.videoLatencyMilliseconds))
                detail(NSLocalizedString("连接延时（RTT）", comment: ""), value: RemoteNetworkSnapshot.latency(snapshot.rttMilliseconds))
                if let report = snapshot.report, report.hasDirectEndpoints {
                    Button {
                        endpointsExpanded.toggle()
                    } label: {
                        HStack(spacing: 4) {
                            Text(NSLocalizedString("连接方式", comment: "")).foregroundStyle(.secondary)
                            Spacer(minLength: 8)
                            Text(snapshot.connectionMode)
                            Image(systemName: endpointsExpanded ? "chevron.down" : "chevron.right")
                                .font(.caption2).accessibilityHidden(true)
                        }
                        .contentShape(Rectangle())
                    }
                    if endpointsExpanded {
                        detail(NSLocalizedString("本端地址", comment: ""), value: report.localEndpoint)
                        detail(NSLocalizedString("对端地址", comment: ""), value: report.remoteEndpoint)
                    }
                } else {
                    detail(NSLocalizedString("连接方式", comment: ""), value: snapshot.connectionMode)
                }
                HStack {
                    Text(NSLocalizedString("媒体加密", comment: ""))
                        .foregroundStyle(.secondary)
                    Spacer(minLength: 8)
                    if let report = snapshot.report {
                        Label(report.srtpActive ? NSLocalizedString("SRTP 已启用", comment: "") : NSLocalizedString("未启用", comment: ""),
                              systemImage: report.srtpActive ? "lock.shield" : "lock.open")
                            .foregroundStyle(report.srtpActive ? Color.green : Color.secondary)
                    } else {
                        Text("—")
                    }
                }
                .accessibilityElement(children: .combine)
                codec(NSLocalizedString("被控端编码器", comment: ""), value: snapshot.remoteVideoEncoder)
                codec(NSLocalizedString("控制端解码器", comment: ""), value: snapshot.localVideoDecoder)
            }
            .font(.caption.monospacedDigit())
        }
        .padding(.vertical, 2)
    }

    private var resolution: String {
        guard frameSize.width > 0, frameSize.height > 0 else { return "—" }
        return "\(Int(frameSize.width)) × \(Int(frameSize.height))"
    }

    private func detail(_ title: String, value: String) -> some View {
        HStack {
            Text(title).foregroundStyle(.secondary)
            Spacer(minLength: 8)
            Text(value)
        }
        .accessibilityElement(children: .combine)
    }

    private func codec(_ title: String, value: String) -> some View {
        HStack(spacing: 8) {
            Text(title).foregroundStyle(.secondary).fixedSize()
            ScrollingCodecName(value: value.isEmpty ? "—" : value)
        }
        .accessibilityElement(children: .combine)
    }

    private func trafficRow(_ title: String, statistics: RemoteTrafficStatistics?) -> some View {
        trafficRow(title,
                   inbound: RemoteNetworkSnapshot.bitrate(statistics?.inboundBitrate),
                   outbound: RemoteNetworkSnapshot.bitrate(statistics?.outboundBitrate),
                   loss: RemoteNetworkSnapshot.lossRate(statistics?.lossRate))
            .accessibilityLabel(String(format: NSLocalizedString("%1$@，接收 %2$@，发送 %3$@，丢包率 %4$@", comment: ""), String(describing: title), String(describing: RemoteNetworkSnapshot.bitrate(statistics?.inboundBitrate)), String(describing: RemoteNetworkSnapshot.bitrate(statistics?.outboundBitrate)), String(describing: RemoteNetworkSnapshot.lossRate(statistics?.lossRate))))
    }

    private func trafficRow(_ title: String, inbound: String,
                            outbound: String, loss: String) -> some View {
        HStack(spacing: 4) {
            Text(title).frame(width: 48, alignment: .leading)
            Text(inbound).frame(maxWidth: .infinity, alignment: .trailing)
            Text(outbound).frame(maxWidth: .infinity, alignment: .trailing)
            Text(loss).frame(width: 46, alignment: .trailing)
        }
        .lineLimit(1)
        .minimumScaleFactor(0.75)
        .padding(.horizontal, 4)
        .padding(.vertical, 5)
        .accessibilityElement(children: .combine)
    }
}

private struct FloatingVideoSettings: View {
    @ObservedObject var session: RemoteSessionModel
    @State private var showingResolutions = false

    var body: some View {
        let display = session.displayResolutions.display(session.selectedDisplay)
        let canChooseResolution = !session.viewOnly && session.isConnected && !session.displayResolutions.pending
            && !session.privacyScreen.unlockNotice && display?.modes.isEmpty == false

        VStack(alignment: .leading, spacing: 12) {
            VStack(alignment: .leading, spacing: 5) {
                Text(NSLocalizedString("被控端分辨率", comment: ""))
                    .font(.caption).foregroundStyle(.secondary)
                Button {
                    showingResolutions = true
                } label: {
                    HStack {
                        Text(display?.current.label ?? NSLocalizedString("设备不支持", comment: ""))
                        Spacer()
                        Image(systemName: "chevron.forward")
                            .accessibilityHidden(true)
                    }
                    .font(.subheadline).padding(8)
                    .background(Color.secondary.opacity(0.1), in: RoundedRectangle(cornerRadius: 7))
                }
                .disabled(!canChooseResolution)
                if session.displayResolutions.pending {
                    Text(NSLocalizedString("等待电脑端确认…", comment: "")).font(.caption).foregroundStyle(.secondary)
                } else if session.displayResolutions.failed {
                    Text(NSLocalizedString("调整失败，请重试。", comment: "")).font(.caption).foregroundStyle(.secondary)
                }
            }
            settingRow(NSLocalizedString("画面质量", comment: ""), options: [NSLocalizedString("低", comment: ""), NSLocalizedString("中", comment: ""), NSLocalizedString("高", comment: "")],
                       values: [0, 1, 2], selection: Binding(
                        get: { session.videoSettings.selection.quality },
                        set: { session.updateVideoSettings(quality: $0) }
                       ))
            settingRow(NSLocalizedString("画面采集帧率", comment: ""), options: session.videoSettings.frameRates.map { "\($0) fps" },
                       values: session.videoSettings.frameRates, selection: Binding(
                        get: { session.videoSettings.selection.frameRate },
                        set: { session.updateVideoSettings(frameRate: $0) }
                       ))
            settingRow(NSLocalizedString("画面偏好", comment: ""), options: VideoAdaptationPolicy.allCases.map(\.title),
                       values: VideoAdaptationPolicy.allCases.map { $0.bridgeValue.rawValue },
                       selection: Binding(
                        get: { session.videoSettings.selection.preference },
                        set: { session.updateVideoSettings(preference: $0) }
                       ))
        }
        .padding(.vertical, 2)
        .sheet(isPresented: $showingResolutions) {
            if let display {
                DisplayResolutionList(display: display) { mode in
                    session.updateDisplayResolution(mode, displayID: display.display_id, displayKey: display.display_key)
                }
            }
        }
        .onValueChange(of: canChooseResolution ? display?.display_key : nil) { _ in
            showingResolutions = false
        }
    }

    private func settingRow(_ title: String, options: [String], values: [Int],
                            selection: Binding<Int>) -> some View {
        VStack(alignment: .leading, spacing: 5) {
            Text(title)
                .font(.caption)
                .foregroundStyle(.secondary)
            let showSelection = session.videoSettings.pending || session.videoSettings.hasConfirmation
            VideoSettingSegments(labels: options, selectedIndex: showSelection ? values.firstIndex(of: selection.wrappedValue) : nil) {
                selection.wrappedValue = values[$0]
            }
            .disabled(!session.canChangeVideoSettings)
        }
    }
}

private struct DisplayResolutionList: View {
    let display: RemoteDisplayResolutionInfo
    let select: (RemoteDisplayResolution) -> Void
    @Environment(\.dismiss) private var dismiss

    var body: some View {
        let modes = Set(display.modes).sorted { ($0.width, $0.height) > ($1.width, $1.height) }
        NavigationStack {
            List(modes, id: \.self) { mode in
                Button {
                    select(mode)
                    dismiss()
                } label: {
                    HStack {
                        Text(mode.label).foregroundStyle(.primary)
                        Spacer()
                        if mode == display.current {
                            Image(systemName: "checkmark").accessibilityHidden(true)
                        }
                    }
                }
                .accessibilityAddTraits(mode == display.current ? .isSelected : [])
            }
            .navigationTitle(NSLocalizedString("被控端分辨率", comment: ""))
            .navigationBarTitleDisplayMode(.inline)
            .toolbar {
                ToolbarItem(placement: .cancellationAction) {
                    Button(NSLocalizedString("取消", comment: "")) { dismiss() }
                }
            }
        }
    }
}

private struct FloatingControlButton<Icon: View>: View {
    static var minimumWidth: CGFloat { 44 }
    let title: String
    let icon: Icon
    var selected = false
    var role: ButtonRole? = nil
    let action: () -> Void

    var body: some View {
        Button(role: role, action: action) {
            VStack(spacing: 4) {
                icon
                    .font(.system(size: 16, weight: .semibold))
                    .accessibilityHidden(true)
                Text(title)
                    .font(.caption2.weight(.medium))
                    .lineLimit(2, reservesSpace: true)
                    .multilineTextAlignment(.center)
                    .allowsTightening(true)
                    .minimumScaleFactor(0.7)
            }
            .foregroundStyle(role == .destructive ? Color.red : (selected ? Color.accentColor : Color.primary))
            .padding(.horizontal, 2)
            .padding(.vertical, 4)
            .frame(minWidth: Self.minimumWidth, maxWidth: .infinity, minHeight: 52)
            .background(selected ? Color.accentColor.opacity(0.16) : Color.primary.opacity(0.07),
                        in: RoundedRectangle(cornerRadius: 10, style: .continuous))
            .contentShape(Rectangle())
        }
        .buttonStyle(.plain)
        .accessibilityAddTraits(selected ? .isSelected : [])
    }
}

private struct RemoteCursorOverlay: View {
    let normalizedPosition: CGPoint
    let normalizedVisualOffset: CGPoint
    let contentSize: CGSize
    let viewportScale: CGFloat
    let bitmap: RemoteCursorBitmapView?
    let shape: Int

    var body: some View {
        let scale = max(viewportScale, 0.0001)
        // The bitmap carries its own hotspot. The visual offset corrects only
        // the locally drawn semantic glyph.
        let visualOffset = bitmap == nil ? normalizedVisualOffset : .zero
        let x = min(max(normalizedPosition.x + visualOffset.x, 0), 1) *
            contentSize.width
        let y = min(max(normalizedPosition.y + visualOffset.y, 0), 1) *
            contentSize.height
        let offset = bitmap.map {
            CGPoint(x: $0.size.width / 2 - $0.hotspot.x, y: $0.size.height / 2 - $0.hotspot.y)
        } ?? RemoteCursorGlyph.hotspotOffset(for: shape)

        ZStack(alignment: .topLeading) {
            Group {
                if let bitmap {
                    bitmap
                } else {
                    RemoteCursorGlyph(shape: shape)
                }
            }
                // The cursor lives inside the exact same transformed view as
                // the decoded frame, so its anchor cannot drift from video
                // because of an independently reconstructed transform. Undo
                // the outer zoom for the glyph itself and pre-divide the
                // hotspot offset so the cursor remains a constant screen size.
                .scaleEffect(1 / scale, anchor: .center)
                .position(x: x + offset.x / scale,
                          y: y + offset.y / scale)
        }
        .frame(width: contentSize.width, height: contentSize.height,
               alignment: .topLeading)
    }
}

struct RemoteCursorBitmapView: View {
    private let image: UIImage
    private let atNativeResolution: Bool
    let size: CGSize
    let hotspot: CGPoint

    init?(bitmap: RemoteCursorBitmap?, desktop: CGSize, surface: CGSize, displayScale: CGFloat) {
        guard let bitmap, desktop.width > 0, desktop.height > 0,
              surface.width > 0, surface.height > 0, displayScale > 0 else { return nil }
        // The bridge supplies the image size and hotspot in host logical units.
        // Fit them to the unzoomed desktop and avoid magnifying source pixels on Retina.
        let fit = min(surface.width / desktop.width, surface.height / desktop.height)
        let native = bitmap.image.scale / displayScale
        let scale = min(fit, native)
        image = bitmap.image
        atNativeResolution = native <= fit
        size = CGSize(width: image.size.width * scale, height: image.size.height * scale)
        hotspot = CGPoint(x: bitmap.hotspot.x * scale, y: bitmap.hotspot.y * scale)
    }

    var body: some View {
        Image(uiImage: image).renderingMode(.original).interpolation(atNativeResolution ? .none : .high)
            .resizable()
            .frame(width: size.width, height: size.height)
            .accessibilityHidden(true)
    }
}

struct RemoteCursorGlyph: View {
    let shape: Int

    var body: some View {
        Group {
            if shape == 0 {
                ZStack {
                    RemoteCursorArrowShape()
                        .stroke(Color.black, lineWidth: 1.75)
                    RemoteCursorArrowShape()
                        .fill(Color.white)
                }
                .frame(width: 12, height: 15)
            } else if shape == 7 {
                ZStack {
                    RemoteIBeamShape()
                        .stroke(Color.black, lineWidth: 2.5)
                    RemoteIBeamShape()
                        .stroke(Color.white, lineWidth: 1)
                }
                .frame(width: 12, height: 15)
            } else {
                Image(systemName: availableSymbolName)
                    .font(.system(size: 10.5, weight: .black))
                    .symbolRenderingMode(.monochrome)
                    .foregroundStyle(.white)
                    .shadow(color: .black, radius: 0.75)
            }
        }
        .frame(width: 15, height: 15)
        .accessibilityHidden(true)
    }

    static func hotspotOffset(for shape: Int) -> CGPoint {
        switch shape {
        case 0:
            // The arrow path's visual tip is near (2.5, 0.6) inside its
            // 15-point container, rather than at the container origin.
            return CGPoint(x: 5, y: 7)
        case 3:
            return CGPoint(x: 4.5, y: 4.5)
        default:
            return .zero
        }
    }

    private var availableSymbolName: String {
        let desired: String
        switch shape {
        case 2: desired = "questionmark.circle.fill"
        case 3: desired = "hand.point.up.left.fill"
        case 4: desired = "arrow.triangle.2.circlepath"
        case 5: desired = "hourglass"
        case 6: desired = "scope"
        case 8: desired = "arrow.turn.up.right"
        case 9: desired = "plus.square.on.square"
        case 10: desired = "arrow.up.and.down.and.arrow.left.and.right"
        case 11, 12: desired = "nosign"
        case 13: desired = "hand.raised.fill"
        case 14: desired = "hand.raised.fist.fill"
        case 15, 25: desired = "arrow.left.and.right"
        case 16, 26: desired = "arrow.up.and.down"
        case 17: desired = "arrow.up"
        case 18: desired = "arrow.right"
        case 19: desired = "arrow.down"
        case 20: desired = "arrow.left"
        case 21: desired = "arrow.up.right"
        case 22: desired = "arrow.up.left"
        case 23: desired = "arrow.down.right"
        case 24: desired = "arrow.down.left"
        case 27: desired = "arrow.up.right.and.arrow.down.left"
        case 28: desired = "arrow.up.left.and.arrow.down.right"
        default: desired = "arrow.up.left"
        }
        return UIImage(systemName: desired) == nil ? "arrow.up.left" : desired
    }
}

struct RemoteCursorArrowShape: Shape {
    func path(in rect: CGRect) -> Path {
        var path = Path()
        path.move(to: CGPoint(x: rect.minX + rect.width * 0.08,
                              y: rect.minY + rect.height * 0.04))
        path.addLine(to: CGPoint(x: rect.minX + rect.width * 0.08,
                                 y: rect.minY + rect.height * 0.78))
        path.addLine(to: CGPoint(x: rect.minX + rect.width * 0.34,
                                 y: rect.minY + rect.height * 0.60))
        path.addLine(to: CGPoint(x: rect.minX + rect.width * 0.55,
                                 y: rect.minY + rect.height * 0.94))
        path.addLine(to: CGPoint(x: rect.minX + rect.width * 0.73,
                                 y: rect.minY + rect.height * 0.84))
        path.addLine(to: CGPoint(x: rect.minX + rect.width * 0.52,
                                 y: rect.minY + rect.height * 0.51))
        path.addLine(to: CGPoint(x: rect.minX + rect.width * 0.88,
                                 y: rect.minY + rect.height * 0.49))
        path.closeSubpath()
        return path
    }
}

private struct RemoteIBeamShape: Shape {
    func path(in rect: CGRect) -> Path {
        var path = Path()
        let centerX = rect.midX
        let top = rect.minY + 2
        let bottom = rect.maxY - 2
        path.move(to: CGPoint(x: centerX, y: top))
        path.addLine(to: CGPoint(x: centerX, y: bottom))
        path.move(to: CGPoint(x: rect.minX + 5, y: top))
        path.addLine(to: CGPoint(x: rect.maxX - 5, y: top))
        path.move(to: CGPoint(x: rect.minX + 5, y: bottom))
        path.addLine(to: CGPoint(x: rect.maxX - 5, y: bottom))
        return path
    }
}
