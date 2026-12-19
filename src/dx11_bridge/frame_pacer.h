#pragma once

#include "bridge/common.h"

namespace bridge {

class FramePacer {
public:
    FramePacer() = default;
    ~FramePacer();

    FramePacer(const FramePacer&) = delete;
    FramePacer& operator=(const FramePacer&) = delete;

    void Initialize() noexcept;
    void Shutdown() noexcept;
    void Reset() noexcept;

    // Shifts GPU backpressure wait to right before the next frame's input sampling
    // and optionally enforces a high-precision QPC frame-rate cap.
    // Returns actual pre-input sleep duration in microseconds.
    double PaceAfterPresent(
        double preWaitUs,
        double flushUs,
        bool syncTimedOut,
        bool lowLatencyPacing,
        double targetFps) noexcept;

private:
    void WaitUntilQpc(LONGLONG targetQpc, LONGLONG nowQpc, bool highPrecisionSpin) noexcept;

    HANDLE waitableTimer_ = nullptr;
    bool highResTimer_ = false;
    LARGE_INTEGER qpcFreq_{};

    double emaPreSleepUs_ = 0.0;
    double lastPreSleepUs_ = 0.0;
    bool lastSleepWasLimiter_ = false;
    double flushFloorUs_ = 0.0;
    double floorHoldSec_ = 0.0;
    double stuckFlushSec_ = 0.0;
    bool probePending_ = false;
    double probePreSleepUs_ = 0.0;
    double probeFlushUs_ = 0.0;

    bool limiterInitialized_ = false;
    double nextDeadlineTicks_ = 0.0;
    LONGLONG lastPresentQpc_ = 0;
    LONGLONG lastCallQpc_ = 0;
};

} // namespace bridge
