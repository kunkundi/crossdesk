import Foundation

/// Key chord sent for an Apple Pencil gesture in pen tablet mode.
struct PencilShortcut: Equatable {
    /// Windows virtual-key code; 0 disables the shortcut.
    var key: UInt
    var modifiers: [UInt]

    static let none = PencilShortcut(key: 0, modifiers: [])
    static let undo = PencilShortcut(key: 90, modifiers: [17])
    static let redo = PencilShortcut(key: 89, modifiers: [17])
    static let presets: [(String, PencilShortcut)] = [
        ("撤销 (Ctrl + Z)", .undo),
        ("重做 (Ctrl + Y)", .redo),
        ("重做 (Ctrl + Shift + Z)", PencilShortcut(key: 90, modifiers: [17, 16])),
        ("切换画笔/橡皮擦 (E)", PencilShortcut(key: 69, modifiers: [])),
        ("无操作", .none),
    ]

    /// Where each gesture keeps its chord. The double-tap key predates the
    /// squeeze setting and must not change, or saved choices would be lost.
    enum Gesture: CaseIterable {
        case doubleTap
        case squeeze

        var defaultsKey: String {
            switch self {
            case .doubleTap: return "crossdesk.mobile.pencil-double-tap"
            case .squeeze: return "crossdesk.mobile.pencil-squeeze"
            }
        }

        var defaultShortcut: PencilShortcut {
            switch self {
            case .doubleTap: return .undo
            case .squeeze: return .none
            }
        }
    }

    var isEnabled: Bool { key != 0 }
    var title: String {
        guard isEnabled else { return NSLocalizedString("无操作", comment: "") }
        return (RemoteShortcut.modifierKeys.filter(modifiers.contains)
            .map { RemoteShortcut.modifierName($0, platform: "windows") } +
            [RemoteShortcut.keyName(key, platform: "windows")]).joined(separator: " + ")
    }

    static func saved(for gesture: Gesture, defaults: UserDefaults = .standard) -> PencilShortcut {
        guard let value = defaults.string(forKey: gesture.defaultsKey) else {
            return gesture.defaultShortcut
        }
        let codes = value.split(separator: ",").compactMap { UInt($0) }
        guard let key = codes.first else { return .none }
        let shortcut = PencilShortcut(key: key, modifiers: Array(codes.dropFirst()))
        return shortcut.valid ? shortcut : gesture.defaultShortcut
    }

    var valid: Bool {
        key == 0 || (RemoteShortcut.keys.contains(key) && modifiers.count <= 3 &&
                     modifiers.allSatisfy([17, 16, 18].contains))
    }

    func save(for gesture: Gesture, defaults: UserDefaults = .standard) {
        let codes = isEnabled ? [key] + modifiers : [0]
        defaults.set(codes.map(String.init).joined(separator: ","), forKey: gesture.defaultsKey)
    }
}
