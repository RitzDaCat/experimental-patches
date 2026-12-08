/*
    KWin - the KDE window manager
    This file is part of the KDE project.

    SPDX-FileCopyrightText: 2023 Xaver Hugl <xaver.hugl@gmail.com>

    SPDX-License-Identifier: GPL-2.0-or-later
*/
#include "drm_commit_thread.h"
#include "core/latencyexperiment.h"
#include "drm_buffer.h"
#include "drm_commit.h"
#include "drm_gpu.h"
#include "drm_logging.h"
#include "utils/envvar.h"
#include "utils/realtime.h"

#include <cerrno>
#include <cstring>
#include <ranges>
#include <span>
#include <sys/eventfd.h>
#include <thread>
#include <tuple>
#include <unistd.h>

using namespace std::chrono_literals;

namespace KWin
{

static const bool s_latencyCaptureEnabled = LatencyExperiment::captureEnabled();

DrmCommitThread::DrmCommitThread(DrmGpu *gpu, const QString &name)
    : m_gpu(gpu)
    , m_targetPageflipTime(std::chrono::steady_clock::now())
{
    if (s_latencyCaptureEnabled) {
        m_latencyOutput.emplace(qPrintable("kwin drm timing " + name + ".csv"), std::ios::out);
        *m_latencyOutput << "sequence,target_ns,queued_ns,submit_start_ns,submit_end_ns,ioctl_ns,queue_age_ns,queue_depth,readiness_retries,safety_margin_ns,base_safety_margin_ns,vrr,tearing,success,pageflip_timestamp_ns,callback_ns,callback_after_submit_ns,proven_unsafe_lead_ns,buffer_ready_ns\n";
    }
    if (!gpu->atomicModeSetting()) {
        return;
    }
    m_bufferWaitWake = FileDescriptor{eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK)};
    if (!m_bufferWaitWake.isValid()) {
        qCWarning(KWIN_DRM, "Couldn't create an eventfd, the commit thread checks buffers every 50µs: %s", strerror(errno));
    }

