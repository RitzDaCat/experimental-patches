/*
    KWin - the KDE window manager
    This file is part of the KDE project.

    SPDX-FileCopyrightText: 2022 Xaver Hugl <xaver.hugl@gmail.com>

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#include <QSignalSpy>
#include <QSize>
#include <QTest>

#include "mock_drm.h"

#include "core/gpumanager.h"
#include "core/graphicsbuffer.h"
#include "core/latencyexperiment.h"
#include "core/outputlayer.h"
#include "core/session.h"
#include "drm_backend.h"
#include "drm_buffer.h"
#include "drm_colorop.h"
#include "drm_commit.h"
#include "drm_connector.h"
#include "drm_crtc.h"
#include "drm_egl_backend.h"
#include "drm_egl_layer.h"
#include "drm_gpu.h"
#include "drm_layer.h"
#include "drm_output.h"
#include "drm_pipeline.h"
#include "drm_plane.h"
#include "drm_pointer.h"
#include "drm_render_backend.h"
#include "wayland/clientconnection.h"
#include "wayland/display.h"
#include "wayland/drmlease_v1.h"
#include "wayland/drmlease_v1_p.h"

#include <QScopeGuard>
#include <array>
#include <drm_fourcc.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <sys/utsname.h>

using namespace KWin;

Q_LOGGING_CATEGORY(KWIN_CORE, "kwin_core", QtWarningMsg)
Q_LOGGING_CATEGORY(KWIN_OPENGL, "kwin_scene_opengl", QtWarningMsg)
Q_LOGGING_CATEGORY(KWIN_VIRTUALKEYBOARD, "kwin_virtualkeyboard", QtWarningMsg)

static std::unique_ptr<MockGpu> findPrimaryDevice(int crtcCount)
{
    const int deviceCount = drmGetDevices2(0, nullptr, 0);
    if (deviceCount <= 0) {
        return nullptr;
    }

    QList<drmDevice *> devices(deviceCount);
    if (drmGetDevices2(0, devices.data(), devices.size()) < 0) {
        return nullptr;
    }
    auto deviceCleanup = qScopeGuard([&devices]() {
        drmFreeDevices(devices.data(), devices.size());
    });

    for (drmDevice *device : std::as_const(devices)) {
        if (device->available_nodes & (1 << DRM_NODE_PRIMARY)) {
            int fd = open(device->nodes[DRM_NODE_PRIMARY], O_RDWR | O_CLOEXEC);
            if (fd != -1) {
                return std::make_unique<MockGpu>(fd, device->nodes[DRM_NODE_PRIMARY], crtcCount);
            }
        }
    }

    return nullptr;
}

class DrmTest : public QObject
{
    Q_OBJECT
private Q_SLOTS:
    void init();
    void cleanup();

    void testAmsDetection();
    void testOutputDetection_data();
    void testOutputDetection();
    void testZeroModesHandling();
    void testModeFiltering_data();
    void testModeFiltering();
    void testModeGeneration_data();
    void testModeGeneration();
    void testConnectorLifetime();
    void testModeset_data();
    void testModeset();
    void testVrrChange();
    void testLeaseDisconnectReconnect();
    void testLeaseAvailableWhenClientExitsBeforeQueuedReoffer();
    void testNvidiaOutputLutReplacesGammaLut();
    void testNvidiaOutputLutEncodesPq();
    void testNvidiaVendorPlaneColorPipeline();
    void testNvidiaVendorPlaneTmoPipeline();
    void testMultiMonitorDedicatedOverlayAssignment();
    void testSteadyStatePresentCacheAndSourceRectEpsilon();
    void testSteadyStateDeltaCommit();
    void testAsyncCursorMoveSkipsRedundantAtomicTest();
    void testExplicitSignaledAcquireFenceSkipsExport();
    void testNvidiaInFenceCommitAndFallback();
    void testImmediateBatchRenderLoopDispatch();
    void testQueuedMergeTearing();
    void testUnsignaledReadFenceHoldsCommit();
    void testReadFenceWaitNeedsAtomic_data();
    void testReadFenceWaitNeedsAtomic();
};

static void verifyCleanup(MockGpu *mockGpu)
{
    QVERIFY(mockGpu->drmConnectors.isEmpty());
    QVERIFY(mockGpu->drmEncoders.isEmpty());
    QVERIFY(mockGpu->drmCrtcs.isEmpty());
    QVERIFY(mockGpu->drmPlanes.isEmpty());
    QVERIFY(mockGpu->drmPlaneRes.isEmpty());
    QVERIFY(mockGpu->fbs.isEmpty());
    QVERIFY(mockGpu->drmProps.isEmpty());
    QVERIFY(mockGpu->drmObjectProperties.isEmpty());
    QVERIFY(mockGpu->drmPropertyBlobs.isEmpty());
}

void DrmTest::init()
{
    // as this is not an integration test, we need to initialize it manually
    GpuManager::s_self = std::make_unique<GpuManager>();
}

void DrmTest::cleanup()
{
    GpuManager::s_self.reset();
}

void DrmTest::testAmsDetection()
{
    const auto session = Session::create(Session::Type::Noop);
    const auto backend = std::make_unique<DrmBackend>(session.get());

    // gpu without planes should use legacy mode
    {
        const auto mockGpu = findPrimaryDevice(0);
        auto gpu = std::make_unique<DrmGpu>(backend.get(), mockGpu->fd, DrmDevice::open(mockGpu->devNode));
        QVERIFY(!gpu->atomicModeSetting());
    }

    // gpu with planes should use AMS
    {
        const auto mockGpu = findPrimaryDevice(0);
        mockGpu->planes << std::make_shared<MockPlane>(mockGpu.get(), PlaneType::Primary, 0);
        auto gpu = std::make_unique<DrmGpu>(backend.get(), mockGpu->fd, DrmDevice::open(mockGpu->devNode));
        gpu = std::make_unique<DrmGpu>(backend.get(), mockGpu->fd, DrmDevice::open(mockGpu->devNode));
        QVERIFY(gpu->atomicModeSetting());
    }

    // but not if the kernel doesn't allow it
    {
        const auto mockGpu = findPrimaryDevice(0);
        mockGpu->deviceCaps[MOCKDRM_DEVICE_CAP_ATOMIC] = 0;
        auto gpu = std::make_unique<DrmGpu>(backend.get(), mockGpu->fd, DrmDevice::open(mockGpu->devNode));
        QVERIFY(!gpu->atomicModeSetting());
        gpu.reset();
        verifyCleanup(mockGpu.get());
    }
}

void DrmTest::testOutputDetection_data()
{
    QTest::addColumn<bool>("atomicModeSetting");

    QTest::addRow("AMS") << true;
    QTest::addRow("legacy") << false;
}

void DrmTest::testOutputDetection()
{
    const auto mockGpu = findPrimaryDevice(5);
    QFETCH(bool, atomicModeSetting);
    mockGpu->deviceCaps[MOCKDRM_DEVICE_CAP_ATOMIC] = atomicModeSetting;

    const auto one = std::make_shared<MockConnector>(mockGpu.get());
    const auto two = std::make_shared<MockConnector>(mockGpu.get());
    const auto vr = std::make_shared<MockConnector>(mockGpu.get(), true);
    mockGpu->connectors.push_back(one);
    mockGpu->connectors.push_back(two);
    mockGpu->connectors.push_back(vr);

    const auto session = Session::create(Session::Type::Noop);
    const auto backend = std::make_unique<DrmBackend>(session.get());
    auto gpu = std::make_unique<DrmGpu>(backend.get(), mockGpu->fd, DrmDevice::open(mockGpu->devNode));
    QVERIFY(gpu->updateOutputs());
    const auto renderBackend = backend->createOpenGLBackend(gpu->renderDevice());

    // 3 outputs should be detected, one of them non-desktop
    const auto outputs = gpu->drmOutputs();
    QCOMPARE(outputs.size(), 3);
    const auto vrOutput = std::find_if(outputs.begin(), outputs.end(), [](const auto &output) {
        return output->isNonDesktop();
    });
    QVERIFY(vrOutput != outputs.end());
    QVERIFY(static_cast<DrmOutput *>(*vrOutput)->connector()->id() == vr->id);

    // test hotunplugging
    mockGpu->connectors.removeOne(one);
    QVERIFY(gpu->updateOutputs());
    QCOMPARE(gpu->drmOutputs().size(), 2);

    // test hotplugging
    mockGpu->connectors.push_back(one);
    QVERIFY(gpu->updateOutputs());
    QCOMPARE(gpu->drmOutputs().size(), 3);

    // connector state changing to disconnected should count as a hotunplug
    one->connection = DRM_MODE_DISCONNECTED;
    QVERIFY(gpu->updateOutputs());
    QCOMPARE(gpu->drmOutputs().size(), 2);

    // don't crash if all connectors are disconnected
    two->connection = DRM_MODE_DISCONNECTED;
    vr->connection = DRM_MODE_DISCONNECTED;
    QVERIFY(gpu->updateOutputs());
    QVERIFY(gpu->drmOutputs().empty());

    gpu.reset();
    verifyCleanup(mockGpu.get());
}

void DrmTest::testZeroModesHandling()
{
    const auto mockGpu = findPrimaryDevice(5);

    const auto conn = std::make_shared<MockConnector>(mockGpu.get());
    mockGpu->connectors.push_back(conn);

    const auto session = Session::create(Session::Type::Noop);
    const auto backend = std::make_unique<DrmBackend>(session.get());
    auto gpu = std::make_unique<DrmGpu>(backend.get(), mockGpu->fd, DrmDevice::open(mockGpu->devNode));
    const auto renderBackend = backend->createOpenGLBackend(gpu->renderDevice());

    // connector with zero modes should be ignored
    conn->modes.clear();
    QVERIFY(gpu->updateOutputs());
    QVERIFY(gpu->drmOutputs().empty());

    // once it has modes, it should be detected
    conn->addMode(1920, 1080, 60);
    QVERIFY(gpu->updateOutputs());
    QCOMPARE(gpu->drmOutputs().size(), 1);

    // if an update says it has no modes anymore but it's still connected, ignore that
    conn->modes.clear();
    QVERIFY(gpu->updateOutputs());
    QCOMPARE(gpu->drmOutputs().size(), 1);
    QVERIFY(!gpu->drmOutputs().constFirst()->modes().empty());

    gpu.reset();
    verifyCleanup(mockGpu.get());
}

void DrmTest::testModeFiltering_data()
{
    QTest::addColumn<QSize>("smallModeSize");
    QTest::addColumn<bool>("preferredMode");
    QTest::addColumn<bool>("expectSmallMode");

    QTest::newRow("preferred-small")
        << QSize(320, 240) << true << true;

    QTest::newRow("non-preferred-small")
        << QSize(320, 240) << false << false;

    QTest::newRow("minimum-size")
        << QSize(640, 480) << false << true;
}

void DrmTest::testModeFiltering()
{
    QFETCH(QSize, smallModeSize);
    QFETCH(bool, preferredMode);
    QFETCH(bool, expectSmallMode);

    const auto mockGpu = findPrimaryDevice(5);

    const auto conn = std::make_shared<MockConnector>(mockGpu.get());
    conn->modes.clear();
    conn->addMode(1920, 1080, 60);
    conn->addMode(smallModeSize.width(), smallModeSize.height(), 60, preferredMode);
    mockGpu->connectors.push_back(conn);

    const auto session = Session::create(Session::Type::Noop);
    const auto backend = std::make_unique<DrmBackend>(session.get());
    auto gpu = std::make_unique<DrmGpu>(
        backend.get(), mockGpu->fd, DrmDevice::open(mockGpu->devNode));
    const auto renderBackend = backend->createOpenGLBackend(gpu->renderDevice());

    QVERIFY(gpu->updateOutputs());
    QCOMPARE(gpu->drmOutputs().size(), 1);

    const auto modes = gpu->drmOutputs().front()->modes();
    QCOMPARE(modes.size(), expectSmallMode ? 2 : 1);

    bool foundNormalMode = false;
    bool foundSmallMode = false;
    for (const auto &mode : modes) {
        if (mode->size() == QSize(1920, 1080)) {
            foundNormalMode = true;
        }
        if (mode->size() == smallModeSize) {
            foundSmallMode = true;
        }
    }

    QVERIFY(foundNormalMode);
    QCOMPARE(foundSmallMode, expectSmallMode);

    gpu.reset();
    verifyCleanup(mockGpu.get());
}

// because QFETCH as a macro doesn't like commas in the type name
using Mode = std::pair<QSize, uint32_t>;

void DrmTest::testModeGeneration_data()
{
    QTest::addColumn<Mode>("nativeMode");
    QTest::addColumn<QList<Mode>>("expectedModes");

    QTest::newRow("2160p") << std::make_pair(QSize(3840, 2160), 60u) << QList<Mode>{
        std::make_pair(QSize(1600, 1200), 60),
        std::make_pair(QSize(1280, 1024), 60),
        std::make_pair(QSize(1024, 768), 60),
        std::make_pair(QSize(2560, 1600), 60),
        std::make_pair(QSize(1920, 1200), 60),
        std::make_pair(QSize(1280, 800), 60),
        std::make_pair(QSize(3840, 2160), 60),
        std::make_pair(QSize(3200, 1800), 60),
        std::make_pair(QSize(2880, 1620), 60),
        std::make_pair(QSize(2560, 1440), 60),
        std::make_pair(QSize(1920, 1080), 60),
        std::make_pair(QSize(1600, 900), 60),
        std::make_pair(QSize(1368, 768), 60),
        std::make_pair(QSize(1280, 720), 60),
    };

    QTest::newRow("2160p") << std::make_pair(QSize(3840, 2160), 120u) << QList<Mode>{
        std::make_pair(QSize(1600, 1200), 120),
        std::make_pair(QSize(1280, 1024), 120),
        std::make_pair(QSize(1024, 768), 120),
        std::make_pair(QSize(2560, 1600), 120),
        std::make_pair(QSize(1920, 1200), 120),
        std::make_pair(QSize(1280, 800), 120),
        std::make_pair(QSize(3840, 2160), 120),
        std::make_pair(QSize(3200, 1800), 120),
        std::make_pair(QSize(2880, 1620), 120),
        std::make_pair(QSize(2560, 1440), 120),
        std::make_pair(QSize(1920, 1080), 120),
        std::make_pair(QSize(1600, 900), 120),
        std::make_pair(QSize(1368, 768), 120),
        std::make_pair(QSize(1280, 720), 120),
        std::make_pair(QSize(1600, 1200), 60),
        std::make_pair(QSize(1280, 1024), 60),
        std::make_pair(QSize(1024, 768), 60),
        std::make_pair(QSize(2560, 1600), 60),
        std::make_pair(QSize(1920, 1200), 60),
        std::make_pair(QSize(1280, 800), 60),
        std::make_pair(QSize(3840, 2160), 60),
        std::make_pair(QSize(3200, 1800), 60),
        std::make_pair(QSize(2880, 1620), 60),
        std::make_pair(QSize(2560, 1440), 60),
        std::make_pair(QSize(1920, 1080), 60),
        std::make_pair(QSize(1600, 900), 60),
        std::make_pair(QSize(1368, 768), 60),
        std::make_pair(QSize(1280, 720), 60),
    };

    QTest::newRow("1440p") << std::make_pair(QSize(2560, 1440), 60u) << QList<Mode>{
        std::make_pair(QSize(1600, 1200), 60),
        std::make_pair(QSize(1280, 1024), 60),
        std::make_pair(QSize(1024, 768), 60),
        std::make_pair(QSize(1920, 1200), 60),
        std::make_pair(QSize(1280, 800), 60),
        std::make_pair(QSize(2560, 1440), 60),
        std::make_pair(QSize(1920, 1080), 60),
        std::make_pair(QSize(1600, 900), 60),
        std::make_pair(QSize(1368, 768), 60),
        std::make_pair(QSize(1280, 720), 60),
    };
    QTest::newRow("1080p") << std::make_pair(QSize(1920, 1080), 60u) << QList<Mode>{
        std::make_pair(QSize(1280, 1024), 60),
        std::make_pair(QSize(1024, 768), 60),
        std::make_pair(QSize(1280, 800), 60),
        std::make_pair(QSize(1920, 1080), 60),
        std::make_pair(QSize(1600, 900), 60),
        std::make_pair(QSize(1368, 768), 60),
        std::make_pair(QSize(1280, 720), 60),
    };

    QTest::newRow("2160p 21:9") << std::make_pair(QSize(5120, 2160), 60u) << QList<Mode>{
        std::make_pair(QSize(5120, 2160), 60),
        std::make_pair(QSize(1600, 1200), 60),
        std::make_pair(QSize(1280, 1024), 60),
        std::make_pair(QSize(1024, 768), 60),
        std::make_pair(QSize(2560, 1600), 60),
        std::make_pair(QSize(1920, 1200), 60),
        std::make_pair(QSize(1280, 800), 60),
        std::make_pair(QSize(3840, 2160), 60),
        std::make_pair(QSize(3200, 1800), 60),
        std::make_pair(QSize(2880, 1620), 60),
        std::make_pair(QSize(2560, 1440), 60),
        std::make_pair(QSize(1920, 1080), 60),
        std::make_pair(QSize(1600, 900), 60),
        std::make_pair(QSize(1368, 768), 60),
        std::make_pair(QSize(1280, 720), 60),
    };
    QTest::newRow("1440p 21:9") << std::make_pair(QSize(3440, 1440), 60u) << QList<Mode>{
        std::make_pair(QSize(3440, 1440), 60),
        std::make_pair(QSize(1600, 1200), 60),
        std::make_pair(QSize(1280, 1024), 60),
        std::make_pair(QSize(1024, 768), 60),
        std::make_pair(QSize(1920, 1200), 60),
        std::make_pair(QSize(1280, 800), 60),
        std::make_pair(QSize(2560, 1440), 60),
        std::make_pair(QSize(1920, 1080), 60),
        std::make_pair(QSize(1600, 900), 60),
        std::make_pair(QSize(1368, 768), 60),
        std::make_pair(QSize(1280, 720), 60),
    };
    QTest::newRow("1080p 21:9") << std::make_pair(QSize(2560, 1080), 60u) << QList<Mode>{
        std::make_pair(QSize(2560, 1080), 60),
        std::make_pair(QSize(1280, 1024), 60),
        std::make_pair(QSize(1024, 768), 60),
        std::make_pair(QSize(1280, 800), 60),
        std::make_pair(QSize(1920, 1080), 60),
        std::make_pair(QSize(1600, 900), 60),
        std::make_pair(QSize(1368, 768), 60),
        std::make_pair(QSize(1280, 720), 60),
    };
}

void DrmTest::testModeGeneration()
{
    const auto mockGpu = findPrimaryDevice(5);

    const auto conn = std::make_shared<MockConnector>(mockGpu.get());
    conn->type = DRM_MODE_CONNECTOR_eDP;
    mockGpu->connectors.push_back(conn);

    const auto session = Session::create(Session::Type::Noop);
    const auto backend = std::make_unique<DrmBackend>(session.get());
    auto gpu = std::make_unique<DrmGpu>(backend.get(), mockGpu->fd, DrmDevice::open(mockGpu->devNode));
    const auto renderBackend = backend->createOpenGLBackend(gpu->renderDevice());

    QFETCH(Mode, nativeMode);
    QFETCH(QList<Mode>, expectedModes);

    const auto &[nativeSize, nativeRefreshHz] = nativeMode;

    conn->modes.clear();
    conn->addMode(nativeSize.width(), nativeSize.height(), nativeRefreshHz);
    QVERIFY(gpu->updateOutputs());
    QCOMPARE(gpu->drmOutputs().size(), 1);
    // no mode generation without the scaling property
    QCOMPARE(gpu->drmOutputs().front()->modes().size(), 1);

    mockGpu->connectors.removeAll(conn);
    QVERIFY(gpu->updateOutputs());

    conn->props.emplace_back(conn.get(), QStringLiteral("scaling mode"), 0, DRM_MODE_PROP_ENUM, QList<QByteArray>{"None", "Full", "Center", "Full aspect"});
    mockGpu->connectors.push_back(conn);
    QVERIFY(gpu->updateOutputs());

    DrmOutput *const output = gpu->drmOutputs().front();
    QCOMPARE(output->modes().size(), expectedModes.size());
    for (const auto &mode : output->modes()) {
        const auto it = std::ranges::find_if(expectedModes, [mode](const auto &expectedMode) {
            return mode->size() == expectedMode.first
                && std::round(mode->refreshRate() / 1000.0) == expectedMode.second;
        });
        QVERIFY(it != expectedModes.end());
        QVERIFY(mode->size().width() <= nativeSize.width());
        QVERIFY(mode->size().height() <= nativeSize.height());
        QCOMPARE_LE(mode->refreshRate(), nativeRefreshHz * 1000);
    }

    gpu.reset();
    verifyCleanup(mockGpu.get());
}

void DrmTest::testConnectorLifetime()
{
    // don't crash if output lifetime is extended beyond the connector
    const auto mockGpu = findPrimaryDevice(5);

    const auto conn = std::make_shared<MockConnector>(mockGpu.get());
    mockGpu->connectors.push_back(conn);

    const auto session = Session::create(Session::Type::Noop);
    const auto backend = std::make_unique<DrmBackend>(session.get());
    auto gpu = std::make_unique<DrmGpu>(backend.get(), mockGpu->fd, DrmDevice::open(mockGpu->devNode));
    const auto renderBackend = backend->createOpenGLBackend(gpu->renderDevice());

    QVERIFY(gpu->updateOutputs());
    QCOMPARE(gpu->drmOutputs().size(), 1);

    DrmOutput *const output = gpu->drmOutputs().front();

    output->ref();
    mockGpu->connectors.clear();
    QVERIFY(gpu->updateOutputs());
    output->unref();

    gpu.reset();
    verifyCleanup(mockGpu.get());
}

void DrmTest::testModeset_data()
{
    QTest::addColumn<int>("AMS");
    // TODO to uncomment this, implement page flip callbacks
    // QTest::newRow("disabled") << 0;
    QTest::newRow("enabled") << 1;
}

void DrmTest::testModeset()
{
    // to reenable, make this part of an integration test, so that kwinApp() isn't nullptr
    QSKIP("this test needs output pipelines to be enabled by default, which is no longer the case");
    // test if doing a modeset would succeed
    QFETCH(int, AMS);
    const auto mockGpu = findPrimaryDevice(5);
    mockGpu->deviceCaps[MOCKDRM_DEVICE_CAP_ATOMIC] = AMS;

    const auto conn = std::make_shared<MockConnector>(mockGpu.get());
    mockGpu->connectors.push_back(conn);

    const auto session = Session::create(Session::Type::Noop);
    const auto backend = std::make_unique<DrmBackend>(session.get());
    auto gpu = std::make_unique<DrmGpu>(backend.get(), mockGpu->fd, DrmDevice::open(mockGpu->devNode));
    const auto renderBackend = backend->createOpenGLBackend(gpu->renderDevice());

    QVERIFY(gpu->updateOutputs());
    QCOMPARE(gpu->drmOutputs().size(), 1);
    const auto output = gpu->drmOutputs().front();
    const auto layer = renderBackend->compatibleOutputLayers(output).front();
    output->renderLoop()->prepareNewFrame();
    const auto frame = std::make_shared<OutputFrame>(output->renderLoop(), std::chrono::nanoseconds(1'000'000'000'000 / output->refreshRate()));
    layer->beginFrame(frame.get());
    layer->endFrame(Region::infinite(), Region::infinite(), frame.get());
    QVERIFY(output->present({layer}, frame));

    gpu.reset();
    verifyCleanup(mockGpu.get());
}

void DrmTest::testVrrChange()
{
    const auto mockGpu = findPrimaryDevice(5);
    mockGpu->deviceCaps[MOCKDRM_DEVICE_CAP_ATOMIC] = 1;

    const auto conn = std::make_shared<MockConnector>(mockGpu.get());
    conn->setVrrCapable(false);
    mockGpu->connectors.push_back(conn);

    const auto session = Session::create(Session::Type::Noop);
    const auto backend = std::make_unique<DrmBackend>(session.get());
    auto gpu = std::make_unique<DrmGpu>(backend.get(), mockGpu->fd, DrmDevice::open(mockGpu->devNode));
    const auto renderBackend = backend->createOpenGLBackend(gpu->renderDevice());

    QVERIFY(gpu->updateOutputs());
    const auto output = gpu->drmOutputs().front();
    QVERIFY(!(output->capabilities() & BackendOutput::Capability::Vrr));

    QSignalSpy capsChanged(output, &BackendOutput::capabilitiesChanged);

    conn->setVrrCapable(true);
    QVERIFY(gpu->updateOutputs());
    QCOMPARE(gpu->drmOutputs().front(), output);
    QCOMPARE(capsChanged.count(), 1);
    QVERIFY(output->capabilities() & BackendOutput::Capability::Vrr);
}

void DrmTest::testLeaseDisconnectReconnect()
{
    const auto mockGpu = findPrimaryDevice(1);
    const auto nonDesktop = std::make_shared<MockConnector>(mockGpu.get(), true);
    mockGpu->connectors.push_back(nonDesktop);

    const auto session = Session::create(Session::Type::Noop);
    const auto backend = std::make_unique<DrmBackend>(session.get());
    auto gpu = std::make_unique<DrmGpu>(backend.get(), mockGpu->fd, DrmDevice::open(mockGpu->devNode));
    const auto renderBackend = backend->createOpenGLBackend(gpu->renderDevice());

    QVERIFY(gpu->updateOutputs());
    const auto outputs = gpu->drmOutputs();
    QCOMPARE(outputs.size(), 1);
    DrmOutput *nonDesktopOutput = outputs.front();
    QVERIFY(nonDesktopOutput->isNonDesktop());

    KWin::Display display;
    const QString socketName = QStringLiteral("kwin-test-mockdrm-lease-%1").arg(QCoreApplication::applicationPid());
    QVERIFY(display.addSocketName(socketName));
    QVERIFY(display.start());
    auto leaseManager = std::make_unique<DrmLeaseManagerV1>(backend.get(), &display);
    Q_EMIT backend->gpuAdded(gpu.get());
    auto *leaseDevice = leaseManager->leaseDeviceForGpu(gpu.get());
    QVERIFY(leaseDevice);

    int sv[2];
    QVERIFY(socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv) == 0);
    ClientConnection *client = display.createClient(sv[0]);
    QVERIFY(client);
    close(sv[1]);

    QVERIFY(leaseDevice->add(client->client(), 2, 1));
    auto *connector = leaseDevice->connectorForOutput(nonDesktopOutput);
    QVERIFY(connector);
    const int advertisedBeforeLease = connector->resourceMap().size();
    QVERIFY(advertisedBeforeLease >= 1);

    auto drmLease = std::make_unique<DrmLease>(gpu.get(), FileDescriptor{dup(gpu->fd())}, 4242, QList<DrmOutput *>{nonDesktopOutput});
    wl_resource *leaseResource = wl_resource_create(client->client(), &wp_drm_lease_v1_interface, 1, 3);
    QVERIFY(leaseResource);
    auto *lease = new DrmLeaseV1Interface(leaseDevice, QList<DrmLeaseConnectorV1Interface *>{connector}, leaseResource);
    leaseDevice->addLease(lease);

    // Simulate an active lease: the connector must become withdrawn.
    lease->grant(std::move(drmLease));
    QVERIFY(connector->withdrawn());

    // Hot-unplug while leased: revoke must not immediately re-advertise.
    nonDesktop->connection = DRM_MODE_DISCONNECTED;
    QVERIFY(nonDesktopOutput->connector()->updateProperties());
    const int advertisedBeforeRevoke = connector->resourceMap().size();
    lease->revoke();
    QCOMPARE(connector->resourceMap().size(), advertisedBeforeRevoke);
    QVERIFY(connector->withdrawn());

    // After reconnect, outputsQueried should re-offer available connectors.
    nonDesktop->connection = DRM_MODE_CONNECTED;
    QVERIFY(nonDesktopOutput->connector()->updateProperties());
    Q_EMIT backend->outputsQueried();
    QCOMPARE(connector->resourceMap().size(), advertisedBeforeRevoke + 1);
    QVERIFY(!connector->withdrawn());

    // Explicitly destroy the lease resource so the lease object is removed
    // before backend teardown. This avoids a second revoke during cleanup.
    wl_resource_destroy(leaseResource);
    leaseManager.reset();

    gpu.reset();
    verifyCleanup(mockGpu.get());
}

void DrmTest::testLeaseAvailableWhenClientExitsBeforeQueuedReoffer()
{
    const auto mockGpu = findPrimaryDevice(1);
    const auto nonDesktop = std::make_shared<MockConnector>(mockGpu.get(), true);
    mockGpu->connectors.push_back(nonDesktop);

    const auto session = Session::create(Session::Type::Noop);
    const auto backend = std::make_unique<DrmBackend>(session.get());
    auto gpu = std::make_unique<DrmGpu>(backend.get(), mockGpu->fd, DrmDevice::open(mockGpu->devNode));
    const auto renderBackend = backend->createOpenGLBackend(gpu->renderDevice());

    QVERIFY(gpu->updateOutputs());
    const auto outputs = gpu->drmOutputs();
    QCOMPARE(outputs.size(), 1);
    DrmOutput *nonDesktopOutput = outputs.front();
    QVERIFY(nonDesktopOutput->isNonDesktop());

    KWin::Display display;
    const QString socketName = QStringLiteral("kwin-test-mockdrm-lease-client-exit-%1").arg(QCoreApplication::applicationPid());
    QVERIFY(display.addSocketName(socketName));
    QVERIFY(display.start());
    auto leaseManager = std::make_unique<DrmLeaseManagerV1>(backend.get(), &display);
    Q_EMIT backend->gpuAdded(gpu.get());
    auto *leaseDevice = leaseManager->leaseDeviceForGpu(gpu.get());
    QVERIFY(leaseDevice);

    int sv[2];
    QVERIFY(socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv) == 0);
    ClientConnection *client = display.createClient(sv[0]);
    QVERIFY(client);
    close(sv[1]);

    auto *deviceResource = leaseDevice->add(client->client(), 2, 1);
    QVERIFY(deviceResource);

    auto *connector = leaseDevice->connectorForOutput(nonDesktopOutput);
    QVERIFY(connector);
    QVERIFY(!connector->resourceMap().empty());

    wl_resource *leaseResource = wl_resource_create(client->client(), &wp_drm_lease_v1_interface, 1, 3);
    QVERIFY(leaseResource);
    auto *lease = new DrmLeaseV1Interface(leaseDevice, QList<DrmLeaseConnectorV1Interface *>{connector}, leaseResource);
    leaseDevice->addLease(lease);
    auto drmLease = std::make_unique<DrmLease>(gpu.get(), FileDescriptor{dup(gpu->fd())}, 4242, QList<DrmOutput *>{nonDesktopOutput});

    lease->grant(std::move(drmLease));
    QVERIFY(connector->withdrawn());

    // Disconnect the client before processing events.
    // Lease resource destruction triggers DrmLeaseV1Interface teardown,
    // which revokes the lease. Connectors stay withdrawn until re-offered.
    client->destroy();
    QCoreApplication::processEvents();
    QVERIFY(connector->resourceMap().empty());

    // Trigger outputsQueried -> handleOutputsQueried() which calls
    // offerAvailableConnectors() to re-offer withdrawn connected connectors.
    Q_EMIT backend->outputsQueried();
    QVERIFY(!connector->withdrawn());

    // A newly connecting client should receive the connector again.
    int sv2[2];
    QVERIFY(socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv2) == 0);
    ClientConnection *client2 = display.createClient(sv2[0]);
    QVERIFY(client2);
    close(sv2[1]);
    auto *deviceResource2 = leaseDevice->add(client2->client(), 2, 5);
    QVERIFY(deviceResource2);
    QVERIFY(!connector->resourceMap().empty());
    QVERIFY(!connector->withdrawn());

    leaseManager.reset();
    gpu.reset();
    verifyCleanup(mockGpu.get());
}

void DrmTest::testNvidiaOutputLutReplacesGammaLut()
{
    // catches a misspelled vendor property or enum name, which would silently
    // leave HDR on the uniformly spaced GAMMA_LUT, and verifies the policy gate
    const auto mockGpu = findPrimaryDevice(1);
    QVERIFY(mockGpu);
    MockCrtc *const mockCrtc = mockGpu->crtcs.front().get();
    mockCrtc->props << MockProperty(mockCrtc, QStringLiteral("NV_CRTC_REGAMMA_TF"), 0, DRM_MODE_PROP_ATOMIC | DRM_MODE_PROP_ENUM,
                                    {QByteArrayLiteral("Default"), QByteArrayLiteral("Linear"), QByteArrayLiteral("PQ (Perceptual Quantizer)")});
    mockCrtc->props << MockProperty(mockCrtc, QStringLiteral("NV_CRTC_REGAMMA_DIVISOR"), uint64_t(1) << 32, DRM_MODE_PROP_ATOMIC | DRM_MODE_PROP_RANGE);
    mockCrtc->props << MockProperty(mockCrtc, QStringLiteral("NV_CRTC_REGAMMA_LUT"), 0, DRM_MODE_PROP_ATOMIC | DRM_MODE_PROP_BLOB);
    mockCrtc->props << MockProperty(mockCrtc, QStringLiteral("NV_CRTC_REGAMMA_LUT_SIZE"), 1024, DRM_MODE_PROP_IMMUTABLE | DRM_MODE_PROP_RANGE);

    const auto session = Session::create(Session::Type::Noop);
    const auto backend = std::make_unique<DrmBackend>(session.get());
    auto gpu = std::make_unique<DrmGpu>(backend.get(), mockGpu->fd, DrmDevice::open(mockGpu->devNode));

    LatencyExperiment::ensureLoaded();
    const bool previousNvidiaOutputLut = LatencyExperiment::nvidiaOutputLut();
    const auto restorePolicy = qScopeGuard([previousNvidiaOutputLut]() {
        LatencyExperiment::policy.nvidiaOutputLut.store(previousNvidiaOutputLut, std::memory_order_relaxed);
    });

    // Policy off: fails closed to stock GAMMA_LUT (never NvidiaOutputLutColorOp)
    LatencyExperiment::policy.nvidiaOutputLut.store(false, std::memory_order_relaxed);
    {
        DrmCrtc crtc(gpu.get(), mockCrtc->id, 0, nullptr);
        QVERIFY(crtc.init());
        QVERIFY(dynamic_cast<NvidiaOutputLutColorOp *>(crtc.postBlendingPipeline) == nullptr);
    }

    // Policy on: uses NvidiaOutputLutColorOp
    LatencyExperiment::policy.nvidiaOutputLut.store(true, std::memory_order_relaxed);
    {
        DrmCrtc crtc(gpu.get(), mockCrtc->id, 0, nullptr);
        QVERIFY(crtc.init());
        QVERIFY(dynamic_cast<NvidiaOutputLutColorOp *>(crtc.postBlendingPipeline));
        QCOMPARE(crtc.postBlendingPipeline->next(), nullptr);
    }

    gpu.reset();
    verifyCleanup(mockGpu.get());
}

void DrmTest::testNvidiaOutputLutEncodesPq()
{
    // catches a wrong divisor or a LUT sampled at other positions than the
    // ones the driver looks up, by modelling the hardware the way nvidia-drm
    // programs it: divide, exact PQ, then the LUT indexed by the PQ code
    const auto encoding = ColorDescription::BT2020PQ;
    const auto linearBlend = encoding->withTransferFunction(TransferFunction(TransferFunction::linear, 0, 1000));
    const ColorPipeline requested = ColorPipeline::create(linearBlend, encoding, RenderingIntent::AbsoluteColorimetricNoAdaptation, ColorPipeline::InputType::FixedPoint);

    std::deque<ColorOp::Operation> operations;
    for (const ColorOp &op : requested.ops) {
        operations.push_back(op.operation);
    }
    const NvidiaOutputLutConfig config = nvidiaOutputLutConfig(operations);
    QCOMPARE(config.transferFunction, NvidiaRegammaTransferFunction::PQ);
    QVERIFY(std::abs(config.divisor - (10'000 - 0.005) / 1000) < 1e-6);

    constexpr uint32_t size = 1024;
    std::array<QVector3D, size> lut;
    for (uint32_t i = 0; i < size; i++) {
        const double input = nvidiaOutputLutSample(config, i, size);
        lut[i] = requested.evaluate(QVector3D(input, input, input));
    }
    const TransferFunction standardPq(TransferFunction::PerceptualQuantizer, 0, 1);
    // black, 0.01 nits, 0.1 nits, 1 nit, 100 nits and the peak
    for (const double sample : {0.0, 0.00001, 0.0001, 0.001, 0.1, 1.0}) {
        const double code = standardPq.pqInverseEOTF(std::min(sample / config.divisor, 1.0));
        const double position = code * 65535.0 / 64.0;
        const uint32_t index = std::min(uint32_t(position), size - 1);
        const double fraction = index + 1 < size ? position - index : 0.0;
        const double hardware = lut[index].y() + (index + 1 < size ? (lut[index + 1].y() - lut[index].y()) * fraction : 0.0);
        const double expected = requested.evaluate(QVector3D(sample, sample, sample)).y();
        // well below one 12 bit code
        QVERIFY2(std::abs(hardware - expected) < 0.25 / 4095,
                 qPrintable(QStringLiteral("sample %1: hardware %2, expected %3").arg(sample).arg(hardware, 0, 'f', 7).arg(expected, 0, 'f', 7)));
    }
}

void DrmTest::testNvidiaVendorPlaneColorPipeline()
{
    // verifies that NVIDIA vendor plane color properties (NV_PLANE_DEGAMMA_* +
    // NV_PLANE_BLEND_CTM) enable SDR-on-HDR, FP16-on-HDR, and PQ-on-HDR direct
    // scanout without requiring DRM_CLIENT_CAP_PLANE_COLOR_PIPELINE, while
    // failing closed when LatencyExperiment::nvidiaOutputLut() is off.
    const auto mockGpu = findPrimaryDevice(1);
    QVERIFY(mockGpu);
    MockPlane *const mockPlane = mockGpu->planes.front().get();
    mockPlane->props << MockProperty(mockPlane, QStringLiteral("NV_PLANE_DEGAMMA_TF"), 2, DRM_MODE_PROP_ATOMIC | DRM_MODE_PROP_ENUM,
                                     {QByteArrayLiteral("Linear"), QByteArrayLiteral("PQ (Perceptual Quantizer)"), QByteArrayLiteral("Default")});
    mockPlane->props << MockProperty(mockPlane, QStringLiteral("NV_PLANE_DEGAMMA_LUT"), 0, DRM_MODE_PROP_ATOMIC | DRM_MODE_PROP_BLOB);
    mockPlane->props << MockProperty(mockPlane, QStringLiteral("NV_PLANE_DEGAMMA_LUT_SIZE"), 1024, DRM_MODE_PROP_IMMUTABLE | DRM_MODE_PROP_RANGE);
    mockPlane->props << MockProperty(mockPlane, QStringLiteral("NV_PLANE_DEGAMMA_MULTIPLIER"), uint64_t(1) << 32, DRM_MODE_PROP_ATOMIC | DRM_MODE_PROP_RANGE);
    mockPlane->props << MockProperty(mockPlane, QStringLiteral("NV_PLANE_BLEND_CTM"), 0, DRM_MODE_PROP_ATOMIC | DRM_MODE_PROP_BLOB);

    const auto session = Session::create(Session::Type::Noop);
    const auto backend = std::make_unique<DrmBackend>(session.get());
    auto gpu = std::make_unique<DrmGpu>(backend.get(), mockGpu->fd, DrmDevice::open(mockGpu->devNode));

    LatencyExperiment::ensureLoaded();
    const bool previousNvidiaOutputLut = LatencyExperiment::nvidiaOutputLut();
    const auto restorePolicy = qScopeGuard([previousNvidiaOutputLut]() {
        LatencyExperiment::policy.nvidiaOutputLut.store(previousNvidiaOutputLut, std::memory_order_relaxed);
    });

    const auto fixedToDouble = [](uint64_t raw) -> double {
        const bool neg = (raw & (uint64_t(1) << 63)) != 0;
        const double mag = double(raw & ~(uint64_t(1) << 63)) / double(uint64_t(1) << 32);
        return neg ? -mag : mag;
    };

    {
        DrmPlane plane(gpu.get(), mockPlane->id);
        QVERIFY(plane.init());
        QVERIFY(plane.hasVendorColorProperties());

        // Policy off: fails closed
        LatencyExperiment::policy.nvidiaOutputLut.store(false, std::memory_order_relaxed);
        QVERIFY(plane.vendorColorPipelines().isEmpty());

        // Policy on: exposes [Vendor FP Lite, Vendor Lite]
        LatencyExperiment::policy.nvidiaOutputLut.store(true, std::memory_order_relaxed);
        const auto pipelines = plane.vendorColorPipelines();
        QCOMPARE(pipelines.size(), 2);

        // Exact DP-2 HDR linear blending space (BT.2020 linear, 420 nits SDR, 508 nits peak)
        const auto dp2Linear = std::make_shared<ColorDescription>(ColorDescription{
            Colorimetry::BT2020,
            TransferFunction(TransferFunction::linear, 0.0, 508.0),
            420.0,
            0.0001,
            265.0,
            508.0,
        });

        // 1. SDR BT.709 / gamma 2.2 game -> HDR DP-2 linear (matches Vendor Lite, NOT FP Lite)
        const auto sdrGame = ColorDescription::sRGB;
        const ColorPipeline sdrPipeline = ColorPipeline::create(sdrGame, dp2Linear, RenderingIntent::RelativeColorimetric, ColorPipeline::InputType::FixedPoint);
        QVERIFY(!sdrPipeline.isIdentity());
        QVERIFY(!pipelines[0]->matchPipeline(gpu.get(), sdrPipeline));
        {
            DrmAtomicCommit commit(gpu.get());
            QVERIFY(pipelines[1]->matchPipeline(&commit, sdrPipeline));
            QVERIFY(commit.commitModeset().has_value());

            QCOMPARE(mockPlane->getProp(QStringLiteral("NV_PLANE_DEGAMMA_TF")), plane.nvidiaDegammaTf.valueForEnum(NvidiaPlaneDegammaTransferFunction::Default));
            const uint32_t lutId = mockPlane->getProp(QStringLiteral("NV_PLANE_DEGAMMA_LUT"));
            const uint32_t ctmId = mockPlane->getProp(QStringLiteral("NV_PLANE_BLEND_CTM"));
            const double mult = fixedToDouble(mockPlane->getProp(QStringLiteral("NV_PLANE_DEGAMMA_MULTIPLIER")));
            QVERIFY(lutId != 0);
            QVERIFY(ctmId != 0);
            QVERIFY(mult > 0.0);

            const auto *lutBlob = mockGpu->getBlob(lutId);
            const auto *ctmBlob = mockGpu->getBlob(ctmId);
            QVERIFY(lutBlob && lutBlob->size == sizeof(drm_color_lut) * 1024);
            QVERIFY(ctmBlob && ctmBlob->size == sizeof(uint64_t) * 12);
            const auto *lut = static_cast<const drm_color_lut *>(lutBlob->data);
            const auto *ctmRaw = static_cast<const uint64_t *>(ctmBlob->data);

            const auto applyHw = [&](const QVector3D &in) -> QVector3D {
                const auto sampleLut = [&](float v, uint16_t drm_color_lut::*channel) -> double {
                    const double pos = std::clamp(double(v), 0.0, 1.0) * 1023.0;
                    const uint32_t i0 = std::min<uint32_t>(uint32_t(pos), 1023);
                    const uint32_t i1 = std::min<uint32_t>(i0 + 1, 1023);
                    const double frac = pos - i0;
                    const double v0 = double(lut[i0].*channel) / 65535.0;
                    const double v1 = double(lut[i1].*channel) / 65535.0;
                    return (v0 + (v1 - v0) * frac) * mult;
                };
                const double r = sampleLut(in.x(), &drm_color_lut::red);
                const double g = sampleLut(in.y(), &drm_color_lut::green);
                const double b = sampleLut(in.z(), &drm_color_lut::blue);
                const double outR = fixedToDouble(ctmRaw[0]) * r + fixedToDouble(ctmRaw[1]) * g + fixedToDouble(ctmRaw[2]) * b + fixedToDouble(ctmRaw[3]);
                const double outG = fixedToDouble(ctmRaw[4]) * r + fixedToDouble(ctmRaw[5]) * g + fixedToDouble(ctmRaw[6]) * b + fixedToDouble(ctmRaw[7]);
                const double outB = fixedToDouble(ctmRaw[8]) * r + fixedToDouble(ctmRaw[9]) * g + fixedToDouble(ctmRaw[10]) * b + fixedToDouble(ctmRaw[11]);
                return QVector3D(outR, outG, outB);
            };

            for (const QVector3D &sample : {QVector3D(0, 0, 0), QVector3D(0.25f, 0.5f, 0.75f), QVector3D(1, 0, 0), QVector3D(0, 1, 0), QVector3D(0, 0, 1), QVector3D(1, 1, 1)}) {
                const QVector3D hw = applyHw(sample);
                const QVector3D expected = sdrPipeline.evaluate(sample);
                QVERIFY2((hw - expected).length() < 1e-3f,
                         qPrintable(QStringLiteral("SDR->HDR mismatch: hw=(%1,%2,%3) expected=(%4,%5,%6)")
                                        .arg(hw.x()).arg(hw.y()).arg(hw.z()).arg(expected.x()).arg(expected.y()).arg(expected.z())));
            }
        }

        // 2. FP16 linear scRGB HDR -> HDR DP-2 linear (matches Vendor FP Lite, ILUT stays bypassed!)
        const auto scRgbSdr = std::make_shared<ColorDescription>(ColorDescription{
            Colorimetry::BT709,
            TransferFunction(TransferFunction::linear, 0.0, 80.0),
            80.0,
            0.0,
            std::nullopt,
            std::nullopt,
        });
        // Tighter non-unit clamp (420/508) must NOT be accepted by Vendor FP Lite
        const ColorPipeline fp16TightClamp = ColorPipeline::create(scRgbSdr, dp2Linear, RenderingIntent::RelativeColorimetric, ColorPipeline::InputType::FloatingPoint);
        QVERIFY(!pipelines[0]->matchPipeline(gpu.get(), fp16TightClamp));

        const auto scRgbGame = std::make_shared<ColorDescription>(ColorDescription{
            Colorimetry::BT709,
            TransferFunction(TransferFunction::linear, 0.0, 80.0),
            80.0,
            0.0,
            265.0,
            1000.0,
        });
        const ColorPipeline fp16Pipeline = ColorPipeline::create(scRgbGame, dp2Linear, RenderingIntent::RelativeColorimetric, ColorPipeline::InputType::FloatingPoint);
        QVERIFY(!fp16Pipeline.isIdentity());
        {
            DrmAtomicCommit commit(gpu.get());
            QVERIFY(pipelines[0]->matchPipeline(&commit, fp16Pipeline));
            QVERIFY(commit.commitModeset().has_value());
            QCOMPARE(mockPlane->getProp(QStringLiteral("NV_PLANE_DEGAMMA_TF")), plane.nvidiaDegammaTf.valueForEnum(NvidiaPlaneDegammaTransferFunction::Default));
            QCOMPARE(mockPlane->getProp(QStringLiteral("NV_PLANE_DEGAMMA_LUT")), uint64_t(0));
            QCOMPARE(mockPlane->getProp(QStringLiteral("NV_PLANE_DEGAMMA_MULTIPLIER")), uint64_t(1) << 32);
            QVERIFY(mockPlane->getProp(QStringLiteral("NV_PLANE_BLEND_CTM")) != 0);
        }

        // 3. 10-bit PQ HDR -> HDR DP-2 linear (matches Vendor Lite using hardware PQ VSS EOTF)
        const ColorPipeline pqPipeline = ColorPipeline::create(ColorDescription::BT2020PQ, dp2Linear, RenderingIntent::RelativeColorimetric, ColorPipeline::InputType::FixedPoint);
        QVERIFY(!pqPipeline.isIdentity());
        {
            DrmAtomicCommit commit(gpu.get());
            QVERIFY(pipelines[1]->matchPipeline(&commit, pqPipeline));
            QVERIFY(commit.commitModeset().has_value());
            QCOMPARE(mockPlane->getProp(QStringLiteral("NV_PLANE_DEGAMMA_TF")), plane.nvidiaDegammaTf.valueForEnum(NvidiaPlaneDegammaTransferFunction::PQ));
            QCOMPARE(mockPlane->getProp(QStringLiteral("NV_PLANE_DEGAMMA_LUT")), uint64_t(0));
            QVERIFY(mockPlane->getProp(QStringLiteral("NV_PLANE_DEGAMMA_MULTIPLIER")) != (uint64_t(1) << 32));
        }

        // 4. Identity bypass resets all four vendor properties cleanly
        {
            DrmAtomicCommit commit(gpu.get());
            plane.bypassVendorColorPipeline(&commit);
            QVERIFY(commit.commitModeset().has_value());
            QCOMPARE(mockPlane->getProp(QStringLiteral("NV_PLANE_DEGAMMA_TF")), plane.nvidiaDegammaTf.valueForEnum(NvidiaPlaneDegammaTransferFunction::Default));
            QCOMPARE(mockPlane->getProp(QStringLiteral("NV_PLANE_DEGAMMA_LUT")), uint64_t(0));
            QCOMPARE(mockPlane->getProp(QStringLiteral("NV_PLANE_DEGAMMA_MULTIPLIER")), uint64_t(1) << 32);
            QCOMPARE(mockPlane->getProp(QStringLiteral("NV_PLANE_BLEND_CTM")), uint64_t(0));
        }
    }

    gpu.reset();
    verifyCleanup(mockGpu.get());
}

void DrmTest::testNvidiaVendorPlaneTmoPipeline()
{
    // Verifies NVIDIA NVDisplay vendor full ICtCp tone-mapping offload:
    //   NV_PLANE_LMS_CTM -> CSC0LUT (PQ_125_INV_EOTF) -> NV_PLANE_LMS_TO_ITP_CTM (R<->G swap)
    //   -> NV_PLANE_TMO_LUT (1024 entries, R==G==B, hardware applies only to G)
    //   -> NV_PLANE_ITP_TO_LMS_CTM (R<->G swap) -> CSC1LUT (PQ_125_EOTF) -> NV_PLANE_BLEND_CTM.
    const auto mockGpu = findPrimaryDevice(1);
    QVERIFY(mockGpu);
    MockPlane *const mockPlane = mockGpu->planes.front().get();
    mockPlane->props << MockProperty(mockPlane, QStringLiteral("NV_PLANE_DEGAMMA_TF"), 2, DRM_MODE_PROP_ATOMIC | DRM_MODE_PROP_ENUM,
                                     {QByteArrayLiteral("Linear"), QByteArrayLiteral("PQ (Perceptual Quantizer)"), QByteArrayLiteral("Default")});
    mockPlane->props << MockProperty(mockPlane, QStringLiteral("NV_PLANE_DEGAMMA_LUT"), 0, DRM_MODE_PROP_ATOMIC | DRM_MODE_PROP_BLOB);
    mockPlane->props << MockProperty(mockPlane, QStringLiteral("NV_PLANE_DEGAMMA_LUT_SIZE"), 1024, DRM_MODE_PROP_IMMUTABLE | DRM_MODE_PROP_RANGE);
    mockPlane->props << MockProperty(mockPlane, QStringLiteral("NV_PLANE_DEGAMMA_MULTIPLIER"), uint64_t(1) << 32, DRM_MODE_PROP_ATOMIC | DRM_MODE_PROP_RANGE);
    mockPlane->props << MockProperty(mockPlane, QStringLiteral("NV_PLANE_LMS_CTM"), 0, DRM_MODE_PROP_ATOMIC | DRM_MODE_PROP_BLOB);
    mockPlane->props << MockProperty(mockPlane, QStringLiteral("NV_PLANE_LMS_TO_ITP_CTM"), 0, DRM_MODE_PROP_ATOMIC | DRM_MODE_PROP_BLOB);
    mockPlane->props << MockProperty(mockPlane, QStringLiteral("NV_PLANE_TMO_LUT"), 0, DRM_MODE_PROP_ATOMIC | DRM_MODE_PROP_BLOB);
    mockPlane->props << MockProperty(mockPlane, QStringLiteral("NV_PLANE_TMO_LUT_SIZE"), 1024, DRM_MODE_PROP_IMMUTABLE | DRM_MODE_PROP_RANGE);
    mockPlane->props << MockProperty(mockPlane, QStringLiteral("NV_PLANE_TMO_SAT_CORR_ENABLE"), 0, DRM_MODE_PROP_ATOMIC | DRM_MODE_PROP_RANGE);
    mockPlane->props << MockProperty(mockPlane, QStringLiteral("NV_PLANE_ITP_TO_LMS_CTM"), 0, DRM_MODE_PROP_ATOMIC | DRM_MODE_PROP_BLOB);
    mockPlane->props << MockProperty(mockPlane, QStringLiteral("NV_PLANE_BLEND_CTM"), 0, DRM_MODE_PROP_ATOMIC | DRM_MODE_PROP_BLOB);

    const auto session = Session::create(Session::Type::Noop);
    const auto backend = std::make_unique<DrmBackend>(session.get());
    auto gpu = std::make_unique<DrmGpu>(backend.get(), mockGpu->fd, DrmDevice::open(mockGpu->devNode));

    LatencyExperiment::ensureLoaded();
    const bool previousNvidiaOutputLut = LatencyExperiment::nvidiaOutputLut();
    const auto restorePolicy = qScopeGuard([previousNvidiaOutputLut]() {
        LatencyExperiment::policy.nvidiaOutputLut.store(previousNvidiaOutputLut, std::memory_order_relaxed);
    });

    const auto fixedToDouble = [](uint64_t raw) -> double {
        const bool neg = (raw & (uint64_t(1) << 63)) != 0;
        const double mag = double(raw & ~(uint64_t(1) << 63)) / double(uint64_t(1) << 32);
        return neg ? -mag : mag;
    };
    const auto applyCtm = [&](uint32_t blobId, const QVector3D &v) -> QVector3D {
        const auto *blob = mockGpu->getBlob(blobId);
        Q_ASSERT(blob && blob->size == sizeof(uint64_t) * 12);
        const auto *c = static_cast<const uint64_t *>(blob->data);
        return QVector3D(
            fixedToDouble(c[0]) * v.x() + fixedToDouble(c[1]) * v.y() + fixedToDouble(c[2]) * v.z() + fixedToDouble(c[3]),
            fixedToDouble(c[4]) * v.x() + fixedToDouble(c[5]) * v.y() + fixedToDouble(c[6]) * v.z() + fixedToDouble(c[7]),
            fixedToDouble(c[8]) * v.x() + fixedToDouble(c[9]) * v.y() + fixedToDouble(c[10]) * v.z() + fixedToDouble(c[11]));
    };

    const TransferFunction pq125(TransferFunction::PerceptualQuantizer, 0.0, 125.0);
    const TransferFunction pqUnit(TransferFunction::PerceptualQuantizer, 0.0, 1.0);

    {
        DrmPlane plane(gpu.get(), mockPlane->id);
        QVERIFY(plane.init());
        QVERIFY(plane.hasVendorColorProperties());

        LatencyExperiment::policy.nvidiaOutputLut.store(false, std::memory_order_relaxed);
        QVERIFY(plane.vendorColorPipelines().isEmpty());

        LatencyExperiment::policy.nvidiaOutputLut.store(true, std::memory_order_relaxed);
        const auto pipelines = plane.vendorColorPipelines();
        QCOMPARE(pipelines.size(), 4);

        // DP-2 HDR linear blending space (BT.2020 linear, 420 nits SDR, 508 nits peak)
        const auto dp2Linear = std::make_shared<ColorDescription>(ColorDescription{
            Colorimetry::BT2020,
            TransferFunction(TransferFunction::linear, 0.0, 508.0),
            420.0,
            0.0001,
            265.0,
            508.0,
        });

        const auto simulateFullHw = [&](const QVector3D &in, bool usePqDegamma) -> QVector3D {
            QVector3D v = in;
            if (usePqDegamma) {
                v = pqUnit.encodedToNits(v);
            }
            const double mult = fixedToDouble(mockPlane->getProp(QStringLiteral("NV_PLANE_DEGAMMA_MULTIPLIER")));
            v *= float(mult);
            v = applyCtm(mockPlane->getProp(QStringLiteral("NV_PLANE_LMS_CTM")), v);
            v = pq125.nitsToEncoded(v);
            v = applyCtm(mockPlane->getProp(QStringLiteral("NV_PLANE_LMS_TO_ITP_CTM")), v);

            // NVDisplay TMO LUT: driver enforces R==G==B, hardware applies ONLY channel 1 (G)
            const auto *tmoBlob = mockGpu->getBlob(mockPlane->getProp(QStringLiteral("NV_PLANE_TMO_LUT")));
            Q_ASSERT(tmoBlob && tmoBlob->size == sizeof(drm_color_lut) * 1024);
            const auto *tmoLut = static_cast<const drm_color_lut *>(tmoBlob->data);
            const double pos = std::clamp(double(v.y()), 0.0, 1.0) * 1023.0;
            const uint32_t i0 = std::min<uint32_t>(uint32_t(pos), 1023);
            const uint32_t i1 = std::min<uint32_t>(i0 + 1, 1023);
            const double frac = pos - i0;
            const double g0 = double(tmoLut[i0].green) / 65535.0;
            const double g1 = double(tmoLut[i1].green) / 65535.0;
            v.setY(float(g0 + (g1 - g0) * frac));

            v = applyCtm(mockPlane->getProp(QStringLiteral("NV_PLANE_ITP_TO_LMS_CTM")), v);
            v = pq125.encodedToNits(v);
            v = applyCtm(mockPlane->getProp(QStringLiteral("NV_PLANE_BLEND_CTM")), v);
            return QVector3D(
                std::clamp(v.x(), 0.0f, 1.0f),
                std::clamp(v.y(), 0.0f, 1.0f),
                std::clamp(v.z(), 0.0f, 1.0f));
        };

        // 1. 4000-nit PQ HDR -> 508-nit DP-2 Perceptual tone-mapping (matches Vendor Full [3])
        const auto pq4000 = std::make_shared<ColorDescription>(ColorDescription{
            Colorimetry::BT2020,
            TransferFunction(TransferFunction::PerceptualQuantizer, 0.0, 10'000.0),
            203.0,
            0.0,
            1000.0,
            4000.0,
        });
        const ColorPipeline pqTmoPipeline = ColorPipeline::create(pq4000, dp2Linear, RenderingIntent::Perceptual, ColorPipeline::InputType::FixedPoint);
        QVERIFY(!pipelines[0]->matchPipeline(gpu.get(), pqTmoPipeline));
        QVERIFY(!pipelines[1]->matchPipeline(gpu.get(), pqTmoPipeline));
        QVERIFY(!pipelines[2]->matchPipeline(gpu.get(), pqTmoPipeline));
        {
            DrmAtomicCommit commit(gpu.get());
            QVERIFY(pipelines[3]->matchPipeline(&commit, pqTmoPipeline));
            QVERIFY(commit.commitModeset().has_value());

            QCOMPARE(mockPlane->getProp(QStringLiteral("NV_PLANE_DEGAMMA_TF")), plane.nvidiaDegammaTf.valueForEnum(NvidiaPlaneDegammaTransferFunction::PQ));
            QCOMPARE(mockPlane->getProp(QStringLiteral("NV_PLANE_DEGAMMA_LUT")), uint64_t(0));
            QCOMPARE(mockPlane->getProp(QStringLiteral("NV_PLANE_TMO_SAT_CORR_ENABLE")), uint64_t(0));
            QVERIFY(mockPlane->getProp(QStringLiteral("NV_PLANE_LMS_CTM")) != 0);
            QVERIFY(mockPlane->getProp(QStringLiteral("NV_PLANE_LMS_TO_ITP_CTM")) != 0);
            QVERIFY(mockPlane->getProp(QStringLiteral("NV_PLANE_TMO_LUT")) != 0);
            QVERIFY(mockPlane->getProp(QStringLiteral("NV_PLANE_ITP_TO_LMS_CTM")) != 0);
            QVERIFY(mockPlane->getProp(QStringLiteral("NV_PLANE_BLEND_CTM")) != 0);

            const auto *tmoBlob = mockGpu->getBlob(mockPlane->getProp(QStringLiteral("NV_PLANE_TMO_LUT")));
            QVERIFY(tmoBlob && tmoBlob->size == sizeof(drm_color_lut) * 1024);
            const auto *tmoLut = static_cast<const drm_color_lut *>(tmoBlob->data);
            for (uint32_t i = 0; i < 1024; ++i) {
                QCOMPARE(tmoLut[i].red, tmoLut[i].green);
                QCOMPARE(tmoLut[i].blue, tmoLut[i].green);
            }

            // Neutral grays + highly saturated colors up to 4000 nits (proves R<->G swap accuracy)
            const QList<QVector3D> samples = {
                QVector3D(0.0f, 0.0f, 0.0f),
                QVector3D(0.3f, 0.3f, 0.3f),
                QVector3D(0.58f, 0.58f, 0.58f),
                QVector3D(0.75f, 0.75f, 0.75f),
                QVector3D(0.90f, 0.90f, 0.90f),
                QVector3D(0.80f, 0.20f, 0.10f),
                QVector3D(0.15f, 0.85f, 0.25f),
                QVector3D(0.10f, 0.20f, 0.85f),
                QVector3D(0.88f, 0.75f, 0.15f),
                QVector3D(0.80f, 0.15f, 0.80f),
            };
            for (const QVector3D &sample : samples) {
                const QVector3D hw = simulateFullHw(sample, /*usePqDegamma=*/true);
                const QVector3D expected = pqTmoPipeline.evaluate(sample);
                QVERIFY2((hw - expected).length() < 1e-3f,
                         qPrintable(QStringLiteral("PQ TMO mismatch at (%1,%2,%3): hw=(%4,%5,%6) expected=(%7,%8,%9)")
                                        .arg(sample.x()).arg(sample.y()).arg(sample.z())
                                        .arg(hw.x()).arg(hw.y()).arg(hw.z())
                                        .arg(expected.x()).arg(expected.y()).arg(expected.z())));
            }
        }

        // 2. 1000-nit FP16 scRGB HDR -> 508-nit DP-2 Perceptual tone-mapping (matches Vendor FP Full [2])
        const auto scRgb1000 = std::make_shared<ColorDescription>(ColorDescription{
            Colorimetry::BT709,
            TransferFunction(TransferFunction::linear, 0.0, 80.0),
            80.0,
            0.0,
            400.0,
            1000.0,
        });
        const ColorPipeline fpTmoPipeline = ColorPipeline::create(scRgb1000, dp2Linear, RenderingIntent::Perceptual, ColorPipeline::InputType::FloatingPoint);
        QVERIFY(!pipelines[0]->matchPipeline(gpu.get(), fpTmoPipeline));
        QVERIFY(!pipelines[1]->matchPipeline(gpu.get(), fpTmoPipeline));
        {
            DrmAtomicCommit commit(gpu.get());
            QVERIFY(pipelines[2]->matchPipeline(&commit, fpTmoPipeline));
            QVERIFY(commit.commitModeset().has_value());

            QCOMPARE(mockPlane->getProp(QStringLiteral("NV_PLANE_DEGAMMA_TF")), plane.nvidiaDegammaTf.valueForEnum(NvidiaPlaneDegammaTransferFunction::Default));
            QCOMPARE(mockPlane->getProp(QStringLiteral("NV_PLANE_DEGAMMA_LUT")), uint64_t(0));
            QCOMPARE(mockPlane->getProp(QStringLiteral("NV_PLANE_DEGAMMA_MULTIPLIER")), uint64_t(1) << 32);
            QVERIFY(mockPlane->getProp(QStringLiteral("NV_PLANE_TMO_LUT")) != 0);

            const QList<QVector3D> fpSamples = {
                QVector3D(0.0f, 0.0f, 0.0f),
                QVector3D(1.0f, 1.0f, 1.0f),
                QVector3D(4.0f, 4.0f, 4.0f),
                QVector3D(12.5f, 12.5f, 12.5f),
                QVector3D(10.0f, 1.0f, 0.5f),
                QVector3D(0.5f, 9.0f, 1.5f),
                QVector3D(0.5f, 1.0f, 11.0f),
            };
            for (const QVector3D &sample : fpSamples) {
                const QVector3D hw = simulateFullHw(sample, /*usePqDegamma=*/false);
                const QVector3D expected = fpTmoPipeline.evaluate(sample);
                QVERIFY2((hw - expected).length() < 1e-3f,
                         qPrintable(QStringLiteral("FP16 TMO mismatch at (%1,%2,%3): hw=(%4,%5,%6) expected=(%7,%8,%9)")
                                        .arg(sample.x()).arg(sample.y()).arg(sample.z())
                                        .arg(hw.x()).arg(hw.y()).arg(hw.z())
                                        .arg(expected.x()).arg(expected.y()).arg(expected.z())));
            }
        }

        // 3. Transitioning from TMO back to SDR-on-HDR (Vendor Lite [1]) must atomically clear all 5 TMO properties
        const ColorPipeline sdrPipeline = ColorPipeline::create(ColorDescription::sRGB, dp2Linear, RenderingIntent::RelativeColorimetric, ColorPipeline::InputType::FixedPoint);
        {
            DrmAtomicCommit commit(gpu.get());
            QVERIFY(pipelines[1]->matchPipeline(&commit, sdrPipeline));
            QVERIFY(commit.commitModeset().has_value());
            QCOMPARE(mockPlane->getProp(QStringLiteral("NV_PLANE_LMS_CTM")), uint64_t(0));
            QCOMPARE(mockPlane->getProp(QStringLiteral("NV_PLANE_LMS_TO_ITP_CTM")), uint64_t(0));
            QCOMPARE(mockPlane->getProp(QStringLiteral("NV_PLANE_TMO_LUT")), uint64_t(0));
            QCOMPARE(mockPlane->getProp(QStringLiteral("NV_PLANE_TMO_SAT_CORR_ENABLE")), uint64_t(0));
            QCOMPARE(mockPlane->getProp(QStringLiteral("NV_PLANE_ITP_TO_LMS_CTM")), uint64_t(0));
            QVERIFY(mockPlane->getProp(QStringLiteral("NV_PLANE_BLEND_CTM")) != 0);
        }

        // 4. Identity bypass clears all 9 vendor properties
        {
            DrmAtomicCommit commit(gpu.get());
            plane.bypassVendorColorPipeline(&commit);
            QVERIFY(commit.commitModeset().has_value());
            QCOMPARE(mockPlane->getProp(QStringLiteral("NV_PLANE_DEGAMMA_TF")), plane.nvidiaDegammaTf.valueForEnum(NvidiaPlaneDegammaTransferFunction::Default));
            QCOMPARE(mockPlane->getProp(QStringLiteral("NV_PLANE_DEGAMMA_LUT")), uint64_t(0));
            QCOMPARE(mockPlane->getProp(QStringLiteral("NV_PLANE_DEGAMMA_MULTIPLIER")), uint64_t(1) << 32);
            QCOMPARE(mockPlane->getProp(QStringLiteral("NV_PLANE_LMS_CTM")), uint64_t(0));
            QCOMPARE(mockPlane->getProp(QStringLiteral("NV_PLANE_LMS_TO_ITP_CTM")), uint64_t(0));
            QCOMPARE(mockPlane->getProp(QStringLiteral("NV_PLANE_TMO_LUT")), uint64_t(0));
            QCOMPARE(mockPlane->getProp(QStringLiteral("NV_PLANE_TMO_SAT_CORR_ENABLE")), uint64_t(0));
            QCOMPARE(mockPlane->getProp(QStringLiteral("NV_PLANE_ITP_TO_LMS_CTM")), uint64_t(0));
            QCOMPARE(mockPlane->getProp(QStringLiteral("NV_PLANE_BLEND_CTM")), uint64_t(0));
        }
    }

    gpu.reset();
    verifyCleanup(mockGpu.get());
}

