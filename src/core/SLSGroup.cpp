
/**
 * The MIT License (MIT)
 *
 * Copyright (c) 2019-2020 Edward.Wu
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy of
 * this software and associated documentation files (the "Software"), to deal in
 * the Software without restriction, including without limitation the rights to
 * use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of
 * the Software, and to permit persons to whom the Software is furnished to do so,
 * subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all
 * copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS
 * FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR
 * COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER
 * IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN
 * CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
 */

#include <errno.h>
#include <string.h>
#include <algorithm>
#include "spdlog/spdlog.h"

#include "SLSGroup.hpp"
#include "SLSLog.hpp"

// Max time the worker blocks in srt_epoll_wait when nothing is ready.
// Since players/pushers are no longer permanently armed for
// SRT_EPOLL_OUT (see CSLSSrt::libsrt_add_to_epoll), egress is driven by
// the worker's periodic pass over the publisher ring; for a viewer whose
// publisher lives in a *different* worker, this timeout is therefore the
// worst-case forwarding latency (that worker has no SRT event to wake it
// when ring data arrives). 10ms keeps cross-worker egress latency well
// inside any viewer's TSBPD budget while costing only ~100 idle wakeups
// per second per worker (each a tiny no-op pass), with no busy-spin
// because nothing is permanently writable.
#define POLLING_TIME 10

// Housekeeping cadence (idle_check). Decoupled from POLLING_TIME so the
// per-role srt_getsockstate sweep and role-list pops run at a steady
// ~20 Hz regardless of how often the egress tick fires. See
// maybe_idle_check.
#define IDLE_CHECK_INTERVAL 50

// Admission deadline for the handoff backlog: a role accepted by a listener
// but not adopted by this worker within this window (because the worker is at
// m_worker_connections) is reaped so it cannot pin its socket/ring forever.
#define HANDOFF_ADMISSION_TTL_MS 5000

/**
 * CSLSGroup class implementation
 */

CSLSGroup::CSLSGroup()
{
    m_list_role = NULL;
    m_worker_connections = 100;
    m_worker_number = 0;
    m_reload = false;

    m_stat_post_last_tm_ms = sls_steady_ms();
    m_stat_post_interval = 5; // 5s default
    m_last_idle_check_ms = 0; // force idle_check on the first iteration
}
CSLSGroup::~CSLSGroup()
{
    spdlog::trace("[{}] CSLSGroup::~CSLSGroup(), role={}", fmt::ptr(this), fmt::ptr(m_list_role));
    // Note: m_list_role is NOT owned by CSLSGroup, it's shared from CSLSManager
    // CSLSManager is responsible for deleting it, so we just set it to NULL
    m_list_role = NULL;
}

int CSLSGroup::start()
{
    spdlog::info("[{}] CSLSGroup::start, worker_number={:d}.", fmt::ptr(this), m_worker_number);
    // do something here
    return CSLSEpollThread::start();
}

int CSLSGroup::stop()
{
    int ret = 0;
    spdlog::info("[{}] CSLSGroup::stop, worker_number={:d}.", fmt::ptr(this), m_worker_number);
    // Kick the worker out of srt_epoll_wait so it observes m_exit
    // (set by CSLSEpollThread::stop) immediately instead of waiting for
    // the next idle timeout. Safe to call from any thread.
    wake();
    ret = CSLSEpollThread::stop();

    for (auto &role : m_list_wait_http_role)
    {
        if (role)
        {
            role->uninit();
        }
    }
    m_list_wait_http_role.clear();
    spdlog::info("[{}] CSLSGroup::stop, m_list_wait_http_role.clear, worker_number={:d}.", fmt::ptr(this),
                 m_worker_number);
    return ret;
}

void CSLSGroup::reload()
{
    m_reload.store(true, std::memory_order_release);
    // Wake the worker so the reload check (in handler()) runs without
    // waiting for the next idle timeout.
    wake();
}

