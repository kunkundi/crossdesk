import UIKit

extension UIKeyboardHIDUsage {
    var isDeleteKey: Bool { self == .keyboardDeleteOrBackspace || self == .keyboardDeleteForward }
}

/// Both keyboards send the first delete immediately and repeat only while held.
final class RemoteDeleteRepeat {
    let code: UInt
    private let task: Task<Void, Never>

    init(code: UInt, action: @escaping @MainActor () -> Void) {
        self.code = code
        task = Task { @MainActor in
            try? await Task.sleep(nanoseconds: 400_000_000)
            while !Task.isCancelled {
                action()
                try? await Task.sleep(nanoseconds: 60_000_000)
            }
        }
    }

    func cancel() { task.cancel() }
    deinit { task.cancel() }
}

/// UIKit identifies physical keys by USB HID usage. Remote desktops expect Windows virtual keys.
@MainActor
final class RemotePhysicalKeyboard {
    var send: ((UInt, Bool) -> Void)?
    var swapCtrlAndCommand = false
    private var held: [UIKeyboardHIDUsage: UInt] = [:]
    private var deleteRepeat: RemoteDeleteRepeat?

    private func family(_ code: UInt) -> UInt {
        if (0xA0...0xA5).contains(code) { return 0x10 + (code - 0xA0) / 2 }
        return code == 0x5C ? 0x5B : code
    }

    var shortcutHeld: Bool { held.values.contains { [0x11, 0x12, 0x5B].contains(family($0)) } }

    // Both the video surface and the system keyboard's text field can own focus.
    // Route a release to the original owner even if the host changed input methods.
    func unhandledPresses(_ presses: Set<UIPress>, down: Bool,
                          allowNewPress: (UIKey) -> Bool = { _ in true }) -> Set<UIPress> {
        var remaining = presses
        // UIKit can deliver a chord in one set. Send modifiers first on press and last on release.
        for modifier in [down, !down] {
            for press in presses {
                guard let key = press.key,
                      (0xE0...0xE7).contains(key.keyCode.rawValue) == modifier,
                      held[key.keyCode] != nil || (down && allowNewPress(key)) else { continue }
                if update(key.keyCode, down: down) { remaining.remove(press) }
            }
        }
        // Typing can resume through the local IME without calling update.
        if down && !remaining.isEmpty { deleteRepeat = nil }
        return remaining
    }

    @discardableResult
    func update(_ usage: UIKeyboardHIDUsage, down: Bool) -> Bool {
        guard let code = held[usage] ?? windowsCode(usage) else { return false }
        if down {
            // UIKit may deliver only the initial press. Use one repeat source
            // for plain delete keys and stop as soon as another key is pressed.
            if deleteRepeat?.code == code { return true }
            deleteRepeat = nil
            let previouslyHeld = held.values.contains(code)
            let repeatPress = held.updateValue(code, forKey: usage) != nil
            if !repeatPress, held.count == 1, usage.isDeleteKey, !mapped(usage) {
                deleteRepeat = RemoteDeleteRepeat(code: code) { [weak self] in
                    self?.send?(code, true)
                }
            }
            if !previouslyHeld || repeatPress { send?(code, true) }
        } else if held.removeValue(forKey: usage) != nil && !held.values.contains(code) {
            if deleteRepeat?.code == code { deleteRepeat = nil }
            send?(code, false)
        }
        return true
    }

    func releaseAll() {
        deleteRepeat = nil
        for code in Set(held.values) { send?(code, false) }
        held.removeAll()
    }

    // Keep both modifiers on the same mapping until the last one is released,
    // even if the preference or host platform changes during a shortcut.
    private var swapForCurrentChord: Bool {
        if let control = held[.keyboardLeftControl] ?? held[.keyboardRightControl] {
            return control == 0x5B
        }
        if let command = held[.keyboardLeftGUI] ?? held[.keyboardRightGUI] {
            return command == 0x11
        }
        return swapCtrlAndCommand
    }

    var mappedTypingKeys = Set<Int>()
    var mappedShortcuts = Set<Int>()