namespace
{

class FakeDmabufBuffer : public GraphicsBuffer
{
public:
    FakeDmabufBuffer(int width, int height, uint32_t format, uint64_t modifier, uint32_t pitch)
    {
        m_attrs.planeCount = 1;
        m_attrs.width = width;
        m_attrs.height = height;
        m_attrs.format = format;
        m_attrs.modifier = modifier;
        m_attrs.pitch[0] = pitch;
    }
    QSize size() const override
    {
        return QSize(m_attrs.width, m_attrs.height);
    }
    bool hasAlphaChannel() const override
    {
        return false;
    }
    const DmaBufAttributes *dmabufAttributes() const override
    {
        return &m_attrs;
    }
    uint32_t format() const override
    {
        return m_attrs.format;
    }
    uint64_t modifier() const override
    {
        return m_attrs.modifier;
    }
    uint32_t pitch() const override
    {
        return m_attrs.pitch[0];
    }

private:
    DmaBufAttributes m_attrs;
};

struct GraphicsBufferDeleter
{
    void operator()(GraphicsBuffer *buffer) const
    {
        if (buffer) {
            buffer->drop();
        }
    }
};

using OwnedFakeBuffer = std::unique_ptr<FakeDmabufBuffer, GraphicsBufferDeleter>;

class TestDrmLayer : public DrmPipelineLayer
{
public:
    explicit TestDrmLayer(DrmPlane *plane)
        : DrmPipelineLayer(plane)
    {
    }
    explicit TestDrmLayer(DrmPlane::TypeIndex type)
        : DrmPipelineLayer(type)
    {
    }
    bool preparePresentationTest() override
    {
        if (!m_buffer && m_plane) {
            const QSize sz = targetRect().isEmpty() ? QSize(1920, 1080) : targetRect().size();
            m_testBufferOwner.reset(new FakeDmabufBuffer(sz.width(), sz.height(), DRM_FORMAT_XRGB8888, DRM_FORMAT_MOD_LINEAR, sz.width() * 4));
            uint32_t fbId = 0;
            if (drmModeAddFB2(m_plane->gpu()->fd(), sz.width(), sz.height(), DRM_FORMAT_XRGB8888, nullptr, nullptr, nullptr, &fbId, 0) != 0) {
                return false;
            }
            m_buffer = std::make_shared<DrmFramebuffer>(std::make_shared<DrmFramebufferData>(m_plane->gpu(), fbId, m_testBufferOwner.get()), m_testBufferOwner.get(), FileDescriptor{});
            setColor(ColorDescription::sRGB, RenderingIntent::Perceptual, ColorPipeline{});
        }
        return m_buffer != nullptr;
    }
    std::optional<OutputLayerBeginFrameInfo> beginFrame(OutputFrame *) override
    {
        return std::nullopt;
    }
    bool endFrame(const Region &, const Region &, OutputFrame *) override
    {
        return false;
    }
    void releaseBuffers() override
    {
        m_buffer.reset();
        m_testBufferOwner.reset();
    }
    std::shared_ptr<DrmFramebuffer> currentBuffer() const override
    {
        return m_buffer;
    }
    void setCurrentBuffer(const std::shared_ptr<DrmFramebuffer> &fb)
    {
        m_buffer = fb;
    }

private:
    OwnedFakeBuffer m_testBufferOwner;
    std::shared_ptr<DrmFramebuffer> m_buffer;
};

class TestDrmRenderBackend : public DrmRenderBackend
{
public:
    std::unique_ptr<DrmPipelineLayer> createDrmPlaneLayer(DrmPlane *plane) override
    {
        return std::make_unique<TestDrmLayer>(plane);
    }
    std::unique_ptr<DrmPipelineLayer> createDrmPlaneLayer(DrmGpu *, DrmPlane::TypeIndex type) override
    {
        return std::make_unique<TestDrmLayer>(type);
    }
    std::unique_ptr<DrmOutputLayer> createLayer(DrmVirtualOutput *) override
    {
        return nullptr;
    }
};

} // namespace

