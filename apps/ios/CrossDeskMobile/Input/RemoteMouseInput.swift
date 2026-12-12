import Foundation
import Combine
import CoreGraphics

struct PhysicalScrollDelta {
    let dx: Int
    let dy: Int
    let remainder: CGPoint

    init(translation: CGPoint, discrete: Bool, invertMouseWheel: Bool) {
        func ticks(_ distance: CGFloat) -> Int {
            let whole = Int(distance / 12)
            if discrete && whole == 0 && distance != 0 { return distance > 0 ? 1 : -1 }
            return whole
        }
        dx = ticks(-translation.x)
        let vertical = ticks(translation.y)
        // UIKit reports wheel ticks as discrete and trackpad gestures as continuous.
        dy = discrete && invertMouseWheel ? -vertical : vertical
        remainder = discrete ? .zero : CGPoint(x: translation.x + CGFloat(dx) * 12,
                                                y: translation.y - CGFloat(vertical) * 12)
    }
}

extension CGPoint {
    func clamped(to bounds: CGRect) -> CGPoint {
        CGPoint(x: min(max(x, bounds.minX), bounds.maxX),
                y: min(max(y, bounds.minY), bounds.maxY))
    }
}

/// Shared by the video surface and the virtual buttons. Coordinates always
/// use normalized desktop coordinates.
@MainActor final class RemoteMouseInput: ObservableObject {
    nonisolated static let desktopBounds = CGRect(x: 0, y: 0, width: 1, height: 1)
    private var virtualPointerBounds = desktopBounds
    @Published private var placedVirtualPointer: CGPoint?
    private var initialVirtualPointer: CGPoint?
    var virtualPointer: CGPoint? {
        get { touchSurface?.fixedPointerTarget ?? placedVirtualPointer ?? initialVirtualPointer }
        set { placedVirtualPointer = newValue }
    }
    @Published var showsHardwareCursor = false
    var send: ((Float, Float, Int, Int) -> Void)?
    weak var touchSurface: RemoteTouchSurface?
    var didCancel: (() -> Void)?
    var viewportSize = CGSize(width: 0, height: 0)
    var lastPrimaryInput: CGPoint?
    private(set) var x: Float = 0.5
    private(set) var y: Float = 0.5
    private(set) var revision: UInt64 = 0
    private var gestureLeft = false
    private var virtualLeft = false
    private var virtualRight = false
    private(set) var hardwareButtons: Int = 0
    private var buttons: Int {
        hardwareButtons | (gestureLeft || virtualLeft ? 1 : 0) | (virtualRight ? 2 : 0)
    }

    private func sendChanges(from previous: Int) {
        let changed = previous ^ buttons
        if changed & buttons & 1 != 0 {
            lastPrimaryInput = CGPoint(x: CGFloat(x), y: CGFloat(y))
        }
        for index in 0..<3 {
            let bit = 1 << index
            if changed & bit != 0 { emit(index * 2 + (buttons & bit != 0 ? 1 : 2)) }
        }
    }

    func setHardwareButtons(_ mask: Int) {
        let previous = buttons
        hardwareButtons = mask & 7
        sendChanges(from: previous)
    }

    var hasVirtualButton: Bool { virtualLeft || virtualRight }

    func position(x: Float, y: Float) {
        self.x = min(max(x, 0), 1)
        self.y = min(max(y, 0), 1)
    }

    func aimVirtualPointer() {
        guard let point = virtualPointer else { return }
        if showsHardwareCursor { showsHardwareCursor = false }
        position(x: Float(point.x), y: Float(point.y))
    }

    func setVirtualPointerBounds(_ bounds: CGRect, initial: CGPoint) {
        virtualPointerBounds = bounds
        initialVirtualPointer = initial.clamped(to: bounds)
        if let placedVirtualPointer {
            let point = placedVirtualPointer.clamped(to: bounds)
            if point != placedVirtualPointer { virtualPointer = point }
        }
    }

    func moveVirtualPointer(by delta: CGSize, sendMove: Bool = true) {
        if let surface = touchSurface, surface.fixedMousePointer {
            surface.panFromFixedPointer(delta)
        } else {
            guard let point = virtualPointer, viewportSize.width > 0, viewportSize.height > 0 else { return }
            virtualPointer = CGPoint(x: point.x + delta.width / viewportSize.width,
                                     y: point.y + delta.height / viewportSize.height).clamped(to: virtualPointerBounds)
        }
        aimVirtualPointer()
        if sendMove { emit(0) }
    }

    func setGestureLeft(_ down: Bool) {
        guard !(down && hasVirtualButton), gestureLeft != down else { return }
        let previous = buttons
        gestureLeft = down
        sendChanges(from: previous)
    }

    func setVirtualButton(left: Bool, down: Bool) {
        guard (left ? virtualLeft : virtualRight) != down else { return }
        if down {
            setGestureLeft(false)
            revision &+= 1
        }
        aimVirtualPointer()
        let previous = buttons
        if left { virtualLeft = down } else { virtualRight = down }
        sendChanges(from: previous)
    }

    func clickRight() {
        guard buttons & 2 == 0 else { return }
        emit(3)
        emit(4)
    }

    func scroll(_ direction: Int) {
        guard direction != 0 else { return }
        aimVirtualPointer()
        emit(0)
        emit(7, wheel: direction > 0 ? 1 : -1)
    }

    @MainActor func releaseAll() {
        setHardwareButtons(0)
        setGestureLeft(false)
        setVirtualButton(left: true, down: false)
        setVirtualButton(left: false, down: false)
        revision &+= 1
        touchSurface?.cancelInput()
        didCancel?()
    }

    private func emit(_ flag: Int, wheel: Int = 0) { send?(x, y, flag, wheel) }
}
