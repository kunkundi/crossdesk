import SwiftUI
import UIKit

private enum MousePalette {
    static let fillOpacity: CGFloat = 0.55
    static let activeOpacity: CGFloat = 0.85
    static let border = MobileTheme.adaptive(
        UIColor(red: 212 / 255, green: 218 / 255, blue: 226 / 255, alpha: 1), 0x393B40)
    static let pressed = MobileTheme.adaptive(
        UIColor(red: 46 / 255, green: 122 / 255, blue: 219 / 255, alpha: 1), 0x3567DB)
    static let button = MobileTheme.adaptive(UIColor(white: 194 / 255, alpha: 1), 0x727272)
    static let ink = MobileTheme.adaptive(
        UIColor(red: 48 / 255, green: 54 / 255, blue: 64 / 255, alpha: 1), 0xFFFFFF)
}

/// The arrow tip and the video pixel underneath it share one normalized target.
struct VirtualMouseLayout {
    let fixedPointer: Bool
    let size: CGSize
    let target: CGPoint
    let targetBounds: CGRect
    let center: CGPoint
    let fixedHotspotOnSurface: CGPoint?
    let arrowOffset: CGSize
    let pan: CGSize

    init(video: CGRect, surface: CGRect, controls: CGSize, keyboard: CGRect?, target preferred: CGPoint?,
         fixedPicture: Bool = false, fixedPointer: Bool = false, followsPointer: Bool = false,
         manualCenter: CGPoint? = nil,
         targetBounds: CGRect = RemoteMouseInput.desktopBounds) {
        self.targetBounds = targetBounds
        self.fixedPointer = fixedPointer
        let size = CGSize(width: 140, height: fixedPointer ? 48 : 68)
        self.size = size
        let maxX = max(0, controls.width - size.width - 8)
        let maxY = max(0, controls.height - size.height - 8)
        func avoidingKeyboard(x: CGFloat, y: CGFloat) -> CGFloat {
            let headroom = fixedPointer ? VirtualMouseBar.pointerLift + VirtualMouseBar.pinnedCursorExtent : 0
            let frame = CGRect(x: x, y: y - headroom, width: size.width, height: size.height + headroom)
            guard let keyboard, keyboard.intersects(frame) else { return y }
            let above = keyboard.minY - size.height - 6
            return above >= headroom || keyboard.maxY + headroom + 6 > maxY
                ? min(max(above, min(headroom, maxY)), maxY) : keyboard.maxY + headroom + 6
        }
        if fixedPointer {
            // Place the controls against the centered, fitted desktop even after a drag or zoom.
            let fitted = RemoteVideoGeometry.aspectFitRect(containerSize: surface.size, videoSize: video.size)?
                .offsetBy(dx: surface.minX, dy: surface.minY) ?? video
            let inset = VirtualMouseBar.pinnedCursorExtent
            let x = min(maxX, max(0, fitted.maxX - min(inset, fitted.width / 2) - inset))
            let tipY = fitted.maxY - min(VirtualMouseBar.pointerLift, fitted.height / 2)
            let proposed = max(0, min(maxY, controls.height * 0.8 - size.height, tipY + VirtualMouseBar.pointerLift))
            let y = avoidingKeyboard(x: x, y: proposed)
            center = CGPoint(x: x + size.width / 2, y: y + size.height / 2)
            let tip = CGPoint(x: x + VirtualMouseBar.pinnedCursorExtent, y: max(0, y - VirtualMouseBar.pointerLift))
            fixedHotspotOnSurface = CGPoint(x: tip.x - surface.minX, y: tip.y - surface.minY)
            arrowOffset = CGSize(width: tip.x - x, height: tip.y - y)
            target = CGPoint(x: (tip.x - video.minX) / video.width,
                             y: (tip.y - video.minY) / video.height).clamped(to: targetBounds)
            pan = .zero
            return
        }
        fixedHotspotOnSurface = nil
        let initial = CGPoint(x: maxX - 8, y: max(0, maxY - VirtualMouseBar.pointerLift) - 16)
        target = (preferred ?? CGPoint(x: (initial.x - video.minX) / video.width,
                                       y: (initial.y - video.minY) / video.height)).clamped(to: targetBounds)
        let projected = CGPoint(x: video.minX + target.x * video.width, y: video.minY + target.y * video.height)
        let tipX = min(max(projected.x, 0), max(0, controls.width - 1))
        let tipY = min(max(projected.y, 0), max(0, controls.height - 1))
        pan = fixedPicture ? .zero : RemoteVideoGeometry.boundedPointerPan(
            CGSize(width: tipX - projected.x, height: tipY - projected.y), video: video, surface: surface)
        let pointer = CGPoint(x: projected.x + pan.width, y: projected.y + pan.height)
        var x: CGFloat
        var proposed: CGFloat
        if followsPointer {
            // Move only the buttons. The entire desktop remains reachable at the edges.
            x = min(max(pointer.x, 0), maxX)
            let lift = VirtualMouseBar.pointerLift
            proposed = pointer.y + lift
            if proposed > maxY || avoidingKeyboard(x: x, y: proposed) != proposed {
                let above = pointer.y - lift - size.height
                if above >= 0 && avoidingKeyboard(x: x, y: above) == above {
                    proposed = above
                } else {
                    let beside = pointer.x < (maxX + size.width) / 2 ? pointer.x + lift : pointer.x - lift - size.width
                    x = min(max(beside, 0), maxX)
                }
            }
        } else {
            x = min(max(manualCenter.map { $0.x - size.width / 2 } ?? maxX, 0), maxX)
            proposed = manualCenter.map { $0.y - size.height / 2 } ?? maxY
        }
        let y = avoidingKeyboard(x: x, y: min(max(proposed, 0), maxY))
        center = CGPoint(x: x + size.width / 2, y: y + size.height / 2)
        arrowOffset = CGSize(width: pointer.x - x, height: pointer.y - y)
    }
}

