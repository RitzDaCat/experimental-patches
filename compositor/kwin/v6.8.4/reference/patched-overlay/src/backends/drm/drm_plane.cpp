/*
    KWin - the KDE window manager
    This file is part of the KDE project.

    SPDX-FileCopyrightText: 2016 Roman Gilg <subdiff@gmail.com>
    SPDX-FileCopyrightText: 2022 Xaver Hugl <xaver.hugl@gmail.com>

    SPDX-License-Identifier: GPL-2.0-or-later
*/
#include "drm_plane.h"

#include "config-kwin.h"

#include "core/drm_formats.h"
#include "core/latencyexperiment.h"
#include "drm_buffer.h"
#include "drm_commit.h"
#include "drm_gpu.h"
#include "drm_logging.h"
#include "drm_pointer.h"

#include <drm_fourcc.h>
#include <ranges>
#include <span>

namespace KWin
{

DrmPlane::DrmPlane(DrmGpu *gpu, uint32_t planeId)
    : DrmObject(gpu, planeId, DRM_MODE_OBJECT_PLANE)
    , type(this, QByteArrayLiteral("type"), {
                                                QByteArrayLiteral("Overlay"),
                                                QByteArrayLiteral("Primary"),
                                                QByteArrayLiteral("Cursor"),
                                            })
    , srcX(this, QByteArrayLiteral("SRC_X"))
    , srcY(this, QByteArrayLiteral("SRC_Y"))
    , srcW(this, QByteArrayLiteral("SRC_W"))
    , srcH(this, QByteArrayLiteral("SRC_H"))
    , crtcX(this, QByteArrayLiteral("CRTC_X"))
    , crtcY(this, QByteArrayLiteral("CRTC_Y"))
    , crtcW(this, QByteArrayLiteral("CRTC_W"))
    , crtcH(this, QByteArrayLiteral("CRTC_H"))
    , fbId(this, QByteArrayLiteral("FB_ID"))
    , crtcId(this, QByteArrayLiteral("CRTC_ID"))
    , rotation(this, QByteArrayLiteral("rotation"), {
                                                        QByteArrayLiteral("rotate-0"),
                                                        QByteArrayLiteral("rotate-90"),
                                                        QByteArrayLiteral("rotate-180"),
                                                        QByteArrayLiteral("rotate-270"),
                                                        QByteArrayLiteral("reflect-x"),
                                                        QByteArrayLiteral("reflect-y"),
                                                    })
    , inFormats(this, QByteArrayLiteral("IN_FORMATS"))
    , alpha(this, QByteArrayLiteral("alpha"))
    , pixelBlendMode(this, QByteArrayLiteral("pixel blend mode"), {
                                                                      QByteArrayLiteral("None"),
                                                                      QByteArrayLiteral("Pre-multiplied"),
                                                                      QByteArrayLiteral("Coverage"),
                                                                  })
    , colorEncoding(this, QByteArrayLiteral("COLOR_ENCODING"), {
                                                                   QByteArrayLiteral("ITU-R BT.601 YCbCr"),
                                                                   QByteArrayLiteral("ITU-R BT.709 YCbCr"),
                                                                   QByteArrayLiteral("ITU-R BT.2020 YCbCr"),
                                                               })
    , colorRange(this, QByteArrayLiteral("COLOR_RANGE"), {
                                                             QByteArrayLiteral("YCbCr limited range"),
                                                             QByteArrayLiteral("YCbCr full range"),
                                                         })
    , vmHotspotX(this, QByteArrayLiteral("HOTSPOT_X"))
    , vmHotspotY(this, QByteArrayLiteral("HOTSPOT_Y"))
    , inFenceFd(this, QByteArrayLiteral("IN_FENCE_FD"))
    , sizeHints(this, QByteArrayLiteral("SIZE_HINTS"))
    , inFormatsForTearing(this, QByteArrayLiteral("IN_FORMATS_ASYNC"))
    , zpos(this, QByteArrayLiteral("zpos"))
    , colorPipeline(this, QByteArrayLiteral("COLOR_PIPELINE"))
    , fbDamage(this, QByteArrayLiteral("FB_DAMAGE_CLIPS"))
    , nvidiaDegammaTf(this, QByteArrayLiteral("NV_PLANE_DEGAMMA_TF"), {
                                                                          QByteArrayLiteral("Linear"),
                                                                          QByteArrayLiteral("PQ (Perceptual Quantizer)"),
                                                                          QByteArrayLiteral("Default"),
                                                                      })
    , nvidiaDegammaLut(this, QByteArrayLiteral("NV_PLANE_DEGAMMA_LUT"))
    , nvidiaDegammaLutSize(this, QByteArrayLiteral("NV_PLANE_DEGAMMA_LUT_SIZE"))
    , nvidiaDegammaMultiplier(this, QByteArrayLiteral("NV_PLANE_DEGAMMA_MULTIPLIER"))
    , nvidiaLmsCtm(this, QByteArrayLiteral("NV_PLANE_LMS_CTM"))
    , nvidiaLmsToItpCtm(this, QByteArrayLiteral("NV_PLANE_LMS_TO_ITP_CTM"))
    , nvidiaTmoLut(this, QByteArrayLiteral("NV_PLANE_TMO_LUT"))
    , nvidiaTmoLutSize(this, QByteArrayLiteral("NV_PLANE_TMO_LUT_SIZE"))
    , nvidiaTmoSatCorrEnable(this, QByteArrayLiteral("NV_PLANE_TMO_SAT_CORR_ENABLE"))
    , nvidiaItpToLmsCtm(this, QByteArrayLiteral("NV_PLANE_ITP_TO_LMS_CTM"))
    , nvidiaBlendCtm(this, QByteArrayLiteral("NV_PLANE_BLEND_CTM"))
{
}

bool DrmPlane::init()
{
    return updateProperties();
}

bool DrmPlane::updateProperties()
{
    DrmUniquePtr<drmModePlane> p(drmModeGetPlane(gpu()->fd(), id()));
    if (!p) {
        qCWarning(KWIN_DRM) << "Failed to get kernel plane" << id();
        return false;
    }
    DrmPropertyList props = queryProperties();
    type.update(props);
    srcX.update(props);
    srcY.update(props);
    srcW.update(props);
    srcH.update(props);
    crtcX.update(props);
    crtcY.update(props);
    crtcW.update(props);
    crtcH.update(props);
    fbId.update(props);
    crtcId.update(props);
    rotation.update(props);
    inFormats.update(props);
    alpha.update(props);
    pixelBlendMode.update(props);
    colorEncoding.update(props);
    colorRange.update(props);
    vmHotspotX.update(props);
    vmHotspotY.update(props);
    inFenceFd.update(props);
    sizeHints.update(props);
    inFormatsForTearing.update(props);
    zpos.update(props);
    colorPipeline.update(props);
    fbDamage.update(props);
    nvidiaDegammaTf.update(props);
    nvidiaDegammaLut.update(props);
    nvidiaDegammaLutSize.update(props);
    nvidiaDegammaMultiplier.update(props);
    nvidiaLmsCtm.update(props);
    nvidiaLmsToItpCtm.update(props);
    nvidiaTmoLut.update(props);
    nvidiaTmoLutSize.update(props);
    nvidiaTmoSatCorrEnable.update(props);
    nvidiaItpToLmsCtm.update(props);
    nvidiaBlendCtm.update(props);

    if (!type.isValid() || !srcX.isValid() || !srcY.isValid() || !srcW.isValid() || !srcH.isValid()
        || !crtcX.isValid() || !crtcY.isValid() || !crtcW.isValid() || !crtcH.isValid() || !fbId.isValid()) {
        qCWarning(KWIN_DRM) << "Failed to update the basic plane properties";
        return false;
    }

    m_possibleCrtcs = p->possible_crtcs;

    // read formats from blob if available and if modifiers are supported, and from the plane object if not
    m_supportedFormats.clear();
    if (inFormats.isValid() && inFormats.immutableBlob() && gpu()->addFB2ModifiersSupported()) {
        drmModeFormatModifierIterator iterator{};
        while (drmModeFormatModifierBlobIterNext(inFormats.immutableBlob(), &iterator)) {
            m_supportedFormats[iterator.fmt].insert(iterator.mod);
        }
    } else {
        // if we don't have modifier support, assume the cursor needs a linear buffer
        const ModifierList modifiers = {type.enumValue() == TypeIndex::Cursor ? DRM_FORMAT_MOD_LINEAR : DRM_FORMAT_MOD_INVALID};
        for (uint32_t i = 0; i < p->count_formats; i++) {
            m_supportedFormats.insert(p->formats[i], modifiers);
        }
        if (m_supportedFormats.isEmpty()) {
            qCWarning(KWIN_DRM) << "Driver doesn't advertise any formats for this plane. Falling back to XRGB8888 without explicit modifiers";
            m_supportedFormats.insert(DRM_FORMAT_XRGB8888, modifiers);
        }
    }
    m_lowBandwidthFormats.clear();
    for (auto it = m_supportedFormats.begin(); it != m_supportedFormats.end(); it++) {
        const auto info = FormatInfo::get(it.key());
        if (info && info->bitsPerPixel <= 32) {
            // Mesa usually picks the modifier with lowest bandwidth requirements,
            // so prefer implicit modifiers for low bandwidth if supported
            m_lowBandwidthFormats.insert(it.key(), {DRM_FORMAT_MOD_INVALID});
        }
    }

    m_sizeHints.clear();
    if (sizeHints.isValid() && sizeHints.immutableBlob()) {
        // TODO switch to drm_plane_size_hint once we require libdrm 2.4.122
        struct SizeHint
        {
            uint16_t width;
            uint16_t height;
        };
        std::span<SizeHint> hints(reinterpret_cast<SizeHint *>(sizeHints.immutableBlob()->data), sizeHints.immutableBlob()->length / sizeof(SizeHint));
        std::ranges::transform(hints, std::back_inserter(m_sizeHints), [](const SizeHint &hint) {
            return QSize(hint.width, hint.height);
        });
    }
    if (m_sizeHints.empty() && type.enumValue() == TypeIndex::Cursor) {
        m_sizeHints = {gpu()->cursorSize()};
    }

    if (inFormatsForTearing.isValid() && inFormatsForTearing.immutableBlob() && gpu()->addFB2ModifiersSupported()) {
        m_supportedTearingFormats.clear();
        drmModeFormatModifierIterator iterator{};
        while (drmModeFormatModifierBlobIterNext(inFormatsForTearing.immutableBlob(), &iterator)) {
            m_supportedTearingFormats[iterator.fmt].insert(iterator.mod);
        }
    } else {
        m_supportedTearingFormats = m_supportedFormats;
    }
    if (colorPipeline.isValid() && m_colorPipelineObjects.empty()) {
        const QList<uint64_t> possibleValues = colorPipeline.possibleEnumValues();
        for (const uint64_t value : possibleValues) {
            if (value == 0) {
                // 0 is bypass
                continue;
            }
            auto pipeline = std::make_unique<DrmColorOp>(gpu(), value);
            if (!pipeline->init()) {
                qCWarning(KWIN_DRM, "initializing color pipeline %lu failed!", value);
                continue;
            }
            QList<QString> opNames;
            auto op = pipeline->colorOp();
            while (op) {
                opNames.push_back(op->name());
                op = op->next();
            }
            qCDebug(KWIN_DRM) << "Initialized color pipeline" << opNames;
            m_colorPipelines.push_back(pipeline.get());
            m_colorPipelineObjects.push_back(std::move(pipeline));
        }
    }
    if (!colorPipeline.isValid() && m_vendorColorPipelines.isEmpty()
        && nvidiaDegammaTf.isValid()
        && nvidiaDegammaTf.hasEnum(NvidiaPlaneDegammaTransferFunction::Default)
        && nvidiaDegammaLut.isValid()
        && nvidiaDegammaLutSize.isValid()
        && nvidiaDegammaLutSize.value() > 1
        && nvidiaDegammaMultiplier.isValid()
        && nvidiaBlendCtm.isValid()) {
        const bool hasTmo = nvidiaLmsCtm.isValid()
            && nvidiaLmsToItpCtm.isValid()
            && nvidiaTmoLut.isValid()
            && nvidiaTmoLutSize.isValid()
            && nvidiaTmoLutSize.value() >= 128
            && nvidiaItpToLmsCtm.isValid();

        // Pipeline 0 (Vendor FP Lite): matrix-only with ILUT and TMO forced into bypass,
        // so linear FP16 surfaces never trigger ILUT/TMO surface creation and transitioning
        // away from SDR or tone-mapped HDR clears stale hardware state atomically.
        auto fpClamp = std::make_unique<NvidiaVendorOutputClampOp>(nullptr);
        auto fpBlend = std::make_unique<NvidiaVendorMatrix3x4ColorOp>(fpClamp.get(), &nvidiaBlendCtm);
        DrmAbstractColorOp *fpMid = fpBlend.get();
        if (hasTmo) {
            auto fpTmoBypass = std::make_unique<NvidiaVendorTmoBypassOp>(fpMid, &nvidiaLmsCtm, &nvidiaLmsToItpCtm, &nvidiaTmoLut, &nvidiaTmoSatCorrEnable, &nvidiaItpToLmsCtm);
            fpMid = fpTmoBypass.get();
            m_vendorColorOps.push_back(std::move(fpTmoBypass));
        }
        auto fpDegammaBypass = std::make_unique<NvidiaVendorDegammaBypassOp>(fpMid, &nvidiaDegammaTf, &nvidiaDegammaLut, &nvidiaDegammaMultiplier);
        DrmAbstractColorOp *const fpHead = fpDegammaBypass.get();
        m_vendorColorOps.push_back(std::move(fpClamp));
        m_vendorColorOps.push_back(std::move(fpBlend));
        m_vendorColorOps.push_back(std::move(fpDegammaBypass));

        // Pipeline 1 (Vendor Lite): optional PQ VSS degamma TF -> 1024-entry 16-bit
        // degamma LUT -> unsigned S31.32 multiplier -> TMO bypass -> 3x4 blend CTM -> head [0,1] clamp.
        auto liteClamp = std::make_unique<NvidiaVendorOutputClampOp>(nullptr);
        auto liteBlend = std::make_unique<NvidiaVendorMatrix3x4ColorOp>(liteClamp.get(), &nvidiaBlendCtm);
        DrmAbstractColorOp *liteMid = liteBlend.get();
        if (hasTmo) {
            auto liteTmoBypass = std::make_unique<NvidiaVendorTmoBypassOp>(liteMid, &nvidiaLmsCtm, &nvidiaLmsToItpCtm, &nvidiaTmoLut, &nvidiaTmoSatCorrEnable, &nvidiaItpToLmsCtm);
            liteMid = liteTmoBypass.get();
            m_vendorColorOps.push_back(std::move(liteTmoBypass));
        }
        auto liteMult = std::make_unique<NvidiaVendorMultiplierColorOp>(liteMid, &nvidiaDegammaMultiplier);
        auto liteLut = std::make_unique<DrmLutColorOp16>(liteMult.get(), &nvidiaDegammaLut, nullptr, nvidiaDegammaLutSize.value(), nullptr);
        auto liteTf = std::make_unique<NvidiaVendorDegammaTfColorOp>(liteLut.get(), &nvidiaDegammaTf);
        DrmAbstractColorOp *const liteHead = liteTf.get();
        m_vendorColorOps.push_back(std::move(liteClamp));
        m_vendorColorOps.push_back(std::move(liteBlend));
        m_vendorColorOps.push_back(std::move(liteMult));
        m_vendorColorOps.push_back(std::move(liteLut));
        m_vendorColorOps.push_back(std::move(liteTf));

        m_vendorColorPipelines = {fpHead, liteHead};

        if (hasTmo) {
            // Pipeline 2 (Vendor FP Full / ICtCp TMO): degamma bypass -> LMS CTM ->
            // CSC0LUT PQ125 inv -> LMS->ITP CTM (R<->G swap) -> single-channel TMO LUT ->
            // ITP->LMS CTM (R<->G swap) -> CSC1LUT PQ125 -> blend CTM -> head [0,1] clamp.
            auto fpFullClamp = std::make_unique<NvidiaVendorOutputClampOp>(nullptr);
            auto fpFullBlend = std::make_unique<NvidiaVendorMatrix3x4ColorOp>(fpFullClamp.get(), &nvidiaBlendCtm);
            auto fpFullPqEotf = std::make_unique<NvidiaVendorFixedPqCurveColorOp>(fpFullBlend.get(), false);
            auto fpFullItpToLms = std::make_unique<NvidiaVendorMatrix3x4ColorOp>(fpFullPqEotf.get(), &nvidiaItpToLmsCtm, NvidiaVendorMatrix3x4ColorOp::ChannelSwap::SwapInputRG);
            auto fpFullTmo = std::make_unique<NvidiaVendorTmoLutColorOp>(fpFullItpToLms.get(), &nvidiaTmoLut, &nvidiaTmoSatCorrEnable, nvidiaTmoLutSize.value());
            auto fpFullLmsToItp = std::make_unique<NvidiaVendorMatrix3x4ColorOp>(fpFullTmo.get(), &nvidiaLmsToItpCtm, NvidiaVendorMatrix3x4ColorOp::ChannelSwap::SwapOutputRG);
            auto fpFullPqInv = std::make_unique<NvidiaVendorFixedPqCurveColorOp>(fpFullLmsToItp.get(), true);
            auto fpFullLms = std::make_unique<NvidiaVendorMatrix3x4ColorOp>(fpFullPqInv.get(), &nvidiaLmsCtm);
            auto fpFullDegammaBypass = std::make_unique<NvidiaVendorDegammaBypassOp>(fpFullLms.get(), &nvidiaDegammaTf, &nvidiaDegammaLut, &nvidiaDegammaMultiplier);
            DrmAbstractColorOp *const fpFullHead = fpFullDegammaBypass.get();
            m_vendorColorOps.push_back(std::move(fpFullClamp));
            m_vendorColorOps.push_back(std::move(fpFullBlend));
            m_vendorColorOps.push_back(std::move(fpFullPqEotf));
            m_vendorColorOps.push_back(std::move(fpFullItpToLms));
            m_vendorColorOps.push_back(std::move(fpFullTmo));
            m_vendorColorOps.push_back(std::move(fpFullLmsToItp));
            m_vendorColorOps.push_back(std::move(fpFullPqInv));
            m_vendorColorOps.push_back(std::move(fpFullLms));
            m_vendorColorOps.push_back(std::move(fpFullDegammaBypass));

            // Pipeline 3 (Vendor Full / ICtCp TMO): full ILUT + ICtCp TMO chain for PQ/SDR sources.
            auto fullClamp = std::make_unique<NvidiaVendorOutputClampOp>(nullptr);
            auto fullBlend = std::make_unique<NvidiaVendorMatrix3x4ColorOp>(fullClamp.get(), &nvidiaBlendCtm);
            auto fullPqEotf = std::make_unique<NvidiaVendorFixedPqCurveColorOp>(fullBlend.get(), false);
            auto fullItpToLms = std::make_unique<NvidiaVendorMatrix3x4ColorOp>(fullPqEotf.get(), &nvidiaItpToLmsCtm, NvidiaVendorMatrix3x4ColorOp::ChannelSwap::SwapInputRG);
            auto fullTmo = std::make_unique<NvidiaVendorTmoLutColorOp>(fullItpToLms.get(), &nvidiaTmoLut, &nvidiaTmoSatCorrEnable, nvidiaTmoLutSize.value());
            auto fullLmsToItp = std::make_unique<NvidiaVendorMatrix3x4ColorOp>(fullTmo.get(), &nvidiaLmsToItpCtm, NvidiaVendorMatrix3x4ColorOp::ChannelSwap::SwapOutputRG);
            auto fullPqInv = std::make_unique<NvidiaVendorFixedPqCurveColorOp>(fullLmsToItp.get(), true);
            auto fullLms = std::make_unique<NvidiaVendorMatrix3x4ColorOp>(fullPqInv.get(), &nvidiaLmsCtm);
            auto fullMult = std::make_unique<NvidiaVendorMultiplierColorOp>(fullLms.get(), &nvidiaDegammaMultiplier);
            auto fullLut = std::make_unique<DrmLutColorOp16>(fullMult.get(), &nvidiaDegammaLut, nullptr, nvidiaDegammaLutSize.value(), nullptr);
            auto fullTf = std::make_unique<NvidiaVendorDegammaTfColorOp>(fullLut.get(), &nvidiaDegammaTf);
            DrmAbstractColorOp *const fullHead = fullTf.get();
            m_vendorColorOps.push_back(std::move(fullClamp));
            m_vendorColorOps.push_back(std::move(fullBlend));
            m_vendorColorOps.push_back(std::move(fullPqEotf));
            m_vendorColorOps.push_back(std::move(fullItpToLms));
            m_vendorColorOps.push_back(std::move(fullTmo));
            m_vendorColorOps.push_back(std::move(fullLmsToItp));
            m_vendorColorOps.push_back(std::move(fullPqInv));
            m_vendorColorOps.push_back(std::move(fullLms));
            m_vendorColorOps.push_back(std::move(fullMult));
            m_vendorColorOps.push_back(std::move(fullLut));
            m_vendorColorOps.push_back(std::move(fullTf));

            m_vendorColorPipelines.push_back(fpFullHead);
            m_vendorColorPipelines.push_back(fullHead);
        }
    }
    return true;
}

void DrmPlane::set(DrmAtomicCommit *commit, const Rect &src, const Rect &dst)
{
    // Src* are in 16.16 fixed point format
    commit->addProperty(srcX, src.x() << 16);
    commit->addProperty(srcY, src.y() << 16);
    commit->addProperty(srcW, src.width() << 16);
    commit->addProperty(srcH, src.height() << 16);
    commit->addProperty(crtcX, dst.x());
    commit->addProperty(crtcY, dst.y());
    commit->addProperty(crtcW, dst.width());
    commit->addProperty(crtcH, dst.height());
}

bool DrmPlane::isCrtcSupported(int pipeIndex) const
{
    return (m_possibleCrtcs & (1 << pipeIndex));
}

uint32_t DrmPlane::possibleCrtcs() const
{
    return m_possibleCrtcs;
}

FormatModifierMap DrmPlane::lowBandwidthFormats() const
{
    return m_lowBandwidthFormats;
}

FormatModifierMap DrmPlane::formats() const
{
    return m_supportedFormats;
}

FormatModifierMap DrmPlane::tearingFormats() const
{
    return m_supportedTearingFormats;
}

std::shared_ptr<DrmFramebuffer> DrmPlane::currentBuffer() const
{
    return m_current;
}

void DrmPlane::setCurrentBuffer(const std::shared_ptr<DrmFramebuffer> &b)
{
    if (m_current == b) {
        return;
    }

    m_current = b;
    if (b) {
        m_lastBuffers.push_front(b->data());
        m_lastBuffers.resize(4);
    } else {
        m_lastBuffers.clear();
    }
}

void DrmPlane::disable(DrmAtomicCommit *commit)
{
    commit->addProperty(crtcId, 0);
    commit->addBuffer(this, nullptr, nullptr);
    if (!colorPipeline.isValid() && hasVendorColorProperties()) {
        bypassVendorColorPipeline(commit);
    }
}

void DrmPlane::setQueuedEnabled(bool enabled)
{
    m_queuedEnabled = enabled;
}

bool DrmPlane::isDisableNoop() const
{
    // m_current only follows page flips. A commit that enables the plane can still be
    // in the queue, and a dropped commit that disables it leaves the plane on
    return !m_queuedEnabled && !m_current;
}

void DrmPlane::releaseCurrentBuffer()
{
    if (m_current) {
        m_current->releaseBuffer();
    }
}

DrmPlane::Transformations DrmPlane::outputTransformToPlaneTransform(OutputTransform transform)
{
    // note that drm transformations are counter clockwise
    switch (transform.kind()) {
    case OutputTransform::Kind::Normal:
        return Transformation::Rotate0;
    case OutputTransform::Kind::Rotate90:
        return Transformation::Rotate270;
    case OutputTransform::Kind::Rotate180:
        return Transformation::Rotate180;
    case OutputTransform::Kind::Rotate270:
        return Transformation::Rotate90;
    case OutputTransform::Kind::FlipY:
        return Transformation::Rotate0 | Transformation::ReflectY;
    case OutputTransform::Kind::FlipY90:
        return Transformation::Rotate270 | Transformation::ReflectY;
    case OutputTransform::Kind::FlipY180:
        return Transformation::Rotate180 | Transformation::ReflectY;
    case OutputTransform::Kind::FlipY270:
        return Transformation::Rotate90 | Transformation::ReflectY;
    }
    Q_UNREACHABLE();
}

bool DrmPlane::supportsTransformation(OutputTransform transform) const
{
    return rotation.isValid() && rotation.hasEnum(outputTransformToPlaneTransform(transform));
}

QList<QSize> DrmPlane::recommendedSizes() const
{
    return m_sizeHints;
}

QList<DrmColorOp *> DrmPlane::colorPipelines() const
{
    return m_colorPipelines;
}

QList<DrmAbstractColorOp *> DrmPlane::vendorColorPipelines() const
{
    if (!LatencyExperiment::nvidiaOutputLut() || colorPipeline.isValid()) {
        return {};
    }
    return m_vendorColorPipelines;
}

bool DrmPlane::hasVendorColorProperties() const
{
    return !m_vendorColorPipelines.isEmpty();
}

void DrmPlane::bypassVendorColorPipeline(DrmAtomicCommit *commit)
{
    if (nvidiaDegammaTf.isValid() && nvidiaDegammaTf.hasEnum(NvidiaPlaneDegammaTransferFunction::Default)) {
        commit->addEnum(nvidiaDegammaTf, NvidiaPlaneDegammaTransferFunction::Default);
    }
    if (nvidiaDegammaLut.isValid()) {
        commit->addBlob(nvidiaDegammaLut, nullptr);
    }
    if (nvidiaDegammaMultiplier.isValid()) {
        commit->addProperty(nvidiaDegammaMultiplier, uint64_t(1ull << 32));
    }
    if (nvidiaLmsCtm.isValid()) {
        commit->addBlob(nvidiaLmsCtm, nullptr);
    }
    if (nvidiaLmsToItpCtm.isValid()) {
        commit->addBlob(nvidiaLmsToItpCtm, nullptr);
    }
    if (nvidiaTmoLut.isValid()) {
        commit->addBlob(nvidiaTmoLut, nullptr);
    }
    if (nvidiaTmoSatCorrEnable.isValid()) {
        commit->addProperty(nvidiaTmoSatCorrEnable, 0);
    }
    if (nvidiaItpToLmsCtm.isValid()) {
        commit->addBlob(nvidiaItpToLmsCtm, nullptr);
    }
    if (nvidiaBlendCtm.isValid()) {
        commit->addBlob(nvidiaBlendCtm, nullptr);
    }
}

}

#include "moc_drm_plane.cpp"
