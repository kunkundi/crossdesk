#include "runtime/net_traffic_stats_cache.h"

#include <cstdio>
#include <iostream>
#include <stdexcept>
#include <string>

namespace {
void RequireProtocol(const crossdesk::gui_detail::NetTrafficStatsCache& cache, const char* expected)
{
    if (std::string(cache.Load().relay_protocol) != expected) {
        throw std::runtime_error("Selected TURN transport was lost or retained after reset");
    }
}

void CheckRelaySnapshots()
{
    crossdesk::gui_detail::NetTrafficStatsCache cache;
    RequireProtocol(cache, "");
    for (const auto* protocol : {"UDP", "TCP", "TLS", ""}) {
        MiniRtcNetTrafficStats stats{};
        const auto size = std::snprintf(stats.relay_protocol, sizeof(stats.relay_protocol), "%s", protocol);
        if (size < 0 || static_cast<size_t>(size) >= sizeof(stats.relay_protocol)) {
            throw std::runtime_error("Test transport does not fit the API field");
        }
        cache.Store(stats);
        RequireProtocol(cache, protocol);
        cache.Reset();
        RequireProtocol(cache, "");
        cache.Store(stats);
        RequireProtocol(cache, protocol);
    }
    cache.Store(MiniRtcNetTrafficStats{});
    RequireProtocol(cache, "");
}
}  // namespace

int main()
{
    try {
        CheckRelaySnapshots();
        std::cout << "PASS: selected TURN transport, direct upgrade, reset and reuse\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
    return 0;
}
