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
#include <array>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/utsname.h>
#include <unistd.h>

namespace KWin::LatencyExperiment
{

Policy policy;

static constexpr int s_maxTelemetrySampleDivisor = 4096;
static constexpr off_t s_maxAllowedKernelFileBytes = 256;

uint64_t telemetrySampleDivisor(const char *variable, int fallback)
{
    return static_cast<uint64_t>(std::clamp(environmentVariableIntValue(variable).value_or(fallback), 1, s_maxTelemetrySampleDivisor));
}

static QByteArray readRootOwnedAllowedKernel()
{
    struct stat dirStat{};
    if (lstat(s_allowedKernelDir, &dirStat) != 0
        || !S_ISDIR(dirStat.st_mode)
        || dirStat.st_uid != 0
        || (dirStat.st_mode & (S_IWGRP | S_IWOTH)) != 0) {
        return {};
    }

    const int fd = open(s_allowedKernelPath, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) {
        return {};
    }

    struct stat fileStat{};
    if (fstat(fd, &fileStat) != 0
        || !S_ISREG(fileStat.st_mode)
        || fileStat.st_uid != 0
        || (fileStat.st_mode & (S_IWGRP | S_IWOTH)) != 0
        || fileStat.st_size <= 0
        || fileStat.st_size > s_maxAllowedKernelFileBytes) {
        close(fd);
        return {};
    }

    std::array<char, s_maxAllowedKernelFileBytes> buffer{};
    const ssize_t bytesRead = read(fd, buffer.data(), buffer.size());
    close(fd);
    if (bytesRead <= 0) {
        return {};
    }

    QByteArray line(buffer.data(), static_cast<qsizetype>(bytesRead));
    const qsizetype newline = line.indexOf('\n');
    if (newline >= 0) {
        line.truncate(newline);
    }
    while (!line.isEmpty() && (line.endsWith('\r') || line.endsWith(' ') || line.endsWith('\t'))) {
        line.chop(1);
    }
    return line;
}

static bool computeKernelAllowed()
{
    QByteArray expectedRelease = qgetenv("KWIN_COMPOSITOR_EXPERIMENT_KERNEL_RELEASE");
    if (expectedRelease.isEmpty()) {
        expectedRelease = readRootOwnedAllowedKernel();
    }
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
    bool nvidiaOutputLut;
    bool linearCursorOffload;
    bool tearingWithOtherPlanes;
    bool earlyBufferApply;
    bool directScanoutFirst;
    bool nvidiaInFenceSubmit;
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
        .nvidiaOutputLut = environmentVariableIntValue("KWIN_NVIDIA_OUTPUT_LUT").value_or(1) == 1,
        .linearCursorOffload = environmentVariableIntValue("KWIN_LINEAR_CURSOR_OFFLOAD").value_or(1) == 1,
        .tearingWithOtherPlanes = environmentVariableIntValue("KWIN_TEARING_WITH_OTHER_PLANES").value_or(1) == 1,
        .earlyBufferApply = environmentVariableIntValue("KWIN_EARLY_BUFFER_APPLY").value_or(1) == 1,
        .directScanoutFirst = environmentVariableIntValue("KWIN_DIRECT_SCANOUT_FIRST").value_or(1) == 1,
        .nvidiaInFenceSubmit = environmentVariableIntValue("KWIN_NVIDIA_IN_FENCE_SUBMIT").value_or(0) == 1,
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
    policy.nvidiaOutputLut.store(active && settings.nvidiaOutputLut, std::memory_order_relaxed);
    policy.linearCursorOffload.store(active && settings.linearCursorOffload, std::memory_order_relaxed);
    policy.tearingWithOtherPlanes.store(active && settings.tearingWithOtherPlanes, std::memory_order_relaxed);
    policy.earlyBufferApply.store(active && settings.earlyBufferApply, std::memory_order_relaxed);
    policy.directScanoutFirst.store(active && settings.directScanoutFirst, std::memory_order_relaxed);
    policy.nvidiaInFenceSubmit.store(active && settings.nvidiaInFenceSubmit, std::memory_order_relaxed);

    // "I installed it and saw no difference" is the report a kernel mismatch or
    // an Enabled=false override produces, so the active policy has to be stated
    // rather than inferred. This runs on policy application only, never on a
    // frame path.
    qCDebug(KWIN_CORE, "Latency experiment policy: active=%d (kernel gate=%d, enabled=%d), margin mode=%d, budget mode=%d, vrr coalescing=%d, margin=%dus, adaptive drm safety margin=%d, nvidia output lut=%d, linear cursor offload=%d, tearing with other planes=%d, early buffer apply=%d, direct scanout first=%d, nvidia in-fence submit=%d",
            active ? 1 : 0, kernelAllowed() ? 1 : 0, settings.enabled ? 1 : 0,
            LatencyExperiment::schedulerMarginMode(), LatencyExperiment::renderBudgetMode(), LatencyExperiment::vrrRepaintCoalescing() ? 1 : 0,
            policy.schedulerMarginUs.load(std::memory_order_relaxed), LatencyExperiment::adaptiveSafetyMargin() ? 1 : 0,
            LatencyExperiment::nvidiaOutputLut() ? 1 : 0, LatencyExperiment::linearCursorOffload() ? 1 : 0,
            LatencyExperiment::tearingWithOtherPlanes() ? 1 : 0, LatencyExperiment::earlyBufferApply() ? 1 : 0,
            LatencyExperiment::directScanoutFirst() ? 1 : 0, LatencyExperiment::nvidiaInFenceSubmit() ? 1 : 0);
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
        .nvidiaOutputLut = group.readEntry("NvidiaOutputLut", defaults.nvidiaOutputLut),
        .linearCursorOffload = group.readEntry("LinearCursorOffload", defaults.linearCursorOffload),
        .tearingWithOtherPlanes = group.readEntry("TearingWithOtherPlanes", defaults.tearingWithOtherPlanes),
        .earlyBufferApply = group.readEntry("EarlyBufferApply", defaults.earlyBufferApply),
        .directScanoutFirst = group.readEntry("DirectScanoutFirst", defaults.directScanoutFirst),
        .nvidiaInFenceSubmit = group.readEntry("NvidiaInFenceSubmit", defaults.nvidiaInFenceSubmit),
    });
}

// Wired once, from the first caller on the main thread after Application has
// opened kwinrc. KConfigWatcher reloads the config before it emits, so
//   kwriteconfig6 --file kwinrc --group LatencyExperiment --key Enabled true --notify
// lands in the running compositor with no logout and no reconfigure round trip.
void ensureLoaded()
{
    static bool envApplied = false;
    static bool wired = false;
    if (wired) {
        return;
    }
    // Environment defaults once, so a caller without an Application (the DRM
    // unit tests) still runs against a defined policy without overwriting
    // explicit test overrides on subsequent calls.
    if (!envApplied) {
        envApplied = true;
        apply(environmentDefaults());
    }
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
