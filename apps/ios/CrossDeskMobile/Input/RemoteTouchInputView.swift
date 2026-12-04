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

    static func verticalPointerOverflow(y: CGFloat, dy: CGFloat, visibleRect: CGRect) -> CGFloat {
        guard !visibleRect.isNull, !visibleRect.isEmpty else { return 0 }
        if dy > 0 { return min(dy, max(0, y + dy - visibleRect.maxY)) }
        if dy < 0 { return max(dy, min(0, y + dy - visibleRect.minY)) }
        return 0
    }

    // Leave enough room for the cursor glyph around its hotspot.
    static let pointerInset: CGFloat = 18

    static func pointerPan(position: CGFloat, length: CGFloat) -> CGFloat {
        let margin = min(pointerInset, length / 2)
        return min(max(position, margin), length - margin) - position
    }
}

struct RemoteTouchInputView: UIViewRepresentable {
    let mouseInput: RemoteMouseInput
    let keyboardGeometry: RemoteKeyboardGeometry?
    let hardwareInputEnabled: Bool
    let pointerLocked: Bool
    let exitPointerLock: () -> Void
    let pointerSpeed: Double
    let scrollSpeed: Double
    let captureKeyboard: Bool
    let sendKey: (UInt, Bool) -> Void
    let videoSize: CGSize
    let viewOnly: Bool
    let nativeTouch: Bool
    let sendTouch: ([[NSNumber]]) -> Void
    let fixedPicture: Bool
    let virtualMousePan: CGSize?
    let controlMode: MouseControlMode
    let remoteCursorPosition: CGPoint?
    let remoteCursorPositionRevision: UInt64
    let viewportScale: CGFloat
    let viewportOffset: CGSize
    let viewportChanged: (CGFloat, CGSize) -> Void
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
        view.keyboardGeometry = keyboardGeometry
        view.keyboard.send = sendKey
        view.exitPointerLock = exitPointerLock
        view.pointerSpeed = CGFloat(pointerSpeed)
        view.scrollSpeed = CGFloat(scrollSpeed)
        view.videoSize = videoSize
        view.viewOnly = viewOnly
        view.nativeTouch = nativeTouch
        view.sendTouch = sendTouch
        view.fixedPicture = fixedPicture
        view.virtualMousePan = virtualMousePan
        view.controlMode = controlMode
        view.setViewport(scale: viewportScale, offset: viewportOffset)
        view.onViewportChanged = viewportChanged
        view.onMove = move
        view.onLeftDown = leftDown
        view.onLeftUp = leftUp
        view.onRightClick = rightClick
        view.onScroll = scroll
        view.configureHardwareInput(enabled: hardwareInputEnabled, captureKeyboard: captureKeyboard,
                                    pointerLocked: pointerLocked)
        view.synchronizeRemoteCursor(remoteCursorPosition,
                                     revision: remoteCursorPositionRevision)
    }
}

/// Keep the initial finger spacing until a pinch is recognized, including short pinches.
private final class FingerPinchGestureRecognizer: UIGestureRecognizer {
    private let spanTolerance: CGFloat = 4
    private var fingers: [UITouch] = []
    private var referenceSpan: CGFloat = 0

    private var span: CGFloat {
        let first = fingers[0].location(in: view)
        let second = fingers[1].location(in: view)
        return max(spanTolerance, hypot(second.x - first.x, second.y - first.y))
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
                if fingers.count == 2 { referenceSpan = span }
            } else {
                ignore(touch, for: event)
            }
        }
    }

    override func touchesMoved(_ touches: Set<UITouch>, with event: UIEvent) {
        guard fingers.count == 2 else { return }
        if state == .possible {
            if abs(span - referenceSpan) >= spanTolerance { state = .began }
        } else if state == .began || state == .changed {
            state = .changed
        }
    }

    override func touchesEnded(_ touches: Set<UITouch>, with event: UIEvent) {
        state = state == .possible ? .failed : .ended
    }

    override func touchesCancelled(_ touches: Set<UITouch>, with event: UIEvent) {
        state = state == .possible ? .failed : .cancelled
    }

    override func reset() {
        super.reset()
        fingers.removeAll(keepingCapacity: true)
    }
}

