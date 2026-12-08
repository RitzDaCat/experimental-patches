/*
    KWin - the KDE window manager
    This file is part of the KDE project.

    SPDX-FileCopyrightText: 2011 Arthur Arlt <a.arlt@stud.uni-heidelberg.de>
    SPDX-FileCopyrightText: 2012 Martin Gräßlin <mgraesslin@kde.org>

    SPDX-License-Identifier: GPL-2.0-or-later
*/
#pragma once

#include "core/backendoutput.h"
#include "core/colorpipeline.h"
#include "core/region.h"
#include "effect/globals.h"
#include "kwin_export.h"

#include <QHash>
#include <QMatrix4x4>
#include <QObject>
#include <QPointer>

#include <memory>

namespace KWin
{

class ColorDescription;
class GLTexture;
class LogicalOutput;
class RenderBackend;
class OutputLayer;
class RenderLoop;
class RenderTarget;
class WorkspaceScene;
class Window;
class OutputFrame;
class SceneView;
class ItemView;
class RenderLoopDrivenQAnimationDriver;
class RenderView;
class Item;
class RenderDevice;
class SurfaceItem;
class DrmDevice;

class KWIN_EXPORT Compositor : public QObject
{
    Q_OBJECT

public:
    static Compositor *create(QObject *parent = nullptr);

    enum class State {
        On = 0,
        Off,
        Starting,
        Stopping,
    };

    ~Compositor() override;
    static Compositor *self();

    void start();
    void stop();

    /**
     * Re-initializes the Compositor completely.
     * Connected to the D-Bus signal org.kde.KWin /KWin reinitCompositing
     */
    void reinitialize();

    /**
     * Whether the Compositor is active. That is a Scene is present and the Compositor is
     * not shutting down itself.
     */
    bool isActive();

    RenderBackend *backend() const;
    RenderDevice *primaryDevice() const;

    void createRenderer();

Q_SIGNALS:
    void compositingToggled(bool active);
    void aboutToDestroy();
    void aboutToToggleCompositing();
    void aboutToStop();
    void primaryGpuChanged();

protected:
    explicit Compositor(QObject *parent = nullptr);

    static Compositor *s_compositor;

protected Q_SLOTS:
    void composite(RenderLoop *renderLoop);

private Q_SLOTS:
    void handleFrameRequested(RenderLoop *renderLoop);
    void gpuResetDetected();

protected:
    BackendOutput *findOutput(RenderLoop *loop) const;

    bool attemptOpenGLCompositing();
    void handleOutputsChanged();
    void addOutput(LogicalOutput *logicalOutput, BackendOutput *backendOutput);
    void removeOutput(BackendOutput *output);
    void assignOutputLayers(LogicalOutput *logicalOutput, BackendOutput *backendOutput);

    struct LayerData
    {
        RenderView *view;
        bool directScanout = false;
        bool directScanoutOnly = false;
        bool highPriority = false;
        Region surfaceDamage;
        uint32_t requiredAlphaBits;
    };
    struct CachedPostBlend
    {
        std::shared_ptr<ColorDescription> baseBlend;
        std::shared_ptr<ColorDescription> linearBlend;
        ColorPipeline postBlend;
    };
    struct CachedLayerColor
    {
        std::shared_ptr<ColorDescription> encodeFrom;
        std::shared_ptr<ColorDescription> encodeTo;
        RenderingIntent encodeIntent = RenderingIntent::Perceptual;
        ColorPipeline::InputType encodeInputType = ColorPipeline::InputType::FixedPoint;
        bool needsEncode = false;

        std::shared_ptr<ColorDescription> from;
        std::shared_ptr<ColorDescription> to;
        RenderingIntent intent = RenderingIntent::Perceptual;
        ColorPipeline::InputType inputType = ColorPipeline::InputType::FixedPoint;
        QMatrix4x4 postMatrix;
        ColorPipeline pipeline;
        uint64_t appliedPipelineId = 0;
    };
    struct ProactiveScanoutHint
    {
        QPointer<SurfaceItem> item;
        DrmDevice *device = nullptr;
        bool tearing = false;
    };
    bool prepareDirectScanout(RenderView *view,
                              LogicalOutput *logicalOutput,
                              BackendOutput *backendOutput,
                              const std::shared_ptr<OutputFrame> &frame,
                              SurfaceItem *activeFullscreenItem);
    std::pair<QList<Compositor::LayerData>, std::expected<void, OutputError>> setupLayers(SceneView *primaryView,
                                                                                          LogicalOutput *logicalOutput,
                                                                                          BackendOutput *backendOutput,
                                                                                          const QList<OutputLayer *> &outputLayers,
                                                                                          const std::unordered_map<OutputLayer *, Item *> &assignments,
                                                                                          const std::shared_ptr<OutputFrame> &frame,
                                                                                          QList<OutputLayer *> &toUpdate,
                                                                                          SurfaceItem *activeFullscreenItem);

    CompositingType m_selectedCompositor = NoCompositing;

    State m_state = State::Off;
    std::unique_ptr<RenderBackend> m_backend;
    std::unordered_map<RenderLoop *, std::unique_ptr<SceneView>> m_primaryViews;
    std::unordered_map<RenderLoop *, std::unordered_map<OutputLayer *, std::unique_ptr<ItemView>>> m_overlayViews;
    std::unordered_map<RenderLoop *, std::unordered_map<OutputLayer *, std::unique_ptr<QTimer>>> m_overlayTimers;
    std::unordered_map<RenderLoop *, CachedPostBlend> m_postBlendCache;
    std::unordered_map<OutputLayer *, CachedLayerColor> m_layerColorCache;
    std::unordered_map<RenderLoop *, ProactiveScanoutHint> m_proactiveScanoutHints;
    std::unordered_set<RenderLoop *> m_brokenCursors;
    std::optional<bool> m_allowOverlaysEnv;
    RenderLoopDrivenQAnimationDriver *m_renderLoopDrivenAnimationDriver;
    RenderDevice *m_primaryDevice = nullptr;

    std::unique_ptr<QTimer> m_resetTimer;
};

} // namespace KWin
