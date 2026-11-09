/*
    KWin - the KDE window manager
    This file is part of the KDE project.

    SPDX-FileCopyrightText: 2024 Xaver Hugl <xaver.hugl@gmail.com>

    SPDX-License-Identifier: GPL-2.0-or-later
*/
#pragma once
#include "core/colorpipeline.h"
#include "drm_object.h"

#include <QObject>
#include <deque>
#include <drm.h>
#include <memory>
#include <span>

namespace KWin
{

class DrmBlob;
class DrmProperty;
class DrmAtomicCommit;

class DrmAbstractColorOp
{
public:
    enum class Feature {
        Bypass = 1 << 0,
        MultipleOps = 1 << 1,
    };
    Q_DECLARE_FLAGS(Features, Feature);

    enum class Priority {
        Low = 0,
        Normal = 1,
        High = 2,
    };

    explicit DrmAbstractColorOp(DrmAbstractColorOp *next, Features features, const QString &name);
    virtual ~DrmAbstractColorOp();

    /**
     * Attempts to match the color pipeline to this chain of hardware operations
     */
    bool matchPipeline(DrmAtomicCommit *commit, const ColorPipeline &pipeline);
    bool matchPipeline(DrmGpu *gpu, const ColorPipeline &pipeline);
    /**
     * @returns whether matching @p pipeline needed the inverse of a non-bypassable
     *          hardware operation to be programmed elsewhere in the chain
     */
    bool compensatesNonBypassable(const ColorPipeline &pipeline) const;

    virtual std::optional<Priority> colorOpPreference(const ColorOp::Operation &op) = 0;
    /**
     * @returns whether or not it makes sense to input or output values
     *          of the given colorspace type with this hardware operation
     */
    virtual bool canBeInputOrOutput(ColorspaceType type) const;
    virtual void program(DrmAtomicCommit *commit, const std::deque<ColorOp::Operation> &operations) = 0;
    virtual void bypass(DrmAtomicCommit *commit) = 0;
    struct Scaling
    {
        ColorOp::Operation scaling;
        ColorOp inverse;
    };
    /**
     * @returns the scaling that needs to be applied in order for this hardware
     *          block to be able to input values described by the ColorOp without
     *          clipping or visible banding.
     *          "scaling" needs to be applied as the first step in this hardware op,
     *          and "inverse" needs to be applied as the last step in the previous
     *          hardware op.
     *
     * @arg nextOperation is the color operation you want to apply in this
     *      hardware block. Its input colorspace type and input value range
     *      determine which scaling (if any) needs to be applied
     */
    virtual std::optional<Scaling> inputScaling(const ColorOp &nextOperation) const;
    /**
     * @returns the scaling that needs to be applied in order for this hardware
     *          block to be able to output values described by the ColorOp without
     *          clipping or visible banding.
     *          "scaling" needs to be applied as the last step in this hardware op,
     *          and "inverse" needs to be applied as the first step in the next
     *          hardware op
     *
     * @arg lastAppliedOp is the last color operation that was applied on color values,
     *      either in this hardware block or a previous one. Its output colorspace type
     *      and output value range determine which scaling (if any) needs to be applied
     */
    virtual std::optional<Scaling> outputScaling(const ColorOp &lastAppliedOp) const;

    /**
     * @returns a mandatory operation and its inverse for effectively bypassing
     *          this colorop before @p nextOperation. The mandatory operation is
     *          programmed in this colorop and the inverse is applied later.
     */
    virtual std::optional<Scaling> bypassScaling(const ColorOp &nextOperation) const;
    /**
     * @returns a mandatory operation and its inverse for effectively bypassing
     *          this colorop after @p lastAppliedOp. The inverse is applied in an
     *          earlier colorop and the mandatory operation is programmed here.
     */
    virtual std::optional<Scaling> bypassOutputScaling(const ColorOp &lastAppliedOp) const;

