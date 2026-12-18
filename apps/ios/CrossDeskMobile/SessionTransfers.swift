import Combine
import Foundation

/// The picker and bridge both deliver events on the main thread. The queue
/// belongs to the connection so closing the menu never drops pending items.
final class SessionTransfers: ObservableObject {
    enum State { case queued, sending, receiving, completed, failed, saved }

    struct Item: Identifiable {
        let id: Int
        let sending: Bool
        var name: String
        var state: State
        var progress = 0.0
        var receivedURL: URL?
    }

    // Take the security scope during the picker callback, before a queued
    // document has to wait for earlier transfers. Keep failures retryable.
    private final class Source {
        let url: URL
        private let scoped: Bool
        init(_ url: URL) {
            self.url = url
            scoped = url.startAccessingSecurityScopedResource()
        }
        deinit {
            if scoped { url.stopAccessingSecurityScopedResource() }
        }
    }

    @Published private(set) var items: [Item] = []
    @Published private(set) var importFailed = false
    private(set) var generation = UUID()
    private let send: (URL) -> UInt32
    private var sources: [Int: Source] = [:]
    private var pending: ArraySlice<Int> = []
    private var active: (index: Int, wireID: UInt32)?
    private var incoming: [UInt32: Int] = [:]
    private var paused = false
    private(set) var sentCount = 0
    private(set) var failedCount = 0
    private(set) var sendCount = 0
    private var latestSend: Int?
    private var latestReceive: Int?

    var latestItems: [Item] {
        [latestSend, latestReceive].compactMap { index in
            guard let index, items.indices.contains(index) else { return nil }
            return items[index]
        }
    }

    init(send: @escaping (URL) -> UInt32) {
        self.send = send
    }

    func enqueue(_ urls: [URL]) {
        importFailed = urls.contains { !$0.isFileURL }
        var seen = Set<URL>()
        var batch: [Item] = []
        for url in urls where url.isFileURL && seen.insert(url).inserted {
            let index = items.count + batch.count
            sources[index] = Source(url)
            batch.append(Item(id: index, sending: true, name: url.lastPathComponent, state: .queued))
            pending.append(index)
        }
        sendCount += batch.count
        items.append(contentsOf: batch)
        startNext()
    }

    func retry(_ item: Item) {
        guard !paused, item.sending, items.indices.contains(item.id),
              items[item.id].state == .failed, sources[item.id] != nil else { return }
        failedCount -= 1
        items[item.id].state = .queued
        items[item.id].progress = 0
        pending.append(item.id)
        startNext()
    }

    func didExport(_ item: Item) {
        guard let url = item.receivedURL, items.indices.contains(item.id),
              items[item.id].receivedURL == url else { return }
        items[item.id].state = .saved
    }

    func pauseSending(_ value: Bool) {
        paused = value
        if !paused { startNext() }
    }

    private func startNext() {
        guard !paused, active == nil else { return }
        while let index = pending.popFirst() {
            guard let source = sources[index] else { continue }
            latestSend = index
            let wireID = send(source.url)
            if wireID != 0 {
                active = (index, wireID)
                items[index].state = .sending
                return
            }
            failedCount += 1
            items[index].state = .failed
        }
    }

    func update(id: UInt32, name: String, progress: Double, sending: Bool, url: URL?) {
        let index: Int
        if sending {
            guard let current = active, current.wireID == id else { return }
            index = current.index
        } else {
            index = incoming[id] ?? items.count
            latestReceive = index
            if index == items.count {
                incoming[id] = index
                items.append(Item(id: index, sending: false, name: name, state: .receiving))
            }
        }
        var item = items[index]
        item.name = url?.lastPathComponent ?? name
        if progress >= 0 && progress < 1 {
            item.progress = progress
            items[index] = item
            return
        }
        let success = progress >= 1 && (sending || url != nil)
        item.state = success ? .completed : .failed
        if success { item.progress = 1 }
        if sending {
            active = nil
            if success {
                sentCount += 1
                sources[index] = nil
            } else {
                failedCount += 1
            }
        } else {
            incoming[id] = nil
            if success { item.receivedURL = url }
        }
        items[index] = item
        if sending { startNext() }
    }

    func reset() {
        generation = UUID()
        pending = []
        sources.removeAll()
        incoming.removeAll()
        active = nil
        latestSend = nil
        latestReceive = nil
        sendCount = 0
        sentCount = 0
        failedCount = 0
        importFailed = false
        items = []
    }
}

/// Directory requests and transfer history share a connection but have different lifetimes.
final class RemoteFiles: ObservableObject {
    struct Entry: Decodable {
        let name: String
        let directory: Bool
        let size: Int64
    }
    private struct Event: Decodable {
        let state: String
        let path, parent: String?
        let append, more: Bool?
        let entries: [Entry]?
    }
    private struct Request: Encodable {
        let path: String
        var folder: String?
        var names: [String]?
        var close: Bool?
    }

    @Published private(set) var entries: [Entry] = []
    @Published private(set) var path = ""
    @Published private(set) var parent = "@roots"
    @Published private(set) var state = ""
    @Published private(set) var pending = false
    @Published private(set) var queued = 0
    @Published var selected: Set<String> = []
    private var last = Request(path: "")
    private let send: (Data) -> Void

    init(send: @escaping (Data) -> Void) { self.send = send }

    func reset() {
        entries = []
        selected = []
        path = ""
        parent = "@roots"
        state = ""
        pending = false
        last = Request(path: "")
    }

    func close() {
        if let request = try? JSONEncoder().encode(Request(path: "", close: true)) { send(request) }
        if !pending {
            selected = []
            entries = []
        }
    }

    func open(_ directory: String, folder: String? = nil) {
        guard !pending else { return }
        last = Request(path: directory, folder: folder)
        reload()
    }

    func reload() {
        guard !pending, let request = try? JSONEncoder().encode(last) else { return }
        selected = []
        entries = []
        state = "loading"
        send(request)
    }

    func download() {
        guard !pending, !selected.isEmpty else { return }
        let names = entries.map(\.name).filter(selected.contains)
        guard let request = try? JSONEncoder().encode(Request(path: path, names: names)) else { return }
        pending = true
        send(request)
    }

    func receive(_ data: Data) {
        guard let event = try? JSONDecoder().decode(Event.self, from: data) else {
            state = "error"
            pending = false
            return
        }
        switch event.state {
        case "page":
            if event.append != true {
                path = event.path ?? ""
                parent = event.parent ?? "@roots"
                entries = []
                selected = []
            }
            entries.append(contentsOf: event.entries ?? [])
            state = event.more == true ? "loading" : "page"
        case "queued":
            pending = false
            selected = []
            queued += 1
        default:
            pending = false
            state = event.state
        }
    }
}
