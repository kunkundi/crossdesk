import SwiftUI
import UIKit

struct GamePadView: UIViewRepresentable {
    let bridge: CrossDeskRTCBridge
    let mouse: RemoteMouseInput
    let supportsRelativeMouse: Bool
    func makeUIView(context: Context) -> GamePadSurface {
        let view = GamePadSurface()
        updateUIView(view, context: context)
        return view
    }
    func updateUIView(_ view: GamePadSurface, context: Context) {
        view.send = { control, x, y, binding in
            if control == GamePadSurface.lookID && !supportsRelativeMouse { return }
            bridge.gameControl(control, x: Float(x), y: Float(y), binding: binding,
                               pointerX: mouse.x, pointerY: mouse.y)
        }
    }
    static func dismantleUIView(_ view: GamePadSurface, coordinator: ()) { view.releaseInput() }
}

final class GamePadSurface: UIView, UIEditMenuInteractionDelegate {
    private struct Control: Decodable {
        let id: Int, key: Int, size: Int
        let x: CGFloat, y: CGFloat, radius: CGFloat
        var scale: CGFloat { CGFloat(size) / 100 }
        var center: CGPoint { CGPoint(x: x, y: y) }
    }
    private struct BindingKey: Decodable { let key: Int, label: String }
    private struct Layout: Decodable {
        let keys: [BindingKey]
        let saved: String, active: Int, names: [String], dirs: [Int], controls: [Control]
        let canAdd: Bool, canCopy: Bool
        let minSize: Int, maxSize: Int
    }
    private static let stickID = 1
    fileprivate static let lookID = 2
    private let hint = UILabel()
    private lazy var controlMenu = UIEditMenuInteraction(delegate: self)
    private let store = UserDefaults.standard
    private let settings = UIButton(type: .system), profiles = UIButton(type: .system),
        add = UIButton(type: .system)
    private var layout: Layout?
    private var editing = false
    private var owners = [Int: UITouch](), last = [Int: CGPoint]()
    private var stick = CGPoint.zero, previousSize = CGSize.zero
    private var editTouch: UITouch?, dragged: Control?
    private var start = CGPoint.zero, dragCenter: CGPoint?
    var send: ((Int, CGFloat, CGFloat, Int) -> Void)?