struct VirtualMouseBar: View {
    static let pointerLift: CGFloat = 24
    // Leave room on either side of the fixed hotspot, including for custom cursors.
    static let pinnedCursorExtent: CGFloat = 16
    let input: RemoteMouseInput
    let shape: Int
    let bitmap: RemoteCursorBitmap?
    let layout: VirtualMouseLayout
    let dragGrip: (CGSize) -> Void
    let finishGripDrag: (Bool) -> Void

    var body: some View {
        VirtualMouseControls(input: input, fixedPointer: layout.fixedPointer, dragGrip: dragGrip, finishGripDrag: finishGripDrag)
            .frame(width: layout.size.width, height: layout.size.height)
            .reportPrivacyControlFrame()
            .overlay(alignment: .topLeading) {
                if shape != 1, let bitmap {
                    let scale = layout.fixedPointer ? min(1, Self.pinnedCursorExtent / max(1, bitmap.image.size.width, bitmap.image.size.height)) : 1
                    bitmap
                        .scaleEffect(scale, anchor: .topLeading)
                        .offset(x: layout.arrowOffset.width - bitmap.hotspot.x * scale,
                                y: layout.arrowOffset.height - bitmap.hotspot.y * scale)
                        .allowsHitTesting(false)
                } else if shape != 1 {
                    let halfSide = RemoteCursorGlyph.side / 2
                    let offset = RemoteCursorGlyph.hotspotOffset(for: shape)
                    RemoteCursorGlyph(shape: shape)
                        .offset(x: layout.arrowOffset.width + offset.x - halfSide,
                                y: layout.arrowOffset.height + offset.y - halfSide)
                        .allowsHitTesting(false)
                }
            }
            .position(layout.center)
            .environment(\.layoutDirection, .leftToRight)
    }
}

private struct VirtualMouseControls: UIViewRepresentable {
    let input: RemoteMouseInput
    let fixedPointer: Bool
    let dragGrip: (CGSize) -> Void
    let finishGripDrag: (Bool) -> Void

    func makeUIView(context: Context) -> VirtualMouseBarView {
        VirtualMouseBarView(input: input)
    }

    func updateUIView(_ view: VirtualMouseBarView, context: Context) {
        if view.grip.isHidden != fixedPointer {
            view.grip.isHidden = fixedPointer
            view.setNeedsLayout()
        }
        view.grip.onDrag = dragGrip
        view.grip.onDragEnded = finishGripDrag
    }