void CSLSGroup::check_new_role()
{

    // first, check rolelist
    if (NULL == m_list_role)
        return;
    // m_map_role counts this worker's adopted listener role(s) alongside data
    // connections, so the usable data-connection budget is m_worker_connections
    // minus that small fixed listener count. Size worker_connections with that
    // headroom in mind.
    const SLSDispatchBand band =
        sls_worker_dispatch_band(m_map_role.size(), m_worker_connections, m_reserved_connections);
    if (band == SLSDispatchBand::FULL)
        return;

    // Inside the reserved band only roles that may use reserved capacity are
    // adopted; an unreserved player stays queued for a worker with room.
    std::shared_ptr<CSLSRole> role =
        band == SLSDispatchBand::OPEN
            ? m_list_role->pop()
            : m_list_role->pop_if([](const CSLSRole &r) { return !r.uses_unreserved_capacity(); });
    if (NULL == role)
        return;

    int fd = role->get_fd();
    if (fd == 0)
    {
        // invalid role. uninit() before dropping the reference so a role that
        // is also held in m_map_publisher (publisher / relay) removes itself
        // from that map; otherwise the stale map entry would keep the role
        // alive and reachable. The original raw delete relied on ~CSLSRole ->
        // uninit() for the same self-removal.
        role->uninit();
        return;
    }

    // A player a reload handed off before its verdict arrived is adopted only
    // once its socket can join the epoll. One whose peer already left waits in
    // the list for the verdict instead (reap_unadopted checks it there), so an
    // authorized one is not dropped without its on_close.
    if (role->defers_teardown())
    {
        const int state = role->get_sock_state();
        if (state == SLS_ERROR || state == SRTS_BROKEN || state == SRTS_CLOSED || state == SRTS_NONEXIST)
        {
            m_list_role->push(role);
            return;
        }
    }

    // add to epoll
    if (0 == role->add_to_epoll(m_eid.get()))
    {
        m_map_role[fd] = role;
        // The sender and the worker have independent deadlines. Include a
        // newly adopted role immediately, before the first periodic refresh.
        if (m_stat_post_interval > 0)
        {
            StatEntry entry{role->get_stat_info(), role};
            CSLSLock lock(&m_mutex_stat);
            m_stat_info.push_back(std::move(entry));
        }
        // Log at DEBUG level (worker operations are verbose)
        spdlog::debug("[{}] CSLSGroup::check_new_role, worker={:d}, {}={}, fd={:d}, role_map.size={:d}.",
                      fmt::ptr(this), m_worker_number, role->get_role_name(), fmt::ptr(role.get()), fd,
                      m_map_role.size());
    }
    else
    {
        spdlog::error("[{}] CSLSGroup::check_new_role, worker={:d}, {}={}, add_to_epoll failed, fd={:d}.",
                      fmt::ptr(this), m_worker_number, role->get_role_name(), fmt::ptr(role.get()), fd);
        if (role->defers_teardown())
            m_list_role->push(role); // its verdict first, as above
        else
            role->uninit();
    }
}