final class RemoteTouchSurface: UIView, UIGestureRecognizerDelegate {
    weak var keyboardGeometry: RemoteKeyboardGeometry?
    var mouseInput: RemoteMouseInput? {
        didSet {
            guard oldValue !== mouseInput else { return }
            oldValue?.cancelSurfaceInput = nil
            mouseInput?.cancelSurfaceInput = { [weak self] in
                self?.cancelContacts()
                self?.resetHardwareInput()
            }
        }
    }
    var sendTouch: (([[NSNumber]]) -> Void)?
    private var contactIDs: [ObjectIdentifier: Int] = [:]
    private var pointerGestures: [UIGestureRecognizer] = []
    var viewOnly = false {
        didSet {
            guard oldValue != viewOnly else { return }
            for gesture in pointerGestures { gesture.isEnabled = !viewOnly }
        }
    }
    var nativeTouch = false {
        didSet { if oldValue && !nativeTouch { cancelContacts() } }
    }

    func cancelContacts() {
        guard !contactIDs.isEmpty else { return }
        contactIDs.removeAll()
        sendTouch?([])
    }

    private func forward(_ touches: Set<UITouch>, phase: Int) {
        guard nativeTouch else { return }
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
            frame.append([NSNumber(value: id), NSNumber(value: phase),
                          NSNumber(value: Double(x)), NSNumber(value: Double(y))])
            if phase >= 2 { contactIDs.removeValue(forKey: key) }
        }
        if !frame.isEmpty {
            mouseInput?.setUsingHardwarePointer(false)
            sendTouch?(frame)
        }
    }

    let keyboard = RemotePhysicalKeyboard()
    private var hardwareEnabled = false
    private var keyboardEnabled = false
    private var hardwareDragActive = false
    private var pointerLocked = false
    private var handledEscape = false
    private var lockedMouse: GCMouseInput?
    private var mouseCaptureGeneration: UInt64 = 0
    private var continuousScroll = RemoteScrollAccumulator()
    private var discreteScroll = RemoteScrollAccumulator()
    var exitPointerLock: (() -> Void)?
    var pointerSpeed: CGFloat = 1
    var scrollSpeed: CGFloat = 1

    func configureHardwareInput(enabled: Bool, captureKeyboard: Bool, pointerLocked: Bool) {
        let captureChanged = hardwareEnabled != enabled || self.pointerLocked != pointerLocked
        if hardwareEnabled && !enabled { resetHardwareInput() }
        hardwareEnabled = enabled
        if self.pointerLocked != pointerLocked {
            self.pointerLocked = pointerLocked
            releasePointer()
        }
        if captureChanged { refreshLockedMouse() }
        let needsKeyboard = enabled && captureKeyboard
        if keyboardEnabled != needsKeyboard {
            keyboardEnabled = needsKeyboard
            updateKeyboardFocus()
        }
    }

    override var canBecomeFirstResponder: Bool { keyboardEnabled }

    @objc private func updateKeyboardFocus() {
        if keyboardEnabled && window?.isKeyWindow == true {
            becomeFirstResponder()
        } else if isFirstResponder {
            _ = resignFirstResponder()
        }
        refreshLockedMouse()
    }

    override func resignFirstResponder() -> Bool {
        let resigned = super.resignFirstResponder()
        if resigned { releaseKeyboard() }
        return resigned
    }

    @objc private func resetHardwareInput() {
        releaseKeyboard()
        releasePointer()
        if window?.isKeyWindow != true { bindLockedMouse(nil) }
    }

    @objc private func releaseKeyboard() {
        handledEscape = false
        keyboard.releaseAll()
    }

    @objc private func releasePointer() {
        mouseInput?.setHardwareButtons(0)
        hardwareDragActive = false
        hoverLastLocation = nil
        continuousScroll = RemoteScrollAccumulator()
        discreteScroll = RemoteScrollAccumulator()
    }

    @objc private func refreshLockedMouse() {
        let mouse = hardwareEnabled && pointerLocked && window?.isKeyWindow == true
            ? GCMouse.current ?? GCMouse.mice().first : nil
        bindLockedMouse(mouse?.mouseInput)
    }

    private func bindLockedMouse(_ input: GCMouseInput?) {
        guard lockedMouse !== input else { return }
        mouseCaptureGeneration &+= 1
        let generation = mouseCaptureGeneration
        if let previous = lockedMouse {
            previous.mouseMovedHandler = nil
            previous.leftButton.pressedChangedHandler = nil
            previous.rightButton?.pressedChangedHandler = nil
            previous.middleButton?.pressedChangedHandler = nil
            previous.scroll.xAxis.valueChangedHandler = nil
            previous.scroll.yAxis.valueChangedHandler = nil
        }
        releasePointer()
        lockedMouse = input
        guard let input else { return }

        input.mouseMovedHandler = { [weak self] _, x, y in
            self?.withLockedMouse(generation) { surface in
                surface.mouseInput?.setUsingHardwarePointer(true)
                if let point = surface.updateRelativeCursor(by: CGPoint(x: CGFloat(x), y: -CGFloat(y))) {
                    surface.onMove?(point.0, point.1)
                }
            }
        }
        let buttons: [GCControllerButtonInput?] = [input.leftButton, input.rightButton, input.middleButton]
        for (index, button) in buttons.enumerated() {
            button?.pressedChangedHandler = { [weak self] _, _, pressed in
                self?.withLockedMouse(generation) { surface in
                    guard let mouse = surface.mouseInput else { return }
                    mouse.setUsingHardwarePointer(true)
                    let bit = 1 << index
                    mouse.setHardwareButtons(pressed ? mouse.hardwareButtons | bit : mouse.hardwareButtons & ~bit)
                }
            }
        }
        input.scroll.xAxis.valueChangedHandler = { [weak self] _, value in
            self?.withLockedMouse(generation) { $0.forwardLockedScroll(x: -CGFloat(value), y: 0) }
        }
        input.scroll.yAxis.valueChangedHandler = { [weak self] _, value in
            self?.withLockedMouse(generation) { $0.forwardLockedScroll(x: 0, y: CGFloat(value)) }
        }
    }

    nonisolated private func withLockedMouse(_ generation: UInt64,
                                              _ consume: @escaping (RemoteTouchSurface) -> Void) {
        DispatchQueue.main.async { [weak self] in
            guard let self, self.mouseCaptureGeneration == generation,
                  self.hardwareEnabled, self.pointerLocked, self.window?.isKeyWindow == true else { return }
            consume(self)
        }
    }

    private func forwardLockedScroll(x: CGFloat, y: CGFloat) {
        mouseInput?.setUsingHardwarePointer(true)
        let steps = continuousScroll.consume(CGPoint(x: x * scrollSpeed, y: y * scrollSpeed))
        sendScroll(steps, at: relativeCursorPoint)
    }

    override func willMove(toWindow newWindow: UIWindow?) {
        if let window {
            NotificationCenter.default.removeObserver(self, name: UIWindow.didBecomeKeyNotification, object: window)
            NotificationCenter.default.removeObserver(self, name: UIWindow.didResignKeyNotification, object: window)
            bindLockedMouse(nil)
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
                if usage == .keyboardEscape && (handledEscape || pointerLocked && down) {
                    if down && !handledEscape { exitPointerLock?() }
                    handledEscape = down
                    remaining.remove(press)
                    continue
                }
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

    private func handleTouches(_ touches: Set<UITouch>, event: UIEvent?, phase: Int) {
        forward(touches, phase: phase)
        if phase == 0 && touches.contains(where: { $0.type == .direct || $0.type == .pencil }) {
            mouseInput?.setUsingHardwarePointer(false)
        }
        guard hardwareEnabled, !pointerLocked, window?.isKeyWindow == true,
              let touch = touches.first(where: { $0.type == .indirectPointer }) else { return }
        let location = touch.location(in: self)
        if phase == 0 {
            guard normalized(location) != nil else { return }
            hardwareDragActive = true
            if keyboardEnabled && !isFirstResponder { becomeFirstResponder() }
        }
        guard hardwareDragActive else { return }
        if phase != 3 { moveHardwarePointer(to: location) }
        if phase >= 2 {
            mouseInput?.setHardwareButtons(0)
            hardwareDragActive = false
        } else {
            mouseInput?.setHardwareButtons(Int(event?.buttonMask.rawValue ?? 0))
        }
    }

    private func moveHardwarePointer(to location: CGPoint) {
        panForAbsolutePointer(at: location)
        if let point = normalized(location) {
            mouseInput?.setUsingHardwarePointer(true)
            onMove?(point.0, point.1)
        }
    }

    override func touchesBegan(_ touches: Set<UITouch>, with event: UIEvent?) { handleTouches(touches, event: event, phase: 0) }
    override func touchesMoved(_ touches: Set<UITouch>, with event: UIEvent?) { handleTouches(touches, event: event, phase: 1) }
    override func touchesEnded(_ touches: Set<UITouch>, with event: UIEvent?) { handleTouches(touches, event: event, phase: 2) }
    override func touchesCancelled(_ touches: Set<UITouch>, with event: UIEvent?) { handleTouches(touches, event: event, phase: 3) }

    private var gestureRevisions: [ObjectIdentifier: UInt64] = [:]
    var videoSize = CGSize.zero {
        didSet { setNeedsLayout() }
    }
    var fixedPicture = false
    var virtualMousePan: CGSize?
    var controlMode: MouseControlMode = .absolute {
        didSet {
            guard oldValue != controlMode else { return }
            relativeCursorPoint = lastRemoteCursorPoint ?? (0.5, 0.5)
            relativePanActive = false
            heldDragPoint = nil
            heldDragLastLocation = nil
            hoverLastLocation = nil
        }
    }
    var onMove: ((Float, Float) -> Void)?
    var onLeftDown: ((Float, Float) -> Void)?
    var onLeftUp: ((Float, Float) -> Void)?
    var onRightClick: ((Float, Float) -> Void)?
    var onScroll: ((Float, Float, Int, Int) -> Void)?
    var onViewportChanged: ((CGFloat, CGSize) -> Void)?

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
    private var hoverLastLocation: CGPoint?
    private var viewportScale: CGFloat = 1
    private var viewportOffset = CGSize.zero
    private var edgePanned = false
    private var needsViewportRestore = true
    private var pinchActive = false
    private var viewportPanActive = false
    private var relativePointerSpeed: CGFloat { 1.35 * pointerSpeed }
    private let maximumViewportScale: CGFloat = 10
    private let minimumVisibleHeightFraction: CGFloat = 0.2

    override init(frame: CGRect) {
        super.init(frame: frame)
        NotificationCenter.default.addObserver(self, selector: #selector(releaseKeyboard),
                                               name: .GCKeyboardDidDisconnect, object: nil)
        NotificationCenter.default.addObserver(self, selector: #selector(releasePointer),
                                               name: .GCMouseDidDisconnect, object: nil)
        for name: Notification.Name in [.GCMouseDidConnect, .GCMouseDidBecomeCurrent, .GCMouseDidDisconnect] {
            NotificationCenter.default.addObserver(self, selector: #selector(refreshLockedMouse), name: name, object: nil)
        }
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
        wheel.delegate = self
        addGestureRecognizer(wheel)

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
        if needsViewportRestore { restoreEdgePanAllowance() }
        mouseInput?.viewportSize = renderRect()?.size ?? .zero
        let constrained = constrainedViewportOffset(viewportOffset,
                                                     scale: viewportScale)
        guard constrained != viewportOffset else { return }
        viewportOffset = constrained
        publishViewport()
    }

    func setViewport(scale: CGFloat, offset: CGSize) {
        let nextScale = min(max(scale, 1), maximumViewportScale)
        viewportScale = nextScale
        if nextScale == 1 && offset == .zero { edgePanned = false }
        viewportOffset = offset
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
              hoverLastLocation == nil else { return }
        relativeCursorPoint = point
    }

    func gestureRecognizer(_ gestureRecognizer: UIGestureRecognizer, shouldReceive event: UIEvent) -> Bool {
        if let pan = gestureRecognizer as? UIPanGestureRecognizer, !pan.allowedScrollTypesMask.isEmpty {
            return hardwareEnabled && !pointerLocked && event.type == .scroll
        }
        return true
    }

    func gestureRecognizer(_ gestureRecognizer: UIGestureRecognizer,
                           shouldReceive touch: UITouch) -> Bool {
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

    override func gestureRecognizerShouldBegin(_ gestureRecognizer: UIGestureRecognizer) -> Bool {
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

    func gestureRecognizer(_ gestureRecognizer: UIGestureRecognizer,
                           shouldRecognizeSimultaneouslyWith otherGestureRecognizer: UIGestureRecognizer) -> Bool {
        let recognizers = [gestureRecognizer, otherGestureRecognizer]
        let hasPinch = recognizers.contains { $0 is FingerPinchGestureRecognizer || $0 is UIPinchGestureRecognizer }
        let hasTwoFingerPan = recognizers.contains { recognizer in
            guard let pan = recognizer as? UIPanGestureRecognizer else {
                return false
            }
            return pan.minimumNumberOfTouches == 2
        }
        return hasPinch && hasTwoFingerPan
    }

    @objc private func handleTap(_ recognizer: UITapGestureRecognizer) {
        guard allowsPointerGesture(recognizer) else { return }
        let location = recognizer.location(in: self)
        guard recognizer.state == .ended,
              let point = pointerPoint(for: location) else { return }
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

        switch recognizer.state {
        case .began, .changed:
            let location = recognizer.location(in: self)
            if recognizer.state == .changed { panForAbsolutePointer(at: location) }
            guard let point = normalized(location) else { return }
            if virtualMousePan != nil {
                mouseInput?.virtualPointer = CGPoint(x: CGFloat(point.0), y: CGFloat(point.1))
                mouseInput?.aimVirtualPointer()
            }
            onMove?(point.0, point.1)
        default:
            break
        }
    }

    @objc private func handleHeldDrag(_ recognizer: UILongPressGestureRecognizer) {
        guard allowsPointerGesture(recognizer) else {
            // A virtual button took ownership while the surface gesture was in flight.
            heldDragPoint = nil
            heldDragLastLocation = nil
            return
        }
        if controlMode == .relative {
            handleRelativeHeldDrag(recognizer)
            return
        }

        let location = recognizer.location(in: self)
        if recognizer.state == .changed { panForAbsolutePointer(at: location) }
        let point = pointerPoint(for: location) ?? heldDragPoint
        switch recognizer.state {
        case .began:
            guard let point else { return }
            heldDragPoint = point
            onMove?(point.0, point.1)
            onLeftDown?(point.0, point.1)
        case .changed:
            guard let point else { return }
            heldDragPoint = point
            onMove?(point.0, point.1)
        case .ended, .cancelled, .failed:
            if let point {
                onLeftUp?(point.0, point.1)
            }
            heldDragPoint = nil
        default:
            break
        }
    }

    @objc private func handlePinch(_ recognizer: UIGestureRecognizer) {
        guard mouseInput?.hasVirtualButton != true else { pinchActive = false; return }
        let tip = virtualTipOnSurface
        let focus = recognizer.location(in: self)
        switch recognizer.state {
        case .began:
            // The full touch surface accepts pinches, including letterboxing.
            pinchActive = bounds.contains(focus) && renderRect() != nil
            fallthrough
        case .changed:
            guard pinchActive else { return }
            let factor: CGFloat
            if let pinch = recognizer as? FingerPinchGestureRecognizer {
                factor = pinch.takeScaleFactor()
            } else if let pinch = recognizer as? UIPinchGestureRecognizer {
                factor = pinch.scale
                pinch.scale = 1
            } else { return }
            let oldScale = viewportScale
            let newScale = min(max(oldScale * factor, 1),
                               maximumViewportScale)
            if newScale == 1 {
                // Pinching back to fit also ends any cursor-edge pan, even
                // when the gesture starts at 1x with an off-center image.
                viewportScale = 1
                viewportOffset = .zero
                edgePanned = false
                publishViewport(keepingTip: tip)
                return
            }
            guard abs(newScale - oldScale) > 0.0001 else { return }

            let center = CGPoint(x: bounds.midX + (virtualMousePan?.width ?? 0),
                                 y: bounds.midY + (virtualMousePan?.height ?? 0))
            let ratio = newScale / oldScale
            let proposedOffset = CGSize(
                width: focus.x - center.x -
                    (focus.x - center.x - viewportOffset.width) * ratio,
                height: focus.y - center.y -
                    (focus.y - center.y - viewportOffset.height) * ratio
            )
            viewportScale = newScale
            viewportOffset = constrainedViewportOffset(proposedOffset,
                                                       scale: newScale)
            publishViewport(keepingTip: tip)
        case .ended, .cancelled, .failed:
            pinchActive = false
            if viewportScale <= 1.001 {
                viewportScale = 1
                viewportOffset = .zero
                edgePanned = false
                publishViewport(keepingTip: tip)
            }
        default:
            break
        }
    }

    @objc private func handleWheel(_ recognizer: UIPanGestureRecognizer) {
        guard mouseInput?.hasVirtualButton != true else { viewportPanActive = false; return }
        if viewportScale > 1.001 || pinchActive {
            let tip = virtualTipOnSurface
            switch recognizer.state {
            case .began:
                viewportPanActive = pinchActive || renderRect()?.contains(
                    recognizer.location(in: self)
                ) == true
                recognizer.setTranslation(.zero, in: self)
            case .changed:
                if !viewportPanActive {
                    viewportPanActive = pinchActive || renderRect()?.contains(
                        recognizer.location(in: self)
                    ) == true
                }
                guard viewportPanActive else { return }
                let translation = recognizer.translation(in: self)
                recognizer.setTranslation(.zero, in: self)
                let proposedOffset = CGSize(
                    width: viewportOffset.width + translation.x,
                    height: viewportOffset.height + translation.y
                )
                viewportOffset = constrainedViewportOffset(proposedOffset,
                                                           scale: viewportScale)
                publishViewport(keepingTip: tip)
            default:
                viewportPanActive = false
            }
            return
        }

        guard !viewOnly, let point = pointerPoint(for: recognizer.location(in: self)) else { return }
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
        guard hardwareEnabled, !pointerLocked, window?.isKeyWindow == true,
              recognizer.state == .began || recognizer.state == .changed || recognizer.state == .ended,
              let point = normalized(recognizer.location(in: self)) else { return }
        let translation = recognizer.translation(in: self)
        recognizer.setTranslation(.zero, in: self)
        mouseInput?.setUsingHardwarePointer(true)
        if recognizer.allowedScrollTypesMask == .discrete {
            func detents(_ distance: CGFloat) -> CGFloat {
                guard distance != 0 else { return 0 }
                let magnitude = max(1, (abs(distance) / 12).rounded(.down))
                return distance > 0 ? magnitude : -magnitude
            }
            let steps = discreteScroll.consume(CGPoint(x: detents(-translation.x) * scrollSpeed,
                                                       y: detents(translation.y) * scrollSpeed))
            sendScroll(steps, at: point)
        } else {
            // Continuous trackpad samples may be smaller than one wheel tick.
            // Keep the remainder even when UIKit ends a short gesture.
            let pointsPerStep: CGFloat = UIDevice.current.userInterfaceIdiom == .pad ? 8 : 12
            let steps = continuousScroll.consume(CGPoint(x: -translation.x * scrollSpeed / pointsPerStep,
                                                         y: translation.y * scrollSpeed / pointsPerStep))
            sendScroll(steps, at: point)
        }
    }

    private func sendScroll(_ steps: (x: Int, y: Int), at point: (Float, Float)) {
        if steps.x != 0 { onScroll?(point.0, point.1, steps.x, 0) }
        if steps.y != 0 { onScroll?(point.0, point.1, 0, steps.y) }
    }

    @objc private func handleHardwareHover(_ recognizer: UIHoverGestureRecognizer) {
        guard hardwareEnabled, !pointerLocked, window?.isKeyWindow == true, !hardwareDragActive,
              recognizer.state == .began || recognizer.state == .changed else { return }
        moveHardwarePointer(to: recognizer.location(in: self))
    }

    @objc private func handleHover(_ recognizer: UIHoverGestureRecognizer) {
        guard hardwareEnabled, window?.isKeyWindow == true, !hardwareDragActive else { return }
        let location = recognizer.location(in: self)
        if controlMode == .relative {
            switch recognizer.state {
            case .began:
                guard canStartRelativePointerGesture(at: location) else { return }
                hoverLastLocation = location
                onMove?(relativeCursorPoint.0, relativeCursorPoint.1)
            case .changed:
                let previous = hoverLastLocation ?? location
                hoverLastLocation = location
                if let point = updateRelativeCursor(
                    by: CGPoint(x: location.x - previous.x,
                                y: location.y - previous.y)
                ) {
                    onMove?(point.0, point.1)
                }
            default:
                hoverLastLocation = nil
            }
            return
        }

        if recognizer.state == .changed { panForAbsolutePointer(at: location) }
        guard recognizer.state == .began || recognizer.state == .changed,
              let point = normalized(location) else { return }
        onMove?(point.0, point.1)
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

    private func pointerPoint(for location: CGPoint) -> (Float, Float)? {
        mouseInput?.setUsingHardwarePointer(false)
        if controlMode == .relative {
            guard canStartRelativePointerGesture(at: location) else { return nil }
            if virtualMousePan != nil, let point = mouseInput?.virtualPointer {
                return (Float(point.x), Float(point.y))
            }
            return relativeCursorPoint
        }
        guard let point = normalized(location) else { return nil }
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
            let speed = controlMode == .relative ? relativePointerSpeed : 1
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
        let cursorY = renderRect.minY + CGFloat(y) * renderRect.height
        var panY = -RemoteVideoGeometry.verticalPointerOverflow(
            y: cursorY, dy: delta.y, visibleRect: renderRect.intersection(bounds))
        let cursorX = renderRect.minX + CGFloat(nextX) * renderRect.width
        let nextCursorY = renderRect.minY + CGFloat(nextY) * renderRect.height
        var panX: CGFloat = 0
        if viewportScale > 1.001 {
            panX = RemoteVideoGeometry.pointerPan(position: cursorX, length: bounds.width)
        }
        let upperPoint = CGPoint(x: cursorX + panX, y: min(cursorY, nextCursorY))
        let visibleHeight = keyboardGeometry?.visibleHeight(in: self, at: upperPoint) ?? bounds.height
        if visibleHeight > 0 && (viewportScale > 1.001 || visibleHeight < bounds.height) {
            panY += RemoteVideoGeometry.pointerPan(position: nextCursorY + panY, length: visibleHeight)
        }
        panForPointer(dx: panX, dy: panY)
        relativeCursorPoint = (nextX, nextY)
        return relativeCursorPoint
    }

    private func panForAbsolutePointer(at point: CGPoint) {
        guard let height = keyboardGeometry?.visibleHeight(in: self, at: point),
              height < bounds.height, point.y >= 0, point.y < height,
              let rect = renderRect(), rect.contains(point) else { return }
        let dy = RemoteVideoGeometry.pointerPan(position: point.y, length: height)
        // Keep the remote point under the finger or mouse as the image moves.
        panForPointer(dx: 0, dy: min(max(dy, min(0, height - rect.maxY)), max(0, -rect.minY)))
    }

    private func panForPointer(dx: CGFloat, dy: CGFloat) {
        guard !fixedPicture, dx != 0 || dy != 0 else { return }
        edgePanned = true
        let proposed = CGSize(width: viewportOffset.width + dx, height: viewportOffset.height + dy)
        let next = constrainedViewportOffset(proposed, scale: viewportScale)
        if next != viewportOffset {
            viewportOffset = next
            publishViewport()
        }
    }

    private func normalized(_ point: CGPoint) -> (Float, Float)? {
        guard let renderRect = renderRect(), renderRect.contains(point) else { return nil }
        return (Float((point.x - renderRect.minX) / renderRect.width),
                Float((point.y - renderRect.minY) / renderRect.height))
    }

    private func renderRect() -> CGRect? {
        RemoteVideoGeometry.transformedRect(
            containerSize: bounds.size,
            videoSize: videoSize,
            scale: viewportScale,
            offset: CGSize(width: viewportOffset.width + (virtualMousePan?.width ?? 0),
                           height: viewportOffset.height + (virtualMousePan?.height ?? 0))
        )
    }

    private func baseRenderRect() -> CGRect? {
        RemoteVideoGeometry.aspectFitRect(containerSize: bounds.size,
                                          videoSize: videoSize)
    }

    private func constrainedViewportOffset(_ offset: CGSize,
                                           scale: CGFloat) -> CGSize {
        guard let baseRect = baseRenderRect() else { return offset }
        let horizontalInset = edgePanned && scale > 1.001 ? RemoteVideoGeometry.pointerInset : 0
        let maximumX = max(0, baseRect.width * (scale - 1) / 2) + horizontalInset
        var minimumY = -max(0, baseRect.height * (scale - 1) / 2)
        var maximumY = -minimumY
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

    private var virtualTipOnSurface: CGPoint? {
        guard virtualMousePan != nil, let target = mouseInput?.virtualPointer, let rect = renderRect() else { return nil }
        return CGPoint(x: rect.minX + target.x * rect.width, y: rect.minY + target.y * rect.height)
    }

    private func publishViewport(keepingTip tip: CGPoint? = nil) {
        if let tip, let rect = RemoteVideoGeometry.transformedRect(containerSize: bounds.size, videoSize: videoSize,
                                                                  scale: viewportScale, offset: viewportOffset) {
            mouseInput?.virtualPointer = CGPoint(x: min(max((tip.x - rect.minX) / rect.width, 0), 1),
                                                 y: min(max((tip.y - rect.minY) / rect.height, 0), 1))
        }
        onViewportChanged?(viewportScale, viewportOffset)
    }
}