    DrmAbstractColorOp *next() const;
    bool canBypass() const;
    bool supportsMultipleOps() const;
    QString name() const;

protected:
    DrmAbstractColorOp *const m_next;
    const Features m_features;
    const QString m_name;

    std::optional<ColorPipeline> m_cachedPipeline;
    bool m_cachedPipelineCompensated = false;
    std::optional<ColorPipeline> m_cachedPipelineFail;
    std::unique_ptr<DrmAtomicCommit> m_cache;
};

enum class Lut1DInterpolation {
    Linear,
};

class DrmLutColorOp16 : public DrmAbstractColorOp
{
public:
    explicit DrmLutColorOp16(DrmAbstractColorOp *next, DrmProperty *prop, DrmEnumProperty<Lut1DInterpolation> *interpolation, uint32_t maxSize, DrmProperty *bypass);

    std::optional<Priority> colorOpPreference(const ColorOp::Operation &op) override;
    void program(DrmAtomicCommit *commit, const std::deque<ColorOp::Operation> &operations) override;
    void bypass(DrmAtomicCommit *commit) override;
    std::optional<Scaling> inputScaling(const ColorOp &op) const override;
    std::optional<Scaling> outputScaling(const ColorOp &op) const override;

protected:
    /**
     * @returns the input value the hardware feeds into entry @p index
     */
    virtual double sampleInput(uint32_t index) const;

    const uint32_t m_maxSize;

private:
    DrmProperty *const m_prop;
    DrmProperty *const m_bypass;
    DrmEnumProperty<Lut1DInterpolation> *const m_interpolationMode;
    QList<drm_color_lut> m_components;
};

/**
 * The values of the NV_CRTC_REGAMMA_TF property, in its enum order
 */
enum class NvidiaRegammaTransferFunction : uint64_t {
    Linear,
    PQ,
    Default,
};

struct NvidiaOutputLutConfig
{
    NvidiaRegammaTransferFunction transferFunction;
    /**
     * the hardware divides its input by this value before the transfer function
     */
    double divisor;
};

/**
 * @returns how the NVIDIA output LUT should be set up for @p operations.
 *          When they scale linear light and then encode it with PQ, the
 *          hardware PQ curve is used and the divisor absorbs the scaling, so
 *          that the LUT after the curve stays close to identity.
 */
NvidiaOutputLutConfig nvidiaOutputLutConfig(const std::deque<ColorOp::Operation> &operations);

/**
 * @returns the input value of blending that the NVIDIA hardware maps onto
 *          LUT entry @p index, out of @p size entries, for @p config
 */
double nvidiaOutputLutSample(const NvidiaOutputLutConfig &config, uint32_t index, uint32_t size);

/**
 * The NVIDIA output LUT, programmed with the vendor CRTC properties: the
 * input is divided by NV_CRTC_REGAMMA_DIVISOR, encoded with the curve
 * selected by NV_CRTC_REGAMMA_TF, and then looked up in NV_CRTC_REGAMMA_LUT.
 * The PQ curve is a logarithmically spaced table, so it encodes linear light
 * precisely even near black, where a uniformly spaced LUT can't. The legacy
 * GAMMA_LUT feeds the same hardware and is ignored by the driver whenever a
 * transfer function or divisor is set, so it must not be used alongside.
 */
class NvidiaOutputLutColorOp : public DrmLutColorOp16
{
public:
    explicit NvidiaOutputLutColorOp(DrmAbstractColorOp *next, DrmEnumProperty<NvidiaRegammaTransferFunction> *transferFunction, DrmProperty *divisor, DrmProperty *lut, uint32_t lutSize);

