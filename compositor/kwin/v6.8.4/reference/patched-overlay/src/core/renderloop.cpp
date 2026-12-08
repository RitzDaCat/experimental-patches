/*
    SPDX-FileCopyrightText: 2020 Vlad Zahorodnii <vlad.zahorodnii@kde.org>

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#include "renderloop.h"
#include "backendoutput.h"
#include "latencyexperiment.h"
#include "main.h"
#include "options.h"
#include "renderloop_p.h"
#include "scene/surfaceitem.h"
#include "scene/windowitem.h"
#include "window.h"
#include "workspace.h"

#include <QCoreApplication>
#include <algorithm>
#include <vector>

using namespace std::chrono_literals;

namespace KWin
{

namespace
{

thread_local int s_immediateBatchScopeDepth = 0;
thread_local std::vector<RenderLoopPrivate *> s_pendingImmediateLoops;

}

RenderLoopPrivate::ImmediateDispatchScope::ImmediateDispatchScope()
{
    ++s_immediateBatchScopeDepth;
}

RenderLoopPrivate::ImmediateDispatchScope::~ImmediateDispatchScope()
{
    --s_immediateBatchScopeDepth;
    if (s_immediateBatchScopeDepth > 0 || s_pendingImmediateLoops.empty()) {
        return;
    }
    // Drain outside the batch scope so any re-entrant scheduleRepaint() falls
    // back to compositeTimer instead of spinning.
    std::vector<RenderLoopPrivate *> ready;
    ready.swap(s_pendingImmediateLoops);
    for (RenderLoopPrivate *loop : ready) {
        if (!loop->immediateDispatchPending) {
            continue;
        }
        loop->immediateDispatchPending = false;
        const auto *app = qobject_cast<Application *>(QCoreApplication::instance());
        if (!loop->inhibitCount && (!app || !app->isTerminating())) {
            loop->dispatch();
        }
    }
}

RenderLoopPrivate *RenderLoopPrivate::get(RenderLoop *loop)
{
    return loop->d.get();
}

bool RenderLoopPrivate::isScheduled() const
{
    return compositeTimer.isActive() || immediateDispatchPending;
}

bool RenderLoopPrivate::isTimerActive() const
{
    return compositeTimer.isActive();
}

static const bool s_latencyCapture = LatencyExperiment::captureEnabled();
static const bool s_printDebugInfo = LatencyExperiment::kernelAllowed() && (s_latencyCapture || qEnvironmentVariableIntValue("KWIN_LOG_PERFORMANCE_DATA") != 0);
static const uint64_t s_compositorTelemetrySampleDivisor = LatencyExperiment::telemetrySampleDivisor("KWIN_COMPOSITOR_TELEMETRY_SAMPLE_DIVISOR", 16);

static constexpr unsigned int s_adaptiveMarginWindowSize = 256;
static constexpr unsigned int s_adaptiveExternalStallFallbackCount = 2;
static constexpr unsigned int s_adaptiveRenderBudgetWindowSize = 128;
static constexpr unsigned int s_adaptiveRenderEmergencyFrames = s_adaptiveRenderBudgetWindowSize / 16;

static std::chrono::nanoseconds outputRefreshDuration(int refreshRate)
{
    return std::chrono::nanoseconds(1'000'000'000'000ull / std::max(refreshRate, 1));
}

static unsigned int adaptiveWindowSize(unsigned int reference240Hz, unsigned int minWindow, std::chrono::nanoseconds refreshDuration)
{
    if (refreshDuration <= 0ns) {
        return reference240Hz;
    }
    const uint64_t scaled = (static_cast<uint64_t>(reference240Hz) * 4'166'667ull) / static_cast<uint64_t>(refreshDuration.count());
    return static_cast<unsigned int>(std::clamp<uint64_t>(scaled, minWindow, reference240Hz));
}

static std::chrono::nanoseconds adaptiveMarginFloor(std::chrono::nanoseconds refreshDuration)
{
    return std::min<std::chrono::nanoseconds>(std::max(refreshDuration / 512, 1ns), 10us);
}

static std::chrono::nanoseconds adaptiveMarginGuard(std::chrono::nanoseconds refreshDuration)
{
    return std::min<std::chrono::nanoseconds>(std::max(refreshDuration / 2048, 1ns), 4us);
}

static std::chrono::nanoseconds adaptiveMarginHysteresis(std::chrono::nanoseconds refreshDuration)
{
    return std::min<std::chrono::nanoseconds>(std::max(refreshDuration / 1024, 1ns), 8us);
}

static std::chrono::nanoseconds adaptiveMarginCeiling(std::chrono::nanoseconds refreshDuration)
{
    return std::min<std::chrono::nanoseconds>(std::max(refreshDuration / 4, 1ns), 1ms);
}

RenderLoopPrivate::RenderLoopPrivate(RenderLoop *q, BackendOutput *output)
    : q(q)
    , output(output)
{
    LatencyExperiment::ensureLoaded();
    resetAdaptiveCompositorSchedulingMargins();
    resetAdaptiveRenderBudgets();
    QObject::connect(&compositeTimer, &PreciseTimer::timeout, q, [this] {
        dispatch();
    });
    if (LatencyExperiment::kernelAllowed()) {
        // Built whenever the gate passes rather than when coalescing happens to
        // be on at construction: the policy is switchable at runtime now, and a
        // timer that does not exist cannot be armed when it flips on.
        coalescedVrrTimer = std::make_unique<PreciseTimer>();
        QObject::connect(coalescedVrrTimer.get(), &PreciseTimer::timeout, q, [this] {
            this->q->scheduleRepaint(nullptr, nullptr);
        });
    }
}

RenderLoopPrivate::~RenderLoopPrivate()
{
    if (immediateDispatchPending) {
        std::erase(s_pendingImmediateLoops, this);
        immediateDispatchPending = false;
    }
}

static std::chrono::nanoseconds renderBudgetFloor(std::chrono::nanoseconds refreshDuration)
{
    return std::min<std::chrono::nanoseconds>(std::max(refreshDuration / 256, 1ns), 20us);
}

static std::chrono::nanoseconds renderBudgetGuard(std::chrono::nanoseconds refreshDuration)
{
    return std::min<std::chrono::nanoseconds>(std::max(refreshDuration / 1024, 1ns), 8us);
}

static std::chrono::nanoseconds renderBudgetHysteresis(std::chrono::nanoseconds refreshDuration)
{
    return std::min<std::chrono::nanoseconds>(std::max(refreshDuration / 256, 1ns), 32us);
}

static std::chrono::nanoseconds renderBudgetCeiling(std::chrono::nanoseconds refreshDuration)
{
    return refreshDuration * 2;
}

static std::chrono::nanoseconds renderBudgetBootstrap(std::chrono::nanoseconds refreshDuration)
{
    return std::min<std::chrono::nanoseconds>(std::max(refreshDuration / 2, 1ns), 2ms);
}

RenderLoopPrivate::AdaptiveRenderBudgetState &RenderLoopPrivate::adaptiveRenderBudgetState(AdaptiveMarginPath path)
{
    return adaptiveRenderBudgetStates[static_cast<std::size_t>(path)];
}

const RenderLoopPrivate::AdaptiveRenderBudgetState &RenderLoopPrivate::adaptiveRenderBudgetState(AdaptiveMarginPath path) const
{
    return adaptiveRenderBudgetStates[static_cast<std::size_t>(path)];
}

void RenderLoopPrivate::resetAdaptiveRenderBudgets()
{
    for (auto &state : adaptiveRenderBudgetStates) {
        state = AdaptiveRenderBudgetState{};
    }
    coldWakeRenderBudget = 0ns;
    scheduledIdleWake = false;
}

std::chrono::nanoseconds RenderLoopPrivate::renderPrediction() const
{
    if (LatencyExperiment::renderBudgetMode() != 2) {
        return renderJournal.result();
    }
    const auto &state = adaptiveRenderBudgetState(adaptiveMarginPath(presentationMode));
    if (!state.warmedUp) {
        return renderBudgetBootstrap(outputRefreshDuration(refreshRate));
    }
    return std::max(state.budget, state.emergencyBudget);
}

void RenderLoopPrivate::updateAdaptiveRenderBudget(AdaptiveMarginPath path, std::chrono::nanoseconds rawDuration, std::chrono::nanoseconds refreshDuration)
{
    if (LatencyExperiment::renderBudgetMode() == 0 || refreshDuration <= 0ns) {
        return;
    }

    auto &state = adaptiveRenderBudgetState(path);

    // A fully direct-scanout frame reports no render duration: queryRenderTime()
    // returns an empty RenderTimeSpan. That is a real observation of near-zero
    // compositor work, not a missing measurement, so it must still age the
    // emergency budget and advance the decay window. Returning early here instead
    // latched renderPrediction() for as long as scanout continued -- one spike
    // then woke the compositor up to two refresh intervals early on every frame,
    // the exact opposite of this feature's purpose.
    if (state.emergencyFramesLeft != 0) {
        state.emergencyFramesLeft--;
        if (state.emergencyFramesLeft == 0) {
            state.emergencyBudget = 0ns;
        }
    }

    const auto floor = renderBudgetFloor(refreshDuration);
    const auto guard = renderBudgetGuard(refreshDuration);
    const auto ceiling = renderBudgetCeiling(refreshDuration);
    const auto targetFor = [floor, guard, ceiling](std::chrono::nanoseconds duration) {
        return std::clamp(duration + guard, floor, ceiling);
    };
    const auto closeWindow = [&] {
        const auto target = targetFor(state.secondLargestRenderDuration);
        if (target > state.budget) {
            state.budget = target;
        } else if (target + renderBudgetHysteresis(refreshDuration) <= state.budget) {
            const auto difference = state.budget - target;
            state.budget = std::max(target, state.budget - std::max(difference / 2, guard));
        }

        state.largestRenderDuration = 0ns;
        state.secondLargestRenderDuration = 0ns;
        state.windowSampleCount = 0;
    };

    const auto windowSize = adaptiveWindowSize(s_adaptiveRenderBudgetWindowSize, 32u, refreshDuration);
    if (rawDuration <= 0ns) {
        if (!state.warmedUp) {
            state.budget = floor;
            state.warmedUp = true;
        }
        state.windowSampleCount++;
        if (state.windowSampleCount >= windowSize) {
            closeWindow();
        }
        return;
    }

    const auto boundedDuration = std::min(rawDuration, ceiling);

    state.windowSampleCount++;
    if (boundedDuration >= state.largestRenderDuration) {
        state.secondLargestRenderDuration = state.largestRenderDuration;
        state.largestRenderDuration = boundedDuration;
    } else if (boundedDuration > state.secondLargestRenderDuration) {
        state.secondLargestRenderDuration = boundedDuration;
    }

    const bool wasWarmedUp = state.warmedUp;
    if (!wasWarmedUp) {
        state.budget = targetFor(boundedDuration);
        state.warmedUp = true;
    } else {
        const auto sampleTarget = targetFor(boundedDuration);
        if (sampleTarget > state.budget) {
            state.emergencyBudget = std::max(state.emergencyBudget, sampleTarget);
            state.emergencyFramesLeft = adaptiveWindowSize(s_adaptiveRenderEmergencyFrames, 2u, refreshDuration);
        }

        const auto repeatedTailTarget = targetFor(state.secondLargestRenderDuration);
        if (repeatedTailTarget > state.budget) {
            state.budget = repeatedTailTarget;
        }
    }

    if (state.windowSampleCount < windowSize) {
        return;
    }

    closeWindow();
}

void RenderLoopPrivate::startDelayedVrrTimer(std::chrono::nanoseconds foregroundFrameTime)
{
    // The policy can flip between one arm and the next, so whichever timer is
    // not being used has to be disarmed here as well; otherwise a flip strands a
    // pending wakeup on the timer that armed it and the repaint fires twice.
    if (coalescedVrrTimer && LatencyExperiment::vrrRepaintCoalescing()) {
        const auto foregroundCadence = std::max(foregroundFrameTime, outputRefreshDuration(refreshRate));
        const auto currentTime = std::chrono::steady_clock::now().time_since_epoch();
        const auto foregroundDeadline = lastPresentationTimestamp + foregroundCadence;
        if (foregroundDeadline > currentTime) {
            delayedVrrTimer.stop();
            if (s_printDebugInfo) {
                lastRepaintDecision = RepaintTelemetryDecision::CadenceDeferred;
                lastVrrForegroundCadence = foregroundCadence;
                lastVrrFallbackDeadline = foregroundDeadline;
            }
            coalescedVrrTimer->start(foregroundDeadline);
        } else {
            // The foreground frame is already overdue (hitch, loading, or FPS dip):
            // defer by one measured cadence (capped at 30 Hz) so background damage
            // does not interrupt the late game frame or stall for a full 33 ms.
            const auto fallbackDelay = std::min<std::chrono::nanoseconds>(foregroundCadence, std::chrono::nanoseconds(1'000'000'000) / 30);
            const auto fallbackDeadline = currentTime + fallbackDelay;
            delayedVrrTimer.stop();
            if (s_printDebugInfo) {
                lastRepaintDecision = RepaintTelemetryDecision::CadenceDeferred;
                lastVrrForegroundCadence = foregroundCadence;
                lastVrrFallbackDeadline = fallbackDeadline;
            }
            coalescedVrrTimer->start(fallbackDeadline);
        }
    } else {
        if (coalescedVrrTimer) {
            coalescedVrrTimer->stop();
        }
        if (s_printDebugInfo) {
            lastRepaintDecision = RepaintTelemetryDecision::StockDeferred;
        }
        constexpr std::chrono::milliseconds s_delayVrrTimer = 1'000ms / 30;
        delayedVrrTimer.start(s_delayVrrTimer, Qt::PreciseTimer, q);
    }
}

void RenderLoopPrivate::stopDelayedVrrTimer()
{
    if (coalescedVrrTimer) {
        coalescedVrrTimer->stop();
    }
    delayedVrrTimer.stop();
}

std::chrono::nanoseconds RenderLoopPrivate::compositorSchedulingMargin() const
{
    return LatencyExperiment::schedulerMarginMode() == 2 ? adaptiveMarginState(adaptiveMarginPath(presentationMode)).margin : LatencyExperiment::schedulerMargin();
}

RenderLoopPrivate::AdaptiveMarginPath RenderLoopPrivate::adaptiveMarginPath(PresentationMode mode)
{
    switch (mode) {
    case PresentationMode::VSync:
        return AdaptiveMarginPath::VSync;
    case PresentationMode::AdaptiveSync:
        return AdaptiveMarginPath::AdaptiveSync;
    case PresentationMode::Async:
        return AdaptiveMarginPath::Async;
    case PresentationMode::AdaptiveAsync:
        return AdaptiveMarginPath::AdaptiveAsync;
    }
    Q_UNREACHABLE();
}

RenderLoopPrivate::AdaptiveMarginState &RenderLoopPrivate::adaptiveMarginState(AdaptiveMarginPath path)
{
    return adaptiveMarginStates[static_cast<std::size_t>(path)];
}

const RenderLoopPrivate::AdaptiveMarginState &RenderLoopPrivate::adaptiveMarginState(AdaptiveMarginPath path) const
{
    return adaptiveMarginStates[static_cast<std::size_t>(path)];
}

void RenderLoopPrivate::resetAdaptiveCompositorSchedulingMargins()
{
    // Start from the stock allowance rather than the ceiling: before the first
    // window closes there is no evidence for either, and below 250 Hz the
    // ceiling wakes earlier than stock until the decay catches up.
    const auto refreshDuration = outputRefreshDuration(refreshRate);
    const auto initialMargin = std::clamp(LatencyExperiment::schedulerMargin(), adaptiveMarginFloor(refreshDuration), adaptiveMarginCeiling(refreshDuration));
    for (auto &state : adaptiveMarginStates) {
        state = AdaptiveMarginState{};
        state.margin = initialMargin;
    }
    wakeSampleEligible = false;
    wakeSampleValid = false;
    wakeSampleTrained = false;
}

void RenderLoopPrivate::updateAdaptiveCompositorSchedulingMargin()
{
    wakeSampleValid = wakeSampleEligible
        && desiredWakeTimestamp != 0ns
        && desiredWakeTimestamp == armedWakeTimestamp
        && actualWakeTimestamp >= armedWakeTimestamp;
    // One armed wake trains the margin at most once. Consuming the eligibility
    // here keeps a second dispatch against the same arm from counting one
    // physical wake twice; scheduleNextRepaint re-arms it for the next wake.
    wakeSampleEligible = false;
    wakeSampleTrained = false;
    if (LatencyExperiment::schedulerMarginMode() == 0 || !wakeSampleValid) {
        return;
    }

    auto &state = adaptiveMarginState(scheduledAdaptiveMarginPath);
    const auto wakeLateness = actualWakeTimestamp - armedWakeTimestamp;
    const auto refreshDuration = outputRefreshDuration(refreshRate);
    const auto floor = adaptiveMarginFloor(refreshDuration);
    const auto guard = adaptiveMarginGuard(refreshDuration);
    const auto hysteresis = adaptiveMarginHysteresis(refreshDuration);
    const auto ceiling = adaptiveMarginCeiling(refreshDuration);
    state.windowSampleCount++;
    wakeSampleTrained = true;

    if (wakeLateness > ceiling) {
        state.externalStallCount++;
        // One unrelated scheduler stall is not allowed to poison the margin.
        // A second stall in the same bounded window restores the known-safe
        // configured reserve immediately.
        if (state.externalStallCount >= s_adaptiveExternalStallFallbackCount) {
            state.margin = ceiling;
        }
    } else if (wakeLateness >= state.largestWakeLateness) {
        state.secondLargestWakeLateness = state.largestWakeLateness;
        state.largestWakeLateness = wakeLateness;
    } else if (wakeLateness > state.secondLargestWakeLateness) {
        state.secondLargestWakeLateness = wakeLateness;
    }

    // The second observation is enough to prove this is no longer an isolated
    // spike. Pay that repeated tail immediately instead of waiting for the
    // remainder of the window.
    const auto repeatedTailTarget = std::clamp(state.secondLargestWakeLateness + guard, floor, ceiling);
    if (repeatedTailTarget > state.margin) {
        state.margin = repeatedTailTarget;
    }

    if (state.windowSampleCount < adaptiveWindowSize(s_adaptiveMarginWindowSize, 64u, refreshDuration)) {
        return;
    }

    const auto target = state.externalStallCount >= s_adaptiveExternalStallFallbackCount
        ? ceiling
        : std::clamp(state.secondLargestWakeLateness + guard, floor, ceiling);

    if (target > state.margin) {
        state.margin = target;
    } else if (target + hysteresis <= state.margin) {
        const auto difference = state.margin - target;
        state.margin = std::max(target, state.margin - std::max(difference / 2, guard));
    }

    state.warmedUp = true;
    state.largestWakeLateness = 0ns;
    state.secondLargestWakeLateness = 0ns;
    state.windowSampleCount = 0;
    state.externalStallCount = 0;
}

static unsigned int adaptiveMarginPathNumber(RenderLoopPrivate::AdaptiveMarginPath path)
{
    return static_cast<unsigned int>(path);
}

void RenderLoopPrivate::scheduleNextRepaint(std::optional<std::chrono::steady_clock::time_point> presentNotBefore)
{
    const auto *app = qobject_cast<Application *>(QCoreApplication::instance());
    if ((app && app->isTerminating()) || preparingNewFrame) {
        return;
    }
    const std::chrono::nanoseconds now = std::chrono::steady_clock::now().time_since_epoch();
    const std::chrono::nanoseconds presentNotBeforeTime = presentNotBefore ? presentNotBefore->time_since_epoch() : now;
    if (isScheduled() && presentNotBeforeTime >= lastPresentNotBefore) {
        // this would present later than what we already scheduled for,
        // so we can ignore it
        return;
    }
    scheduleRepaint(nextPresentationTimestamp, presentNotBeforeTime, now);
}

void RenderLoopPrivate::scheduleRepaint(std::chrono::nanoseconds lastTargetTimestamp, std::chrono::nanoseconds presentNotBefore, std::optional<std::chrono::nanoseconds> cachedNow)
{
    pendingReschedule.reset();
    const std::chrono::nanoseconds vblankInterval(1'000'000'000'000ull / refreshRate);
    const std::chrono::nanoseconds currentTime = cachedNow ? *cachedNow : std::chrono::steady_clock::now().time_since_epoch();
    presentNotBefore = std::max(presentNotBefore, currentTime);

    std::chrono::nanoseconds targetTimestamp;

    // Estimate when it's a good time to perform the next compositing cycle.
    // Stage sample metadata in locals so an early return below cannot corrupt an active arm.
    const auto targetAdaptiveMarginPath = adaptiveMarginPath(presentationMode);
    bool targetWakeSampleEligible = true;
    bool targetScheduledIdleWake = false;
    const std::chrono::nanoseconds targetSchedulerMargin = compositorSchedulingMargin();
    std::chrono::nanoseconds expectedCompositingTime = std::min(renderPrediction() + safetyMargin + targetSchedulerMargin, 2 * vblankInterval);

    if (presentationMode == PresentationMode::VSync) {
        // normal presentation: pageflips only happen at vblank
        // all pageflip counts are relative to the last presentation timestamp.

        // the previous pageflip
        const uint64_t pageflipsToNow = std::max<int64_t>((currentTime - lastPresentationTimestamp) / vblankInterval, 0);

        // the first pageflip that's after "presentNotBefore"
        const uint64_t pageflipsSinceLastToTarget = std::max<int64_t>((presentNotBefore - lastPresentationTimestamp) / vblankInterval, 0) + 1;

        // the first pageflip after the last target
        const uint64_t pageflipsSinceLastToLastTarget = std::max<int64_t>(std::round((lastTargetTimestamp - lastPresentationTimestamp).count() / double(vblankInterval.count())), 0) + 1;

        const bool adaptiveBudget = LatencyExperiment::renderBudgetMode() == 2;
        const bool isIdleWake = adaptiveBudget
            ? (presentNotBefore - lastPresentationTimestamp > 500ms)
            : (pageflipsSinceLastToTarget > 100);
        if (isIdleWake) {
            // if it's been a while since the last frame, the GPU is likely in a low power state and render time will be increased
            if (adaptiveBudget) {
                const auto maxColdWake = std::max(vblankInterval - 1us, 1ns);
                const auto initialColdBudget = std::min<std::chrono::nanoseconds>(maxColdWake, 2ms);
                const auto coldBudget = coldWakeRenderBudget > 0ns ? coldWakeRenderBudget : initialColdBudget;
                const auto coldExpected = std::min(coldBudget + safetyMargin + targetSchedulerMargin, std::max(maxColdWake, expectedCompositingTime));
                expectedCompositingTime = std::max(expectedCompositingTime, coldExpected);
            } else {
                expectedCompositingTime = std::max(vblankInterval - 1us, expectedCompositingTime);
            }
            targetWakeSampleEligible = false;
            targetScheduledIdleWake = true;
        }
        uint64_t pageflipsInAdvance = std::min<int64_t>(expectedCompositingTime / vblankInterval + 1, maxPendingFrameCount);

        // switching from double to triple buffering causes a frame drop
        // -> apply some amount of hysteresis to avoid switching back and forth constantly
        if (pageflipsInAdvance > 1) {
            // immediately switch to triple buffering when needed
            wasTripleBuffering = true;
            doubleBufferingCounter = 0;
        } else if (wasTripleBuffering) {
            // exit faster when render times have clear headroom instead of holding
            // an extra frame of latency for 10 frames after a single transient spike
            const int exitThreshold = adaptiveBudget && expectedCompositingTime < vblankInterval * 0.85 ? 4 : 10;
            if (doubleBufferingCounter >= exitThreshold) {
                wasTripleBuffering = false;
            } else if (expectedCompositingTime >= vblankInterval * 0.95) {
                // also don't switch back if render times are just barely enough for double buffering
                pageflipsInAdvance = 2;
                doubleBufferingCounter = 0;
                expectedCompositingTime = vblankInterval;
            } else {
                doubleBufferingCounter++;
                pageflipsInAdvance = 2;
                expectedCompositingTime = vblankInterval;
            }
        }

        if (isScheduled() && presentNotBefore >= lastPresentNotBefore) {
            // we already scheduled this frame, but we got a new timestamp
            // which might require starting to composite earlier than we planned.
            // It's important here that we do not change the targeted vblank interval,
            // otherwise with a pessimistic compositing time estimation we might
            // unnecessarily drop frames
            const uint32_t intervalsSinceLastTimestamp = std::max<int32_t>(std::round((nextPresentationTimestamp - lastPresentationTimestamp).count() / double(vblankInterval.count())), 0);
            targetTimestamp = lastPresentationTimestamp + intervalsSinceLastTimestamp * vblankInterval;
        } else {
            // Either no frame is scheduled yet, or presentNotBefore is earlier than the last presentNotBefore hint
            targetTimestamp = lastPresentationTimestamp + std::max({pageflipsToNow + pageflipsInAdvance, pageflipsSinceLastToLastTarget, pageflipsSinceLastToTarget}) * vblankInterval;
        }
    } else {
        wasTripleBuffering = false;
        doubleBufferingCounter = 0;
        if (presentationMode == PresentationMode::Async || presentationMode == PresentationMode::AdaptiveAsync) {
            // tearing: pageflips happen ASAP
            targetTimestamp = presentNotBefore;
        } else {
            // adaptive sync: pageflips happen after one vblank interval
            // FIXME take minimum refresh rate into account as well
            targetTimestamp = std::max(presentNotBefore, lastPresentationTimestamp + vblankInterval);
        }
    }

    if (isScheduled()) {
        // a frame was previously scheduled,
        if (presentNotBefore >= lastPresentNotBefore) {
            // but we have an updated timestamp for the same refresh cycle
            nextPresentationTimestamp = targetTimestamp;
        } else if (targetTimestamp < nextPresentationTimestamp) {
            // but now we want to present in an earlier refresh cycle
            nextPresentationTimestamp = targetTimestamp;
        } else {
            // but this would schedule at a later time
            lastPresentNotBefore = presentNotBefore;
            return;
        }
    } else {
        nextPresentationTimestamp = targetTimestamp;
    }

    lastPresentNotBefore = presentNotBefore;
    scheduledAdaptiveMarginPath = targetAdaptiveMarginPath;
    wakeSampleEligible = targetWakeSampleEligible;
    scheduledIdleWake = targetScheduledIdleWake;
    appliedSchedulerMargin = targetSchedulerMargin;

    const std::chrono::nanoseconds nextRenderTimestamp = nextPresentationTimestamp - expectedCompositingTime;
    desiredWakeTimestamp = nextRenderTimestamp;
    armedWakeTimestamp = std::max(nextRenderTimestamp, currentTime);
    // On immediate VRR-idle and tearing frames, nextRenderTimestamp is already
    // at or before currentTime. Inside a Wayland or DRM event dispatch batch,
    // dispatch at the end of the current batch instead of paying a timerfd_settime
    // + epoll_wait + read round-trip (~13-25 us) for an already-expired deadline.
    if (LatencyExperiment::directScanoutFirst() && nextRenderTimestamp <= currentTime && s_immediateBatchScopeDepth > 0) {
        compositeTimer.stop();
        if (!immediateDispatchPending) {
            immediateDispatchPending = true;
            s_pendingImmediateLoops.push_back(this);
        }
    } else {
        if (immediateDispatchPending) {
            std::erase(s_pendingImmediateLoops, this);
            immediateDispatchPending = false;
        }
        compositeTimer.start(nextRenderTimestamp);
    }
}

void RenderLoopPrivate::notifyFrameDropped()
{
    Q_ASSERT(pendingFrameCount > 0);
    pendingFrameCount--;

    if (!inhibitCount && pendingReschedule) {
        scheduleNextRepaint(pendingReschedule);
    }
}

void RenderLoopPrivate::notifyFrameCompleted(std::chrono::nanoseconds timestamp, std::optional<RenderTimeSpan> renderTime, PresentationMode mode, OutputFrame *frame)
{
    const auto completedPath = adaptiveMarginPath(mode);
    // timings are pretty unpredictable in the sub-millisecond range; this minimum
    // ensures that when CPU or GPU power states change, we don't drop any frames
    const std::chrono::nanoseconds minimumTime = std::chrono::milliseconds(2);
    const auto rawRenderDuration = renderTime ? std::max(renderTime->end - renderTime->start, 0ns) : 0ns;
    const auto stockRenderDuration = renderTime ? std::max(rawRenderDuration, minimumTime) : 0ns;
    const bool wasIdleWake = scheduledIdleWake;
    scheduledIdleWake = false;
    if (wasIdleWake && LatencyExperiment::renderBudgetMode() == 2 && rawRenderDuration > 0ns && frame->refreshDuration() > 0ns) {
        const auto refreshDuration = frame->refreshDuration();
        const auto coldFloor = renderBudgetFloor(refreshDuration);
        const auto coldCeiling = std::max(refreshDuration - 1us, coldFloor);
        const auto coldTarget = std::clamp(rawRenderDuration + renderBudgetGuard(refreshDuration), coldFloor, coldCeiling);
        if (coldWakeRenderBudget <= 0ns || coldTarget > coldWakeRenderBudget) {
            coldWakeRenderBudget = coldTarget;
        } else {
            const auto diff = coldWakeRenderBudget - coldTarget;
            coldWakeRenderBudget = std::max(coldTarget, coldWakeRenderBudget - std::max(diff / 4, renderBudgetGuard(refreshDuration)));
        }
    }
    updateAdaptiveRenderBudget(completedPath, rawRenderDuration, frame->refreshDuration());

    if (output && s_printDebugInfo && !m_debugOutput) {
        m_debugOutput = std::fstream(qPrintable("kwin perf statistics " + output->name() + ".csv"), std::ios::out);
        *m_debugOutput << "target pageflip timestamp,pageflip timestamp,render start,render end,safety margin,refresh duration,vrr,tearing,predicted render time,desired wake timestamp,armed wake timestamp,actual wake timestamp,wake lateness,schedule deficit,compositor scheduling margin,adaptive compositor scheduling margin,compositor margin mode,wake sample valid,experiment kernel allowed,adaptive margin path,adaptive window samples,adaptive external stalls,adaptive second peak,adaptive state warmed,wake sample sequence,wake sample trained,telemetry sample divisor,raw render duration,stock render duration,stock render prediction,adaptive render budget,emergency render budget,render budget mode,render budget path,render budget window samples,render budget second peak,render budget warmed,repaint decision,vrr foreground cadence,vrr fallback deadline,direct scanout reason,direct scanout attempts,presentation tests,presentation test duration,presentation fallbacks,present queue duration,frame sequence,frame created timestamp,composite start timestamp,completion callback timestamp,prepaint duration,layer setup duration,direct scanout prepare duration,render layers duration,scene frame and postpaint duration\n";
    }
    if (m_debugOutput) {
        const auto &adaptiveState = adaptiveMarginState(scheduledAdaptiveMarginPath);
        const auto &renderBudgetState = adaptiveRenderBudgetState(completedPath);
        const bool stateChanged = scheduledAdaptiveMarginPath != lastLoggedAdaptiveMarginPath
            || adaptiveState.margin != lastLoggedAdaptiveMargin
            || adaptiveState.externalStallCount != lastLoggedAdaptiveExternalStallCount
            || completedPath != lastLoggedRenderBudgetPath
            || renderBudgetState.budget != lastLoggedRenderBudget
            || renderBudgetState.emergencyBudget != lastLoggedEmergencyRenderBudget;
        const bool periodicSample = s_latencyCapture || wakeSampleSequence == 1 || wakeSampleSequence % s_compositorTelemetrySampleDivisor == 0;
        if (periodicSample || stateChanged) {
            auto times = renderTime.value_or(RenderTimeSpan{});
            const bool vrr = mode == PresentationMode::AdaptiveSync || mode == PresentationMode::AdaptiveAsync;
            const bool tearing = mode == PresentationMode::Async || mode == PresentationMode::AdaptiveAsync;
            const auto wakeLateness = std::max(actualWakeTimestamp - armedWakeTimestamp, 0ns);
            const auto scheduleDeficit = std::max(armedWakeTimestamp - desiredWakeTimestamp, 0ns);
            const auto &frameTelemetry = frame->latencyTelemetry();
            *m_debugOutput << frame->targetPageflipTime().time_since_epoch().count() << "," << timestamp.count() << "," << times.start.time_since_epoch().count() << "," << times.end.time_since_epoch().count()
                           << "," << safetyMargin.count() << "," << frame->refreshDuration().count() << "," << (vrr ? 1 : 0) << "," << (tearing ? 1 : 0) << "," << frame->predictedRenderTime().count()
                           << "," << desiredWakeTimestamp.count() << "," << armedWakeTimestamp.count() << "," << actualWakeTimestamp.count() << "," << wakeLateness.count() << "," << scheduleDeficit.count() << "," << appliedSchedulerMargin.count()
                           << "," << adaptiveState.margin.count() << "," << LatencyExperiment::schedulerMarginMode() << "," << (wakeSampleValid ? 1 : 0) << "," << (LatencyExperiment::kernelAllowed() ? 1 : 0)
                           << "," << adaptiveMarginPathNumber(scheduledAdaptiveMarginPath) << "," << adaptiveState.windowSampleCount << "," << adaptiveState.externalStallCount << "," << adaptiveState.secondLargestWakeLateness.count()
                           << "," << (adaptiveState.warmedUp ? 1 : 0) << "," << wakeSampleSequence << "," << (wakeSampleTrained ? 1 : 0) << "," << s_compositorTelemetrySampleDivisor
                           << "," << rawRenderDuration.count() << "," << stockRenderDuration.count() << "," << renderJournal.result().count() << "," << renderBudgetState.budget.count() << "," << renderBudgetState.emergencyBudget.count()
                           << "," << LatencyExperiment::renderBudgetMode() << "," << adaptiveMarginPathNumber(completedPath) << "," << renderBudgetState.windowSampleCount << "," << renderBudgetState.secondLargestRenderDuration.count() << "," << (renderBudgetState.warmedUp ? 1 : 0)
                           << "," << static_cast<unsigned int>(lastRepaintDecision) << "," << lastVrrForegroundCadence.count() << "," << lastVrrFallbackDeadline.count()
                           << "," << static_cast<unsigned int>(frameTelemetry.directScanoutReason) << "," << frameTelemetry.directScanoutAttempts << "," << frameTelemetry.presentationTests << "," << frameTelemetry.presentationTestDuration.count()
                           << "," << frameTelemetry.presentationFallbacks << "," << frameTelemetry.presentQueueDuration.count()
                           << "," << frameTelemetry.frameSequence << "," << frameTelemetry.frameCreated.time_since_epoch().count() << "," << frameTelemetry.compositeStart.time_since_epoch().count()
                           << "," << frameTelemetry.completionCallback.time_since_epoch().count() << "," << frameTelemetry.prePaintDuration.count() << "," << frameTelemetry.layerSetupDuration.count()
                           << "," << frameTelemetry.directScanoutPrepareDuration.count() << "," << frameTelemetry.cpuRenderLayersDuration.count() << "," << frameTelemetry.postPaintDuration.count() << "\n";
            if (s_latencyCapture && ++latencyRowsSinceFlush == LatencyExperiment::s_captureFlushRows) {
                m_debugOutput->flush();
                latencyRowsSinceFlush = 0;
            }
            lastLoggedAdaptiveMargin = adaptiveState.margin;
            lastLoggedAdaptiveMarginPath = scheduledAdaptiveMarginPath;
            lastLoggedAdaptiveExternalStallCount = adaptiveState.externalStallCount;
            lastLoggedRenderBudgetPath = completedPath;
            lastLoggedRenderBudget = renderBudgetState.budget;
            lastLoggedEmergencyRenderBudget = renderBudgetState.emergencyBudget;
        }
    }

    Q_ASSERT(pendingFrameCount > 0);
    pendingFrameCount--;

    notifyVblank(timestamp);

    if (renderTime && (LatencyExperiment::renderBudgetMode() != 2 || m_debugOutput)) {
        renderJournal.add(stockRenderDuration, timestamp);
    }
    const auto now = std::chrono::steady_clock::now().time_since_epoch();
    if (isScheduled() && now > lastPresentNotBefore) {
        // reschedule to match the new timestamp and render time
        scheduleRepaint(lastPresentationTimestamp, now);
    }
    if (!inhibitCount && pendingReschedule) {
        scheduleNextRepaint(pendingReschedule);
    }

    Q_EMIT q->framePresented(q, timestamp, mode);
}

void RenderLoopPrivate::notifyVblank(std::chrono::nanoseconds timestamp)
{
    if (lastPresentationTimestamp <= timestamp) {
        lastPresentationTimestamp = timestamp;
    } else {
        qCDebug(KWIN_CORE,
                "Got invalid presentation timestamp: %lld (current %lld)",
                static_cast<long long>(timestamp.count()),
                static_cast<long long>(lastPresentationTimestamp.count()));
        lastPresentationTimestamp = std::chrono::steady_clock::now().time_since_epoch();
    }
}

void RenderLoop::timerEvent(QTimerEvent *event)
{
    if (event->timerId() == d->delayedVrrTimer.timerId()) {
        d->delayedVrrTimer.stop();
        scheduleRepaint(nullptr, nullptr);
    } else {
        QObject::timerEvent(event);
    }
}

void RenderLoopPrivate::dispatch()
{
    actualWakeTimestamp = std::chrono::steady_clock::now().time_since_epoch();
    wakeSampleSequence++;
    updateAdaptiveCompositorSchedulingMargin();
    Q_EMIT q->frameRequested(q);
}

RenderLoop::RenderLoop(BackendOutput *output)
    : d(std::make_unique<RenderLoopPrivate>(this, output))
{
}

RenderLoop::~RenderLoop()
{
}

void RenderLoop::inhibit()
{
    d->inhibitCount++;

    if (d->inhibitCount == 1) {
        d->compositeTimer.stop();
        if (d->immediateDispatchPending) {
            std::erase(s_pendingImmediateLoops, d.get());
            d->immediateDispatchPending = false;
        }
    }
}

void RenderLoop::uninhibit()
{
    Q_ASSERT(d->inhibitCount > 0);
    d->inhibitCount--;

    if (d->inhibitCount == 0) {
        d->scheduleNextRepaint(std::nullopt);
    }
}

void RenderLoop::prepareNewFrame()
{
    d->pendingFrameCount++;
    d->preparingNewFrame = true;
}

void RenderLoop::newFramePrepared()
{
    d->preparingNewFrame = false;
}

int RenderLoop::refreshRate() const
{
    return d->refreshRate;
}

void RenderLoop::setRefreshRate(int refreshRate)
{
    if (d->refreshRate == refreshRate) {
        return;
    }
    d->refreshRate = refreshRate;
    d->resetAdaptiveCompositorSchedulingMargins();
    d->resetAdaptiveRenderBudgets();
    Q_EMIT refreshRateChanged();

    if (d->isScheduled()) {
        d->scheduleRepaint(d->lastPresentationTimestamp, std::chrono::steady_clock::now().time_since_epoch());
    }
}

void RenderLoop::setPresentationSafetyMargin(std::chrono::nanoseconds safetyMargin)
{
    d->safetyMargin = safetyMargin;
}

void RenderLoop::scheduleRepaint(Item *item, OutputLayer *outputLayer, std::optional<std::chrono::steady_clock::time_point> presentNotBefore)
{
    if (d->preparingNewFrame) {
        return;
    }
    if (s_printDebugInfo) {
        d->lastRepaintDecision = RenderLoopPrivate::RepaintTelemetryDecision::Immediate;
        d->lastVrrForegroundCadence = 0ns;
        d->lastVrrFallbackDeadline = 0ns;
    }
    if ((item || outputLayer) && d->output) {
        if (const auto foregroundFrameTime = activeWindowFrameTimeEstimation()) {
            Item *const driver = workspace()->activeWindow()->windowItem();
            if (item != driver && (!item || !driver->isAncestorOf(item))) {
                d->startDelayedVrrTimer(*foregroundFrameTime);
                return;
            }
            if (s_printDebugInfo) {
                d->lastRepaintDecision = RenderLoopPrivate::RepaintTelemetryDecision::ForegroundImmediate;
                d->lastVrrForegroundCadence = *foregroundFrameTime;
            }
        }
    }
    d->stopDelayedVrrTimer();

    const bool vrr = d->presentationMode == PresentationMode::AdaptiveSync || d->presentationMode == PresentationMode::AdaptiveAsync;
    const bool tearing = d->presentationMode == PresentationMode::Async || d->presentationMode == PresentationMode::AdaptiveAsync;
    const int effectiveMaxPendingFrameCount = (vrr || tearing) ? 1 : d->maxPendingFrameCount;
    if (d->pendingFrameCount < effectiveMaxPendingFrameCount && !d->inhibitCount) {
        d->scheduleNextRepaint(presentNotBefore);
    } else {
        const auto notBefore = presentNotBefore ? *presentNotBefore : std::chrono::steady_clock::now();
        if (d->pendingReschedule) {
            d->pendingReschedule = std::min(*d->pendingReschedule, notBefore);
        } else {
            d->pendingReschedule = notBefore;
        }
    }
}

Item *RenderLoop::repaintDriver() const
{
    return activeWindowFrameTimeEstimation() ? workspace()->activeWindow()->windowItem() : nullptr;
}

std::optional<std::chrono::nanoseconds> RenderLoop::activeWindowFrameTimeEstimation() const
{
    if (Q_UNLIKELY(!workspace())) {
        return std::nullopt;
    }

    const bool vrr = d->presentationMode == PresentationMode::AdaptiveSync || d->presentationMode == PresentationMode::AdaptiveAsync;
    const bool tearing = d->presentationMode == PresentationMode::Async || d->presentationMode == PresentationMode::AdaptiveAsync;
    if (!vrr && !tearing) {
        return std::nullopt;
    }

    Window *const activeWindow = workspace()->activeWindow();
    LogicalOutput *logical = workspace()->findOutput(d->output);
    if (!logical) {
        return std::nullopt;
    }
    if (!activeWindow
        || !activeWindow->frameGeometry().intersects(logical->geometryF())
        || !activeWindow->surfaceItem()) {
        return std::nullopt;
    }
    const auto frameTime = activeWindow->surfaceItem()->recursiveFrameTimeEstimation();
    constexpr auto activeCadenceLimit = std::chrono::nanoseconds(1'000'000'000) / 30;
    return frameTime && *frameTime <= activeCadenceLimit ? frameTime : std::nullopt;
}

std::chrono::nanoseconds RenderLoop::lastPresentationTimestamp() const
{
    return d->lastPresentationTimestamp;
}

std::chrono::nanoseconds RenderLoop::nextPresentationTimestamp() const
{
    return d->nextPresentationTimestamp;
}

void RenderLoop::setPresentationMode(PresentationMode mode)
{
    if (mode != d->presentationMode) {
        qCDebug(KWIN_CORE) << "Changed presentation mode to" << mode;
    }
    d->presentationMode = mode;
}

void RenderLoop::setMaxPendingFrameCount(uint32_t maxCount)
{
    d->maxPendingFrameCount = maxCount;
}

std::chrono::nanoseconds RenderLoop::predictedRenderTime() const
{
    return d->renderPrediction();
}

} // namespace KWin

#include "moc_renderloop.cpp"