    m_thread.reset(QThread::create([this]() {
        const auto thread = QThread::currentThread();
        gainRealTime();
        while (true) {
            if (thread->isInterruptionRequested()) {
                return;
            }
            std::unique_lock lock(m_mutex);
            bool timeout = false;
            if (m_committed) {
                timeout = m_commitPending.wait_for(lock, DrmGpu::s_pageflipTimeout) == std::cv_status::timeout;
            } else if (m_commits.empty()) {
                m_commitPending.wait(lock);
            }
            if (m_committed) {
                if (timeout) {
                    // if the main thread just hung for a while, the pageflip will be processed after the wait
                    // but not if it's a real pageflip timeout
                    m_ping = false;
                    QMetaObject::invokeMethod(this, &DrmCommitThread::handlePing, Qt::ConnectionType::QueuedConnection);
                    while (!m_ping) {
                        m_pong.wait(lock);
                    }
                    if (m_committed) {
                        qCCritical(KWIN_DRM, "Pageflip timed out! This is a bug in the %s kernel driver", qPrintable(m_gpu->drmDevice()->driverName()));
                        if (m_gpu->drmDevice()->isAmdgpu()) {
                            qCCritical(KWIN_DRM, "Please report this at https://gitlab.freedesktop.org/drm/amd/-/issues");
                        } else if (m_gpu->drmDevice()->isNvidia()) {
                            qCCritical(KWIN_DRM, "Please report this at https://forums.developer.nvidia.com/c/gpu-graphics/linux");
                        } else if (m_gpu->drmDevice()->isI915()) {
                            qCCritical(KWIN_DRM, "Please report this at https://gitlab.freedesktop.org/drm/i915/kernel/-/issues");
                        } else if (m_gpu->drmDevice()->isIntelXE()) {
                            qCCritical(KWIN_DRM, "Please report this at https://gitlab.freedesktop.org/drm/xe/kernel/-/issues");
                        }
                        qCCritical(KWIN_DRM, "With the output of 'sudo dmesg' and 'journalctl --user-unit plasma-kwin_wayland --boot 0'");
                        m_pageflipTimeoutDetected = true;
                    } else {
                        qCWarning(KWIN_DRM, "The main thread was hanging temporarily!");
                    }
                } else {
                    // the commit would fail with EBUSY, wait until the pageflip is done
                }
                continue;
            }
            if (m_commits.empty()) {
                continue;
            }
            const auto now = std::chrono::steady_clock::now();
            const auto wakeupTime = m_targetPageflipTime - m_safetyMargin;
            TimePoint workStart = now;
            if (wakeupTime > now) {
                // Absolute CLOCK_MONOTONIC wait_until avoids libstdc++ sleep_until's
                // relative-duration drift and lets addCommit() / teardown interrupt immediately.
                if (m_commitPending.wait_until(lock, wakeupTime) == std::cv_status::no_timeout) {
                    continue;
                }
                // the main thread might've modified the list
                if (m_commits.empty()) {
                    continue;
                }
                workStart = wakeupTime;
            }
            optimizeCommits(m_targetPageflipTime);
            const auto slop = pageflipSlop();
            const bool isVrrOrTearing = m_vrr || m_tearing || m_commits.front()->isTearing();
            const bool frontReady = m_commits.front()->isReadyFor(m_targetPageflipTime, slop);
            if (!frontReady) {
                const bool inFenceAllowed = isVrrOrTearing
                    && m_commits.size() == 1
                    && !m_commits.front()->allowedVrrDelay()
                    && !m_nvidiaInFenceRejected
                    && !(m_commits.front()->isTearing() && m_nvidiaInFenceAsyncRejected)
                    && m_commits.front()->isTargetTimeReached(m_targetPageflipTime, slop)
                    && m_commits.front()->canSubmitWithNvidiaInFence();
                if (inFenceAllowed) {
                    m_commits.front()->setUseNvidiaInFence(true);
                } else {
                    // no commit is ready yet, reschedule
                    if (s_latencyCaptureEnabled) {
                        m_readinessRetries++;
                    }
                    if (isVrrOrTearing) {
                        if (LatencyExperiment::earlyBufferApply()) {
                            const auto waitResult = waitForBuffers(lock);
                            if (waitResult == BufferWaitResult::Ready) {
                                m_targetPageflipTime = std::max(m_targetPageflipTime, std::chrono::steady_clock::now());
                            } else if (waitResult == BufferWaitResult::NoUnreadableBuffers && !m_commits.empty()) {
                                const auto readyTarget = m_commits.front()->earliestReadyTarget(slop);
                                if (readyTarget && *readyTarget > m_targetPageflipTime) {
                                    m_targetPageflipTime = *readyTarget;
                                } else {
                                    m_targetPageflipTime += 50us;
                                }
                            } else {
                                m_targetPageflipTime += 50us;
                            }
                        } else {
                            m_targetPageflipTime += 50us;
                        }
                    } else {
                        m_targetPageflipTime += m_minVblankInterval;
                    }
                    continue;
                }
            }
            if (m_commits.front()->allowedVrrDelay() && m_vrr) {
                // wait for a higher priority commit to be in, or the timeout to be hit
                const bool allDelay = std::ranges::all_of(m_commits, [](const auto &commit) {
                    return commit->allowedVrrDelay().has_value();
                });
                auto delays = m_commits | std::views::filter([](const auto &commit) {
                    return commit->allowedVrrDelay().has_value();
                }) | std::views::transform([](const auto &commit) {
                    return *commit->allowedVrrDelay();
                });
                const std::chrono::nanoseconds lowestDelay = *std::ranges::min_element(delays);
                const auto delayedTarget = m_lastPageflip + lowestDelay;
                if (allDelay) {
                    // all commits should be delayed, just wait for the timeout
                    if (m_commitPending.wait_until(lock, delayedTarget) == std::cv_status::no_timeout) {
                        continue;
                    }
                } else if (LatencyExperiment::earlyBufferApply()) {
                    optimizeCommits(delayedTarget);
                    bool newCommit = false;
                    while (std::chrono::steady_clock::now() < delayedTarget && !m_commits.empty() && m_commits.front()->allowedVrrDelay().has_value()) {
                        const uint64_t generation = m_commitGeneration;
                        const auto waitResult = waitForBuffers(lock, delayedTarget);
                        if (m_commits.empty() || m_commitGeneration != generation) {
                            newCommit = true;
                            break;
                        }
                        if (waitResult == BufferWaitResult::Ready) {
                            optimizeCommits(delayedTarget);
                            continue;
                        }
                        if (waitResult == BufferWaitResult::NoUnreadableBuffers) {
                            if (m_commitPending.wait_until(lock, delayedTarget) == std::cv_status::no_timeout) {
                                newCommit = true;
                            }
                            break;
                        }
                        if (m_commitPending.wait_for(lock, 50us) == std::cv_status::no_timeout) {
                            newCommit = true;
                            break;
                        }
                        if (m_commits.empty()) {
                            break;
                        }
                        optimizeCommits(delayedTarget);
                    }
                    if (newCommit) {
                        continue;
                    }
                } else {
                    // TODO replace this with polling for the buffers to be ready instead
                    bool timeout = true;
                    while (std::chrono::steady_clock::now() < delayedTarget && timeout && m_commits.front()->allowedVrrDelay().has_value()) {
                        timeout = m_commitPending.wait_for(lock, 50us) == std::cv_status::timeout;
                        if (m_commits.empty()) {
                            break;
                        }
                        optimizeCommits(delayedTarget);
                    }
                    if (!timeout) {
                        // some new commit was added, process that
                        continue;
                    }
                }
                if (m_commits.empty()) {
                    continue;
                }
                workStart = std::chrono::steady_clock::now();
            }
            submit(workStart);
        }
    }));
    m_thread->setObjectName(name);
    m_thread->start();
}

