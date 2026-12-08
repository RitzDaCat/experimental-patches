/*
    SPDX-FileCopyrightText: 2026 RitzDaCat <49771174+RitzDaCat@users.noreply.github.com>

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#pragma once

#include "kwin_export.h"

#include <atomic>
#include <chrono>
#include <cstdint>

namespace KWin::LatencyExperiment
{

/**
 * True when the running kernel is the exact release the experiment is gated
 * on: KWIN_COMPOSITOR_EXPERIMENT_KERNEL_RELEASE when set, otherwise the
 * root-owned /etc/kwin-latency/allowed-kernel file. Evaluated once; safe to
 * call from any thread.
 */
KWIN_EXPORT bool kernelAllowed();

inline constexpr const char *s_allowedKernelDir = "/etc/kwin-latency";
inline constexpr const char *s_allowedKernelPath = "/etc/kwin-latency/allowed-kernel";

/**
 * True when bounded capture was requested with KWIN_LATENCY_CAPTURE=1 and the
 * kernel gate passes. Evaluated once; safe to call from any thread.
 */
KWIN_EXPORT bool captureEnabled();

/**
 * Loads the policy from the environment and, once an Application with a config
 * exists, from the kwinrc [LatencyExperiment] group with live reload.
 * Main thread only; cheap after the first successful call.
 */
KWIN_EXPORT void ensureLoaded();

// The margin and render budget modes run from 0, stock, to this, adaptive.
inline constexpr int s_maxPolicyMode = 2;
// The scheduler margin of stock KWin, and the largest one that can be requested.
inline constexpr int s_stockSchedulerMarginUs = 1000;
inline constexpr int s_maxSchedulerMarginUs = 10'000;
// A capture file is flushed every time this many rows were written to it.
inline constexpr uint64_t s_captureFlushRows = 256;

/**
 * Reads from @p variable how many samples a telemetry writer takes per row it
 * writes, or returns @p fallback when the variable is not a number.
 */
KWIN_EXPORT uint64_t telemetrySampleDivisor(const char *variable, int fallback);

/**
 * The effective live policy: the kernel gate, the master switch and each knob
 * are already combined, so readers never combine them. The main thread is the
 * sole writer and the knobs are independent, so every access is relaxed.
 */
struct Policy
{
    std::atomic<int> schedulerMarginMode{0};
    std::atomic<int> renderBudgetMode{0};
    std::atomic<bool> vrrRepaintCoalescing{false};
    std::atomic<int> schedulerMarginUs{s_stockSchedulerMarginUs};
    std::atomic<bool> adaptiveSafetyMargin{false};
    std::atomic<bool> nvidiaOutputLut{false};
    std::atomic<bool> linearCursorOffload{false};
    std::atomic<bool> tearingWithOtherPlanes{false};
    std::atomic<bool> earlyBufferApply{false};
    std::atomic<bool> directScanoutFirst{false};
    std::atomic<bool> nvidiaInFenceSubmit{false};
};

KWIN_EXPORT extern Policy policy;

// 0 = stock fixed allowance, 1 = shadow (learn but don't apply), 2 = adaptive.
inline int schedulerMarginMode()
{
    return policy.schedulerMarginMode.load(std::memory_order_relaxed);
}

// 0 = stock render journal, 1 = shadow, 2 = adaptive budget.
inline int renderBudgetMode()
{
    return policy.renderBudgetMode.load(std::memory_order_relaxed);
}

inline bool vrrRepaintCoalescing()
{
    return policy.vrrRepaintCoalescing.load(std::memory_order_relaxed);
}

inline std::chrono::nanoseconds schedulerMargin()
{
    return std::chrono::microseconds(policy.schedulerMarginUs.load(std::memory_order_relaxed));
}

// Learn the DRM commit allowance from page flip outcomes instead of adding a
// fixed allowance to the vblank time.
inline bool adaptiveSafetyMargin()
{
    return policy.adaptiveSafetyMargin.load(std::memory_order_relaxed);
}

// On NVIDIA, program the head output LUT (NV_CRTC_REGAMMA_*) instead of the
// uniform GAMMA_LUT for exact near-black PQ encoding.
inline bool nvidiaOutputLut()
{
    return policy.nvidiaOutputLut.load(std::memory_order_relaxed);
}

// Keep the linear post-blend offload (and direct scanout) active while a
// hardware cursor layer is visible.
inline bool linearCursorOffload()
{
    return policy.linearCursorOffload.load(std::memory_order_relaxed);
}

// Keep the cursor and overlay planes enabled while the primary plane tears,
// and commit their updates without tearing, instead of disabling them.
inline bool tearingWithOtherPlanes()
{
    return policy.tearingWithOtherPlanes.load(std::memory_order_relaxed);
}

// Apply a buffer that goes straight to scanout on a tearing or VRR output
// before its acquire point signals, and let the fence travel with the buffer
// instead. The DRM commit thread then sleeps on buffer fences rather than
// checking every 50us while it tears or runs VRR.
inline bool earlyBufferApply()
{
    return policy.earlyBufferApply.load(std::memory_order_relaxed);
}

// Prioritize zero-copy direct scanout across display, scene, overlay, effect,
// and atomic-test paths: per-CRTC dedicated overlays on multi-monitor, opaque
// fullscreen normalization, per-output effect blocking, fractional source-rect
// tolerance, lazy GL/scene prep, and validated atomic-test caching.
inline bool directScanoutFirst()
{
    return policy.directScanoutFirst.load(std::memory_order_relaxed);
}

// Experimental opt-in: pass unsignaled primary-plane sync_file fences via DRM
// IN_FENCE_FD on NVIDIA so NVKMS display semaphores wait in hardware and the
// atomic commit ioctl overlaps with GPU rendering. Defaults off; auto-falls
// back to userspace ppoll() on any driver rejection.
inline bool nvidiaInFenceSubmit()
{
    return policy.nvidiaInFenceSubmit.load(std::memory_order_relaxed);
}

} // namespace KWin::LatencyExperiment
