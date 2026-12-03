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
#include "drm_gpu.h"
#include "drm_output.h"
#include "drm_pipeline.h"
#include "drm_plane.h"
#include "drm_pointer.h"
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
