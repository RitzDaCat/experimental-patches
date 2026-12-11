/*
    KWin - the KDE window manager
    This file is part of the KDE project.

    SPDX-FileCopyrightText: 2021 Xaver Hugl <xaver.hugl@gmail.com>

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#include "drm_pipeline.h"

#include <errno.h>

#include "core/drm_formats.h"
#include "core/graphicsbuffer.h"
#include "core/iccprofile.h"
#include "core/latencyexperiment.h"
#include "core/session.h"
#include "drm_backend.h"
#include "drm_buffer.h"
#include "drm_commit.h"
#include "drm_commit_thread.h"
#include "drm_connector.h"
#include "drm_crtc.h"
#include "drm_egl_backend.h"
#include "drm_gpu.h"
#include "drm_layer.h"
#include "drm_logging.h"
#include "drm_output.h"
#include "drm_plane.h"
#include "utils/envvar.h"
#include "utils/kernel.h"

#include <atomic>
#include <drm_fourcc.h>
#include <gbm.h>

using namespace std::literals;

namespace KWin
{

namespace
{

std::atomic<uint64_t> s_nextCrtcColorPipelineId{2};

}

DrmPipeline::DrmPipeline(DrmConnector *conn)
    : m_connector(conn)
    , m_commitThread(std::make_unique<DrmCommitThread>(conn->gpu(), conn->connectorName()))
{
}

DrmPipeline::~DrmPipeline()
{
    // the commit thread may still access the pipeline until it's stopped
    // so it must be deleted before everything else
    m_commitThread.reset();
}

std::expected<void, OutputError> DrmPipeline::testPresent(const std::shared_ptr<OutputFrame> &frame)
{
    if (!gpu()->atomicModeSetting()) {
        // we can do nothing but hope for the best
        // the compositor will have to do a fallback for when the real present fails
        return {};
    }
    const bool directScanoutFirst = LatencyExperiment::directScanoutFirst();
    const bool steadyPresentEligible = directScanoutFirst
        && activePending()
        && !needsModeset()
        && !m_pending.needsModesetProperties;
    const uint64_t failedEpoch = m_commitThread ? m_commitThread->failedCommitEpoch() : 0;
    const uint64_t modesetEpoch = gpu()->modesetEpoch();
    const auto validatedState = steadyPresentEligible ? currentFullState(/*matchNonPrimaryByFormat=*/true) : std::nullopt;
    if (validatedState
        && m_validatedPresentState
        && m_validatedFailedEpoch == failedEpoch
        && m_validatedModesetEpoch == modesetEpoch
        && !isCrtcColorChanged()
        && !isPrimaryColorChanged()
        && *validatedState == *m_validatedPresentState) {
        return {};
    }
    if (!directScanoutFirst) {
        m_validatedPresentState.reset();
        m_validatedAsyncCursorFbId = 0;
    }

    const bool tearingCommit = tearsWithOtherPlanes() && isTearingPending() && !needsModeset() && !m_pending.needsModesetProperties && !isCrtcColorChanged() && !isPrimaryColorChanged();
    const bool nonPrimaryEnabled = std::ranges::any_of(m_pending.layers, [](DrmPipelineLayer *layer) {
        return layer->isEnabled() && layer->type() != OutputLayerType::Primary;
    });
    const auto fullState = (tearingCommit && nonPrimaryEnabled) ? currentFullState(/*matchNonPrimaryByFormat=*/false) : std::nullopt;
    const bool fullStateUnchanged = fullState && m_testedFullState && *fullState == *m_testedFullState;
    if (!tearingCommit || (nonPrimaryEnabled && !fullStateUnchanged)) {
        // test the full state with all planes, to take pending commits into account
        const auto ret = DrmPipeline::commitPipelinesAtomic({this}, gpu(), CommitMode::Test, frame, {});
        if (!ret) {
            m_testedFullState.reset();
            m_validatedPresentState.reset();
            m_validatedAsyncCursorFbId = 0;
            return ret;
        }
        if (!tearingCommit) {
            m_testedFullState.reset();
            if (validatedState) {
                m_validatedPresentState = validatedState;
                m_validatedFailedEpoch = failedEpoch;
                m_validatedModesetEpoch = modesetEpoch;
                m_validatedAsyncCursorFbId = validatedCursorFbId();
            } else {
                m_validatedPresentState.reset();
                m_validatedAsyncCursorFbId = 0;
            }
            return ret;
        }
        m_testedFullState = fullState;
    }
    // The kernel rejects async commits that change anything but the primary plane FB_ID,
    // so present() takes the tearing away from commits that update other planes. Test
    // what a tearing commit contains
    const auto commit = std::make_unique<DrmAtomicCommit>(gpu(), QList{this});
    auto ret = prepareAtomicPresentation(commit.get(), frame);
    if (!ret) {
        m_testedFullState.reset();
        m_validatedPresentState.reset();
        m_validatedAsyncCursorFbId = 0;
        return ret;
    }
    for (DrmPipelineLayer *layer : m_pending.layers) {
        if (layer->type() == OutputLayerType::Primary) {
            ret = prepareAtomicPlane(commit.get(), layer->plane(), layer, frame);
            if (!ret) {
                m_testedFullState.reset();
                m_validatedPresentState.reset();
                m_validatedAsyncCursorFbId = 0;
                return ret;
            }
        }
    }
    ret = commit->test();
    if (!ret) {
        m_testedFullState.reset();
        m_validatedPresentState.reset();
        m_validatedAsyncCursorFbId = 0;
    } else if (validatedState) {
        m_validatedPresentState = validatedState;
        m_validatedFailedEpoch = failedEpoch;
        m_validatedModesetEpoch = modesetEpoch;
        m_validatedAsyncCursorFbId = validatedCursorFbId();
    } else {
        m_validatedPresentState.reset();
        m_validatedAsyncCursorFbId = 0;
    }
    return ret;
}