static void mergeQueuedCommit(DrmAtomicCommit *commit, DrmAtomicCommit *onTop)
{
    // A cursor move behind a tearing frame is only queued under the policy, and can
    // still be there right after the policy was switched off
    if (LatencyExperiment::tearingWithOtherPlanes() || (commit->isTearing() && !onTop->presentationMode())) {
        commit->mergeQueued(onTop);
    } else {
        commit->merge(onTop);
    }
}

static std::unique_ptr<DrmAtomicCommit> mergeCommits(std::span<const std::unique_ptr<DrmAtomicCommit>> commits)
{
    auto ret = std::make_unique<DrmAtomicCommit>(*commits.front());
    for (const auto &onTop : commits.subspan(1)) {
        mergeQueuedCommit(ret.get(), onTop.get());
    }
    return ret;
}

void DrmCommitThread::submit(TimePoint workStart)
{
    DrmAtomicCommit *commit = m_commits.front().get();
    const auto vrr = commit->isVrr();
    const auto telemetryStart = s_latencyCaptureEnabled ? std::chrono::steady_clock::now() : TimePoint{};
    const uint64_t telemetryQueueDepth = m_commits.size();
    const auto success = commit->commit();
    if (success) {
        const bool wasTearing = m_tearing;
        m_vrr = vrr.value_or(m_vrr);
        if (commit->presentationMode()) {
            // a cursor move doesn't change how frames are presented
            m_tearing = commit->isTearing();
        }
        m_committed = std::move(m_commits.front());
        m_commits.erase(m_commits.begin());

        // the kernel might still take some time to actually apply the commit
        // after we return from the commit ioctl, but we don't have any better
        // way to know when it's done
        m_lastCommitTime = std::chrono::steady_clock::now();
        m_committedTarget = m_targetPageflipTime;
        m_committedLead = m_targetPageflipTime - m_lastCommitTime;
        // Only fixed-refresh, non-tearing flips following a fixed-refresh flip train the allowance;
        // a cursor-demoted frame after an async flip is off the vblank grid.
        m_committedTrains = LatencyExperiment::adaptiveSafetyMargin() && !m_vrr && !m_tearing && !wasTearing;
        if (s_latencyCaptureEnabled) {
            m_pendingCommitTelemetry = commitTelemetry(*commit, telemetryStart, m_lastCommitTime, telemetryQueueDepth);
            m_readinessRetries = 0;
            m_oldestQueuedAt = m_commits.empty() ? TimePoint{} : m_lastCommitTime;
        }
        if (LatencyExperiment::adaptiveSafetyMargin()) {
            m_commitOverhead.addSample(std::max(m_lastCommitTime - workStart, 0ns));
            m_additionalSafetyMargin = m_commitOverhead.allowance();
        } else {
            // this is when we wanted to have completed the commit
            const auto targetTimestamp = m_targetPageflipTime - m_baseSafetyMargin;
            // this is how much safety we need to add or remove to achieve that next time
            const auto safetyDifference = targetTimestamp - m_lastCommitTime;
            if (safetyDifference < std::chrono::nanoseconds::zero()) {
                // the commit was done later than desired, immediately add the
                // required difference to make sure that it doesn't happen again
                m_stockAdditionalSafetyMargin -= safetyDifference;
            } else {
                // we were done earlier than desired. This isn't problematic, but
                // we want to keep latency at a minimum, so slowly reduce the safety margin
                m_stockAdditionalSafetyMargin -= safetyDifference / 10;
            }
            const auto maximumReasonableMargin = std::min<std::chrono::nanoseconds>(3ms, m_minVblankInterval / 2);
            m_stockAdditionalSafetyMargin = std::clamp(m_stockAdditionalSafetyMargin, 0ns, maximumReasonableMargin);
            m_additionalSafetyMargin = m_stockAdditionalSafetyMargin;
        }
        m_safetyMargin = m_baseSafetyMargin + m_additionalSafetyMargin;
    } else {
        if (commit->useNvidiaInFence()) {
            const bool wasTearingCommit = commit->isTearing();
            commit->setUseNvidiaInFence(false);
            if (success.error().code != OutputErrorCode::InvalidApiUsage) {
                if (wasTearingCommit) {
                    m_nvidiaInFenceAsyncRejected = true;
                } else {
                    m_nvidiaInFenceRejected = true;
                }
                qCWarning(KWIN_DRM, "NVIDIA IN_FENCE_FD atomic commit rejected (%s); falling back to userspace fence wait",
                          qPrintable(success.error().message));
            }
            // Keep the commit queued so the main loop waits on its fence and
            // submits cleanly without dropping this frame.
            return;
        }
        m_failedCommitEpoch.fetch_add(1, std::memory_order_release);
        if (s_latencyCaptureEnabled) {
            const auto telemetryEnd = std::chrono::steady_clock::now();
            writeCommitTelemetry(commitTelemetry(*commit, telemetryStart, telemetryEnd, telemetryQueueDepth), false, 0ns, telemetryEnd);
        }
        if (m_commits.size() > 1) {
            // the failure may have been because of the reordering of commits
            // -> collapse all commits into one and try again with an already tested state
            auto newCommit = mergeCommits(m_commits);
            std::ranges::move(m_commits, std::back_inserter(m_commitsToDelete));
            m_commits.clear();
            m_commits.push_back(std::move(newCommit));
            if (m_commits.front()->test()) {
                // presentation didn't fail after all, try again
                submit(std::chrono::steady_clock::now());
                return;
            }
        }
        for (auto &commit : m_commits) {
            m_commitsToDelete.push_back(std::move(commit));
        }
        m_commits.clear();
        if (s_latencyCaptureEnabled) {
            m_readinessRetries = 0;
            m_oldestQueuedAt = TimePoint{};
        }
        qCWarning(KWIN_DRM, "Atomic commit failed: %s", qPrintable(success.error().message));
    }
    if (!m_commitsToDelete.empty()) {
        QMetaObject::invokeMethod(this, &DrmCommitThread::clearDroppedCommits, Qt::ConnectionType::QueuedConnection);
    }
}

