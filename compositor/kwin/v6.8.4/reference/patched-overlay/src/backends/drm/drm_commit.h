/*
    KWin - the KDE window manager
    This file is part of the KDE project.

    SPDX-FileCopyrightText: 2023 Xaver Hugl <xaver.hugl@gmail.com>

    SPDX-License-Identifier: GPL-2.0-or-later
*/
#pragma once

#include <memory>
#include <optional>
#include <xf86drmMode.h>

#include <QHash>
#include <QVarLengthArray>
#include <chrono>
#include <utility>
#include <vector>

#include "core/backendoutput.h"
#include "core/renderloop.h"
#include "drm_pointer.h"
#include "drm_property.h"

namespace KWin
{

class DrmBlob;
class DrmConnector;
class DrmConnectorMode;
class DrmCrtc;
class DrmFramebuffer;
class DrmGpu;
class DrmPlane;
class DrmProperty;
class DrmPipeline;
class OutputFrame;

class DrmCommit
{
public:
    virtual ~DrmCommit();

    DrmGpu *gpu() const;
    virtual void pageFlipped(std::chrono::nanoseconds timestamp) = 0;
    void setDefunct();

    static DrmCommit *take(uintptr_t id);

    static std::expected<void, OutputError> errnoToError();

protected:
    DrmCommit(DrmGpu *gpu);
    DrmCommit(const DrmCommit &other);

    uintptr_t registerPageflip();
    void unregisterPageflip();

    DrmGpu *const m_gpu;
    bool m_defunct = false;

private:
    std::optional<uintptr_t> m_id;
};

class DrmAtomicCommit : public DrmCommit
{
public:
    explicit DrmAtomicCommit(DrmGpu *gpu, const QList<DrmPipeline *> &pipelines = {});
    explicit DrmAtomicCommit(DrmGpu *gpu, DrmPipeline *pipeline);
    explicit DrmAtomicCommit(const DrmAtomicCommit &copy) = default;

    void addProperty(const DrmProperty &prop, uint64_t value);
    template<typename T>
    void addEnum(const DrmEnumProperty<T> &prop, T enumValue)
    {
        addProperty(prop, prop.valueForEnum(enumValue));
    }
    void addBlob(const DrmProperty &prop, const std::shared_ptr<DrmBlob> &blob);
    void addBuffer(DrmPlane *plane, const std::shared_ptr<DrmFramebuffer> &buffer, const std::shared_ptr<OutputFrame> &frame);
    void setVrr(DrmCrtc *crtc, bool vrr);
    void setPresentationMode(PresentationMode mode);
    /**
     * @returns the mode of the frame this commit presents, if it presents one.
     *          A cursor move doesn't
     */
    std::optional<PresentationMode> presentationMode() const;
    /**
     * Turns Async into VSync and AdaptiveAsync into AdaptiveSync, for a commit
     * that holds changes the kernel rejects in an async commit
     */
    void disallowTearing();

    std::expected<void, OutputError> test();
    std::expected<void, OutputError> testAllowModeset();
    std::expected<void, OutputError> commit();
    std::expected<void, OutputError> commitModeset();

    void pageFlipped(std::chrono::nanoseconds timestamp) override;

    bool areBuffersReadable() const;
    bool areBuffersAlreadyReadable() const;
    bool canSubmitWithNvidiaInFence() const;
    void setUseNvidiaInFence(bool use);
    bool useNvidiaInFence() const;
    /**
     * Adds the buffers that aren't readable yet, so the caller can wait for
     * them while it holds a reference.
     */
    void addUnreadableBuffers(std::vector<std::shared_ptr<DrmFramebuffer>> &buffers) const;
    void setDeadline(std::chrono::steady_clock::time_point deadline);
    /**
     * When the last buffer fence of this commit signaled, if any has one.
     */
    std::optional<std::chrono::nanoseconds> buffersReadyTime() const;
    std::optional<bool> isVrr() const;
    const QVarLengthArray<DrmPlane *, 4> &modifiedPlanes() const;

    void merge(DrmAtomicCommit *onTop);
    /**
     * Merges a commit from the queue of DrmCommitThread, where DrmPipeline::present
     * decided for each commit whether it may tear. The presentation mode of onTop
     * replaces the one of this commit, and the result only tears if both commits do
     */
    void mergeQueued(DrmAtomicCommit *onTop);

    void setAllowedVrrDelay(std::optional<std::chrono::nanoseconds> allowedDelay);
    std::optional<std::chrono::nanoseconds> allowedVrrDelay() const;

    static constexpr std::chrono::nanoseconds s_defaultPageflipSlop = std::chrono::microseconds(500);

    std::optional<std::chrono::steady_clock::time_point> targetPageflipTime() const;
    /**
     * The earliest commit thread target at which isReadyFor() no longer waits
     * for this commit's own target time.
     */
    std::optional<std::chrono::steady_clock::time_point> earliestReadyTarget(std::chrono::nanoseconds slop = s_defaultPageflipSlop) const;
    bool isTargetTimeReached(std::chrono::steady_clock::time_point pageflipTarget, std::chrono::nanoseconds slop = s_defaultPageflipSlop) const;
    bool isReadyFor(std::chrono::steady_clock::time_point pageflipTarget, std::chrono::nanoseconds slop = s_defaultPageflipSlop) const;
    bool isTearing() const;

    /**
     * NOTE if this is called multiple times, the pageflip event is only submitted
     *      to the last crtc
     */
    void requestPageflipEvent(uint32_t crtcId);

private:
    struct ObjectProperties
    {
        uint32_t objectId = 0;
        QVarLengthArray<std::pair<uint32_t, uint64_t>, 16> properties;
    };

    void setPropertyRaw(uint32_t objectId, uint32_t propId, uint64_t value);
    void insertModifiedPlane(DrmPlane *plane);
    std::expected<void, OutputError> doCommit(uint32_t flags);

    QVarLengthArray<DrmPipeline *, 2> m_pipelines;
    std::optional<std::chrono::steady_clock::time_point> m_targetPageflipTime;
    std::optional<std::chrono::nanoseconds> m_allowedVrrDelay;
    QVarLengthArray<std::pair<const DrmProperty *, std::shared_ptr<DrmBlob>>, 8> m_blobs;
    QVarLengthArray<std::pair<DrmPlane *, std::shared_ptr<DrmFramebuffer>>, 4> m_buffers;
    QVarLengthArray<std::pair<DrmPlane *, std::shared_ptr<OutputFrame>>, 4> m_frames;
    QVarLengthArray<DrmPlane *, 4> m_planes;
    std::optional<bool> m_vrr;
    QVarLengthArray<ObjectProperties, 4> m_properties;
    bool m_modeset = false;
    bool m_useNvidiaInFence = false;
    std::optional<uint32_t> m_crtc;
    std::optional<PresentationMode> m_mode;
};

class DrmLegacyCommit : public DrmCommit
{
public:
    DrmLegacyCommit(DrmPipeline *pipeline, const std::shared_ptr<DrmFramebuffer> &buffer, const std::shared_ptr<OutputFrame> &frame);

    bool doModeset(DrmConnector *connector, DrmConnectorMode *mode);
    bool doPageflip(PresentationMode mode);
    void pageFlipped(std::chrono::nanoseconds timestamp) override;

private:
    DrmPipeline *const m_pipeline;
    DrmCrtc *const m_crtc;
    const std::shared_ptr<DrmFramebuffer> m_buffer;
    std::shared_ptr<OutputFrame> m_frame;
    PresentationMode m_mode = PresentationMode::VSync;
};

}