std::optional<DrmPipeline::TestedFullState> DrmPipeline::currentFullState(bool matchNonPrimaryByFormat) const
{
    TestedFullState state{
        .crtc = m_pending.crtc,
        .mode = m_pending.mode,
        .presentationMode = m_pending.presentationMode,
        .contentType = m_pending.contentType,
        .crtcColorPipelineId = m_pending.crtcColorPipelineId,
        .layers = {},
    };
    state.layers.reserve(m_pending.layers.size());
    for (DrmPipelineLayer *layer : m_pending.layers) {
        TestedLayerState entry;
        entry.plane = layer->plane();
        entry.type = layer->type();
        entry.enabled = layer->isEnabled();
        if (entry.enabled) {
            const auto fb = layer->currentBuffer();
            if (!fb) {
                return std::nullopt;
            }
            const bool byFormat = entry.type == OutputLayerType::Primary || matchNonPrimaryByFormat;
            if (byFormat) {
                if (const auto *dmabuf = fb->buffer() ? fb->buffer()->dmabufAttributes() : nullptr) {
                    entry.format = dmabuf->format;
                    entry.modifier = dmabuf->modifier;
                    entry.bufferSize = fb->buffer()->size();
                    entry.planeCount = dmabuf->planeCount;
                    entry.pitch0 = dmabuf->pitch[0];
                } else {
                    entry.fbId = fb->framebufferId();
                }
            } else {
                entry.fbId = fb->framebufferId();
            }
            entry.transform = layer->offloadTransform();
            entry.sourceRect = layer->sourceRect().toRect();
            entry.targetRect = layer->targetRect();
            entry.hotspot = layer->hotspot();
            entry.zpos = layer->zpos();
            entry.colorPipelineId = layer->colorPipelineId();
            entry.yuvCoefficients = layer->colorDescription()->yuvCoefficients();
            entry.encodingRange = layer->colorDescription()->range();
        }
        state.layers.push_back(std::move(entry));
    }
    return state;
}

uint32_t DrmPipeline::validatedCursorFbId() const
{
    for (DrmPipelineLayer *layer : m_pending.layers) {
        if (layer->plane() && layer->plane()->type.enumValue() == DrmPlane::TypeIndex::Cursor && layer->isEnabled()) {
            if (const auto fb = layer->currentBuffer()) {
                return fb->framebufferId();
            }
        }
    }
    return 0;
}

bool DrmPipeline::canSkipAsyncCursorTest(DrmPipelineLayer *drmLayer, uint64_t failedEpoch, uint64_t modesetEpoch, const TestedFullState &candidate) const
{
    if (!LatencyExperiment::directScanoutFirst()
        || !activePending()
        || needsModeset()
        || m_pending.needsModesetProperties
        || isCrtcColorChanged()
        || isPrimaryColorChanged()
        || !m_validatedPresentState.has_value()
        || m_validatedFailedEpoch != failedEpoch
        || m_validatedModesetEpoch != modesetEpoch
        || !drmLayer->plane()
        || drmLayer->plane()->type.enumValue() != DrmPlane::TypeIndex::Cursor
        || !drmLayer->isEnabled()) {
        return false;
    }
    const auto fb = drmLayer->currentBuffer();
    if (!fb || m_validatedAsyncCursorFbId == 0 || fb->framebufferId() != m_validatedAsyncCursorFbId) {
        return false;
    }
    const TestedFullState &validated = *m_validatedPresentState;
    if (candidate.crtc != validated.crtc
        || candidate.mode != validated.mode
        || candidate.presentationMode != validated.presentationMode
        || candidate.contentType != validated.contentType
        || candidate.crtcColorPipelineId != validated.crtcColorPipelineId
        || candidate.layers.size() != validated.layers.size()) {
        return false;
    }
    const Rect modeBounds(QPoint(0, 0), m_pending.mode->size());
    bool matchedCursor = false;
    for (qsizetype i = 0; i < candidate.layers.size(); ++i) {
        const TestedLayerState &candLayer = candidate.layers[i];
        const TestedLayerState &valLayer = validated.layers[i];
        if (candLayer.plane == drmLayer->plane()) {
            if (valLayer.plane != drmLayer->plane()
                || !candLayer.enabled
                || !valLayer.enabled
                || candLayer.type != valLayer.type
                || candLayer.plane->type.enumValue() != DrmPlane::TypeIndex::Cursor
                || candLayer.targetRect.size() != valLayer.targetRect.size()
                || !modeBounds.contains(candLayer.targetRect)) {
                return false;
            }
            TestedLayerState normalized = candLayer;
            normalized.targetRect = valLayer.targetRect;
            if (normalized != valLayer) {
                return false;
            }
            matchedCursor = true;
        } else if (candLayer != valLayer) {
            return false;
        }
    }
    return matchedCursor;
}

DrmPipeline::CommittedLayerDeltaState DrmPipeline::buildLayerDeltaState(DrmPipelineLayer *layer)
{
    CommittedLayerDeltaState entry;
    entry.plane = layer->plane();
    entry.type = layer->type();
    entry.enabled = layer->isEnabled();
    if (entry.enabled) {
        entry.transform = layer->offloadTransform();
        entry.sourceRect = layer->sourceRect().toRect();
        entry.targetRect = layer->targetRect();
        entry.hotspot = layer->hotspot();
        entry.zpos = layer->zpos();
        entry.colorPipelineId = layer->colorPipelineId();
        entry.yuvCoefficients = layer->colorDescription()->yuvCoefficients();
        entry.encodingRange = layer->colorDescription()->range();
    }
    return entry;
}

DrmPipeline::CommittedDeltaState DrmPipeline::buildDeltaState() const
{
    CommittedDeltaState state;
    state.crtc = m_pending.crtc;
    state.mode = m_pending.mode;
    state.contentType = m_pending.contentType;
    state.vrr = m_pending.presentationMode == PresentationMode::AdaptiveSync
        || m_pending.presentationMode == PresentationMode::AdaptiveAsync;
    state.crtcColorPipelineId = m_pending.crtcColorPipelineId;
    state.layers.reserve(m_pending.layers.size());
    for (DrmPipelineLayer *layer : m_pending.layers) {
        state.layers.push_back(buildLayerDeltaState(layer));
    }
    return state;
}

bool DrmPipeline::tearsWithOtherPlanes() const
{
    return gpu()->atomicModeSetting() && LatencyExperiment::tearingWithOtherPlanes();
}

bool DrmPipeline::isTearingPending() const
{
    return m_pending.presentationMode == PresentationMode::Async || m_pending.presentationMode == PresentationMode::AdaptiveAsync;
}

bool DrmPipeline::isCrtcColorChanged() const
{
    return m_presentedCrtcColorCrtc != m_pending.crtc
        || m_presentedCrtcColorPipelineId == 0
        || m_presentedCrtcColorPipelineId != m_pending.crtcColorPipelineId;
}

DrmPipelineLayer *DrmPipeline::primaryLayer() const
{
    const auto it = std::ranges::find_if(m_pending.layers, [](DrmPipelineLayer *layer) {
        return layer->type() == OutputLayerType::Primary;
    });
    return it != m_pending.layers.end() ? *it : nullptr;
}

bool DrmPipeline::isPrimaryColorChanged() const
{
    DrmPipelineLayer *const primary = primaryLayer();
    if (!primary || !primary->plane()) {
        return false;
    }
    return m_presentedPrimaryColorPlane != primary->plane()
        || m_presentedPrimaryColorPipelineId == 0
        || m_presentedPrimaryColorPipelineId != primary->colorPipelineId();
}

