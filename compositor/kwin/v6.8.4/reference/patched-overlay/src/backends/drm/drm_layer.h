/*
    KWin - the KDE window manager
    This file is part of the KDE project.

    SPDX-FileCopyrightText: 2022 Xaver Hugl <xaver.hugl@gmail.com>

    SPDX-License-Identifier: GPL-2.0-or-later
*/
#pragma once
#include "core/colorpipeline.h"
#include "core/outputlayer.h"
#include "drm_plane.h"

#include <memory>
#include <optional>

namespace KWin
{

class SurfaceItem;
class DrmFramebuffer;
class GLTexture;
class DrmPipeline;
class DrmOutput;

class DrmOutputLayer : public OutputLayer
{
public:
    explicit DrmOutputLayer(BackendOutput *output, OutputLayerType type);
    explicit DrmOutputLayer(BackendOutput *output, OutputLayerType type, int zpos, int minZpos, int maxZpos);
    virtual ~DrmOutputLayer();
};

class DrmPipelineLayer : public DrmOutputLayer
{
public:
    explicit DrmPipelineLayer(DrmPlane *plane);
    explicit DrmPipelineLayer(DrmPlane::TypeIndex type);

    FormatModifierMap supportedDrmFormats() const override;
    QList<QSize> recommendedSizes() const override;
    FormatModifierMap supportedAsyncDrmFormats() const override;
    bool supportsDrmFormat(uint32_t format, uint64_t modifier, bool async = false) const override;
    bool needsDisableCommit() const override;

    struct CachedColorPipelineMatch
    {
        uint64_t pipelineId = 0;
        DrmPlane *plane = nullptr;
        DrmColorOp *colorOp = nullptr;
        DrmAbstractColorOp *vendorOp = nullptr;
        bool matched = false;
    };
    const CachedColorPipelineMatch &cachedColorMatch() const
    {
        return m_cachedColorMatch;
    }
    void setCachedColorMatch(const CachedColorPipelineMatch &match)
    {
        m_cachedColorMatch = match;
    }

    virtual std::shared_ptr<DrmFramebuffer> currentBuffer() const = 0;

    DrmPlane *plane() const;

protected:
    DrmPipeline *pipeline() const;
    DrmGpu *gpu() const;
    DrmOutput *drmOutput() const;

    DrmPlane *m_plane = nullptr;
    CachedColorPipelineMatch m_cachedColorMatch;
};

}
