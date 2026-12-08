/*
    KWin - the KDE window manager
    This file is part of the KDE project.

    SPDX-FileCopyrightText: 2006 Lubos Lunak <l.lunak@kde.org>

    SPDX-License-Identifier: GPL-2.0-or-later
*/
#include "compositor.h"

#include "config-kwin.h"

#include "core/backendoutput.h"
#include "core/brightnessdevice.h"
#include "core/drm_formats.h"
#include "core/drmdevice.h"
#include "core/gpumanager.h"
#include "core/graphicsbufferview.h"
#include "core/latencyexperiment.h"
#include "core/outputbackend.h"
#include "core/outputlayer.h"
#include "core/renderbackend.h"
#include "core/renderdevice.h"
#include "core/renderloop.h"
#include "cursor.h"
#include "cursorsource.h"
#include "dbusinterface.h"
#include "effect/effecthandler.h"
#include "ftrace.h"
#include "opengl/eglbackend.h"
#include "opengl/glplatform.h"
#include "renderloopdrivenqanimationdriver.h"
#include "scene/cursoritem.h"
#include "scene/itemrenderer_opengl.h"
#include "scene/surfaceitem.h"
#include "scene/surfaceitem_wayland.h"
#include "scene/workspacescene.h"
#include "utils/common.h"
#include "utils/envvar.h"
#include "wayland/display.h"
#include "wayland/surface.h"
#include "wayland_server.h"
#include "window.h"
#include "workspace.h"

#include <KCrash>
#include <QQuickWindow>
#include <QScopeGuard>
#include <optional>
#include <ranges>
#include <sys/stat.h>

