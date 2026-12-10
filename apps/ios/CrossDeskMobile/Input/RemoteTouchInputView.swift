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

    static func canPanForPointer(scale: CGFloat, fixedPicture: Bool) -> Bool {
        scale > 1.001 && !fixedPicture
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

    static func fittedKeyboardPanLimit(video: CGRect, coveredFrames: [CGRect]) -> CGFloat {
        let top = coveredFrames.filter {
            $0.maxY > video.minY && $0.maxX > video.minX && $0.minX < video.maxX
        }.map(\.minY).min()
        guard let top else { return 0 }
        return max(0, video.maxY - inputRowY(above: top))
    }

    static func keyboardLift(anchor: CGPoint, video: CGRect, surfaceSize: CGSize, coveredFrames: [CGRect]) -> CGFloat {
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

struct RemoteTouchInputView: UIViewRepresentable {
    let mouseInput: RemoteMouseInput
    let keyboardGeometry: RemoteKeyboardGeometry?
    let keyboardLift: CGFloat
    let fittedKeyboardPanLimit: CGFloat
    let keyboardViewportChanged: ((KeyboardViewport) -> Void)?
    let hardwareInputEnabled: Bool
    let captureKeyboard: Bool
    let sendKey: (UInt, Bool) -> Void
    let keyboardInputContext: RemoteKeyboardInputContext
    let videoSize: CGSize
    let viewOnly: Bool
    let nativeTouch: Bool
    let nativePen: Bool
    let sendTouch: ([[NSNumber]]) -> Void
    let fixedPicture: Bool
    let virtualMousePan: CGSize?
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
    let scroll: (Float, Float, Int, Int) -> Void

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
        keyboardInputContext.physicalKeyboard = view.keyboard
        view.configureHardwareInput(enabled: hardwareInputEnabled, captureKeyboard: captureKeyboard)
        view.videoSize = videoSize
        view.viewOnly = viewOnly
        view.nativeTouch = nativeTouch
        view.nativePen = nativePen
        view.sendTouch = sendTouch
        view.fixedPicture = fixedPicture
        view.virtualMousePan = virtualMousePan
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
                if state == .possible { state = .failed }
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

final class RemoteTouchSurface: UIView, UIGestureRecognizerDelegate {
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
    private var pencilTouch: UITouch?
    var nativePen = false {
        willSet { if newValue != nativePen { cancelPencil() } }
    }
    private var contactIDs: [ObjectIdentifier: Int] = [:]
    private var pointerGestures: [UIGestureRecognizer] = []
    private var directFingerTap = false
    private var lastTap: (point: (Float, Float), time: TimeInterval, revision: UInt64)?
    var viewOnly = false {
        didSet {
            guard oldValue != viewOnly else { return }
            lastTap = nil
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
    private var keyboardEnabled = false
    private var hardwareDragActive = false
    private var lastHardwareLocation: CGPoint?
    private var gesturesInsideVideo: Set<ObjectIdentifier> = []

    func configureHardwareInput(enabled: Bool, captureKeyboard: Bool) {
        if hardwareEnabled && !enabled { resetHardwareInput() }
        hardwareEnabled = enabled
        let needsKeyboard = enabled && captureKeyboard
        if keyboardEnabled != needsKeyboard {
            keyboardEnabled = needsKeyboard
            updateKeyboardFocus()
        }
    }

    override var canBecomeFirstResponder: Bool { keyboardEnabled }

    @objc private func updateKeyboardFocus() {
        if keyboardEnabled && window?.isKeyWindow == true {
            // The surface forwards physical keys to the host IME. Only the
            // explicitly opened system keyboard panel needs a text responder.
            if !isFirstResponder { becomeFirstResponder() }
        } else if isFirstResponder {
            _ = resignFirstResponder()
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
        lastHardwareLocation = nil
        gesturesInsideVideo.removeAll()
    }

    override func willMove(toWindow newWindow: UIWindow?) {
        if let window {
            NotificationCenter.default.removeObserver(self, name: UIWindow.didBecomeKeyNotification, object: window)
            NotificationCenter.default.removeObserver(self, name: UIWindow.didResignKeyNotification, object: window)
            resetHardwareInput()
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
        var remaining = presses
        // UIKit can deliver a chord in one set. Send modifiers first on press and last on release.
        for modifier in [down, !down] {
            for press in presses {
                guard let usage = press.key?.keyCode,
                      (0xE0...0xE7).contains(usage.rawValue) == modifier else { continue }
                if keyboard.update(usage, down: down) { remaining.remove(press) }
            }
        }
        return remaining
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
            return
        }
        guard pencilTouch == nil else { return }
        forwardNativeTouches(touches, phase: phase)
        guard hardwareEnabled, window?.isKeyWindow == true,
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

    private var gestureRevisions: [ObjectIdentifier: UInt64] = [:]
    var videoSize = CGSize.zero {
        didSet {
            if videoSize != oldValue { lastTap = nil }
            setNeedsLayout()
        }
    }
    var fixedPicture = false
    var virtualMousePan: CGSize?
    var fixedHotspot: CGPoint?
    var fixedMousePointer: Bool { fixedHotspot != nil }
    var controlMode: MouseControlMode = .absolute {
        didSet {
            guard oldValue != controlMode else { return }
            lastTap = nil
            relativeCursorPoint = lastRemoteCursorPoint ?? (0.5, 0.5)
            relativePanActive = false
            gesturesInsideVideo.removeAll()
            cancelHeldDrag()
        }
    }
    var onMove: ((Float, Float) -> Void)?
    var onLeftDown: ((Float, Float) -> Void)?
    var onLeftUp: ((Float, Float) -> Void)?
    var onRightClick: ((Float, Float) -> Void)?
    var onScroll: ((Float, Float, Int, Int) -> Void)?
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
    private var relativePanActive = false
    private var heldDragPoint: (Float, Float)?
    private var heldDragLastLocation: CGPoint?
    private var pendingAbsoluteHold: CGPoint?
    private var viewportScale: CGFloat = 1
    private var viewportOffset = CGSize.zero
    private var freelyPanned = false
    private var edgePanned = false
    private var needsViewportRestore = true
    private var lastPinchFocus: CGPoint?
    private var viewportPanActive = false
    private let relativePointerSpeed: CGFloat = 1.35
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
        keyboardLayoutGuide.followsUndockedKeyboard = true

        let tap = UITapGestureRecognizer(target: self, action: #selector(handleTap(_:)))
        tap.delegate = self
        tap.numberOfTouchesRequired = 1
        addGestureRecognizer(tap)

        let rightTap = UITapGestureRecognizer(target: self, action: #selector(handleRightTap(_:)))
        rightTap.delegate = self
        rightTap.numberOfTouchesRequired = 2
        tap.require(toFail: rightTap)
        addGestureRecognizer(rightTap)

        let drag = UIPanGestureRecognizer(target: self, action: #selector(handleDrag(_:)))
        drag.minimumNumberOfTouches = 1
        drag.maximumNumberOfTouches = 1
        drag.delegate = self
        addGestureRecognizer(drag)

        let heldDrag = UILongPressGestureRecognizer(
            target: self,
            action: #selector(handleHeldDrag(_:))
        )
        heldDrag.minimumPressDuration = 0.35
        heldDrag.allowableMovement = 14
        heldDrag.numberOfTouchesRequired = 1
        heldDrag.delegate = self
        addGestureRecognizer(heldDrag)

        let pinch = FingerPinchGestureRecognizer(target: self, action: #selector(handlePinch(_:)))
        pinch.allowedTouchTypes = [NSNumber(value: UITouch.TouchType.direct.rawValue)]
        pinch.delegate = self
        addGestureRecognizer(pinch)
        rightTap.require(toFail: pinch)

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
        wheel.require(toFail: pinch)
        addGestureRecognizer(wheel)

        let viewportPan = UIPanGestureRecognizer(target: self, action: #selector(handleViewportPan(_:)))
        viewportPan.minimumNumberOfTouches = 3
        viewportPan.maximumNumberOfTouches = 3
        viewportPan.allowedTouchTypes = pinch.allowedTouchTypes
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
        pointerGestures = [tap, rightTap, drag, heldDrag, pointerHover, pencilHover]
    }

    required init?(coder: NSCoder) {
        fatalError("init(coder:) has not been implemented")
    }

    override func layoutSubviews() {
        super.layoutSubviews()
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
              !relativePanActive,
              heldDragPoint == nil, !hardwareDragActive,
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
        if let tap = gestureRecognizer as? UITapGestureRecognizer, tap.numberOfTouchesRequired == 1 {
            directFingerTap = touch.type == .direct
            if !directFingerTap || touch.tapCount < 2 { lastTap = nil }
        }
        if touch.type == .indirectPointer { return gestureRecognizer is UIPinchGestureRecognizer }
        if nativeTouch && touch.type == .direct { return false }
        if gestureRecognizer is UITapGestureRecognizer || gestureRecognizer is UILongPressGestureRecognizer {
            guard mouseInput?.hasVirtualButton != true else { return false }
            gestureRevisions[ObjectIdentifier(gestureRecognizer)] = mouseInput?.revision ?? 0
        }
        return true
    }

    private func allowsPointerGesture(_ recognizer: UIGestureRecognizer) -> Bool {
        mouseInput?.hasVirtualButton != true &&
            gestureRevisions[ObjectIdentifier(recognizer)] == (mouseInput?.revision ?? 0)
    }

    func gestureRecognizer(_ gestureRecognizer: UIGestureRecognizer,
                           shouldRequireFailureOf other: UIGestureRecognizer) -> Bool {
        // Let a slightly unsteady absolute hold settle before starting a one-finger pan.
        controlMode == .absolute && mouseInput?.hasVirtualButton != true &&
            (gestureRecognizer as? UIPanGestureRecognizer)?.maximumNumberOfTouches == 1 &&
            other is UILongPressGestureRecognizer && other.view === self
    }

    override func gestureRecognizerShouldBegin(_ gestureRecognizer: UIGestureRecognizer) -> Bool {
        if (gestureRecognizer as? UITapGestureRecognizer)?.numberOfTouchesRequired != 1 { lastTap = nil }
        if gestureRecognizer is UITapGestureRecognizer || gestureRecognizer is UILongPressGestureRecognizer {
            // Decline recognition before a stale long press can cancel the pan
            // used by the other finger to move a held virtual mouse button.
            return allowsPointerGesture(gestureRecognizer)
        }
        if gestureRecognizer is FingerPinchGestureRecognizer || gestureRecognizer is UIPinchGestureRecognizer {
            return mouseInput?.hasVirtualButton != true
        }
        return true
    }

    @objc private func handleTap(_ recognizer: UITapGestureRecognizer) {
        guard allowsPointerGesture(recognizer) else { return }
        let location = recognizer.location(in: self)
        guard recognizer.state == .ended,
              let point = pointerPoint(for: location, directTap: directFingerTap) else {
            lastTap = nil
            return
        }
#if DEBUG
        NSLog("CrossDesk tap location=%@ normalized=(%.5f, %.5f) " +
              "render=%@ scale=%.4f offset=%@ mode=%@",
              String(describing: location), point.0, point.1,
              renderRect().map { String(describing: $0) } ?? "nil",
              viewportScale, String(describing: viewportOffset),
              controlMode == .relative ? "relative" : "absolute")
#endif
        onMove?(point.0, point.1)
        onLeftDown?(point.0, point.1)
        onLeftUp?(point.0, point.1)
    }

    @objc private func handleRightTap(_ recognizer: UITapGestureRecognizer) {
        guard allowsPointerGesture(recognizer) else { return }
        guard recognizer.state == .ended,
              let point = pointerPoint(for: recognizer.location(in: self)) else { return }
        onMove?(point.0, point.1)
        onRightClick?(point.0, point.1)
    }

    @objc private func handleDrag(_ recognizer: UIPanGestureRecognizer) {
        if controlMode == .relative || (virtualMousePan != nil && mouseInput?.hasVirtualButton == true) {
            handleRelativeDrag(recognizer)
            return
        }

        guard let point = normalizedMotion(recognizer) else { return }
        if virtualMousePan != nil {
            mouseInput?.virtualPointer = CGPoint(x: CGFloat(point.0), y: CGFloat(point.1))
            mouseInput?.aimVirtualPointer()
        }
        onMove?(point.0, point.1)
    }

    private func cancelHeldDrag() {
        if heldDragPoint != nil && pendingAbsoluteHold == nil {
            mouseInput?.setGestureLeft(false)
        }
        pendingAbsoluteHold = nil
        heldDragPoint = nil
        heldDragLastLocation = nil
    }

    @objc private func handleHeldDrag(_ recognizer: UILongPressGestureRecognizer) {
        guard allowsPointerGesture(recognizer) else {
            // A virtual button took ownership while the surface gesture was in flight.
            cancelHeldDrag()
            return
        }
        if controlMode == .relative {
            handleRelativeHeldDrag(recognizer)
            return
        }

        let location = recognizer.location(in: self)
        switch recognizer.state {
        case .began:
            guard let point = pointerPoint(for: location) else { return }
            pendingAbsoluteHold = location
            heldDragPoint = point
            onMove?(point.0, point.1)
        case .changed, .ended:
            guard let lastPoint = heldDragPoint else { return }
            if let start = pendingAbsoluteHold {
                if hypot(location.x - start.x, location.y - start.y) <= recognizer.allowableMovement {
                    if recognizer.state == .ended {
                        pendingAbsoluteHold = nil
                        heldDragPoint = nil
                        onRightClick?(lastPoint.0, lastPoint.1)
                    }
                    return
                }
                pendingAbsoluteHold = nil
                onLeftDown?(lastPoint.0, lastPoint.1)
            }
            if recognizer.state == .changed { panForAbsolutePointer(at: location) }
            let point = pointerPoint(for: location, clampingToVideo: true) ?? lastPoint
            if recognizer.state == .ended {
                onLeftUp?(point.0, point.1)
                heldDragPoint = nil
            } else {
                heldDragPoint = point
                onMove?(point.0, point.1)
            }
        case .cancelled, .failed:
            cancelHeldDrag()
        default:
            break
        }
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
            let lift = min(max(keyboardLift - translation.y, 0), fittedKeyboardPanLimit)
            guard lift != keyboardLift, let video = baseRenderRect(), video.height > 0 else { return }
            keyboardLift = lift
            // Track the chosen video row as the IME changes height or the device rotates.
            let hiddenFraction = (fittedKeyboardPanLimit - lift) / video.height
            keyboardViewportChanged?(.panAtFit(hiddenVideoFraction: hiddenFraction))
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
        guard mouseInput?.hasVirtualButton != true,
              recognizer.state == .began || recognizer.state == .changed,
              let point = pointerPoint(for: recognizer.location(in: self)) else { return }
        let translation = recognizer.translation(in: self)
        let deltaX = Int(-translation.x / 12)
        let deltaY = Int(-translation.y / 12)
        if deltaX != 0 || deltaY != 0 {
            if abs(deltaY) >= abs(deltaX) {
                onScroll?(point.0, point.1, 0, deltaY.signum())
            } else {
                onScroll?(point.0, point.1, deltaX.signum(), 0)
            }
            recognizer.setTranslation(.zero, in: self)
        }
    }

    @objc private func handlePhysicalWheel(_ recognizer: UIPanGestureRecognizer) {
        guard hardwareEnabled, window?.isKeyWindow == true,
              recognizer.state == .began || recognizer.state == .changed || recognizer.state == .ended,
              let point = normalized(recognizer.location(in: self)) else { return }
        let translation = recognizer.translation(in: self)
        let discrete = recognizer.allowedScrollTypesMask == .discrete
        func ticks(_ distance: CGFloat) -> Int {
            let whole = Int(distance / 12)
            if discrete && whole == 0 && distance != 0 { return distance > 0 ? 1 : -1 }
            return whole
        }
        let dx = ticks(-translation.x), dy = ticks(translation.y)
        if dx != 0 { onScroll?(point.0, point.1, dx, 0) }
        if dy != 0 { onScroll?(point.0, point.1, 0, dy) }
        let remainder = CGPoint(x: translation.x + CGFloat(dx) * 12, y: translation.y - CGFloat(dy) * 12)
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

    private func handleRelativeDrag(_ recognizer: UIPanGestureRecognizer) {
        switch recognizer.state {
        case .began:
            let location = recognizer.location(in: self)
            relativePanActive = canStartRelativePointerGesture(at: location)
            recognizer.setTranslation(.zero, in: self)
            if relativePanActive {
                if virtualMousePan != nil { mouseInput?.aimVirtualPointer() }
                onMove?(relativeCursorPoint.0, relativeCursorPoint.1)
            }
        case .changed:
            guard relativePanActive else { return }
            let translation = recognizer.translation(in: self)
            recognizer.setTranslation(.zero, in: self)
            if let point = updateRelativeCursor(by: translation) {
                onMove?(point.0, point.1)
            }
        default:
            relativePanActive = false
        }
    }

    private func handleRelativeHeldDrag(_ recognizer: UILongPressGestureRecognizer) {
        let location = recognizer.location(in: self)
        switch recognizer.state {
        case .began:
            guard canStartRelativePointerGesture(at: location) else { return }
            heldDragLastLocation = location
            if virtualMousePan != nil { mouseInput?.aimVirtualPointer() }
            heldDragPoint = relativeCursorPoint
            onMove?(relativeCursorPoint.0, relativeCursorPoint.1)
            onLeftDown?(relativeCursorPoint.0, relativeCursorPoint.1)
        case .changed:
            guard let previous = heldDragLastLocation else { return }
            heldDragLastLocation = location
            if let point = updateRelativeCursor(
                by: CGPoint(x: location.x - previous.x,
                            y: location.y - previous.y)
            ) {
                heldDragPoint = point
                onMove?(point.0, point.1)
            }
        case .ended, .cancelled, .failed:
            if let point = heldDragPoint {
                onLeftUp?(point.0, point.1)
            }
            heldDragPoint = nil
            heldDragLastLocation = nil
        default:
            break
        }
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
            let speed: CGFloat = fixedMousePointer ? -1 : (controlMode == .relative ? relativePointerSpeed : 1)
            mouseInput.moveVirtualPointer(by: CGSize(width: translation.x * speed, height: translation.y * speed),
                                         sendMove: false)
            return (mouseInput.x, mouseInput.y)
        }
        let delta = CGPoint(x: translation.x * relativePointerSpeed,
                            y: translation.y * relativePointerSpeed)
        guard delta.x.isFinite, delta.y.isFinite else { return nil }
        guard delta != .zero else { return relativeCursorPoint }
        let (x, y) = relativeCursorPoint
        let nextX = Float(min(max(CGFloat(x) + delta.x / renderRect.width, 0), 1))
        let nextY = Float(min(max(CGFloat(y) + delta.y / renderRect.height, 0), 1))
        if RemoteVideoGeometry.canPanForPointer(scale: viewportScale, fixedPicture: fixedPicture) {
            let cursorY = renderRect.minY + CGFloat(y) * renderRect.height
            let cursorX = renderRect.minX + CGFloat(nextX) * renderRect.width
            let nextCursorY = renderRect.minY + CGFloat(nextY) * renderRect.height
            let panX = RemoteVideoGeometry.pointerPan(position: cursorX, length: bounds.width)
            let upperPoint = CGPoint(x: cursorX + panX, y: min(cursorY, nextCursorY))
            let visibleHeight = keyboardGeometry?.visibleHeight(in: self, at: upperPoint) ?? bounds.height
            let panY = visibleHeight > 0 ? RemoteVideoGeometry.pointerPan(position: nextCursorY, length: visibleHeight) : 0
            panForPointer(dx: panX, dy: panY, video: renderRect)
        }
        relativeCursorPoint = (nextX, nextY)
        return relativeCursorPoint
    }

    private func updateHardwareLocation(_ location: CGPoint, moving: Bool) {
        if moving, let previous = lastHardwareLocation, previous != location {
            panForAbsolutePointer(at: location)
        }
        lastHardwareLocation = location
    }

    private func panForAbsolutePointer(at point: CGPoint) {
        guard !fixedMousePointer, RemoteVideoGeometry.canPanForPointer(scale: viewportScale, fixedPicture: fixedPicture) else { return }
        let height = keyboardGeometry?.visibleHeight(in: self, at: point) ?? bounds.height
        guard bounds.contains(point), point.y < height,
              let rect = renderRect(), rect.contains(point) else { return }
        let dx = RemoteVideoGeometry.pointerPan(position: point.x, length: bounds.width)
        let dy = RemoteVideoGeometry.pointerPan(position: point.y, length: height)
        panForPointer(dx: dx, dy: dy, video: rect)
    }

    private func panForPointer(dx: CGFloat, dy: CGFloat, video: CGRect) {
        let delta = RemoteVideoGeometry.boundedPointerPan(CGSize(width: dx, height: dy), video: video, surface: bounds)
        guard delta != .zero else { return }
        // The virtual mouse can already have shifted the displayed image. Start at
        // that displayed position and keep its tip in place as the desktop moves.
        let tip = virtualTipOnSurface
        let mousePan = virtualMousePan ?? .zero
        let current = CGSize(width: viewportOffset.width + mousePan.width,
                             height: viewportOffset.height + mousePan.height - keyboardLift)
        takeOverKeyboardViewport()
        if tip != nil { virtualMousePan = .zero }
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
            guard wasInside else { return nil }
        default:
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