void DrmTest::testMultiMonitorDedicatedOverlayAssignment()
{
    // Mirrors RTX 4090 multi-monitor plane topology: 2 CRTCs, each with 1 Primary,
    // 1 Cursor, and 1 exclusively-bound Overlay (possible_crtcs == 1 << pipeIndex),
    // plus 1 shared Overlay (possible_crtcs == 0b11) that must NOT be statically bound
    // on multi-monitor setups.
    const auto mockGpu = findPrimaryDevice(2);
    QVERIFY(mockGpu);
    mockGpu->deviceCaps[MOCKDRM_DEVICE_CAP_ATOMIC] = 1;

    // Add per-CRTC cursors + per-CRTC dedicated overlays + 1 shared overlay
    mockGpu->planes << std::make_shared<MockPlane>(mockGpu.get(), PlaneType::Cursor, 0);
    mockGpu->planes << std::make_shared<MockPlane>(mockGpu.get(), PlaneType::Cursor, 1);
    const auto overlay0 = std::make_shared<MockPlane>(mockGpu.get(), PlaneType::Overlay, 0);
    const auto overlay1 = std::make_shared<MockPlane>(mockGpu.get(), PlaneType::Overlay, 1);
    const auto sharedOverlay = std::make_shared<MockPlane>(mockGpu.get(), PlaneType::Overlay, 0);
    sharedOverlay->possibleCrtcs = 0b11;
    mockGpu->planes << overlay0 << overlay1 << sharedOverlay;

    const auto conn0 = std::make_shared<MockConnector>(mockGpu.get());
    const auto conn1 = std::make_shared<MockConnector>(mockGpu.get());
    mockGpu->connectors << conn0 << conn1;

    const auto session = Session::create(Session::Type::Noop);
    const auto backend = std::make_unique<DrmBackend>(session.get());
    TestDrmRenderBackend testRenderBackend;
    backend->setRenderBackend(&testRenderBackend);
    auto gpu = std::make_unique<DrmGpu>(backend.get(), mockGpu->fd, DrmDevice::open(mockGpu->devNode));
    gpu->createLayers();

    LatencyExperiment::ensureLoaded();
    const bool previousDirectScanoutFirst = LatencyExperiment::directScanoutFirst();
    const auto restorePolicy = qScopeGuard([previousDirectScanoutFirst]() {
        LatencyExperiment::policy.directScanoutFirst.store(previousDirectScanoutFirst, std::memory_order_relaxed);
    });

    QVERIFY(gpu->updateOutputs());
    QCOMPARE(gpu->drmOutputs().size(), 2);

    // Enable both outputs and run CRTC assignment + layer assignment
    DrmOutput *const out0 = gpu->drmOutputs()[0];
    DrmOutput *const out1 = gpu->drmOutputs()[1];
    out0->renderLoop()->inhibit();
    out1->renderLoop()->inhibit();
    out0->pipeline()->setEnable(true);
    out0->pipeline()->setActive(true);
    out1->pipeline()->setEnable(true);
    out1->pipeline()->setActive(true);

    const auto countGenericLayers = [&](DrmOutput *out) {
        const auto layers = gpu->compatibleOutputLayers(out);
        return std::ranges::count_if(layers, [](OutputLayer *layer) {
            return layer->type() == OutputLayerType::GenericLayer;
        });
    };

    // Policy OFF: stock KWin disables multi-monitor overlays and recommendsOverlayUse() == false
    LatencyExperiment::policy.directScanoutFirst.store(false, std::memory_order_relaxed);
    QVERIFY(gpu->testPendingConfiguration().has_value());
    out0->pipeline()->applyPendingChanges();
    out1->pipeline()->applyPendingChanges();
    QCOMPARE(countGenericLayers(out0), 0);
    QCOMPARE(countGenericLayers(out1), 0);
    QVERIFY(!out0->recommendsOverlayUse());
    QVERIFY(!out1->recommendsOverlayUse());

    // Policy ON: both outputs receive exactly their 1 dedicated overlay (shared overlay stays unassigned)
    LatencyExperiment::policy.directScanoutFirst.store(true, std::memory_order_relaxed);
    QVERIFY(gpu->testPendingConfiguration().has_value());
    out0->pipeline()->applyPendingChanges();
    out1->pipeline()->applyPendingChanges();
    QCOMPARE(countGenericLayers(out0), 1);
    QCOMPARE(countGenericLayers(out1), 1);
    QVERIFY(out0->recommendsOverlayUse());
    QVERIFY(out1->recommendsOverlayUse());

    // Verify each output got the overlay exclusively matching its CRTC (not the shared overlay)
    for (DrmOutput *out : {out0, out1}) {
        const uint32_t expectedCrtcBit = 1u << out->pipeline()->crtc()->pipeIndex();
        bool foundOverlay = false;
        for (DrmPipelineLayer *layer : out->pipeline()->layers()) {
            if (layer->type() == OutputLayerType::GenericLayer) {
                QVERIFY(layer->plane());
                QCOMPARE(layer->plane()->possibleCrtcs(), expectedCrtcBit);
                QVERIFY(layer->plane()->id() != sharedOverlay->id);
                foundOverlay = true;
            }
        }
        QVERIFY(foundOverlay);
    }

    gpu->releaseBuffers();
    gpu.reset();
    verifyCleanup(mockGpu.get());
}