void DrmCommitThread::optimizeCommits(TimePoint pageflipTarget)
{
    if (m_commits.size() <= 1) {
        return;
    }
    const auto slop = pageflipSlop();
    // merge commits in the front that are already ready (regardless of which planes they modify)
    if (m_commits.front()->areBuffersReadable()) {
        const auto firstNotReady = std::find_if(m_commits.begin() + 1, m_commits.end(), [pageflipTarget, slop](const auto &commit) {
            return !commit->isReadyFor(pageflipTarget, slop);
        });
        if (firstNotReady != m_commits.begin() + 1) {
            auto merged = mergeCommits(std::span(m_commits.begin(), firstNotReady));
            std::move(m_commits.begin(), firstNotReady, std::back_inserter(m_commitsToDelete));
            m_commits.erase(m_commits.begin() + 1, firstNotReady);
            m_commits.front() = std::move(merged);
        }
    }
    // merge commits that are ready and modify the same drm planes
    for (auto it = m_commits.begin(); it != m_commits.end();) {
        const auto startIt = it;
        auto &startCommit = *startIt;
        const auto firstNotSamePlaneNotReady = std::find_if(startIt + 1, m_commits.end(), [&startCommit, pageflipTarget, slop](const auto &commit) {
            return startCommit->modifiedPlanes() != commit->modifiedPlanes() || !commit->isReadyFor(pageflipTarget, slop);
        });
        if (firstNotSamePlaneNotReady == startIt + 1) {
            it++;
            continue;
        }
        auto merged = mergeCommits(std::span(startIt, firstNotSamePlaneNotReady));
        std::move(startIt, firstNotSamePlaneNotReady, std::back_inserter(m_commitsToDelete));
        startCommit = std::move(merged);
        it = m_commits.erase(startIt + 1, firstNotSamePlaneNotReady);
    }
    if (m_commits.size() == 1) {
        // already done
        return;
    }
    std::unique_ptr<DrmAtomicCommit> front;
    if (m_commits.front()->isReadyFor(pageflipTarget, slop)) {
        // can't just move the commit, or merging might drop the last reference
        // to an OutputFrame, which should only happen in the main thread
        front = std::make_unique<DrmAtomicCommit>(*m_commits.front());
        m_commitsToDelete.push_back(std::move(m_commits.front()));
        m_commits.erase(m_commits.begin());
    }
    // try to move commits that are ready to the front
    for (auto it = m_commits.begin() + 1; it != m_commits.end();) {
        auto &commit = *it;
        if (!commit->isReadyFor(pageflipTarget, slop)) {
            it++;
            continue;
        }
        // commits that target the same plane(s) need to stay in the same order
        const auto &planes = commit->modifiedPlanes();
        const bool skipping = std::any_of(m_commits.begin(), it, [&planes](const auto &other) {
            return std::ranges::any_of(planes, [&other](DrmPlane *plane) {
                return other->modifiedPlanes().contains(plane);
            });
        });
        if (skipping) {
            it++;
            continue;
        }
        // find out if the modified commit order will actually work
        std::unique_ptr<DrmAtomicCommit> duplicate;
        if (front) {
            duplicate = std::make_unique<DrmAtomicCommit>(*front);
            mergeQueuedCommit(duplicate.get(), commit.get());
            if (!duplicate->test()) {
                m_commitsToDelete.push_back(std::move(duplicate));
                it++;
                continue;
            }
        } else {
            if (!commit->test()) {
                it++;
                continue;
            }
            duplicate = std::make_unique<DrmAtomicCommit>(*commit);
        }
        bool success = true;
        for (const auto &otherCommit : m_commits) {
            if (otherCommit != commit) {
                mergeQueuedCommit(duplicate.get(), otherCommit.get());
                if (!duplicate->test()) {
                    success = false;
                    break;
                }
            }
        }
        m_commitsToDelete.push_back(std::move(duplicate));
        if (success) {
            if (front) {
                mergeQueuedCommit(front.get(), commit.get());
                m_commitsToDelete.push_back(std::move(commit));
            } else {
                front = std::make_unique<DrmAtomicCommit>(*commit);
                m_commitsToDelete.push_back(std::move(commit));
            }
            it = m_commits.erase(it);
        } else {
            it++;
        }
    }
    if (front) {
        m_commits.insert(m_commits.begin(), std::move(front));
    }
}

