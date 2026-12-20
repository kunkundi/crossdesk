import GameController
import SwiftUI
import UIKit

enum RemoteVideoGeometry {
    private static func pixelAligned(_ rect: CGRect) -> CGRect {
        let scale = max(UIScreen.main.scale, 1)
        let minX = (rect.minX * scale).rounded() / scale
        let minY = (rect.minY * scale).rounded() / scale
        let maxX = (rect.maxX * scale).rounded() / scale
        let maxY = (rect.maxY * scale).rounded() / scale
        return CGRect(x: minX, y: minY,
                      width: max(0, maxX - minX),
                      height: max(0, maxY - minY))
    }

    static func aspectFitRect(containerSize: CGSize,
                              videoSize: CGSize) -> CGRect? {
        guard containerSize.width > 0, containerSize.height > 0,
              videoSize.width > 0, videoSize.height > 0 else { return nil }
        let videoAspect = videoSize.width / videoSize.height
        let containerAspect = containerSize.width / containerSize.height
        if videoAspect > containerAspect {
            let height = containerSize.width / videoAspect
            return pixelAligned(
                CGRect(x: 0, y: (containerSize.height - height) / 2,
                       width: containerSize.width, height: height)
            )
        }
        let width = containerSize.height * videoAspect
        return pixelAligned(
            CGRect(x: (containerSize.width - width) / 2, y: 0,
                   width: width, height: containerSize.height)
        )
    }

    static func transformedRect(containerSize: CGSize,
                                videoSize: CGSize,
                                scale: CGFloat,
                                offset: CGSize) -> CGRect? {
        guard let baseRect = aspectFitRect(containerSize: containerSize,
                                           videoSize: videoSize) else {
            return nil
        }
        // SwiftUI scales the video around the center of its own pixel-aligned
        // frame. That center can differ fractionally from the container center
        // after edge alignment, and the difference is amplified at 10x.
        let center = CGPoint(x: baseRect.midX, y: baseRect.midY)
        return CGRect(
            x: center.x + (baseRect.minX - center.x) * scale + offset.width,
            y: center.y + (baseRect.minY - center.y) * scale + offset.height,
            width: baseRect.width * scale,
            height: baseRect.height * scale
        )
    }

    static func canPanForPointer(scale: CGFloat, fixedPicture: Bool, fittedKeyboardPanLimit: CGFloat = 0) -> Bool {
        !fixedPicture && (scale > 1.001 || fittedKeyboardPanLimit > 0)
    }

    static func boundedPointerPan(_ delta: CGSize, video: CGRect, surface: CGRect) -> CGSize {
        CGSize(width: min(max(delta.width, min(0, surface.maxX - video.maxX)), max(0, surface.minX - video.minX)),
               height: min(max(delta.height, min(0, surface.maxY - video.maxY)), max(0, surface.minY - video.minY)))
    }

    static func normalizedPointer(_ point: CGPoint, in rect: CGRect) -> (Float, Float)? {
        guard !rect.isEmpty, point.x.isFinite, point.y.isFinite else { return nil }

        func coordinate(_ value: CGFloat, min lower: CGFloat, max upper: CGFloat) -> Float {
            // A pointer can stop one UIKit point inside the view at a screen edge.
            // Keep the continuous mapping everywhere between the two edge points.
            if upper - lower > 2 {
                if value <= lower + 1 { return 0 }
                if value >= upper - 1 { return 1 }
            }
            return Float(min(1, max(0, (value - lower) / (upper - lower))))
        }
        return (coordinate(point.x, min: rect.minX, max: rect.maxX),
                coordinate(point.y, min: rect.minY, max: rect.maxY))
    }

    // Leave enough room for the cursor glyph around its hotspot.
    static let pointerInset: CGFloat = 18

    static func visiblePointerBounds(video: CGRect, surfaceSize: CGSize) -> CGRect {
        let desktop = RemoteMouseInput.desktopBounds
        let first = CGPoint(x: -video.minX / video.width, y: -video.minY / video.height).clamped(to: desktop)
        let last = CGPoint(x: (max(0, surfaceSize.width - 1) - video.minX) / video.width,
                           y: (max(0, surfaceSize.height - 1) - video.minY) / video.height).clamped(to: desktop)
        return CGRect(origin: first, size: CGSize(width: last.x - first.x, height: last.y - first.y))
    }

    private static func inputRowY(above top: CGFloat) -> CGFloat {
        // Leave room for a line of text, even when the tap is just above the toolbar.
        top - min(32, top / 2)
    }

    private static func keyboardTop(over video: CGRect, coveredFrames: [CGRect]) -> CGFloat? {
        coveredFrames.filter {
            $0.maxY > video.minY && $0.maxX > video.minX && $0.minX < video.maxX
        }.map(\.minY).min()
    }

    static func fittedKeyboardPanLimit(video: CGRect, coveredFrames: [CGRect]) -> CGFloat {
        guard let top = keyboardTop(over: video, coveredFrames: coveredFrames) else { return 0 }
        return max(0, video.maxY - inputRowY(above: top))
    }

    static func keyboardLift(anchor: CGPoint, video: CGRect, surfaceSize: CGSize,
                             coveredFrames: [CGRect], atFit: Bool) -> CGFloat {
        // Use the top margin to reveal the entire fitted desktop, even after a tap
        // near the top. Give up the text margin before clipping the first row.
        if atFit, let top = keyboardTop(over: video, coveredFrames: coveredFrames), video.height <= top {
            return max(0, min(video.minY, video.maxY - inputRowY(above: top)))
        }

        let x = video.minX + anchor.x * video.width
        let y = video.minY + anchor.y * video.height
        var visibleY = y
        // Walk upwards through adjacent obstacles, e.g. the IME and its toolbar.
        for frame in coveredFrames.sorted(by: { $0.minY > $1.minY }) {
            // A zoomed desktop can extend past the screen. A bottom-docked keyboard
            // hides all rows below its top, including rows beyond the screen edge.
            let spansWidth = frame.minX <= 1 && frame.maxX >= surfaceSize.width - 1
            let reachesBottom = frame.maxY >= surfaceSize.height - 1
            let targetY = inputRowY(above: frame.minY)
            guard spansWidth || (frame.minX <= x && x <= frame.maxX),
                  visibleY > targetY, reachesBottom || visibleY <= frame.maxY else { continue }
            visibleY = targetY
        }
        return y - visibleY
    }

    static func pointerPan(position: CGFloat, length: CGFloat) -> CGFloat {
        let margin = min(pointerInset, length / 2)
        return min(max(position, margin), length - margin) - position
    }
}

enum KeyboardViewport {
    case holdLift(CGFloat)
    case followInput(CGPoint?)
    case panAtFit(hiddenVideoFraction: CGFloat)
    case keepViewport
}

struct RemoteViewportState: Equatable {
    var scale: CGFloat = 1
    var offset = CGSize.zero
    var freelyPanned = false
}

struct RemoteScrollDelta {
    let vertical: Bool
    // Whole notches for a wheel, 1/120 of a notch for precise scrolling.
    let amount: Int
    let precise: Bool
}

struct RemoteTouchInputView: UIViewRepresentable {
    let mouseInput: RemoteMouseInput
    let keyboardGeometry: RemoteKeyboardGeometry?
    let keyboardLift: CGFloat
    let fittedKeyboardPanLimit: CGFloat
    let keyboardViewportChanged: ((KeyboardViewport) -> Void)?
    let hardwareInputEnabled: Bool
    let supportsPreciseWheel: Bool
    let captureKeyboard: Bool
    let swapCtrlAndCommand: Bool
    let mappedTypingKeys: Set<Int>
    let mappedShortcuts: Set<Int>
    let sendKey: (UInt, Bool) -> Void
    let keyboardInputContext: RemoteKeyboardInputContext
    let videoSize: CGSize
    let viewOnly: Bool
    let nativeTouch: Bool
    let nativePen: Bool
    let pencilDoubleTap: () -> Void
    let sendTouch: ([[NSNumber]]) -> Void
    let fixedPicture: Bool
    let virtualMousePan: CGSize?
    let mouseBarFollowsPointer: Bool
    let fixedHotspot: CGPoint?
    let controlMode: MouseControlMode
    let remoteCursorPosition: CGPoint?
    let remoteCursorPositionRevision: UInt64
    let viewport: RemoteViewportState
    let viewportChanged: (RemoteViewportState) -> Void
    let move: (Float, Float) -> Void
    let leftDown: (Float, Float) -> Void
    let leftUp: (Float, Float) -> Void
    let rightClick: (Float, Float) -> Void
    let scroll: (Float, Float, RemoteScrollDelta) -> Void

