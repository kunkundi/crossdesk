#include "web/web_qos_controller.h"

#include <cmath>
#include <iostream>

namespace {

bool Expect(bool condition, const char* message) {
  if (condition) return true;
  std::cerr << "FAIL: " << message << '\n';
  return false;
}

}  // namespace

int main() {
  using minirtc::WebQosController;
  bool ok = true;

  WebQosController frozen_controller(0);
  frozen_controller.Update(1000, 0);
  ok &= Expect(frozen_controller.OnTelemetry(
                   0, 100, 50, 0, 10, 30, true, 1100),
               "frozen telemetry should be accepted");
  const auto frozen = frozen_controller.Update(1100, 0);
  ok &= Expect(std::abs(frozen.decode_scale - 1.0) < 0.001,
               "a playback freeze without network pressure must not reduce quality");

  WebQosController recovery_controller(0);
  recovery_controller.OnReceiverEstimate(500000, 1000);
  const auto limited = recovery_controller.Update(1000, 0);
  ok &= Expect(limited.network_bps < WebQosController::kInitialNetworkBps,
               "a low receiver estimate should limit the network budget");
  for (int64_t now_ms : {1200, 2200, 3200, 4200}) {
    ok &= Expect(recovery_controller.OnTelemetry(
                     0, 100, 50, 0, 10, 30, false, now_ms),
                 "fresh healthy telemetry should be accepted");
  }
  const auto recovered = recovery_controller.Update(4200, 0);
  ok &= Expect(recovered.network_bps > limited.network_bps,
               "sustained healthy telemetry should permit a recovery probe");

  return ok ? 0 : 1;
}
