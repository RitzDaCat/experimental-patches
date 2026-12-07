/*
    SPDX-FileCopyrightText: 2026 RitzDaCat <49771174+RitzDaCat@users.noreply.github.com>

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#include "drm_safety_margin.h"

#include <QTest>

using namespace KWin;
using namespace std::chrono_literals;

// 240 Hz with a 461.4 us vblank and the stock 1 ms allowance on top
static constexpr std::chrono::nanoseconds s_refresh = 4'166'666ns;
static constexpr std::chrono::nanoseconds s_ceiling = 1'461'400ns;
static constexpr std::chrono::nanoseconds s_guard = s_refresh / DrmSafetyMargin::s_guardDivisor;
static constexpr std::chrono::nanoseconds s_headroom = s_refresh / DrmSafetyMargin::s_headroomDivisor;

class DrmSafetyMarginTest : public QObject
{
    Q_OBJECT
private Q_SLOTS:
    void testCleanWindowsDescendToFloor();
    void testMissIsNeverRevisited();
    void testTransientMissRelaxesAfterSustainedCleanWindows();
    void testTwoMissesRestoreCeiling();
    void testMissAtStockLeadIsIgnored();
};

// Every commit lands exactly on the allowance and hits.
static void runCleanWindows(DrmSafetyMargin &margin, int windows)
{
    for (int window = 0; window < windows; window++) {
        for (unsigned int i = 0; i < DrmSafetyMargin::s_windowSize; i++) {
            margin.addOutcome(margin.allowance(), true);
        }
    }
}

void DrmSafetyMarginTest::testCleanWindowsDescendToFloor()
{
    DrmSafetyMargin margin;
    margin.reset(s_refresh, s_ceiling);
    QCOMPARE(margin.allowance().count(), s_ceiling.count());

    runCleanWindows(margin, 1);
    QCOMPARE(margin.allowance().count(), (s_ceiling - (s_ceiling - s_guard) / DrmSafetyMargin::s_stepDivisor).count());

    runCleanWindows(margin, 64);
    QCOMPARE(margin.allowance().count(), s_guard.count());
}

void DrmSafetyMarginTest::testMissIsNeverRevisited()
{
    DrmSafetyMargin margin;
    margin.reset(s_refresh, s_ceiling);
    runCleanWindows(margin, 4);
    const auto missedLead = margin.allowance();

    margin.addOutcome(missedLead, false);
    QCOMPARE(margin.provenUnsafeLead().count(), missedLead.count());
    QCOMPARE(margin.allowance().count(), (missedLead + (s_ceiling - missedLead) / 2).count());

    runCleanWindows(margin, DrmSafetyMargin::s_relaxCleanWindows);
    QCOMPARE(margin.provenUnsafeLead().count(), missedLead.count());
    QCOMPARE(margin.allowance().count(), (missedLead + s_headroom).count());
}

void DrmSafetyMarginTest::testTransientMissRelaxesAfterSustainedCleanWindows()
{
    DrmSafetyMargin margin;
    margin.reset(s_refresh, s_ceiling);
    runCleanWindows(margin, 4);
    const auto missedLead = margin.allowance();

    margin.addOutcome(missedLead, false);
    QCOMPARE(margin.provenUnsafeLead().count(), missedLead.count());

    runCleanWindows(margin, DrmSafetyMargin::s_relaxCleanWindows + 1);
    const auto expectedRelax = std::max(s_headroom / 2, s_guard);
    QCOMPARE(margin.provenUnsafeLead().count(), (missedLead - expectedRelax).count());
    QVERIFY(margin.allowance() < missedLead + s_headroom);
}

void DrmSafetyMarginTest::testTwoMissesRestoreCeiling()
{
    DrmSafetyMargin margin;
    margin.reset(s_refresh, s_ceiling);
    runCleanWindows(margin, 8);

    margin.addOutcome(margin.allowance(), false);
    margin.addOutcome(margin.allowance(), false);
    QCOMPARE(margin.allowance().count(), s_ceiling.count());
}

void DrmSafetyMarginTest::testMissAtStockLeadIsIgnored()
{
    DrmSafetyMargin margin;
    margin.reset(s_refresh, s_ceiling);

    margin.addOutcome(s_ceiling, false);
    QCOMPARE(margin.provenUnsafeLead().count(), -1);

    runCleanWindows(margin, 64);
    QCOMPARE(margin.allowance().count(), s_guard.count());
}

QTEST_GUILESS_MAIN(DrmSafetyMarginTest)
#include "drmSafetyMarginTest.moc"
