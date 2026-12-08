import SwiftUI
import UIKit

/// The arrow tip and the video pixel underneath it share one normalized target.
struct VirtualMouseLayout {
    let target: CGPoint
    let targetBounds: CGRect
    let center: CGPoint
    let arrowOffset: CGSize
    let pan: CGSize

    init(video: CGRect, surface: CGRect, controls: CGSize, keyboard: CGRect?, target preferred: CGPoint?,
         fixedPicture: Bool = false, followsPointer: Bool = false, manualCenter: CGPoint? = nil,
         targetBounds: CGRect = RemoteMouseInput.desktopBounds) {
        self.targetBounds = targetBounds
        let size = VirtualMouseBar.size
        let height = VirtualMouseBar.pointerLift + size.height
        let maxX = max(0, controls.width - size.width - 8)
        let maxY = max(0, controls.height - height - 8)
        let initial = CGPoint(x: (maxX - 8 - video.minX) / video.width, y: (maxY - 16 - video.minY) / video.height)
        target = (preferred ?? initial).clamped(to: targetBounds)
        let projected = CGPoint(x: video.minX + target.x * video.width, y: video.minY + target.y * video.height)
        let preferredX = followsPointer ? projected.x : manualCenter.map { $0.x - size.width / 2 } ?? maxX
        let x = min(max(preferredX, 0), maxX)
        let lift = VirtualMouseBar.pointerLift
        let topPadding: CGFloat = followsPointer && !fixedPicture ? lift : 0
        let maxBarY = max(topPadding, controls.height - size.height - 8)
        let above = projected.y - height
        let preferredY = fixedPicture && projected.y + lift > maxBarY && above >= 0 ? above : projected.y + lift
        let desiredY = followsPointer ? preferredY : manualCenter.map { $0.y - size.height / 2 } ?? maxBarY
        var barY = min(max(desiredY, topPadding), maxBarY)
        if let keyboard, keyboard.intersects(CGRect(x: x, y: barY - topPadding, width: size.width, height: size.height + topPadding)) {
            barY = keyboard.minY >= size.height + topPadding + 6 ? keyboard.minY - size.height - 6
                : min(maxBarY, keyboard.maxY + 6 + topPadding)
        }
        center = CGPoint(x: x + size.width / 2, y: barY + size.height / 2)
        let displacement = CGSize(width: x - projected.x, height: barY - lift - projected.y)
        let desiredPan: CGSize
        if fixedPicture {
            desiredPan = .zero
        } else if followsPointer {
            desiredPan = displacement
        } else {
            // Moving the panel independently must not pan the video.
            let tipX = min(max(projected.x, 0), max(0, controls.width - 1))
            let tipY = min(max(projected.y, 0), max(0, controls.height - 1))
            desiredPan = CGSize(width: tipX - projected.x, height: tipY - projected.y)
        }
        pan = RemoteVideoGeometry.boundedPointerPan(desiredPan, video: video, surface: surface)
        arrowOffset = CGSize(width: pan.width - displacement.width, height: pan.height - displacement.height)
    }
}

struct VirtualMouseBar: View {
    static let size = CGSize(width: 140, height: 68)
    static let pointerLift: CGFloat = 24
    let input: RemoteMouseInput
    let shape: Int
    let bitmap: RemoteCursorBitmapView?
    let center: CGPoint
    let arrowOffset: CGSize
    let dragGrip: (CGSize) -> Void
    let finishGripDrag: (Bool) -> Void

    var body: some View {
        VirtualMouseControls(input: input, dragGrip: dragGrip, finishGripDrag: finishGripDrag)
            .frame(width: Self.size.width, height: Self.size.height)
            .reportPrivacyControlFrame()
            .background(Color.white, in: RoundedRectangle(cornerRadius: 18))
            .overlay(RoundedRectangle(cornerRadius: 18)
                .strokeBorder(Color(red: 212 / 255, green: 218 / 255, blue: 226 / 255), lineWidth: 0.5)
                .allowsHitTesting(false))
            .overlay(alignment: .topLeading) {
                if shape != 1, let bitmap {
                    bitmap
                        .offset(x: arrowOffset.width - bitmap.hotspot.x,
                                y: arrowOffset.height - Self.pointerLift - bitmap.hotspot.y)
                        .allowsHitTesting(false)
                } else if shape != 1 {
                    let scale: CGFloat = 4 / 3
                    let offset = RemoteCursorGlyph.hotspotOffset(for: shape)
                    RemoteCursorGlyph(shape: shape)
                        .scaleEffect(scale, anchor: .topLeading)
                        .offset(x: arrowOffset.width + (offset.x - 7.5) * scale,
                                y: arrowOffset.height - Self.pointerLift + (offset.y - 7.5) * scale)
                        .allowsHitTesting(false)
                }
            }
            .position(center)
            .environment(\.layoutDirection, .leftToRight)
    }
}

private struct VirtualMouseControls: UIViewRepresentable {
    let input: RemoteMouseInput
    let dragGrip: (CGSize) -> Void
    let finishGripDrag: (Bool) -> Void

    func makeUIView(context: Context) -> VirtualMouseBarView {
        VirtualMouseBarView(input: input)
    }

    func updateUIView(_ view: VirtualMouseBarView, context: Context) {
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
                VirtualMouseKey(kind: .wheel, input: input),
                VirtualMouseKey(kind: .right, input: input)]
        super.init(frame: .zero)
        isMultipleTouchEnabled = true
        gripLine.backgroundColor = .systemGray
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
        grip.frame = CGRect(x: 0, y: 0, width: bounds.width, height: 20)
        gripLine.frame = CGRect(x: grip.bounds.midX - 14, y: grip.bounds.midY - 1.5, width: 28, height: 3)
        let width = max(0, bounds.width - 8) / 3
        for (index, key) in keys.enumerated() {
            key.frame = CGRect(x: 4 + CGFloat(index) * width, y: grip.frame.maxY + 2,
                               width: width, height: max(0, bounds.height - grip.frame.height - 4))
        }
    }
}