void DrmTest::testSteadyStatePresentCacheAndSourceRectEpsilon()
{
    // 1. Verifies DrmPipeline::testPresent() steady-state validated cache skips
    //    redundant DRM_MODE_ATOMIC_TEST_ONLY ioctls on FB-only dmabuf swapchain flips,
    //    invalidates on geometry/format/mode/modesetEpoch changes, and fails closed when off.
    // 2. Verifies EglGbmLayer::earlyScanoutCheckResult() fractional sourceRect epsilon.
    const auto mockGpu = findPrimaryDevice(1);
    QVERIFY(mockGpu);
    mockGpu->deviceCaps[MOCKDRM_DEVICE_CAP_ATOMIC] = 1;

    const auto conn = std::make_shared<MockConnector>(mockGpu.get());
    mockGpu->connectors << conn;

    const auto session = Session::create(Session::Type::Noop);
    const auto backend = std::make_unique<DrmBackend>(session.get());
    TestDrmRenderBackend testRenderBackend;
    backend->setRenderBackend(&testRenderBackend);
    auto gpu = std::make_unique<DrmGpu>(backend.get(), mockGpu->fd, DrmDevice::open(mockGpu->devNode));
    gpu->createLayers();

    LatencyExperiment::ensureLoaded();
    const bool previousDirectScanoutFirst = LatencyExperiment::directScanoutFirst();
    const auto restorePolicy = qScopeGuard([previousDirectScanoutFirst]() {
        LatencyExperiment::policy.directScanoutFirst.store(previousDirectScanoutFirst, std::memory_order_relaxed);
    });

    QVERIFY(gpu->updateOutputs());
    QCOMPARE(gpu->drmOutputs().size(), 1);
    DrmOutput *const output = gpu->drmOutputs().front();
    output->renderLoop()->inhibit();
    DrmPipeline *const pipeline = output->pipeline();
    pipeline->setEnable(true);
    pipeline->setActive(true);
    QVERIFY(gpu->testPendingConfiguration().has_value());
    pipeline->applyPendingChanges();
    QVERIFY(pipeline->crtc());
    DrmPlane *const primaryPlane = pipeline->crtc()->primaryPlane();
    QVERIFY(primaryPlane);

    // Set up steady-state atomic pipeline with our TestDrmLayer and commit initial modeset
    TestDrmLayer layer(primaryPlane);
    pipeline->setLayers({&layer});
    pipeline->setCrtcColorPipeline(ColorPipeline{});

    auto makeFb = [&](int w, int h, uint32_t fmt, uint64_t mod, uint32_t pitch, OwnedFakeBuffer &owner) -> std::shared_ptr<DrmFramebuffer> {
        owner.reset(new FakeDmabufBuffer(w, h, fmt, mod, pitch));
        uint32_t fbId = 0;
        if (drmModeAddFB2(mockGpu->fd, w, h, fmt, nullptr, nullptr, nullptr, &fbId, 0) != 0) {
            return nullptr;
        }
        return std::make_shared<DrmFramebuffer>(std::make_shared<DrmFramebufferData>(gpu.get(), fbId, owner.get()), owner.get(), FileDescriptor{});
    };

    OwnedFakeBuffer buf1Owner, buf2Owner, buf3Owner, buf4Owner;
    auto fb1 = makeFb(1920, 1080, DRM_FORMAT_XRGB8888, DRM_FORMAT_MOD_LINEAR, 1920 * 4, buf1Owner);
    auto fb2 = makeFb(1920, 1080, DRM_FORMAT_XRGB8888, DRM_FORMAT_MOD_LINEAR, 1920 * 4, buf2Owner);
    auto fb3 = makeFb(1920, 1080, DRM_FORMAT_ABGR2101010, DRM_FORMAT_MOD_LINEAR, 1920 * 4, buf3Owner);
    auto fb4 = makeFb(1920, 1080, DRM_FORMAT_ABGR2101010, DRM_FORMAT_MOD_LINEAR, 1920 * 4, buf4Owner);
    QVERIFY(fb1 && fb2 && fb3 && fb4);

    layer.setEnabled(true);
    layer.setSourceRect(RectF(0, 0, 1920, 1080));
    layer.setTargetRect(Rect(0, 0, 1920, 1080));
    layer.setOffloadTransform(OutputTransform::Normal);
    layer.setColor(ColorDescription::sRGB, RenderingIntent::Perceptual, ColorPipeline{});
    layer.setCurrentBuffer(fb1);
    pipeline->applyPendingChanges();

    // Commit initial modeset so CRTC/connector/plane are active in mock DRM and needsModeset() is false
    QVERIFY(DrmPipeline::commitPipelines({pipeline}, gpu.get(), DrmPipeline::CommitMode::CommitModeset).has_value());

    // Check fractional sourceRect epsilon on real EglGbmLayer
    {
        EglGbmLayer eglLayer(nullptr, primaryPlane);
        OutputLayer &eglLayerBase = eglLayer;
        eglLayer.setOutput(output);
        eglLayer.setColor(ColorDescription::sRGB, RenderingIntent::Perceptual, ColorPipeline{});
        eglLayer.setOffloadTransform(OutputTransform::Normal);
        eglLayer.setTargetRect(Rect(0, 0, 1920, 1080));

        LatencyExperiment::policy.directScanoutFirst.store(true, std::memory_order_relaxed);
        eglLayer.setSourceRect(RectF(0.002, 0.003, 1920.004, 1079.998));
        QCOMPARE(eglLayerBase.earlyScanoutCheckResult(), DirectScanoutCheckResult::Passed);

        // Genuine 0.5 px subpixel offset must still be rejected even with DirectScanoutFirst=1
        eglLayer.setSourceRect(RectF(0.5, 0.0, 1920.0, 1080.0));
        QCOMPARE(eglLayerBase.earlyScanoutCheckResult(), DirectScanoutCheckResult::FractionalSourceRect);

        // With DirectScanoutFirst=0, sub-0.01 px fractional noise fails closed (stock behavior)
        LatencyExperiment::policy.directScanoutFirst.store(false, std::memory_order_relaxed);
        eglLayer.setSourceRect(RectF(0.002, 0.003, 1920.004, 1079.998));
        QCOMPARE(eglLayerBase.earlyScanoutCheckResult(), DirectScanoutCheckResult::FractionalSourceRect);
    }

    LatencyExperiment::policy.directScanoutFirst.store(true, std::memory_order_relaxed);
    const std::shared_ptr<OutputFrame> frame;

    // Frame 1: cold cache -> executes TEST_ONLY once
    const uint64_t tests0 = mockGpu->atomicTestCount.load();
    QVERIFY(pipeline->testPresent(frame).has_value());
    QCOMPARE(mockGpu->atomicTestCount.load(), tests0 + 1);

    // Frame 2: swap to fb2 (same format/modifier/size/stride) -> cache hit, 0 TEST_ONLY ioctls!
    layer.setCurrentBuffer(fb2);
    QVERIFY(pipeline->testPresent(frame).has_value());
    QCOMPARE(mockGpu->atomicTestCount.load(), tests0 + 1);

    // Frame 3: format changes to ABGR2101010 (fb3) -> cache miss, runs TEST_ONLY once
    layer.setCurrentBuffer(fb3);
    QVERIFY(pipeline->testPresent(frame).has_value());
    QCOMPARE(mockGpu->atomicTestCount.load(), tests0 + 2);

    // Frame 4: swap to fb4 (same new format) -> cache hit, 0 TEST_ONLY ioctls!
    layer.setCurrentBuffer(fb4);
    QVERIFY(pipeline->testPresent(frame).has_value());
    QCOMPARE(mockGpu->atomicTestCount.load(), tests0 + 2);

    // Frame 5: targetRect changes -> cache miss, runs TEST_ONLY once
    layer.setTargetRect(Rect(0, 0, 1280, 720));
    QVERIFY(pipeline->testPresent(frame).has_value());
    QCOMPARE(mockGpu->atomicTestCount.load(), tests0 + 3);

    // Frame 6: modesetEpoch bumps (e.g. another monitor reconfigured) -> cache miss!
    gpu->bumpModesetEpoch();
    QVERIFY(pipeline->testPresent(frame).has_value());
    QCOMPARE(mockGpu->atomicTestCount.load(), tests0 + 4);

    // Frame 7: steady state again -> cache hit
    QVERIFY(pipeline->testPresent(frame).has_value());
    QCOMPARE(mockGpu->atomicTestCount.load(), tests0 + 4);

    // Frame 8: policy OFF -> fails closed, runs TEST_ONLY again
    LatencyExperiment::policy.directScanoutFirst.store(false, std::memory_order_relaxed);
    QVERIFY(pipeline->testPresent(frame).has_value());
    QCOMPARE(mockGpu->atomicTestCount.load(), tests0 + 5);

    layer.releaseBuffers();
    fb1.reset();
    fb2.reset();
    fb3.reset();
    fb4.reset();
    pipeline->setLayers({});
    pipeline->applyPendingChanges();
    gpu->releaseBuffers();
    gpu.reset();
    verifyCleanup(mockGpu.get());
}