namespace KWin
{

static const bool s_latencyCaptureEnabled = LatencyExperiment::captureEnabled();

static std::expected<void, OutputError> testPresentation(BackendOutput *output, const std::shared_ptr<OutputFrame> &frame)
{
    if (!s_latencyCaptureEnabled) {
        return output->testPresentation(frame);
    }
    const auto start = std::chrono::steady_clock::now();
    auto result = output->testPresentation(frame);
    frame->recordPresentationTest(std::chrono::steady_clock::now() - start);
    return result;
}

static std::expected<void, OutputError> presentOutput(BackendOutput *output, const QList<OutputLayer *> &layers, const std::shared_ptr<OutputFrame> &frame)
{
    if (!s_latencyCaptureEnabled) {
        return output->present(layers, frame);
    }
    const auto start = std::chrono::steady_clock::now();
    auto result = output->present(layers, frame);
    frame->recordPresentQueue(std::chrono::steady_clock::now() - start);
    return result;
}

Compositor *Compositor::create(QObject *parent)
{
    Q_ASSERT(!s_compositor);
    auto *compositor = new Compositor(parent);
    s_compositor = compositor;
    return compositor;
}

Compositor *Compositor::s_compositor = nullptr;
Compositor *Compositor::self()
{
    return s_compositor;
}

Compositor::Compositor(QObject *workspace)
    : QObject(workspace)
    , m_allowOverlaysEnv(environmentVariableBoolValue("KWIN_USE_OVERLAYS"))
    , m_renderLoopDrivenAnimationDriver(new RenderLoopDrivenQAnimationDriver(this))
    , m_resetTimer(std::make_unique<QTimer>())
{
    // register DBus
    new CompositorDBusInterface(this);

    m_renderLoopDrivenAnimationDriver->install();
    connect(m_renderLoopDrivenAnimationDriver, &RenderLoopDrivenQAnimationDriver::started, this, [this]() {
        // foreach output, schedule repaint on render loop
        for (const auto &it : m_primaryViews) {
            RenderLoop *loop = it.first;
            loop->scheduleRepaint();
        }
    });

    FTraceLogger::create();

    connect(GpuManager::self(), &GpuManager::renderDeviceRemoved, this, [this](RenderDevice *device) {
        if (m_primaryDevice != device) {
            kwinApp()->scene()->detachRenderer(device);
            return;
        }
        if (GpuManager::self()->renderDevices().empty()) {
            qCFatal(KWIN_CORE, "All GPUs were removed!");
            return;
        }
        qCWarning(KWIN_CORE, "Primary GPU %s was removed", qPrintable(m_primaryDevice->path()));
        stop();
        m_primaryDevice = nullptr;
        // this will choose a new render device
        start();
        qCWarning(KWIN_CORE, "Switched primary GPU to %s", qPrintable(m_primaryDevice->path()));
        Q_EMIT primaryGpuChanged();
    });

    m_resetTimer->setSingleShot(true);
    m_resetTimer->setInterval(0);
    connect(m_resetTimer.get(), &QTimer::timeout, this, &Compositor::reinitialize);
}

Compositor::~Compositor()
{
    Q_EMIT aboutToDestroy();
    stop(); // this can't be called in the destructor of Compositor
    s_compositor = nullptr;
}

BackendOutput *Compositor::findOutput(RenderLoop *loop) const
{
    const auto outputs = kwinApp()->outputBackend()->outputs();
    for (BackendOutput *output : outputs) {
        if (output->renderLoop() == loop) {
            return output;
        }
    }
    return nullptr;
}

void Compositor::reinitialize()
{
    // Restart compositing
    stop();
    start();
}

void Compositor::handleFrameRequested(RenderLoop *renderLoop)
{
    composite(renderLoop);
}

bool Compositor::isActive()
{
    return m_state == State::On;
}

RenderBackend *Compositor::backend() const
{
    return m_backend.get();
}

RenderDevice *Compositor::primaryDevice() const
{
    return m_primaryDevice;
}

static QVariantHash collectCrashInformation(const EglBackend *backend)
{
    const GLPlatform *glPlatform = backend->openglContext()->glPlatform();

    QVariantHash gpuInformation;
    gpuInformation[QStringLiteral("api_type")] = QStringLiteral("OpenGL");
    gpuInformation[QStringLiteral("name")] = QString::fromUtf8(glPlatform->glRendererString());
    if (backend->renderDevice()->drmDevice() && backend->renderDevice()->drmDevice()->pciDeviceInfo()) {
        const auto pciInfo = backend->renderDevice()->drmDevice()->pciDeviceInfo();
        gpuInformation[QStringLiteral("id")] = QString::number(pciInfo->device_id, 16);
        gpuInformation[QStringLiteral("vendor_id")] = QString::number(pciInfo->vendor_id, 16);
    }
    if (glPlatform->driverVersion().isValid()) {
        gpuInformation[QStringLiteral("version")] = glPlatform->driverVersion().toString();
    }

    return gpuInformation;
}

static QList<QByteArray> splitPathList(const QByteArray &input, const char delimiter)
{
    QList<QByteArray> ret;
    QByteArray tmp;
    for (int i = 0; i < input.size(); i++) {
        if (input[i] == delimiter) {
            if (i > 0 && input[i - 1] == '\\') {
                tmp[tmp.size() - 1] = delimiter;
            } else if (!tmp.isEmpty()) {
                ret.append(tmp);
                tmp = QByteArray();
            }
        } else {
            tmp.append(input[i]);
        }
    }
    if (!tmp.isEmpty()) {
        ret.append(tmp);
    }
    return ret;
}

const auto s_drmDevicesEnv = splitPathList(qgetenv("KWIN_DRM_DEVICES"), ':');

static RenderDevice *selectRenderDevice()
{
    for (const QByteArray &path : s_drmDevicesEnv) {
        struct stat buf;
        if (stat(path.data(), &buf) == -1) {
            qCWarning(KWIN_CORE) << "Failed to fstat drm fd" << path;
            continue;
        }
        RenderDevice *device = GpuManager::self()->compatibleRenderDevice(buf.st_rdev);
        if (device) {
            return device;
        }
    }
    if (!s_drmDevicesEnv.isEmpty()) {
        return GpuManager::self()->softwareDevice();
    }

    const auto &devices = GpuManager::self()->renderDevices();
    if (devices.empty()) {
        return nullptr;
    }
    const auto filterOutputs = [](RenderDevice *device) {
        return kwinApp()->outputBackend()->outputs()
            | std::views::filter([device](BackendOutput *output) {
            return output->scanoutDevice()
                && GpuManager::self()->compatibleRenderDevice(&*output->scanoutDevice()) == device;
        })
            | std::ranges::to<QList>();
    };
    std::unordered_map<RenderDevice *, QList<BackendOutput *>> outputs;
    for (const auto &device : devices) {
        outputs[device.get()] = filterOutputs(device.get());
    }

    return std::ranges::min_element(devices, [&outputs](const auto &gpu1, const auto &gpu2) {
        const bool software1 = gpu1->eglDisplay()->isSoftwareRenderer();
        const bool software2 = gpu2->eglDisplay()->isSoftwareRenderer();
        if (software1 != software2) {
            // avoid needing to do software rendering with the primary GPU
            return !software1;
        }

        const auto &outputs1 = outputs[gpu1.get()];
        const auto &outputs2 = outputs[gpu2.get()];
        const size_t internalOutputs1 = std::ranges::count_if(outputs1, &BackendOutput::isInternal);
        const size_t internalOutputs2 = std::ranges::count_if(outputs2, &BackendOutput::isInternal);
        if (internalOutputs1 != internalOutputs2) {
            return internalOutputs1 > internalOutputs2;
        }
        const size_t desktopOutputs1 = std::ranges::count_if(outputs1, std::not_fn(&BackendOutput::isNonDesktop));
        const size_t desktopOutputs2 = std::ranges::count_if(outputs2, std::not_fn(&BackendOutput::isNonDesktop));
        if (desktopOutputs1 != desktopOutputs2) {
            return desktopOutputs1 > desktopOutputs2;
        }
        return outputs1.size() > outputs2.size();
    })->get();
}

bool Compositor::attemptOpenGLCompositing()
{
    RenderDevice *device = m_primaryDevice;
    if (!device) {
        device = selectRenderDevice();
        if (!device) {
            qCWarning(KWIN_CORE, "Found no render device!");
            return false;
        }
        qCDebug(KWIN_CORE, "Chose %s as the primary GPU", qPrintable(device->path()));
    }
    std::unique_ptr<EglBackend> backend = kwinApp()->outputBackend()->createOpenGLBackend(device);
    if (!backend->init()) {
        if (!m_primaryDevice) {
            device = GpuManager::self()->softwareDevice();
            backend = kwinApp()->outputBackend()->createOpenGLBackend(device);
            if (backend->init()) {
                qCWarning(KWIN_CORE, "Falling back to a software device!");
            } else {
                return false;
            }
        } else {
            qCWarning(KWIN_CORE, "Initializing OpenGL renderer failed!");
            return false;
        }
    }
    m_primaryDevice = device;

    KCrash::setGPUData(collectCrashInformation(backend.get()));

    const QByteArray forceEnv = qgetenv("KWIN_COMPOSE");
    if (!forceEnv.isEmpty()) {
        if (qstrcmp(forceEnv, "O2") == 0 || qstrcmp(forceEnv, "O2ES") == 0) {
            qCDebug(KWIN_CORE) << "OpenGL 2 compositing enforced by environment variable";
        } else {
            // OpenGL 2 disabled by environment variable
            return false;
        }
    } else {
        if (backend->openglContext()->glPlatform()->recommendedCompositor() < OpenGLCompositing) {
            qCDebug(KWIN_CORE) << "Driver does not recommend OpenGL compositing";
            return false;
        }
    }

    // We only support the OpenGL 2+ shader API, not GL_ARB_shader_objects
    if (!backend->openglContext()->hasVersion(Version(2, 0))) {
        qCDebug(KWIN_CORE) << "OpenGL 2.0 is not supported";
        return false;
    }
    m_backend = std::move(backend);
    qCDebug(KWIN_CORE) << "OpenGL compositing has been successfully initialized";
    return true;
}

void Compositor::createRenderer()
{
    // If compositing has been restarted, try to use the last used compositing type.
    const QList<CompositingType> availableCompositors = kwinApp()->outputBackend()->supportedCompositors();
    QList<CompositingType> candidateCompositors;

    if (m_selectedCompositor != NoCompositing) {
        candidateCompositors.append(m_selectedCompositor);
    } else {
        candidateCompositors = availableCompositors;

        const auto userConfigIt = std::find(candidateCompositors.begin(), candidateCompositors.end(), options->compositingMode());
        if (userConfigIt != candidateCompositors.end()) {
            candidateCompositors.erase(userConfigIt);
            candidateCompositors.prepend(options->compositingMode());
        } else {
            qCWarning(KWIN_CORE) << "Configured compositor not supported by Platform. Falling back to defaults";
        }
    }

    for (auto type : std::as_const(candidateCompositors)) {
        bool stop = false;
        switch (type) {
        case OpenGLCompositing:
            qCDebug(KWIN_CORE) << "Attempting to load the OpenGL scene";
            stop = attemptOpenGLCompositing();
            break;
        case QPainterCompositing:
            stop = true;
            break;
        case NoCompositing:
            qCDebug(KWIN_CORE) << "Starting without compositing...";
            stop = true;
            break;
        }

        if (stop) {
            break;
        } else if (qEnvironmentVariableIsSet("KWIN_COMPOSE")) {
            qCCritical(KWIN_CORE) << "Could not fulfill the requested compositing mode in KWIN_COMPOSE:" << type << ". Exiting.";
            qApp->quit();
        }
    }
}

void Compositor::start()
{
    if (kwinApp()->isTerminating()) {
        return;
    }
    if (m_state != State::Off) {
        return;
    }

    Q_EMIT aboutToToggleCompositing();
    m_state = State::Starting;

    if (!m_backend) {
        createRenderer();
    }

    if (!m_backend) {
        m_state = State::Off;

        qCCritical(KWIN_CORE) << "The used windowing system requires compositing";
        qCCritical(KWIN_CORE) << "We are going to quit KWin now as it is broken";
        qApp->quit();
        return;
    }

    if (m_selectedCompositor == NoCompositing) {
        m_selectedCompositor = m_backend->compositingType();

        switch (m_selectedCompositor) {
        case NoCompositing:
            break;
        case OpenGLCompositing:
            QQuickWindow::setGraphicsApi(QSGRendererInterface::OpenGL);
            break;
        case QPainterCompositing:
            QQuickWindow::setGraphicsApi(QSGRendererInterface::Software);
            break;
        }
    }

    const auto &devices = GpuManager::self()->renderDevices();
    for (const auto &device : devices) {
        kwinApp()->scene()->attachRenderer(device.get(), std::make_unique<ItemRendererOpenGL>(device.get()));
        connect(device.get(), &RenderDevice::resetDetected, this, &Compositor::gpuResetDetected);
    }

    handleOutputsChanged();
    connect(workspace(), &Workspace::outputsChanged, this, &Compositor::handleOutputsChanged);
    connect(kwinApp()->outputBackend(), &OutputBackend::outputRemoved, this, &Compositor::removeOutput);

    m_state = State::On;

    // Sets also the 'effects' pointer.
    new EffectsHandler(this, kwinApp()->scene());

    Q_EMIT compositingToggled(true);
}

void Compositor::stop()
{
    if (m_state == State::Off || m_state == State::Stopping) {
        return;
    }
    m_state = State::Stopping;
    Q_EMIT aboutToToggleCompositing();
    Q_EMIT aboutToStop();

    // Some effects might need access to effect windows when they are about to
    // be destroyed, for example to unreference deleted windows, so we have to
    // make sure that effect windows outlive effects.
    delete effects;
    effects = nullptr;

    disconnect(workspace(), &Workspace::outputsChanged, this, &Compositor::handleOutputsChanged);
    disconnect(kwinApp()->outputBackend(), &OutputBackend::outputRemoved, this, &Compositor::removeOutput);

    if (m_backend->compositingType() == OpenGLCompositing) {
        // some layers need a context current for destruction
        (void)static_cast<EglBackend *>(m_backend.get())->openglContext()->makeCurrent();
    }

    const auto loops = m_primaryViews | std::views::transform([](const auto &pair) {
        return pair.first;
    }) | std::ranges::to<QList>();
    for (RenderLoop *loop : loops) {
        removeOutput(findOutput(loop));
    }

    const auto &devices = GpuManager::self()->renderDevices();
    for (const auto &device : devices) {
        kwinApp()->scene()->detachRenderer(device.get());
        disconnect(device.get(), &RenderDevice::resetDetected, this, &Compositor::gpuResetDetected);
    }

    m_backend.reset();

    m_state = State::Off;
    Q_EMIT compositingToggled(false);
}

void Compositor::gpuResetDetected()
{
    m_resetTimer->start();
}

static bool isTearingRequested(const Item *item)
{
    if (item->presentationHint() == PresentationModeHint::Async) {
        return true;
    }

    const auto childItems = item->childItems();
    return std::ranges::any_of(childItems, [](const Item *childItem) {
        return isTearingRequested(childItem);
    });
}

static Rect mapGlobalLogicalToOutputDeviceCoordinates(const RectF &logicalGeometry, LogicalOutput *logicalOutput, BackendOutput *backendOutput)
{
    const Rect localDevice = logicalGeometry.scaled(backendOutput->scale()).rounded();
    const QPoint scaledOutputPos = (logicalOutput->geometryF().topLeft() * backendOutput->scale()).toPoint();
    return backendOutput->transform().map(localDevice.translated(backendOutput->deviceOffset() - scaledOutputPos), backendOutput->pixelSize());
}

static Rect mapItemToOutputDeviceCoordinates(Item *item, RenderView *view, LogicalOutput *logicalOutput, BackendOutput *backendOutput)
{
    const Rect scaledItemRect = item->mapToView(item->rect(), view).scaled(view->scale()).rounded();
    const QPoint scaledOutputPos = (logicalOutput->geometryF().topLeft() * view->scale()).toPoint();
    return backendOutput->transform().map(scaledItemRect.translated(backendOutput->deviceOffset() - scaledOutputPos), backendOutput->pixelSize());
}

static DirectScanoutTelemetryReason directScanoutTelemetryReason(DirectScanoutCheckResult result)
{
    switch (result) {
    case DirectScanoutCheckResult::Passed:
        return DirectScanoutTelemetryReason::Accepted;
    case DirectScanoutCheckResult::Disabled:
        return DirectScanoutTelemetryReason::ScanoutDisabled;
    case DirectScanoutCheckResult::NonPrimaryPlaneDisabled:
        return DirectScanoutTelemetryReason::NonPrimaryPlaneDisabled;
    case DirectScanoutCheckResult::ModesetPending:
        return DirectScanoutTelemetryReason::ModesetPending;
    case DirectScanoutCheckResult::ShadowBufferRequired:
        return DirectScanoutTelemetryReason::ShadowBufferRequired;
    case DirectScanoutCheckResult::ColorPipelineUnsupported:
        return DirectScanoutTelemetryReason::ColorPipelineUnsupported;
    case DirectScanoutCheckResult::FractionalSourceRect:
        return DirectScanoutTelemetryReason::FractionalSourceRect;
    case DirectScanoutCheckResult::TransformUnsupported:
        return DirectScanoutTelemetryReason::TransformUnsupported;
    case DirectScanoutCheckResult::BackendRejected:
        return DirectScanoutTelemetryReason::EarlyChecksFailed;
    }
    Q_UNREACHABLE();
}

bool Compositor::prepareDirectScanout(RenderView *view, LogicalOutput *logicalOutput, BackendOutput *backendOutput, const std::shared_ptr<OutputFrame> &frame, SurfaceItem *activeFullscreenItem)
{
    if (!view->isVisible()) {
        if (s_latencyCaptureEnabled) {
            frame->recordDirectScanout(DirectScanoutTelemetryReason::ViewHidden);
        }
        return false;
    }
    if (!view->layer()->scanoutDevice()) {
        if (s_latencyCaptureEnabled) {
            frame->recordDirectScanout(DirectScanoutTelemetryReason::NoScanoutDevice);
        }
        return false;
    }
    const auto layer = view->layer();
    const auto candidate = view->scanoutCandidate();
    if (!candidate && LatencyExperiment::directScanoutFirst() && layer->scanoutCandidate() && layer->scanoutCandidate() == activeFullscreenItem) {
        // Keep the active fullscreen surface's dmabuf scanout tranche sticky across
        // transient empty-candidate frames to avoid client swapchain churn.
    } else {
        layer->setScanoutCandidate(candidate);
    }
    if (!candidate) {
        if (s_latencyCaptureEnabled) {
            frame->recordDirectScanout(DirectScanoutTelemetryReason::NoCandidate);
        }
        return false;
    }
    const auto buffer = candidate->buffer();
    if (!buffer) {
        if (s_latencyCaptureEnabled) {
            frame->recordDirectScanout(DirectScanoutTelemetryReason::NoBuffer);
        }
        return false;
    }
    const auto attrs = buffer->dmabufAttributes();
    if (!attrs) {
        if (s_latencyCaptureEnabled) {
            frame->recordDirectScanout(DirectScanoutTelemetryReason::NoDmaBufAttributes);
        }
        return false;
    }
    const auto compatibleDevice = GpuManager::self()->compatibleRenderDevice(layer->scanoutDevice());
    if (attrs->device != layer->scanoutDevice()->deviceId() && (!compatibleDevice || attrs->device != compatibleDevice->deviceId())) {
        // Disallow direct scanout between GPUs, as
        // - there are some significant driver bugs with direct scanout from other GPUs,
        //   like https://gitlab.freedesktop.org/drm/amd/-/issues/2075
        // - with implicit modifiers, direct scanout on secondary GPUs
        //   is also very unlikely to yield the correct results.
        // - requesting clients to re-allocate from an incompatible device can trigger
        //   driver bugs as well (like rendering freezing on Nvidia, when asked to
        //   re-allocate for an integrated GPU)
        if (s_latencyCaptureEnabled) {
            frame->recordDirectScanout(DirectScanoutTelemetryReason::CrossDeviceBuffer);
        }
        return false;
    }

    const auto info = FormatInfo::get(attrs->format);
    const auto bufferType = info && info->floatingPoint ? ColorPipeline::InputType::FloatingPoint : ColorPipeline::InputType::FixedPoint;

    const auto &fromColor = candidate->colorDescription();
    const auto &toColor = backendOutput->layerBlendingColor();
    const auto intent = candidate->renderingIntent();
    const QMatrix4x4 postMatrix = backendOutput->directScanoutPlaneMatrix();
    auto &colorCache = m_layerColorCache[layer];
    if (colorCache.from != fromColor
        || colorCache.to != toColor
        || colorCache.intent != intent
        || colorCache.inputType != bufferType
        || colorCache.postMatrix != postMatrix) {
        ColorPipeline pipeline = ColorPipeline::create(fromColor, toColor, intent, bufferType);
        if (!isFuzzyIdentity(postMatrix)) {
            std::optional<ValueRange> unitClamp;
            if (!pipeline.ops.empty()) {
                if (const auto clamp = std::get_if<ColorClamp>(&pipeline.ops.back().operation);
                    clamp && std::abs(clamp->m_minValue) <= 0.001 && std::abs(clamp->m_maxValue - 1.0) <= 0.001) {
                    unitClamp = ValueRange{clamp->m_minValue, clamp->m_maxValue};
                    pipeline.ops.pop_back();
                }
            }
            pipeline.addMatrix(postMatrix, pipeline.currentOutputRange(), ColorspaceType::LinearRGB);
            if (unitClamp) {
                pipeline.addClamp(*unitClamp);
            }
        }
        colorCache.from = fromColor;
        colorCache.to = toColor;
        colorCache.intent = intent;
        colorCache.inputType = bufferType;
        colorCache.postMatrix = postMatrix;
        colorCache.pipeline = std::move(pipeline);
        colorCache.appliedPipelineId = 0;
    }

    layer->setTargetRect(mapItemToOutputDeviceCoordinates(candidate, view, logicalOutput, backendOutput));
    layer->setEnabled(true);
    layer->setSourceRect(candidate->bufferSourceBox());
    layer->setBufferTransform(candidate->bufferTransform());
    layer->setOffloadTransform(candidate->bufferTransform().combine(backendOutput->transform().inverted()));
    if (colorCache.appliedPipelineId == 0
        || layer->colorPipelineId() != colorCache.appliedPipelineId
        || layer->colorDescription() != fromColor
        || layer->renderIntent() != intent) {
        layer->setColor(fromColor, intent, colorCache.pipeline);
        colorCache.appliedPipelineId = layer->colorPipelineId();
    }
    const auto scanoutCheck = layer->earlyScanoutCheckResult();
    if (scanoutCheck != DirectScanoutCheckResult::Passed) {
        if (s_latencyCaptureEnabled) {
            frame->recordDirectScanout(directScanoutTelemetryReason(scanoutCheck));
        }
        return false;
    }
    const bool tearing = frame->presentationMode() == PresentationMode::Async || frame->presentationMode() == PresentationMode::AdaptiveAsync;
    if (!layer->supportsDrmFormat(attrs->format, attrs->modifier, tearing)) {
        if (s_latencyCaptureEnabled) {
            frame->recordDirectScanout(DirectScanoutTelemetryReason::FormatUnsupported);
        }
        const auto formats = tearing ? layer->supportedAsyncDrmFormats() : layer->supportedDrmFormats();
        candidate->setScanoutHint(layer->scanoutDevice(), formats);
        return false;
    }
    if (!layer->importScanoutBufferShared(candidate->buffer(), candidate->sharedSyncFd(), candidate->isSyncFdSignaled(), frame)) {
        if (s_latencyCaptureEnabled) {
            frame->recordDirectScanout(DirectScanoutTelemetryReason::BufferImportFailed);
        }
        const auto formats = tearing ? layer->supportedAsyncDrmFormats() : layer->supportedDrmFormats();
        candidate->setScanoutHint(layer->scanoutDevice(), formats);
        return false;
    }
    if (s_latencyCaptureEnabled) {
        frame->recordDirectScanout(DirectScanoutTelemetryReason::Accepted);
    }
    return true;
}

static bool prepareRendering(RenderView *view, LogicalOutput *logicalOutput, BackendOutput *backendOutput, uint32_t requiredAlphaBits)
{
    if (!view->isVisible()) {
        return false;
    }
    auto nativeRect = mapGlobalLogicalToOutputDeviceCoordinates(view->viewport(), logicalOutput, backendOutput);
    // we need to render black bars for mirroring,
    // so add the relevant area to the source and target rect
    const QSize renderOffset = backendOutput->transform().map(QSize(view->renderOffset().x(), view->renderOffset().y()));
    nativeRect.adjust(-renderOffset.width(), -renderOffset.height(), renderOffset.width(), renderOffset.height());
    if ((nativeRect & Rect(QPoint(), backendOutput->modeSize())).isEmpty()) {
        return false;
    }

    const auto layer = view->layer();
    const double reference = backendOutput->colorDescription()->referenceLuminance();
    const double maxOutputLuminance = backendOutput->colorDescription()->maxHdrLuminance().value_or(reference);
    const double usedMaxLuminance = std::min(view->desiredHdrHeadroom() * reference, maxOutputLuminance);
    layer->setSourceRect(Rect(QPoint(0, 0), nativeRect.size()));
    layer->setTargetRect(nativeRect);
    layer->setHotspot(backendOutput->transform().map(view->hotspot() * view->scale(), nativeRect.size()));
    layer->setEnabled(true);
    layer->setOffloadTransform(OutputTransform::Normal);
    layer->setBufferTransform(backendOutput->transform());
    layer->setColor(backendOutput->layerBlendingColor()->withHdrMetadata(reference, usedMaxLuminance), RenderingIntent::AbsoluteColorimetricNoAdaptation, ColorPipeline{});
    layer->setRequiredAlphaBits(requiredAlphaBits);
    return layer->preparePresentationTest();
}

static bool renderLayer(RenderView *view, LogicalOutput *logicalOutput, BackendOutput *backendOutput, const std::shared_ptr<OutputFrame> &frame, const Region &surfaceDamage)
{
    auto beginInfo = view->layer()->beginFrame(frame.get());
    if (!beginInfo) {
        return false;
    }
    auto &[renderTarget, repaint] = beginInfo.value();
    const Region bufferDamage = surfaceDamage.united(repaint).intersected(renderTarget.transformedRect());
    view->paint(renderTarget, view->renderOffset(), bufferDamage);
    return view->layer()->endFrame(bufferDamage, surfaceDamage, frame.get());
}

static OutputLayer *findLayer(std::span<OutputLayer *const> layers, OutputLayerType type)
{
    const auto it = std::ranges::find_if(layers, [type](OutputLayer *layer) {
        return layer->type() == type;
    });
    return it == layers.end() ? nullptr : *it;
}

/**
 * items and layers need to be sorted top to bottom
 */
static std::optional<std::unordered_map<OutputLayer *, Item *>> assignLayers(RenderView *sceneView, std::span<Item *const> items, std::span<OutputLayer *const> layers)
{
    if (layers.empty() || items.empty()) {
        return std::nullopt;
    }
    auto layerIt = layers.begin();
    int zpos = (*layerIt)->maxZpos();
    std::unordered_map<OutputLayer *, Item *> ret;
    for (auto itemIt = items.begin(); itemIt != items.end();) {
        Item *item = *itemIt;
        if (layerIt == layers.end()) {
            return std::nullopt;
        }
        OutputLayer *layer = *layerIt;
        const int nextZpos = std::min(zpos, layer->maxZpos());
        if (layer->minZpos() > nextZpos) {
            layerIt++;
            continue;
        }
        if (layer->type() == OutputLayerType::CursorOnly && qobject_cast<CursorItem *>(item) == nullptr) {
            layerIt++;
            continue;
        }
        const auto recommendedSizes = layer->recommendedSizes();
        if (!recommendedSizes.isEmpty()) {
            // it's likely that sizes other than the recommended ones won't work
            const bool compositingAllowed = qobject_cast<CursorItem *>(item) != nullptr;
            const RectF sceneRect = item->mapToView(compositingAllowed ?  item->boundingRect() : item->rect(), sceneView);
            const Rect deviceRect = sceneRect.translated(-sceneView->viewport().topLeft()).scaled(sceneView->scale()).rounded();
            const bool hasFittingSize = std::ranges::any_of(recommendedSizes, [compositingAllowed, deviceRect](const QSize &size) {
                if (compositingAllowed) {
                    return deviceRect.size().width() <= size.width()
                        && deviceRect.size().height() <= size.height();
                } else {
                    return deviceRect.size() == size;
                }
            });
            if (!hasFittingSize) {
                layerIt++;
                continue;
            }
        }
        layer->setZpos(nextZpos);
        ret[layer] = item;
        itemIt++;
        layerIt++;
        zpos = nextZpos - 1;
    }
    const bool primaryUsed = std::ranges::any_of(ret, [](const auto &pair) {
        return pair.first->type() == OutputLayerType::Primary;
    });
    if (primaryUsed) {
        return ret;
    }
    // the primary plane *must* be used, so swap a different layer out for it
    const auto primary = findLayer(layers, OutputLayerType::Primary);
    Q_ASSERT(primary);
    auto sortedLayers = ret | std::views::keys | std::ranges::to<QList>();
    std::ranges::sort(sortedLayers, [](OutputLayer *left, OutputLayer *right) {
        return left->zpos() < right->zpos();
    });
    for (ssize_t i = 0; i < sortedLayers.size(); i++) {
        // the primary layer has to fit in between the previous
        // and the next layer
        if (i > 0) {
            OutputLayer *previous = sortedLayers[i - 1];
            if (primary->maxZpos() < previous->zpos()) {
                continue;
            }
        }
        if (i < sortedLayers.size() - 1) {
            OutputLayer *next = sortedLayers[i + 1];
            if (primary->minZpos() > next->zpos()) {
                continue;
            }
        }
        primary->setZpos(std::clamp(sortedLayers[i]->zpos(), primary->minZpos(), primary->maxZpos()));
        Item *item = ret[sortedLayers[i]];
        ret.erase(sortedLayers[i]);
        ret[primary] = item;
        return ret;
    }
    return std::nullopt;
}

std::pair<QList<Compositor::LayerData>, std::expected<void, OutputError>> Compositor::setupLayers(SceneView *sceneView,
                                                                                                  LogicalOutput *logicalOutput,
                                                                                                  BackendOutput *backendOutput,
                                                                                                  const QList<OutputLayer *> &outputLayers,
                                                                                                  const std::unordered_map<OutputLayer *, Item *> &assignments,
                                                                                                  const std::shared_ptr<OutputFrame> &frame,
                                                                                                  QList<OutputLayer *> &toUpdate,
                                                                                                  SurfaceItem *activeFullscreenItem)
{
    QList<OutputLayer *> unusedOutputLayers = outputLayers;
    QList<LayerData> layers;
    auto &overlayViews = m_overlayViews[backendOutput->renderLoop()];
    auto &timers = m_overlayTimers[backendOutput->renderLoop()];

    auto sortedLayers = assignments | std::views::keys | std::ranges::to<QList>();
    std::ranges::sort(sortedLayers, [](OutputLayer *left, OutputLayer *right) {
        return left->zpos() < right->zpos();
    });

    // every item below the scene needs to be treated as an underlay
    bool underlay = std::ranges::any_of(assignments | std::views::values, [](Item *item) {
        return item == kwinApp()->scene()->containerItem();
    });
    for (auto it = sortedLayers.begin(); it != sortedLayers.end(); it++) {
        OutputLayer *layer = *it;
        Item *item = assignments.at(layer);
        const bool isCursor = qobject_cast<CursorItem *>(item) != nullptr;
        const bool isScene = item == kwinApp()->scene()->containerItem();
        if (isScene) {
            sceneView->setLayer(layer);
            underlay = false;
            layers.push_back(LayerData{
                .view = sceneView,
                .directScanout = false,
                .directScanoutOnly = false,
                .highPriority = true,
                .surfaceDamage = Region(),
                .requiredAlphaBits = 0,
            });
            if (it != sortedLayers.begin()) {
                // require more alpha bits for the scene if there is an underlay,
                // otherwise shadows from windows on top of the underlay will look terrible
                // TODO also make sure we still use more than 8 color bits when possible?
                layers.back().requiredAlphaBits = 8;
            }
            overlayViews.erase(layer);
            timers.erase(layer);
            unusedOutputLayers.removeOne(layer);
            continue;
        }
        auto &view = overlayViews[layer];
        if (!view || view->item() != item) {
            if (isCursor) {
                // special handling for the cursor
                view = std::make_unique<ItemTreeView>(sceneView, item, logicalOutput, backendOutput, layer);
                const auto &timer = timers[layer] = std::make_unique<QTimer>();
                timer->setSingleShot(true);
                timer->setInterval(0);

                connect(layer, &OutputLayer::repaintScheduled, timer.get(), qOverload<>(&QTimer::start));
                connect(timer.get(), &QTimer::timeout, view.get(), [logicalOutput, backendOutput, cursorView = view.get()]() {
                    // this just deals with moving the plane asynchronously, for improved latency.
                    // enabling and disabling the cursor image still happen in composite()
                    const auto outputLayer = cursorView->layer();
                    if (!outputLayer->isEnabled()
                        || !outputLayer->deviceRepaints().isEmpty()
                        || !cursorView->isVisible()) {
                        // composite() handles this
                        return;
                    }
                    std::optional<std::chrono::nanoseconds> maxVrrCursorDelay;
                    if (const auto foregroundCadence = backendOutput->renderLoop()->activeWindowFrameTimeEstimation()) {
                        const auto effectiveMinRate = backendOutput->minVrrRefreshRateHz().transform([](uint32_t value) {
                            // this is intentionally using a tiny bit higher refresh rate than the minimum
                            // so that slight differences in timing don't drop us below the minimum
                            return value + 2;
                        }).value_or(30);
                        const auto panelMaxDelay = std::chrono::nanoseconds(1'000'000'000) / std::max(effectiveMinRate, 30u);
                        if (LatencyExperiment::vrrRepaintCoalescing()) {
                            const auto refreshDuration = std::chrono::nanoseconds(1'000'000'000'000ull / std::max(backendOutput->refreshRate(), 1u));
                            maxVrrCursorDelay = std::min(panelMaxDelay, std::max(*foregroundCadence, refreshDuration));
                        } else {
                            maxVrrCursorDelay = panelMaxDelay;
                        }
                    }
                    outputLayer->setTargetRect(mapGlobalLogicalToOutputDeviceCoordinates(cursorView->viewport(), logicalOutput, backendOutput));
                    outputLayer->setEnabled(true);
                    if (cursorView->needsRepaint()) {
                        if (!prepareRendering(cursorView, logicalOutput, backendOutput, 8)) {
                            return;
                        }
                        if (!renderLayer(cursorView, logicalOutput, backendOutput, nullptr, cursorView->collectDamage())) {
                            return;
                        }
                    }
                    if (backendOutput->presentAsync(outputLayer, maxVrrCursorDelay)) {
                        // prevent composite() from also pushing an update with the cursor layer
                        // to avoid adding cursor updates that are synchronized with primary layer updates
                        outputLayer->resetRepaints();
                    }
                });
            } else {
                view = std::make_unique<ItemView>(sceneView, item, logicalOutput, backendOutput, layer);
                timers.erase(layer);
            }
        } else {
            const auto it = timers.find(layer);
            if (it != timers.end()) {
                it->second->stop();
            }
        }
        layers.push_back(LayerData{
            .view = view.get(),
            .directScanout = !isCursor,
            .directScanoutOnly = !isCursor,
            .highPriority = isCursor,
            .surfaceDamage = Region(),
            .requiredAlphaBits = isCursor ? 8u : 0u,
        });
        view->setUnderlay(underlay);
        unusedOutputLayers.removeOne(layer);
    }

    // disable entirely unused output layers
    const bool directScanoutFirst = LatencyExperiment::directScanoutFirst();
    for (OutputLayer *layer : unusedOutputLayers) {
        overlayViews.erase(layer);
        timers.erase(layer);
        m_layerColorCache.erase(layer);
        const bool wasEnabled = layer->isEnabled();
        layer->setEnabled(false);
        if (!directScanoutFirst || wasEnabled || layer->needsDisableCommit()) {
            if (!toUpdate.contains(layer)) {
                toUpdate.push_back(layer);
            }
        }
    }

    // Move the trailing encode of directly scanned out layers' color pipelines to the
    // output's post-blending stage via a linear intermediate colorspace. Under
    // DirectScanoutFirst this also covers underlay + composited-overlay and
    // composited-desktop + overlay configurations (composited layers use FP16 linear).
    // note that layerBlendingColor may already be an intermediate from the last frame's offload
    const auto baseBlend = backendOutput->blendingColor();
    const bool allowMultiLayerOffload = LatencyExperiment::linearCursorOffload();
    const bool sceneComposited = std::ranges::any_of(layers, [sceneView](const LayerData &layer) {
        return layer.view == sceneView;
    });
    const bool hasDirectScanout = std::ranges::any_of(layers, [](const LayerData &layer) {
        return layer.directScanout;
    });
    const bool allDirectScanout = !sceneComposited && hasDirectScanout && std::ranges::all_of(layers, [](const LayerData &layer) {
        return layer.directScanout;
    });
    const bool offloadAllowed = (directScanoutFirst && hasDirectScanout)
        || (allowMultiLayerOffload ? !sceneComposited : (layers.size() == 1 && layers[0].directScanout));
    const bool scanoutNeedsEncode = offloadAllowed && (
        (backendOutput->supportsDirectScanoutPlaneMatrixOffload() && allDirectScanout && directScanoutFirst)
        || std::ranges::any_of(layers, [this, &baseBlend](const LayerData &layer) {
            if (!layer.directScanout) {
                return false;
            }
            OutputLayer *const outputLayer = layer.view->layer();
            SurfaceItem *const candidate = outputLayer->scanoutDevice() ? layer.view->scanoutCandidate() : nullptr;
            if (!candidate || candidate->colorDescription() == baseBlend) {
                return false;
            }
            auto bufferType = ColorPipeline::InputType::FixedPoint;
            if (const GraphicsBuffer *const buffer = candidate->buffer()) {
                if (const auto *attrs = buffer->dmabufAttributes()) {
                    const auto info = FormatInfo::get(attrs->format);
                    if (info && info->floatingPoint) {
                        bufferType = ColorPipeline::InputType::FloatingPoint;
                    }
                }
            }
            auto &cache = m_layerColorCache[outputLayer];
            if (cache.encodeFrom != candidate->colorDescription()
                || cache.encodeTo != baseBlend
                || cache.encodeIntent != candidate->renderingIntent()
                || cache.encodeInputType != bufferType) {
                cache.encodeFrom = candidate->colorDescription();
                cache.encodeTo = baseBlend;
                cache.encodeIntent = candidate->renderingIntent();
                cache.encodeInputType = bufferType;
                cache.needsEncode = !ColorPipeline::create(cache.encodeFrom, cache.encodeTo, cache.encodeIntent, cache.encodeInputType).isIdentity();
            }
            return cache.needsEncode;
        }));
    bool postBlendOffloaded = false;
    if (scanoutNeedsEncode) {
        auto &postCache = m_postBlendCache[backendOutput->renderLoop()];
        if (postCache.baseBlend != baseBlend) {
            postCache.baseBlend = baseBlend;
            postCache.linearBlend = baseBlend->withTransferFunction(TransferFunction(TransferFunction::linear, 0, baseBlend->transferFunction().maxLuminance));
            // the output merges this before its own post blending color management, so that the
            // shared blend space encode cancels and the panel OETF ends up after blending
            postCache.postBlend = ColorPipeline::create(postCache.linearBlend, baseBlend, RenderingIntent::AbsoluteColorimetricNoAdaptation, ColorPipeline::InputType::FixedPoint);
        }
        postBlendOffloaded = backendOutput->setPostBlendPipeline(postCache.postBlend, postCache.linearBlend, allDirectScanout);
    }
    if (!postBlendOffloaded) {
        backendOutput->resetPostBlendPipeline();
    }

    // import buffers and prepare rendering
    for (auto &layer : layers) {
        if (layer.directScanout) {
            const auto start = s_latencyCaptureEnabled ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
            const bool success = prepareDirectScanout(layer.view, logicalOutput, backendOutput, frame, activeFullscreenItem);
            if (s_latencyCaptureEnabled) {
                frame->recordDirectScanoutPreparation(std::chrono::steady_clock::now() - start);
            }
            if (!success) {
                return std::make_pair(layers, std::unexpected(OutputError{
                                                  .code = OutputErrorCode::Other,
                                                  .message = QStringLiteral("preparing direct scanout failed"),
                                              }));
            }
        }
    }
    for (auto &layer : layers) {
        if (!layer.directScanout && !prepareRendering(layer.view, logicalOutput, backendOutput, layer.requiredAlphaBits)) {
            return std::make_pair(layers, std::unexpected(OutputError{
                                              .code = OutputErrorCode::Other,
                                              .message = QStringLiteral("preparing rendering failed"),
                                          }));
        }
    }
    return std::make_pair(layers, testPresentation(backendOutput, frame));
}

void Compositor::composite(RenderLoop *renderLoop)
{
    const auto compositeStart = s_latencyCaptureEnabled ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
    WorkspaceScene *scene = kwinApp()->scene();
    BackendOutput *output = findOutput(renderLoop);
    LogicalOutput *logicalOutput = workspace()->findOutput(output);
    const auto primaryView = m_primaryViews[renderLoop].get();
    fTraceDuration("Paint (", output->name(), ")");

    // This must come first.
    renderLoop->prepareNewFrame();
    primaryView->setNextPresentationTimestamp(renderLoop->nextPresentationTimestamp(), output->refreshRate(), renderLoop->repaintDriver());

    if (m_renderLoopDrivenAnimationDriver->isRunning()) {
        m_renderLoopDrivenAnimationDriver->advanceToNextFrame(renderLoop->nextPresentationTimestamp());
    }

    auto totalTimeQuery = std::make_unique<CpuRenderTimeQuery>();
    auto frame = std::make_shared<OutputFrame>(renderLoop, std::chrono::nanoseconds(1'000'000'000'000 / output->refreshRate()));
    if (s_latencyCaptureEnabled) {
        frame->recordCompositeStart(compositeStart);
    }
    std::optional<double> desiredArtificalHdrHeadroom;

    // brightness animations should be skipped when
    // - the output is new, and we didn't have the output configuration applied yet
    // - there's not enough steps to do a smooth animation
    // - the brightness device is external, most of them do an animation on their own
    if (!output->currentBrightness().has_value()
        || *output->currentBrightness() == output->brightnessSetting()
        || (!output->highDynamicRange() && output->brightnessDevice() && !output->isInternal())
        || (!output->highDynamicRange() && output->brightnessDevice() && output->brightnessDevice()->brightnessSteps() < 5)) {
        frame->setBrightness(output->brightnessSetting());
    } else {
        // animate much slower for automatic brightness
        double changePerSecond = 3;
        if (output->lastBrightnessAdjustmentReason() == BackendOutput::BrightnessReason::AutomaticBrightness) {
            if (output->brightnessSetting() < output->currentBrightness()) {
                // brightness should be reduced slowly, or it'll be annoying
                changePerSecond = 0.1;
            } else {
                // but increased more quickly, so that you can still read your screen
                changePerSecond = 0.5;
            }
        }
        const double maxChangePerFrame = changePerSecond * 1'000.0 / renderLoop->refreshRate();
        // brightness perception is non-linear, gamma 2.2 encoding *roughly* represents that
        const double current = std::pow(*output->currentBrightness(), 1.0 / 2.2);
        frame->setBrightness(std::pow(std::clamp(std::pow(output->brightnessSetting(), 1.0 / 2.2), current - maxChangePerFrame, current + maxChangePerFrame), 2.2));
    }
    // always animate the dimming factor
    const double maxDimChange = 0.5 * 1'000.0 / renderLoop->refreshRate();
    // undim more quickly to not get into the way of using the system again after it's been idle.
    const double maxUndimChange = 6 * maxDimChange;
    frame->setDimmingFactor(std::clamp(output->dimming(), output->currentDimming() - maxDimChange, output->currentDimming() + maxUndimChange));

    Window *const activeWindow = workspace()->activeWindow();
    SurfaceItem *const activeFullscreenItem = activeWindow && activeWindow->isFullScreen() && activeWindow->frameGeometry().intersects(primaryView->viewport()) ? activeWindow->surfaceItem() : nullptr;
    frame->setContentType(activeWindow && activeFullscreenItem ? activeFullscreenItem->contentType() : ContentType::None);

    const bool wantsAdaptiveSync = activeWindow && activeWindow->frameGeometry().intersects(primaryView->viewport()) && activeWindow->wantsAdaptiveSync();
    const bool vrr = (output->capabilities() & BackendOutput::Capability::Vrr) && (output->vrrPolicy() == VrrPolicy::Always || (output->vrrPolicy() == VrrPolicy::Automatic && wantsAdaptiveSync));
    const bool tearing = (output->capabilities() & BackendOutput::Capability::Tearing) && options->allowTearing() && activeFullscreenItem && activeWindow->wantsTearing(isTearingRequested(activeFullscreenItem));
    if (vrr) {
        frame->setPresentationMode(tearing ? PresentationMode::AdaptiveAsync : PresentationMode::AdaptiveSync);
    } else {
        frame->setPresentationMode(tearing ? PresentationMode::Async : PresentationMode::VSync);
    }

    if (s_latencyCaptureEnabled) {
        const auto start = std::chrono::steady_clock::now();
        primaryView->prePaint(frame.get());
        frame->recordPrePaint(std::chrono::steady_clock::now() - start);
    } else {
        primaryView->prePaint(frame.get());
    }

    // slowly adjust the artificial HDR headroom for the next frame. Note that
    // - this has to happen (right) after prePaint, so that the scene's stacking order is valid
    // - this is only done for internal displays, because external displays usually apply slow animations to brightness changes
    if (!output->highDynamicRange() && output->brightnessDevice() && output->currentBrightness() && output->isInternal()) {
        const auto desiredHdrHeadroom = output->edrPolicy() == BackendOutput::EdrPolicy::Always ? primaryView->desiredHdrHeadroom() : 1.0;
        // the higher this is, the more likely the user is to notice the change in backlight brightness
        // at the same time, if it's too low, it takes ages until the user sees the HDR effect
        constexpr double changePerSecond = 0.5;
        desiredArtificalHdrHeadroom = std::clamp(desiredHdrHeadroom, 1.0, output->maxPossibleArtificialHdrHeadroom());
        const double changePerFrame = changePerSecond * double(frame->refreshDuration().count()) / 1'000'000'000;
        const double newHeadroom = std::clamp(*desiredArtificalHdrHeadroom, output->artificialHdrHeadroom() - changePerFrame, output->artificialHdrHeadroom() + changePerFrame);
        frame->setArtificialHdrHeadroom(newHeadroom);
    } else {
        frame->setArtificialHdrHeadroom(1);
    }

    const auto layerSetupStart = s_latencyCaptureEnabled ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
    QList<OutputLayer *> unusedOutputLayers = m_backend->compatibleOutputLayers(output);

    const bool overlaysAllowed = m_allowOverlaysEnv.value_or(output->recommendsOverlayUse());
    QList<OutputLayer *> allowedOutputLayers = unusedOutputLayers | std::views::filter([this, renderLoop, overlaysAllowed](OutputLayer *layer) {
        return (!m_brokenCursors.contains(renderLoop) || layer->type() != OutputLayerType::CursorOnly)
            && (overlaysAllowed || layer->type() != OutputLayerType::GenericLayer);
    }) | std::ranges::to<QList>();

    if (LatencyExperiment::directScanoutFirst()) {
        const auto primaryOutputLayer = findLayer(allowedOutputLayers, OutputLayerType::Primary);
        DrmDevice *const scanoutDev = primaryOutputLayer ? primaryOutputLayer->scanoutDevice() : nullptr;
        auto &hint = m_proactiveScanoutHints[renderLoop];
        if (activeFullscreenItem && scanoutDev) {
            if (hint.item != activeFullscreenItem || hint.device != scanoutDev || hint.tearing != tearing) {
                if (hint.item && hint.item != activeFullscreenItem) {
                    hint.item->setScanoutHint(nullptr, {});
                }
                const auto formats = tearing ? primaryOutputLayer->supportedAsyncDrmFormats() : primaryOutputLayer->supportedDrmFormats();
                if (!formats.isEmpty()) {
                    activeFullscreenItem->setScanoutHint(scanoutDev, formats);
                    hint = ProactiveScanoutHint{
                        .item = activeFullscreenItem,
                        .device = scanoutDev,
                        .tearing = tearing,
                    };
                }
            }
        } else if (hint.item) {
            hint.item->setScanoutHint(nullptr, {});
            hint = {};
        }
    } else if (const auto it = m_proactiveScanoutHints.find(renderLoop); it != m_proactiveScanoutHints.end()) {
        if (it->second.item) {
            it->second.item->setScanoutHint(nullptr, {});
        }
        m_proactiveScanoutHints.erase(it);
    }

    std::ranges::sort(allowedOutputLayers, [](OutputLayer *left, OutputLayer *right) {
        return left->maxZpos() > right->maxZpos();
    });
    const QList<Item *> layerCandidates = scene->layerCandidates(allowedOutputLayers.size());
    auto idealLayerAssignments = assignLayers(primaryView, layerCandidates, allowedOutputLayers);

    const auto buildScenePlusCursor = [&]() {
        QList<Item *> ret;
        for (Item *item : layerCandidates) {
            if (qobject_cast<CursorItem *>(item) != nullptr) {
                ret.push_back(item);
            }
        }
        ret.push_back(scene->containerItem());
        return ret;
    };
    const auto buildSceneOnly = [&]() {
        return QList<Item *>{scene->containerItem()};
    };

    // fallback 1
    if (!idealLayerAssignments.has_value()) {
        idealLayerAssignments = assignLayers(primaryView, buildScenePlusCursor(), allowedOutputLayers);
    }

    // fallback 2
    if (!idealLayerAssignments.has_value()) {
        idealLayerAssignments = assignLayers(primaryView, buildSceneOnly(), allowedOutputLayers);
        // this must always work
        Q_ASSERT(idealLayerAssignments.has_value());
    }

    QList<OutputLayer *> toUpdate;
    toUpdate.reserve(allowedOutputLayers.size());
    auto [layers, result] = setupLayers(primaryView, logicalOutput, output, allowedOutputLayers,
                                        *idealLayerAssignments, frame, toUpdate, activeFullscreenItem);

    // test and downgrade the configuration until the test is successful
    if (!result) {
        if (s_latencyCaptureEnabled) {
            frame->recordPresentationFallback();
        }
        // first, fall back to composited primary + hardware cursor, if that's not already done
        const bool fallback1 = layers.size() <= 2 && std::ranges::all_of(layers, [](const LayerData &layer) {
            return layer.highPriority;
        });
        if (!fallback1) {
            idealLayerAssignments = assignLayers(primaryView, buildScenePlusCursor(), allowedOutputLayers);
            std::tie(layers, result) = setupLayers(primaryView, logicalOutput, output, allowedOutputLayers,
                                                   *idealLayerAssignments, frame, toUpdate, activeFullscreenItem);
        }

        // if this still doesn't work, fall back to primary only
        const bool fallback2 = layers.size() == 1 && layers.front().view == primaryView;
        if (!result && !fallback2) {
            if (s_latencyCaptureEnabled) {
                frame->recordPresentationFallback();
            }
            idealLayerAssignments = assignLayers(primaryView, buildSceneOnly(), allowedOutputLayers);
            std::tie(layers, result) = setupLayers(primaryView, logicalOutput, output, allowedOutputLayers,
                                                   *idealLayerAssignments, frame, toUpdate, activeFullscreenItem);
        }
    }
    if (s_latencyCaptureEnabled) {
        frame->recordLayerSetup(std::chrono::steady_clock::now() - layerSetupStart);
    }

    const auto renderLayers = [&]() -> std::expected<void, OutputError> {
        const auto start = s_latencyCaptureEnabled ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
        const auto recordDuration = qScopeGuard([&] {
            if (s_latencyCaptureEnabled) {
                frame->recordCpuRenderLayers(std::chrono::steady_clock::now() - start);
            }
        });
        for (auto &layer : layers) {
            // the post-blend offload changes the layer colorspace without the content changing;
            // repaint it in this frame without calling addDeviceRepaint() after newFramePrepared()
            const bool staleColor = !layer.directScanout && layer.view->layer()->hasStaleColor();
            if (!staleColor && !layer.view->layer()->needsRepaint()) {
                continue;
            }
            if (!toUpdate.contains(layer.view->layer())) {
                toUpdate.push_back(layer.view->layer());
            }
            layer.surfaceDamage |= layer.view->collectDamage();
            layer.surfaceDamage |= layer.view->layer()->deviceRepaints();
            if (staleColor) {
                layer.surfaceDamage = Region::infinite();
            }
            layer.view->layer()->resetRepaints();
            if (layer.view->layer()->isEnabled() && !layer.directScanout) {
                if (!renderLayer(layer.view, logicalOutput, output, frame, layer.surfaceDamage)) {
                    return std::unexpected(OutputError{
                        .code = OutputErrorCode::Other,
                        .message = QStringLiteral("Rendering a layer failed"),
                    });
                }
            }
        }
        return {};
    };
    const auto present = [&]() {
        return presentOutput(output, toUpdate, frame);
    };

    // now actually render the layers that need rendering
    if (result) {
        // before rendering, enable and disable all the views that need it,
        // which may add repaints to other layers
        for (auto &layer : layers) {
            layer.view->setExclusive(layer.view->layer()->isEnabled());
        }

        // Note that effects may schedule repaints while rendering
        renderLoop->newFramePrepared();
        result = renderLayers();
    } else {
        renderLoop->newFramePrepared();
    }

    // NOTE that this does not count the time spent in BackendOutput::present,
    // but the drm backend, where that's necessary, tracks that time itself
    totalTimeQuery->end();
    frame->addRenderTimeQuery(std::move(totalTimeQuery));
    result = result.and_then(present);
    if (!result) {
        // legacy modesetting can't do (useful) presentation tests
        // and even with atomic modesetting, drivers are buggy and atomic tests
        // sometimes have false positives
        if (s_latencyCaptureEnabled) {
            frame->recordPresentationFallback();
        }

        // same fallbacks as above:
        // first, fall back to composited primary + hardware cursor, if that's not already done
        const bool fallback1 = layers.size() <= 2 && std::ranges::all_of(layers, [](const LayerData &layer) {
            return layer.highPriority;
        });
        if (!fallback1) {
            idealLayerAssignments = assignLayers(primaryView, buildScenePlusCursor(), allowedOutputLayers);
            std::tie(layers, result) = setupLayers(primaryView, logicalOutput, output, allowedOutputLayers, *idealLayerAssignments, frame, toUpdate, activeFullscreenItem);
            result = result.and_then(renderLayers).and_then(present);
        }

        // if this still doesn't work, fall back to primary only
        const bool fallback2 = layers.size() == 1 && layers.front().view == primaryView;
        if (!result && !fallback2) {
            idealLayerAssignments = assignLayers(primaryView, buildSceneOnly(), allowedOutputLayers);
            std::tie(layers, result) = setupLayers(primaryView, logicalOutput, output, allowedOutputLayers, *idealLayerAssignments, frame, toUpdate, activeFullscreenItem);
            result = result.and_then(renderLayers).and_then(present);
            if (result && !fallback1) {
                // Disabling the cursor layer helped... so disable it permanently,
                // to prevent constantly attempting to render the hardware cursor again.
                // This should only ever happen with legacy modesetting, where
                // presentation can't be tested.
                // TODO move this to the drm backend?
                qCWarning(KWIN_CORE, "Disabling hardware cursor because of presentation failure");
                m_brokenCursors.insert(renderLoop);
            }
        }
    }

    if (s_latencyCaptureEnabled) {
        const auto start = std::chrono::steady_clock::now();
        scene->frame(primaryView, frame.get());
        primaryView->postPaint();
        if (LatencyExperiment::directScanoutFirst() && waylandServer() && waylandServer()->display()) {
            waylandServer()->display()->flush();
        }
        frame->recordPostPaint(std::chrono::steady_clock::now() - start);
    } else {
        scene->frame(primaryView, frame.get());
        primaryView->postPaint();
        if (LatencyExperiment::directScanoutFirst() && waylandServer() && waylandServer()->display()) {
            waylandServer()->display()->flush();
        }
    }

    // the layers have to stay valid until after postPaint, so this needs to happen after it
    if (!result) {
        qCWarning(KWIN_CORE, "Failed to find a working output layer configuration: %s", qPrintable(result.error().message));
        qCWarning(KWIN_CORE, "Enabled layers:");
        for (const auto &layer : layers) {
            if (!layer.view->layer()->isEnabled()) {
                continue;
            }
            qCWarning(KWIN_CORE) << "src" << layer.view->layer()->sourceRect() << "-> dst" << layer.view->layer()->targetRect();
        }
        output->repairPresentation();
    }

    const bool forceRepaintForBrightness = (frame->brightness() && std::abs(*frame->brightness() - output->brightnessSetting()) > 0.001)
        || (desiredArtificalHdrHeadroom && frame->artificialHdrHeadroom() && std::abs(*frame->artificialHdrHeadroom() - *desiredArtificalHdrHeadroom) > 0.001);
    const bool forceRepaintForDimming = frame->dimmingFactor() && std::abs(*frame->dimmingFactor() - output->currentDimming()) > 0.001;

    const bool forceRepaintForOffscreenAnimations = m_renderLoopDrivenAnimationDriver->isRunning();

    if (forceRepaintForBrightness || forceRepaintForOffscreenAnimations || forceRepaintForDimming) {
        // we're currently running an animation to change the brightness
        renderLoop->scheduleRepaint();
    }
}

void Compositor::handleOutputsChanged()
{
    for (auto &[loop, layer] : m_primaryViews) {
        disconnect(loop, &RenderLoop::frameRequested, this, &Compositor::handleFrameRequested);
    }
    for (auto &[loop, hint] : m_proactiveScanoutHints) {
        if (hint.item) {
            hint.item->setScanoutHint(nullptr, {});
        }
    }
    m_proactiveScanoutHints.clear();
    m_postBlendCache.clear();
    m_layerColorCache.clear();
    m_overlayTimers.clear();
    m_overlayViews.clear();
    m_primaryViews.clear();
    const auto outputs = kwinApp()->outputBackend()->outputs();
    for (BackendOutput *output : outputs) {
        if (LogicalOutput *logicalOutput = workspace()->findOutput(output)) {
            addOutput(logicalOutput, output);
        }
    }
}

void Compositor::addOutput(LogicalOutput *logicalOutput, BackendOutput *backendOutput)
{
    if (backendOutput->isPlaceholder()) {
        return;
    }
    assignOutputLayers(logicalOutput, backendOutput);
    connect(backendOutput->renderLoop(), &RenderLoop::frameRequested, this, &Compositor::handleFrameRequested);
}

void Compositor::removeOutput(BackendOutput *output)
{
    if (output->isPlaceholder()) {
        return;
    }
    disconnect(output->renderLoop(), &RenderLoop::frameRequested, this, &Compositor::handleFrameRequested);
    if (const auto it = m_proactiveScanoutHints.find(output->renderLoop()); it != m_proactiveScanoutHints.end()) {
        if (it->second.item) {
            it->second.item->setScanoutHint(nullptr, {});
        }
        m_proactiveScanoutHints.erase(it);
    }
    m_postBlendCache.erase(output->renderLoop());
    for (OutputLayer *layer : m_backend->compatibleOutputLayers(output)) {
        m_layerColorCache.erase(layer);
    }
    m_overlayTimers.erase(output->renderLoop());
    m_overlayViews.erase(output->renderLoop());
    m_primaryViews.erase(output->renderLoop());
    m_brokenCursors.erase(output->renderLoop());
}

void Compositor::assignOutputLayers(LogicalOutput *logicalOutput, BackendOutput *backendOutput)
{
    const auto layers = m_backend->compatibleOutputLayers(backendOutput);
    const auto primaryLayer = findLayer(layers, OutputLayerType::Primary);
    Q_ASSERT(primaryLayer);
    auto &sceneView = m_primaryViews[backendOutput->renderLoop()];
    if (sceneView) {
        sceneView->setLayer(primaryLayer);
    } else {
        sceneView = std::make_unique<SceneView>(kwinApp()->scene(), logicalOutput, backendOutput, primaryLayer, m_primaryDevice);
        sceneView->setScale(backendOutput->scale());
        sceneView->setRenderOffset(backendOutput->deviceOffset());
        const auto updateViewport = [view = sceneView.get(), logicalOutput, backendOutput]() {
            // this matches how the renderer snaps elements to the pixel grid
            const Rect scaled = logicalOutput->geometryF().scaled(backendOutput->scale()).rounded();
            view->setViewport(scaled.scaled(1.0 / backendOutput->scale()));
        };
        updateViewport();
        connect(logicalOutput, &LogicalOutput::geometryChanged, sceneView.get(), updateViewport);
        connect(backendOutput, &BackendOutput::scaleChanged, sceneView.get(), [view = sceneView.get(), backendOutput]() {
            view->setScale(backendOutput->scale());
        });
        connect(backendOutput, &BackendOutput::deviceOffsetChanged, sceneView.get(), [view = sceneView.get(), backendOutput]() {
            view->setRenderOffset(backendOutput->deviceOffset());
        });
    }
    // will be re-assigned in the next composite() pass
    m_overlayViews.erase(backendOutput->renderLoop());
    m_overlayTimers.erase(backendOutput->renderLoop());
}

} // namespace KWin

#include "moc_compositor.cpp"
