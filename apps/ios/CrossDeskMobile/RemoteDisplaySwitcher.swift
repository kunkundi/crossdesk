import SwiftUI

struct RemoteDisplaySwitcher: View {
    let displays: [String]
    let selected: Int
    let size: CGSize
    let orbCenter: CGPoint
    let orbRadius: CGFloat
    let mouseFrame: CGRect?
    @Binding var pickerPresented: Bool
    let releaseInput: () -> Void
    let select: (Int) -> Void

    @Environment(\.layoutDirection) private var direction
    @AppStorage("crossdesk.mobile.displaySwitcher.left") private var onLeft = false
    @AppStorage("crossdesk.mobile.displaySwitcher.collapsed") private var collapsed = false

    var body: some View {
        let leading = onLeft == (direction == .leftToRight)
        let center = Self.center(in: size, onLeft: onLeft, direction: direction, collapsed: collapsed,
                                 orbCenter: orbCenter, orbRadius: orbRadius, mouseFrame: mouseFrame)
        let ordinal = "\(selected + 1)/\(displays.count)"
        Group {
            if collapsed {
                Image(systemName: onLeft ? "chevron.right" : "chevron.left")
                    .font(.caption.bold()).frame(width: 18, height: 32)
            } else {
                VStack(spacing: 3) {
                    Image(systemName: "display").font(.callout)
                    Text(verbatim: ordinal).font(.caption2.bold().monospacedDigit())
                        .lineLimit(1).minimumScaleFactor(0.7)
                }
                .frame(width: 40, height: 54)
            }
        }
        .foregroundStyle(.white)
        .background(.black.opacity(0.72), in: Capsule())
        .overlay { Capsule().strokeBorder(.white.opacity(0.32)).allowsHitTesting(false) }
        .frame(width: 44, height: collapsed ? 44 : 60, alignment: leading ? .leading : .trailing)
        .contentShape(Rectangle())
        .gesture(DragGesture(minimumDistance: 12, coordinateSpace: .global).onEnded { drag in
            if !collapsed, let target = Self.swipeTarget(from: selected, count: displays.count,
                                                        translation: drag.translation) {
                switchTo(target)
            }
        }.exclusively(before: TapGesture().onEnded { activate() }))
        .accessibilityElement(children: .ignore)
        .accessibilityAddTraits(.isButton)
        .accessibilityLabel(collapsed ? NSLocalizedString("展开切屏栏", comment: "") :
                                        NSLocalizedString("选择显示器", comment: ""))
        .accessibilityValue(Text(verbatim: ordinal))
        .accessibilityAction { activate() }
        .accessibilityAdjustableAction { adjustment in
            guard !collapsed else { return }
            switch adjustment {
            case .increment: switchTo(selected + 1)
            case .decrement: switchTo(selected - 1)
            @unknown default: break
            }
        }
        .accessibilityIdentifier("displaySwitcher")
        .position(center)
        .sheet(isPresented: $pickerPresented) {
            NavigationStack {
                List {
                    Section {
                        ForEach(displays.indices, id: \.self) { index in
                            Button {
                                switchTo(index)
                                pickerPresented = false
                            } label: {
                                HStack {
                                    Text(verbatim: displays[index])
                                    Spacer()
                                    if index == selected { Image(systemName: "checkmark") }
                                }
                            }
                            .accessibilityAddTraits(index == selected ? .isSelected : [])
                        }
                    }
                    Section {
                        Button(onLeft ? NSLocalizedString("移至右侧", comment: "") :
                                        NSLocalizedString("移至左侧", comment: "")) {
                            onLeft.toggle()
                            pickerPresented = false
                        }
                        Button(NSLocalizedString("收起切屏栏", comment: "")) {
                            collapsed = true
                            pickerPresented = false
                        }
                    }
                }
                .navigationTitle(NSLocalizedString("选择显示器", comment: ""))
                .toolbar {
                    ToolbarItem(placement: .cancellationAction) {
                        Button(NSLocalizedString("取消", comment: "")) { pickerPresented = false }
                    }
                }
            }
            .presentationDetents([.medium, .large])
        }
    }

    private func activate() {
        if collapsed {
            collapsed = false
        } else {
            releaseInput()
            pickerPresented = true
        }
    }

    private func switchTo(_ index: Int) {
        guard displays.indices.contains(index), index != selected else { return }
        releaseInput()
        select(index)
    }

    static func swipeTarget(from selected: Int, count: Int, translation: CGSize) -> Int? {
        guard (0..<count).contains(selected), abs(translation.height) >= 28,
              abs(translation.height) > abs(translation.width) else { return nil }
        let next = selected + (translation.height < 0 ? 1 : -1)
        return (0..<count).contains(next) ? next : nil
    }

    static func center(in size: CGSize, onLeft: Bool, direction: LayoutDirection, collapsed: Bool,
                       orbCenter: CGPoint, orbRadius: CGFloat, mouseFrame: CGRect?) -> CGPoint {
        let halfHeight: CGFloat = collapsed ? 22 : 30
        // The mouse uses physical video coordinates. SwiftUI mirrors the orb
        // and the switcher's position, so compare their physical frames first.
        let rtl = direction == .rightToLeft
        let x = onLeft ? 22 : size.width - 22
        let orbX = rtl ? size.width - orbCenter.x : orbCenter.x
        let orb = CGRect(x: orbX - orbRadius, y: orbCenter.y - orbRadius,
                         width: 2 * orbRadius, height: 2 * orbRadius)
        let obstacles = [orb, mouseFrame].compactMap { $0 }.filter { $0.maxX > x - 22 && $0.minX < x + 22 }
        let middle = size.height / 2
        let candidates = [middle] + obstacles.flatMap { [$0.minY - halfHeight - 6, $0.maxY + halfHeight + 6] }
        let free = candidates.filter { y in
            y >= halfHeight && y <= size.height - halfHeight &&
                obstacles.allSatisfy { y + halfHeight <= $0.minY || y - halfHeight >= $0.maxY }
        }
        let y = free.min { abs($0 - middle) < abs($1 - middle) } ?? middle
        return CGPoint(x: rtl ? size.width - x : x, y: y)
    }
}
