import Foundation

/// Decides when to tell the user that Apple Pencil works as a pen tablet.
/// iPadOS has no public "pencil picked up" event, so the first hover or
/// contact of a connection stands in for it, and so does the first one after
/// the pencil has been idle for a while.
struct PencilActivityNotice {
    /// Pencil idle time after which the next use shows the notice again.
    static let idleInterval: TimeInterval = 5 * 60
    /// How long the notice stays on screen before fading out.
    static let displayDuration: TimeInterval = 4

    private var lastActivity: TimeInterval?

    /// Records Pencil activity at `time` (seconds, monotonic) and returns
    /// whether the notice should be shown. Activity while native pen input
    /// is off is ignored entirely, so turning it on later still shows it.
    mutating func activity(at time: TimeInterval, nativePenActive: Bool) -> Bool {
        guard nativePenActive else { return false }
        defer { self.lastActivity = time }
        guard let last = lastActivity else { return true }
        return time - last >= Self.idleInterval
    }

    /// Starts over for a new connection or host.
    mutating func reset() {
        lastActivity = nil
    }
}
