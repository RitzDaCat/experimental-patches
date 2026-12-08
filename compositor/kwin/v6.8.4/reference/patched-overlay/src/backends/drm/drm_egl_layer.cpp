/*
    KWin - the KDE window manager
    This file is part of the KDE project.

    SPDX-FileCopyrightText: 2022 Xaver Hugl <xaver.hugl@gmail.com>

    SPDX-License-Identifier: GPL-2.0-or-later
*/
#include "drm_egl_layer.h"
#include "core/colorpipeline.h"
#include "core/iccprofile.h"
#include "core/latencyexperiment.h"
#include "core/renderdevice.h"
#include "drm_backend.h"
#include "drm_buffer.h"
#include "drm_crtc.h"
#include "drm_egl_backend.h"
#include "drm_gpu.h"
#include "drm_output.h"
#include "drm_pipeline.h"
#include "scene/surfaceitem_wayland.h"
#include "utils/envvar.h"
#include "wayland/surface.h"

#include <drm_fourcc.h>
#include <errno.h>
#include <gbm.h>
#include <unistd.h>

namespace KWin
{

static EglGbmLayerSurface::BufferTarget targetFor(DrmGpu *gpu, DrmPlane::TypeIndex planeType)
{
    if ((!gpu->atomicModeSetting() || gpu->drmDevice()->isVirtualMachine()) && planeType == DrmPlane::TypeIndex::Cursor) {
        return EglGbmLayerSurface::BufferTarget::Dumb;
    } else {
        return EglGbmLayerSurface::BufferTarget::Normal;
    }
}

EglGbmLayer::EglGbmLayer(EglGbmBackend *eglBackend, DrmPlane *plane)
    : DrmPipelineLayer(plane)
    , m_surface(plane->gpu(), eglBackend, targetFor(plane->gpu(), plane->type.enumValue()))
{
}

EglGbmLayer::EglGbmLayer(EglGbmBackend *eglBackend, DrmGpu *gpu, DrmPlane::TypeIndex type)
    : DrmPipelineLayer(type)
    , m_surface(gpu, eglBackend, targetFor(gpu, type))
{
}

std::optional<OutputLayerBeginFrameInfo> EglGbmLayer::beginFrame(OutputFrame *frame)
{
    m_scanoutBuffer.reset();
    const bool tearing = frame && (frame->presentationMode() == PresentationMode::Async || frame->presentationMode() == PresentationMode::AdaptiveAsync);
    const auto formats = tearing && !supportedAsyncDrmFormats().isEmpty() ? supportedAsyncDrmFormats() : supportedDrmFormats();
    const bool linearCompositedLayer = LatencyExperiment::directScanoutFirst()
        && m_type != OutputLayerType::CursorOnly
        && drmOutput()->layerBlendingColor()->transferFunction().type == TransferFunction::linear;
    const auto effectiveTradeoff = linearCompositedLayer ? BackendOutput::ColorPowerTradeoff::PreferAccuracy : drmOutput()->colorPowerTradeoff();
    return m_surface.startRendering(targetRect().size(),
                                    drmOutput()->transform().combine(OutputTransform::FlipY),
                                    formats,
                                    drmOutput()->blendingColor(),
                                    drmOutput()->layerBlendingColor(),
                                    drmOutput()->needsShadowBuffer() ? pipeline()->iccProfile() : nullptr,
                                    drmOutput()->wireColor(drmOutput()->nextState()),
                                    drmOutput()->wireTransfer(drmOutput()->nextState()),
                                    drmOutput()->scale(),
                                    effectiveTradeoff,
                                    drmOutput()->needsShadowBuffer(),
                                    m_requiredAlphaBits);
}

bool EglGbmLayer::endFrame(const Region &renderedDeviceRegion, const Region &damagedDeviceRegion, OutputFrame *frame)
{
    return m_surface.endRendering(damagedDeviceRegion, frame);
}

bool EglGbmLayer::preparePresentationTest()
{
    if (m_type != OutputLayerType::Primary && drmOutput()->shouldDisableNonPrimaryPlanes()) {
        return false;
    }
    m_scanoutBuffer.reset();
    const bool linearCompositedLayer = LatencyExperiment::directScanoutFirst()
        && m_type != OutputLayerType::CursorOnly
        && drmOutput()->layerBlendingColor()->transferFunction().type == TransferFunction::linear;
    const auto effectiveTradeoff = linearCompositedLayer ? BackendOutput::ColorPowerTradeoff::PreferAccuracy : drmOutput()->nextState().colorPowerTradeoff;
    return m_surface.renderTestBuffer(targetRect().size(), supportedDrmFormats(), effectiveTradeoff, m_requiredAlphaBits) != nullptr;
}

bool EglGbmLayer::hasStaleColor() const
{
    return m_surface.hasStaleColor(drmOutput()->blendingColor(), drmOutput()->layerBlendingColor());
}

static const auto s_allowHardwareRotation = environmentVariableBoolValue("KWIN_ENABLE_HW_ROTATION");
static const bool s_directScanoutDisabled = environmentVariableBoolValue("KWIN_DRM_NO_DIRECT_SCANOUT").value_or(false);

bool EglGbmLayer::earlyScanoutChecks()
{
    return earlyScanoutCheckResult() == DirectScanoutCheckResult::Passed;
}

DirectScanoutCheckResult EglGbmLayer::earlyScanoutCheckResult()
{
    if (s_directScanoutDisabled) {
        return DirectScanoutCheckResult::Disabled;
    }
    if (m_type != OutputLayerType::Primary && drmOutput()->shouldDisableNonPrimaryPlanes()) {
        return DirectScanoutCheckResult::NonPrimaryPlaneDisabled;
    }
    if (gpu()->needsModeset()) {
        // don't do direct scanout with modeset, it might lead to locking
        // the hardware to some buffer format we can't switch away from
        return DirectScanoutCheckResult::ModesetPending;
    }
    if (drmOutput()->needsShadowBuffer() && !drmOutput()->hasActiveDirectScanoutPlaneMatrixOffload()) {
        // while there are cases where this could still work (if the client prepares the buffer to match the output exactly)
        // it's likely not worth making this code more complicated to handle those edge cases
        return DirectScanoutCheckResult::ShadowBufferRequired;
    }
    if (!m_colorPipeline.isIdentity()) {
        const bool allowAccurateVendorOffload = LatencyExperiment::directScanoutFirst()
            && LatencyExperiment::nvidiaOutputLut()
            && m_plane
            && !m_plane->vendorColorPipelinesRef().isEmpty();
        if (!m_plane || (drmOutput()->colorPowerTradeoff() == BackendOutput::ColorPowerTradeoff::PreferAccuracy && !allowAccurateVendorOffload)) {
            return DirectScanoutCheckResult::ColorPipelineUnsupported;
        }
        const auto &cached = cachedColorMatch();
        if (cached.pipelineId == m_colorPipelineId && cached.plane == m_plane) {
            if (!cached.matched) {
                return DirectScanoutCheckResult::ColorPipelineUnsupported;
            }
        } else {
            DrmColorOp *matchedColorOp = nullptr;
            DrmAbstractColorOp *matchedVendorOp = nullptr;
            for (DrmColorOp *colorop : m_plane->colorPipelinesRef()) {
                if (colorop->colorOp()->matchPipeline(gpu(), m_colorPipeline)) {
                    matchedColorOp = colorop;
                    break;
                }
            }
            if (!matchedColorOp) {
                for (DrmAbstractColorOp *colorop : m_plane->vendorColorPipelinesRef()) {
                    if (colorop->matchPipeline(gpu(), m_colorPipeline)) {
                        matchedVendorOp = colorop;
                        break;
                    }
                }
            }
            const bool match = matchedColorOp != nullptr || matchedVendorOp != nullptr;
            setCachedColorMatch(CachedColorPipelineMatch{
                .pipelineId = m_colorPipelineId,
                .plane = m_plane,
                .colorOp = matchedColorOp,
                .vendorOp = matchedVendorOp,
                .matched = match,
            });
            if (!match) {
                return DirectScanoutCheckResult::ColorPipelineUnsupported;
            }
        }
    }
    // kernel documentation says that
    // "Devices that don’t support subpixel plane coordinates can ignore the fractional part."
    // so we need to make sure that doesn't cause a difference vs the composited result.
    // Under DirectScanoutFirst, tolerate sub-0.01 px float rounding noise from fractional scaling.
    const RectF src = sourceRect();
    const Rect snapped = src.toRect();
    const bool sourceAligned = LatencyExperiment::directScanoutFirst()
        ? (snapped.width() > 0 && snapped.height() > 0
           && std::abs(src.x() - snapped.x()) <= 0.01
           && std::abs(src.y() - snapped.y()) <= 0.01
           && std::abs(src.width() - snapped.width()) <= 0.01
           && std::abs(src.height() - snapped.height()) <= 0.01)
        : (src == snapped);
    if (!sourceAligned) {
        return DirectScanoutCheckResult::FractionalSourceRect;
    }
    if (offloadTransform() != OutputTransform::Kind::Normal) {
        // hardware rotation is broken on AMD GPUs that don't support modifiers,
        // see https://gitlab.freedesktop.org/drm/amd/-/work_items/5403
        if (!s_allowHardwareRotation.value_or(!gpu()->drmDevice()->isAmdgpu() || gpu()->addFB2ModifiersSupported())) {
            return DirectScanoutCheckResult::TransformUnsupported;
        }
        if (!m_plane || !m_plane->supportsTransformation(offloadTransform())) {
            return DirectScanoutCheckResult::TransformUnsupported;
        }
    }
    return DirectScanoutCheckResult::Passed;
}

bool EglGbmLayer::importScanoutBuffer(GraphicsBuffer *buffer, FileDescriptor &&syncFd, const std::shared_ptr<OutputFrame> &frame)
{
    return importScanoutBufferShared(buffer, syncFd.isValid() ? std::make_shared<FileDescriptor>(std::move(syncFd)) : nullptr, false, frame);
}

bool EglGbmLayer::importScanoutBufferShared(GraphicsBuffer *buffer, std::shared_ptr<FileDescriptor> syncFd, bool alreadyReadable, const std::shared_ptr<OutputFrame> &frame)
{
    if (!alreadyReadable && !DrmFramebuffer::commitsWaitForReadFence(gpu()) && syncFd && syncFd->isValid() && !syncFd->isReadable()) {
        return false;
    }
    m_scanoutBuffer = gpu()->importBuffer(buffer, std::move(syncFd), alreadyReadable);
    if (m_scanoutBuffer) {
        m_surface.forgetDamage(); // TODO: Use absolute frame sequence numbers for indexing the DamageJournal. It's more flexible and less error-prone
    }
    return m_scanoutBuffer != nullptr;
}

SurfaceItem *EglGbmLayer::presentedDirectScanoutItem() const
{
    return m_scanoutBuffer ? m_scanoutCandidate.data() : nullptr;
}

std::shared_ptr<DrmFramebuffer> EglGbmLayer::currentBuffer() const
{
    return m_scanoutBuffer ? m_scanoutBuffer : m_surface.currentBuffer();
}

void EglGbmLayer::releaseBuffers()
{
    m_scanoutBuffer.reset();
    m_surface.destroyResources();
}

}