void DrmTest::testSteadyStateDeltaCommit()
{
    const auto mockGpu = findPrimaryDevice(1);
    QVERIFY(mockGpu);
    mockGpu->deviceCaps[MOCKDRM_DEVICE_CAP_ATOMIC] = 1;
    mockGpu->connectors.push_back(std::make_shared<MockConnector>(mockGpu.get()));
    mockGpu->planes.push_back(std::make_shared<MockPlane>(mockGpu.get(), PlaneType::Overlay, 0));

    const auto session = Session::create(Session::Type::Noop);
    const auto backend = std::make_unique<DrmBackend>(session.get());
    TestDrmRenderBackend testRenderBackend;
    backend->setRenderBackend(&testRenderBackend);
    auto gpu = std::make_unique<DrmGpu>(backend.get(), mockGpu->fd, DrmDevice::open(mockGpu->devNode));
    gpu->createLayers();

    LatencyExperiment::ensureLoaded();
    const bool previousDirectScanoutFirst = LatencyExperiment::directScanoutFirst();
    const auto restorePolicy = qScopeGuard([previousDirectScanoutFirst]() {
        LatencyExperiment::policy.directScanoutFirst.store(previousDirectScanoutFirst, std::memory_order_relaxed);
    });
    LatencyExperiment::policy.directScanoutFirst.store(true, std::memory_order_relaxed);

    QVERIFY(gpu->updateOutputs());
    QCOMPARE(gpu->drmOutputs().size(), 1);
    DrmOutput *const output = gpu->drmOutputs().front();
    output->renderLoop()->inhibit();
    DrmPipeline *const pipeline = output->pipeline();
    pipeline->setEnable(true);
    pipeline->setActive(true);
    QVERIFY(gpu->testPendingConfiguration().has_value());
    pipeline->applyPendingChanges();
    DrmPlane *const primaryPlane = pipeline->crtc()->primaryPlane();
    QVERIFY(primaryPlane);
    DrmPlane *overlayPlane = nullptr;
    for (DrmPipelineLayer *layer : pipeline->layers()) {
        if (layer->plane() && layer->plane() != primaryPlane) {
            overlayPlane = layer->plane();
            break;
        }
    }
    QVERIFY(overlayPlane);

    TestDrmLayer primaryLayer(primaryPlane);
    TestDrmLayer overlayLayer(overlayPlane);
    pipeline->setLayers({&primaryLayer, &overlayLayer});
    pipeline->setCrtcColorPipeline(ColorPipeline{});
    pipeline->setPresentationMode(PresentationMode::AdaptiveSync);

    auto makeFb = [&](int w, int h, OwnedFakeBuffer &owner) -> std::shared_ptr<DrmFramebuffer> {
        owner.reset(new FakeDmabufBuffer(w, h, DRM_FORMAT_XRGB8888, DRM_FORMAT_MOD_LINEAR, w * 4));
        uint32_t fbId = 0;
        if (drmModeAddFB2(mockGpu->fd, w, h, DRM_FORMAT_XRGB8888, nullptr, nullptr, nullptr, &fbId, 0) != 0) {
            return nullptr;
        }
        return std::make_shared<DrmFramebuffer>(std::make_shared<DrmFramebufferData>(gpu.get(), fbId, owner.get()), owner.get(), FileDescriptor{}, /*alreadyReadable=*/true);
    };

    OwnedFakeBuffer buf1Owner, buf2Owner, buf3Owner;
    auto fb1 = makeFb(1920, 1080, buf1Owner);
    auto fb2 = makeFb(1920, 1080, buf2Owner);
    auto fb3 = makeFb(1920, 1080, buf3Owner);
    QVERIFY(fb1 && fb2 && fb3);

    primaryLayer.setEnabled(true);
    primaryLayer.setSourceRect(RectF(0, 0, 1920, 1080));
    primaryLayer.setTargetRect(Rect(0, 0, 1920, 1080));
    primaryLayer.setOffloadTransform(OutputTransform::Normal);
    primaryLayer.setColor(ColorDescription::sRGB, RenderingIntent::Perceptual, ColorPipeline{});
    primaryLayer.setCurrentBuffer(fb1);
    overlayLayer.setEnabled(false);
    overlayPlane->setQueuedEnabled(false);
    pipeline->applyPendingChanges();

    QVERIFY(DrmPipeline::commitPipelines({pipeline}, gpu.get(), DrmPipeline::CommitMode::CommitModeset).has_value());

    LatencyExperiment::policy.directScanoutFirst.store(true, std::memory_order_relaxed);
    auto presentAndFlip = [&](const QList<OutputLayer *> &layers, uint64_t expectedCommitCount) {
        const auto frame = std::make_shared<OutputFrame>(output->renderLoop(), std::chrono::nanoseconds(4'166'667));
        frame->setPresentationMode(PresentationMode::AdaptiveSync);
        output->renderLoop()->prepareNewFrame();
        QVERIFY(pipeline->present(layers, frame).has_value());
        output->renderLoop()->newFramePrepared();
        QTRY_COMPARE_WITH_TIMEOUT(mockGpu->atomicCommitCount.load(std::memory_order_acquire), expectedCommitCount, 2000);
        DrmCommit *const committed = DrmCommit::take(mockGpu->lastCommitUserData.load(std::memory_order_relaxed));
        QVERIFY(committed != nullptr);
        committed->pageFlipped(std::chrono::steady_clock::now().time_since_epoch());
    };

    const uint64_t commits0 = mockGpu->atomicCommitCount.load(std::memory_order_acquire);

    // Frame 1: first full commit sends full primary plane + presentation state (> 1 property)
    presentAndFlip({&primaryLayer, &overlayLayer}, commits0 + 1);
    QVERIFY(mockGpu->lastCommitPropertyCount.load() > 1);

    // Frame 2: only primary FB_ID changed (even if already-disabled overlay is also passed) ->
    // delta fast path sends ONLY 1 object (primary plane) and 1 property (FB_ID)!
    primaryLayer.setCurrentBuffer(fb2);
    presentAndFlip({&primaryLayer, &overlayLayer}, commits0 + 2);
    QCOMPARE(mockGpu->lastCommitObjectCount.load(), uint64_t(1));
    QCOMPARE(mockGpu->lastCommitPropertyCount.load(), uint64_t(1));

    // Frame 3: targetRect changes -> must fall back to full commit (> 1 property)
    primaryLayer.setTargetRect(Rect(0, 0, 1280, 720));
    primaryLayer.setCurrentBuffer(fb3);
    presentAndFlip({&primaryLayer}, commits0 + 3);
    QVERIFY(mockGpu->lastCommitPropertyCount.load() > 1);

    // Frame 4: back to steady state -> returns to 1-object / 1-property delta commit
    primaryLayer.setCurrentBuffer(fb1);
    presentAndFlip({&primaryLayer}, commits0 + 4);
    QCOMPARE(mockGpu->lastCommitObjectCount.load(), uint64_t(1));
    QCOMPARE(mockGpu->lastCommitPropertyCount.load(), uint64_t(1));

    // Frame 5: modesetEpoch bumps -> forces full commit
    gpu->bumpModesetEpoch();
    primaryLayer.setCurrentBuffer(fb2);
    presentAndFlip({&primaryLayer}, commits0 + 5);
    QVERIFY(mockGpu->lastCommitPropertyCount.load() > 1);

    // Frame 6: DirectScanoutFirst=false -> fails closed to stock full commit
    LatencyExperiment::policy.directScanoutFirst.store(false, std::memory_order_relaxed);
    primaryLayer.setCurrentBuffer(fb3);
    presentAndFlip({&primaryLayer}, commits0 + 6);
    QVERIFY(mockGpu->lastCommitPropertyCount.load() > 1);

    primaryLayer.releaseBuffers();
    overlayLayer.releaseBuffers();
    fb1.reset();
    fb2.reset();
    fb3.reset();
    pipeline->setLayers({});
    pipeline->applyPendingChanges();
    gpu->releaseBuffers();
    gpu.reset();
    verifyCleanup(mockGpu.get());
}