    std::optional<Priority> colorOpPreference(const ColorOp::Operation &op) override;
    void program(DrmAtomicCommit *commit, const std::deque<ColorOp::Operation> &operations) override;
    void bypass(DrmAtomicCommit *commit) override;

protected:
    double sampleInput(uint32_t index) const override;

private:
    DrmEnumProperty<NvidiaRegammaTransferFunction> *const m_transferFunction;
    DrmProperty *const m_divisor;
    NvidiaOutputLutConfig m_config;
};

// TODO replace with drm_color_lut_32 once we can rely on it
struct LutComponent32
{
    uint32_t red;
    uint32_t green;
    uint32_t blue;
    uint32_t reserved;
};

class DrmLutColorOp32 : public DrmAbstractColorOp
{
public:
    explicit DrmLutColorOp32(DrmAbstractColorOp *next, DrmProperty *prop, DrmEnumProperty<Lut1DInterpolation> *interpolation, uint32_t maxSize, DrmProperty *bypass);

    std::optional<Priority> colorOpPreference(const ColorOp::Operation &op) override;
    void program(DrmAtomicCommit *commit, const std::deque<ColorOp::Operation> &operations) override;
    void bypass(DrmAtomicCommit *commit) override;
    std::optional<Scaling> inputScaling(const ColorOp &op) const override;
    std::optional<Scaling> outputScaling(const ColorOp &op) const override;

private:
    DrmProperty *const m_prop;
    DrmProperty *const m_bypass;
    DrmEnumProperty<Lut1DInterpolation> *const m_interpolationMode;
    const uint32_t m_maxSize;
    QList<LutComponent32> m_components;
};

class LegacyMatrixColorOp : public DrmAbstractColorOp
{
public:
    explicit LegacyMatrixColorOp(DrmAbstractColorOp *next, DrmProperty *prop);

    std::optional<Priority> colorOpPreference(const ColorOp::Operation &op) override;
    void program(DrmAtomicCommit *commit, const std::deque<ColorOp::Operation> &operations) override;
    void bypass(DrmAtomicCommit *commit) override;

private:
    DrmProperty *const m_prop;
};

class Matrix3x4ColorOp : public DrmAbstractColorOp
{
public:
    explicit Matrix3x4ColorOp(DrmAbstractColorOp *next, DrmProperty *prop, DrmProperty *bypass);

    std::optional<Priority> colorOpPreference(const ColorOp::Operation &op) override;
    void program(DrmAtomicCommit *commit, const std::deque<ColorOp::Operation> &operations) override;
    void bypass(DrmAtomicCommit *commit) override;

private:
    DrmProperty *const m_prop;
    DrmProperty *const m_bypass;
};

class UnknownColorOp : public DrmAbstractColorOp
{
public:
    explicit UnknownColorOp(DrmAbstractColorOp *next, DrmProperty *bypass);

    std::optional<Priority> colorOpPreference(const ColorOp::Operation &op) override;
    void program(DrmAtomicCommit *commit, const std::deque<ColorOp::Operation> &operations) override;
    void bypass(DrmAtomicCommit *commit) override;

private:
    DrmProperty *const m_bypass;
};

enum class Lut3DInterpolation {
    Tetrahedral = 0,
};

class DrmLut3DColorOp : public DrmAbstractColorOp
{
public:
    explicit DrmLut3DColorOp(DrmAbstractColorOp *next, DrmProperty *value, DrmProperty *bypass, size_t size, DrmEnumProperty<Lut3DInterpolation> *interpolation);

    std::optional<Priority> colorOpPreference(const ColorOp::Operation &op) override;
    bool canBeInputOrOutput(ColorspaceType type) const override;
    void program(DrmAtomicCommit *commit, const std::deque<ColorOp::Operation> &operations) override;
    void bypass(DrmAtomicCommit *commit) override;
    std::optional<Scaling> inputScaling(const ColorOp &op) const override;
    std::optional<Scaling> outputScaling(const ColorOp &op) const override;

private:
    DrmProperty *const m_value;
    DrmProperty *const m_bypass;
    const size_t m_size;
    DrmEnumProperty<Lut3DInterpolation> *const m_interpolation;
    QList<LutComponent32> m_components;
};

class DrmMultiplier : public DrmAbstractColorOp
{
public:
    explicit DrmMultiplier(DrmAbstractColorOp *next, DrmProperty *value, DrmProperty *bypass);

