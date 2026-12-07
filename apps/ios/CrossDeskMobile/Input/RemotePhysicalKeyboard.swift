import UIKit

/// UIKit identifies physical keys by USB HID usage. Remote desktops expect Windows virtual keys.
final class RemotePhysicalKeyboard {
    var send: ((UInt, Bool) -> Void)?
    private var held: [UIKeyboardHIDUsage: UInt] = [:]

    private var localPresses: Set<UIKeyboardHIDUsage> = []
    var shortcutHeld: Bool { held.values.contains { [0x11, 0x12, 0x5B].contains($0) } }

    // Keep the owner chosen on key-down through repeats and key-up, even if a modifier changes.
    func usesLocalLayout(_ usage: UIKeyboardHIDUsage, flags: UIKeyModifierFlags, characters: String,
                         base: String, composing: Bool, down: Bool) -> Bool {
        if !down { return localPresses.remove(usage) != nil }
        if localPresses.contains(usage) { return true }
        guard held[usage] == nil, flags.intersection([.command, .control]).isEmpty,
              !held.values.contains(0x11), !held.values.contains(0x5B) else { return false }
        switch usage.rawValue {
        case 0x04...0x27, 0x2C...0x38, 0x64, 0x87...0x8C:
            if flags.contains(.alternate) && !characters.isEmpty && characters == base { return false }
        case 0x28...0x2A, 0x4F...0x52:
            guard composing else { return false }
        default: return false
        }
        localPresses.insert(usage)
        return true
    }

    @discardableResult
    func update(_ usage: UIKeyboardHIDUsage, down: Bool) -> Bool {
        guard let code = Self.windowsCode(usage) else { return false }
        if down {
            let previouslyHeld = held.values.contains(code)
            let repeatPress = held.updateValue(code, forKey: usage) != nil
            if !previouslyHeld || repeatPress { send?(code, true) }
        } else if held.removeValue(forKey: usage) != nil && !held.values.contains(code) {
            send?(code, false)
        }
        return true
    }

    func releaseAll() {
        for code in Set(held.values) { send?(code, false) }
        held.removeAll()
        localPresses.removeAll()
    }

    private static func windowsCode(_ usage: UIKeyboardHIDUsage) -> UInt? {
        let raw = UInt(usage.rawValue)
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
        case .keyboardLeftControl, .keyboardRightControl: return 0x11
        case .keyboardLeftShift, .keyboardRightShift: return 0x10
        case .keyboardLeftAlt, .keyboardRightAlt: return 0x12
        case .keyboardLeftGUI, .keyboardRightGUI: return 0x5B
        default: return nil
        }
    }
}