int CSLSGroup::handler()
{
    int ret = 0;
    int i;
    int read_len = MAX_SOCK_COUNT;
    int write_len = MAX_SOCK_COUNT;
    // System sockets (eventfd from CSLSEpollThread) returned by srt_epoll_wait.
    // Only one entry needed today (the wake fd) but room for growth.
    SYSSOCKET sys_read_socks[4];
    int sys_read_len = (int)(sizeof(sys_read_socks) / sizeof(sys_read_socks[0]));
    int sys_write_len = 0; // we never register system sockets for write events

    int handler_count = 0;

    // A retired worker stays while a handed-off player in the list still
    // waits for its verdict, so the reaper can resolve it and send the
    // on_close an authorized one is owed.
    if (m_reload.load(std::memory_order_acquire) && (m_map_role.size() == 0) &&
        !(m_list_role && m_list_role->has_deferred_teardown()))
    {
        spdlog::info("[{}] CSLSGroup::handle, worker_number={:d} stop, m_reload is true, m_map_role.size()=0.",
                     fmt::ptr(this), m_worker_number);
        // Release: this self-stop on reload must be visible to the manager
        // thread's acquire-load in CSLSManager::check_invalid (is_exit()).
        m_exit.store(true, std::memory_order_release);
        return SLS_OK;
    }

    // Event-driven wait. Blocks up to POLLING_TIME ms unless a socket
    // event fires (publisher IN, a backpressured role's OUT once its send
    // buffer drains, or any role's ERR) or wake() is called via the
    // eventfd. On timeout we still fall through to the egress pass below,
    // because writable roles are no longer permanently armed for OUT and
    // a role whose publisher lives in another worker has no SRT event to
    // wake this one when fresh ring data appears.
    ret = srt_epoll_wait(m_eid.get(), m_read_socks, &read_len, m_write_socks, &write_len, POLLING_TIME, sys_read_socks,
                         &sys_read_len, NULL, &sys_write_len);
    if (ret < 0)
    {
        ret = srt_getlasterror(NULL);
        if (ret != SRT_ETIMEOUT) // 6003: ordinary idle timeout, not an error
            CSLSSrt::libsrt_neterrno();
        // No usable read/write sets on this path; skip the read loop and
        // go straight to the egress pass + housekeeping.
        read_len = 0;
    }
    else
    {
        // Drain the wake fd if it fired. We don't care which fd
        // specifically (only one is registered today) — drain_wake_fd is
        // idempotent.
        if (sys_read_len > 0)
        {
            drain_wake_fd();
        }

        SPDLOG_TRACE("[{}] CSLSGroup::handle, worker_number={:d}, writable sock count={:d}, readable sock count={:d}.",
                     fmt::ptr(this), m_worker_number, write_len, read_len);

        // Reads: publishers and pullers. (Writable roles are serviced by
        // the egress pass below, not from m_write_socks — OUT events only
        // matter as a wake signal for backpressure recovery, which the
        // pass then handles.)
        for (i = 0; i < read_len; i++)
        {
            std::map<int, std::shared_ptr<CSLSRole>>::iterator it = m_map_role.find(m_read_socks[i]);
            if (it == m_map_role.end())
            {
                spdlog::warn("[{}] CSLSGroup::handle, worker_number={:d}, no role map readable sock={:d}, why?",
                             fmt::ptr(this), m_worker_number, m_read_socks[i]);
                continue;
            }

            CSLSRole *role = it->second.get();
            if (!role)
            {
                spdlog::warn("[{}] CSLSGroup::handle, worker_number={:d}, role is null, readable sock={:d}, why?",
                             fmt::ptr(this), m_worker_number, m_read_socks[i]);
                continue;
            }

            ret = role->handler();
            if (ret < 0)
            {
                // handle exception
                SPDLOG_TRACE("[{}] CSLSGroup::handle, worker_number={:d}, readable sock={:d} is invalid, {}={}, "
                             "readable len={:d}, role_map.size={:d}.",
                             fmt::ptr(this), m_worker_number, m_read_socks[i], role->get_role_name(), fmt::ptr(role),
                             read_len, m_map_role.size());
                role->mark_invalid();
            }
            else
            {
                handler_count += ret;
            }
        }
    }

    // Egress pass. Players/pushers register ERR-only and are driven from
    // here rather than from a permanently-armed SRT_EPOLL_OUT (which, being
    // level-triggered, would make srt_epoll_wait busy-return every
    // iteration and peg a core). Forward any newly-available publisher-ring
    // data to every writable role, then let the role arm/disarm OUT based
    // on whether it is backpressured. invalid_srt() here does not erase
    // from m_map_role (check_invalid_sock does, later), so iterating is
    // safe.
    for (std::map<int, std::shared_ptr<CSLSRole>>::iterator it = m_map_role.begin(); it != m_map_role.end(); ++it)
    {
        CSLSRole *role = it->second.get();
        if (!role)
            continue;

        // Periodic hook for every role, independent of socket events. The
        // listener uses it to complete deferred player accepts whose async
        // validation has resolved, even when no new connection arrives.
        role->on_worker_tick();

        if (!role->is_write())
            continue;

        // Already torn down this pass (or an earlier one) and just waiting
        // for check_invalid_sock to reap it. Driving it again only produces
        // "m_srt is NULL" errors at loop frequency.
        if (role->is_invalid())
            continue;

        ret = role->handler();
        if (ret < 0)
        {
            SPDLOG_TRACE(
                "[{}] CSLSGroup::handle, worker_number={:d}, egress sock={:d} is invalid, {}={}, role_map.size={:d}.",
                fmt::ptr(this), m_worker_number, it->first, role->get_role_name(), fmt::ptr(role), m_map_role.size());
            role->mark_invalid();
        }
        else
        {
            handler_count += ret;
            role->update_egress_arming();
        }
    }

    maybe_idle_check();

    // Safety floor. With nothing permanently armed for OUT the worker
    // normally parks in srt_epoll_wait (up to POLLING_TIME) when idle, so
    // this rarely fires. It only guards the case where srt_epoll_wait
    // returns immediately with events that move no bytes (e.g. a
    // backpressured role's OUT flapping while its link is congested):
    // yield briefly instead of spinning. 2ms is far below any viewer's
    // TSBPD budget so playback is unaffected.
    if (handler_count == 0)
    {
        msleep(2);
    }
    return handler_count;
}