std::expected<void, OutputError> DrmPipeline::present(const QList<OutputLayer *> &layersToUpdate, const std::shared_ptr<OutputFrame> &frame)
{
    Q_ASSERT(m_pending.crtc);
    if (gpu()->atomicModeSetting()) {
        const bool directScanoutFirst = LatencyExperiment::directScanoutFirst();
        if (!directScanoutFirst) {
            m_committedDeltaState.reset();
        }
        const uint64_t failedEpoch = m_commitThread ? m_commitThread->failedCommitEpoch() : 0;
        const uint64_t modesetEpoch = gpu()->modesetEpoch();
        const bool vrr = m_pending.presentationMode == PresentationMode::AdaptiveSync
            || m_pending.presentationMode == PresentationMode::AdaptiveAsync;

        // Steady-state delta commit fast path: once a full atomic commit has
        // programmed CRTC, connector, color pipelines, and plane geometry,
        // subsequent direct-scanout flips where only plane FB_ID changed emit
        // a minimal FB_ID-only atomic request (typically 1 object, 1 property)
        // instead of re-sending 30-50 unchanged properties and disabled planes.
        if (directScanoutFirst
            && activePending()
            && !needsModeset()
            && !m_pending.needsModesetProperties
            && !layersToUpdate.isEmpty()
            && m_committedDeltaState.has_value()
            && m_committedDeltaFailedEpoch == failedEpoch
            && m_committedDeltaModesetEpoch == modesetEpoch
            && !isCrtcColorChanged()
            && m_committedDeltaState->crtc == m_pending.crtc
            && m_committedDeltaState->mode == m_pending.mode
            && m_committedDeltaState->contentType == m_pending.contentType
            && m_committedDeltaState->vrr == vrr
            && m_committedDeltaState->crtcColorPipelineId == m_pending.crtcColorPipelineId) {
            bool canUseDelta = true;
            bool mayTear = !isPrimaryColorChanged();
            int enabledUpdated = 0;
            for (OutputLayer *layer : layersToUpdate) {
                const auto pipelineLayer = static_cast<DrmPipelineLayer *>(layer);
                DrmPlane *const plane = pipelineLayer->plane();
                if (!plane) {
                    canUseDelta = false;
                    break;
                }
                const auto committedIt = std::ranges::find_if(m_committedDeltaState->layers, [plane](const CommittedLayerDeltaState &entry) {
                    return entry.plane == plane;
                });
                if (committedIt == m_committedDeltaState->layers.end()) {
                    canUseDelta = false;
                    break;
                }
                if (!layer->isEnabled()) {
                    if (committedIt->enabled || !plane->isDisableNoop()) {
                        canUseDelta = false;
                        break;
                    }
                    continue;
                }
                if (!pipelineLayer->currentBuffer() || buildLayerDeltaState(pipelineLayer) != *committedIt) {
                    canUseDelta = false;
                    break;
                }
                ++enabledUpdated;
                if (layer->type() != OutputLayerType::Primary) {
                    mayTear = false;
                }
            }
            if (canUseDelta && enabledUpdated > 0) {
                auto partialUpdate = std::make_unique<DrmAtomicCommit>(gpu(), this);
                partialUpdate->requestPageflipEvent(m_pending.crtc->id());
                partialUpdate->setPresentationMode(m_pending.presentationMode);
                for (OutputLayer *layer : layersToUpdate) {
                    if (!layer->isEnabled()) {
                        continue;
                    }
                    const auto pipelineLayer = static_cast<DrmPipelineLayer *>(layer);
                    partialUpdate->addBuffer(pipelineLayer->plane(), pipelineLayer->currentBuffer(), frame);
                    if (layer->type() != OutputLayerType::Primary) {
                        pipelineLayer->plane()->setQueuedEnabled(true);
                    }
                }
                if (tearsWithOtherPlanes() && !mayTear) {
                    partialUpdate->disallowTearing();
                }
                m_commitThread->addCommit(std::move(partialUpdate));
                return {};
            }
        }

        // NOTE that this assumes testPresentation has been called before and succeeded
        // only give the actual state update to the commit thread, so that it can potentially reorder the commits
        auto partialUpdate = std::make_unique<DrmAtomicCommit>(gpu(), this);
        partialUpdate->requestPageflipEvent(m_pending.crtc->id());
        auto ret = prepareAtomicPresentation(partialUpdate.get(), frame);
        if (!ret) {
            m_testedFullState.reset();
            m_validatedPresentState.reset();
            m_validatedAsyncCursorFbId = 0;
            m_committedDeltaState.reset();
            return ret;
        }
        // The kernel rejects async commits that change anything but the primary plane FB_ID
        bool mayTear = !m_pending.needsModesetProperties && !isCrtcColorChanged() && !isPrimaryColorChanged();
        bool addedAnyPlane = false;
        for (const auto layer : layersToUpdate) {
            const auto pipelineLayer = static_cast<DrmPipelineLayer *>(layer);
            if (directScanoutFirst
                && layer->type() != OutputLayerType::Primary
                && !layer->isEnabled()
                && pipelineLayer->plane()
                && pipelineLayer->plane()->isDisableNoop()) {
                pipelineLayer->plane()->setQueuedEnabled(false);
                continue;
            }
            ret = prepareAtomicPlane(partialUpdate.get(), pipelineLayer->plane(), pipelineLayer, frame);
            if (!ret) {
                m_testedFullState.reset();
                m_validatedPresentState.reset();
                m_validatedAsyncCursorFbId = 0;
                m_committedDeltaState.reset();
                return ret;
            }
            addedAnyPlane = true;
            if (layer->type() != OutputLayerType::Primary) {
                // the compositor passes unused layers every frame
                mayTear &= !layer->isEnabled() && pipelineLayer->plane()->isDisableNoop();
                pipelineLayer->plane()->setQueuedEnabled(layer->isEnabled());
            }
        }
        if (!addedAnyPlane) {
            // work around amdgpu not giving us a valid pageflip timestamp
            // if the commit doesn't contain a drm plane
            ret = prepareAtomicPlane(partialUpdate.get(), m_pending.layers.front()->plane(), m_pending.layers.front(), frame);
            if (!ret) {
                m_testedFullState.reset();
                m_validatedPresentState.reset();
                m_validatedAsyncCursorFbId = 0;
                m_committedDeltaState.reset();
                return ret;
            }
        }
        if (m_pending.needsModesetProperties) {
            ret = prepareAtomicModeset(partialUpdate.get());
            if (!ret) {
                m_testedFullState.reset();
                m_validatedPresentState.reset();
                m_validatedAsyncCursorFbId = 0;
                m_committedDeltaState.reset();
                return ret;
            }
        }
        if (tearsWithOtherPlanes() && !mayTear) {
            partialUpdate->disallowTearing();
        }
        m_next.needsModesetProperties = m_pending.needsModesetProperties = false;
        m_commitThread->addCommit(std::move(partialUpdate));
        m_presentedCrtcColorCrtc = m_pending.crtc;
        m_presentedCrtcColorPipelineId = m_pending.crtcColorPipelineId;
        if (DrmPipelineLayer *const primary = primaryLayer(); primary && primary->plane()) {
            m_presentedPrimaryColorPlane = primary->plane();
            m_presentedPrimaryColorPipelineId = primary->colorPipelineId();
        }
        if (directScanoutFirst && activePending() && !needsModeset()) {
            m_committedDeltaState = buildDeltaState();
            m_committedDeltaFailedEpoch = failedEpoch;
            m_committedDeltaModesetEpoch = modesetEpoch;
        } else {
            m_committedDeltaState.reset();
        }
        return {};
    } else {
        return presentLegacy(layersToUpdate, frame);
    }
}