void DrmTest::testAsyncCursorMoveSkipsRedundantAtomicTest()
{
    const auto mockGpu = findPrimaryDevice(1);
    QVERIFY(mockGpu);
    mockGpu->deviceCaps[MOCKDRM_DEVICE_CAP_ATOMIC] = 1;
    mockGpu->connectors.push_back(std::make_shared<MockConnector>(mockGpu.get()));
    mockGpu->planes.push_back(std::make_shared<MockPlane>(mockGpu.get(), PlaneType::Cursor, 0));

    const auto session = Session::create(Session::Type::Noop);
    const auto backend = std::make_unique<DrmBackend>(session.get());
    TestDrmRenderBackend testRenderBackend;
    backend->setRenderBackend(&testRenderBackend);
    auto gpu = std::make_unique<DrmGpu>(backend.get(), mockGpu->fd, DrmDevice::open(mockGpu->devNode));
    gpu->createLayers();

    LatencyExperiment::ensureLoaded();
    const bool previousDirectScanoutFirst = LatencyExperiment::directScanoutFirst();
    const auto restorePolicy = qScopeGuard([previousDirectScanoutFirst]() {
        LatencyExperiment::policy.directScanoutFirst.store(previousDirectScanoutFirst, std::memory_order_relaxed);
    });
    LatencyExperiment::policy.directScanoutFirst.store(true, std::memory_order_relaxed);

    QVERIFY(gpu->updateOutputs());
    QCOMPARE(gpu->drmOutputs().size(), 1);
    DrmOutput *const output = gpu->drmOutputs().front();
    output->renderLoop()->inhibit();
    DrmPipeline *const pipeline = output->pipeline();
    pipeline->setEnable(true);
    pipeline->setActive(true);
    QVERIFY(gpu->testPendingConfiguration().has_value());
    pipeline->applyPendingChanges();
    DrmPlane *const primaryPlane = pipeline->crtc()->primaryPlane();
    QVERIFY(primaryPlane);
    DrmPlane *cursorPlane = nullptr;
    for (DrmPipelineLayer *layer : pipeline->layers()) {
        if (layer->plane() && layer->plane()->type.enumValue() == DrmPlane::TypeIndex::Cursor) {
            cursorPlane = layer->plane();
            break;
        }
    }
    QVERIFY(cursorPlane);

    TestDrmLayer primaryLayer(primaryPlane);
    TestDrmLayer cursorLayer(cursorPlane);
    pipeline->setLayers({&primaryLayer, &cursorLayer});
    pipeline->setCrtcColorPipeline(ColorPipeline{});
    pipeline->setPresentationMode(PresentationMode::AdaptiveSync);

    auto makeFb = [&](int w, int h, uint32_t fmt, OwnedFakeBuffer &owner) -> std::shared_ptr<DrmFramebuffer> {
        owner.reset(new FakeDmabufBuffer(w, h, fmt, DRM_FORMAT_MOD_LINEAR, w * 4));
        uint32_t fbId = 0;
        if (drmModeAddFB2(mockGpu->fd, w, h, fmt, nullptr, nullptr, nullptr, &fbId, 0) != 0) {
            return nullptr;
        }
        return std::make_shared<DrmFramebuffer>(std::make_shared<DrmFramebufferData>(gpu.get(), fbId, owner.get()), owner.get(), FileDescriptor{}, /*alreadyReadable=*/true);
    };

    OwnedFakeBuffer primaryOwner, cursorOwner1, cursorOwner2;
    auto primaryFb = makeFb(1920, 1080, DRM_FORMAT_XRGB8888, primaryOwner);
    auto cursorFb1 = makeFb(64, 64, DRM_FORMAT_ARGB8888, cursorOwner1);
    auto cursorFb2 = makeFb(64, 64, DRM_FORMAT_ARGB8888, cursorOwner2);
    QVERIFY(primaryFb && cursorFb1 && cursorFb2);

    primaryLayer.setEnabled(true);
    primaryLayer.setSourceRect(RectF(0, 0, 1920, 1080));
    primaryLayer.setTargetRect(Rect(0, 0, 1920, 1080));
    primaryLayer.setOffloadTransform(OutputTransform::Normal);
    primaryLayer.setColor(ColorDescription::sRGB, RenderingIntent::Perceptual, ColorPipeline{});
    primaryLayer.setCurrentBuffer(primaryFb);

    cursorLayer.setEnabled(true);
    cursorLayer.setSourceRect(RectF(0, 0, 64, 64));
    cursorLayer.setTargetRect(Rect(100, 100, 64, 64));
    cursorLayer.setOffloadTransform(OutputTransform::Normal);
    cursorLayer.setColor(ColorDescription::sRGB, RenderingIntent::Perceptual, ColorPipeline{});
    cursorLayer.setCurrentBuffer(cursorFb1);
    pipeline->applyPendingChanges();

    QVERIFY(DrmPipeline::commitPipelines({pipeline}, gpu.get(), DrmPipeline::CommitMode::CommitModeset).has_value());

    auto asyncMoveAndFlip = [&](const Rect &rect, uint64_t expectedCommits) {
        cursorLayer.setTargetRect(rect);
        QVERIFY(pipeline->presentAsync(&cursorLayer, std::nullopt).has_value());
        QTRY_COMPARE_WITH_TIMEOUT(mockGpu->atomicCommitCount.load(std::memory_order_acquire), expectedCommits, 2000);
        DrmCommit *const committed = DrmCommit::take(mockGpu->lastCommitUserData.load(std::memory_order_relaxed));
        QVERIFY(committed != nullptr);
        committed->pageFlipped(std::chrono::steady_clock::now().time_since_epoch());
    };

    const uint64_t tests0 = mockGpu->atomicTestCount.load();
    const uint64_t commits0 = mockGpu->atomicCommitCount.load(std::memory_order_acquire);

    // 1. Cold cache: runs TEST_ONLY once and caches validated state + cursor FB id
    asyncMoveAndFlip(Rect(120, 140, 64, 64), commits0 + 1);
    QCOMPARE(mockGpu->atomicTestCount.load(), tests0 + 1);

    // 2. Steady-state in-bounds cursor move (same FB, same size): skips TEST_ONLY!
    asyncMoveAndFlip(Rect(240, 320, 64, 64), commits0 + 2);
    QCOMPARE(mockGpu->atomicTestCount.load(), tests0 + 1);

    // 3. Subsequent primary testPresent() ALSO hits cache because cursor targetRect stayed synchronized
    QVERIFY(pipeline->testPresent(nullptr).has_value());
    QCOMPARE(mockGpu->atomicTestCount.load(), tests0 + 1);

    // 4. Partially off-screen cursor move: conservatively runs TEST_ONLY
    asyncMoveAndFlip(Rect(-16, 100, 64, 64), commits0 + 3);
    QCOMPARE(mockGpu->atomicTestCount.load(), tests0 + 2);

    // 5. Back in-bounds with same FB: cache hit again
    asyncMoveAndFlip(Rect(300, 200, 64, 64), commits0 + 4);
    QCOMPARE(mockGpu->atomicTestCount.load(), tests0 + 2);

    // 6. Cursor FB changes (e.g. cursor shape change): conservatively runs TEST_ONLY
    cursorLayer.setCurrentBuffer(cursorFb2);
    asyncMoveAndFlip(Rect(310, 210, 64, 64), commits0 + 5);
    QCOMPARE(mockGpu->atomicTestCount.load(), tests0 + 3);

    // 7. In-bounds move with new validated cursor FB: cache hit
    asyncMoveAndFlip(Rect(350, 250, 64, 64), commits0 + 6);
    QCOMPARE(mockGpu->atomicTestCount.load(), tests0 + 3);

    // 8. Modeset epoch bumps: forces TEST_ONLY
    gpu->bumpModesetEpoch();
    asyncMoveAndFlip(Rect(360, 260, 64, 64), commits0 + 7);
    QCOMPARE(mockGpu->atomicTestCount.load(), tests0 + 4);

    // 9. DirectScanoutFirst=false: fails closed to stock TEST_ONLY
    LatencyExperiment::policy.directScanoutFirst.store(false, std::memory_order_relaxed);
    asyncMoveAndFlip(Rect(380, 280, 64, 64), commits0 + 8);
    QCOMPARE(mockGpu->atomicTestCount.load(), tests0 + 5);

    primaryLayer.releaseBuffers();
    cursorLayer.releaseBuffers();
    primaryFb.reset();
    cursorFb1.reset();
    cursorFb2.reset();
    pipeline->setLayers({});
    pipeline->applyPendingChanges();
    gpu->releaseBuffers();
    gpu.reset();
    verifyCleanup(mockGpu.get());
}