void CSLSGroup::idle_check()
{
    check_wait_http_role();
    check_reconnect_relay();
    check_invalid_sock();
    reap_unadopted_backlog();
    check_new_role();
}

void CSLSGroup::reap_unadopted_backlog()
{
    if (NULL == m_list_role)
        return;
    int reaped = m_list_role->reap_unadopted(sls_gettime_ms(), HANDOFF_ADMISSION_TTL_MS);
    if (reaped > 0)
        spdlog::warn("[{}] CSLSGroup::reap_unadopted_backlog, worker={:d}, reaped {:d} un-adopted backlog role(s) "
                     "older than {:d}ms.",
                     fmt::ptr(this), m_worker_number, reaped, HANDOFF_ADMISSION_TTL_MS);
}

void CSLSGroup::maybe_idle_check()
{
    // Housekeeping (relay reconnects, dead-socket cleanup + per-role
    // srt_getsockstate, new-role pickup, stats) is cheap per call but
    // not free: check_invalid_sock alone issues one libsrt syscall per
    // role, each taking libsrt's global control lock. The data loop can
    // spin thousands of times/sec while a publisher streams, so running
    // this every iteration starves libsrt's own send/recv/ACK threads
    // of that lock. Gating to POLLING_TIME restores the cadence the
    // pre-eventfd loop had (its unconditional trailing msleep paced the
    // whole loop to ~POLLING_TIME) without reintroducing that sleep on
    // the data path.
    const int64_t now_ms = sls_steady_ms();
    if (now_ms - m_last_idle_check_ms < IDLE_CHECK_INTERVAL)
        return;
    m_last_idle_check_ms = now_ms;
    idle_check();
}

void CSLSGroup::check_wait_http_role()
{
    std::list<std::shared_ptr<CSLSRole>>::iterator it;
    std::list<std::shared_ptr<CSLSRole>>::iterator it_erase;
    for (it = m_list_wait_http_role.begin(); it != m_list_wait_http_role.end();)
    {
        CSLSRole *role = it->get();
        it_erase = it;
        it++;
        if (!role)
        {
            m_list_wait_http_role.erase(it_erase);
            continue;
        }
        if (SLS_ERROR == role->check_http_client())
        {
            spdlog::info("[{}] CSLSGroup::check_wait_http_role, worker_number={d}, delete {}={}.", fmt::ptr(this),
                         m_worker_number, role->get_role_name(), fmt::ptr(role));
            role->uninit();
            m_list_wait_http_role.erase(it_erase);
        }
        else
        {
            role->handler();
        }
    }
}