void DrmPipeline::maybeModeset(const std::shared_ptr<OutputFrame> &frame)
{
    m_modesetPresentPending = true;
    gpu()->maybeModeset(this, frame);
}

std::expected<void, OutputError> DrmPipeline::commitPipelines(const QList<DrmPipeline *> &pipelines, DrmGpu *gpu, CommitMode mode, const QList<DrmObject *> &unusedObjects)
{
    if (gpu->atomicModeSetting()) {
        return commitPipelinesAtomic(pipelines, gpu, mode, nullptr, unusedObjects);
    } else {
        return commitPipelinesLegacy(pipelines, gpu, mode, unusedObjects);
    }
}

std::expected<void, OutputError> DrmPipeline::commitPipelinesAtomic(const QList<DrmPipeline *> &pipelines, DrmGpu *gpu, CommitMode mode, const std::shared_ptr<OutputFrame> &frame, const QList<DrmObject *> &unusedObjects)
{
    const auto commit = std::make_unique<DrmAtomicCommit>(gpu, pipelines);
    if (mode == CommitMode::Test) {
        // if there's a modeset pending, the tests on top of that state
        // also have to allow modesets or they'll always fail
        const bool wantsModeset = std::ranges::any_of(pipelines, [](DrmPipeline *pipeline) {
            return pipeline->needsModeset();
        });
        if (wantsModeset) {
            mode = CommitMode::TestAllowModeset;
        }
    }
    for (DrmPipeline *pipeline : pipelines) {
        auto ret = pipeline->prepareAtomicCommit(commit.get(), mode, frame);
        if (!ret) {
            return ret;
        }
    }
    for (DrmObject *unused : unusedObjects) {
        unused->disable(commit.get());
    }
    if (LatencyExperiment::tearingWithOtherPlanes()) {
        // Only DrmPipeline::testPresent knows what a tearing commit contains. The full
        // state holds changes that the kernel rejects in an async commit
        commit->disallowTearing();
    }
    switch (mode) {
    case CommitMode::TestAllowModeset: {
        const auto ret = commit->testAllowModeset();
        if (!ret) {
            return ret;
        }
        const bool withoutModeset = std::ranges::all_of(pipelines, [&frame](DrmPipeline *pipeline) {
            // always require a modeset for turning off displays, it makes other logic easier to follow
            const bool oldActive = pipeline->m_next.enabled && pipeline->m_next.active;
            if (oldActive && !pipeline->activePending()) {
                return false;
            }
            auto commit = std::make_unique<DrmAtomicCommit>(pipeline->gpu(), QList{pipeline});
            return pipeline->prepareAtomicCommit(commit.get(), CommitMode::TestAllowModeset, frame) && commit->test();
        });
        for (DrmPipeline *pipeline : pipelines) {
            pipeline->m_pending.needsModeset = !withoutModeset;
            pipeline->m_pending.needsModesetProperties = true;
        }
        return {};
    }
    case CommitMode::CommitModeset: {
        // The kernel fails commits with DRM_MODE_PAGE_FLIP_EVENT when a crtc is disabled in the commit
        // and already was disabled before, to work around some quirks in old userspace.
        // Instead of using DRM_MODE_PAGE_FLIP_EVENT | DRM_MODE_ATOMIC_NONBLOCK, do the modeset in a blocking
        // fashion without page flip events and trigger the pageflip notification directly
        const auto ret = commit->commitModeset();
        if (!ret) {
            return ret;
        }
        gpu->bumpModesetEpoch();
        for (const auto pipeline : pipelines) {
            pipeline->m_next.needsModeset = pipeline->m_pending.needsModeset = false;
            pipeline->m_next.needsModesetProperties = pipeline->m_pending.needsModesetProperties = false;
            pipeline->m_testedFullState.reset();
            pipeline->m_validatedPresentState.reset();
            pipeline->m_validatedAsyncCursorFbId = 0;
            pipeline->m_committedDeltaState.reset();
            if (pipeline->activePending()) {
                pipeline->m_presentedCrtcColorCrtc = pipeline->m_pending.crtc;
                pipeline->m_presentedCrtcColorPipelineId = pipeline->m_pending.crtcColorPipelineId;
                if (DrmPipelineLayer *const primary = pipeline->primaryLayer(); primary && primary->plane()) {
                    pipeline->m_presentedPrimaryColorPlane = primary->plane();
                    pipeline->m_presentedPrimaryColorPipelineId = primary->colorPipelineId();
                } else {
                    pipeline->m_presentedPrimaryColorPlane = nullptr;
                    pipeline->m_presentedPrimaryColorPipelineId = 0;
                }
            } else {
                pipeline->m_presentedCrtcColorCrtc = nullptr;
                pipeline->m_presentedCrtcColorPipelineId = 0;
                pipeline->m_presentedPrimaryColorPlane = nullptr;
                pipeline->m_presentedPrimaryColorPipelineId = 0;
            }
        }
        commit->pageFlipped(std::chrono::steady_clock::now().time_since_epoch());
        return {};
    }
    case CommitMode::Test: {
        return commit->test();
    }
    default:
        Q_UNREACHABLE();
    }
}

std::expected<void, OutputError> DrmPipeline::prepareAtomicCommit(DrmAtomicCommit *commit, CommitMode mode, const std::shared_ptr<OutputFrame> &frame)
{
    if (activePending()) {
        auto ret = prepareAtomicPresentation(commit, frame);
        if (!ret) {
            return ret;
        }
        for (const auto &layer : m_pending.layers) {
            ret = prepareAtomicPlane(commit, layer->plane(), layer, frame);
            if (!ret) {
                return ret;
            }
        }
        if (mode == CommitMode::TestAllowModeset || mode == CommitMode::CommitModeset || m_pending.needsModesetProperties) {
            ret = prepareAtomicModeset(commit);
            if (!ret) {
                return ret;
            }
        }
    } else {
        prepareAtomicDisable(commit);
    }
    return {};
}

