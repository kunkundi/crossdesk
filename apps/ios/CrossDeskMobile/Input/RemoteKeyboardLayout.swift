import CoreGraphics

enum RemoteKeyboardMetrics {
    static let barHeight: CGFloat = 44
    static let keySpacing: CGFloat = 5
    static let rowSpacing: CGFloat = 6
    static let cornerRadius: CGFloat = 7
    static let panelPadding: CGFloat = 6
    static let tabHeight: CGFloat = 36

    // Allow 44 points per key in the 16-unit PC layout and room for
    // Esc and F1–F12 between the two ends of the toolbar.
    static let fullKeyboardWidth: CGFloat = 820

    static func panelSize(in container: CGSize, bottomInset: CGFloat, isPad: Bool,
                          nativeHeight: @autoclosure () -> CGFloat) -> CGSize {
        let width = isPad ? container.width : min(780, container.width)
        // Floating keyboards have no docked height. Keep both iPad panels
        // the same size regardless of the last full-width input method.
        let height = isPad ? padHeight(width: width, bottomInset: bottomInset) : nativeHeight()
        return CGSize(width: max(0, width), height: min(container.height, height))
    }

    private static func padHeight(width: CGFloat, bottomInset: CGFloat) -> CGFloat {
        // Leave room for both legends on a number key. The paged layout
        // also needs tabs and a second row of function keys.
        let full = width >= fullKeyboardWidth
        let rows: CGFloat = full ? 5 : 6
        let keybed = rows * 40 + (rows - 1) * rowSpacing + 2 * panelPadding
        return barHeight + (full ? 0 : tabHeight) + keybed + bottomInset
    }
}

enum RemoteKeyboardMode {
    case system
    case computer
    case shortcuts

    func followsInput(isPad: Bool, fixedPicture: Bool, nativeTouch: Bool) -> Bool {
        // Native touch sends pan gestures to the host. On iPad, switching
        // typing keyboards must not remove the only way to reveal the input.
        !fixedPicture || (nativeTouch && (self == .system || (isPad && self == .computer)))
    }
}

enum KeyboardViewport {
    case holdLift(CGFloat)
    case followInput(CGPoint?)
    case panAtFit(hiddenVideoFraction: CGFloat)
    case keepViewport

    mutating func updateInputForSwitch(_ point: CGPoint?) {
        // Tapping another field with the floating keyboard open changes the
        // anchor. A user-controlled pan or pinch still owns the viewport.
        if case .followInput = self { self = .followInput(point) }
    }

    func lift(video: CGRect, surfaceSize: CGSize, coveredFrames: [CGRect],
              atFit: Bool, followsInput: Bool) -> CGFloat {
        switch self {
        case .keepViewport: return 0
        case .holdLift(let lift): return lift
        case .panAtFit(let hiddenVideoFraction):
            guard atFit else { return 0 }
            return max(0, Self.fittedPanLimit(video: video, coveredFrames: coveredFrames)
                - hiddenVideoFraction * video.height)
        case .followInput(let anchor):
            // A host app may already have focus before the first tap. At fit scale its
            // bottom row is reachable without jumping to a different part of a zoomed desktop.
            guard followsInput, !coveredFrames.isEmpty, anchor != nil || atFit else { return 0 }
            return Self.keyboardLift(anchor: anchor ?? CGPoint(x: 0.5, y: 1), video: video,
                                     surfaceSize: surfaceSize, coveredFrames: coveredFrames, atFit: atFit)
        }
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

    static func fittedPanLimit(video: CGRect, coveredFrames: [CGRect]) -> CGFloat {
        guard let top = keyboardTop(over: video, coveredFrames: coveredFrames) else { return 0 }
        return max(0, video.maxY - inputRowY(above: top))
    }

    private static func keyboardLift(anchor: CGPoint, video: CGRect, surfaceSize: CGSize,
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
}