    func makeUIView(context: Context) -> RemoteTouchSurface {
        RemoteTouchSurface()
    }

    func updateUIView(_ view: RemoteTouchSurface, context: Context) {
        view.mouseInput = mouseInput
        if view.keyboardGeometry !== keyboardGeometry {
            view.keyboardGeometry?.inputSurface = nil
            view.keyboardGeometry = keyboardGeometry
            keyboardGeometry?.inputSurface = view
        }
        view.keyboardLift = keyboardLift
        view.fittedKeyboardPanLimit = fittedKeyboardPanLimit
        view.keyboardViewportChanged = keyboardViewportChanged
        view.keyboard.send = sendKey
        view.keyboard.swapCtrlAndCommand = swapCtrlAndCommand
        view.keyboard.mappedTypingKeys = mappedTypingKeys
        view.keyboard.mappedShortcuts = mappedShortcuts
        keyboardInputContext.physicalKeyboard = hardwareInputEnabled ? view.keyboard : nil
        view.configureHardwareInput(enabled: hardwareInputEnabled, captureKeyboard: captureKeyboard)
        view.supportsPreciseWheel = supportsPreciseWheel
        view.videoSize = videoSize
        view.viewOnly = viewOnly
        view.nativeTouch = nativeTouch
        view.nativePen = nativePen
        view.onPencilDoubleTap = pencilDoubleTap
        view.sendTouch = sendTouch
        view.fixedPicture = fixedPicture
        view.virtualMousePan = virtualMousePan
        view.mouseBarFollowsPointer = mouseBarFollowsPointer
        view.fixedHotspot = fixedHotspot
        view.controlMode = view.fixedMousePointer ? .relative : controlMode
        view.setViewport(viewport)
        view.onViewportChanged = viewportChanged
        view.onMove = move
        view.onLeftDown = leftDown
        view.onLeftUp = leftUp
        view.onRightClick = rightClick
        view.onScroll = scroll
        view.synchronizeRemoteCursor(remoteCursorPosition,
                                     revision: remoteCursorPositionRevision)
    }
}

/// Classify the first two contacts before a direct pinch or scroll starts.
private final class FingerPinchGestureRecognizer: UIGestureRecognizer {
    private let scrollTolerance: CGFloat = 12
    private let spanTolerance: CGFloat = 14
    private let fingerMotionTolerance: CGFloat = 2.4
    private let anchoredPinchDelay: TimeInterval = 0.06
    private var fingers: [UITouch] = []
    private var start: [CGPoint] = []
    private var referenceSpan: CGFloat = 0
    private var motionBeganAt: TimeInterval?

    var initialMidpoint: CGPoint {
        CGPoint(x: (start[0].x + start[1].x) / 2, y: (start[0].y + start[1].y) / 2)
    }

    private var span: CGFloat {
        let first = fingers[0].location(in: view)
        let second = fingers[1].location(in: view)
        return max(4, hypot(second.x - first.x, second.y - first.y))
    }

    func takeScaleFactor() -> CGFloat {
        let current = span
        let factor = current / referenceSpan
        referenceSpan = current
        return factor
    }

    override func touchesBegan(_ touches: Set<UITouch>, with event: UIEvent) {
        for touch in touches {
            if fingers.count < 2 {
                fingers.append(touch)
                if fingers.count == 2 {
                    start = fingers.map { $0.location(in: view) }
                    referenceSpan = span
                }
            } else {
                ignore(touch, for: event)
                state = state == .possible ? .failed : .cancelled
            }
        }
    }

    override func touchesMoved(_ touches: Set<UITouch>, with event: UIEvent) {
        guard fingers.count == 2 else { return }
        if state == .possible {
            let first = fingers[0].location(in: view)
            let second = fingers[1].location(in: view)
            let dx0 = first.x - start[0].x, dy0 = first.y - start[0].y
            let dx1 = second.x - start[1].x, dy1 = second.y - start[1].y
            let move0 = hypot(dx0, dy0), move1 = hypot(dx1, dy1)
            let translation = hypot(dx0 + dx1, dy0 + dy1) / 2
            let spacing = abs(span - referenceSpan)
            guard max(move0, move1) >= fingerMotionTolerance else { return }
            let beganAt = motionBeganAt ?? event.timestamp
            motionBeganAt = beganAt
            // A slower finger can travel in the same direction even when the faster one
            // has already changed the span substantially. Compare directions above jitter.
            let bothMoving = min(move0, move1) >= fingerMotionTolerance
            let movingTogether = bothMoving && dx0 * dx1 + dy0 * dy1 >= 0.8 * move0 * move1

            if movingTogether {
                if translation >= scrollTolerance { state = .failed }
            } else if bothMoving && translation >= scrollTolerance && spacing <= translation {
                state = .failed
            } else if spacing >= translation * 1.25 {
                // Give the second finger time to join before accepting an anchored pinch.
                if bothMoving && spacing >= spanTolerance ||
                    spacing >= 2 * spanTolerance && event.timestamp - beganAt >= anchoredPinchDelay {
                    state = .began
                }
            }
        } else if state == .began || state == .changed {
            state = .changed
        }
    }

    override func touchesEnded(_ touches: Set<UITouch>, with event: UIEvent) {
        if state == .possible { state = .failed }
        else if state == .began || state == .changed { state = .ended }
    }

    override func touchesCancelled(_ touches: Set<UITouch>, with event: UIEvent) {
        if state == .possible { state = .failed }
        else if state == .began || state == .changed { state = .cancelled }
    }

    override func reset() {
        super.reset()
        fingers.removeAll(keepingCapacity: true)
        start.removeAll(keepingCapacity: true)
        motionBeganAt = nil
    }
}

final class RemoteTouchSurface: UIView, UIGestureRecognizerDelegate, UIPencilInteractionDelegate {
    weak var keyboardGeometry: RemoteKeyboardGeometry?
    var keyboardLift: CGFloat = 0
    var fittedKeyboardPanLimit: CGFloat = 0
    var keyboardViewportChanged: ((KeyboardViewport) -> Void)?
    private enum ViewportGesture { case pan, zoom }
    private var keyboardGesture: ViewportGesture?
    var mouseInput: RemoteMouseInput? {
        didSet {
            guard oldValue !== mouseInput else { return }
            if oldValue?.touchSurface === self { oldValue?.touchSurface = nil }
            mouseInput?.touchSurface = self
        }
    }
    var sendTouch: (([[NSNumber]]) -> Void)?
    var onPencilDoubleTap: (() -> Void)?
    private var rejectFingersUntil: TimeInterval = 0
    private var pencilTouch: UITouch? {
        didSet {
            if oldValue != nil && pencilTouch == nil {
                rejectFingersUntil = ProcessInfo.processInfo.systemUptime + 0.3
            }
        }
    }
    private var rejectingPalm: Bool {
        pencilTouch != nil || ProcessInfo.processInfo.systemUptime < rejectFingersUntil
    }
    var nativePen = false {
        willSet { if newValue != nativePen { cancelPencil() } }
    }
    private var contactIDs: [ObjectIdentifier: Int] = [:]
    private var pointerGestures: [UIGestureRecognizer] = []
    private var fingerOrigins: [UITouch: CGPoint] = [:]
    private var fingerStarted: TimeInterval = 0
    private var fingerRevision: UInt64 = 0
    private var firstFingerLocation = CGPoint.zero
    private var lastFingerLocation = CGPoint.zero
    private var absoluteFingerInside = false
    private var fingerMoved = false
    private var multiFinger = false
    private var suppressFingers = false
    private var rightTarget: CGPoint?
    private var holdTimer: Timer?
    private var holdingLeft = false
    var fingerControlsPointer: Bool { !viewOnly && !nativeTouch && !fingerOrigins.isEmpty && !suppressFingers }
    private var lastTap: (point: (Float, Float), time: TimeInterval, revision: UInt64)?
    var viewOnly = false {
        didSet {
            guard oldValue != viewOnly else { return }
            lastTap = nil
            cancelHeldDrag()
            for gesture in pointerGestures { gesture.isEnabled = !viewOnly }
        }
    }
    var nativeTouch = false {
        didSet {
            if oldValue != nativeTouch { lastTap = nil }
            if !oldValue && nativeTouch { cancelHeldDrag() }
            if oldValue && !nativeTouch { cancelContacts() }
        }
    }