std::expected<void, OutputError> DrmPipeline::prepareAtomicPresentation(DrmAtomicCommit *commit, const std::shared_ptr<OutputFrame> &frame)
{
    commit->setPresentationMode(m_pending.presentationMode);
    if (m_connector->contentType.isValid()) {
        commit->addEnum(m_connector->contentType, m_pending.contentType);
    }

    if (m_pending.crtc->vrrEnabled.isValid()) {
        commit->setVrr(m_pending.crtc, m_pending.presentationMode == PresentationMode::AdaptiveSync || m_pending.presentationMode == PresentationMode::AdaptiveAsync);
    }

    const ColorPipeline &colorPipeline = m_pending.crtcColorPipeline;
    if (!m_pending.crtc->postBlendingPipeline) {
        if (!colorPipeline.isIdentity()) {
            return std::unexpected(OutputError{
                .code = OutputErrorCode::ColorPipeline,
                .message = QStringLiteral("The driver doesn't support any post-blending color pipeline"),
            });
        }
    } else {
        if (!m_pending.crtc->postBlendingPipeline->matchPipeline(commit, colorPipeline)) {
            return std::unexpected(OutputError{
                .code = OutputErrorCode::ColorPipeline,
                .message = QStringLiteral("Post-blending color pipeline doesn't match"),
            });
        }
    }

    return {};
}

static const std::map<YUVMatrixCoefficients, DrmPlane::ColorEncoding> s_coefficientsToEncoding = {
    std::make_pair(YUVMatrixCoefficients::BT601, DrmPlane::ColorEncoding::BT601_YCbCr),
    std::make_pair(YUVMatrixCoefficients::BT709, DrmPlane::ColorEncoding::BT709_YCbCr),
    std::make_pair(YUVMatrixCoefficients::BT2020, DrmPlane::ColorEncoding::BT2020_YCbCr),
};

std::expected<void, OutputError> DrmPipeline::prepareAtomicPlane(DrmAtomicCommit *commit, DrmPlane *plane, DrmPipelineLayer *layer, const std::shared_ptr<OutputFrame> &frame)
{
    if (!layer->isEnabled()) {
        plane->disable(commit);
        return {};
    }
    const auto fb = layer->currentBuffer();
    if (!fb) {
        return std::unexpected(OutputError{
            .code = OutputErrorCode::InvalidApiUsage,
            .message = QStringLiteral("Can't present without a buffer"),
        });
    }
    const auto transform = layer->offloadTransform();
    const auto planeTransform = DrmPlane::outputTransformToPlaneTransform(transform);
    if (plane->rotation.isValid()) {
        if (!plane->rotation.hasEnum(planeTransform)) {
            return std::unexpected(OutputError{
                .code = OutputErrorCode::OtherHardwareLimitation,
                .message = QStringLiteral("Plane doesn't support requested rotation"),
            });
        }
        commit->addEnum(plane->rotation, planeTransform);
    } else if (planeTransform != DrmPlane::Transformation::Rotate0) {
        return std::unexpected(OutputError{
            .code = OutputErrorCode::OtherHardwareLimitation,
            .message = QStringLiteral("Plane doesn't support requested rotation"),
        });
    }
    commit->addProperty(plane->crtcId, m_pending.crtc->id());
    commit->addBuffer(plane, fb, frame);
    plane->set(commit, layer->sourceRect().toRect(), layer->targetRect());
    if (plane->vmHotspotX.isValid() && plane->vmHotspotY.isValid()) {
        commit->addProperty(plane->vmHotspotX, std::round(layer->hotspot().x()));
        commit->addProperty(plane->vmHotspotY, std::round(layer->hotspot().y()));
    }

    if (plane->alpha.isValid()) {
        commit->addProperty(plane->alpha, plane->alpha.maxValue());
    }
    if (plane->pixelBlendMode.isValid() && plane->pixelBlendMode.hasEnum(DrmPlane::PixelBlendMode::PreMultiplied)) {
        commit->addEnum(plane->pixelBlendMode, DrmPlane::PixelBlendMode::PreMultiplied);
    }
    if (plane->zpos.isValid() && !plane->zpos.isImmutable()) {
        commit->addProperty(plane->zpos, layer->zpos());
    }
    if (plane->fbDamage.isValid()) {
        commit->addProperty(plane->fbDamage, 0);
    }

    const auto &colorPipelines = plane->colorPipelinesRef();
    const auto &vendorPipelines = plane->vendorColorPipelinesRef();
    if (layer->colorPipeline().isIdentity()) {
        if (plane->colorPipeline.isValid()) {
            commit->addProperty(plane->colorPipeline, 0);
        } else if (plane->hasVendorColorProperties()) {
            plane->bypassVendorColorPipeline(commit);
        }
    } else {
        bool matched = false;
        const auto &cached = layer->cachedColorMatch();
        if (cached.pipelineId == layer->colorPipelineId() && cached.plane == plane && cached.matched) {
            if (cached.colorOp && cached.colorOp->colorOp()->matchPipeline(commit, layer->colorPipeline())) {
                commit->addProperty(plane->colorPipeline, cached.colorOp->id());
                matched = true;
            } else if (cached.vendorOp && cached.vendorOp->matchPipeline(commit, layer->colorPipeline())) {
                matched = true;
            }
        }
        if (!matched) {
            DrmColorOp *matchedColorOp = nullptr;
            DrmAbstractColorOp *matchedVendorOp = nullptr;
            for (DrmColorOp *pipeline : colorPipelines) {
                if (pipeline->colorOp()->matchPipeline(commit, layer->colorPipeline())) {
                    commit->addProperty(plane->colorPipeline, pipeline->id());
                    matchedColorOp = pipeline;
                    matched = true;
                    break;
                }
            }
            if (!matched) {
                for (DrmAbstractColorOp *pipeline : vendorPipelines) {
                    if (pipeline->matchPipeline(commit, layer->colorPipeline())) {
                        matchedVendorOp = pipeline;
                        matched = true;
                        break;
                    }
                }
            }
            layer->setCachedColorMatch(DrmPipelineLayer::CachedColorPipelineMatch{
                .pipelineId = layer->colorPipelineId(),
                .plane = plane,
                .colorOp = matchedColorOp,
                .vendorOp = matchedVendorOp,
                .matched = matched,
            });
            if (!matched) {
                // TODO re-allow merging with post-blending pipeline
                return std::unexpected(OutputError{
                    .code = OutputErrorCode::ColorPipeline,
                    .message = QStringLiteral("Failed to match per-plane color pipeline"),
                });
            }
        }
    }

    if (plane->colorPipeline.isValid()) {
        // color pipelines don't need the color encoding and color range properties
        return {};
    }
    if (layer->colorDescription()->yuvCoefficients() == YUVMatrixCoefficients::Identity) {
        if (layer->colorDescription()->range() == EncodingRange::Limited) {
            return std::unexpected(OutputError{
                .code = OutputErrorCode::ColorPipeline,
                .message = QStringLiteral("Can't represent limited RGB encoding without a color pipeline"),
            });
        }
        // Workaround for the proprietary NVIDIA driver, which defaults to
        // limited color range (16-235) when COLOR_RANGE is not explicitly
        // set, even for RGB content. This makes the desktop look washed out.
        // See https://github.com/NVIDIA/open-gpu-kernel-modules/discussions/1105
        if (gpu()->drmDevice()->isNvidia() && plane->colorRange.isValid()) {
            commit->addEnum(plane->colorRange, DrmPlane::ColorRange::Full_YCbCr);
        }
        return {};
    }

    const auto it = s_coefficientsToEncoding.find(layer->colorDescription()->yuvCoefficients());
    Q_ASSERT(it != s_coefficientsToEncoding.end());
    const DrmPlane::ColorEncoding encoding = it->second;

    DrmPlane::ColorRange range = DrmPlane::ColorRange::Limited_YCbCr;
    if (layer->colorDescription()->range() == EncodingRange::Full) {
        range = DrmPlane::ColorRange::Full_YCbCr;
    }

    if (!plane->colorEncoding.isValid() || !plane->colorRange.isValid()
        || !plane->colorEncoding.hasEnum(encoding) || !plane->colorRange.hasEnum(range)) {
        return std::unexpected(OutputError{
            .code = OutputErrorCode::ColorPipeline,
            .message = QStringLiteral("Plane doesn't support configuring YCbCr encoding"),
        });
    }
    commit->addEnum(plane->colorEncoding, encoding);
    commit->addEnum(plane->colorRange, range);
    return {};
}