    static func dismantleUIView(_ view: VirtualMouseBarView, coordinator: ()) {
        view.grip.onDragEnded = nil
        view.input.releaseAll()
    }
}

private final class VirtualMouseBarView: UIView {
    let input: RemoteMouseInput
    let grip = VirtualMouseGrip()
    private let gripLine = UIView()
    private let keys: [VirtualMouseKey]

    init(input: RemoteMouseInput) {
        self.input = input
        keys = [VirtualMouseKey(kind: .left, input: input),
                VirtualMouseKey(kind: .middle, input: input),
                VirtualMouseKey(kind: .right, input: input)]
        super.init(frame: .zero)
        isOpaque = false
        contentMode = .redraw
        isMultipleTouchEnabled = true
        gripLine.backgroundColor = MousePalette.ink
        gripLine.layer.cornerRadius = 1.5
        gripLine.isUserInteractionEnabled = false
        grip.addSubview(gripLine)
        grip.isAccessibilityElement = true
        grip.accessibilityLabel = NSLocalizedString("拖动虚拟鼠标", comment: "")
        addSubview(grip)
        keys.forEach(addSubview)
        input.didCancel = { [weak self] in
            self?.grip.cancelTracking()
            self?.keys.forEach { $0.cancelTracking() }
        }
    }

    required init?(coder: NSCoder) { fatalError("init(coder:) has not been implemented") }

    override func layoutSubviews() {
        super.layoutSubviews()
        grip.frame = CGRect(x: 0, y: 0, width: bounds.width, height: grip.isHidden ? 0 : 20)
        gripLine.frame = CGRect(x: grip.bounds.midX - 14, y: grip.bounds.midY - 1.5, width: 28, height: 3)
        let width = max(0, bounds.width - 8) / 3
        for (index, key) in keys.enumerated() {
            key.frame = CGRect(x: 4 + CGFloat(index) * width, y: grip.frame.maxY + 2,
                               width: width, height: max(0, bounds.height - grip.frame.height - 4))
        }
        setNeedsDisplay()
    }

    override func draw(_ rect: CGRect) {
        let opacity = grip.isTracking ? MousePalette.activeOpacity : MousePalette.fillOpacity
        // Draw into one transparent backing store so each key replaces the panel fill.
        let panel = UIBezierPath(roundedRect: bounds.insetBy(dx: 0.25, dy: 0.25), cornerRadius: 17.75)
        MobileTheme.document.setFill()
        panel.fill(with: .copy, alpha: opacity)
        MousePalette.border.setStroke()
        panel.lineWidth = 0.5
        panel.stroke(with: .copy, alpha: opacity)
        for key in keys { key.drawFace(in: key.frame, panelOpacity: opacity) }
    }
}

private final class VirtualMouseGrip: UIView {
    var onDrag: ((CGSize) -> Void)?
    var onDragEnded: ((Bool) -> Void)?
    private var lastPoint: CGPoint?
    var isTracking: Bool { lastPoint != nil && !isHidden }

    override func touchesBegan(_ touches: Set<UITouch>, with event: UIEvent?) {
        lastPoint = touches.first?.location(in: window)
        superview?.setNeedsDisplay()
    }

    override func touchesMoved(_ touches: Set<UITouch>, with event: UIEvent?) {
        updatePosition(touches)
    }

    override func touchesEnded(_ touches: Set<UITouch>, with event: UIEvent?) {
        updatePosition(touches)
        finishTracking(completed: true)
    }

    override func touchesCancelled(_ touches: Set<UITouch>, with event: UIEvent?) { cancelTracking() }

    func cancelTracking() { finishTracking(completed: false) }

    private func finishTracking(completed: Bool) {
        guard lastPoint != nil else { return }
        lastPoint = nil
        superview?.setNeedsDisplay()
        onDragEnded?(completed)
    }

    private func updatePosition(_ touches: Set<UITouch>) {
        // The window stays still while the grip moves underneath the finger.
        guard let previous = lastPoint, let point = touches.first?.location(in: window) else { return }
        lastPoint = point
        if point != previous { onDrag?(CGSize(width: point.x - previous.x, height: point.y - previous.y)) }
    }
}

