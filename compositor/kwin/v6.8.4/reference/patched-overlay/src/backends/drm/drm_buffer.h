/*
    KWin - the KDE window manager
    This file is part of the KDE project.

    SPDX-FileCopyrightText: 2015 Martin Gräßlin <mgraesslin@kde.org>
    SPDX-FileCopyrightText: 2022 Xaver Hugl <xaver.hugl@gmail.com>

    SPDX-License-Identifier: GPL-2.0-or-later
*/
#pragma once

#include "core/graphicsbuffer.h"
#include "utils/filedescriptor.h"

#include <QPointer>
#include <chrono>
#include <optional>
#include <poll.h>
#include <vector>

namespace KWin
{

class DrmGpu;

class DrmFramebufferData
{
public:
    DrmFramebufferData(DrmGpu *gpu, uint32_t fbid, GraphicsBuffer *buffer);
    ~DrmFramebufferData();

    DrmGpu *const m_gpu;
    const uint32_t m_framebufferId;
    const QPointer<GraphicsBuffer> m_buffer;
};

class KWIN_EXPORT DrmFramebuffer
{
public:
    DrmFramebuffer(const std::shared_ptr<DrmFramebufferData> &data, GraphicsBuffer *buffer, FileDescriptor &&readFence, bool alreadyReadable = false);
    DrmFramebuffer(const std::shared_ptr<DrmFramebufferData> &data, GraphicsBuffer *buffer, std::shared_ptr<FileDescriptor> readFence, bool alreadyReadable = false);

    uint32_t framebufferId() const;

    /**
     * may be nullptr
     */
    GraphicsBuffer *buffer() const;

    void releaseBuffer();
    bool isReadable();
    bool isAlreadyReadable() const
    {
        return m_readable;
    }
    void markReadable()
    {
        m_readable = true;
    }
    /**
     * Adds the file descriptors that poll readable once isReadable() turns
     * true: the read fence, or the dma-buf planes when there is none.
     */
    void addReadinessFds(std::vector<pollfd> &fds) const;
    /**
     * Whether commits on @p gpu wait for isReadable(). Without that, a buffer
     * with an unsignaled read fence would be shown before it's finished, or
     * hold the display until the fence signals.
     */
    static bool commitsWaitForReadFence(DrmGpu *gpu);

    const FileDescriptor &syncFd() const;
    /**
     * When the read fence signaled, on CLOCK_MONOTONIC, or nothing without a
     * signaled fence. For capture only: it reads the fence with ioctls.
     */
    std::optional<std::chrono::nanoseconds> readFenceSignalTime() const;
    void setDeadline(std::chrono::steady_clock::time_point deadline);

    std::shared_ptr<DrmFramebufferData> data() const;

protected:
    const std::shared_ptr<DrmFramebufferData> m_data;
    GraphicsBufferRef m_bufferRef;
    bool m_readable = false;
    std::shared_ptr<FileDescriptor> m_syncFd;
};

}