    override init(frame: CGRect) {
        super.init(frame: frame)
        isMultipleTouchEnabled = true
        isOpaque = false
        for button in [settings, profiles, add] {
            button.tintColor = .white
            button.backgroundColor = UIColor(white: 0.15, alpha: 0.75)
            button.layer.cornerRadius = 14
            addSubview(button)
        }
        settings.addAction(UIAction { [weak self] _ in self?.toggleEditor() }, for: .touchUpInside)
        profiles.showsMenuAsPrimaryAction = true
        add.setImage(UIImage(systemName: "plus"), for: .normal)
        add.accessibilityLabel = tr("添加按键")
        add.showsMenuAsPrimaryAction = true
        NotificationCenter.default.addObserver(
            self, selector: #selector(releaseInput),
            name: UIApplication.willResignActiveNotification, object: nil)
        hint.text = tr("拖动移动，轻点编辑")
        hint.font = .systemFont(ofSize: 12)
        hint.textColor = .white
        hint.backgroundColor = UIColor(white: 0.15, alpha: 0.7)
        addSubview(hint)
        addInteraction(controlMenu)
        updateTools()
    }
    required init?(coder: NSCoder) { fatalError("init(coder:) is unavailable") }
    private func tr(_ key: String) -> String { NSLocalizedString(key, comment: "") }
    private func name(_ key: Int) -> String {
        if key < 0 { return key == -1 ? "LMB" : key == -2 ? "RMB" : "MMB" }
        return layout?.keys.first { $0.key == key }?.label ?? ""
    }
    private func apply(
        _ op: String = "", id: Int = 0, key: Int = 0, title: String = "", point: CGPoint = .zero, size: Int = 0
    ) {
        guard bounds.width > 0, bounds.height > 0 else { return }
        let saved = store.string(forKey: "gameLayoutsV1") ?? ""
        let request: [String: Any] = [
            "op": op, "id": id, "key": key, "name": title, "x": point.x, "y": point.y, "size": size,
            "w": bounds.width, "h": bounds.height, "saved": saved,
            "first": store.object(forKey: "gameAction0") as? Int ?? 32,
            "second": store.object(forKey: "gameAction1") as? Int ?? 82,
        ]
        guard let data = try? JSONSerialization.data(withJSONObject: request),
            let text = String(data: data, encoding: .utf8),
            let next = try? JSONDecoder().decode(
                Layout.self, from: Data(CrossDeskRTCBridge.gameLayout(text).utf8))
        else { return }
        if next.saved != saved { store.set(next.saved, forKey: "gameLayoutsV1") }
        layout = next
        updateTools()
        setNeedsDisplay()
    }
    private func toggleEditor() {
        releaseInput()
        editing.toggle()
        updateTools()
        setNeedsDisplay()
        UIAccessibility.post(notification: .announcement, argument: editing ? tr("拖动移动，轻点编辑") : tr("完成"))
    }
    private func keyMenu(_ op: String, id: Int, current: Int? = nil) -> UIMenu {
        let keys = (op == "direction" ? [] : [-1, -2, -3]) + (layout?.keys.map { $0.key } ?? [])
        return UIMenu(
            children: keys.map { code in
                UIAction(title: name(code), state: code == current ? .on : .off) { [weak self] _ in
                    self?.apply(op, id: id, key: code)
                }
            })
    }
    private func updateTools() {
        settings.setImage(UIImage(systemName: editing ? "checkmark" : "gearshape.fill"), for: .normal)
        settings.accessibilityLabel = tr(editing ? "完成" : "游戏按键")
        hint.isHidden = !editing
        profiles.isHidden = !editing
        add.isHidden = !editing
        guard editing, let layout else { return }
        profiles.setTitle(layout.names[layout.active] + " ▾", for: .normal)
        var items: [UIMenuElement] = layout.names.enumerated().map { index, title in
            UIAction(title: title, state: index == layout.active ? .on : .off) { [weak self] _ in
                self?.apply("select", id: index)
            }
        }
        if layout.canCopy {
            items.append(UIAction(title: tr("复制布局")) { [weak self] _ in self?.nameProfile(copy: true) })
        }
        items.append(UIAction(title: tr("重命名")) { [weak self] _ in self?.nameProfile(copy: false) })
        if layout.names.count > 1 {
            items.append(
                UIAction(title: tr("删除"), attributes: .destructive) { [weak self] _ in self?.confirmDelete() }
            )
        }
        profiles.menu = UIMenu(title: tr("游戏布局"), children: items)
        add.isEnabled = layout.canAdd
        add.menu = keyMenu("add", id: 0)
    }
    private func present(_ alert: UIAlertController, at point: CGPoint? = nil) {
        var responder: UIResponder? = self
        while let current = responder {
            if let vc = current as? UIViewController {
                if let popover = alert.popoverPresentationController {
                    popover.sourceView = self
                    popover.sourceRect = CGRect(
                        origin: point ?? profiles.center, size: CGSize(width: 1, height: 1))
                }
                vc.present(alert, animated: true)
                return
            }
            responder = current.next
        }
    }
    private func nameProfile(copy: Bool) {
        guard let layout else { return }
        let alert = UIAlertController(title: tr(copy ? "复制布局" : "重命名"), message: nil, preferredStyle: .alert)
        alert.addTextField { field in
            field.placeholder = self.tr("名称")
            if !copy { field.text = layout.names[layout.active] }
        }
        let save = UIAlertAction(title: tr("保存"), style: .default) { [weak self, weak alert] _ in
            let name = alert?.textFields?.first?.text?.trimmingCharacters(in: .whitespacesAndNewlines) ?? ""
            self?.apply(copy ? "copy" : "rename", title: name)
        }
        save.isEnabled = !copy
        alert.textFields?.first?.addAction(
            UIAction { [weak alert] _ in
                let name =
                    alert?.textFields?.first?.text?.trimmingCharacters(in: .whitespacesAndNewlines) ?? ""
                save.isEnabled =
                    !name.isEmpty && name.utf8.count <= 64
                    && (!layout.names.contains(name) || (!copy && name == layout.names[layout.active]))
            }, for: .editingChanged)
        alert.addAction(UIAlertAction(title: tr("取消"), style: .cancel))
        alert.addAction(save)
        present(alert)
    }
    private func confirmDelete() {
        guard let layout else { return }
        let alert = UIAlertController(
            title: tr("删除") + " · " + layout.names[layout.active] + "?", message: nil, preferredStyle: .alert)
        alert.addAction(UIAlertAction(title: tr("取消"), style: .cancel))
        alert.addAction(
            UIAlertAction(title: tr("删除"), style: .destructive) { [weak self] _ in
                self?.apply("deleteProfile")
            })
        present(alert)
    }
    private func editControl(_ c: Control) {
        controlMenu.presentEditMenu(
            with: UIEditMenuConfiguration(identifier: NSNumber(value: c.id), sourcePoint: c.center))
    }
    private func resizeControl(_ c: Control) {
        guard let layout else { return }
        let range = layout.minSize...layout.maxSize
        let alert = UIAlertController(title: tr("调整大小"), message: "\(range.lowerBound)% – \(range.upperBound)%",
                                      preferredStyle: .alert)
        alert.addTextField { field in
            field.keyboardType = .numberPad
            field.text = String(c.size)
            field.addAction(UIAction { [weak field] _ in field?.selectAll(nil) }, for: .editingDidBegin)
        }
        let save = UIAlertAction(title: tr("保存"), style: .default) { [weak self, weak alert] _ in
            guard let size = Int(alert?.textFields?.first?.text ?? ""), range.contains(size) else { return }
            self?.apply("resize", id: c.id, size: size)
        }
        alert.textFields?.first?.addAction(UIAction { [weak alert] _ in
            save.isEnabled = Int(alert?.textFields?.first?.text ?? "").map(range.contains) ?? false
        }, for: .editingChanged)
        alert.addAction(UIAlertAction(title: tr("取消"), style: .cancel))
        alert.addAction(save)
        present(alert)
    }
    func editMenuInteraction(
        _ interaction: UIEditMenuInteraction, menuFor configuration: UIEditMenuConfiguration,
        suggestedActions: [UIMenuElement]
    ) -> UIMenu? {
        guard let id = (configuration.identifier as? NSNumber)?.intValue, let layout,
            let c = layout.controls.first(where: { $0.id == id })
        else { return nil }
        let resize = UIAction(title: tr("调整大小") + " · \(c.size)%") { [weak self] _ in self?.resizeControl(c) }
        if id == Self.stickID {
            let rows: [UIMenuElement] = ["↑", "←", "↓", "→"].enumerated().map { i, arrow in
                UIMenu(
                    title: arrow + "   " + name(layout.dirs[i]),
                    children: keyMenu("direction", id: i, current: layout.dirs[i]).children)
            }
            return UIMenu(children: [resize] + rows)
        }
        return UIMenu(children: [
            resize,
            UIMenu(
                title: tr("编辑") + " · " + name(c.key),
                children: keyMenu("bind", id: id, current: c.key).children),
            UIAction(title: tr("删除"), attributes: .destructive) { [weak self] _ in
                self?.apply("remove", id: id)
            },
        ])
    }
    override func layoutSubviews() {
        super.layoutSubviews()
        if bounds.size != previousSize {
            releaseInput()
            previousSize = bounds.size
            apply()
        }
        hint.sizeToFit()
        hint.frame.origin = CGPoint(x: 12, y: 59)
        settings.frame = CGRect(x: 12, y: 12, width: 44, height: 44)
        profiles.frame = CGRect(x: 60, y: 12, width: min(150, max(70, bounds.width - 126)), height: 44)
        add.frame = CGRect(x: profiles.frame.maxX + 4, y: 12, width: 44, height: 44)
    }
    @objc func releaseInput() {
        owners.removeAll()
        last.removeAll()
        stick = .zero
        editTouch = nil
        dragged = nil
        dragCenter = nil
        send?(0, 0, 0, 0)
        setNeedsDisplay()
    }
    private func hit(_ p: CGPoint) -> Control? {
        layout?.controls.first { hypot(p.x - $0.x, p.y - $0.y) <= $0.radius }
    }
    private func moveStick(_ p: CGPoint) {
        guard let layout, let c = layout.controls.first else { return }
        let travel = 46 * c.scale
        let x = (p.x - c.x) / travel
        let y = (p.y - c.y) / travel
        let length = max(1, hypot(x, y))
        stick = CGPoint(x: x / length, y: y / length)
        let binding = layout.dirs.enumerated().reduce(0) { $0 | ($1.element << (8 * $1.offset)) }
        send?(Self.stickID, stick.x, stick.y, binding)
    }
    override func touchesBegan(_ touches: Set<UITouch>, with event: UIEvent?) {
        for touch in touches {
            let p = touch.location(in: self)
            let c = hit(p)
            if editing {
                if editTouch == nil, let c {
                    editTouch = touch
                    dragged = c
                    start = p
                    dragCenter = nil
                }
                continue
            }
            let id = c?.id ?? Self.lookID
            guard owners[id] == nil else { continue }
            owners[id] = touch
            last[id] = p
            if id == Self.stickID { moveStick(p) } else if let c { send?(id, 1, 0, c.key) }
        }
        setNeedsDisplay()
    }
    private func camera() -> Int? {
        if owners[Self.lookID] != nil { return Self.lookID }
        for key in [-1, -2] {
            if let c = layout?.controls.first(where: { $0.key == key && owners[$0.id] != nil }) {
                return c.id
            }
        }
        return nil
    }
    override func touchesMoved(_ touches: Set<UITouch>, with event: UIEvent?) {
        if editing {
            if let editTouch, let c = dragged, touches.contains(editTouch) {
                let p = editTouch.location(in: self)
                if dragCenter != nil || hypot(p.x - start.x, p.y - start.y) > 5 {
                    dragCenter = CGPoint(x: c.x + p.x - start.x, y: c.y + p.y - start.y)
                }
            }
        } else {
            let camera = camera()
            for (id, touch) in owners where touches.contains(touch) {
                let p = touch.location(in: self)
                if id == Self.stickID { moveStick(p) }
                if id == camera, let old = last[id], old != p {
                    send?(Self.lookID, 2 * (p.x - old.x), 2 * (p.y - old.y), 0)
                }
                last[id] = p
            }
        }
        setNeedsDisplay()
    }
    override func touchesEnded(_ touches: Set<UITouch>, with event: UIEvent?) {
        if editing {
            if let finger = editTouch, touches.contains(finger), let c = dragged {
                let p = finger.location(in: self)
                editTouch = nil
                dragged = nil
                if dragCenter != nil || hypot(p.x - start.x, p.y - start.y) > 5 {
                    apply("move", id: c.id, point: CGPoint(x: c.x + p.x - start.x, y: c.y + p.y - start.y))
                } else {
                    editControl(c)
                }
                dragCenter = nil
            }
        } else {
            for (id, touch) in owners where touches.contains(touch) {
                owners[id] = nil
                last[id] = nil
                if id == Self.stickID { stick = .zero }
                if id != Self.lookID { send?(id, 0, 0, 0) }
            }
        }
        setNeedsDisplay()
    }
    override func touchesCancelled(_ touches: Set<UITouch>, with event: UIEvent?) {
        if editing {
            if let editTouch, touches.contains(editTouch) {
                self.editTouch = nil
                dragged = nil
                dragCenter = nil
                setNeedsDisplay()
            }
        } else {
            touchesEnded(touches, with: event)
        }
    }
    override func draw(_ rect: CGRect) {
        guard let layout else { return }
        for c in layout.controls {
            let p = (dragged?.id == c.id ? dragCenter : nil) ?? c.center
            let r = c.radius
            let circle = UIBezierPath(ovalIn: CGRect(x: p.x - r, y: p.y - r, width: 2 * r, height: 2 * r))
            (owners[c.id] == nil
                ? UIColor(white: 0.22, alpha: 0.55) : UIColor.systemBlue.withAlphaComponent(0.65)).setFill()
            circle.fill()
            (editing ? UIColor.systemCyan : UIColor.white.withAlphaComponent(0.75)).setStroke()
            circle.stroke()
            if c.id == Self.stickID {
                UIColor.white.withAlphaComponent(0.7).setFill()
                let thumbRadius = 17 * c.scale, travel = 32 * c.scale
                UIBezierPath(
                    ovalIn: CGRect(
                        x: p.x + travel * stick.x - thumbRadius, y: p.y + travel * stick.y - thumbRadius,
                        width: 2 * thumbRadius, height: 2 * thumbRadius)
                ).fill()
            } else {
                let label = name(c.key) as NSString
                let style: [NSAttributedString.Key: Any] = [
                    .foregroundColor: UIColor.white,
                    .font: UIFont.systemFont(ofSize: (label.length > 6 ? 9 : 13) * c.scale, weight: .semibold),
                ]
                let size = label.size(withAttributes: style)
                label.draw(
                    at: CGPoint(x: p.x - size.width / 2, y: p.y - size.height / 2), withAttributes: style)
            }
        }
    }
}
