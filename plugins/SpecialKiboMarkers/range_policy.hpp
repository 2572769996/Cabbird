#pragma once

#include <algorithm>
#include <chrono>

namespace cabbird::plugins::special_kibo_markers {

class RangePolicy final {
   public:
    using Clock = std::chrono::steady_clock;

    void Reset(bool configured_always_on) noexcept {
        configured_always_on_ = configured_always_on;
        always_on_ = configured_always_on;
        world_ready_ = false;
        scan_until_ = {};
    }

    bool Tick(Clock::time_point now, bool world_ready, bool scan_requested,
              bool toggle_requested, bool scan_on_enter, double scan_seconds,
              bool configured_always_on) noexcept {
        if (configured_always_on != configured_always_on_) {
            configured_always_on_ = configured_always_on;
            always_on_ = configured_always_on;
            if (always_on_) scan_until_ = {};
        }
        if (toggle_requested) {
            always_on_ = !always_on_;
            if (always_on_) scan_until_ = {};
        }
        if (!world_ready) {
            world_ready_ = false;
            scan_until_ = {};
            return false;
        }

        const bool entered_world = !world_ready_;
        world_ready_ = true;
        if (entered_world && scan_on_enter && !always_on_)
            scan_until_ = now + std::chrono::seconds(3);
        if (scan_requested && !always_on_) {
            const auto seconds = std::clamp(scan_seconds, 2.0, 60.0);
            scan_until_ = now + std::chrono::duration_cast<Clock::duration>(
                std::chrono::duration<double>(seconds));
        }
        return always_on_ || now < scan_until_;
    }

   private:
    bool configured_always_on_{};
    bool always_on_{};
    bool world_ready_{};
    Clock::time_point scan_until_{};
};

}  // namespace cabbird::plugins::special_kibo_markers