    func cancelContacts() {
        guard !contactIDs.isEmpty else { return }
        contactIDs.removeAll()
        sendTouch?([])
    }

    func cancelInput() {
        cancelContacts()
        resetHardwareInput()
    }

    func sendGameTap(at location: CGPoint) {
        guard !viewOnly, !nativeTouch, let (x, y) = normalized(location) else { return }
        mouseInput?.lastPrimaryInput = CGPoint(x: CGFloat(x), y: CGFloat(y))
        let px = NSNumber(value: x), py = NSNumber(value: y)
        sendTouch?([[0, 0, px, py]])
        sendTouch?([[0, 2, px, py]])
    }

    func forwardNativeTouches(_ touches: Set<UITouch>, phase: Int) {
        guard nativeTouch, !viewOnly, !touches.isEmpty else { return }
        guard let rect = renderRect(), !rect.isEmpty else { cancelContacts(); return }
        var frame: [[NSNumber]] = []
        for touch in touches where touch.type == .direct {
            let key = ObjectIdentifier(touch)
            let p = touch.location(in: self)
            if phase == 0 {
                guard rect.contains(p), let id = (0..<10).first(where: { !contactIDs.values.contains($0) }) else { continue }
                contactIDs[key] = id
            }
            guard let id = contactIDs[key] else { continue }
            let x = min(1, max(0, (p.x - rect.minX) / rect.width))
            let y = min(1, max(0, (p.y - rect.minY) / rect.height))
            if phase == 0, touches.count == 1, contactIDs.count == 1 {
                mouseInput?.lastPrimaryInput = CGPoint(x: x, y: y)
            }
            frame.append([NSNumber(value: id), NSNumber(value: phase),
                          NSNumber(value: Double(x)), NSNumber(value: Double(y))])
            if phase >= 2 { contactIDs.removeValue(forKey: key) }
        }
        if !frame.isEmpty {
            if mouseInput?.showsHardwareCursor == true { mouseInput?.showsHardwareCursor = false }
            sendTouch?(frame)
        }
    }

    let keyboard = RemotePhysicalKeyboard()
    private var hardwareEnabled = false
    var supportsPreciseWheel = false
    private var keyboardEnabled = false
    private var hardwareDragActive = false
    private var pointerBounds = CGRect.zero
    private var lastHardwareLocation: CGPoint?
    private var wheelLocation: CGPoint?
    private var gesturesInsideVideo: Set<ObjectIdentifier> = []

    func configureHardwareInput(enabled: Bool, captureKeyboard: Bool) {
        if hardwareEnabled && !enabled { resetHardwareInput() }
        hardwareEnabled = enabled
        let needsKeyboard = enabled && captureKeyboard
        if keyboardEnabled != needsKeyboard {
            keyboardEnabled = needsKeyboard
            if enabled && !captureKeyboard { releaseKeyboard() }
            updateKeyboardFocus()
        }
    }

    override var canBecomeFirstResponder: Bool { keyboardEnabled }

    @objc private func updateKeyboardFocus() {
        // Changing the first responder inside updateUIView makes SwiftUI read
        // the layout it is still computing when the first video frame arrives.
        DispatchQueue.main.async { [weak self] in
            guard let self, let window = self.window else { return }
            if self.keyboardEnabled && window.isKeyWindow {
                if !self.isFirstResponder { self.becomeFirstResponder() }
            } else if self.isFirstResponder {
                _ = self.resignFirstResponder()
            }
        }
    }

    override func resignFirstResponder() -> Bool {
        let resigned = super.resignFirstResponder()
        if resigned { keyboard.releaseAll() }
        return resigned
    }

    @objc private func resetHardwareInput() {
        cancelHeldDrag()
        cancelPencil()
        releaseKeyboard()
        releasePointer()
    }

    @objc private func releaseKeyboard() {
        keyboard.releaseAll()
    }

    @objc private func releasePointer() {
        lastTap = nil
        mouseInput?.setHardwareButtons(0)
        hardwareDragActive = false
        resetPointerLocations()
    }

    private func resetPointerLocations() {
        lastHardwareLocation = nil
        wheelLocation = nil
        gesturesInsideVideo.removeAll()
    }

    override func willMove(toWindow newWindow: UIWindow?) {
        if let window {
            NotificationCenter.default.removeObserver(self, name: UIWindow.didBecomeKeyNotification, object: window)
            NotificationCenter.default.removeObserver(self, name: UIWindow.didResignKeyNotification, object: window)
            resetHardwareInput()
            fingerOrigins.removeAll()
            cancelContacts()
        }
        super.willMove(toWindow: newWindow)
    }

    override func didMoveToWindow() {
        super.didMoveToWindow()
        guard let window else { return }
        NotificationCenter.default.addObserver(self, selector: #selector(updateKeyboardFocus),
                                               name: UIWindow.didBecomeKeyNotification, object: window)
        NotificationCenter.default.addObserver(self, selector: #selector(resetHardwareInput),
                                               name: UIWindow.didResignKeyNotification, object: window)
        updateKeyboardFocus()
    }

    private func unhandledPresses(_ presses: Set<UIPress>, down: Bool) -> Set<UIPress> {
        guard keyboardEnabled, isFirstResponder, window?.isKeyWindow == true else { return presses }
        return keyboard.unhandledPresses(presses, down: down)
    }

    override func pressesBegan(_ presses: Set<UIPress>, with event: UIPressesEvent?) {
        let remaining = unhandledPresses(presses, down: true)
        if !remaining.isEmpty { super.pressesBegan(remaining, with: event) }
    }

    override func pressesEnded(_ presses: Set<UIPress>, with event: UIPressesEvent?) {
        let remaining = unhandledPresses(presses, down: false)
        if !remaining.isEmpty { super.pressesEnded(remaining, with: event) }
    }

    override func pressesCancelled(_ presses: Set<UIPress>, with event: UIPressesEvent?) {
        let remaining = unhandledPresses(presses, down: false)
        if !remaining.isEmpty { super.pressesCancelled(remaining, with: event) }
    }

    func pencilInteractionDidTap(_ interaction: UIPencilInteraction) {
        handlePencilDoubleTap()
    }

    @available(iOS 17.5, *)
    func pencilInteraction(_ interaction: UIPencilInteraction, didReceiveTap tap: UIPencilInteraction.Tap) {
        handlePencilDoubleTap()
    }

    private func handlePencilDoubleTap() {
        guard nativePen, hardwareEnabled, !viewOnly, window?.isKeyWindow == true,
              UIPencilInteraction.preferredTapAction != .ignore else { return }
        onPencilDoubleTap?()
    }

    private func cancelPencil() {
        guard pencilTouch != nil else { return }
        pencilTouch = nil
        if nativePen { sendTouch?([]) }
        else { mouseInput?.setGestureLeft(false) }
    }

