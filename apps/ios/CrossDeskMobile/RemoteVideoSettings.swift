import Foundation

// Values match crossdesk::VideoSettings on the reliable control stream.
struct RemoteVideoSettings: Equatable {
    var quality = 1
    var frameRate = 30
    var preference = 1

    static let frameRates = [30, 60, 120, 144]

    static func recommendation(longEdge: CGFloat) -> Int {
        longEdge > 0 && longEdge <= 1280 ? 0 : 1
    }
    static func quality(saved: Int, recommended: Int) -> Int {
        (0...2).contains(saved) ? saved : recommended
    }

    var isValid: Bool {
        (0...2).contains(quality) && Self.frameRates.contains(frameRate) &&
            (0...2).contains(preference)
    }
}

struct VideoDefaultFields: OptionSet {
    let rawValue: Int
    static let quality = Self(rawValue: 1)
    static let frameRate = Self(rawValue: 2)
    static let preference = Self(rawValue: 4)
}

struct RemoteVideoSettingsState {
    private(set) var supported = false
    private(set) var supportsHighFrameRate = false
    var frameRates: [Int] { supportsHighFrameRate ? RemoteVideoSettings.frameRates : [30, 60] }
    private let initial: RemoteVideoSettings
    private(set) var selection: RemoteVideoSettings
    private(set) var applied: RemoteVideoSettings
    private(set) var lastRequested: RemoteVideoSettings
    private(set) var lastSaveFields: VideoDefaultFields = []
    private(set) var requestID: UInt32 = 0
    private(set) var pending = false
    private(set) var failed = false
    private(set) var hasConfirmation = false
    private var outstanding: [UInt32: VideoDefaultFields] = [:]

    init(preference: Int = 1, recommended: Int = 1, savedQuality: Int = -1, savedRate: Int = 30) {
        applied = RemoteVideoSettings(quality: recommended, frameRate: 30, preference: preference)
        initial = RemoteVideoSettings(quality: RemoteVideoSettings.quality(saved: savedQuality, recommended: recommended),
                                      frameRate: RemoteVideoSettings.frameRates.contains(savedRate) ? savedRate : 30, preference: preference)
        selection = initial
        lastRequested = initial
    }

    private var confirmedOrDefault: RemoteVideoSettings {
        var settings = hasConfirmation ? applied : initial
        if supported && !supportsHighFrameRate { settings.frameRate = min(settings.frameRate, 60) }
        return settings
    }

    mutating func setSupported(_ value: Bool, highFrameRate: Bool = false) {
        let lostHighRate = supportsHighFrameRate && !highFrameRate
        supported = value
        supportsHighFrameRate = value && highFrameRate
        if !value || lostHighRate {
            outstanding.removeAll()
            pending = false
            failed = false
        }
        if !pending { selection = confirmedOrDefault }
    }

    mutating func begin(_ settings: RemoteVideoSettings, saving fields: VideoDefaultFields = []) -> UInt32? {
        guard supported, settings.isValid, frameRates.contains(settings.frameRate) else { return nil }
        // Each wire request includes the entire selection, including pending edits.
        lastSaveFields = pending ? lastSaveFields.union(fields) : fields
        requestID &+= 1
        outstanding[requestID] = lastSaveFields
        lastRequested = settings
        selection = settings
        pending = true
        failed = false
        return requestID
    }

    @discardableResult
    mutating func receive(_ settings: RemoteVideoSettings,
                          requestID responseID: UInt32, accepted: Bool) -> VideoDefaultFields {
        guard supported, settings.isValid, frameRates.contains(settings.frameRate),
              let fields = outstanding.removeValue(forKey: responseID) else { return [] }
        if accepted {
            hasConfirmation = true
            applied = settings
            outstanding = outstanding.filter { Int32(bitPattern: $0.key &- responseID) > 0 }
        }
        if responseID == requestID {
            pending = false
            failed = !accepted
        }
        if !pending { selection = confirmedOrDefault }
        return accepted ? fields : []
    }

    mutating func expire(requestID expiredID: UInt32) {
        guard pending, expiredID == requestID else { return }
        outstanding = outstanding.filter { $0.key == expiredID }
        selection = confirmedOrDefault
        pending = false
        failed = true
    }
}

