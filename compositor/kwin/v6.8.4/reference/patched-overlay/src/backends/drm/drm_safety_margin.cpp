/*
    SPDX-FileCopyrightText: 2026 RitzDaCat <49771174+RitzDaCat@users.noreply.github.com>

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#include "drm_safety_margin.h"

#include <algorithm>

using namespace std::chrono_literals;

namespace KWin
{

static unsigned int scaledWindowSize(unsigned int reference240Hz, unsigned int minWindow, std::chrono::nanoseconds refreshDuration)
{
    if (refreshDuration <= 0ns) {
        return reference240Hz;
    }
    const uint64_t scaled = (static_cast<uint64_t>(reference240Hz) * 4'166'667ull) / static_cast<uint64_t>(refreshDuration.count());
    return static_cast<unsigned int>(std::clamp<uint64_t>(scaled, minWindow, reference240Hz));
}

void DrmSafetyMargin::reset(std::chrono::nanoseconds refreshDuration, std::chrono::nanoseconds ceiling)
{
    m_ceiling = std::max(ceiling, 0ns);
    m_guard = std::min<std::chrono::nanoseconds>(std::max(refreshDuration / s_guardDivisor, 1ns), 5us);
    m_headroom = std::min<std::chrono::nanoseconds>(std::max(refreshDuration / s_headroomDivisor, 1ns), 25us);
    m_allowance = m_ceiling;
    m_provenUnsafeLead = -1ns;
    m_windowSize = scaledWindowSize(s_windowSize, s_minWindowSize, refreshDuration);
    m_windowOutcomes = 0;
    m_windowMisses = 0;
    m_cleanWindows = 0;
}

void DrmSafetyMargin::addOutcome(std::chrono::nanoseconds lead, bool hit)
{
    if (!hit) {
        // A commit that kept the stock allowance and still missed would have
        // missed under stock as well, so it says nothing about the allowance.
        if (lead >= m_ceiling) {
            return;
        }
        m_provenUnsafeLead = std::max(m_provenUnsafeLead, lead);
        m_cleanWindows = 0;
        // Only a commit that honoured the allowance can blame it; one that
        // arrived late has already been accounted for by the bound above.
        if (lead + m_guard >= m_allowance) {
            if (++m_windowMisses >= s_restoreMisses) {
                m_allowance = m_ceiling;
            } else {
                m_allowance = std::min(m_ceiling, std::max(m_allowance, lead + (m_ceiling - lead) / 2));
            }
        }
    }
    if (++m_windowOutcomes >= m_windowSize) {
        closeWindow();
    }
}

void DrmSafetyMargin::closeWindow()
{
    if (m_windowMisses == 0) {
        if (m_provenUnsafeLead >= 0ns) {
            if (++m_cleanWindows >= s_relaxCleanWindows) {
                const auto relaxStep = std::max(m_headroom / 2, m_guard);
                m_provenUnsafeLead = m_provenUnsafeLead > relaxStep ? m_provenUnsafeLead - relaxStep : -1ns;
                m_cleanWindows = 0;
            }
        }
        const auto floor = m_provenUnsafeLead < 0ns ? m_guard : std::max(m_guard, m_provenUnsafeLead + m_headroom);
        const auto target = std::min(m_ceiling, floor);
        if (m_allowance > target) {
            m_allowance = std::max(target, m_allowance - std::max((m_allowance - target) / s_stepDivisor, m_guard));
        }
    } else {
        m_cleanWindows = 0;
    }
    m_windowOutcomes = 0;
    m_windowMisses = 0;
}

std::chrono::nanoseconds DrmSafetyMargin::allowance() const
{
    return m_allowance;
}

std::chrono::nanoseconds DrmSafetyMargin::provenUnsafeLead() const
{
    return m_provenUnsafeLead;
}

unsigned int DrmSafetyMargin::windowSize() const
{
    return m_windowSize;
}

void DrmCommitOverhead::reset(std::chrono::nanoseconds refreshDuration)
{
    m_ceiling = std::min<std::chrono::nanoseconds>(3ms, std::max(refreshDuration / 2, 1ns));
    m_guard = std::min<std::chrono::nanoseconds>(std::max(refreshDuration / 1024, 1ns), 10us);
    m_hysteresis = std::min<std::chrono::nanoseconds>(std::max(refreshDuration / 512, 1ns), 20us);
    m_allowance = std::min<std::chrono::nanoseconds>(250us, m_ceiling);
    m_emergency = 0ns;
    m_largest = 0ns;
    m_secondLargest = 0ns;
    m_windowSize = scaledWindowSize(s_windowSize, s_minWindowSize, refreshDuration);
    m_windowSamples = 0;
    m_emergencyCommitsLeft = 0;
    m_warmedUp = false;
}

void DrmCommitOverhead::addSample(std::chrono::nanoseconds workDuration)
{
    if (m_ceiling <= 0ns) {
        return;
    }
    if (m_emergencyCommitsLeft != 0) {
        if (--m_emergencyCommitsLeft == 0) {
            m_emergency = 0ns;
        }
    }

    const auto bounded = std::clamp(workDuration, 0ns, m_ceiling);
    const auto targetFor = [this](std::chrono::nanoseconds duration) {
        return std::clamp(duration + m_guard, m_guard, m_ceiling);
    };

    m_windowSamples++;
    if (bounded >= m_largest) {
        m_secondLargest = m_largest;
        m_largest = bounded;
    } else if (bounded > m_secondLargest) {
        m_secondLargest = bounded;
    }

    if (!m_warmedUp) {
        m_allowance = targetFor(bounded);
        m_warmedUp = true;
    } else {
        const auto sampleTarget = targetFor(bounded);
        if (sampleTarget > m_allowance) {
            m_emergency = std::max(m_emergency, sampleTarget);
            m_emergencyCommitsLeft = s_emergencyCommits;
        }
        const auto repeatedTarget = targetFor(m_secondLargest);
        if (repeatedTarget > m_allowance) {
            m_allowance = repeatedTarget;
        }
    }

    if (m_windowSamples >= m_windowSize) {
        closeWindow();
    }
}

void DrmCommitOverhead::closeWindow()
{
    const auto target = std::clamp(m_secondLargest + m_guard, m_guard, m_ceiling);
    if (target > m_allowance) {
        m_allowance = target;
    } else if (target + m_hysteresis <= m_allowance) {
        const auto diff = m_allowance - target;
        m_allowance = std::max(target, m_allowance - std::max(diff / 2, m_guard));
    }
    m_largest = 0ns;
    m_secondLargest = 0ns;
    m_windowSamples = 0;
}

std::chrono::nanoseconds DrmCommitOverhead::allowance() const
{
    return std::max(m_allowance, m_emergency);
}

unsigned int DrmCommitOverhead::windowSize() const
{
    return m_windowSize;
}

} // namespace KWin
