import SwiftUI
import UIKit

struct GamePadView: UIViewRepresentable {
    let bridge: CrossDeskRTCBridge
    let mouse: RemoteMouseInput
    let supportsRelativeMouse: Bool
    let supportsNativeTouch: Bool
    let nativeTouch: Bool
    @Binding var editing: Bool
    func makeUIView(context: Context) -> GamePadSurface {
        let view = GamePadSurface()
        updateUIView(view, context: context)
        return view
    }
    func updateUIView(_ view: GamePadSurface, context: Context) {
        view.nativeInput = nativeTouch ? mouse : nil
        view.tapInput = supportsNativeTouch && !nativeTouch ? mouse : nil
        view.send = { control, x, y, binding in
            if control == GamePadSurface.lookID && !supportsRelativeMouse { return }
            bridge.gameControl(control, x: Float(x), y: Float(y), binding: binding,
                               pointerX: mouse.x, pointerY: mouse.y)
        }
        view.finishEditing = { editing = false }
        view.setEditing(editing)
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
        let canCopy: Bool
        let minSize: Int, maxSize: Int
    }
    private static let stickID = 1
    fileprivate static let lookID = 2
    private let hint = UILabel()
    private lazy var controlMenu = UIEditMenuInteraction(delegate: self)
    private let store = UserDefaults.standard
    private let done = UIButton(type: .system), profiles = UIButton(type: .system),
        add = UIButton(type: .system), moveTools = UIButton(type: .system)
    private var toolsAtBottom = false
    private var layout: Layout?
    private var stickControl: Control? {
        guard let first = layout?.controls.first, first.id == Self.stickID else { return nil }
        return first
    }
    private var editHint: String {
        tr(layout?.controls.isEmpty == true ? "点 + 添加控件，或点布局名称切换方案" : "轻点选中，双指缩放，再点编辑")
    }
    private var editing = false
    private var owners = [Int: (touch: UITouch, key: Int, last: CGPoint)]()
    private var keyLabels = [Int: String]()
    private var lookTapBegan: TimeInterval?
    private let tapSlop: CGFloat = 6
    private var stick = CGPoint.zero, previousSize = CGSize.zero
    private var editFingers = [UITouch](), dragged: Control?, selectedID: Int?
    private var pinchSpan: CGFloat?, pinchSize: Int?
    private var tapToEdit = false, gestureEnded = false
    private var start = CGPoint.zero, dragCenter: CGPoint?
    var send: ((Int, CGFloat, CGFloat, Int) -> Void)?
    var finishEditing: (() -> Void)?
    weak var nativeInput: RemoteMouseInput?
    weak var tapInput: RemoteMouseInput?