struct RemoteDisplayResolution: Codable, Equatable, Hashable {
    let width: Int
    let height: Int
    var label: String { "\(width) × \(height)" }
    var valid: Bool { (1...32768).contains(width) && (1...32768).contains(height) }
}

struct RemoteDisplayResolutionPreference: Codable, Equatable {
    var pixel_size: RemoteDisplayResolution?
    var follow: Bool?
    let display_key: String
    let width: Int
    let height: Int
    var valid: Bool {
        !display_key.isEmpty && display_key.utf8.count <= 1024 && !display_key.contains("\0") &&
            RemoteDisplayResolution(width: width, height: height).valid && (pixel_size?.valid ?? true)
    }
}

enum RemoteDisplayResolutionStore {
    static func matches(_ saved: String, _ current: String) -> Bool {
        if saved == current { return true }
        if current.hasPrefix("CrossDeskMac/Instance/") { return current == "CrossDeskMac/Instance/" + saved }
        guard current.utf8.count == 36, saved.hasSuffix("|" + current), UUID(uuidString: current) != nil,
              let id = UInt32(saved.dropLast(37)), id != 0 else { return false }
        return saved == "\(id)|\(current)"
    }
    static func key(host: String, port: Int, remoteID: String) -> String {
        let scope = [host.trimmingCharacters(in: .whitespacesAndNewlines).lowercased(), String(port), remoteID]
        guard !remoteID.isEmpty, let data = try? JSONEncoder().encode(scope) else { return "" }
        return "crossdesk.remoteDisplayResolutions.v1." + data.base64EncodedString()
    }
    static func load(key: String, defaults: UserDefaults = .standard) -> [RemoteDisplayResolutionPreference] {
        guard !key.isEmpty, let data = defaults.data(forKey: key), data.count <= 65536,
              let values = try? JSONDecoder().decode([RemoteDisplayResolutionPreference].self, from: data),
              values.count <= 32, values.allSatisfy(\.valid),
              Set(values.map(\.display_key)).count == values.count else { return [] }
        return values
    }
    static func remember(_ preference: RemoteDisplayResolutionPreference, key: String,
                         defaults: UserDefaults = .standard) {
        guard !key.isEmpty, preference.valid else { return }
        var values = load(key: key, defaults: defaults).filter { !matches($0.display_key, preference.display_key) }
        if values.count >= 32 { values.removeFirst() }
        values.append(preference)
        if let data = try? JSONEncoder().encode(values) { defaults.set(data, forKey: key) }
        // A fixed macOS mode also selects the backing density.
        if preference.follow != true && preference.pixel_size != nil {
            // Suppress legacy DPI entries as well as the current value.
            defaults.set(0, forKey: key + ".dpi.physical." + preference.display_key)
        }
    }
    static func scale(for display: RemoteDisplayResolutionInfo, key: String,
                      defaults: UserDefaults = .standard) -> Int {
        guard !key.isEmpty else { return 0 }
        let prefix = key + display.scalePrefix
        let stable = display.preferenceKey
        let name = prefix + stable
        if stable == display.display_key || defaults.object(forKey: name) != nil {
            return defaults.integer(forKey: name)
        }
        let instance = prefix + display.display_key
        if defaults.object(forKey: instance) != nil { return defaults.integer(forKey: instance) }
        var legacy: Int?
        for (name, value) in defaults.dictionaryRepresentation() where name.hasPrefix(prefix) {
            guard matches(String(name.dropFirst(prefix.count)), stable), let percent = value as? Int else { continue }
            if let legacy, legacy != percent { return 0 }
            legacy = percent
        }
        return legacy ?? 0
    }
    static func rememberScale(_ display: RemoteDisplayResolutionInfo, key: String,
                              defaults: UserDefaults = .standard) {
        guard !key.isEmpty, display.scaleOptions.contains(display.scalePercent) else { return }
        defaults.set(display.scalePercent, forKey: key + display.scalePrefix + display.preferenceKey)
    }
    static func message(key: String, defaults: UserDefaults = .standard) -> Data {
        (try? JSONEncoder().encode(load(key: key, defaults: defaults).filter { $0.follow != true })) ?? Data("[]".utf8)
    }
}