DrmCommitThread::~DrmCommitThread()
{
    if (m_thread) {
        {
            std::unique_lock lock(m_mutex);
            m_thread->requestInterruption();
            m_commitPending.notify_all();
            wakeBufferWait();
            m_ping = true;
            m_pong.notify_all();
        }
        m_thread->wait();
    }
    if (m_committed) {
        m_committed->setDefunct();
        m_gpu->addDefunctCommit(std::move(m_committed));
    }
}

void DrmCommitThread::addCommit(std::unique_ptr<DrmAtomicCommit> &&commit)
{
    const auto now = std::chrono::steady_clock::now();
    std::unique_lock lock(m_mutex);
    if (s_latencyCaptureEnabled && m_commits.empty()) {
        m_oldestQueuedAt = now;
    }
    m_commits.push_back(std::move(commit));
    m_commitGeneration++;
    TimePoint newTarget;
    if (m_tearing || m_commits.back()->isTearing()) {
        newTarget = now;
    } else if (m_vrr && now >= m_lastPageflip + m_minVblankInterval) {
        newTarget = now;
    } else {
        newTarget = estimateNextVblank(now);
    }
    m_targetPageflipTime = std::max(m_targetPageflipTime, newTarget);
    if (!m_commits.back()->areBuffersAlreadyReadable()) {
        m_commits.back()->setDeadline(m_targetPageflipTime - m_safetyMargin);
    }
    m_commitPending.notify_one();
    wakeBufferWait();
}

