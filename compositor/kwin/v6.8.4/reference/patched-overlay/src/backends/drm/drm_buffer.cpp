/*
    KWin - the KDE window manager
    This file is part of the KDE project.

    SPDX-FileCopyrightText: 2015 Martin Gräßlin <mgraesslin@kde.org>
    SPDX-FileCopyrightText: 2022 Xaver Hugl <xaver.hugl@gmail.com>

    SPDX-License-Identifier: GPL-2.0-or-later
*/
#include "drm_buffer.h"

#include "core/graphicsbuffer.h"
#include "drm_gpu.h"
#include "utils/envvar.h"

// system
#include <algorithm>
#include <string_view>
#include <sys/mman.h>
#if defined(Q_OS_LINUX)
#include <linux/dma-buf.h>
#include <linux/sync_file.h>
#endif
// drm
#include <drm_fourcc.h>
#include <sys/ioctl.h>
#include <unistd.h>
#include <xf86drm.h>
#include <xf86drmMode.h>

namespace KWin
{

static std::optional<bool> s_disableBufferWait = environmentVariableBoolValue("KWIN_DRM_DISABLE_BUFFER_READABILITY_CHECKS");

static bool readabilityChecksDisabled(DrmGpu *gpu)
{
    // buffer readability checks cause frames to be wrongly delayed on Virtual Machines running vmwgfx
    return s_disableBufferWait.value_or(gpu->drmDevice()->isVmwgfx());
}

DrmFramebufferData::DrmFramebufferData(DrmGpu *gpu, uint32_t fbid, GraphicsBuffer *buffer)
    : m_gpu(gpu)
    , m_framebufferId(fbid)
    , m_buffer(buffer)
{
}

DrmFramebufferData::~DrmFramebufferData()
{
    if (drmModeCloseFB(m_gpu->fd(), m_framebufferId) != 0) {
        drmModeRmFB(m_gpu->fd(), m_framebufferId);
    }
    if (m_buffer) {
        m_gpu->forgetBuffer(m_buffer);
    }
}

DrmFramebuffer::DrmFramebuffer(const std::shared_ptr<DrmFramebufferData> &data, GraphicsBuffer *buffer, FileDescriptor &&readFence, bool alreadyReadable)
    : DrmFramebuffer(data, buffer, readFence.isValid() ? std::make_shared<FileDescriptor>(std::move(readFence)) : nullptr, alreadyReadable)
{
}

DrmFramebuffer::DrmFramebuffer(const std::shared_ptr<DrmFramebufferData> &data, GraphicsBuffer *buffer, std::shared_ptr<FileDescriptor> readFence, bool alreadyReadable)
    : m_data(data)
    , m_bufferRef(buffer)
    , m_syncFd(std::move(readFence))
{
    if (alreadyReadable || readabilityChecksDisabled(data->m_gpu)) {
        m_readable = true;
    }
#if defined(Q_OS_LINUX)
    if (!m_readable && (!m_syncFd || !m_syncFd->isValid()) && buffer && buffer->dmabufAttributes() && buffer->dmabufAttributes()->fd[0].isValid()) {
        dma_buf_export_sync_file req{
            .flags = DMA_BUF_SYNC_READ,
            .fd = -1,
        };
        if (drmIoctl(buffer->dmabufAttributes()->fd[0].get(), DMA_BUF_IOCTL_EXPORT_SYNC_FILE, &req) == 0) {
            m_syncFd = std::make_shared<FileDescriptor>(req.fd);
        }
    }
#endif
}

uint32_t DrmFramebuffer::framebufferId() const
{
    return m_data->m_framebufferId;
}

GraphicsBuffer *DrmFramebuffer::buffer() const
{
    return *m_bufferRef;
}

void DrmFramebuffer::releaseBuffer()
{
    m_bufferRef = nullptr;
}

const FileDescriptor &DrmFramebuffer::syncFd() const
{
    static const FileDescriptor s_empty;
    return m_syncFd ? *m_syncFd : s_empty;
}

bool DrmFramebuffer::isReadable()
{
    if (m_readable) {
        return true;
    } else if (m_syncFd && m_syncFd->isValid()) {
        return m_readable = m_syncFd->isReadable();
    } else {
        const auto *dmabuf = m_bufferRef ? m_bufferRef->dmabufAttributes() : nullptr;
        if (!dmabuf) {
            return m_readable = true;
        }
        const auto &fds = dmabuf->fd;
        m_readable = std::ranges::all_of(fds, [](const auto &fd) {
            return !fd.isValid() || fd.isReadable();
        });
        return m_readable;
    }
}

std::optional<std::chrono::nanoseconds> DrmFramebuffer::readFenceSignalTime() const
{
#if defined(Q_OS_LINUX)
    if (!m_syncFd || !m_syncFd->isValid()) {
        return std::nullopt;
    }
    sync_file_info info{};
    if (drmIoctl(m_syncFd->get(), SYNC_IOC_FILE_INFO, &info) != 0 || info.status != 1 || info.num_fences == 0) {
        return std::nullopt;
    }
    std::vector<sync_fence_info> fences(info.num_fences);
    info.sync_fence_info = reinterpret_cast<uintptr_t>(fences.data());
    if (drmIoctl(m_syncFd->get(), SYNC_IOC_FILE_INFO, &info) != 0) {
        return std::nullopt;
    }
    // A point or dma-buf that was idle when it was exported hands out the
    // kernel's stub fence, whose timestamp is from boot, not from this frame.
    std::optional<std::chrono::nanoseconds> latest;
    for (const sync_fence_info &fence : fences) {
        if (std::string_view(fence.driver_name) != "stub") {
            latest = std::max(latest.value_or(std::chrono::nanoseconds::zero()), std::chrono::nanoseconds(fence.timestamp_ns));
        }
    }
    return latest;
#else
    return std::nullopt;
#endif
}

void DrmFramebuffer::addReadinessFds(std::vector<pollfd> &fds) const
{
    if (m_readable) {
        return;
    }
    if (m_syncFd && m_syncFd->isValid()) {
        fds.push_back(pollfd{.fd = m_syncFd->get(), .events = POLLIN, .revents = 0});
        return;
    }
    const auto *dmabuf = m_bufferRef ? m_bufferRef->dmabufAttributes() : nullptr;
    if (!dmabuf) {
        return;
    }
    for (const auto &fd : dmabuf->fd) {
        // a plane that is already readable would end the poll at once
        if (fd.isValid() && !fd.isReadable()) {
            fds.push_back(pollfd{.fd = fd.get(), .events = POLLIN, .revents = 0});
        }
    }
}

bool DrmFramebuffer::commitsWaitForReadFence(DrmGpu *gpu)
{
    return gpu->atomicModeSetting() && !readabilityChecksDisabled(gpu);
}

void DrmFramebuffer::setDeadline(std::chrono::steady_clock::time_point deadline)
{
#ifdef SYNC_IOC_SET_DEADLINE
    if (m_readable || !m_syncFd || !m_syncFd->isValid()) {
        return;
    }
    sync_set_deadline args{
        .deadline_ns = uint64_t(deadline.time_since_epoch().count()),
        .pad = 0,
    };
    drmIoctl(m_syncFd->get(), SYNC_IOC_SET_DEADLINE, &args);
#endif
}

std::shared_ptr<KWin::DrmFramebufferData> DrmFramebuffer::data() const
{
    return m_data;
}

}
