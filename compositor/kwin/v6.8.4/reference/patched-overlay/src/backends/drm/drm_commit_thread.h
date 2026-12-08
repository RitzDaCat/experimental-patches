/*
    KWin - the KDE window manager
    This file is part of the KDE project.

    SPDX-FileCopyrightText: 2023 Xaver Hugl <xaver.hugl@gmail.com>

    SPDX-License-Identifier: GPL-2.0-or-later
*/
#pragma once

#include "drm_safety_margin.h"
#include "utils/filedescriptor.h"

#include <QObject>
#include <QThread>
#include <atomic>
#include <condition_variable>
#include <fstream>
#include <memory>
#include <mutex>
#include <optional>
#include <poll.h>
#include <vector>

namespace KWin
{

class DrmGpu;
class DrmCommit;
class DrmAtomicCommit;
class DrmLegacyCommit;
class DrmFramebuffer;

using TimePoint = std::chrono::steady_clock::time_point;

class DrmCommitThread : public QObject
{
    Q_OBJECT

public:
    explicit DrmCommitThread(DrmGpu *gpu, const QString &name);
    ~DrmCommitThread();

    void addCommit(std::unique_ptr<DrmAtomicCommit> &&commit);
    void setPendingCommit(std::unique_ptr<DrmLegacyCommit> &&commit);

    /**
     * @return the updated presentation safety margin
     */
    std::chrono::nanoseconds setModeInfo(uint32_t maximum, std::chrono::nanoseconds vblankTime);
    /**
     * @return the current presentation safety margin
     */
    std::chrono::nanoseconds pageFlipped(std::chrono::nanoseconds timestamp);
    bool pageflipsPending();
    uint64_t failedCommitEpoch() const;

private:
    struct PendingCommitTelemetry
    {
        uint64_t sequence = 0;
        TimePoint target;
        TimePoint queuedAt;
        TimePoint submitStart;
        TimePoint submitEnd;
        std::chrono::nanoseconds queueAge = std::chrono::nanoseconds::zero();
        std::chrono::nanoseconds safetyMargin = std::chrono::nanoseconds::zero();
        std::chrono::nanoseconds baseSafetyMargin = std::chrono::nanoseconds::zero();
        std::chrono::nanoseconds provenUnsafeLead = std::chrono::nanoseconds::zero();
        uint64_t readinessRetries = 0;
        // when the last buffer fence signaled, read after the commit ioctl
        std::optional<std::chrono::nanoseconds> buffersReady;
        uint64_t queueDepth = 0;
        bool vrr = false;
        bool tearing = false;
    };

    enum class BufferWaitResult : uint8_t {
        Ready,
        NoUnreadableBuffers,
        Failed,
    };

    void clearDroppedCommits();
    TimePoint estimateNextVblank(TimePoint now) const;
    void optimizeCommits(TimePoint pageflipTarget);
    BufferWaitResult waitForBuffers(std::unique_lock<std::mutex> &lock, std::optional<TimePoint> maxDeadline = std::nullopt);
    void wakeBufferWait();
    void submit(TimePoint workStart);
    void handlePing();
    std::chrono::nanoseconds currentBaseSafetyMargin() const;
    std::chrono::nanoseconds currentAdditionalSafetyMargin() const;
    std::chrono::nanoseconds pageflipSlop() const;
    void learnFromPageflip(TimePoint pageflip);
    // the capture row of the commit that submit() has just sent
    PendingCommitTelemetry commitTelemetry(const DrmAtomicCommit &commit, TimePoint submitStart, TimePoint submitEnd, uint64_t queueDepth);
    void writeCommitTelemetry(const PendingCommitTelemetry &sample, bool success, std::chrono::nanoseconds pageflipTimestamp, TimePoint callbackTime);

    DrmGpu *const m_gpu;
    std::unique_ptr<DrmCommit> m_committed;
    std::vector<std::unique_ptr<DrmAtomicCommit>> m_commits;
    std::unique_ptr<QThread> m_thread;
    std::mutex m_mutex;
    std::condition_variable m_commitPending;
    std::condition_variable m_pong;
    // eventfd that ends waitForBuffers() when a commit is added or the thread stops
    FileDescriptor m_bufferWaitWake;
    bool m_waitingForBuffers = false;
    uint64_t m_commitGeneration = 0;
    // reused by waitForBuffers(), so the wait doesn't allocate every frame
    std::vector<std::shared_ptr<DrmFramebuffer>> m_waitBuffers;
    struct WaitBufferSpan
    {
        size_t firstFdIndex = 0;
        size_t fdCount = 0;
    };
    std::vector<WaitBufferSpan> m_waitBufferSpans;
    std::vector<pollfd> m_waitFds;
    TimePoint m_lastPageflip;
    TimePoint m_targetPageflipTime;
    TimePoint m_lastCommitTime;
    std::chrono::nanoseconds m_minVblankInterval{0};
    std::vector<std::unique_ptr<DrmAtomicCommit>> m_commitsToDelete;
    bool m_vrr = false;
    bool m_tearing = false;
    std::chrono::nanoseconds m_safetyMargin{0};
    std::chrono::nanoseconds m_baseSafetyMargin{0};
    std::chrono::nanoseconds m_additionalSafetyMargin = std::chrono::milliseconds(1);
    std::chrono::nanoseconds m_stockAdditionalSafetyMargin = std::chrono::milliseconds(1);
    // the vblank time plus the fixed allowance, which the learned allowance starts at and never exceeds
    std::chrono::nanoseconds m_stockSafetyMargin{0};
    DrmSafetyMargin m_learnedSafetyMargin;
    DrmCommitOverhead m_commitOverhead;
    // the in-flight commit's target and how long before it the commit ioctl returned
    TimePoint m_committedTarget;
    std::chrono::nanoseconds m_committedLead{0};
    bool m_committedTrains = false;
    bool m_ping = false;
    bool m_pageflipTimeoutDetected = false;
    std::optional<std::fstream> m_latencyOutput;
    std::optional<PendingCommitTelemetry> m_pendingCommitTelemetry;
    TimePoint m_oldestQueuedAt;
    uint64_t m_latencySequence = 0;
    uint64_t m_readinessRetries = 0;
    uint64_t m_latencyRowsSinceFlush = 0;
    bool m_nvidiaInFenceRejected = false;
    bool m_nvidiaInFenceAsyncRejected = false;
    std::atomic<uint64_t> m_failedCommitEpoch{0};
};

}