    private func pencilSample(_ sample: UITouch, phase: Int) {
        guard let (x, y) = normalized(sample.preciseLocation(in: self), clampingToVideo: true) else {
            cancelPencil()
            return
        }
        if nativePen {
            let pressure = phase == 2 ? 0 : (sample.maximumPossibleForce > 0
                ? min(1, max(0, sample.force / sample.maximumPossibleForce)) : 0.5)
            let axis = sample.azimuthUnitVector(in: self)
            let radius = cos(sample.altitudeAngle), height = sin(sample.altitudeAngle)
            let tiltX = Int((atan2(axis.dx * radius, height) * 180 / .pi).rounded())
            let tiltY = Int((atan2(axis.dy * radius, height) * 180 / .pi).rounded())
            sendTouch?([[0, NSNumber(value: phase), NSNumber(value: x), NSNumber(value: y),
                         NSNumber(value: Double(pressure)), NSNumber(value: tiltX), NSNumber(value: tiltY), 0]])
        } else {
            sendHardwareMove((x, y))
            if phase != 1 { mouseInput?.setGestureLeft(phase == 0) }
        }
    }

    private func handlePencil(_ touch: UITouch, event: UIEvent?, phase: Int) {
        if phase == 0 {
            guard hardwareEnabled, !viewOnly, window?.isKeyWindow == true,
                  pencilTouch == nil, let (x, y) = normalized(touch.preciseLocation(in: self)) else { return }
            // Cancel gestures that may have started with a resting hand.
            fingerOrigins.removeAll()
            cancelHeldDrag()
            cancelContacts()
            for recognizer in gestureRecognizers ?? [] where recognizer.delegate === self && recognizer.isEnabled {
                recognizer.isEnabled = false
                recognizer.isEnabled = true
            }
            mouseInput?.setGestureLeft(false)
            lastTap = nil
            mouseInput?.lastPrimaryInput = CGPoint(x: CGFloat(x), y: CGFloat(y))
            pencilTouch = touch
        }
        guard pencilTouch === touch else { return }
        if phase == 3 { cancelPencil(); return }
        if phase == 1, let samples = event?.coalescedTouches(for: touch), !samples.isEmpty {
            for sample in samples where pencilTouch != nil { pencilSample(sample, phase: phase) }
        } else {
            pencilSample(touch, phase: phase)
        }
        if phase == 2 { pencilTouch = nil }
    }

    private func handleTouches(_ touches: Set<UITouch>, event: UIEvent?, phase: Int) {
        if let pencil = touches.first(where: { $0.type == .pencil }) {
            handlePencil(pencil, event: event, phase: phase)
        }
        if !rejectingPalm {
            handleFingers(touches, event: event, phase: phase)
            forwardNativeTouches(touches, phase: phase)
        }
        guard pencilTouch == nil, hardwareEnabled, window?.isKeyWindow == true,
              let touch = touches.first(where: { $0.type == .indirectPointer }) else { return }
        let location = touch.location(in: self)
        if phase == 0 {
            guard normalized(location) != nil else { return }
            hardwareDragActive = true
            if keyboardEnabled { updateKeyboardFocus() }
        }
        guard hardwareDragActive else { return }
        if phase != 3 {
            updateHardwareLocation(location, moving: phase == 1)
            sendHardwareMove(normalized(location, clampingToVideo: true))
        } else {
            resetPointerLocations()
        }
        if phase >= 2 {
            mouseInput?.setHardwareButtons(0)
            hardwareDragActive = false
        } else {
            mouseInput?.setHardwareButtons(Int(event?.buttonMask.rawValue ?? 0))
        }
    }

    private func sendHardwareMove(_ point: (Float, Float)?) {
        guard let point else { return }
        if mouseInput?.showsHardwareCursor == false { mouseInput?.showsHardwareCursor = true }
        onMove?(point.0, point.1)
    }

    override func touchesBegan(_ touches: Set<UITouch>, with event: UIEvent?) { handleTouches(touches, event: event, phase: 0) }
    override func touchesMoved(_ touches: Set<UITouch>, with event: UIEvent?) { handleTouches(touches, event: event, phase: 1) }
    override func touchesEnded(_ touches: Set<UITouch>, with event: UIEvent?) { handleTouches(touches, event: event, phase: 2) }
    override func touchesCancelled(_ touches: Set<UITouch>, with event: UIEvent?) { handleTouches(touches, event: event, phase: 3) }

    var videoSize = CGSize.zero {
        didSet {
            if videoSize != oldValue { lastTap = nil }
            setNeedsLayout()
        }
    }
    var fixedPicture = false
    var virtualMousePan: CGSize?
    var mouseBarFollowsPointer = false
    var fixedHotspot: CGPoint?
    var fixedMousePointer: Bool { fixedHotspot != nil }
    var controlMode: MouseControlMode = .absolute {
        didSet {
            guard oldValue != controlMode else { return }
            lastTap = nil
            relativeCursorPoint = lastRemoteCursorPoint ?? (0.5, 0.5)
            resetPointerLocations()
            cancelHeldDrag()
        }
    }
    var onMove: ((Float, Float) -> Void)?
    var onLeftDown: ((Float, Float) -> Void)?
    var onLeftUp: ((Float, Float) -> Void)?
    var onRightClick: ((Float, Float) -> Void)?
    var onScroll: ((Float, Float, RemoteScrollDelta) -> Void)?
    var onViewportChanged: ((RemoteViewportState) -> Void)?

    private var fallbackCursorPoint: (Float, Float) = (0.5, 0.5)
    private var relativeCursorPoint: (Float, Float) {
        get { mouseInput.map { ($0.x, $0.y) } ?? fallbackCursorPoint }
        set {
            fallbackCursorPoint = newValue
            mouseInput?.position(x: newValue.0, y: newValue.1)
        }
    }
    private var lastRemoteCursorPoint: (Float, Float)?
    private var lastRemoteCursorRevision: UInt64?
    private var viewportScale: CGFloat = 1
    private var viewportOffset = CGSize.zero
    private var freelyPanned = false
    private var edgePanned = false
    private var needsViewportRestore = true
    private var lastPinchFocus: CGPoint?
    private var viewportPanActive = false
    private let maximumViewportScale: CGFloat = 10
    private let minimumVisibleHeightFraction: CGFloat = 0.2

