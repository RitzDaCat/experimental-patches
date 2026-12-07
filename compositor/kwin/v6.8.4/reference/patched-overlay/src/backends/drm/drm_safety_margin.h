/*
    SPDX-FileCopyrightText: 2026 RitzDaCat <49771174+RitzDaCat@users.noreply.github.com>

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#pragma once

#include <chrono>

namespace KWin
{

/**
 * Learns how long before its target vblank an atomic commit has to return
 * from the commit ioctl for the driver to latch it, in place of the fixed
 * allowance KWin adds to the vblank time.
 *
 * The latch point cannot be read back from the kernel, so the only evidence is
 * the page flip itself: on a fixed refresh a commit either flips on its target
 * vblank or one refresh later. The allowance starts at the stock value, which is
 * also its ceiling, and steps down after every window of commits that all hit.
 * A miss proves that its lead is not enough: that lead is remembered as a
 * bound the allowance never again descends to, and the allowance backs off
 * halfway to the ceiling. Two misses in one window restore the ceiling.
 *
 * Every bound is derived from the refresh duration, so a mode change resets
 * the state.
 */
class DrmSafetyMargin
{
public:
    static constexpr unsigned int s_windowSize = 256;
    static constexpr unsigned int s_minWindowSize = 64;
    // the refresh duration is divided by these for the guard and the headroom
    static constexpr int s_guardDivisor = 2048;
    static constexpr int s_headroomDivisor = 256;
    // a clean window closes this fraction of the distance to the floor
    static constexpr int s_stepDivisor = 4;
    // misses in one window that restore the ceiling
    static constexpr unsigned int s_restoreMisses = 2;
    // consecutive clean windows before relaxing a remembered unsafe lead so one
    // transient stall cannot permanently disable learning for the whole session
    static constexpr unsigned int s_relaxCleanWindows = 32;

    /**
     * Starts over at @p ceiling, the stock allowance for this mode.
     */
    void reset(std::chrono::nanoseconds refreshDuration, std::chrono::nanoseconds ceiling);

    /**
     * Records that a commit returned @p lead before its target vblank and that
     * its page flip landed on that vblank (@p hit) or on the next one.
     */
    void addOutcome(std::chrono::nanoseconds lead, bool hit);

    std::chrono::nanoseconds allowance() const;
    /**
     * The largest lead that has missed its vblank since the last reset, or a
     * negative value when none has.
     */
    std::chrono::nanoseconds provenUnsafeLead() const;
    unsigned int windowSize() const;

private:
    void closeWindow();

    std::chrono::nanoseconds m_ceiling{0};
    // the resolution of a step, and the floor
    std::chrono::nanoseconds m_guard{1};
    // headroom kept above a lead that has missed
    std::chrono::nanoseconds m_headroom{1};
    std::chrono::nanoseconds m_allowance{0};
    std::chrono::nanoseconds m_provenUnsafeLead{-1};
    unsigned int m_windowSize = s_windowSize;
    unsigned int m_windowOutcomes = 0;
    unsigned int m_windowMisses = 0;
    unsigned int m_cleanWindows = 0;
};

/**
 * Tracks actual DRM commit-thread wake + ioctl work duration using a
 * 2nd-largest sliding-window controller, replacing the stock 1 ms cold start
 * and single-spike /10 ratchet (which also pins to the ceiling during VRR and
 * tearing because targetPageflipTime == now).
 */
class DrmCommitOverhead
{
public:
    static constexpr unsigned int s_windowSize = 256;
    static constexpr unsigned int s_minWindowSize = 64;
    static constexpr unsigned int s_emergencyCommits = 8;

    void reset(std::chrono::nanoseconds refreshDuration);
    void addSample(std::chrono::nanoseconds workDuration);
    std::chrono::nanoseconds allowance() const;
    unsigned int windowSize() const;

private:
    void closeWindow();

    std::chrono::nanoseconds m_ceiling{0};
    std::chrono::nanoseconds m_guard{1};
    std::chrono::nanoseconds m_hysteresis{1};
    std::chrono::nanoseconds m_allowance{0};
    std::chrono::nanoseconds m_emergency{0};
    std::chrono::nanoseconds m_largest{0};
    std::chrono::nanoseconds m_secondLargest{0};
    unsigned int m_windowSize = s_windowSize;
    unsigned int m_windowSamples = 0;
    unsigned int m_emergencyCommitsLeft = 0;
    bool m_warmedUp = false;
};

} // namespace KWin