void DrmPipeline::prepareAtomicDisable(DrmAtomicCommit *commit)
{
    m_presentedCrtcColorCrtc = nullptr;
    m_presentedCrtcColorPipelineId = 0;
    m_presentedPrimaryColorPlane = nullptr;
    m_presentedPrimaryColorPipelineId = 0;
    m_testedFullState.reset();
    m_validatedPresentState.reset();
    m_committedDeltaState.reset();
    m_connector->disable(commit);
    if (m_pending.crtc) {
        m_pending.crtc->disable(commit);
        for (const auto layer : m_pending.layers) {
            if (DrmPlane *plane = layer->plane()) {
                plane->disable(commit);
            }
        }
    }
}

static const auto s_forceScalingMode = []() -> std::optional<DrmConnector::ScalingMode> {
    const auto env = qEnvironmentVariable("KWIN_DRM_FORCE_SCALING_MODE");
    if (env == "NONE") {
        return DrmConnector::ScalingMode::None;
    } else if (env == "FULL") {
        return DrmConnector::ScalingMode::Full;
    } else if (env == "CENTER") {
        return DrmConnector::ScalingMode::Center;
    } else if (env == "FULL_ASPECT") {
        return DrmConnector::ScalingMode::Full_Aspect;
    } else {
        return std::nullopt;
    }
}();

static const std::unordered_map s_kwinAbmToDrm = {
    std::make_pair(0, DrmConnector::AbmLevel::Off),
    std::make_pair(1, DrmConnector::AbmLevel::Min),
    std::make_pair(2, DrmConnector::AbmLevel::Min_Bias),
    std::make_pair(3, DrmConnector::AbmLevel::Max_Bias),
    std::make_pair(4, DrmConnector::AbmLevel::Max),
};

std::expected<void, OutputError> DrmPipeline::prepareAtomicModeset(DrmAtomicCommit *commit)
{
    commit->addProperty(m_connector->crtcId, m_pending.crtc->id());
    if (m_connector->broadcastRGB.isValid()) {
        commit->addEnum(m_connector->broadcastRGB, DrmConnector::rgbRangeToBroadcastRgb(m_pending.rgbRange));
    }
    if (m_connector->linkStatus.isValid()) {
        commit->addEnum(m_connector->linkStatus, DrmConnector::LinkStatus::Good);
    }
    if (m_connector->overscan.isValid()) {
        commit->addProperty(m_connector->overscan, m_pending.overscan);
    } else if (m_connector->underscan.isValid()) {
        const uint32_t hborder = calculateUnderscan();
        commit->addEnum(m_connector->underscan, m_pending.overscan != 0 ? DrmConnector::UnderscanOptions::On : DrmConnector::UnderscanOptions::Off);
        commit->addProperty(m_connector->underscanVBorder, m_pending.overscan);
        commit->addProperty(m_connector->underscanHBorder, hborder);
    }
    if (m_connector->maxBpc.isValid()) {
        commit->addProperty(m_connector->maxBpc, std::clamp<uint32_t>(m_pending.maxBpc, m_connector->maxBpc.minValue(), m_connector->maxBpc.maxValue()));
    }
    if (m_connector->hdrMetadata.isValid()) {
        commit->addBlob(m_connector->hdrMetadata, createHdrMetadata(m_pending.hdr ? TransferFunction::PerceptualQuantizer : TransferFunction::gamma22));
    } else if (m_pending.hdr) {
        return std::unexpected(OutputError{
            .code = OutputErrorCode::InvalidApiUsage,
            .message = QStringLiteral("Can't enable HDR without driver support"),
        });
    }
    if (m_connector->abmLevel.isValid()) {
        uint32_t effectiveLevel = m_output->abmLevel();
        if (m_output->colorPowerTradeoff() == BackendOutput::ColorPowerTradeoff::PreferAccuracy) {
            // this feature makes colors less accurate, so always force it off
            effectiveLevel = 0;
        }
        const auto drmValue = s_kwinAbmToDrm.find(effectiveLevel)->second;
        if (m_connector->abmLevel.hasEnum(drmValue)) {
            commit->addEnum(m_connector->abmLevel, drmValue);
        }
    }
    if (m_pending.wcg) {
        if (!m_connector->colorspace.isValid() || !m_connector->colorspace.hasEnum(DrmConnector::Colorspace::BT2020_RGB)) {
            return std::unexpected(OutputError{
                .code = OutputErrorCode::InvalidApiUsage,
                .message = QStringLiteral("Can't enable WCG without driver support"),
            });
        }
        commit->addEnum(m_connector->colorspace, DrmConnector::Colorspace::BT2020_RGB);
    } else if (m_connector->colorspace.isValid()) {
        commit->addEnum(m_connector->colorspace, DrmConnector::Colorspace::Default);
    }
    if (m_connector->scalingMode.isValid()) {
        if (s_forceScalingMode.has_value()) {
            if (m_connector->scalingMode.hasEnum(*s_forceScalingMode)) {
                commit->addEnum(m_connector->scalingMode, *s_forceScalingMode);
            } else if (m_connector->scalingMode.hasEnum(DrmConnector::ScalingMode::None)) {
                commit->addEnum(m_connector->scalingMode, DrmConnector::ScalingMode::None);
            }
        } else if (m_connector->isInternal()
                   && m_connector->scalingMode.hasEnum(DrmConnector::ScalingMode::Full_Aspect)
                   && (m_pending.mode->flags() & OutputModeline::Flag::Generated)
                   && !(m_pending.mode->flags() & OutputModeline::Flag::Custom)) {
            commit->addEnum(m_connector->scalingMode, DrmConnector::ScalingMode::Full_Aspect);
        } else if (m_connector->scalingMode.hasEnum(DrmConnector::ScalingMode::None)) {
            commit->addEnum(m_connector->scalingMode, DrmConnector::ScalingMode::None);
        }
    }

    commit->addProperty(m_pending.crtc->active, 1);
    commit->addBlob(m_pending.crtc->modeId, m_pending.mode->blob());
    for (DrmAbstractColorOp *op = m_pending.crtc->legacyPreBlendPipeline; op; op = op->next()) {
        op->bypass(commit);
    }

    if (m_pending.crtc->sharpnessStrength.isValid()) {
        const int maxValue = m_pending.crtc->sharpnessStrength.maxValue();
        const int sharpness = std::clamp<int>(std::round(m_output->nextState().sharpnessSetting * maxValue), 0, maxValue);
        commit->addProperty(m_pending.crtc->sharpnessStrength, sharpness);
    }

    return {};
}