struct RemoteDisplayResolutionInfo: Codable {
    let display_id: Int
    let display_key: String
    var preference_key: String?
    var preferenceKey: String {
        guard !display_key.isEmpty, let preference_key,
              RemoteDisplayResolutionStore.matches(display_key, preference_key) else { return display_key }
        return preference_key
    }
    let width: Int
    let height: Int
    let modes: [RemoteDisplayResolution]
    let pixel_size: RemoteDisplayResolution?
    var virtual_follow: Bool?
    var supports_virtual_follow: Bool?
    var viewport_follow: String?
    var viewport_exact: Bool?
    var viewport_limit: RemoteDisplayResolution?
    var desktop_scale: Double?
    var scale_percentages: [Int]?
    var scale_percent: Int?
    var scalePrefix: String { virtual_follow == true ? ".dpi.virtual." : ".dpi.physical." }
    var scaleKey: String { scalePrefix + display_key }
    var scalePercent: Int {
        if let scale_percent { return scale_percent }
        let scale = desktop_scale ?? 1
        return (1...5).contains(scale) ? Int((scale * 100).rounded()) : 100
    }
    var scaleOptions: [Int] {
        guard let levels = scale_percentages, (2...32).contains(levels.count),
              levels.allSatisfy({ (100...500).contains($0) }),
              zip(levels, levels.dropFirst()).allSatisfy(<), levels.contains(scalePercent) else { return [] }
        return levels
    }
    var preference: RemoteDisplayResolutionPreference {
        RemoteDisplayResolutionPreference(pixel_size: pixel_size, display_key: preferenceKey,
                                          width: width, height: height)
    }
    var current: RemoteDisplayResolution { RemoteDisplayResolution(width: width, height: height) }
    var valid: Bool {
        (0..<32).contains(display_id) && preference.valid && modes.count <= 256 && modes.allSatisfy(\.valid)
    }
}

struct MobileDisplayQuery: Encodable {
    let display: RemoteDisplayResolutionInfo
    let width, height: Int
    let mac, privacy, fallback: Bool
    var fixed = false

    func result<T: Decodable>(using resolve: (String) -> String) -> T? {
        guard let data = try? JSONEncoder().encode(self) else { return nil }
        let reply = resolve(String(decoding: data, as: UTF8.self))
        return try? JSONDecoder().decode(T.self, from: Data(reply.utf8))
    }
}

struct MobileDisplayMatch: Decodable {
    let width, height: Int
    let virtual_follow: Bool
    let viewport_scale: Int
}

struct RemoteDisplayResolutionRequest: Decodable, Equatable {
    let display_id: Int
    let display_key: String
    let width: Int?
    let height: Int?
    let request_id: UInt32
    var accepted = false
    var virtual_follow: Bool?
    var viewport_scale: Int?
    var scale_percent: Int?
    var resolution: RemoteDisplayResolution? {
        guard let width, let height else { return nil }
        return RemoteDisplayResolution(width: width, height: height)
    }
    func matches(_ other: Self) -> Bool {
        display_id == other.display_id && display_key == other.display_key &&
            width == other.width && height == other.height && request_id == other.request_id &&
            scale_percent == other.scale_percent &&
            (virtual_follow ?? false) == (other.virtual_follow ?? false) &&
            (viewport_scale ?? 0) == (other.viewport_scale ?? 0)
    }
}

struct RemoteDisplayResolutionState {
    private(set) var displays: [RemoteDisplayResolutionInfo] = []
    private(set) var vddUnavailable = false
    private(set) var requested: RemoteDisplayResolutionRequest?
    var following = Set<String>()
    private var physicalModes: [String: RemoteDisplayResolution] = [:]
    private var lastKey = ""
    private var lastSize: RemoteDisplayResolution?
    private var checkedScaleKey: String?
    private var automatic = false
    private(set) var fixedOnVirtualDisplay = false
    private var fallback = false
    private var canRetryResize = false
    private var lastID: UInt32 = 0
    private(set) var pending = false
    private(set) var failed = false