private final class VirtualMouseKey: UIView {
    typealias Kind = RemoteMouseInput.Button
    private static let wheelStep: CGFloat = 10
    private let kind: Kind
    private let input: RemoteMouseInput
    private let wheelIcon = VirtualMouseWheelView()
    private var isPressed: Bool { trackedTouch != nil }
    private var trackedTouch: UITouch? {
        didSet {
            wheelIcon.strokeColor = isPressed ? .white : MousePalette.ink
            superview?.setNeedsDisplay()
        }
    }
    private var lastPoint = CGPoint.zero
    private var startX: CGFloat = 0
    private var remainder: CGFloat = 0
    private var middleHold: DispatchWorkItem?
    private var draggingMiddle = false

    init(kind: Kind, input: RemoteMouseInput) {
        self.kind = kind
        self.input = input
        super.init(frame: .zero)
        isMultipleTouchEnabled = false
        isAccessibilityElement = true
        accessibilityTraits = kind == .middle ? [.button, .adjustable] : [.button]
        accessibilityLabel = kind == .left ? NSLocalizedString("鼠标左键", comment: "") : kind == .right ? NSLocalizedString("鼠标右键", comment: "") : NSLocalizedString("鼠标滚轮", comment: "")
        accessibilityHint = kind == .middle ? NSLocalizedString("轻点可单击中键，上下滑动可滚动，长按后可拖动", comment: "") : NSLocalizedString("按住并拖动，可滑出按键范围，松开结束拖拽", comment: "")
        wheelIcon.isHidden = kind != .middle
        wheelIcon.isUserInteractionEnabled = false
        addSubview(wheelIcon)
    }

    required init?(coder: NSCoder) { fatalError("init(coder:) has not been implemented") }
    override func layoutSubviews() {
        super.layoutSubviews()
        wheelIcon.frame = faceRect(in: bounds).insetBy(dx: 3, dy: 3)
    }

    // Only the visible face narrows. All three controls keep a 44 × 44 pt hit area.
    private func faceRect(in rect: CGRect) -> CGRect {
        kind == .middle
            ? CGRect(x: rect.midX - 9, y: rect.midY - 15, width: 18, height: 30)
            : rect.insetBy(dx: 1, dy: 2)
    }

    func drawFace(in frame: CGRect, panelOpacity: CGFloat) {
        // At rest the wheel treads sit directly on the panel.
        if kind == .middle && !isPressed { return }
        let path = facePath(in: faceRect(in: frame),
                            leftRadius: kind == .left ? 14 : 6, rightRadius: kind == .right ? 14 : 6)
        (isPressed ? MousePalette.pressed : MousePalette.button).setFill()
        path.fill(with: .copy, alpha: isPressed ? MousePalette.activeOpacity : panelOpacity)
    }

    private func facePath(in rect: CGRect, leftRadius: CGFloat, rightRadius: CGFloat) -> UIBezierPath {
        let path = UIBezierPath()
        let left = min(leftRadius, rect.height / 2, rect.width / 2)
        let right = min(rightRadius, rect.height / 2, rect.width / 2)
        path.move(to: CGPoint(x: rect.minX + left, y: rect.minY))
        path.addLine(to: CGPoint(x: rect.maxX - right, y: rect.minY))
        path.addArc(withCenter: CGPoint(x: rect.maxX - right, y: rect.minY + right),
                    radius: right, startAngle: -.pi / 2, endAngle: 0, clockwise: true)
        path.addLine(to: CGPoint(x: rect.maxX, y: rect.maxY - right))
        path.addArc(withCenter: CGPoint(x: rect.maxX - right, y: rect.maxY - right),
                    radius: right, startAngle: 0, endAngle: .pi / 2, clockwise: true)
        path.addLine(to: CGPoint(x: rect.minX + left, y: rect.maxY))
        path.addArc(withCenter: CGPoint(x: rect.minX + left, y: rect.maxY - left),
                    radius: left, startAngle: .pi / 2, endAngle: .pi, clockwise: true)
        path.addLine(to: CGPoint(x: rect.minX, y: rect.minY + left))
        path.addArc(withCenter: CGPoint(x: rect.minX + left, y: rect.minY + left),
                    radius: left, startAngle: .pi, endAngle: .pi * 1.5, clockwise: true)
        path.close()
        return path
    }

