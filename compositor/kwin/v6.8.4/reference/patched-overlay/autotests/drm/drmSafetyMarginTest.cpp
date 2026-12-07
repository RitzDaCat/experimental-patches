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
    void testLowRefreshScalesWindowAndCapsBounds();
    void testCommitOverheadLearnsAndRejectsSingleSpike();
};

// Every commit lands exactly on the allowance and hits.
static void runCleanWindows(DrmSafetyMargin &margin, int windows)
{
    for (int window = 0; window < windows; window++) {
        for (unsigned int i = 0; i < margin.windowSize(); i++) {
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

void DrmSafetyMarginTest::testLowRefreshScalesWindowAndCapsBounds()
{
    constexpr std::chrono::nanoseconds refresh60Hz = 16'666'666ns;
    constexpr std::chrono::nanoseconds ceiling60Hz = 1'500'000ns;
    DrmSafetyMargin margin;
    margin.reset(refresh60Hz, ceiling60Hz);
    QCOMPARE(margin.windowSize(), 64u);

    runCleanWindows(margin, 64);
    // Capped at 5 us instead of refresh60Hz / 2048 (8.1 us)
    QCOMPARE(margin.allowance().count(), 5'000);
}

void DrmSafetyMarginTest::testCommitOverheadLearnsAndRejectsSingleSpike()
{
    DrmCommitOverhead overhead;
    overhead.reset(s_refresh);
    QCOMPARE(overhead.windowSize(), 256u);
    QCOMPARE(overhead.allowance().count(), 250'000);

    // First sample warms immediately instead of sitting at stock 1 ms
    overhead.addSample(90'000ns);
    const auto warmed = overhead.allowance();
    QVERIFY(warmed < 100'000ns);

    // Single transient spike raises temporary emergency allowance then clears
    overhead.addSample(800'000ns);
    QVERIFY(overhead.allowance() >= 800'000ns);
    for (unsigned int i = 0; i < DrmCommitOverhead::s_emergencyCommits; i++) {
        overhead.addSample(90'000ns);
    }
    QCOMPARE(overhead.allowance().count(), warmed.count());

    // Repeated tail promotes persistent allowance immediately
    overhead.addSample(300'000ns);
    overhead.addSample(280'000ns);
    QVERIFY(overhead.allowance() >= 280'000ns);
}

QTEST_GUILESS_MAIN(DrmSafetyMarginTest)
#include "drmSafetyMarginTest.moc"