void DrmTest::testExplicitSignaledAcquireFenceSkipsExport()
{
    const auto mockGpu = findPrimaryDevice(1);
    QVERIFY(mockGpu);
    mockGpu->deviceCaps[MOCKDRM_DEVICE_CAP_ATOMIC] = 1;
    const auto session = Session::create(Session::Type::Noop);
    const auto backend = std::make_unique<DrmBackend>(session.get());
    auto gpu = std::make_unique<DrmGpu>(backend.get(), mockGpu->fd, DrmDevice::open(mockGpu->devNode));

    uint32_t fbId1 = 0;
    QCOMPARE(drmModeAddFB2(mockGpu->fd, 64, 64, DRM_FORMAT_XRGB8888, nullptr, nullptr, nullptr, &fbId1, 0), 0);
    auto signaledFb = std::make_shared<DrmFramebuffer>(std::make_shared<DrmFramebufferData>(gpu.get(), fbId1, nullptr), nullptr, std::shared_ptr<FileDescriptor>{}, /*alreadyReadable=*/true);
    QVERIFY(signaledFb->isAlreadyReadable());
    QVERIFY(signaledFb->isReadable());
    QVERIFY(!signaledFb->syncFd().isValid());
    std::vector<pollfd> fds;
    signaledFb->addReadinessFds(fds);
    QVERIFY(fds.empty());

    // Sharing a ref-counted fence fd across two framebuffers avoids dup() churn
    // while tracking readiness accurately.
    auto sharedFence = std::make_shared<FileDescriptor>(eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK));
    QVERIFY(sharedFence->isValid());
    uint32_t fbId2 = 0;
    QCOMPARE(drmModeAddFB2(mockGpu->fd, 64, 64, DRM_FORMAT_XRGB8888, nullptr, nullptr, nullptr, &fbId2, 0), 0);
    auto pendingFb = std::make_shared<DrmFramebuffer>(std::make_shared<DrmFramebufferData>(gpu.get(), fbId2, nullptr), nullptr, sharedFence, /*alreadyReadable=*/false);
    QVERIFY(!pendingFb->isAlreadyReadable());
    QVERIFY(!pendingFb->isReadable());
    QCOMPARE(pendingFb->syncFd().get(), sharedFence->get());
    pendingFb->addReadinessFds(fds);
    QCOMPARE(fds.size(), size_t(1));
    QCOMPARE(fds.front().fd, sharedFence->get());

    QCOMPARE(eventfd_write(sharedFence->get(), 1), 0);
    QVERIFY(pendingFb->isReadable());
    QVERIFY(pendingFb->isAlreadyReadable());

    pendingFb.reset();
    signaledFb.reset();
    gpu.reset();
    verifyCleanup(mockGpu.get());
}

