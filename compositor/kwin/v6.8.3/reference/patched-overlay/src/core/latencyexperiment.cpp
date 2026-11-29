/*
    SPDX-FileCopyrightText: 2026 RitzDaCat <49771174+RitzDaCat@users.noreply.github.com>

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#include "core/latencyexperiment.h"
#include "main.h"
#include "utils/common.h"
#include "utils/envvar.h"

#include <KConfigGroup>
#include <KConfigWatcher>
#include <KSharedConfig>

#include <QCoreApplication>

#include <algorithm>
#include <sys/utsname.h>

namespace KWin::LatencyExperiment
{

Policy policy;

static constexpr int s_maxTelemetrySampleDivisor = 4096;

uint64_t telemetrySampleDivisor(const char *variable, int fallback)
{
    return static_cast<uint64_t>(std::clamp(environmentVariableIntValue(variable).value_or(fallback), 1, s_maxTelemetrySampleDivisor));
}

static bool computeKernelAllowed()
{
    QByteArray expectedRelease = qgetenv("KWIN_COMPOSITOR_EXPERIMENT_KERNEL_RELEASE");
#ifdef KWIN_LATENCY_BAKED_KERNEL_RELEASE
    // The package bakes the build machine's kernel release in so the gate
    // holds with no environment.d profile; the variable stays as an override
    // (set it to any other string to fail closed to stock behaviour).
    if (expectedRelease.isEmpty()) {
        expectedRelease = KWIN_LATENCY_BAKED_KERNEL_RELEASE;
    }
#endif
    if (expectedRelease.isEmpty()) {
        return false;
    }

    struct utsname systemInfo;
    return uname(&systemInfo) == 0 && expectedRelease == systemInfo.release;
}

// Function-local statics: the callers cache these in their own load-time
// statics, and a namespace-scope static here would be read before it is
// initialised by any translation unit that runs earlier.
bool kernelAllowed()
{
    static const bool allowed = computeKernelAllowed();
    return allowed;
}

bool captureEnabled()
{
    static const bool enabled = kernelAllowed() && qEnvironmentVariableIntValue("KWIN_LATENCY_CAPTURE") == 1;
    return enabled;
}

// The requested policy, before the kernel gate is applied. The boot-time
// defaults come from the environment, so every KWIN_* variable already
// documented keeps working, and each kwinrc key overrides its default. None
// of this is read on a frame path. apply() bounds the numbers.
struct PolicySettings
{
    bool enabled;
    int schedulerMarginMode;
    int renderBudgetMode;
    // Coalesce non-foreground VRR damage to the active surface's measured cadence.
    bool vrrRepaintCoalescing;
    int schedulerMarginUs;
    bool adaptiveSafetyMargin;
    bool tearingWithOtherPlanes;
    bool earlyBufferApply;
};

static PolicySettings readEnvironmentDefaults()
{
    return PolicySettings{
        .enabled = environmentVariableIntValue("KWIN_LATENCY_EXPERIMENT").value_or(1) == 1,
        .schedulerMarginMode = environmentVariableIntValue("KWIN_ADAPTIVE_COMPOSITOR_MARGIN").value_or(s_maxPolicyMode),
        .renderBudgetMode = environmentVariableIntValue("KWIN_ADAPTIVE_RENDER_BUDGET").value_or(s_maxPolicyMode),
        .vrrRepaintCoalescing = environmentVariableIntValue("KWIN_VRR_REPAINT_COALESCING").value_or(1) == 1,
        .schedulerMarginUs = environmentVariableIntValue("KWIN_COMPOSITOR_SCHEDULING_MARGIN_US").value_or(s_stockSchedulerMarginUs),
        .adaptiveSafetyMargin = environmentVariableIntValue("KWIN_ADAPTIVE_DRM_SAFETY_MARGIN").value_or(1) == 1,
        .tearingWithOtherPlanes = environmentVariableIntValue("KWIN_TEARING_WITH_OTHER_PLANES").value_or(1) == 1,
        .earlyBufferApply = environmentVariableIntValue("KWIN_EARLY_BUFFER_APPLY").value_or(1) == 1,
    };
}

static const PolicySettings &environmentDefaults()
{
    static const PolicySettings defaults = readEnvironmentDefaults();
    return defaults;
}

// The exact-kernel gate is the outer AND condition rather than the enable: a
// tester on a different kernel cannot switch the experiment on from kwinrc.
// "Disabled" means the stock policy values are driven onto the same code paths.
static void apply(const PolicySettings &settings)
{
    const bool active = kernelAllowed() && settings.enabled;
    policy.schedulerMarginMode.store(active ? std::clamp(settings.schedulerMarginMode, 0, s_maxPolicyMode) : 0, std::memory_order_relaxed);
    policy.renderBudgetMode.store(active ? std::clamp(settings.renderBudgetMode, 0, s_maxPolicyMode) : 0, std::memory_order_relaxed);
    policy.vrrRepaintCoalescing.store(active && settings.vrrRepaintCoalescing, std::memory_order_relaxed);
    policy.schedulerMarginUs.store(active ? std::clamp(settings.schedulerMarginUs, 0, s_maxSchedulerMarginUs) : s_stockSchedulerMarginUs, std::memory_order_relaxed);
    policy.adaptiveSafetyMargin.store(active && settings.adaptiveSafetyMargin, std::memory_order_relaxed);
    policy.tearingWithOtherPlanes.store(active && settings.tearingWithOtherPlanes, std::memory_order_relaxed);
    policy.earlyBufferApply.store(active && settings.earlyBufferApply, std::memory_order_relaxed);

    // "I installed it and saw no difference" is the report a kernel mismatch or
    // an Enabled=false override produces, so the active policy has to be stated
    // rather than inferred. This runs on policy application only, never on a
    // frame path.
    qCDebug(KWIN_CORE, "Latency experiment policy: active=%d (kernel gate=%d, enabled=%d), margin mode=%d, budget mode=%d, vrr coalescing=%d, margin=%dus, adaptive drm safety margin=%d, tearing with other planes=%d, early buffer apply=%d",
            active ? 1 : 0, kernelAllowed() ? 1 : 0, settings.enabled ? 1 : 0,
            LatencyExperiment::schedulerMarginMode(), LatencyExperiment::renderBudgetMode(), LatencyExperiment::vrrRepaintCoalescing() ? 1 : 0,
            policy.schedulerMarginUs.load(std::memory_order_relaxed), LatencyExperiment::adaptiveSafetyMargin() ? 1 : 0,
            LatencyExperiment::tearingWithOtherPlanes() ? 1 : 0, LatencyExperiment::earlyBufferApply() ? 1 : 0);
}

static void load(const KSharedConfig::Ptr &config)
{
    const PolicySettings &defaults = environmentDefaults();
    const KConfigGroup group = config->group(QStringLiteral("LatencyExperiment"));
    apply(PolicySettings{
        .enabled = group.readEntry("Enabled", defaults.enabled),
        .schedulerMarginMode = group.readEntry("SchedulerMarginMode", defaults.schedulerMarginMode),
        .renderBudgetMode = group.readEntry("RenderBudgetMode", defaults.renderBudgetMode),
        .vrrRepaintCoalescing = group.readEntry("VrrRepaintCoalescing", defaults.vrrRepaintCoalescing),
        .schedulerMarginUs = group.readEntry("SchedulerMarginUs", defaults.schedulerMarginUs),
        .adaptiveSafetyMargin = group.readEntry("AdaptiveSafetyMargin", defaults.adaptiveSafetyMargin),
        .tearingWithOtherPlanes = group.readEntry("TearingWithOtherPlanes", defaults.tearingWithOtherPlanes),
        .earlyBufferApply = group.readEntry("EarlyBufferApply", defaults.earlyBufferApply),
    });
}

// Wired once, from the first caller on the main thread after Application has
// opened kwinrc. KConfigWatcher reloads the config before it emits, so
//   kwriteconfig6 --file kwinrc --group LatencyExperiment --key Enabled true --notify
// lands in the running compositor with no logout and no reconfigure round trip.
void ensureLoaded()
{
    static bool wired = false;
    if (wired) {
        return;
    }
    // Environment defaults first, so a caller without an Application (the DRM
    // unit tests) still runs against a defined policy.
    apply(environmentDefaults());
    // Not kwinApp(): that static_casts QCoreApplication::instance() behind a
    // Q_ASSERT the release build compiles out, so in testMockDrm -- a plain
    // QTest application -- it hands back a bogus Application and reading
    // config() off it segfaults. A checked cast is the difference between
    // "no Application" and "not our Application".
    Application *const application = qobject_cast<Application *>(QCoreApplication::instance());
    if (!application || !application->config()) {
        return;
    }
    wired = true;

    const KSharedConfig::Ptr config = application->config();
    load(config);
    // Deliberately never destroyed. The watcher outlives every user, and
    // running its destructor during static destruction would touch a D-Bus
    // connection that QCoreApplication has already torn down.
    auto *watcher = new KConfigWatcher::Ptr(KConfigWatcher::create(config));
    QObject::connect(watcher->data(), &KConfigWatcher::configChanged, watcher->data(), [config](const KConfigGroup &group, const QByteArrayList &) {
        if (group.name() == QLatin1StringView("LatencyExperiment")) {
            load(config);
        }
    });
}

} // namespace KWin::LatencyExperiment