/*
 * Sleeps until a buffer of a queued commit becomes readable, a queued commit
 * reaches its target time, a commit is added or the thread is stopped,
 * instead of checking again every 50µs: whatever would have let the next
 * check make progress also ends the wait. The buffer references keep the
 * polled file descriptors open while the lock is dropped. Returns false when
 * no queued buffer is unreadable, so only time is left to wait for.
 */
DrmCommitThread::BufferWaitResult DrmCommitThread::waitForBuffers(std::unique_lock<std::mutex> &lock, std::optional<TimePoint> maxDeadline)
{
    if (!m_bufferWaitWake.isValid() || m_thread->isInterruptionRequested()) {
        return BufferWaitResult::Failed;
    }
    m_waitBuffers.clear();
    std::optional<TimePoint> deadline = maxDeadline;
    const auto slop = pageflipSlop();
    for (const auto &commit : m_commits) {
        commit->addUnreadableBuffers(m_waitBuffers);
        const auto readyTarget = commit->earliestReadyTarget(slop);
        if (readyTarget && *readyTarget > m_targetPageflipTime) {
            deadline = std::min(deadline.value_or(*readyTarget), *readyTarget);
        }
    }
    if (m_waitBuffers.empty()) {
        return BufferWaitResult::NoUnreadableBuffers;
    }
    m_waitFds.clear();
    m_waitBufferSpans.clear();
    m_waitFds.push_back(pollfd{.fd = m_bufferWaitWake.get(), .events = POLLIN, .revents = 0});
    for (const auto &buffer : m_waitBuffers) {
        const size_t firstIdx = m_waitFds.size();
        buffer->addReadinessFds(m_waitFds);
        m_waitBufferSpans.push_back(WaitBufferSpan{
            .firstFdIndex = firstIdx,
            .fdCount = m_waitFds.size() - firstIdx,
        });
    }
    if (m_waitFds.size() == 1) {
        for (const auto &buffer : m_waitBuffers) {
            buffer->markReadable();
        }
        m_waitBuffers.clear();
        m_waitBufferSpans.clear();
        return BufferWaitResult::Ready;
    }
    timespec timeout{};
    if (deadline) {
        const auto remaining = std::max<std::chrono::nanoseconds>(*deadline - std::chrono::steady_clock::now(), 0ns);
        timeout.tv_sec = std::chrono::duration_cast<std::chrono::seconds>(remaining).count();
        timeout.tv_nsec = (remaining - std::chrono::seconds(timeout.tv_sec)).count();
    }
    m_waitingForBuffers = true;
    lock.unlock();
    const int ready = ppoll(m_waitFds.data(), m_waitFds.size(), deadline ? &timeout : nullptr, nullptr);
    const int pollError = errno;
    lock.lock();
    m_waitingForBuffers = false;
    if (ready < 0 && pollError != EINTR) {
        m_waitBuffers.clear();
        m_waitBufferSpans.clear();
        qCWarning(KWIN_DRM, "Waiting for buffers failed: %s", strerror(pollError));
        return BufferWaitResult::Failed;
    }
    if (m_waitFds.front().revents & POLLIN) {
        uint64_t count;
        std::ignore = read(m_bufferWaitWake.get(), &count, sizeof(count));
    }
    for (size_t i = 1; i < m_waitFds.size(); ++i) {
        const short revents = m_waitFds[i].revents;
        if ((revents & (POLLERR | POLLHUP | POLLNVAL)) && !(revents & POLLIN)) {
            m_waitBuffers.clear();
            m_waitBufferSpans.clear();
            qCWarning(KWIN_DRM, "Buffer readiness fd reported error revents=0x%x; falling back to timed retry", revents);
            return BufferWaitResult::Failed;
        }
    }
    // A sync_file fd is monotonic once signaled: mark any buffer whose wait fds
    // all reported POLLIN readable so the immediately following isReadyFor()
    // skips redundant poll() syscalls.
    for (size_t b = 0; b < m_waitBuffers.size(); ++b) {
        const auto &span = m_waitBufferSpans[b];
        if (span.fdCount == 0) {
            m_waitBuffers[b]->markReadable();
            continue;
        }
        if (m_waitBuffers[b]->syncFd().isValid() && span.fdCount == 1 && (m_waitFds[span.firstFdIndex].revents & POLLIN)) {
            m_waitBuffers[b]->markReadable();
        }
    }
    m_waitBuffers.clear();
    m_waitBufferSpans.clear();
    return BufferWaitResult::Ready;
}