void DrmTest::testNvidiaInFenceCommitAndFallback()
{
    const auto mockGpu = findPrimaryDevice(1);
    QVERIFY(mockGpu);
    mockGpu->name = QByteArrayLiteral("nvidia-drm");
    mockGpu->deviceCaps[MOCKDRM_DEVICE_CAP_ATOMIC] = 1;
    mockGpu->connectors.push_back(std::make_shared<MockConnector>(mockGpu.get()));
    mockGpu->planes.front()->props << MockProperty(mockGpu->planes.front().get(), QStringLiteral("IN_FENCE_FD"), static_cast<uint64_t>(-1), DRM_MODE_PROP_RANGE);
    auto cursorMockPlane = std::make_shared<MockPlane>(mockGpu.get(), PlaneType::Cursor, 0);
    cursorMockPlane->props << MockProperty(cursorMockPlane.get(), QStringLiteral("IN_FENCE_FD"), static_cast<uint64_t>(-1), DRM_MODE_PROP_RANGE);
    mockGpu->planes.push_back(cursorMockPlane);

    const auto session = Session::create(Session::Type::Noop);
    const auto backend = std::make_unique<DrmBackend>(session.get());
    TestDrmRenderBackend testRenderBackend;
    backend->setRenderBackend(&testRenderBackend);
    auto gpu = std::make_unique<DrmGpu>(backend.get(), mockGpu->fd, DrmDevice::open(mockGpu->devNode));
    gpu->createLayers();

    LatencyExperiment::ensureLoaded();
    const bool previousNvidiaInFence = LatencyExperiment::nvidiaInFenceSubmit();
    const auto restorePolicy = qScopeGuard([previousNvidiaInFence]() {
        LatencyExperiment::policy.nvidiaInFenceSubmit.store(previousNvidiaInFence, std::memory_order_relaxed);
    });

    QVERIFY(gpu->updateOutputs());
    DrmOutput *const output = gpu->drmOutputs().front();
    output->renderLoop()->inhibit();
    DrmPipeline *const pipeline = output->pipeline();
    pipeline->setEnable(true);
    pipeline->setActive(true);
    QVERIFY(gpu->testPendingConfiguration().has_value());
    pipeline->applyPendingChanges();
    DrmPlane *const primaryPlane = pipeline->crtc()->primaryPlane();
    QVERIFY(primaryPlane && primaryPlane->inFenceFd.isValid());
    DrmPlane *cursorPlane = nullptr;
    for (DrmPipelineLayer *layer : pipeline->layers()) {
        if (layer->plane() && layer->plane()->type.enumValue() == DrmPlane::TypeIndex::Cursor) {
            cursorPlane = layer->plane();
            break;
        }
    }
    QVERIFY(cursorPlane);

    TestDrmLayer primaryLayer(primaryPlane);
    pipeline->setLayers({&primaryLayer});
    uint32_t fbId = 0;
    QCOMPARE(drmModeAddFB2(mockGpu->fd, 1920, 1080, DRM_FORMAT_XRGB8888, nullptr, nullptr, nullptr, &fbId, 0), 0);
    auto initFb = std::make_shared<DrmFramebuffer>(std::make_shared<DrmFramebufferData>(gpu.get(), fbId, nullptr), nullptr, FileDescriptor{}, /*alreadyReadable=*/true);
    primaryLayer.setEnabled(true);
    primaryLayer.setSourceRect(RectF(0, 0, 1920, 1080));
    primaryLayer.setTargetRect(Rect(0, 0, 1920, 1080));
    primaryLayer.setOffloadTransform(OutputTransform::Normal);
    primaryLayer.setColor(ColorDescription::sRGB, RenderingIntent::Perceptual, ColorPipeline{});
    primaryLayer.setCurrentBuffer(initFb);
    pipeline->applyPendingChanges();
    QVERIFY(DrmPipeline::commitPipelines({pipeline}, gpu.get(), DrmPipeline::CommitMode::CommitModeset).has_value());

    // Unsignaled primary buffer fence
    auto pendingFence = std::make_shared<FileDescriptor>(eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK));
    QVERIFY(pendingFence->isValid());
    uint32_t fbId2 = 0;
    QCOMPARE(drmModeAddFB2(mockGpu->fd, 1920, 1080, DRM_FORMAT_XRGB8888, nullptr, nullptr, nullptr, &fbId2, 0), 0);
    auto pendingFb = std::make_shared<DrmFramebuffer>(std::make_shared<DrmFramebufferData>(gpu.get(), fbId2, nullptr), nullptr, pendingFence, /*alreadyReadable=*/false);

    // Off by default: canSubmitWithNvidiaInFence() is false
    LatencyExperiment::policy.nvidiaInFenceSubmit.store(false, std::memory_order_relaxed);
    auto commit = std::make_unique<DrmAtomicCommit>(gpu.get(), pipeline);
    commit->requestPageflipEvent(pipeline->crtc()->id());
    commit->setPresentationMode(PresentationMode::AdaptiveSync);
    commit->addBuffer(primaryPlane, pendingFb, nullptr);
    QVERIFY(!commit->canSubmitWithNvidiaInFence());

    // Opt-in ON: primary unsignaled fence qualifies, test() never injects IN_FENCE_FD, commit() does
    LatencyExperiment::policy.nvidiaInFenceSubmit.store(true, std::memory_order_relaxed);
    QVERIFY(commit->canSubmitWithNvidiaInFence());
    commit->setUseNvidiaInFence(true);
    QVERIFY(commit->test().has_value());

    // Simulate driver rejection on first commit() -> must cleanly unregister pageflip so retry succeeds
    mockGpu->failNextAtomicCommit.store(true, std::memory_order_release);
    QVERIFY(!commit->commit().has_value());
    // Retry with IN_FENCE_FD still enabled: succeeds and passes the exact fence fd
    QVERIFY(commit->commit().has_value());
    QCOMPARE(mockGpu->lastCommitInFenceFd.load(std::memory_order_relaxed), static_cast<int64_t>(pendingFence->get()));
    DrmCommit *const taken = DrmCommit::take(mockGpu->lastCommitUserData.load(std::memory_order_relaxed));
    QCOMPARE(taken, commit.get());

    // Cursor plane must NEVER qualify for NVIDIA IN_FENCE_FD (nvidia-drm ignores cursor fences)
    auto cursorCommit = std::make_unique<DrmAtomicCommit>(gpu.get(), pipeline);
    cursorCommit->addBuffer(cursorPlane, pendingFb, nullptr);
    QVERIFY(!cursorCommit->canSubmitWithNvidiaInFence());

    cursorCommit.reset();
    commit.reset();
    primaryLayer.releaseBuffers();
    pendingFb.reset();
    initFb.reset();
    pipeline->setLayers({});
    pipeline->applyPendingChanges();
    gpu->releaseBuffers();
    gpu.reset();
    verifyCleanup(mockGpu.get());
}

void DrmTest::testImmediateBatchRenderLoopDispatch()
{
    LatencyExperiment::ensureLoaded();
    const bool previousDirectScanoutFirst = LatencyExperiment::directScanoutFirst();
    const auto restorePolicy = qScopeGuard([previousDirectScanoutFirst]() {
        LatencyExperiment::policy.directScanoutFirst.store(previousDirectScanoutFirst, std::memory_order_relaxed);
    });

    RenderLoop loop(nullptr);
    loop.setRefreshRate(240000);
    loop.setPresentationMode(PresentationMode::Async);
    auto *priv = RenderLoopPrivate::get(&loop);
    int dispatches = 0;
    QObject::connect(&loop, &RenderLoop::frameRequested, &loop, [&dispatches]() {
        ++dispatches;
    });

    // Inside ImmediateDispatchScope with DirectScanoutFirst=true and past deadline:
    // compositeTimer is NOT armed and dispatch runs synchronously on scope exit.
    LatencyExperiment::policy.directScanoutFirst.store(true, std::memory_order_relaxed);
    {
        RenderLoopPrivate::ImmediateDispatchScope scope;
        loop.scheduleRepaint();
        QVERIFY(!priv->isTimerActive());
        QVERIFY(priv->immediateDispatchPending);
        QCOMPARE(dispatches, 0);
    }
    QCOMPARE(dispatches, 1);
    QVERIFY(!priv->immediateDispatchPending);

    // With DirectScanoutFirst=false, fails closed to stock PreciseTimer arming.
    LatencyExperiment::policy.directScanoutFirst.store(false, std::memory_order_relaxed);
    {
        RenderLoopPrivate::ImmediateDispatchScope scope;
        loop.scheduleRepaint();
        QVERIFY(priv->isTimerActive());
        QVERIFY(!priv->immediateDispatchPending);
    }
    QCOMPARE(dispatches, 1);
    loop.inhibit();
}

void DrmTest::testQueuedMergeTearing()
{
    // catches a queued cursor update keeping the async flag of the frame it is
    // merged with: the kernel rejects such a commit, and the frame is lost
    const auto mockGpu = findPrimaryDevice(0);
    QVERIFY(mockGpu);
    const auto session = Session::create(Session::Type::Noop);
    const auto backend = std::make_unique<DrmBackend>(session.get());
    auto gpu = std::make_unique<DrmGpu>(backend.get(), mockGpu->fd, DrmDevice::open(mockGpu->devNode));

    const auto frame = [&gpu](PresentationMode mode) {
        auto commit = std::make_unique<DrmAtomicCommit>(gpu.get());
        commit->setPresentationMode(mode);
        return commit;
    };
    const auto cursorMove = [&gpu]() {
        return std::make_unique<DrmAtomicCommit>(gpu.get());
    };

    auto commit = frame(PresentationMode::AdaptiveAsync);
    commit->mergeQueued(frame(PresentationMode::AdaptiveAsync).get());
    QVERIFY(commit->isTearing());

    commit->mergeQueued(cursorMove().get());
    QCOMPARE(commit->presentationMode(), PresentationMode::AdaptiveSync);

    commit = cursorMove();
    commit->mergeQueued(frame(PresentationMode::Async).get());
    QVERIFY(!commit->isTearing());

    commit = frame(PresentationMode::AdaptiveAsync);
    commit->mergeQueued(frame(PresentationMode::AdaptiveSync).get());
    QVERIFY(!commit->isTearing());

    commit.reset();
    gpu.reset();
    verifyCleanup(mockGpu.get());
}

void DrmTest::testUnsignaledReadFenceHoldsCommit()
{
    // catches a buffer applied before its acquire fence signaled reaching the
    // display while the client is still drawing it, and the fds the commit
    // thread polls for that buffer not being its fence, so the wait misses
    // the moment the buffer becomes ready
    const auto mockGpu = findPrimaryDevice(1);
    QVERIFY(mockGpu);
    const auto session = Session::create(Session::Type::Noop);
    const auto backend = std::make_unique<DrmBackend>(session.get());
    auto gpu = std::make_unique<DrmGpu>(backend.get(), mockGpu->fd, DrmDevice::open(mockGpu->devNode));
    auto plane = std::make_unique<DrmPlane>(gpu.get(), mockGpu->planes.front()->id);
    QVERIFY(plane->init());

    uint32_t framebufferId = 0;
    QCOMPARE(drmModeAddFB2(mockGpu->fd, 64, 64, DRM_FORMAT_XRGB8888, nullptr, nullptr, nullptr, &framebufferId, 0), 0);
    // An eventfd polls readable once written, as a sync_file does once its
    // fence signals. Readiness is all this test reads: the mock plane has no
    // IN_FENCE_FD, and the fence ioctls are not reached.
    FileDescriptor fence(eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK));
    QVERIFY(fence.isValid());
    const int fenceFd = fence.get();
    auto buffer = std::make_shared<DrmFramebuffer>(std::make_shared<DrmFramebufferData>(gpu.get(), framebufferId, nullptr), nullptr, std::move(fence));

    auto commit = std::make_unique<DrmAtomicCommit>(gpu.get());
    commit->setPresentationMode(PresentationMode::Async);
    commit->addBuffer(plane.get(), buffer, nullptr);
    QVERIFY(!commit->isReadyFor(std::chrono::steady_clock::now()));

    std::vector<std::shared_ptr<DrmFramebuffer>> waiting;
    commit->addUnreadableBuffers(waiting);
    QCOMPARE(waiting.size(), size_t(1));
    std::vector<pollfd> fds;
    waiting.front()->addReadinessFds(fds);
    QCOMPARE(fds.size(), size_t(1));
    QCOMPARE(fds.front().fd, fenceFd);

    QCOMPARE(eventfd_write(fenceFd, 1), 0);
    QVERIFY(commit->isReadyFor(std::chrono::steady_clock::now()));

    // A framebuffer without a sync_file or backing GraphicsBuffer must stay readable and not dereference null.
    uint32_t emptyFbId = 0;
    QCOMPARE(drmModeAddFB2(mockGpu->fd, 64, 64, DRM_FORMAT_XRGB8888, nullptr, nullptr, nullptr, &emptyFbId, 0), 0);
    auto emptyBuffer = std::make_shared<DrmFramebuffer>(std::make_shared<DrmFramebufferData>(gpu.get(), emptyFbId, nullptr), nullptr, FileDescriptor{});
    QVERIFY(emptyBuffer->isReadable());
    fds.clear();
    emptyBuffer->addReadinessFds(fds);
    QVERIFY(fds.empty());
    emptyBuffer.reset();

    commit.reset();
    waiting.clear();
    buffer.reset();
    plane.reset();
    gpu.reset();
    verifyCleanup(mockGpu.get());
}

void DrmTest::testReadFenceWaitNeedsAtomic_data()
{
    QTest::addColumn<int>("AMS");
    QTest::newRow("atomic") << 1;
    QTest::newRow("legacy") << 0;
}

void DrmTest::testReadFenceWaitNeedsAtomic()
{
    // catches a legacy GPU accepting a scanout buffer whose fence has not
    // signaled: legacy commits don't wait for it, so the display would show
    // the buffer before the client finished drawing it
    QFETCH(int, AMS);
    const auto mockGpu = findPrimaryDevice(1);
    QVERIFY(mockGpu);
    mockGpu->deviceCaps[MOCKDRM_DEVICE_CAP_ATOMIC] = AMS;
    const auto session = Session::create(Session::Type::Noop);
    const auto backend = std::make_unique<DrmBackend>(session.get());
    auto gpu = std::make_unique<DrmGpu>(backend.get(), mockGpu->fd, DrmDevice::open(mockGpu->devNode));

    QCOMPARE(DrmFramebuffer::commitsWaitForReadFence(gpu.get()), AMS == 1);

    gpu.reset();
    verifyCleanup(mockGpu.get());
}

QTEST_GUILESS_MAIN(DrmTest)
#include "mockDrmTest.moc"
