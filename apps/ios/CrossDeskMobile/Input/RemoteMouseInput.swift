import Foundation
import Combine

struct RemoteScrollAccumulator {
    private var x: CGFloat = 0
    private var y: CGFloat = 0

    mutating func consume(_ delta: CGPoint) -> (x: Int, y: Int) {
        guard delta.x.isFinite, delta.y.isFinite else { return (0, 0) }
        x = min(max(x + delta.x, -120), 120)
        y = min(max(y + delta.y, -120), 120)
        let steps = (x: Int(x), y: Int(y))
        x -= CGFloat(steps.x)
        y -= CGFloat(steps.y)
        return steps
    }
}

/// Shared by the video surface and the virtual buttons. Coordinates always
/// use normalized desktop coordinates.
final class RemoteMouseInput: ObservableObject {
    @Published var virtualPointer: CGPoint?
    @Published var isUsingHardwarePointer = false
    var send: ((Float, Float, Int, Int) -> Void)?
    var cancelSurfaceInput: (() -> Void)?
    var didCancel: (() -> Void)?
    var viewportSize = CGSize(width: 0, height: 0)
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

    func setUsingHardwarePointer(_ active: Bool) {
        if isUsingHardwarePointer != active { isUsingHardwarePointer = active }
    }

    var hasVirtualButton: Bool { virtualLeft || virtualRight }

    func position(x: Float, y: Float) {
        self.x = min(max(x, 0), 1)
        self.y = min(max(y, 0), 1)
    }

    func aimVirtualPointer() {
        guard let point = virtualPointer else { return }
        setUsingHardwarePointer(false)
        position(x: Float(point.x), y: Float(point.y))
    }

    func moveVirtualPointer(by delta: CGSize, sendMove: Bool = true) {
        guard let point = virtualPointer, viewportSize.width > 0, viewportSize.height > 0 else { return }
        virtualPointer = CGPoint(x: min(max(point.x + delta.width / viewportSize.width, 0), 1),
                                 y: min(max(point.y + delta.height / viewportSize.height, 0), 1))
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

    func releaseAll() {
        setHardwareButtons(0)
        setGestureLeft(false)
        setVirtualButton(left: true, down: false)
        setVirtualButton(left: false, down: false)
        revision &+= 1
        cancelSurfaceInput?()
        didCancel?()
    }

    private func emit(_ flag: Int, wheel: Int = 0) { send?(x, y, flag, wheel) }
}