    override init(frame: CGRect) {
        super.init(frame: frame)
        isMultipleTouchEnabled = true
        isOpaque = false
        for button in [done, profiles, add, moveTools] {
            button.tintColor = .white
            button.backgroundColor = UIColor(white: 0.15, alpha: 0.75)
            button.layer.cornerRadius = 14
            addSubview(button)
        }
        done.setImage(UIImage(systemName: "checkmark"), for: .normal)
        done.accessibilityLabel = tr("完成")
        done.addAction(UIAction { [weak self] _ in self?.finishEditing?() }, for: .touchUpInside)
        profiles.showsMenuAsPrimaryAction = true
        add.setImage(UIImage(systemName: "plus"), for: .normal)
        add.accessibilityLabel = tr("添加控件")
        add.showsMenuAsPrimaryAction = true
        moveTools.setImage(UIImage(systemName: "arrow.up.arrow.down"), for: .normal)
        moveTools.accessibilityLabel = tr("上下切换编辑栏")
        moveTools.addAction(UIAction { [weak self] _ in
            self?.toolsAtBottom.toggle()
            self?.setNeedsLayout()
        }, for: .touchUpInside)
        NotificationCenter.default.addObserver(
            self, selector: #selector(releaseInput),
            name: UIApplication.willResignActiveNotification, object: nil)
        hint.numberOfLines = 0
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
        return keyLabels[key] ?? ""
    }
    private func apply(
        _ op: String = "", id: Int = 0, key: Int = 0, title: String = "", point: CGPoint = .zero, size: Int = 0
    ) {
        guard bounds.width > 0, bounds.height > 0 else { return }
        let saved = store.string(forKey: "gameLayoutsV1") ?? ""
        let request: [String: Any] = [
            "op": op, "id": id, "key": key, "name": title, "x": point.x, "y": point.y, "size": size,
            "w": bounds.width, "h": bounds.height, "saved": saved, "blankName": tr("空白布局"),
            "first": store.object(forKey: "gameAction0") as? Int ?? 32,
            "second": store.object(forKey: "gameAction1") as? Int ?? 82,
        ]
        guard let data = try? JSONSerialization.data(withJSONObject: request),
            let text = String(data: data, encoding: .utf8),
            let next = try? JSONDecoder().decode(
                Layout.self, from: Data(CrossDeskRTCBridge.gameLayout(text).utf8))
        else { return }
        if next.saved != saved { store.set(next.saved, forKey: "gameLayoutsV1") }
        if keyLabels.isEmpty {
            for key in next.keys { keyLabels[key.key] = key.label }
        }
        if ["select", "copy", "remove", "deleteProfile"].contains(op) { clearEditGesture(); selectedID = nil }
        if op == "addStick" { selectedID = Self.stickID }
        if op == "add" { selectedID = next.controls.last?.id }
        layout = next
        updateTools()
        setNeedsDisplay()
    }
    func setEditing(_ value: Bool) {
        guard editing != value else { return }
        releaseInput()
        editing = value
        selectedID = nil
        updateTools()
        setNeedsDisplay()
        UIAccessibility.post(notification: .announcement, argument: editing ? editHint : tr("完成"))
    }
    private func keyMenu(_ op: String, id: Int, current: Int? = nil) -> UIMenu {
        let keys = (op == "direction" ? [] : [-1, -2, -3]) + (layout?.keys.map { $0.key } ?? [])
        var items: [UIMenuElement] = []
        if op == "add", stickControl == nil {
            items.append(UIAction(title: tr("方向摇杆")) { [weak self] _ in self?.apply("addStick") })
        }
        for code in keys {
            items.append(UIAction(title: name(code), state: code == current ? .on : .off) { [weak self] _ in
                self?.apply(op, id: id, key: code)
            })
        }
        return UIMenu(children: items)
    }
    private func updateToolVisibility() {
        let hidden = !editing || dragCenter != nil || pinchSize != nil
        guard done.isHidden != hidden else { return }
        done.isHidden = hidden
        hint.isHidden = hidden
        profiles.isHidden = hidden
        add.isHidden = hidden
        moveTools.isHidden = hidden
    }
    private func updateTools() {
        updateToolVisibility()
        guard editing, let layout else { return }
        if hint.text != editHint {
            hint.text = editHint
            setNeedsLayout()
        }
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
        profiles.menu = UIMenu(title: tr("布局方案"), children: items)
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
        let remove = UIAction(title: tr("删除"), attributes: .destructive) { [weak self] _ in
            self?.apply("remove", id: id)
        }
        if id == Self.stickID {
            let rows: [UIMenuElement] = ["↑", "←", "↓", "→"].enumerated().map { i, arrow in
                UIMenu(
                    title: arrow + "   " + name(layout.dirs[i]),
                    children: keyMenu("direction", id: i, current: layout.dirs[i]).children)
            }
            return UIMenu(children: [resize] + rows + [remove])
        }
        return UIMenu(children: [
            resize,
            UIMenu(
                title: tr("编辑") + " · " + name(c.key),
                children: keyMenu("bind", id: id, current: c.key).children),
            remove,
        ])
    }
    override func layoutSubviews() {
        super.layoutSubviews()
        if bounds.size != previousSize {
            releaseInput()
            previousSize = bounds.size
            apply()
        }
        let hintSize = hint.sizeThatFits(CGSize(width: max(0, bounds.width - 24), height: .greatestFiniteMagnitude))
        let y = toolsAtBottom ? max(0, bounds.height - 56) : 12
        let hintY = toolsAtBottom ? y - hintSize.height - 3 : y + 47
        hint.frame = CGRect(origin: CGPoint(x: 12, y: hintY), size: hintSize)
        done.frame = CGRect(x: 12, y: y, width: 44, height: 44)
        profiles.frame = CGRect(x: 60, y: y, width: min(150, max(44, bounds.width - 168)), height: 44)
        add.frame = CGRect(x: profiles.frame.maxX + 4, y: y, width: 44, height: 44)
        moveTools.frame = CGRect(x: add.frame.maxX + 4, y: y, width: 44, height: 44)
    }
    @objc func releaseInput() {
        nativeInput?.touchSurface?.cancelContacts()
        owners.removeAll()
        lookTapBegan = nil
        stick = .zero
        clearEditGesture()
        if !editing { send?(0, 0, 0, 0) }
        setNeedsDisplay()
    }
    private func clearEditGesture() {
        editFingers.removeAll()
        dragged = nil
        dragCenter = nil
        pinchSpan = nil
        pinchSize = nil
        gestureEnded = false
        updateToolVisibility()
    }
    private func beginEdit(_ touches: Set<UITouch>) {
        let firstDown = editFingers.isEmpty
        editFingers.append(contentsOf: touches.sorted { $0.timestamp < $1.timestamp })
        guard !gestureEnded, let first = editFingers.first else { return }
        let p = first.location(in: self)
        if firstDown {
            start = p
            dragged = hit(p)
            tapToEdit = dragged != nil && dragged?.id == selectedID
            if let dragged { selectedID = dragged.id }
        }
        if editFingers.count >= 2, pinchSpan == nil {
            let q = editFingers[1].location(in: self)
            dragged = dragged ?? layout?.controls.first { $0.id == selectedID }
                ?? hit(CGPoint(x: (p.x + q.x) / 2, y: (p.y + q.y) / 2)) ?? hit(q)
            selectedID = dragged?.id
            dragCenter = nil
            pinchSpan = max(1, hypot(p.x - q.x, p.y - q.y))
            pinchSize = dragged?.size
        }
    }
    private func updatePinch() {
        guard let pinchSpan, let c = dragged, let layout, editFingers.count >= 2 else { return }
        let p = editFingers[0].location(in: self), q = editFingers[1].location(in: self)
        let scaled = CGFloat(c.size) * hypot(p.x - q.x, p.y - q.y) / pinchSpan
        pinchSize = min(layout.maxSize, max(layout.minSize, Int(scaled.rounded())))
    }
    private func hit(_ p: CGPoint) -> Control? {
        layout?.controls.last { c in
            let dx = p.x - c.x, dy = p.y - c.y
            return dx * dx + dy * dy <= c.radius * c.radius
        }
    }
    private func moveStick(_ p: CGPoint) {
        guard let layout, let c = stickControl else { return }
        let travel = 46 * c.scale
        let x = (p.x - c.x) / travel
        let y = (p.y - c.y) / travel
        let length = max(1, hypot(x, y))
        stick = CGPoint(x: x / length, y: y / length)
        let binding = layout.dirs.enumerated().reduce(0) { $0 | ($1.element << (8 * $1.offset)) }
        send?(Self.stickID, stick.x, stick.y, binding)
    }
    override func touchesBegan(_ touches: Set<UITouch>, with event: UIEvent?) {
        if editing { beginEdit(touches); updateToolVisibility(); setNeedsDisplay(); return }
        var contacts = Set<UITouch>()
        for touch in touches {
            let p = touch.location(in: self)
            let c = hit(p)
            if c == nil, nativeInput != nil, touch.type == .direct {
                contacts.insert(touch)
                continue
            }
            let id = c?.id ?? Self.lookID
            guard owners[id] == nil else { continue }
            owners[id] = (touch, c?.key ?? 0, p)
            if id == Self.lookID, touch.type == .direct, tapInput != nil {
                lookTapBegan = touch.timestamp
            }
            if id == Self.stickID { moveStick(p) } else if let c { send?(id, 1, 0, c.key) }
        }
        // The video and pad have different safe areas. The surface maps UITouch in its own coordinates.
        nativeInput?.touchSurface?.forwardNativeTouches(contacts, phase: 0)
        setNeedsDisplay()
    }
    private func camera() -> Int? {
        if owners[Self.lookID] != nil { return Self.lookID }
        for key in [-1, -2] {
            if let id = owners.lazy.filter({ $0.value.key == key }).map({ $0.key }).min() { return id }
        }
        return nil
    }
    override func touchesMoved(_ touches: Set<UITouch>, with event: UIEvent?) {
        if editing {
            if pinchSpan != nil { updatePinch() }
            else if let editTouch = editFingers.first, let c = dragged, touches.contains(editTouch) {
                let p = editTouch.location(in: self)
                if dragCenter != nil || hypot(p.x - start.x, p.y - start.y) > 5 {
                    dragCenter = CGPoint(x: c.x + p.x - start.x, y: c.y + p.y - start.y)
                }
            }
            updateToolVisibility()
        } else {
            nativeInput?.touchSurface?.forwardNativeTouches(touches, phase: 1)
            let camera = camera()
            for (id, owner) in owners where touches.contains(owner.touch) {
                let p = owner.touch.location(in: self), old = owner.last
                if id == Self.stickID { moveStick(p) }
                if id == camera, old != p {
                    if id == Self.lookID, lookTapBegan != nil {
                        if hypot(p.x - old.x, p.y - old.y) <= tapSlop { continue }
                        lookTapBegan = nil
                    }
                    send?(Self.lookID, 2 * (p.x - old.x), 2 * (p.y - old.y), 0)
                }
                owners[id]?.last = p
            }
        }
        setNeedsDisplay()
    }
    override func touchesEnded(_ touches: Set<UITouch>, with event: UIEvent?) {
        if editing {
            if !gestureEnded, editFingers.prefix(pinchSpan == nil ? 1 : 2).contains(where: touches.contains) {
                if pinchSpan != nil {
                    updatePinch()
                    if let c = dragged, let size = pinchSize, size != c.size { apply("resize", id: c.id, size: size) }
                } else if let finger = editFingers.first, let c = dragged {
                    let p = finger.location(in: self)
                    if dragCenter != nil || hypot(p.x - start.x, p.y - start.y) > 5 {
                        apply("move", id: c.id, point: CGPoint(x: c.x + p.x - start.x, y: c.y + p.y - start.y))
                    } else if tapToEdit { editControl(c) }
                } else {
                    selectedID = nil
                }
                gestureEnded = true
                dragged = nil; dragCenter = nil; pinchSpan = nil; pinchSize = nil
                updateToolVisibility()
            }
            editFingers.removeAll(where: touches.contains)
            if editFingers.isEmpty { clearEditGesture() }
        } else {
            endTouches(touches, phase: 2)
        }
        setNeedsDisplay()
    }
    override func touchesCancelled(_ touches: Set<UITouch>, with event: UIEvent?) {
        if editing {
            editFingers.removeAll(where: touches.contains)
            dragged = nil; dragCenter = nil; pinchSpan = nil; pinchSize = nil
            gestureEnded = !editFingers.isEmpty
            updateToolVisibility()
            setNeedsDisplay()
        } else {
            endTouches(touches, phase: 3)
            setNeedsDisplay()
        }
    }
    private func endTouches(_ touches: Set<UITouch>, phase: Int) {
        nativeInput?.touchSurface?.forwardNativeTouches(touches, phase: phase)
        for (id, owner) in owners where touches.contains(owner.touch) {
            if id == Self.lookID, let began = lookTapBegan {
                let touch = owner.touch, start = owner.last
                lookTapBegan = nil
                let end = touch.location(in: self)
                if phase == 2, touch.timestamp - began <= 0.4, hypot(end.x - start.x, end.y - start.y) <= tapSlop,
                   let surface = tapInput?.touchSurface {
                    surface.sendGameTap(at: convert(start, to: surface))
                }
            }
            owners[id] = nil
            if id == Self.stickID { stick = .zero }
            if id != Self.lookID { send?(id, 0, 0, 0) }
        }
    }
    override func draw(_ rect: CGRect) {
        guard let layout else { return }
        for c in layout.controls {
            let p = (dragged?.id == c.id ? dragCenter : nil) ?? c.center
            let selected = editing && selectedID == c.id
            let percent = (selected ? pinchSize : nil) ?? c.size
            let scale = CGFloat(percent) / 100
            let r = c.radius * CGFloat(percent) / CGFloat(c.size)
            let circle = UIBezierPath(ovalIn: CGRect(x: p.x - r, y: p.y - r, width: 2 * r, height: 2 * r))
            (selected ? UIColor(white: 0.12, alpha: 0.88) :
                (owners[c.id] == nil ? UIColor(white: 0.22, alpha: 0.55) : UIColor.systemBlue.withAlphaComponent(0.65))).setFill()
            circle.fill()
            if selected {
                UIColor.black.setStroke()
                circle.lineWidth = 6
                circle.stroke()
            }
            (selected ? UIColor.systemYellow : UIColor.white.withAlphaComponent(0.75)).setStroke()
            circle.lineWidth = selected ? 3 : 1
            circle.stroke()
            if c.id == Self.stickID {
                UIColor.white.withAlphaComponent(0.7).setFill()
                let thumbRadius = 17 * scale, travel = 32 * scale
                UIBezierPath(
                    ovalIn: CGRect(
                        x: p.x + travel * stick.x - thumbRadius, y: p.y + travel * stick.y - thumbRadius,
                        width: 2 * thumbRadius, height: 2 * thumbRadius)
                ).fill()
            } else {
                let label = name(c.key) as NSString
                let style: [NSAttributedString.Key: Any] = [
                    .foregroundColor: UIColor.white,
                    .font: UIFont.systemFont(ofSize: (label.length > 6 ? 9 : 13) * scale, weight: .semibold),
                ]
                let size = label.size(withAttributes: style)
                label.draw(
                    at: CGPoint(x: p.x - size.width / 2, y: p.y - size.height / 2), withAttributes: style)
            }
        }
        if editing, let c = layout.controls.first(where: { $0.id == selectedID }) {
            let percent = pinchSize ?? c.size
            let p = dragCenter ?? c.center
            let r = c.radius * CGFloat(percent) / CGFloat(c.size)
            let badgeY = p.y - r >= 20 ? p.y - r - 20 : min(bounds.height - 20, p.y + r)
            let badge = CGRect(x: max(0, min(bounds.width - 48, p.x - 24)), y: badgeY, width: 48, height: 20)
            UIColor.black.setFill()
            UIBezierPath(roundedRect: badge, cornerRadius: 6).fill()
            let text = "\(percent)%" as NSString
            let attrs: [NSAttributedString.Key: Any] = [.foregroundColor: UIColor.systemYellow,
                .font: UIFont.monospacedDigitSystemFont(ofSize: 13, weight: .bold)]
            let size = text.size(withAttributes: attrs)
            text.draw(at: CGPoint(x: badge.midX - size.width / 2, y: badge.midY - size.height / 2), withAttributes: attrs)
        }
    }
}
