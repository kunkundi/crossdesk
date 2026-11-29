import SwiftUI
import UIKit

struct GamePadView: UIViewRepresentable {
    let bridge: CrossDeskRTCBridge

    func makeUIView(context: Context) -> GamePadSurface {
        let view = GamePadSurface()
        view.send = { control, x, y, binding in
            bridge.gameControl(control, x: Float(x), y: Float(y), binding: binding)
        }
        return view
    }

    func updateUIView(_ view: GamePadSurface, context: Context) {}
    static func dismantleUIView(_ view: GamePadSurface, coordinator: ()) { view.releaseInput() }
}

final class GamePadSurface: UIView {
    private enum Control: Int, CaseIterable {
        case stick = 1
        case look, fire, aim, primary, secondary
    }
    private static let choices: [(String, Int)] = (RemoteShortcut.keys + [16, 17, 18]).map { code in
        let name = RemoteShortcut.keyName(code, platform: "windows")
        return (name.isEmpty ? RemoteShortcut.modifierName(code, platform: "windows") : name, Int(code))
    }
    var send: ((Int, CGFloat, CGFloat, Int) -> Void)?
    private var owners = [Control: UITouch]()
    private var stick = CGPoint.zero
    private var lastPoint = [Control: CGPoint]()
    private var previousSize = CGSize.zero
    private var bindings = [32, 82]
    private let settings = UIButton(type: .system)

    override init(frame: CGRect) {
        super.init(frame: frame)
        isMultipleTouchEnabled = true
        isOpaque = false
        for i in bindings.indices {
            if let value = UserDefaults.standard.object(forKey: "gameAction\(i)") as? Int,
                Self.choices.contains(where: { $0.1 == value })
            {
                bindings[i] = value
            }
        }
        settings.setImage(UIImage(systemName: "gearshape.fill"), for: .normal)
        settings.tintColor = .white
        settings.backgroundColor = UIColor(white: 0.15, alpha: 0.65)
        settings.layer.cornerRadius = 22
        settings.accessibilityLabel = NSLocalizedString("游戏按键", comment: "")
        settings.showsMenuAsPrimaryAction = true
        settings.addAction(UIAction { [weak self] _ in self?.releaseInput() }, for: .touchDown)
        NotificationCenter.default.addObserver(self, selector: #selector(releaseInput),
            name: UIApplication.willResignActiveNotification, object: nil)
        addSubview(settings)
        updateMenu()
    }
    required init?(coder: NSCoder) { fatalError("init(coder:) is unavailable") }

    private func bindingName(_ slot: Int) -> String {
        Self.choices.first { $0.1 == bindings[slot] }?.0 ?? ""
    }

