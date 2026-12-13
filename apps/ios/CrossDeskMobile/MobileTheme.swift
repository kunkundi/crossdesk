import SwiftUI
import UIKit

enum ThemeMode: String, CaseIterable {
    static let preference = "themeMode"
    case system, light, dark

    var scheme: ColorScheme? {
        switch self {
        case .system: return nil
        case .light: return .light
        case .dark: return .dark
        }
    }

    var title: String {
        switch self {
        case .system: return NSLocalizedString("跟随系统主题", comment: "")
        case .light: return NSLocalizedString("亮色", comment: "")
        case .dark: return NSLocalizedString("暗色", comment: "")
        }
    }
}

// Dynamic UIColors also update existing UIKit controls inside SwiftUI sheets.
enum MobileTheme {
    static func adaptive(_ light: UIColor, _ rgb: UInt32, lightOpacity: CGFloat = 1) -> UIColor {
        let dark = UIColor(red: CGFloat(rgb >> 16) / 255,
                           green: CGFloat((rgb >> 8) & 255) / 255,
                           blue: CGFloat(rgb & 255) / 255, alpha: 1)
        return UIColor { traits in
            if traits.userInterfaceStyle == .dark { return dark }
            let resolved = light.resolvedColor(with: traits)
            if lightOpacity == 1 { return resolved }
            return resolved.withAlphaComponent(resolved.cgColor.alpha * lightOpacity)
        }
    }

    static let canvas = Color(uiColor: adaptive(.systemGroupedBackground, 0x18191B))
    static let surface = Color(uiColor: adaptive(.secondarySystemGroupedBackground, 0x232427))
    static let document = adaptive(.systemBackground, 0x232427)
    static let input = Color(uiColor: adaptive(.systemGroupedBackground, 0x2D2F33))
    static let focusedInput = Color(uiColor: adaptive(.systemGroupedBackground, 0x292C32))
    static let ink = Color(uiColor: adaptive(.label, 0xECEDEF))
    static let secondary = Color(uiColor: adaptive(.secondaryLabel, 0xB2B5BD))
    static let accent = Color(uiColor: adaptive(.systemBlue, 0x82ADFF))
    static let primaryFill = adaptive(.systemBlue, 0x3567DB)
    static let success = Color(uiColor: adaptive(.systemGreen, 0x9AE1BC))
    static let warning = Color(uiColor: adaptive(.systemOrange, 0xFFDA9F))
    static let error = Color(uiColor: adaptive(.systemRed, 0xFF9799))
    static let separator = Color(uiColor: adaptive(.separator, 0x393B40))
    static let placeholder = Color(uiColor: adaptive(.placeholderText, 0xADB1BA))
    static let switchOn = Color(uiColor: adaptive(.darkGray, 0x3567DB))
    static let switchOff = Color(uiColor: adaptive(.systemGray4, 0x393B40))
    static let badge = Color(uiColor: adaptive(.secondarySystemBackground, 0x303236))
    static let passwordInput = Color(uiColor: adaptive(.secondarySystemGroupedBackground, 0x2D2F33))

    static func edge(_ lightOpacity: CGFloat) -> Color {
        Color(uiColor: adaptive(.separator, 0x393B40, lightOpacity: lightOpacity))
    }

    @MainActor static func configureSegments() {
        let control = UISegmentedControl.appearance()
        control.selectedSegmentTintColor = adaptive(.white, 0x3567DB)
        control.setTitleTextAttributes([.foregroundColor: adaptive(.label, 0xFFFFFF)], for: .selected)
        control.setTitleTextAttributes([.foregroundColor: adaptive(.label, 0xB2B5BD)], for: .normal)
    }
}

extension View {
    func mobileListBackground() -> some View {
        scrollContentBackground(.hidden)
            .background(MobileTheme.canvas.ignoresSafeArea())
    }
}
