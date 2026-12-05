#include <array>
#include <chrono>
#include <iostream>
#include <string>

#include "features/about/debug_log_tap_trigger.h"
#include "localization.h"

namespace {

bool Expect(bool condition, const char* message) {
  if (condition) return true;
  std::cerr << "FAIL: " << message << '\n';
  return false;
}

}  // namespace

int main() {
  using Clock = crossdesk::about::DebugLogTapTrigger::Clock;
  using crossdesk::about::DebugLogTapTrigger;

  bool ok = true;
  DebugLogTapTrigger trigger;
  const auto t0 = Clock::time_point{std::chrono::seconds(10)};

  // 1. First two taps are silent (no hint, no toggle).
  {
    const auto r1 = trigger.OnTap(t0);
    const auto r2 = trigger.OnTap(t0 + std::chrono::milliseconds(300));
    ok &= Expect(!r1.toggled && r1.remaining_taps == 0,
                 "first tap should be silent");
    ok &= Expect(!r2.toggled && r2.remaining_taps == 0,
                 "second tap should be silent");
  }

  // 2. Taps 3 and 4 report countdown hints (2 remaining, 1 remaining).
  {
    const auto r3 = trigger.OnTap(t0 + std::chrono::milliseconds(600));
    const auto r4 = trigger.OnTap(t0 + std::chrono::milliseconds(900));
    ok &= Expect(!r3.toggled && r3.remaining_taps == 2,
                 "third tap should report 2 taps remaining");
    ok &= Expect(!r4.toggled && r4.remaining_taps == 1,
                 "fourth tap should report 1 tap remaining");
  }

  // 3. Fifth tap within 3 seconds triggers toggle and resets counter.
  {
    const auto r5 = trigger.OnTap(t0 + std::chrono::milliseconds(1200));
    ok &= Expect(r5.toggled && r5.remaining_taps == 0 &&
                     trigger.tap_count() == 0,
                 "fifth tap within window should toggle and reset");
  }

  // 4. Exceeding the 3-second window resets the sequence instead of toggling.
  {
    const auto t1 = t0 + std::chrono::seconds(10);
    trigger.OnTap(t1);
    trigger.OnTap(t1 + std::chrono::milliseconds(500));
    trigger.OnTap(t1 + std::chrono::milliseconds(1000));
    const auto r4 = trigger.OnTap(t1 + std::chrono::milliseconds(1500));
    ok &= Expect(!r4.toggled && r4.remaining_taps == 1,
                 "fourth tap inside window should show 1 remaining");

    const auto expired = trigger.OnTap(t1 + std::chrono::milliseconds(3100));
    ok &= Expect(!expired.toggled && expired.remaining_taps == 0 &&
                     trigger.tap_count() == 1,
                 "tap after 3-second window must restart count at 1");
  }

  // 5. Explicit Reset() clears in-progress taps (e.g. closing About dialog).
  {
    trigger.Reset();
    ok &= Expect(trigger.tap_count() == 0, "Reset should zero tap count");
    const auto t2 = t0 + std::chrono::seconds(20);
    for (int i = 0; i < 4; ++i) {
      trigger.OnTap(t2 + std::chrono::milliseconds(i * 100));
    }
    trigger.Reset();
    const auto after_reset = trigger.OnTap(t2 + std::chrono::milliseconds(500));
    ok &= Expect(!after_reset.toggled && after_reset.remaining_taps == 0 &&
                     trigger.tap_count() == 1,
                 "tap after Reset must not complete previous sequence");
  }

  // 6. All 6 new localization literals exist and are non-empty in all 12 locales.
  {
    constexpr std::array<const char*, 6> kKeys = {
        "调试日志已开启（仅本次运行有效）",
        "关闭调试日志",
        "再点击 2 次以开启调试日志",
        "再点击 1 次以开启调试日志",
        "再点击 2 次以关闭调试日志",
        "再点击 1 次以关闭调试日志",
    };
    const int language_count =
        static_cast<int>(crossdesk::localization::GetSupportedLanguages().size());
    ok &= Expect(language_count == 12, "expected 12 supported locales");
    for (const char* key : kKeys) {
      for (int lang = 0; lang < language_count; ++lang) {
        const auto& text = crossdesk::localization::Literal(key, lang);
        ok &= Expect(!text.empty(),
                     "localized debug logging string must not be empty");
      }
    }
  }

  return ok ? 0 : 1;
}