void CSLSGroup::check_reconnect_relay()
{
    int64_t cur_time_ms = sls_gettime_ms(); // m_cur_time_microsec;

    std::list<std::weak_ptr<CSLSRelayManager>>::iterator it_erase;
    std::list<std::weak_ptr<CSLSRelayManager>>::iterator it;
    for (it = m_list_reconnect_relay_manager.begin(); it != m_list_reconnect_relay_manager.end();)
    {
        // Pin the manager for the whole reconnect() call. An expired weak_ptr
        // means the owner (a publisher's dynamic pusher manager, or a config
        // reload clearing CSLSMapRelay) released it while this entry sat in
        // the queue -- there is nothing left to reconnect through, so drop it.
        // Before this was a weak_ptr the stale raw pointer was re-dereferenced
        // once per housekeeping pass, forever, because a failing entry is
        // never erased below.
        std::shared_ptr<CSLSRelayManager> relay_manager = it->lock();
        if (!relay_manager)
        {
            spdlog::info("[{}] CSLSGroup::check_reconnect_relay, worker_number={:d}, remove invalid relay_manager.",
                         fmt::ptr(this), m_worker_number);
            it_erase = it;
            it++;
            m_list_reconnect_relay_manager.erase(it_erase);
            continue;
        }
        int ret = relay_manager->reconnect(cur_time_ms);
        if (SLS_OK != ret)
        {
            it++;
            continue;
        }
        it_erase = it;
        it++;
        m_list_reconnect_relay_manager.erase(it_erase);
    }
}

void CSLSGroup::check_invalid_sock()
{
    bool update_stat_info = false;
    int64_t cur_time_ms = sls_gettime_ms();
    const int64_t now_ms = sls_steady_ms();
    if (now_ms - m_stat_post_last_tm_ms >= static_cast<int64_t>(m_stat_post_interval) * 1000)
    {
        update_stat_info = true;
        m_stat_post_last_tm_ms = now_ms;
    }

    // Collect this pass's per-role stats into a worker-local vector and swap it
    // into m_stat_info under a single m_mutex_stat hold AFTER the loop. The old
    // code cleared m_stat_info up front and push_back'd one role at a time, each
    // under its own lock, so a concurrent /stats reader (get_stat_info, same
    // lock) could observe the published vector empty or half-filled. Building
    // locally first lets the reader keep seeing the previous complete snapshot
    // until the new one is swapped in atomically; the lock is never held across
    // the role iteration or the get_stat_info() call.
    std::vector<StatEntry> local_stat_info;
    if (update_stat_info)
        local_stat_info.reserve(m_map_role.size());

    std::map<int, std::shared_ptr<CSLSRole>>::iterator it;
    std::map<int, std::shared_ptr<CSLSRole>>::iterator it_erase;
    for (it = m_map_role.begin(); it != m_map_role.end();)
    {
        std::shared_ptr<CSLSRole> role = it->second;
        it_erase = it;
        it++;
        if (!role)
        {
            m_map_role.erase(it_erase);
            continue;
        }

        if (update_stat_info)
        {
            local_stat_info.push_back({role->get_stat_info(), role});
        }

        int state = role->get_state(cur_time_ms);
        if (SLS_RS_INVALID == state || SLS_RS_UNINIT == state)
        {
            spdlog::info("[{}] CSLSGroup::check_invalid_sock, worker_number={:d}, {}={} stream={}, invalid sock={:d}, "
                         "state={:d}, role_map.size={:d}.",
                         fmt::ptr(this), m_worker_number, role->get_role_name(), fmt::ptr(role.get()),
                         role->get_map_data_key(), role->get_fd(), state, m_map_role.size());
            // check relay
            if (role->is_reconnect())
            {
                CSLSRelay *relay = (CSLSRelay *)role.get();
                std::shared_ptr<CSLSRelayManager> relay_manager = relay->lock_relay_manager();
                if (!relay_manager)
                {
                    // Detached child: its publisher tore down the dynamic pusher
                    // manager, so there is nothing to reconnect through. Skip so
                    // we never enqueue (and later deref) a freed manager.
                    spdlog::info("[{}] CSLSGroup::check_invalid_sock, worker_number={:d}, {}={}, detached relay, skip "
                                 "reconnect.",
                                 fmt::ptr(this), m_worker_number, role->get_role_name(), fmt::ptr(role.get()));
                }
                else if (std::find_if(m_list_reconnect_relay_manager.begin(), m_list_reconnect_relay_manager.end(),
                                      [&relay_manager](const std::weak_ptr<CSLSRelayManager> &queued)
                                      { return queued.lock() == relay_manager; }) !=
                         m_list_reconnect_relay_manager.end())
                {
                    // De-dup: already queued (e.g. several of this manager's
                    // upstreams dropped at once). A duplicate would have one
                    // check_reconnect_relay pass process the same manager twice.
                    spdlog::debug("[{}] CSLSGroup::check_invalid_sock, worker_number={:d}, {}={}, manager already "
                                  "queued, skip duplicate.",
                                  fmt::ptr(this), m_worker_number, role->get_role_name(), fmt::ptr(role.get()));
                }
                else
                {
                    m_list_reconnect_relay_manager.push_back(relay_manager);
                    spdlog::info("[{}] CSLSGroup::check_invalid_sock, worker_number={:d}, {}={}, need reconnect.",
                                 fmt::ptr(this), m_worker_number, role->get_role_name(), fmt::ptr(role.get()));
                }
            }

            role->uninit();
            if (SLS_OK == role->check_http_client())
            {
                m_list_wait_http_role.push_back(role);
                spdlog::info(
                    "[{}] CSLSGroup::check_invalid_sock, worker_number={:d}, {}={}, put into m_list_wait_http_role.",
                    fmt::ptr(this), m_worker_number, role->get_role_name(), fmt::ptr(role.get()));
            }
            else
            {
                spdlog::info("[{}] CSLSGroup::check_invalid_sock, worker_number={:d}, {}={} stream={}, delete.",
                             fmt::ptr(this), m_worker_number, role->get_role_name(), fmt::ptr(role.get()),
                             role->get_map_data_key());
            }
            m_map_role.erase(it_erase);
            continue;
        }
    }

    if (update_stat_info)
    {
        CSLSLock lock(&m_mutex_stat);
        m_stat_info.swap(local_stat_info);
    }
}

