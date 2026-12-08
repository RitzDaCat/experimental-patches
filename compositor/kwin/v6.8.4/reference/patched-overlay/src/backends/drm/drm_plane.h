/*
    KWin - the KDE window manager
    This file is part of the KDE project.

    SPDX-FileCopyrightText: 2016 Roman Gilg <subdiff@gmail.com>
    SPDX-FileCopyrightText: 2022 Xaver Hugl <xaver.hugl@gmail.com>

    SPDX-License-Identifier: GPL-2.0-or-later
*/
#pragma once

#include "core/drm_formats.h"
#include "core/output.h"
#include "drm_colorop.h"
#include "drm_object.h"

#include <QMap>
#include <QPoint>
#include <QSize>
#include <deque>
#include <memory>
#include <qobjectdefs.h>

namespace KWin
{

class DrmFramebuffer;
class DrmFramebufferData;
class DrmCrtc;

class DrmPlane : public DrmObject
{
    Q_GADGET

public:
    DrmPlane(DrmGpu *gpu, uint32_t planeId);

    bool init();

    bool updateProperties() override;
    void disable(DrmAtomicCommit *commit) override;

    bool isCrtcSupported(int pipeIndex) const;
    uint32_t possibleCrtcs() const;
    FormatModifierMap lowBandwidthFormats() const;
    FormatModifierMap formats() const;
    FormatModifierMap tearingFormats() const;
    const FormatModifierMap &lowBandwidthFormatsRef() const
    {
        return m_lowBandwidthFormats;
    }
    const FormatModifierMap &formatsRef() const
    {
        return m_supportedFormats;
    }
    const FormatModifierMap &tearingFormatsRef() const
    {
        return m_supportedTearingFormats;
    }
    bool supportsTransformation(OutputTransform transform) const;

    std::shared_ptr<DrmFramebuffer> currentBuffer() const;
    void setCurrentBuffer(const std::shared_ptr<DrmFramebuffer> &b);
    void releaseCurrentBuffer();

    /**
     * Whether the last commit queued for this plane enables it. Main thread only
     */
    void setQueuedEnabled(bool enabled);
    /**
     * @returns whether disabling this plane changes nothing: it is off, and no queued
     *          commit enables it
     */
    bool isDisableNoop() const;

    void set(DrmAtomicCommit *commit, const Rect &src, const Rect &dst);

    QList<QSize> recommendedSizes() const;
    QList<DrmColorOp *> colorPipelines() const;
    QList<DrmAbstractColorOp *> vendorColorPipelines() const;
    const QList<DrmColorOp *> &colorPipelinesRef() const
    {
        return m_colorPipelines;
    }
    const QList<DrmAbstractColorOp *> &vendorColorPipelinesRef() const
    {
        return m_vendorColorPipelines;
    }
    bool hasVendorColorProperties() const;
    void bypassVendorColorPipeline(DrmAtomicCommit *commit);

    enum class TypeIndex : uint64_t {
        Overlay = 0,
        Primary = 1,
        Cursor = 2,
    };
    enum class Transformation : uint32_t {
        Rotate0 = 1 << 0,
        Rotate90 = 1 << 1,
        Rotate180 = 1 << 2,
        Rotate270 = 1 << 3,
        ReflectX = 1 << 4,
        ReflectY = 1 << 5,
    };
    Q_ENUM(Transformation)
    Q_DECLARE_FLAGS(Transformations, Transformation)
    static Transformations outputTransformToPlaneTransform(OutputTransform transform);
    enum class PixelBlendMode : uint64_t {
        None,
        PreMultiplied,
        Coverage,
    };
    enum class ColorEncoding : uint64_t {
        BT601_YCbCr,
        BT709_YCbCr,
        BT2020_YCbCr,
    };
    enum class ColorRange : uint64_t {
        Limited_YCbCr,
        Full_YCbCr,
    };

    DrmEnumProperty<TypeIndex> type;
    DrmProperty srcX;
    DrmProperty srcY;
    DrmProperty srcW;
    DrmProperty srcH;
    DrmProperty crtcX;
    DrmProperty crtcY;
    DrmProperty crtcW;
    DrmProperty crtcH;
    DrmProperty fbId;
    DrmProperty crtcId;
    DrmEnumProperty<Transformations> rotation;
    DrmProperty inFormats;
    DrmProperty alpha;
    DrmEnumProperty<PixelBlendMode> pixelBlendMode;
    DrmEnumProperty<ColorEncoding> colorEncoding;
    DrmEnumProperty<ColorRange> colorRange;
    DrmProperty vmHotspotX;
    DrmProperty vmHotspotY;
    DrmProperty inFenceFd;
    DrmProperty sizeHints;
    DrmProperty inFormatsForTearing;
    DrmProperty zpos;
    DrmProperty colorPipeline;
    DrmProperty fbDamage;
    DrmEnumProperty<NvidiaPlaneDegammaTransferFunction> nvidiaDegammaTf;
    DrmProperty nvidiaDegammaLut;
    DrmProperty nvidiaDegammaLutSize;
    DrmProperty nvidiaDegammaMultiplier;
    DrmProperty nvidiaLmsCtm;
    DrmProperty nvidiaLmsToItpCtm;
    DrmProperty nvidiaTmoLut;
    DrmProperty nvidiaTmoLutSize;
    DrmProperty nvidiaTmoSatCorrEnable;
    DrmProperty nvidiaItpToLmsCtm;
    DrmProperty nvidiaBlendCtm;

private:
    std::shared_ptr<DrmFramebuffer> m_current;
    // unknown until the first commit, so assume a queued commit enables the plane
    bool m_queuedEnabled = true;
    std::deque<std::shared_ptr<DrmFramebufferData>> m_lastBuffers;

    FormatModifierMap m_supportedFormats;
    FormatModifierMap m_lowBandwidthFormats;
    FormatModifierMap m_supportedTearingFormats;
    uint32_t m_possibleCrtcs = 0;
    QList<QSize> m_sizeHints;

    std::vector<std::unique_ptr<DrmColorOp>> m_colorPipelineObjects;
    QList<DrmColorOp *> m_colorPipelines;
    std::vector<std::unique_ptr<DrmAbstractColorOp>> m_vendorColorOps;
    QList<DrmAbstractColorOp *> m_vendorColorPipelines;
};

}

Q_DECLARE_OPERATORS_FOR_FLAGS(KWin::DrmPlane::Transformations)
