/*
    KWin - the KDE window manager
    This file is part of the KDE project.

    SPDX-FileCopyrightText: 2023 Xaver Hugl <xaver.hugl@gmail.com>

    SPDX-License-Identifier: GPL-2.0-or-later
*/
#include "drm_commit.h"
#include "core/latencyexperiment.h"
#include "core/renderbackend.h"
#include "drm_blob.h"
#include "drm_buffer.h"
#include "drm_connector.h"
#include "drm_crtc.h"
#include "drm_gpu.h"
#include "drm_object.h"
#include "drm_plane.h"
#include "drm_property.h"

#include <QCoreApplication>
#include <QThread>
#include <algorithm>
#include <mutex>

using namespace std::chrono_literals;

namespace KWin
{

// IDs must not be reused when a DrmGpu is recreated on the same DRM file
// descriptor: the kernel can still deliver events from the previous GPU.
static uintptr_t s_nextCommitId = 1;
static std::mutex s_commitsMutex;
static QHash<uintptr_t, DrmCommit *> s_commits;

DrmCommit::DrmCommit(DrmGpu *gpu)
    : m_gpu(gpu)
{
}

DrmCommit::DrmCommit(const DrmCommit &other)
    : DrmCommit(other.m_gpu)
{
    m_defunct = other.m_defunct;
}

DrmCommit::~DrmCommit()
{
    Q_ASSERT(QThread::currentThread() == QCoreApplication::instance()->thread());
    if (m_id) {
        std::lock_guard lock(s_commitsMutex);
        s_commits.remove(*m_id);
    }
}

uintptr_t DrmCommit::registerPageflip()
{
    // Register before the ioctl: the pageflip event can arrive before it returns.
    std::lock_guard lock(s_commitsMutex);
    Q_ASSERT(!m_id);
    m_id = s_nextCommitId++;
    s_commits.emplace(*m_id, this);
    return *m_id;
}

void DrmCommit::unregisterPageflip()
{
    if (!m_id) {
        return;
    }
    std::lock_guard lock(s_commitsMutex);
    s_commits.remove(*m_id);
    m_id.reset();
}

DrmCommit *DrmCommit::take(uintptr_t id)
{
    std::lock_guard lock(s_commitsMutex);
    return s_commits.take(id);
}

DrmGpu *DrmCommit::gpu() const
{
    return m_gpu;
}

void DrmCommit::setDefunct()
{
    m_defunct = true;
}

std::expected<void, OutputError> DrmCommit::errnoToError()
{
    switch (errno) {
    case EBUSY:
        return std::unexpected(OutputError{
            .code = OutputErrorCode::InvalidApiUsage,
            .message = QStringLiteral("EBUSY"),
        });
    case EACCES:
        return std::unexpected(OutputError{
            .code = OutputErrorCode::NoPermission,
            .message = QStringLiteral("EACCESS"),
        });
    default:
        return std::unexpected(OutputError{
            .code = OutputErrorCode::Other,
            .message = QString::fromLatin1(strerror(errno)),
        });
    }
}

DrmAtomicCommit::DrmAtomicCommit(DrmGpu *gpu, const QList<DrmPipeline *> &pipelines)
    : DrmCommit(gpu)
{
    m_pipelines.reserve(pipelines.size());
    for (DrmPipeline *pipeline : pipelines) {
        m_pipelines.push_back(pipeline);
    }
}

DrmAtomicCommit::DrmAtomicCommit(DrmGpu *gpu, DrmPipeline *pipeline)
    : DrmCommit(gpu)
{
    if (pipeline) {
        m_pipelines.push_back(pipeline);
    }
}

void DrmAtomicCommit::setPropertyRaw(uint32_t objectId, uint32_t propId, uint64_t value)
{
    for (ObjectProperties &entry : m_properties) {
        if (entry.objectId == objectId) {
            for (auto &[existingProp, existingValue] : entry.properties) {
                if (existingProp == propId) {
                    existingValue = value;
                    return;
                }
            }
            entry.properties.push_back({propId, value});
            return;
        }
    }
    m_properties.push_back(ObjectProperties{
        .objectId = objectId,
        .properties = {{propId, value}},
    });
}

void DrmAtomicCommit::insertModifiedPlane(DrmPlane *plane)
{
    auto it = std::lower_bound(m_planes.begin(), m_planes.end(), plane);
    if (it == m_planes.end() || *it != plane) {
        m_planes.insert(it, plane);
    }
}

void DrmAtomicCommit::addProperty(const DrmProperty &prop, uint64_t value)
{
    if (Q_UNLIKELY(!prop.isValid())) {
        qCWarning(KWIN_DRM) << "Trying to add an invalid property" << prop.name();
        return;
    }
    prop.checkValueInRange(value);
    setPropertyRaw(prop.drmObject()->id(), prop.propId(), value);
}

void DrmAtomicCommit::addBlob(const DrmProperty &prop, const std::shared_ptr<DrmBlob> &blob)
{
    addProperty(prop, blob ? blob->blobId() : 0);
    for (auto &[existingProp, existingBlob] : m_blobs) {
        if (existingProp == &prop) {
            existingBlob = blob;
            return;
        }
    }
    m_blobs.push_back({&prop, blob});
}

void DrmAtomicCommit::addBuffer(DrmPlane *plane, const std::shared_ptr<DrmFramebuffer> &buffer, const std::shared_ptr<OutputFrame> &frame)
{
    addProperty(plane->fbId, buffer ? buffer->framebufferId() : 0);
    bool foundBuffer = false;
    for (auto &[existingPlane, existingBuffer] : m_buffers) {
        if (existingPlane == plane) {
            existingBuffer = buffer;
            foundBuffer = true;
            break;
        }
    }
    if (!foundBuffer) {
        m_buffers.push_back({plane, buffer});
    }
    bool foundFrame = false;
    for (auto &[existingPlane, existingFrame] : m_frames) {
        if (existingPlane == plane) {
            existingFrame = frame;
            foundFrame = true;
            break;
        }
    }
    if (!foundFrame) {
        m_frames.push_back({plane, frame});
    }
    // commits with IN_FENCE_FD fail on old versions of the proprietary NVidia driver;
    // opt-in NVIDIA IN_FENCE_FD submission injects IN_FENCE_FD transiently in doCommit().
    if (plane->inFenceFd.isValid() && !plane->gpu()->drmDevice()->isNvidia()) {
        addProperty(plane->inFenceFd, buffer ? buffer->syncFd().get() : -1);
    }
    insertModifiedPlane(plane);
    if (frame) {
        if (m_targetPageflipTime) {
            m_targetPageflipTime = std::min(*m_targetPageflipTime, frame->targetPageflipTime());
        } else {
            m_targetPageflipTime = frame->targetPageflipTime();
        }
    }
}

void DrmAtomicCommit::setVrr(DrmCrtc *crtc, bool vrr)
{
    addProperty(crtc->vrrEnabled, vrr ? 1 : 0);
    m_vrr = vrr;
}

void DrmAtomicCommit::setPresentationMode(PresentationMode mode)
{
    m_mode = mode;
}

std::optional<PresentationMode> DrmAtomicCommit::presentationMode() const
{
    return m_mode;
}

void DrmAtomicCommit::disallowTearing()
{
    if (m_mode == PresentationMode::AdaptiveAsync) {
        m_mode = PresentationMode::AdaptiveSync;
    } else if (m_mode == PresentationMode::Async) {
        m_mode = PresentationMode::VSync;
    }
}

std::expected<void, OutputError> DrmAtomicCommit::test()
{
    uint32_t flags = DRM_MODE_ATOMIC_TEST_ONLY | DRM_MODE_ATOMIC_NONBLOCK;
    if (isTearing()) {
        flags |= DRM_MODE_PAGE_FLIP_ASYNC;
    }
    return doCommit(flags);
}

std::expected<void, OutputError> DrmAtomicCommit::testAllowModeset()
{
    return doCommit(DRM_MODE_ATOMIC_TEST_ONLY | DRM_MODE_ATOMIC_ALLOW_MODESET);
}

std::expected<void, OutputError> DrmAtomicCommit::commit()
{
    uint32_t flags = DRM_MODE_ATOMIC_NONBLOCK;
    if (m_crtc) {
        flags |= DRM_MODE_PAGE_FLIP_EVENT;
    }
    if (isTearing()) {
        flags |= DRM_MODE_PAGE_FLIP_ASYNC;
    }
    return doCommit(flags);
}

std::expected<void, OutputError> DrmAtomicCommit::commitModeset()
{
    m_modeset = true;
    return doCommit(DRM_MODE_ATOMIC_ALLOW_MODESET);
}

std::expected<void, OutputError> DrmAtomicCommit::doCommit(uint32_t flags)
{
    const bool attachNvidiaInFence = m_useNvidiaInFence
        && !(flags & (DRM_MODE_ATOMIC_TEST_ONLY | DRM_MODE_ATOMIC_ALLOW_MODESET));
    QVarLengthArray<uint32_t, 8> objects;
    QVarLengthArray<uint32_t, 8> propertyCounts;
    QVarLengthArray<uint32_t, 64> propertyIds;
    QVarLengthArray<uint64_t, 64> values;
    objects.reserve(m_properties.size());
    propertyCounts.reserve(m_properties.size());
    qsizetype totalPropertiesCount = 0;
    for (const ObjectProperties &entry : m_properties) {
        totalPropertiesCount += entry.properties.size();
    }
    if (attachNvidiaInFence) {
        totalPropertiesCount += m_buffers.size();
    }
    propertyIds.reserve(totalPropertiesCount);
    values.reserve(totalPropertiesCount);
    for (const ObjectProperties &entry : m_properties) {
        uint32_t count = static_cast<uint32_t>(entry.properties.size());
        bool hasInFence = false;
        for (const auto &[property, value] : entry.properties) {
            propertyIds.push_back(property);
            values.push_back(value);
        }
        if (attachNvidiaInFence) {
            for (const auto &[plane, buffer] : m_buffers) {
                if (plane->id() == entry.objectId
                    && buffer
                    && !buffer->isAlreadyReadable()
                    && buffer->syncFd().isValid()
                    && plane->inFenceFd.isValid()
                    && plane->type.enumValue() != DrmPlane::TypeIndex::Cursor) {
                    const uint32_t fencePropId = plane->inFenceFd.propId();
                    hasInFence = std::ranges::any_of(entry.properties, [fencePropId](const auto &prop) {
                        return prop.first == fencePropId;
                    });
                    if (!hasInFence) {
                        propertyIds.push_back(fencePropId);
                        values.push_back(static_cast<uint64_t>(buffer->syncFd().get()));
                        ++count;
                    }
                    break;
                }
            }
        }
        objects.push_back(entry.objectId);
        propertyCounts.push_back(count);
    }
    drm_mode_atomic commitData{
        .flags = flags,
        .count_objs = uint32_t(objects.size()),
        .objs_ptr = reinterpret_cast<uint64_t>(objects.data()),
        .count_props_ptr = reinterpret_cast<uint64_t>(propertyCounts.data()),
        .props_ptr = reinterpret_cast<uint64_t>(propertyIds.data()),
        .prop_values_ptr = reinterpret_cast<uint64_t>(values.data()),
        .reserved = 0,
        .user_data = flags & DRM_MODE_PAGE_FLIP_EVENT ? registerPageflip() : 0,
    };
    const bool success = drmIoctl(m_gpu->fd(), DRM_IOCTL_MODE_ATOMIC, &commitData) == 0;
    if (!success) {
        if (flags & DRM_MODE_PAGE_FLIP_EVENT) {
            unregisterPageflip();
        }
        return errnoToError();
    }
    return {};
}

void DrmAtomicCommit::pageFlipped(std::chrono::nanoseconds timestamp)
{
    Q_ASSERT(QThread::currentThread() == QCoreApplication::instance()->thread());
    for (const auto &[plane, buffer] : m_buffers) {
        plane->setCurrentBuffer(buffer);
    }
    if (m_defunct) {
        return;
    }
    // de-duplicate frames, so that two planes committed
    // together don't cause problems
    QVarLengthArray<OutputFrame *, 4> frames;
    for (const auto &[plane, frame] : m_frames) {
        if (frame && !frames.contains(frame.get())) {
            frames.push_back(frame.get());
        }
    }
    for (OutputFrame *frame : frames) {
        frame->presented(timestamp, m_mode.value_or(PresentationMode::VSync));
    }
    m_frames.clear();
    // Iterate a copy: pageFlipped() can reset DrmCommitThread::m_committed, which
    // destroys this commit - and with it m_pipelines - mid-loop.
    const auto pipelines = m_pipelines;
    for (const auto pipeline : pipelines) {
        pipeline->pageFlipped(timestamp);
    }
}

bool DrmAtomicCommit::areBuffersReadable() const
{
    return std::ranges::all_of(m_buffers, [](const auto &pair) {
        const auto &[plane, buffer] = pair;
        return !buffer || buffer->isReadable();
    });
}

bool DrmAtomicCommit::areBuffersAlreadyReadable() const
{
    return std::ranges::all_of(m_buffers, [](const auto &pair) {
        const auto &[plane, buffer] = pair;
        return !buffer || buffer->isAlreadyReadable();
    });
}

bool DrmAtomicCommit::canSubmitWithNvidiaInFence() const
{
    if (!LatencyExperiment::nvidiaInFenceSubmit() || !m_gpu->drmDevice()->isNvidia() || m_buffers.isEmpty()) {
        return false;
    }
    bool hasPendingFence = false;
    for (const auto &[plane, buffer] : m_buffers) {
        if (!buffer || buffer->isAlreadyReadable()) {
            continue;
        }
        if (plane->type.enumValue() == DrmPlane::TypeIndex::Cursor
            || !plane->inFenceFd.isValid()
            || !buffer->syncFd().isValid()) {
            return false;
        }
        hasPendingFence = true;
    }
    return hasPendingFence;
}

void DrmAtomicCommit::setUseNvidiaInFence(bool use)
{
    m_useNvidiaInFence = use;
}

bool DrmAtomicCommit::useNvidiaInFence() const
{
    return m_useNvidiaInFence;
}

void DrmAtomicCommit::addUnreadableBuffers(std::vector<std::shared_ptr<DrmFramebuffer>> &buffers) const
{
    for (const auto &[plane, buffer] : m_buffers) {
        if (buffer && !buffer->isReadable()) {
            buffers.push_back(buffer);
        }
    }
}

std::optional<std::chrono::nanoseconds> DrmAtomicCommit::buffersReadyTime() const
{
    std::optional<std::chrono::nanoseconds> latest;
    for (const auto &[plane, buffer] : m_buffers) {
        if (const auto signaled = buffer ? buffer->readFenceSignalTime() : std::nullopt) {
            latest = std::max(latest.value_or(*signaled), *signaled);
        }
    }
    return latest;
}

void DrmAtomicCommit::setDeadline(std::chrono::steady_clock::time_point deadline)
{
    for (const auto &[plane, buffer] : m_buffers) {
        if (buffer) {
            buffer->setDeadline(deadline);
        }
    }
}

std::optional<bool> DrmAtomicCommit::isVrr() const
{
    return m_vrr;
}

const QVarLengthArray<DrmPlane *, 4> &DrmAtomicCommit::modifiedPlanes() const
{
    return m_planes;
}

void DrmAtomicCommit::merge(DrmAtomicCommit *onTop)
{
    for (const ObjectProperties &entry : onTop->m_properties) {
        for (const auto &[prop, value] : entry.properties) {
            setPropertyRaw(entry.objectId, prop, value);
        }
    }
    for (const auto &[plane, buffer] : onTop->m_buffers) {
        bool foundBuffer = false;
        for (auto &[existingPlane, existingBuffer] : m_buffers) {
            if (existingPlane == plane) {
                existingBuffer = buffer;
                foundBuffer = true;
                break;
            }
        }
        if (!foundBuffer) {
            m_buffers.push_back({plane, buffer});
        }
        std::shared_ptr<OutputFrame> topFrame;
        for (const auto &[framePlane, frame] : onTop->m_frames) {
            if (framePlane == plane) {
                topFrame = frame;
                break;
            }
        }
        bool foundFrame = false;
        for (auto &[existingPlane, existingFrame] : m_frames) {
            if (existingPlane == plane) {
                existingFrame = topFrame;
                foundFrame = true;
                break;
            }
        }
        if (!foundFrame) {
            m_frames.push_back({plane, topFrame});
        }
        insertModifiedPlane(plane);
    }
    for (const auto &[prop, blob] : onTop->m_blobs) {
        bool foundBlob = false;
        for (auto &[existingProp, existingBlob] : m_blobs) {
            if (existingProp == prop) {
                existingBlob = blob;
                foundBlob = true;
                break;
            }
        }
        if (!foundBlob) {
            m_blobs.push_back({prop, blob});
        }
    }
    if (onTop->m_vrr) {
        m_vrr = onTop->m_vrr;
    }
    if (!m_targetPageflipTime) {
        m_targetPageflipTime = onTop->m_targetPageflipTime;
    } else if (onTop->m_targetPageflipTime) {
        *m_targetPageflipTime = std::min(*m_targetPageflipTime, *onTop->m_targetPageflipTime);
    }
    if (m_allowedVrrDelay && onTop->m_allowedVrrDelay) {
        *m_allowedVrrDelay = std::min(*m_allowedVrrDelay, *onTop->m_allowedVrrDelay);
    } else {
        m_allowedVrrDelay.reset();
    }
    if (onTop->m_crtc) {
        m_crtc = onTop->m_crtc;
    }
}

void DrmAtomicCommit::mergeQueued(DrmAtomicCommit *onTop)
{
    const bool mayTear = isTearing() && onTop->isTearing();
    merge(onTop);
    if (onTop->m_mode) {
        m_mode = onTop->m_mode;
    }
    if (!mayTear) {
        disallowTearing();
    }
}

void DrmAtomicCommit::setAllowedVrrDelay(std::optional<std::chrono::nanoseconds> allowedDelay)
{
    m_allowedVrrDelay = allowedDelay;
}

std::optional<std::chrono::nanoseconds> DrmAtomicCommit::allowedVrrDelay() const
{
    return m_allowedVrrDelay;
}

std::optional<std::chrono::steady_clock::time_point> DrmAtomicCommit::targetPageflipTime() const
{
    return m_targetPageflipTime;
}

std::optional<std::chrono::steady_clock::time_point> DrmAtomicCommit::earliestReadyTarget(std::chrono::nanoseconds slop) const
{
    if (!m_targetPageflipTime) {
        return std::nullopt;
    }
    return *m_targetPageflipTime - slop;
}

bool DrmAtomicCommit::isTargetTimeReached(std::chrono::steady_clock::time_point pageflipTarget, std::chrono::nanoseconds slop) const
{
    return !m_targetPageflipTime || pageflipTarget + slop >= *m_targetPageflipTime;
}

bool DrmAtomicCommit::isReadyFor(std::chrono::steady_clock::time_point pageflipTarget, std::chrono::nanoseconds slop) const
{
    return isTargetTimeReached(pageflipTarget, slop) && areBuffersReadable();
}

bool DrmAtomicCommit::isTearing() const
{
    return m_mode == PresentationMode::Async || m_mode == PresentationMode::AdaptiveAsync;
}

void DrmAtomicCommit::requestPageflipEvent(uint32_t crtcId)
{
    m_crtc = crtcId;
}

DrmLegacyCommit::DrmLegacyCommit(DrmPipeline *pipeline, const std::shared_ptr<DrmFramebuffer> &buffer, const std::shared_ptr<OutputFrame> &frame)
    : DrmCommit(pipeline->gpu())
    , m_pipeline(pipeline)
    , m_crtc(m_pipeline->crtc())
    , m_buffer(buffer)
    , m_frame(frame)
{
}

bool DrmLegacyCommit::doModeset(DrmConnector *connector, DrmConnectorMode *mode)
{
    uint32_t connectorId = connector->id();
    if (drmModeSetCrtc(gpu()->fd(), m_crtc->id(), m_buffer->framebufferId(), 0, 0, &connectorId, 1, mode->nativeMode()) == 0) {
        m_crtc->setCurrent(m_buffer);
        return true;
    } else {
        return false;
    }
}

bool DrmLegacyCommit::doPageflip(PresentationMode mode)
{
    m_mode = mode;
    uint32_t flags = DRM_MODE_PAGE_FLIP_EVENT;
    if (mode == PresentationMode::Async || mode == PresentationMode::AdaptiveAsync) {
        flags |= DRM_MODE_PAGE_FLIP_ASYNC;
    }
    return drmModePageFlip(gpu()->fd(), m_crtc->id(), m_buffer->framebufferId(), flags, reinterpret_cast<void *>(registerPageflip())) == 0;
}

void DrmLegacyCommit::pageFlipped(std::chrono::nanoseconds timestamp)
{
    Q_ASSERT(QThread::currentThread() == QCoreApplication::instance()->thread());
    m_crtc->setCurrent(m_buffer);
    if (m_defunct) {
        return;
    }
    if (m_frame) {
        m_frame->presented(timestamp, m_mode);
        m_frame.reset();
    }
    m_pipeline->pageFlipped(timestamp);
}

}