void CSLSGroup::clear()
{
    spdlog::info("[{}] CSLSGroup::clear, worker_number={:d}, role_map.size={:d}.", fmt::ptr(this), m_worker_number,
                 m_map_role.size());
    for (auto &entry : m_map_role)
    {
        CSLSRole *role = entry.second.get();
        if (role)
        {
            spdlog::info("[{}] CSLSGroup::clear, worker_number={:d}, delete {}={}.", fmt::ptr(this), m_worker_number,
                         role->get_role_name(), fmt::ptr(role));
            role->uninit();
        }
    }
    m_map_role.clear();
}

void CSLSGroup::set_role_list(CSLSRoleList *list_role)
{
    m_list_role = list_role;
}

void CSLSGroup::set_worker_number(int n)
{
    m_worker_number = n;
}

void CSLSGroup::set_worker_connections(unsigned int n)
{
    m_worker_connections = n;
}

void CSLSGroup::set_reserved_connections(unsigned int n)
{
    m_reserved_connections = n;
}

void CSLSGroup::set_stat_post_interval(int interval)
{
    m_stat_post_interval = interval;
}

void CSLSGroup::get_stat_info(vector<stat_info_t> &info)
{
    CSLSLock lock(&m_mutex_stat);
    // A cached snapshot may span several bitrate intervals. Read the atomic
    // rate at POST time without keeping the connection alive between posts.
    const int64_t now_ms = sls_steady_ms();
    for (const auto &entry : m_stat_info)
    {
        const auto role = entry.role.lock();
        // A pending close callback can outlive the connection. Check the
        // atomic lifecycle state without running worker teardown from here.
        if (!role || !role->is_initialized())
            continue;
        info.push_back(entry.info);
        info.back().kbitrate = role->get_bitrate(now_ms);
    }
}