    override init(frame: CGRect) {
        super.init(frame: frame)
        NotificationCenter.default.addObserver(self, selector: #selector(updateKeyboardFocus),
                                               name: .GCKeyboardDidConnect, object: nil)
        NotificationCenter.default.addObserver(self, selector: #selector(releaseKeyboard),
                                               name: .GCKeyboardDidDisconnect, object: nil)
        NotificationCenter.default.addObserver(self, selector: #selector(releasePointer),
                                               name: .GCMouseDidDisconnect, object: nil)
        backgroundColor = .clear
        isMultipleTouchEnabled = true
        isAccessibilityElement = true
        accessibilityLabel = NSLocalizedString("远程桌面", comment: "")
        accessibilityHint = NSLocalizedString("单指轻点左击，滑动移动光标，长按后拖动。双指轻点右击，滑动滚动，捏合缩放。放大后三指平移画面。", comment: "")
        keyboardLayoutGuide.followsUndockedKeyboard = true

        if UIDevice.current.userInterfaceIdiom == .pad {
            let pencil = UIPencilInteraction()
            pencil.delegate = self
            addInteraction(pencil)
        }

        let pinch = FingerPinchGestureRecognizer(target: self, action: #selector(handlePinch(_:)))
        pinch.allowedTouchTypes = [NSNumber(value: UITouch.TouchType.direct.rawValue)]
        pinch.delegate = self
        addGestureRecognizer(pinch)
        pinch.cancelsTouchesInView = false

        // Trackpads deliver their pinch through UIKit's indirect gesture path.
        let trackpadPinch = UIPinchGestureRecognizer(target: self, action: #selector(handlePinch(_:)))
        trackpadPinch.allowedTouchTypes = [UITouch.TouchType.indirect, .indirectPointer].map { NSNumber(value: $0.rawValue) }
        trackpadPinch.delegate = self
        addGestureRecognizer(trackpadPinch)

        let wheel = UIPanGestureRecognizer(target: self, action: #selector(handleWheel(_:)))
        wheel.minimumNumberOfTouches = 2
        wheel.maximumNumberOfTouches = 2
        wheel.allowedTouchTypes = pinch.allowedTouchTypes
        wheel.delegate = self
        wheel.cancelsTouchesInView = false
        wheel.require(toFail: pinch)
        addGestureRecognizer(wheel)

        let viewportPan = UIPanGestureRecognizer(target: self, action: #selector(handleViewportPan(_:)))
        viewportPan.minimumNumberOfTouches = 3
        viewportPan.maximumNumberOfTouches = 3
        viewportPan.allowedTouchTypes = pinch.allowedTouchTypes
        viewportPan.cancelsTouchesInView = false
        viewportPan.delegate = self
        addGestureRecognizer(viewportPan)

        for scrollType: UIScrollTypeMask in [.discrete, .continuous] {
            let wheel = UIPanGestureRecognizer(target: self, action: #selector(handlePhysicalWheel(_:)))
            wheel.allowedTouchTypes = []
            wheel.allowedScrollTypesMask = scrollType
            wheel.delegate = self
            addGestureRecognizer(wheel)
        }

        let pointerHover = UIHoverGestureRecognizer(target: self, action: #selector(handleHardwareHover(_:)))
        pointerHover.allowedTouchTypes = [NSNumber(value: UITouch.TouchType.indirectPointer.rawValue)]
        addGestureRecognizer(pointerHover)

        let pencilHover = UIHoverGestureRecognizer(target: self, action: #selector(handleHover(_:)))
        pencilHover.allowedTouchTypes = [NSNumber(value: UITouch.TouchType.pencil.rawValue)]
        addGestureRecognizer(pencilHover)
        pointerGestures = [pointerHover, pencilHover]
    }

    required init?(coder: NSCoder) {
        fatalError("init(coder:) has not been implemented")
    }

    override func layoutSubviews() {
        super.layoutSubviews()
        if pointerBounds != bounds {
            pointerBounds = bounds
            resetPointerLocations()
        }
        keyboardGeometry?.refreshCoveredFrames()
        if needsViewportRestore { restoreEdgePanAllowance() }
        mouseInput?.viewportSize = renderRect()?.size ?? .zero
        let constrained = constrainedViewportOffset(viewportOffset,
                                                     scale: viewportScale)
        guard constrained != viewportOffset else { return }
        viewportOffset = constrained
        publishViewport()
    }

    func setViewport(_ viewport: RemoteViewportState) {
        viewportScale = min(max(viewport.scale, 1), maximumViewportScale)
        viewportOffset = viewport.offset
        freelyPanned = viewport.freelyPanned
        if viewportScale == 1 && viewportOffset == .zero { edgePanned = false }
        if needsViewportRestore { restoreEdgePanAllowance() }
        setNeedsLayout()
        mouseInput?.viewportSize = renderRect()?.size ?? .zero
    }

    private func restoreEdgePanAllowance() {
        // SwiftUI can restore state before assigning the new surface's bounds.
        guard let baseRect = baseRenderRect() else { return }
        needsViewportRestore = false
        if abs(viewportOffset.height) > baseRect.height * (viewportScale - 1) / 2 ||
            abs(viewportOffset.width) > baseRect.width * (viewportScale - 1) / 2 {
            edgePanned = true
        }
    }

    func synchronizeRemoteCursor(_ position: CGPoint?, revision: UInt64) {
        // SwiftUI refreshes this view for video frames and shape-only feedback
        // too. Consume each position update once, even when it arrives during
        // local movement, so a later refresh cannot restore an old coordinate.
        guard revision != lastRemoteCursorRevision else { return }
        lastRemoteCursorRevision = revision
        guard let position else {
            lastRemoteCursorPoint = nil
            return
        }
        let point = (
            Float(min(max(position.x, 0), 1)),
            Float(min(max(position.y, 0), 1))
        )
        lastRemoteCursorPoint = point
        guard controlMode == .relative,
              mouseInput?.hasVirtualButton != true,
              !fingerControlsPointer, !hardwareDragActive,
              pencilTouch == nil else { return }
        relativeCursorPoint = point
    }

    func gestureRecognizer(_ gestureRecognizer: UIGestureRecognizer, shouldReceive event: UIEvent) -> Bool {
        if let pan = gestureRecognizer as? UIPanGestureRecognizer, !pan.allowedScrollTypesMask.isEmpty {
            return hardwareEnabled && event.type == .scroll
        }
        return true
    }

    func gestureRecognizer(_ gestureRecognizer: UIGestureRecognizer,
                           shouldReceive touch: UITouch) -> Bool {
        if touch.type == .pencil || pencilTouch != nil { return false }
        if touch.type == .indirectPointer { return gestureRecognizer is UIPinchGestureRecognizer }
        return !(touch.type == .direct && (nativeTouch || rejectingPalm))
    }

    func gestureRecognizer(_ gestureRecognizer: UIGestureRecognizer,
                           shouldRecognizeSimultaneouslyWith other: UIGestureRecognizer) -> Bool {
        // Allow the third finger to take over an already recognized two-finger gesture.
        [gestureRecognizer, other].contains { ($0 as? UIPanGestureRecognizer)?.minimumNumberOfTouches == 3 }
    }

    override func gestureRecognizerShouldBegin(_ recognizer: UIGestureRecognizer) -> Bool {
        if recognizer is FingerPinchGestureRecognizer || recognizer is UIPanGestureRecognizer &&
            (recognizer as? UIPanGestureRecognizer)?.allowedScrollTypesMask.isEmpty == true {
            guard !holdingLeft, !suppressFingers, mouseInput?.hasVirtualButton != true else { return false }
            rightTarget = nil
            lastTap = nil
        }
        return true
    }

    private func cancelHeldDrag() {
        holdTimer?.invalidate()
        holdTimer = nil
        if holdingLeft { mouseInput?.setGestureLeft(false) }
        holdingLeft = false
        rightTarget = nil
        suppressFingers = !fingerOrigins.isEmpty
        lastTap = nil
    }

    private func beginFingers(_ fingers: Set<UITouch>) {
        let fresh = fingerOrigins.isEmpty
        for finger in fingers { fingerOrigins[finger] = finger.location(in: self) }
        if fresh, let first = fingers.min(by: { $0.timestamp < $1.timestamp }) {
            suppressFingers = nativeTouch || (!hardwareEnabled && !viewOnly)
            multiFinger = false
            fingerMoved = false
            fingerStarted = first.timestamp
            fingerRevision = mouseInput?.revision ?? 0
            firstFingerLocation = first.location(in: self)
            lastFingerLocation = firstFingerLocation
            rightTarget = nil
            absoluteFingerInside = normalized(lastFingerLocation) != nil
        }
        if viewOnly || nativeTouch { return }
        if fingerOrigins.count == 1, !suppressFingers, mouseInput?.hasVirtualButton != true {
            let timer = Timer(fire: Date(timeIntervalSinceNow: 0.45), interval: 0, repeats: false) { [weak self] _ in self?.beginHold() }
            holdTimer = timer
            RunLoop.main.add(timer, forMode: .common)
        } else if fingerOrigins.count >= 2 {
            holdTimer?.invalidate()
            rightTarget = nil
            if holdingLeft { cancelHeldDrag() }
            let pair = Array(fingerOrigins.keys)
            if !suppressFingers, !multiFinger, !fingerMoved, pair.count == 2,
               mouseInput?.hasVirtualButton != true, fingerRevision == (mouseInput?.revision ?? 0),
               pair.allSatisfy({ $0.timestamp - fingerStarted <= 0.150 }),
               controlMode == .relative || fingerOrigins.values.allSatisfy({ normalized($0) != nil }) &&
                pair.allSatisfy({ normalized($0.location(in: self)) != nil }) {
                let a = pair[0].location(in: self), b = pair[1].location(in: self)
                rightTarget = CGPoint(x: (a.x + b.x) / 2, y: (a.y + b.y) / 2)
            }
            multiFinger = true
            lastTap = nil
        }
    }

    private func handleFingers(_ touches: Set<UITouch>, event: UIEvent?, phase: Int) {
        // A palm that landed during a stroke or just after it must stay ignored
        // until it lifts, even when a new finger starts after the grace period.
        let fingers = touches.filter { $0.type == .direct && (phase == 0 || fingerOrigins[$0] != nil) }
        guard !fingers.isEmpty else { return }
        if phase == 0 { beginFingers(fingers); return }
        defer {
            if phase >= 2 {
                for finger in fingers { fingerOrigins.removeValue(forKey: finger) }
                if fingerOrigins.isEmpty {
                    holdTimer?.invalidate()
                    holdTimer = nil
                    suppressFingers = false
                }
            }
        }
        if phase == 3 { cancelHeldDrag(); return }
        guard !viewOnly, !nativeTouch, !suppressFingers else { return }
        for finger in fingers {
            guard let start = fingerOrigins[finger] else { continue }
            let samples = phase == 1 ? event?.coalescedTouches(for: finger) ?? [finger] : [finger]
            for sample in samples {
                let point = sample.location(in: self)
                if multiFinger && controlMode == .absolute && normalized(point) == nil { rightTarget = nil }
                if hypot(point.x - start.x, point.y - start.y) > 10 {
                    fingerMoved = true
                    rightTarget = nil
                    lastTap = nil
                    holdTimer?.invalidate()
                }
                if !multiFinger, (fingerMoved || holdingLeft || mouseInput?.hasVirtualButton == true),
                   point != lastFingerLocation {
                    moveFinger(to: point)
                }
            }
        }
        guard phase == 2, fingerOrigins.count == fingers.count else { return }
        if holdingLeft {
            mouseInput?.setGestureLeft(false)
            holdingLeft = false
        } else if fingerRevision == (mouseInput?.revision ?? 0), mouseInput?.hasVirtualButton != true {
            if multiFinger {
                if let target = rightTarget, fingers.allSatisfy({ $0.timestamp - fingerStarted <= 0.250 }),
                   let (x,y) = pointerPoint(for: target) { onMove?(x,y); onRightClick?(x,y) }
            } else if !fingerMoved, let finger = fingers.first, let origin = fingerOrigins[finger],
                      let (x,y) = pointerPoint(for: origin, directTap: true) {
                onMove?(x,y)
                onLeftDown?(x,y)
                onLeftUp?(x,y)
            }
        }
    }

    private func beginHold() {
        guard !viewOnly, !nativeTouch, !suppressFingers, !multiFinger, !fingerMoved,
              fingerRevision == (mouseInput?.revision ?? 0), mouseInput?.hasVirtualButton != true,
              let origin = fingerOrigins.values.first, let (x,y) = pointerPoint(for: origin) else { return }
        lastTap = nil
        holdingLeft = true
        onMove?(x,y)
        onLeftDown?(x,y)
    }

    private func moveFinger(to location: CGPoint) {
        let next: (Float, Float)?
        if controlMode == .relative || mouseInput?.hasVirtualButton == true {
            next = updateRelativeCursor(by: CGPoint(x: location.x - lastFingerLocation.x,
                                                    y: location.y - lastFingerLocation.y))
        } else {
            guard absoluteFingerInside else { return }
            panForAbsolutePointer(at: location)
            next = pointerPoint(for: location, clampingToVideo: true)
        }
        lastFingerLocation = location
        if let (x,y) = next { onMove?(x,y) }
    }

    @objc private func handlePinch(_ recognizer: UIGestureRecognizer) {
        defer { finishKeyboardGestureIfNeeded() }
        guard mouseInput?.hasVirtualButton != true else { lastPinchFocus = nil; return }
        let tip = virtualTipOnSurface
        let focus = recognizer.location(in: self)
        switch recognizer.state {
        case .began:
            // The full touch surface accepts pinches, including letterboxing.
            guard bounds.contains(focus), renderRect() != nil else { lastPinchFocus = nil; return }
            lastPinchFocus = (recognizer as? FingerPinchGestureRecognizer)?.initialMidpoint ?? focus
            fallthrough
        case .changed:
            guard let previousFocus = lastPinchFocus, let baseRect = baseRenderRect() else { return }
            lastPinchFocus = focus
            let factor: CGFloat
            if let pinch = recognizer as? FingerPinchGestureRecognizer {
                factor = pinch.takeScaleFactor()
            } else if let pinch = recognizer as? UIPinchGestureRecognizer {
                factor = pinch.scale
                pinch.scale = 1
            } else { return }
            beginKeyboardGesture(.zoom)
            let oldScale = viewportScale
            let newScale = min(max(oldScale * factor, 1),
                               maximumViewportScale)
            if newScale == 1 {
                guard oldScale > 1 || factor < 1 else { return }
                viewportScale = 1
                viewportOffset = .zero
                freelyPanned = false
                edgePanned = false
                publishViewport(keepingTip: tip)
                return
            }
            guard newScale != oldScale || previousFocus != focus else { return }

            let center = CGPoint(x: baseRect.midX, y: baseRect.midY - keyboardLift)
            let mousePan = virtualMousePan ?? .zero
            let ratio = newScale / oldScale
            let proposedOffset = CGSize(
                width: focus.x - center.x -
                    (previousFocus.x - center.x - viewportOffset.width - mousePan.width) * ratio,
                height: focus.y - center.y -
                    (previousFocus.y - center.y - viewportOffset.height - mousePan.height) * ratio
            )
            if tip != nil { virtualMousePan = .zero }
            viewportScale = newScale
            viewportOffset = constrainedViewportOffset(proposedOffset,
                                                       scale: newScale)
            publishViewport(keepingTip: tip)
        case .ended, .cancelled, .failed:
            lastPinchFocus = nil
            if viewportScale > 1 && viewportScale <= 1.001 {
                viewportScale = 1
                viewportOffset = .zero
                freelyPanned = false
                edgePanned = false
                publishViewport(keepingTip: tip)
            }
        default:
            break
        }
    }

    private func panAtFit(by dy: CGFloat, videoHeight: CGFloat) {
        let lift = min(max(keyboardLift - dy, 0), fittedKeyboardPanLimit)
        guard lift != keyboardLift, videoHeight > 0 else { return }
        keyboardLift = lift
        // Track the chosen video row as the IME changes height or the device rotates.
        let hiddenFraction = (fittedKeyboardPanLimit - lift) / videoHeight
        keyboardViewportChanged?(.panAtFit(hiddenVideoFraction: hiddenFraction))
    }

    @objc private func handleViewportPan(_ recognizer: UIPanGestureRecognizer) {
        defer { finishKeyboardGestureIfNeeded() }
        guard mouseInput?.hasVirtualButton != true,
              viewportScale > 1.001 || fittedKeyboardPanLimit > 0,
              recognizer.state == .began || recognizer.state == .changed else {
            viewportPanActive = false
            return
        }
        if !viewportPanActive {
            // The only exposed part of the surface can be a letterbox margin.
            viewportPanActive = fittedKeyboardPanLimit > 0 ||
                renderRect()?.contains(recognizer.location(in: self)) == true
        }
        let translation = recognizer.translation(in: self)
        recognizer.setTranslation(.zero, in: self)
        guard viewportPanActive, translation != .zero else { return }
        if fittedKeyboardPanLimit > 0 {
            if let video = baseRenderRect() { panAtFit(by: translation.y, videoHeight: video.height) }
            return
        }
        let tip = virtualTipOnSurface
        beginKeyboardGesture(.pan)
        let proposedOffset = CGSize(width: viewportOffset.width + translation.x,
                                    height: viewportOffset.height + translation.y)
        viewportOffset = constrainedViewportOffset(proposedOffset, scale: viewportScale)
        publishViewport(keepingTip: tip)
    }

    @objc private func handleWheel(_ recognizer: UIPanGestureRecognizer) {
        if viewOnly {
            handleViewportPan(recognizer)
            return
        }
        guard !suppressFingers, recognizer.numberOfTouches == 2, mouseInput?.hasVirtualButton != true,
              recognizer.state == .began || recognizer.state == .changed,
              normalized(recognizer.location(in: self)) != nil else { return }
        let point: (Float, Float)
        if virtualMousePan != nil, let tip = mouseInput?.virtualPointer {
            point = (Float(tip.x), Float(tip.y))
        } else if controlMode == .absolute, let target = normalized(firstFingerLocation, clampingToVideo: true) {
            point = target
        } else {
            point = relativeCursorPoint
        }
        let translation = recognizer.translation(in: self)
        let vertical = abs(translation.y) >= abs(translation.x)
        let steps = Int((vertical ? translation.y : -translation.x) / 16)
        guard steps != 0 else { return }
        onScroll?(point.0, point.1, RemoteScrollDelta(vertical: vertical, amount: steps, precise: false))
        recognizer.setTranslation(vertical ? CGPoint(x: 0, y: translation.y - CGFloat(steps) * 16) :
            CGPoint(x: translation.x + CGFloat(steps) * 16, y: 0), in: self)
    }

    @objc private func handlePhysicalWheel(_ recognizer: UIPanGestureRecognizer) {
        guard hardwareEnabled, window?.isKeyWindow == true else { return }
        // Windows also moves the pointer to the coordinates in each wheel packet.
        // Only real pointer motion may retarget a scroll after its first sample.
        switch recognizer.state {
        case .began:
            wheelLocation = lastHardwareLocation ?? recognizer.location(in: self)
        case .changed, .ended:
            break
        default:
            wheelLocation = nil
            return
        }
        defer { if recognizer.state == .ended { wheelLocation = nil } }
        guard let location = wheelLocation, bounds.contains(location),
              let point = normalized(location) else {
            // Discard scrolling in the letterbox before the pointer re-enters.
            recognizer.setTranslation(.zero, in: self)
            return
        }
        let translation = recognizer.translation(in: self)
        let discrete = recognizer.allowedScrollTypesMask == .discrete
        let precise = supportsPreciseWheel && recognizer.allowedScrollTypesMask == .continuous
        // Match macOS trackpad scaling. One notch is 60 points or 120 wire units.
        let pointsPerUnit: CGFloat = precise ? 60.0 / 120.0 : 12
        func ticks(_ distance: CGFloat) -> Int {
            let whole = Int(distance / pointsPerUnit)
            if discrete && whole == 0 && distance != 0 { return distance > 0 ? 1 : -1 }
            return whole
        }
        let dx = ticks(-translation.x), dy = ticks(translation.y)
        if dx != 0 {
            onScroll?(point.0, point.1, RemoteScrollDelta(vertical: false, amount: dx, precise: precise))
        }
        if dy != 0 {
            onScroll?(point.0, point.1, RemoteScrollDelta(vertical: true, amount: dy, precise: precise))
        }
        let remainder = CGPoint(x: translation.x + CGFloat(dx) * pointsPerUnit,
                                y: translation.y - CGFloat(dy) * pointsPerUnit)
        recognizer.setTranslation(discrete ? .zero : remainder, in: self)
    }

    @objc private func handleHardwareHover(_ recognizer: UIHoverGestureRecognizer) {
        guard hardwareEnabled, window?.isKeyWindow == true, !hardwareDragActive else { return }
        sendHardwareMove(normalizedMotion(recognizer))
    }

    @objc private func handleHover(_ recognizer: UIHoverGestureRecognizer) {
        guard hardwareEnabled, window?.isKeyWindow == true, pencilTouch == nil, !hardwareDragActive,
              recognizer.state == .began || recognizer.state == .changed else { return }
        sendHardwareMove(normalized(recognizer.location(in: self)))
    }

    private func pointerPoint(for location: CGPoint, clampingToVideo: Bool = false, directTap: Bool = false) -> (Float, Float)? {
        if mouseInput?.showsHardwareCursor == true { mouseInput?.showsHardwareCursor = false }
        if controlMode == .relative {
            guard canStartRelativePointerGesture(at: location) else { return nil }
            if virtualMousePan != nil, let point = mouseInput?.virtualPointer {
                return (Float(point.x), Float(point.y))
            }
            return relativeCursorPoint
        }
        guard var point = normalized(location, clampingToVideo: clampingToVideo) else { return nil }
        if directTap, let rect = renderRect() {
            let now = ProcessInfo.processInfo.systemUptime
            let revision = mouseInput?.revision ?? 0
            // Use the current video rectangle so zoom and keyboard offsets preserve the hit target.
            if let lastTap, lastTap.revision == revision, now - lastTap.time <= 0.3,
               hypot(CGFloat(point.0 - lastTap.point.0) * rect.width,
                     CGFloat(point.1 - lastTap.point.1) * rect.height) <= 12 {
                point = lastTap.point
            }
            lastTap = (point, now, revision)
        }
        if virtualMousePan != nil {
            mouseInput?.virtualPointer = CGPoint(x: CGFloat(point.0), y: CGFloat(point.1))
        }
        return point
    }

    private func canStartRelativePointerGesture(at location: CGPoint) -> Bool {
        // The entire touch surface acts as a trackpad, including letterboxing.
        // A valid video rect is still required to scale pointer movement.
        bounds.contains(location) && renderRect() != nil
    }

    private func updateRelativeCursor(by translation: CGPoint) -> (Float, Float)? {
        guard let renderRect = renderRect(),
              renderRect.width > 0, renderRect.height > 0 else { return nil }
        if virtualMousePan != nil, let mouseInput {
            // In fixed mode the finger pans the desktop beneath the stationary tip.
            let direction: CGFloat = fixedMousePointer ? -1 : 1
            mouseInput.moveVirtualPointer(by: CGSize(width: translation.x * direction, height: translation.y * direction),
                                         sendMove: false)
            return (mouseInput.x, mouseInput.y)
        }
        guard translation.x.isFinite, translation.y.isFinite else { return nil }
        guard translation != .zero else { return relativeCursorPoint }
        let (x, y) = relativeCursorPoint
        let nextX = Float(min(max(CGFloat(x) + translation.x / renderRect.width, 0), 1))
        let nextY = Float(min(max(CGFloat(y) + translation.y / renderRect.height, 0), 1))
        panForRelativePointer(fromY: CGFloat(y), to: CGPoint(x: CGFloat(nextX), y: CGFloat(nextY)), video: renderRect)
        relativeCursorPoint = (nextX, nextY)
        return relativeCursorPoint
    }

    private var canPanForPointer: Bool {
        RemoteVideoGeometry.canPanForPointer(scale: viewportScale, fixedPicture: fixedPicture,
                                             fittedKeyboardPanLimit: fittedKeyboardPanLimit)
    }

    func panForVirtualPointer(from previous: CGPoint, to target: CGPoint) {
        // In Follow Pointer mode the bar already pans to keep its entire panel visible.
        guard keyboardGeometry != nil, !mouseBarFollowsPointer, !nativeTouch,
              previous != target, let video = renderRect() else { return }
        panForRelativePointer(fromY: previous.y, to: target, video: video)
    }

    private func panForRelativePointer(fromY: CGFloat, to target: CGPoint, video: CGRect) {
        guard canPanForPointer else { return }
        let x = video.minX + target.x * video.width
        let y = video.minY + target.y * video.height
        let dx = RemoteVideoGeometry.pointerPan(position: x, length: bounds.width)
        let upperPoint = CGPoint(x: x + dx, y: video.minY + min(fromY, target.y) * video.height)
        let height = keyboardGeometry?.visibleHeight(in: self, at: upperPoint) ?? bounds.height
        guard height > 0 else { return }
        let dy = RemoteVideoGeometry.pointerPan(position: y, length: height)
        panForPointer(dx: dx, dy: dy, video: video, visibleHeight: height, absolute: false)
    }

    private func updateHardwareLocation(_ location: CGPoint, moving: Bool) {
        if moving, let previous = lastHardwareLocation, previous != location {
            panForAbsolutePointer(at: location)
        }
        lastHardwareLocation = location
        if wheelLocation != nil { wheelLocation = location }
    }

    private func panForAbsolutePointer(at point: CGPoint) {
        guard !fixedMousePointer, canPanForPointer else { return }
        let height = keyboardGeometry?.visibleHeight(in: self, at: point) ?? bounds.height
        guard bounds.contains(point), point.y < height,
              let rect = renderRect(), rect.contains(point) else { return }
        let dx = RemoteVideoGeometry.pointerPan(position: point.x, length: bounds.width)
        let dy = RemoteVideoGeometry.pointerPan(position: point.y, length: height)
        panForPointer(dx: dx, dy: dy, video: rect, visibleHeight: height, absolute: true)
    }

    private func panForPointer(dx: CGFloat, dy: CGFloat, video: CGRect, visibleHeight: CGFloat, absolute: Bool) {
        var visible = bounds
        visible.size.height = visibleHeight
        if !absolute && visibleHeight < bounds.height {
            // A relative pointer can reach the last row. Keep the arrow above the
            // toolbar without pushing a desktop that fits past the top edge.
            visible.size.height -= min(RemoteVideoGeometry.pointerInset, visibleHeight / 2)
            if video.height <= visibleHeight { visible.size.height = max(visible.height, video.height) }
        }
        let delta = RemoteVideoGeometry.boundedPointerPan(CGSize(width: dx, height: dy), video: video, surface: visible)
        guard delta != .zero else { return }
        if fittedKeyboardPanLimit > 0 {
            // At 1× the lift is temporary. Closing the keyboard restores the original viewport.
            panAtFit(by: delta.height, videoHeight: video.height)
            return
        }
        // Absolute input keeps the tip on the surface. Relative input keeps its desktop target.
        let tip = absolute ? virtualTipOnSurface : nil
        let mousePan = virtualMousePan ?? .zero
        let current = CGSize(width: viewportOffset.width + mousePan.width,
                             height: viewportOffset.height + mousePan.height - keyboardLift)
        takeOverKeyboardViewport()
        if virtualMousePan != nil { virtualMousePan = .zero }
        if visibleHeight < bounds.height && delta.height != 0 { edgePanned = true }
        viewportOffset = CGSize(width: current.width + delta.width, height: current.height + delta.height)
        publishViewport(keepingTip: tip)
    }

    private func normalizedMotion(_ gesture: UIGestureRecognizer) -> (Float, Float)? {
        let id = ObjectIdentifier(gesture)
        let wasInside = gesturesInsideVideo.remove(id) != nil
        let location = gesture.location(in: self)
        switch gesture.state {
        case .began, .changed:
            if gesture is UIHoverGestureRecognizer {
                updateHardwareLocation(location, moving: gesture.state == .changed)
            } else {
                panForAbsolutePointer(at: location)
            }
        case .ended:
            resetPointerLocations()
            guard wasInside else { return nil }
        default:
            resetPointerLocations()
            return nil
        }
        guard let rect = renderRect() else { return nil }
        let onVideo = location.x >= rect.minX && location.x <= rect.maxX &&
                      location.y >= rect.minY && location.y <= rect.maxY
        if gesture.state != .ended, onVideo {
            gesturesInsideVideo.insert(id)
        }
        // A sample can jump straight from video to letterbox. Send that exit
        // once, then ignore movement in the bars until the pointer re-enters.
        guard onVideo || (wasInside && gesture.state != .began) else { return nil }
        return RemoteVideoGeometry.normalizedPointer(location, in: rect)
    }

    private func normalized(_ point: CGPoint, clampingToVideo: Bool = false) -> (Float, Float)? {
        guard let rect = renderRect(), clampingToVideo || rect.contains(point) else { return nil }
        return RemoteVideoGeometry.normalizedPointer(point, in: rect)
    }

    private func renderRect() -> CGRect? {
        RemoteVideoGeometry.transformedRect(
            containerSize: bounds.size,
            videoSize: videoSize,
            scale: viewportScale,
            offset: CGSize(width: viewportOffset.width + (virtualMousePan?.width ?? 0),
                           height: viewportOffset.height + (virtualMousePan?.height ?? 0) - keyboardLift)
        )
    }

    private func takeOverKeyboardViewport() {
        guard let keyboardViewportChanged else { return }
        keyboardViewportChanged(.keepViewport)
        if keyboardLift > 0 {
            viewportOffset.height -= keyboardLift
            keyboardLift = 0
            edgePanned = true
            publishViewport()
        }
    }

    private func beginKeyboardGesture(_ gesture: ViewportGesture) {
        guard let keyboardViewportChanged else { return }
        if keyboardGesture == nil { keyboardViewportChanged(.holdLift(keyboardLift)) }
        keyboardGesture = gesture
    }

    private func finishKeyboardGestureIfNeeded() {
        guard lastPinchFocus == nil, !viewportPanActive, let gesture = keyboardGesture else { return }
        keyboardGesture = nil
        if gesture == .zoom {
            keyboardViewportChanged?(.followInput(mouseInput?.lastPrimaryInput))
        } else {
            takeOverKeyboardViewport()
        }
    }

    private func baseRenderRect() -> CGRect? {
        RemoteVideoGeometry.aspectFitRect(containerSize: bounds.size,
                                          videoSize: videoSize)
    }

    private func constrainedViewportOffset(_ offset: CGSize,
                                           scale: CGFloat) -> CGSize {
        guard let baseRect = baseRenderRect() else { return offset }
        let maximumX = max(0, baseRect.width * (scale - 1) / 2)
        var minimumY = -max(0, baseRect.height * (scale - 1) / 2)
        var maximumY = -minimumY
        if freelyPanned {
            // A user-positioned desktop can extend into the letterbox at any zoom.
            let limitX = (bounds.width + baseRect.width * scale) / 2 - 1
            let limitY = (bounds.height + baseRect.height * scale) / 2 - 1
            return CGSize(width: min(max(offset.width, -limitX), limitX),
                          height: min(max(offset.height, -limitY), limitY))
        }
        if edgePanned {
            // Reserve 20% of the unobscured height at any zoom; keep the entire
            // image visible when its height is below that minimum.
            let availableHeight = keyboardGeometry?.visibleHeight(in: self) ?? bounds.height
            let visibleHeight = min(baseRect.height * scale, availableHeight * minimumVisibleHeightFraction)
            let halfHeight = baseRect.height * scale / 2
            minimumY = visibleHeight - baseRect.midY - halfHeight
            maximumY = availableHeight - visibleHeight - baseRect.midY + halfHeight
        }
        return CGSize(
            width: min(max(offset.width, -maximumX), maximumX),
            height: min(max(offset.height, minimumY), maximumY)
        )
    }

    var fixedPointerTarget: CGPoint? {
        guard let fixedHotspot, let rect = renderRect() else { return nil }
        return CGPoint(x: (fixedHotspot.x - rect.minX) / rect.width,
                       y: (fixedHotspot.y - rect.minY) / rect.height).clamped(to: RemoteMouseInput.desktopBounds)
    }

    func panFromFixedPointer(_ delta: CGSize) {
        guard let tip = fixedHotspot, let rect = renderRect() else { return }
        let dx = min(max(-delta.width, min(0, tip.x - rect.maxX)), max(0, tip.x - rect.minX))
        let dy = min(max(-delta.height, min(0, tip.y - rect.maxY)), max(0, tip.y - rect.minY))
        guard dx != 0 || dy != 0 else { return }
        freelyPanned = true
        viewportOffset = constrainedViewportOffset(CGSize(width: viewportOffset.width + dx,
                                                         height: viewportOffset.height + dy), scale: viewportScale)
        publishViewport()
    }

    private var virtualTipOnSurface: CGPoint? {
        guard !fixedMousePointer, virtualMousePan != nil, let target = mouseInput?.virtualPointer, let rect = renderRect() else { return nil }
        return CGPoint(x: rect.minX + target.x * rect.width, y: rect.minY + target.y * rect.height)
    }

    private func publishViewport(keepingTip tip: CGPoint? = nil) {
        if let tip, let rect = RemoteVideoGeometry.transformedRect(containerSize: bounds.size, videoSize: videoSize,
                scale: viewportScale, offset: CGSize(width: viewportOffset.width, height: viewportOffset.height - keyboardLift)) {
            mouseInput?.virtualPointer = CGPoint(x: min(max((tip.x - rect.minX) / rect.width, 0), 1),
                                                 y: min(max((tip.y - rect.minY) / rect.height, 0), 1))
        }
        onViewportChanged?(RemoteViewportState(scale: viewportScale, offset: viewportOffset, freelyPanned: freelyPanned))
    }
}