    func display(_ id: Int) -> RemoteDisplayResolutionInfo? {
        displays.first { $0.display_id == id }
    }
    mutating func fixedMode(for display: RemoteDisplayResolutionInfo,
                            resolve: (String) -> String) -> RemoteDisplayResolution? {
        if display.modes.contains(display.current) { return display.current }
        let hint = physicalModes[display.display_key] ?? display.current
        let query = MobileDisplayQuery(display: display, width: hint.width, height: hint.height,
                                       mac: false, privacy: false, fallback: false, fixed: true)
        guard let mode: RemoteDisplayResolution = query.result(using: resolve), display.modes.contains(mode) else {
            failed = true
            return nil
        }
        return mode
    }
    func confirms(_ request: RemoteDisplayResolutionRequest, on display: RemoteDisplayResolutionInfo) -> Bool {
        guard display.display_id == request.display_id, display.display_key == request.display_key else { return false }
        if let percent = request.scale_percent {
            return (display.virtual_follow ?? false) == (request.virtual_follow ?? false) &&
                display.scalePercent == percent && display.scaleOptions.contains(percent)
        }
        guard let resolution = request.resolution, display.current == resolution else { return false }
        if (display.virtual_follow ?? false) == (request.virtual_follow ?? false) { return true }
        return fixedOnVirtualDisplay && display.virtual_follow == true && display.supports_virtual_follow == true &&
            display.modes.contains(resolution)
    }
    // Replacing a live virtual display can briefly restore the physical
    // desktop, even after a successful reply. Retry once per stable size.
    var retryingResize: Bool {
        canRetryResize && !pending && (fallback || (!failed && displays.contains {
            $0.display_key == lastKey && $0.virtual_follow != true
        }))
    }
    mutating func invalidateViewport() {
        lastKey = ""
        canRetryResize = false
    }
    func follows(_ display: RemoteDisplayResolutionInfo) -> Bool {
        let key = display.preferenceKey
        return following.contains { RemoteDisplayResolutionStore.matches($0, key) }
    }
    mutating func select(_ display: RemoteDisplayResolutionInfo, follow: Bool) -> RemoteDisplayResolutionPreference {
        following = following.filter { !RemoteDisplayResolutionStore.matches($0, display.preferenceKey) }
        if follow { following.insert(display.preferenceKey) }
        requested = nil
        invalidateViewport()
        fallback = false
        failed = false
        var preference = display.preference
        if follow { preference.follow = true }
        return preference
    }
    mutating func begin(displayID: Int, resolution: RemoteDisplayResolution,
                        match: MobileDisplayMatch? = nil) -> RemoteDisplayResolutionRequest? {
        guard !pending, let display = display(displayID), resolution.valid else { return nil }
        let virtual = match?.virtual_follow ?? false
        guard virtual || display.modes.contains(resolution) else { return nil }
        if display.current == resolution && (display.virtual_follow ?? false) == virtual {
            failed = false
            return nil
        }
        let request = start(display, resolution: resolution, virtual: virtual, viewportScale: match?.viewport_scale)
        automatic = match != nil
        fixedOnVirtualDisplay = !automatic && display.virtual_follow == true && display.supports_virtual_follow == true
        if !automatic { canRetryResize = false }
        return request
    }
    func needsScaleCheck(_ display: RemoteDisplayResolutionInfo) -> Bool {
        !failed && checkedScaleKey != display.scaleKey && !display.scaleOptions.isEmpty
    }
    mutating func beginScale(displayID: Int, percent: Int, restoring: Bool = false) -> RemoteDisplayResolutionRequest? {
        guard !pending, let display = display(displayID), !display.scaleOptions.isEmpty,
              !restoring || needsScaleCheck(display) else { return nil }
        checkedScaleKey = display.scaleKey
        guard display.scaleOptions.contains(percent), display.scalePercent != percent else { return nil }
        automatic = restoring
        fixedOnVirtualDisplay = false
        return start(display, virtual: display.virtual_follow ?? false, scalePercent: percent)
    }
    private mutating func start(_ display: RemoteDisplayResolutionInfo, resolution: RemoteDisplayResolution? = nil,
                                virtual: Bool, viewportScale: Int? = nil, scalePercent: Int? = nil) -> RemoteDisplayResolutionRequest {
        lastID = lastID == .max ? 1 : lastID + 1
        let request = RemoteDisplayResolutionRequest(display_id: display.display_id,
            display_key: display.display_key, width: resolution?.width, height: resolution?.height,
            request_id: lastID, virtual_follow: virtual, viewport_scale: viewportScale, scale_percent: scalePercent)
        requested = request; pending = true; failed = false; fallback = false
        return request
    }
    mutating func match(displayID: Int, size: RemoteDisplayResolution, mac: Bool, privacy: Bool,
                        resolve: (String) -> String) -> RemoteDisplayResolutionRequest? {
        guard !pending, size.width >= 320, size.height >= 320, let display = display(displayID),
              !display.modes.isEmpty, follows(display) else { return nil }
        let same = lastKey == display.display_key && lastSize == size
        let retry = same && retryingResize
        if same && !retry && !fallback { return nil }
        let fixedOnly = same && fallback && !retry
        // Never repeat a declined first activation (e.g. a driver prompt).
        canRetryResize = !same && display.virtual_follow == true
        lastKey = display.display_key
        lastSize = size
        fallback = false
        if fixedOnly && display.virtual_follow == true { return nil }
        let query = MobileDisplayQuery(display: display, width: size.width, height: size.height,
                                       mac: mac, privacy: privacy, fallback: fixedOnly)
        guard let target: MobileDisplayMatch = query.result(using: resolve) else {
            failed = true
            return nil
        }
        return begin(displayID: displayID, resolution: .init(width: target.width, height: target.height),
                     match: target)
    }
    mutating func expire(requestID: UInt32) {
        guard pending, requested?.request_id == requestID else { return }
        pending = false; failed = true
        fallback = requested?.scale_percent == nil && requested?.virtual_follow == true
        if requested?.scale_percent != nil { requested = nil }
    }
    @discardableResult
    mutating func receive(_ data: Data, onScale: (RemoteDisplayResolutionInfo) -> Void = { _ in }) -> RemoteDisplayResolutionPreference? {
        struct Host: Decodable {
            let display_resolutions: [RemoteDisplayResolutionInfo]?
            let vdd_unavailable: Bool?
        }
        struct Message: Decodable {
            let type: Int
            let host_info: Host?
            let display_resolution: RemoteDisplayResolutionRequest?
            let display_resolutions: [RemoteDisplayResolutionInfo]?
        }
        guard let message = try? JSONDecoder().decode(Message.self, from: data) else { return nil }
        let actual: [RemoteDisplayResolutionInfo]
        if message.type == 3, let host = message.host_info {
            vddUnavailable = host.vdd_unavailable == true
            actual = host.display_resolutions ?? []
        } else if message.type == 16, let response = message.display_resolution,
                  let requested, response.matches(requested), let values = message.display_resolutions {
            actual = values
        } else { return nil }
        guard actual.count <= 32, actual.allSatisfy(\.valid),
              Set(actual.map(\.display_id)).count == actual.count else { return nil }
        if let checkedScaleKey, !actual.contains(where: { $0.scaleKey == checkedScaleKey && !$0.scaleOptions.isEmpty }) {
            self.checkedScaleKey = nil
        }
        // A temporary output keeps the physical display's key and fixed modes.
        if !actual.isEmpty {
            var physical: [String: RemoteDisplayResolution] = [:]
            for display in actual {
                physical[display.display_key] = display.virtual_follow == true
                    ? physicalModes[display.display_key] : display.current
            }
            physicalModes = physical
        }
        displays = actual
        if message.type == 16, let response = message.display_resolution {
            pending = false
            let confirmed = actual.first { confirms(response, on: $0) }
            failed = !response.accepted || confirmed == nil
            fallback = failed && response.scale_percent == nil && response.virtual_follow == true
            requested = nil
            if response.scale_percent != nil {
                if !failed, !automatic, let confirmed { onScale(confirmed) }
            } else if !failed, let confirmed {
                if confirmed.virtual_follow == true { checkedScaleKey = nil }
                if !automatic { return select(confirmed, follow: false) }
            }
        } else if pending, let request = requested {
            let slot = display(request.display_id)
            if let slot, slot.display_key != request.display_key {
                pending = false
                requested = nil
                invalidateViewport()
            } else if let percent = request.scale_percent {
                if slot?.scaleOptions.contains(percent) != true || (slot?.virtual_follow ?? false) != request.virtual_follow {
                    expire(requestID: request.request_id)
                }
            } else if !automatic, let resolution = request.resolution, slot?.modes.contains(resolution) != true {
                expire(requestID: request.request_id)
            }
        }
        return nil
    }
}