    override func touchesBegan(_ touches: Set<UITouch>, with event: UIEvent?) {
        guard trackedTouch == nil, let touch = touches.first else { return }
        trackedTouch = touch
        lastPoint = touch.location(in: window)
        if kind == .middle {
            startX = lastPoint.x
            let hold = DispatchWorkItem { [weak self] in
                guard let self, self.trackedTouch != nil else { return }
                self.middleHold = nil
                self.draggingMiddle = true
                self.input.setVirtualButton(.middle, down: true)
            }
            middleHold = hold
            DispatchQueue.main.asyncAfter(deadline: .now() + .milliseconds(350), execute: hold)
        } else {
            input.setVirtualButton(kind, down: true)
        }
    }

    override func touchesMoved(_ touches: Set<UITouch>, with event: UIEvent?) {
        guard let touch = trackedTouch, touches.contains(touch) else { return }
        updatePosition(touch.location(in: window))
    }

    private func updatePosition(_ point: CGPoint) {
        guard point != lastPoint else { return }
        let delta = CGSize(width: point.x - lastPoint.x, height: point.y - lastPoint.y)
        lastPoint = point
        if kind != .middle || draggingMiddle {
            input.moveVirtualPointer(by: delta)
            return
        }
        wheelIcon.advance(by: delta.height)
        remainder += delta.height
        if abs(point.x - startX) >= Self.wheelStep || abs(remainder) >= Self.wheelStep {
            // A swipe stays a swipe even if it returns to the starting point.
            cancelMiddleHold()
        }
        let ticks = Int(remainder / Self.wheelStep)
        if ticks != 0 {
            // Finger down maps to negative wheel units on the desktop.
            for _ in 0..<min(abs(ticks), 32) { input.scroll(ticks > 0 ? -1 : 1) }
            remainder -= CGFloat(ticks) * Self.wheelStep
        }
    }

    private func cancelMiddleHold() {
        middleHold?.cancel()
        middleHold = nil
    }

    override func touchesEnded(_ touches: Set<UITouch>, with event: UIEvent?) {
        guard let touch = trackedTouch, touches.contains(touch) else { return }
        if kind == .middle {
            updatePosition(touch.location(in: window))
            if middleHold != nil { input.setVirtualButton(.middle, down: true) }
        }
        cancelTracking()
    }

    override func touchesCancelled(_ touches: Set<UITouch>, with event: UIEvent?) { cancelTracking() }

    func cancelTracking() {
        cancelMiddleHold()
        if trackedTouch != nil { input.setVirtualButton(kind, down: false) }
        trackedTouch = nil
        draggingMiddle = false
        remainder = 0
    }

    override func accessibilityActivate() -> Bool {
        guard !isPressed else { return false }
        input.setVirtualButton(kind, down: true)
        input.setVirtualButton(kind, down: false)
        return true
    }
    override func accessibilityIncrement() {
        if kind == .middle { wheelIcon.advance(by: Self.wheelStep); input.scroll(-1) }
    }
    override func accessibilityDecrement() {
        if kind == .middle { wheelIcon.advance(by: -Self.wheelStep); input.scroll(1) }
    }
}

/// A clipped conveyor of wheel treads: follows touch movement and stops on lift.
private final class VirtualMouseWheelView: UIView {
    var strokeColor = MousePalette.ink { didSet { setNeedsDisplay() } }
    private var phase: CGFloat = 2
    private let pitch: CGFloat = 5

    init() {
        super.init(frame: .zero)
        isOpaque = false
        backgroundColor = .clear
    }
    required init?(coder: NSCoder) { fatalError("init(coder:) has not been implemented") }

    func advance(by distance: CGFloat) {
        phase = (phase + distance * 0.65).truncatingRemainder(dividingBy: pitch)
        setNeedsDisplay()
    }

    override func draw(_ rect: CGRect) {
        guard let context = UIGraphicsGetCurrentContext() else { return }
        UIBezierPath(roundedRect: bounds, cornerRadius: 2).addClip()
        context.setFillColor(strokeColor.cgColor)
        for index in -1...6 {
            let y = CGFloat(index) * pitch + phase
            context.fill(CGRect(x: 0, y: y, width: bounds.width, height: 1.5))
        }
    }
}