    func mapped(_ usage: UIKeyboardHIDUsage) -> Bool {
        guard !mappedTypingKeys.isEmpty, let code = windowsCode(usage) else { return false }
        if held.values.contains(where: { mappedShortcuts.contains(Int($0)) }) { return true }
        var mask = 0
        for (bit, key) in [17, 16, 18, 91].enumerated() {
            if held.values.contains(where: { family($0) == UInt(key) }) { mask |= 1 << bit }
        }
        return mappedTypingKeys.contains(Int(code)) || mappedTypingKeys.contains(Int(code) | (mask << 16))
    }

    func windowsCode(_ usage: UIKeyboardHIDUsage) -> UInt? {
        let raw = UInt(usage.rawValue)
        // Preserve both sides until the shared mapper has selected a rule.
        if !mappedTypingKeys.isEmpty && (0xE0...0xE7).contains(raw) {
            let sides: [UInt] = [0xA2, 0xA0, 0xA4, 0x5B, 0xA3, 0xA1, 0xA5, 0x5C]
            return sides[Int(raw - 0xE0)]
        }
        switch raw {
        case 0x04...0x1D: return 0x41 + raw - 0x04 // A–Z
        case 0x1E...0x26: return 0x31 + raw - 0x1E // 1–9
        case 0x3A...0x45: return 0x70 + raw - 0x3A // F1–F12
        case 0x68...0x73: return 0x7C + raw - 0x68 // F13–F24
        case 0x59...0x61: return 0x61 + raw - 0x59 // Keypad 1–9
        default: break
        }
        switch usage {
        case .keyboard0: return 0x30
        case .keypad0: return 0x60
        case .keyboardReturnOrEnter, .keypadEnter: return 0x0D
        case .keyboardEscape: return 0x1B
        case .keyboardDeleteOrBackspace: return 0x08
        case .keyboardTab: return 0x09
        case .keyboardSpacebar: return 0x20
        case .keyboardHyphen: return 0xBD
        case .keyboardEqualSign, .keypadEqualSign: return 0xBB
        case .keyboardOpenBracket: return 0xDB
        case .keyboardCloseBracket: return 0xDD
        case .keyboardBackslash, .keyboardNonUSPound: return 0xDC
        case .keyboardNonUSBackslash: return 0xE2
        case .keyboardSemicolon: return 0xBA
        case .keyboardQuote: return 0xDE
        case .keyboardGraveAccentAndTilde: return 0xC0
        case .keyboardComma: return 0xBC
        case .keyboardPeriod: return 0xBE
        case .keyboardSlash: return 0xBF
        case .keyboardCapsLock: return 0x14
        case .keyboardPrintScreen: return 0x2C
        case .keyboardScrollLock: return 0x91
        case .keyboardPause: return 0x13
        case .keyboardInsert: return 0x2D
        case .keyboardHome: return 0x24
        case .keyboardPageUp: return 0x21
        case .keyboardDeleteForward: return 0x2E
        case .keyboardEnd: return 0x23
        case .keyboardPageDown: return 0x22
        case .keyboardRightArrow: return 0x27
        case .keyboardLeftArrow: return 0x25
        case .keyboardDownArrow: return 0x28
        case .keyboardUpArrow: return 0x26
        case .keypadNumLock: return 0x90
        case .keypadSlash: return 0x6F
        case .keypadAsterisk: return 0x6A
        case .keypadHyphen: return 0x6D
        case .keypadPlus: return 0x6B
        case .keypadPeriod: return 0x6E
        case .keyboardApplication: return 0x5D
        case .keyboardLeftControl, .keyboardRightControl: return swapForCurrentChord ? 0x5B : 0x11
        case .keyboardLeftShift, .keyboardRightShift: return 0x10
        case .keyboardLeftAlt, .keyboardRightAlt: return 0x12
        case .keyboardLeftGUI, .keyboardRightGUI: return swapForCurrentChord ? 0x11 : 0x5B
        default: return nil
        }
    }
}
