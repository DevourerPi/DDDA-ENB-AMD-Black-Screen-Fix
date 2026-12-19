#include "dx11_bridge/frame_pacer.h"

#include <intrin.h>
#include <algorithm>
#include <cmath>

#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002
#endif

namespace bridge {

FramePacer::~FramePacer() {
    Shutdown();
}

void FramePacer::Initialize() noexcept {
    Shutdown();
    QueryPerformanceFrequency(&qpcFreq_);

    waitableTimer_ = CreateWaitableTimerExW(
        nullptr,
        nullptr,
        CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
        TIMER_ALL_ACCESS);
    if (waitableTimer_) {
        highResTimer_ = true;
    } else {
        waitableTimer_ = CreateWaitableTimerW(nullptr, TRUE, nullptr);
        highResTimer_ = false;
    }
    Reset();
}

void FramePacer::Shutdown() noexcept {
    if (waitableTimer_) {
        CloseHandle(waitableTimer_);
        waitableTimer_ = nullptr;
    }
    highResTimer_ = false;
    Reset();
}

void FramePacer::Reset() noexcept {
    emaPreSleepUs_ = 0.0;
    lastPreSleepUs_ = 0.0;
    lastSleepWasLimiter_ = false;
    flushFloorUs_ = 0.0;
    floorHoldSec_ = 0.0;
    stuckFlushSec_ = 0.0;
    probePending_ = false;
    probePreSleepUs_ = 0.0;
    probeFlushUs_ = 0.0;
    limiterInitialized_ = false;
    nextDeadlineTicks_ = 0.0;
    lastPresentQpc_ = 0;
    lastCallQpc_ = 0;
}

void FramePacer::WaitUntilQpc(LONGLONG targetQpc, LONGLONG nowQpc, bool highPrecisionSpin) noexcept {
    if (qpcFreq_.QuadPart <= 0) {
        return;
    }
    const double toUs = 1000000.0 / static_cast<double>(qpcFreq_.QuadPart);

    if (!highPrecisionSpin) {
        const double remainingUs = static_cast<double>(targetQpc - nowQpc) * toUs;
        if (highResTimer_ && waitableTimer_) {
            const double sleepUs = remainingUs - 350.0;
            if (sleepUs >= 250.0) {
                LARGE_INTEGER due{};
                due.QuadPart = -static_cast<LONGLONG>(sleepUs * 10.0);
                if (SetWaitableTimer(waitableTimer_, &due, 0, nullptr, nullptr, FALSE)) {
                    WaitForSingleObject(waitableTimer_, INFINITE);
                }
            }
        } else if (remainingUs >= 2000.0) {
            Sleep(1);
        }
        return;
    }

    const double spinWindowUs = highResTimer_ ? 1200.0 : 2200.0;

    while (nowQpc < targetQpc) {
        const double remainingUs = static_cast<double>(targetQpc - nowQpc) * toUs;
        if (remainingUs <= spinWindowUs) {
            break;
        }
        const double sleepUs = remainingUs - spinWindowUs;
        if (highResTimer_ && waitableTimer_ && sleepUs >= 500.0) {
            LARGE_INTEGER due{};
            due.QuadPart = -static_cast<LONGLONG>(sleepUs * 10.0);
            if (SetWaitableTimer(waitableTimer_, &due, 0, nullptr, nullptr, FALSE)) {
                WaitForSingleObject(waitableTimer_, INFINITE);
            } else {
                break;
            }
        } else if (sleepUs >= 2000.0) {
            Sleep(1);
        } else {
            break;
        }
        LARGE_INTEGER now{};
        QueryPerformanceCounter(&now);
        nowQpc = now.QuadPart;
    }

    while (nowQpc < targetQpc) {
        _mm_pause();
        LARGE_INTEGER now{};
        QueryPerformanceCounter(&now);
        nowQpc = now.QuadPart;
    }
}

double FramePacer::PaceAfterPresent(
    double preWaitUs,
    double flushUs,
    bool syncTimedOut,
    bool lowLatencyPacing,
    double targetFps) noexcept {
    if ((!lowLatencyPacing && targetFps <= 0.0) || qpcFreq_.QuadPart <= 0) {
        lastPreSleepUs_ = 0.0;
        lastSleepWasLimiter_ = false;
        return 0.0;
    }

    LARGE_INTEGER nowLi{};
    QueryPerformanceCounter(&nowLi);
    const LONGLONG nowQpc = nowLi.QuadPart;
    const double freqD = static_cast<double>(qpcFreq_.QuadPart);
    const double toUs = 1000000.0 / freqD;

    double dtSec = 0.0;
    if (lastCallQpc_ > 0 && (nowQpc - lastCallQpc_) > (qpcFreq_.QuadPart / 4)) {
        emaPreSleepUs_ = 0.0;
        lastPreSleepUs_ = 0.0;
        lastSleepWasLimiter_ = false;
        flushFloorUs_ = 0.0;
        floorHoldSec_ = 0.0;
        stuckFlushSec_ = 0.0;
        probePending_ = false;
        limiterInitialized_ = false;
        lastPresentQpc_ = 0;
    } else if (lastPresentQpc_ > 0 && nowQpc > lastPresentQpc_) {
        dtSec = std::clamp(static_cast<double>(nowQpc - lastPresentQpc_) / freqD, 0.0005, 0.25);
    }
    lastPresentQpc_ = nowQpc;

    if (lowLatencyPacing) {
        if (syncTimedOut) {
            emaPreSleepUs_ = 0.0;
            stuckFlushSec_ = 0.0;
            probePending_ = false;
        } else {
            if (flushUs < flushFloorUs_) {
                flushFloorUs_ = flushUs;
                floorHoldSec_ = 0.0;
            } else if (floorHoldSec_ > 0.0) {
                floorHoldSec_ = (std::max)(0.0, floorHoldSec_ - dtSec);
            } else if (dtSec > 0.0) {
                const double floorTau = (!lastSleepWasLimiter_ && lastPreSleepUs_ >= 600.0) ? 3.0 : 15.0;
                flushFloorUs_ *= std::exp(-dtSec / floorTau);
            }

            if (probePending_) {
                probePending_ = false;
                stuckFlushSec_ = 0.0;
                const double deltaSleep = probePreSleepUs_ - lastPreSleepUs_;
                const double deltaFlush = flushUs - probeFlushUs_;
                if (deltaSleep >= 300.0) {
                    if (deltaFlush < 0.45 * deltaSleep) {
                        const double observedFloor = (std::min)(probeFlushUs_, flushUs);
                        const double hysteresis = (std::max)(200.0, observedFloor * 0.05);
                        flushFloorUs_ = (std::max)(flushFloorUs_, observedFloor + hysteresis);
                        floorHoldSec_ = 5.0;
                        emaPreSleepUs_ = 0.0;
                    } else {
                        floorHoldSec_ = 0.0;
                        flushFloorUs_ *= 0.85;
                    }
                }
            }

            const double effectiveWaitUs = preWaitUs + (std::max)(0.0, flushUs - flushFloorUs_);
            if ((lastSleepWasLimiter_ && effectiveWaitUs < 1000.0) || effectiveWaitUs < 150.0) {
                if (dtSec > 0.0) {
                    emaPreSleepUs_ = (std::max)(0.0, emaPreSleepUs_ * std::exp(-dtSec / 0.025) - 20000.0 * dtSec);
                }
                stuckFlushSec_ = 0.0;
            } else {
                const double desiredUs = lastSleepWasLimiter_
                                             ? std::clamp(effectiveWaitUs - 500.0, 0.0, 25000.0)
                                             : std::clamp(lastPreSleepUs_ + effectiveWaitUs - 500.0, 0.0, 25000.0);
                if (dtSec > 0.0) {
                    const double tau = (desiredUs < emaPreSleepUs_) ? 0.025 : 0.080;
                    const double alpha = 1.0 - std::exp(-dtSec / tau);
                    emaPreSleepUs_ += alpha * (desiredUs - emaPreSleepUs_);
                }
                if (!lastSleepWasLimiter_ && lastPreSleepUs_ >= 600.0 && (flushUs - flushFloorUs_) >= 1100.0) {
                    stuckFlushSec_ += dtSec;
                } else {
                    stuckFlushSec_ = 0.0;
                }
            }
        }
    } else {
        emaPreSleepUs_ = 0.0;
        stuckFlushSec_ = 0.0;
        probePending_ = false;
    }

    const double minPacingSleepUs = highResTimer_ ? 600.0 : 2000.0;
    LONGLONG pacingWakeQpc = nowQpc;
    if (lowLatencyPacing && stuckFlushSec_ >= 0.20 && emaPreSleepUs_ >= 1000.0) {
        probePending_ = true;
        probePreSleepUs_ = lastPreSleepUs_;
        probeFlushUs_ = flushUs;
        stuckFlushSec_ = 0.0;
        const double probeSleepUs = 0.5 * emaPreSleepUs_;
        if (probeSleepUs >= minPacingSleepUs) {
            pacingWakeQpc = nowQpc + static_cast<LONGLONG>((probeSleepUs * freqD) / 1000000.0);
        }
    } else if (lowLatencyPacing && emaPreSleepUs_ >= minPacingSleepUs) {
        pacingWakeQpc = nowQpc + static_cast<LONGLONG>((emaPreSleepUs_ * freqD) / 1000000.0);
    }

    LONGLONG limiterWakeQpc = nowQpc;
    double periodTicks = 0.0;
    const bool wasInitialized = limiterInitialized_;
    if (targetFps > 0.0) {
        periodTicks = freqD / targetFps;
        if (!wasInitialized) {
            limiterInitialized_ = true;
            nextDeadlineTicks_ = static_cast<double>(nowQpc) + periodTicks;
            limiterWakeQpc = nowQpc;
        } else {
            limiterWakeQpc = static_cast<LONGLONG>(nextDeadlineTicks_);
        }
    } else {
        limiterInitialized_ = false;
        limiterWakeQpc = nowQpc;
    }

    const LONGLONG finalWakeQpc = (std::max)(pacingWakeQpc, limiterWakeQpc);
    lastSleepWasLimiter_ = (targetFps > 0.0 && wasInitialized && limiterWakeQpc > nowQpc && limiterWakeQpc >= pacingWakeQpc);
    LONGLONG afterQpc = nowQpc;
    if (finalWakeQpc > nowQpc) {
        WaitUntilQpc(finalWakeQpc, nowQpc, lastSleepWasLimiter_);
        LARGE_INTEGER afterLi{};
        QueryPerformanceCounter(&afterLi);
        afterQpc = afterLi.QuadPart;
    }

    if (targetFps > 0.0 && wasInitialized) {
        const double afterD = static_cast<double>(afterQpc);
        if (limiterWakeQpc <= nowQpc) {
            nextDeadlineTicks_ = afterD + periodTicks;
        } else {
            nextDeadlineTicks_ += periodTicks;
            if (nextDeadlineTicks_ < afterD) {
                nextDeadlineTicks_ = afterD + periodTicks;
            }
        }
    }

    const double actualPreSleepUs = (afterQpc > nowQpc)
                                        ? static_cast<double>(afterQpc - nowQpc) * toUs
                                        : 0.0;
    lastPreSleepUs_ = actualPreSleepUs;
    lastCallQpc_ = afterQpc;
    return actualPreSleepUs;
}

} // namespace bridge