    std::optional<Priority> colorOpPreference(const ColorOp::Operation &op) override;
    void program(DrmAtomicCommit *commit, const std::deque<ColorOp::Operation> &operations) override;
    void bypass(DrmAtomicCommit *commit) override;
    std::optional<Scaling> inputScaling(const ColorOp &op) const override;
    std::optional<Scaling> outputScaling(const ColorOp &op) const override;

private:
    DrmProperty *const m_value;
    DrmProperty *const m_bypass;
};

enum class Named1DLutType {
    sRGB,
    sRGB_Inverse,
    PQ_125,
    PQ_125_Inverse,
    gamma22,
    gamma22_Inverse,
};

class DrmNamed1DLut : public DrmAbstractColorOp
{
public:
    explicit DrmNamed1DLut(DrmAbstractColorOp *next, DrmEnumProperty<Named1DLutType> *value, DrmProperty *bypass);

    std::optional<Priority> colorOpPreference(const ColorOp::Operation &op) override;
    void program(DrmAtomicCommit *commit, const std::deque<ColorOp::Operation> &operations) override;
    void bypass(DrmAtomicCommit *commit) override;
    std::optional<Scaling> inputScaling(const ColorOp &op) const override;
    std::optional<Scaling> outputScaling(const ColorOp &op) const override;
    std::optional<Scaling> bypassScaling(const ColorOp &nextOperation) const override;
    std::optional<Scaling> bypassOutputScaling(const ColorOp &lastAppliedOp) const override;

private:
    std::optional<Named1DLutType> getType(const ColorOp::Operation &op) const;
    double transferFunctionScale(TransferFunction::Type type) const;

    DrmEnumProperty<Named1DLutType> *const m_value;
    DrmProperty *const m_bypass;
};

enum class FixedMatrixType {
    YCbCr601Full,
    YCbCr601Limited,
    YCbCr709Full,
    YCbCr709Limited,
    YCbCr2020Full,
    YCbCr2020Limited,
};

class FixedMatrix : public DrmAbstractColorOp
{
public:
    explicit FixedMatrix(DrmAbstractColorOp *next, DrmEnumProperty<FixedMatrixType> *value, DrmProperty *bypass);

    std::optional<Priority> colorOpPreference(const ColorOp::Operation &op) override;
    void program(DrmAtomicCommit *commit, const std::deque<ColorOp::Operation> &operations) override;
    void bypass(DrmAtomicCommit *commit) override;

private:
    DrmEnumProperty<FixedMatrixType> *const m_value;
    DrmProperty *const m_bypass;
};

class DrmColorOp : public DrmObject
{
public:
    explicit DrmColorOp(DrmGpu *gpu, uint32_t objectId);

    bool init();
    void disable(DrmAtomicCommit *commit) override;
    bool updateProperties() override;

    DrmAbstractColorOp *colorOp() const;

private:
    enum class Type : uint64_t {
        Lut1D,
        Matrix3x4,
        Lut3D,
        Multiplier,
        NamedLut1D,
        FixedMatrix,
    };
    DrmProperty m_next;
    DrmEnumProperty<Type> m_type;
    DrmProperty m_data;
    DrmProperty m_size;
    DrmProperty m_bypass;
    DrmProperty m_multiplier;
    DrmEnumProperty<Named1DLutType> m_1dNamedLutType;
    DrmEnumProperty<Lut1DInterpolation> m_lut1dInterpolation;
    DrmEnumProperty<Lut3DInterpolation> m_lut3dInterpolation;
    DrmEnumProperty<FixedMatrixType> m_fixedMatrixType;
    std::unique_ptr<DrmAbstractColorOp> m_op;
    std::unique_ptr<DrmColorOp> m_nextOp;
};

}