private final class VirtualMouseGrip: UIView {
    var onDrag: ((CGSize) -> Void)?
    var onDragEnded: ((Bool) -> Void)?
    private var lastPoint: CGPoint?

    override func touchesBegan(_ touches: Set<UITouch>, with event: UIEvent?) {
        lastPoint = touches.first?.location(in: window)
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
    enum Kind { case left, wheel, right }
    private let kind: Kind
    private let input: RemoteMouseInput
    private let face = UIView()
    private let faceMask = CAShapeLayer()
    private let wheelIcon = VirtualMouseWheelView()
    private var trackedTouch: UITouch?
    private var lastPoint = CGPoint.zero
    private var remainder: CGFloat = 0

    init(kind: Kind, input: RemoteMouseInput) {
        self.kind = kind
        self.input = input
        super.init(frame: .zero)
        isMultipleTouchEnabled = false
        isAccessibilityElement = true
        accessibilityTraits = kind == .wheel ? [.adjustable] : [.button]
        accessibilityLabel = kind == .left ? NSLocalizedString("鼠标左键", comment: "") : kind == .right ? NSLocalizedString("鼠标右键", comment: "") : NSLocalizedString("鼠标滚轮", comment: "")
        accessibilityHint = kind == .wheel ? NSLocalizedString("上下滑动，可滑出按键范围", comment: "") : NSLocalizedString("按住并拖动，可滑出按键范围，松开结束拖拽", comment: "")
        face.isUserInteractionEnabled = false
        face.layer.mask = faceMask
        addSubview(face)
        wheelIcon.isHidden = kind != .wheel
        wheelIcon.isUserInteractionEnabled = false
        addSubview(wheelIcon)
        highlight(false)
    }

    required init?(coder: NSCoder) { fatalError("init(coder:) has not been implemented") }
    override func layoutSubviews() {
        super.layoutSubviews()
        // All three controls keep a 44 × 44 pt hit area; only the wheel's face
        // narrows to 18 pt. Empty gutters separate it from the two paddles.
        face.frame = kind == .wheel
            ? CGRect(x: (bounds.width - 18) / 2, y: (bounds.height - 30) / 2, width: 18, height: 30)
            : bounds.insetBy(dx: 1, dy: 2)
        let leftRadius: CGFloat = kind == .left ? 14 : 6
        let rightRadius: CGFloat = kind == .right ? 14 : 6
        faceMask.frame = face.bounds
        faceMask.path = facePath(in: face.bounds, leftRadius: leftRadius, rightRadius: rightRadius).cgPath
        wheelIcon.frame = face.frame.insetBy(dx: 3, dy: 3)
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
        remainder = 0
        highlight(true)
        if kind != .wheel { input.setVirtualButton(left: kind == .left, down: true) }
    }

    override func touchesMoved(_ touches: Set<UITouch>, with event: UIEvent?) {
        guard let touch = trackedTouch, touches.contains(touch) else { return }
        let point = touch.location(in: window)
        let delta = CGPoint(x: point.x - lastPoint.x, y: point.y - lastPoint.y)
        lastPoint = point
        if kind != .wheel {
            input.moveVirtualPointer(by: CGSize(width: delta.x, height: delta.y))
            return
        }
        wheelIcon.advance(by: delta.y)
        remainder += delta.y
        let ticks = Int(remainder / 10)
        if ticks != 0 {
            // UIKit keeps delivering this touch outside the 44 pt key. Finger
            // down maps to negative wheel units (scroll down) on the desktop.
            for _ in 0..<min(abs(ticks), 32) { input.scroll(ticks > 0 ? -1 : 1) }
            remainder -= CGFloat(ticks) * 10
        }
    }

    override func touchesEnded(_ touches: Set<UITouch>, with event: UIEvent?) {
        guard let touch = trackedTouch, touches.contains(touch) else { return }
        cancelTracking()
    }

    override func touchesCancelled(_ touches: Set<UITouch>, with event: UIEvent?) { cancelTracking() }

    func cancelTracking() {
        if trackedTouch != nil, kind != .wheel {
            input.setVirtualButton(left: kind == .left, down: false)
        }
        trackedTouch = nil
        remainder = 0
        highlight(false)
    }

    override func accessibilityActivate() -> Bool {
        if kind == .wheel { accessibilityIncrement() }
        else {
            input.setVirtualButton(left: kind == .left, down: true)
            input.setVirtualButton(left: kind == .left, down: false)
        }
        return true
    }
    override func accessibilityIncrement() {
        if kind == .wheel { wheelIcon.advance(by: 10); input.scroll(-1) }
    }
    override func accessibilityDecrement() {
        if kind == .wheel { wheelIcon.advance(by: -10); input.scroll(1) }
    }

    private func highlight(_ pressed: Bool) {
        face.backgroundColor = pressed ? UIColor(red: 46 / 255, green: 122 / 255, blue: 219 / 255, alpha: 1)
            : UIColor(red: 237 / 255, green: 240 / 255, blue: 244 / 255, alpha: 1)
        wheelIcon.strokeColor = pressed ? .white
            : UIColor(red: 48 / 255, green: 54 / 255, blue: 64 / 255, alpha: 0.72)
    }
}

/// A clipped conveyor of wheel treads: follows touch movement and stops on lift.
private final class VirtualMouseWheelView: UIView {
    var strokeColor = UIColor.black { didSet { setNeedsDisplay() } }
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