void DrmCommitThread::wakeBufferWait()
{
    if (m_waitingForBuffers) {
        const uint64_t one = 1;
        std::ignore = write(m_bufferWaitWake.get(), &one, sizeof(one));
    }
}

void DrmCommitThread::setPendingCommit(std::unique_ptr<DrmLegacyCommit> &&commit)
{
    m_committed = std::move(commit);
    m_committedTrains = false;
}

void DrmCommitThread::clearDroppedCommits()
{
    std::unique_lock lock(m_mutex);
    m_commitsToDelete.clear();
}

// TODO reduce the default for this, once we have a more accurate way to know when an atomic commit
// is actually applied. Waiting for the commit returning seems to work on Intel and AMD, but not with NVidia
static const std::chrono::microseconds s_safetyMarginMinimum{environmentVariableIntValue("KWIN_DRM_OVERRIDE_SAFETY_MARGIN").value_or(1000)};

std::chrono::nanoseconds DrmCommitThread::setModeInfo(uint32_t maximum, std::chrono::nanoseconds vblankTime)
{
    std::unique_lock lock(m_mutex);
    const auto minVblankInterval = std::chrono::nanoseconds(1'000'000'000'000ull / maximum);
    // the kernel rejects commits that happen during vblank
    // the 1.5ms on top of that was chosen experimentally, for the time it takes to commit + scheduling inaccuracies
    const auto stockSafetyMargin = vblankTime + s_safetyMarginMinimum;
    if (minVblankInterval != m_minVblankInterval || stockSafetyMargin != m_stockSafetyMargin) {
        m_learnedSafetyMargin.reset(minVblankInterval, stockSafetyMargin);
        m_commitOverhead.reset(minVblankInterval);
        m_committedTrains = false;
    }
    m_minVblankInterval = minVblankInterval;
    m_stockSafetyMargin = stockSafetyMargin;
    m_baseSafetyMargin = currentBaseSafetyMargin();
    m_additionalSafetyMargin = currentAdditionalSafetyMargin();
    m_safetyMargin = m_baseSafetyMargin + m_additionalSafetyMargin;
    return m_safetyMargin;
}

std::chrono::nanoseconds DrmCommitThread::pageFlipped(std::chrono::nanoseconds timestamp)
{
    std::unique_lock lock(m_mutex);
    if (s_latencyCaptureEnabled && m_pendingCommitTelemetry) {
        const auto callbackTime = std::chrono::steady_clock::now();
        writeCommitTelemetry(*m_pendingCommitTelemetry, true, timestamp, callbackTime);
        m_pendingCommitTelemetry.reset();
    }
    if (m_pageflipTimeoutDetected) {
        qCCritical(KWIN_DRM, "Pageflip arrived after all, %lums after the commit", std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - m_lastCommitTime).count());
        m_pageflipTimeoutDetected = false;
    }
    m_lastPageflip = TimePoint(timestamp);
    learnFromPageflip(m_lastPageflip);
    m_baseSafetyMargin = currentBaseSafetyMargin();
    m_additionalSafetyMargin = currentAdditionalSafetyMargin();
    m_safetyMargin = m_baseSafetyMargin + m_additionalSafetyMargin;
    m_committed.reset();
    if (!m_commits.empty()) {
        m_targetPageflipTime = estimateNextVblank(std::chrono::steady_clock::now());
        m_commitPending.notify_all();
    }
    return m_safetyMargin;
}

DrmCommitThread::PendingCommitTelemetry DrmCommitThread::commitTelemetry(const DrmAtomicCommit &commit, TimePoint submitStart, TimePoint submitEnd, uint64_t queueDepth)
{
    return PendingCommitTelemetry{
        .sequence = ++m_latencySequence,
        .target = m_targetPageflipTime,
        .queuedAt = m_oldestQueuedAt,
        .submitStart = submitStart,
        .submitEnd = submitEnd,
        .queueAge = m_oldestQueuedAt == TimePoint{} ? 0ns : std::max(submitStart - m_oldestQueuedAt, 0ns),
        .safetyMargin = m_safetyMargin,
        .baseSafetyMargin = m_baseSafetyMargin,
        .provenUnsafeLead = m_learnedSafetyMargin.provenUnsafeLead(),
        .readinessRetries = m_readinessRetries,
        .buffersReady = commit.buffersReadyTime(),
        .queueDepth = queueDepth,
        .vrr = commit.isVrr().value_or(m_vrr),
        .tearing = commit.isTearing(),
    };
}