uint32_t DrmPipeline::calculateUnderscan()
{
    const auto size = m_pending.mode->size();
    const float aspectRatio = size.width() / static_cast<float>(size.height());
    uint32_t hborder = m_pending.overscan * aspectRatio;
    if (hborder > 128) {
        // overscan only goes from 0-100 so we cut off the 101-128 value range of underscan_vborder
        hborder = 128;
        m_pending.overscan = 128 / aspectRatio;
    }
    return hborder;
}

std::expected<void, OutputError> DrmPipeline::presentAsync(OutputLayer *layer, std::optional<std::chrono::nanoseconds> allowedVrrDelay)
{
    if (needsModeset() || !m_pending.crtc || !m_pending.active) {
        return std::unexpected(OutputError{
            .code = OutputErrorCode::NeedsModeset,
            .message = QStringLiteral("needs modeset"),
        });
    }
    // We need to make sure that on vmwgfx software cursor is selected
    // until Broadcom fixes hw cursor issues with vmwgfx. Otherwise
    // the cursor is missing.
    if (gpu()->drmDevice()->isVmwgfx()) {
        return std::unexpected(OutputError{
            .code = OutputErrorCode::OtherHardwareLimitation,
            .message = QStringLiteral("vmgfx cursor plane is invisible"),
        });
    }
    const auto drmLayer = static_cast<DrmPipelineLayer *>(layer);
    if (drmLayer->plane()) {
        const bool directScanoutFirst = LatencyExperiment::directScanoutFirst();
        const uint64_t failedEpoch = m_commitThread ? m_commitThread->failedCommitEpoch() : 0;
        const uint64_t modesetEpoch = gpu()->modesetEpoch();
        const auto candidateState = (directScanoutFirst && activePending() && !needsModeset() && !m_pending.needsModesetProperties)
            ? currentFullState(/*matchNonPrimaryByFormat=*/true)
            : std::nullopt;
        const bool skipTest = candidateState.has_value()
            && canSkipAsyncCursorTest(drmLayer, failedEpoch, modesetEpoch, *candidateState);
        if (!skipTest) {
            // test the full state, to take pending commits into account
            auto err = DrmPipeline::commitPipelinesAtomic({this}, gpu(), CommitMode::Test, nullptr, {});
            if (!err.has_value()) {
                m_testedFullState.reset();
                m_validatedPresentState.reset();
                m_validatedAsyncCursorFbId = 0;
                m_committedDeltaState.reset();
                return err;
            }
            if (candidateState && !isCrtcColorChanged() && !isPrimaryColorChanged()) {
                m_validatedPresentState = candidateState;
                m_validatedFailedEpoch = failedEpoch;
                m_validatedModesetEpoch = modesetEpoch;
                m_validatedAsyncCursorFbId = validatedCursorFbId();
            } else if (!directScanoutFirst) {
                m_validatedPresentState.reset();
                m_validatedAsyncCursorFbId = 0;
            }
        } else {
            for (auto &entry : m_validatedPresentState->layers) {
                if (entry.plane == drmLayer->plane()) {
                    entry.targetRect = drmLayer->targetRect();
                    break;
                }
            }
            if (m_testedFullState) {
                for (auto &entry : m_testedFullState->layers) {
                    if (entry.plane == drmLayer->plane()) {
                        entry.targetRect = drmLayer->targetRect();
                        break;
                    }
                }
            }
        }
        // only give the actual state update to the commit thread, so that it can potentially reorder the commits
        auto partialUpdate = std::make_unique<DrmAtomicCommit>(gpu(), this);
        partialUpdate->requestPageflipEvent(m_pending.crtc->id());
        auto err = prepareAtomicPlane(partialUpdate.get(), drmLayer->plane(), drmLayer, nullptr);
        if (!err.has_value()) {
            m_testedFullState.reset();
            m_validatedPresentState.reset();
            m_validatedAsyncCursorFbId = 0;
            m_committedDeltaState.reset();
            return err;
        }
        partialUpdate->setAllowedVrrDelay(allowedVrrDelay);
        if (drmLayer->type() != OutputLayerType::Primary) {
            drmLayer->plane()->setQueuedEnabled(drmLayer->isEnabled());
        }
        if (m_committedDeltaState) {
            for (auto &entry : m_committedDeltaState->layers) {
                if (entry.plane == drmLayer->plane()) {
                    entry = buildLayerDeltaState(drmLayer);
                    break;
                }
            }
        }
        m_commitThread->addCommit(std::move(partialUpdate));
        return {};
    } else {
        return setCursorLegacy(drmLayer);
    }
}

void DrmPipeline::applyPendingChanges()
{
    m_next = m_pending;
    const auto safetyMargin = m_commitThread->setModeInfo(m_pending.mode->refreshRate(), m_pending.mode->vblankTime());
    m_output->renderLoop()->setPresentationSafetyMargin(safetyMargin);
    m_output->renderLoop()->setRefreshRate(m_pending.mode->refreshRate());
}

DrmConnector *DrmPipeline::connector() const
{
    return m_connector;
}

DrmGpu *DrmPipeline::gpu() const
{
    return m_connector->gpu();
}

void DrmPipeline::pageFlipped(std::chrono::nanoseconds timestamp)
{
    RenderLoopPrivate::get(m_output->renderLoop())->notifyVblank(timestamp);
    const auto safetyMargin = m_commitThread->pageFlipped(timestamp);
    // the commit thread adjusts the safety margin on every commit
    m_output->renderLoop()->setPresentationSafetyMargin(safetyMargin);
    m_output->maybeUpdateDpmsState();
    if (gpu()->needsModeset()) {
        gpu()->maybeModeset(nullptr, nullptr);
    }
}

