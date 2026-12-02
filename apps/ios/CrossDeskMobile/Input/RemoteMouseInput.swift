import Foundation
import Combine

/// Shared by the video surface and the virtual buttons. Coordinates always
/// use normalized desktop coordinates.
final class RemoteMouseInput: ObservableObject {
    @Published var virtualPointer: CGPoint?
    @Published var showsHardwareCursor = false
    var send: ((Float, Float, Int, Int) -> Void)?
    var cancelSurfaceInput: (() -> Void)?
    var didCancel: (() -> Void)?
    var viewportSize = CGSize(width: 0, height: 0)
    /// Native Apple Pencil input, released together with the mouse buttons.
    let pen = RemotePenInput()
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
        pen.cancel()
        cancelSurfaceInput?()
        didCancel?()
    }

    private func emit(_ flag: Int, wheel: Int = 0) { send?(x, y, flag, wheel) }
}

/// Apple Pencil state sent to hosts with native pen input. Each message is a
/// complete state, so the host can recover from any lost or reordered batch.
final class RemotePenInput {
    /// Fingers stay disabled this long after the pen lifts so a resting palm
    /// cannot click, scroll or zoom right after a stroke.
    static let palmRejectionInterval: TimeInterval = 0.3
    /// The host ends a stroke after one second without input; refresh a pen
    /// that is held still well within that.
    static let keepAliveInterval: TimeInterval = 0.1
    static let maximumBatch = 32

    var send: (([CrossDeskPenSample]) -> Void)?
    var onDoubleTap: (() -> Void)?
    /// Apple Pencil Pro squeeze (iPadOS 17.5 and later).
    var onSqueeze: (() -> Void)?
    /// Pencil hover or contact; used to show the pen tablet notice.
    var onActivity: (() -> Void)?
    private(set) var inRange = false
    private(set) var inContact = false
    private var last: CrossDeskPenSample?
    /// The current in-range state, nil while the pen is away.
    var lastSample: CrossDeskPenSample? { last }
    private var lastActive: TimeInterval = 0
    private var keepAlive: Timer?
    private var lastSent: TimeInterval = 0

    deinit { keepAlive?.invalidate() }

    /// Whether finger gestures must be ignored for palm rejection.
    var suppressesFingers: Bool {
        inRange || ProcessInfo.processInfo.systemUptime - lastActive < Self.palmRejectionInterval
    }

    /// Sends samples oldest first; the last one defines the current state.
    func update(_ samples: [CrossDeskPenSample]) {
        guard let final = samples.last else { return }
        // Wire batches hold at most 32 samples; split a long stall into
        // several ordered batches instead of dropping stroke detail.
        var start = 0
        while start < samples.count {
            let end = min(start + Self.maximumBatch, samples.count)
            emit(Array(samples[start..<end]))
            start = end
        }
        apply(final)
    }

    /// Ends the interaction without completing it (disconnect, display
    /// switch, rotation, system gesture).
    func cancel() {
        guard inRange, var sample = last else { return }
        sample.flags = CrossDeskPenFlags.canceled.rawValue
        sample.timeMicros = Self.now()
        emit([sample])
        apply(sample)
    }

    static func now() -> UInt32 {
        UInt32(truncatingIfNeeded: Int64(ProcessInfo.processInfo.systemUptime * 1_000_000))
    }

    private func emit(_ samples: [CrossDeskPenSample]) {
        lastSent = ProcessInfo.processInfo.systemUptime
        send?(samples)
    }

    private func apply(_ sample: CrossDeskPenSample) {
        let flags = CrossDeskPenFlags(rawValue: sample.flags)
        let range = flags.contains(.inRange) && !flags.contains(.canceled)
        if inRange || range { lastActive = ProcessInfo.processInfo.systemUptime }
        inRange = range
        inContact = range && flags.contains(.inContact)
        last = range ? sample : nil
        if range { startKeepAlive() } else { stopKeepAlive() }
    }

    private func startKeepAlive() {
        guard keepAlive == nil else { return }
        let timer = Timer(timeInterval: Self.keepAliveInterval, repeats: true) { [weak self] _ in
            guard let self, self.inRange, var sample = self.last,
                  ProcessInfo.processInfo.systemUptime - self.lastSent >= Self.keepAliveInterval * 0.8
            else { return }
            sample.timeMicros = Self.now()
            self.emit([sample])
        }
        RunLoop.main.add(timer, forMode: .common)
        keepAlive = timer
    }

    private func stopKeepAlive() {
        keepAlive?.invalidate()
        keepAlive = nil
    }
}