    private func updateMenu() {
        settings.menu = UIMenu(
            children: bindings.indices.map { slot in
                UIMenu(
                    title: "\(slot == 0 ? "①" : "②")  \(bindingName(slot))",
                    children: Self.choices.map { entry in
                        UIAction(title: entry.0, state: entry.1 == bindings[slot] ? .on : .off) {
                            [weak self] _ in
                            guard let self else { return }
                            self.releaseInput()
                            self.bindings[slot] = entry.1
                            UserDefaults.standard.set(entry.1, forKey: "gameAction\(slot)")
                            self.updateMenu()
                            self.setNeedsDisplay()
                        }
                    })
            })
    }
    override func layoutSubviews() {
        super.layoutSubviews()
        if bounds.size != previousSize {
            releaseInput()
            previousSize = bounds.size
        }
        settings.frame = CGRect(x: 12, y: 12, width: 44, height: 44)
    }
    @objc func releaseInput() {
        owners.removeAll()
        lastPoint.removeAll()
        stick = .zero
        send?(0, 0, 0, 0)
        setNeedsDisplay()
    }
    private func center(_ control: Control) -> CGPoint {
        if control == .stick { return CGPoint(x: 72, y: bounds.height - 72) }
        return CGPoint(
            x: bounds.width - ([.aim, .primary].contains(control) ? 100 : 42),
            y: bounds.height - ([.primary, .secondary].contains(control) ? 100 : 42))
    }
    private func hit(_ point: CGPoint) -> Control {
        for c in Control.allCases where c != .look {
            let origin = center(c)
            if hypot(point.x - origin.x, point.y - origin.y) <= (c == .stick ? 56 : 26) { return c }
        }
        return .look
    }
    private func moveStick(_ p: CGPoint) {
        let origin = center(.stick)
        let x = (p.x - origin.x) / 46
        let y = (p.y - origin.y) / 46
        let length = max(1, hypot(x, y))
        stick = CGPoint(x: x / length, y: y / length)
        send?(Control.stick.rawValue, stick.x, stick.y, 0)
    }
    override func touchesBegan(_ touches: Set<UITouch>, with event: UIEvent?) {
        for touch in touches {
            let point = touch.location(in: self)
            let c = hit(point)
            guard owners[c] == nil else { continue }
            owners[c] = touch
            lastPoint[c] = point
            switch c {
            case .look: break
            case .stick: moveStick(point)
            default:
                let key = c == .primary || c == .secondary ? bindings[c == .primary ? 0 : 1] : 0
                send?(c.rawValue, 1, 0, key)
            }
        }
        setNeedsDisplay()
    }
    override func touchesMoved(_ touches: Set<UITouch>, with event: UIEvent?) {
        let camera: Control = owners[.look] != nil ? .look : owners[.fire] != nil ? .fire : .aim
        for (control, touch) in owners where touches.contains(touch) {
            let point = touch.location(in: self)
            if control == .stick { moveStick(point) }
            if control == camera, let previous = lastPoint[control], previous != point {
                send?(Control.look.rawValue, 2 * (point.x - previous.x), 2 * (point.y - previous.y), 0)
            }
            lastPoint[control] = point
        }
        setNeedsDisplay()
    }
    override func touchesEnded(_ touches: Set<UITouch>, with event: UIEvent?) {
        for c in Control.allCases {
            guard let touch = owners[c], touches.contains(touch) else { continue }
            owners[c] = nil
            lastPoint[c] = nil
            if c == .stick { stick = .zero }
            if c != .look { send?(c.rawValue, 0, 0, 0) }
        }
        setNeedsDisplay()
    }
    override func touchesCancelled(_ touches: Set<UITouch>, with event: UIEvent?) {
        touchesEnded(touches, with: event)
    }

    override func draw(_ rect: CGRect) {
        for c in Control.allCases where c != .look {
            let p = center(c)
            let r: CGFloat = c == .stick ? 56 : 26
            let circle = UIBezierPath(ovalIn: CGRect(x: p.x - r, y: p.y - r, width: 2 * r, height: 2 * r))
            (owners[c] == nil
                ? UIColor(white: 0.22, alpha: 0.55) : UIColor.systemBlue.withAlphaComponent(0.65)).setFill()
            circle.fill()
            UIColor.white.withAlphaComponent(0.75).setStroke()
            circle.stroke()
            if c == .stick {
                UIColor.white.withAlphaComponent(0.7).setFill()
                UIBezierPath(
                    ovalIn: CGRect(
                        x: p.x + 32 * stick.x - 17, y: p.y + 32 * stick.y - 17, width: 34, height: 34)
                ).fill()
            } else {
                let label =
                    (c == .fire ? "LMB" : c == .aim ? "RMB" : bindingName(c == .primary ? 0 : 1)) as NSString
                let style: [NSAttributedString.Key: Any] = [
                    .foregroundColor: UIColor.white,
                    .font: UIFont.systemFont(ofSize: label.length > 6 ? 9 : 13, weight: .semibold),
                ]
                let size = label.size(withAttributes: style)
                label.draw(
                    at: CGPoint(x: p.x - size.width / 2, y: p.y - size.height / 2), withAttributes: style)
            }
        }
    }
}