void DrmPipeline::setOutput(DrmOutput *output)
{
    m_output = output;
    for (const auto layer : m_pending.layers) {
        layer->setOutput(output);
    }
}

DrmOutput *DrmPipeline::output() const
{
    return m_output;
}

bool DrmPipeline::needsModeset() const
{
    return m_pending.needsModeset;
}

bool DrmPipeline::activePending() const
{
    return m_pending.crtc && m_pending.mode && m_pending.active;
}

void DrmPipeline::revertPendingChanges()
{
    m_pending = m_next;
    m_testedFullState.reset();
    m_validatedPresentState.reset();
    m_validatedAsyncCursorFbId = 0;
    m_committedDeltaState.reset();
}

DrmCommitThread *DrmPipeline::commitThread() const
{
    return m_commitThread.get();
}

bool DrmPipeline::modesetPresentPending() const
{
    return m_modesetPresentPending;
}

void DrmPipeline::resetModesetPresentPending()
{
    m_modesetPresentPending = false;
}

DrmCrtc *DrmPipeline::crtc() const
{
    return m_pending.crtc;
}

std::shared_ptr<DrmConnectorMode> DrmPipeline::mode() const
{
    return m_pending.mode;
}

bool DrmPipeline::active() const
{
    return m_pending.active;
}

bool DrmPipeline::enabled() const
{
    return m_pending.enabled;
}

QList<DrmPipelineLayer *> DrmPipeline::layers() const
{
    return m_pending.layers;
}

PresentationMode DrmPipeline::presentationMode() const
{
    return m_pending.presentationMode;
}

uint32_t DrmPipeline::overscan() const
{
    return m_pending.overscan;
}

BackendOutput::RgbRange DrmPipeline::rgbRange() const
{
    return m_pending.rgbRange;
}

DrmConnector::DrmContentType DrmPipeline::contentType() const
{
    return m_pending.contentType;
}

const std::shared_ptr<IccProfile> &DrmPipeline::iccProfile() const
{
    return m_pending.iccProfile;
}

void DrmPipeline::setCrtc(DrmCrtc *crtc)
{
    if (m_pending.crtc != crtc) {
        m_committedDeltaState.reset();
    }
    m_pending.crtc = crtc;
}

void DrmPipeline::setMode(const std::shared_ptr<DrmConnectorMode> &mode)
{
    if (m_pending.mode != mode) {
        m_committedDeltaState.reset();
    }
    m_pending.mode = mode;
}

void DrmPipeline::setActive(bool active)
{
    if (m_pending.active != active) {
        m_committedDeltaState.reset();
    }
    m_pending.active = active;
}

void DrmPipeline::setEnable(bool enable)
{
    if (m_pending.enabled != enable) {
        m_committedDeltaState.reset();
    }
    m_pending.enabled = enable;
}

void DrmPipeline::setLayers(const QList<DrmPipelineLayer *> &layers)
{
    m_committedDeltaState.reset();
    m_pending.layers = layers;
    for (const auto layer : layers) {
        layer->setOutput(m_output);
    }
}

void DrmPipeline::setPresentationMode(PresentationMode mode)
{
    m_pending.presentationMode = mode;
}

void DrmPipeline::setOverscan(uint32_t overscan)
{
    m_pending.overscan = overscan;
}

void DrmPipeline::setRgbRange(BackendOutput::RgbRange range)
{
    m_pending.rgbRange = range;
}

void DrmPipeline::setCrtcColorPipeline(const ColorPipeline &pipeline)
{
    if (m_pending.crtcColorPipeline != pipeline) {
        m_pending.crtcColorPipeline = pipeline;
        m_pending.crtcColorPipelineId = s_nextCrtcColorPipelineId.fetch_add(1, std::memory_order_relaxed);
    }
}

const ColorPipeline &DrmPipeline::crtcColorPipeline() const
{
    return m_pending.crtcColorPipeline;
}

void DrmPipeline::setHighDynamicRange(bool hdr)
{
    m_pending.hdr = hdr;
}

void DrmPipeline::setWideColorGamut(bool wcg)
{
    m_pending.wcg = wcg;
}

void DrmPipeline::setMaxBpc(uint32_t max)
{
    m_pending.maxBpc = max;
}

void DrmPipeline::setContentType(DrmConnector::DrmContentType type)
{
    m_pending.contentType = type;
}

void DrmPipeline::setIccProfile(const std::shared_ptr<IccProfile> &profile)
{
    m_pending.iccProfile = profile;
}

std::shared_ptr<DrmBlob> DrmPipeline::createHdrMetadata(TransferFunction::Type transferFunction) const
{
    if (transferFunction != TransferFunction::PerceptualQuantizer) {
        // for sRGB / gamma 2.2, don't send any metadata, to ensure the non-HDR experience stays the same
        return nullptr;
    }
    if (!m_connector->edid()->supportsPQ()) {
        return nullptr;
    }
    const auto colorimetry = m_connector->edid()->nativeColorimetry().value_or(Colorimetry::BT709);
    const xyY red = colorimetry.red().toxyY();
    const xyY green = colorimetry.green().toxyY();
    const xyY blue = colorimetry.blue().toxyY();
    const xyY white = colorimetry.white().toxyY();
    const auto to16Bit = [](float value) {
        return uint16_t(std::round(value / 0.00002));
    };
    hdr_output_metadata data{
        .metadata_type = 0,
        .hdmi_metadata_type1 = hdr_metadata_infoframe{
            // eotf types (from CTA-861-G page 85):
            // - 0: traditional gamma, SDR
            // - 1: traditional gamma, HDR
            // - 2: SMPTE ST2084
            // - 3: hybrid Log-Gamma based on BT.2100-0
            // - 4-7: reserved
            .eotf = uint8_t(2),
            // there's only one type. 1-7 are reserved for future use
            .metadata_type = 0,
            // in 0.00002 nits
            .display_primaries = {
                {to16Bit(red.x), to16Bit(red.y)},
                {to16Bit(green.x), to16Bit(green.y)},
                {to16Bit(blue.x), to16Bit(blue.y)},
            },
            .white_point = {to16Bit(white.x), to16Bit(white.y)},
            // in nits
            .max_display_mastering_luminance = uint16_t(std::round(m_connector->edid()->desiredMaxFrameAverageLuminance().value_or(0))),
            // in 0.0001 nits
            .min_display_mastering_luminance = uint16_t(std::round(m_connector->edid()->desiredMinLuminance() * 10000)),
            // in nits
            .max_cll = uint16_t(std::round(m_connector->edid()->desiredMaxFrameAverageLuminance().value_or(0))),
            .max_fall = uint16_t(std::round(m_connector->edid()->desiredMaxFrameAverageLuminance().value_or(0))),
        },
    };
    return DrmBlob::create(gpu(), &data, sizeof(data));
}

}
