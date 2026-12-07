/*
    SPDX-FileCopyrightText: 2026 RitzDaCat <49771174+RitzDaCat@users.noreply.github.com>

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#include "drm_safety_margin.h"

#include <algorithm>

using namespace std::chrono_literals;

namespace KWin
{

void DrmSafetyMargin::reset(std::chrono::nanoseconds refreshDuration, std::chrono::nanoseconds ceiling)
{
    m_ceiling = std::max(ceiling, 0ns);
    m_guard = std::max(refreshDuration / s_guardDivisor, 1ns);
    m_headroom = std::max(refreshDuration / s_headroomDivisor, 1ns);
    m_allowance = m_ceiling;
    m_provenUnsafeLead = -1ns;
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
    if (++m_windowOutcomes >= s_windowSize) {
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

} // namespace KWin