void DrmCommitThread::writeCommitTelemetry(const PendingCommitTelemetry &sample, bool success, std::chrono::nanoseconds pageflipTimestamp, TimePoint callbackTime)
{
    if (!m_latencyOutput) {
        return;
    }
    *m_latencyOutput << sample.sequence << "," << sample.target.time_since_epoch().count() << "," << sample.queuedAt.time_since_epoch().count() << "," << sample.submitStart.time_since_epoch().count() << "," << sample.submitEnd.time_since_epoch().count()
                     << "," << (sample.submitEnd - sample.submitStart).count() << "," << sample.queueAge.count() << "," << sample.queueDepth << "," << sample.readinessRetries
                     << "," << sample.safetyMargin.count() << "," << sample.baseSafetyMargin.count() << "," << (sample.vrr ? 1 : 0) << "," << (sample.tearing ? 1 : 0) << "," << (success ? 1 : 0)
                     << "," << pageflipTimestamp.count() << "," << callbackTime.time_since_epoch().count() << "," << std::max(callbackTime - sample.submitEnd, 0ns).count()
                     << "," << sample.provenUnsafeLead.count() << ",";
    if (sample.buffersReady) {
        *m_latencyOutput << sample.buffersReady->count();
    }
    *m_latencyOutput << "\n";
    if (++m_latencyRowsSinceFlush == LatencyExperiment::s_captureFlushRows) {
        m_latencyOutput->flush();
        m_latencyRowsSinceFlush = 0;
    }
}

std::chrono::nanoseconds DrmCommitThread::currentBaseSafetyMargin() const
{
    return LatencyExperiment::adaptiveSafetyMargin() ? m_learnedSafetyMargin.allowance() : m_stockSafetyMargin;
}

std::chrono::nanoseconds DrmCommitThread::currentAdditionalSafetyMargin() const
{
    return LatencyExperiment::adaptiveSafetyMargin() ? m_commitOverhead.allowance() : m_stockAdditionalSafetyMargin;
}

std::chrono::nanoseconds DrmCommitThread::pageflipSlop() const
{
    if (LatencyExperiment::adaptiveSafetyMargin() && m_minVblankInterval > 0ns) {
        return std::min<std::chrono::nanoseconds>(DrmAtomicCommit::s_defaultPageflipSlop, std::max(m_minVblankInterval / 16, 1ns));
    }
    return DrmAtomicCommit::s_defaultPageflipSlop;
}

void DrmCommitThread::learnFromPageflip(TimePoint pageflip)
{
    if (!m_committedTrains) {
        return;
    }
    m_committedTrains = false;
    // On a fixed refresh the flip lands on the target vblank or a whole refresh
    // later. Anything else is not a fixed-refresh flip -- the output ran off its
    // grid, or the timing changed underneath the commit -- and says nothing
    // about the allowance.
    const auto tolerance = m_minVblankInterval / 8;
    const auto error = pageflip - m_committedTarget;
    if (std::chrono::abs(error) <= tolerance) {
        m_learnedSafetyMargin.addOutcome(m_committedLead, true);
    } else if (std::chrono::abs(error - m_minVblankInterval) <= tolerance) {
        m_learnedSafetyMargin.addOutcome(m_committedLead, false);
    }
}

bool DrmCommitThread::pageflipsPending()
{
    std::unique_lock lock(m_mutex);
    return !m_commits.empty() || m_committed;
}

uint64_t DrmCommitThread::failedCommitEpoch() const
{
    return m_failedCommitEpoch.load(std::memory_order_acquire);
}

TimePoint DrmCommitThread::estimateNextVblank(TimePoint now) const
{
    // the pageflip timestamp may be in the future
    const uint64_t pageflipsSince = now >= m_lastPageflip ? (now - m_lastPageflip) / m_minVblankInterval : 0;
    return m_lastPageflip + m_minVblankInterval * (pageflipsSince + 1);
}

void DrmCommitThread::handlePing()
{
    // this will process the pageflip and call pageFlipped if there is one
    m_gpu->dispatchEvents();
    std::unique_lock lock(m_mutex);
    m_ping = true;
    m_pong.notify_one();
}

}
