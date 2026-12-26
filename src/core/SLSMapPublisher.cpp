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
#include <deque>
#include <iterator>
#include <utility>
#include "spdlog/spdlog.h"

#include "SLSMapPublisher.hpp"
#include "SLSLog.hpp"

namespace
{
// As long as libsrt may keep the memory of a closed connection.
constexpr int64_t HELD_MEDIA_PAUSE_MS = 2000;
} // namespace

/**
 * CSLSMapPublisher class implementation
 */

CSLSMapPublisher::CSLSMapPublisher() {}
CSLSMapPublisher::~CSLSMapPublisher()
{
    clear();
}

int CSLSMapPublisher::set_conf(std::string key, sls_conf_base_t *ca)
{
    CSLSLock lock(&m_rwclock, true);
    // Check if publisher with this name already exists
    if (m_map_uplive_2_conf.count(key) > 0)
    {
        return SLS_ERROR;
    }
    m_map_uplive_2_conf[key] = ca;
    return SLS_OK;
}

int CSLSMapPublisher::set_live_2_uplive(std::string strLive, std::string strUplive)
{
    CSLSLock lock(&m_rwclock, true);
    // Check if player with this name already exists
    if (m_map_live_2_uplive.count(strLive) > 0)
    {
        return SLS_ERROR;
    }
    m_map_live_2_uplive[strLive] = strUplive;
    return SLS_OK;
}

int CSLSMapPublisher::set_push_2_publisher(const std::string &app_streamname, std::shared_ptr<CSLSRole> role,
                                           const CSLSRole *predecessor)
{
    CSLSLock lock(&m_rwclock, true);
    std::map<std::string, std::shared_ptr<CSLSRole>>::iterator it;
    it = m_map_push_2_publisher.find(app_streamname);
    if (it != m_map_push_2_publisher.end())
    {
        const std::shared_ptr<CSLSRole> &cur_role = it->second;
        if (cur_role && cur_role.get() != predecessor)
        {
            spdlog::error("[{}] CSLSMapPublisher::set_push_2_publisher, failed, cur_role={}, exist, app_streamname={}, "
                          "m_map_push_2_publisher.size()={:d}.",
                          fmt::ptr(this), fmt::ptr(cur_role.get()), app_streamname.c_str(),
                          m_map_push_2_publisher.size());
            return SLS_ERROR;
        }
    }

    spdlog::info("[{}] CSLSMapPublisher::set_push_2_publisher, ok, {}={}, app_streamname={}, "
                 "m_map_push_2_publisher.size()={:d}.",
                 fmt::ptr(this), role->get_role_name(), fmt::ptr(role.get()), app_streamname.c_str(),
                 m_map_push_2_publisher.size() + 1);
    m_map_push_2_publisher[app_streamname] = std::move(role);
    return SLS_OK;
}

std::string CSLSMapPublisher::get_uplive(std::string key_app)
{
    CSLSLock lock(&m_rwclock, false);
    std::string uplive_app = "";
    std::map<std::string, std::string>::iterator it;
    it = m_map_live_2_uplive.find(key_app); // is publisher?
    if (it != m_map_live_2_uplive.end())
    {
        uplive_app = it->second;
    }
    return uplive_app;
}

sls_conf_base_t *CSLSMapPublisher::get_ca(std::string key_app)
{
    CSLSLock lock(&m_rwclock, false);
    sls_conf_base_t *ca = NULL;
    std::map<std::string, sls_conf_base_t *>::iterator it;
    it = m_map_uplive_2_conf.find(key_app);
    if (it == m_map_uplive_2_conf.end())
    {
        return ca;
    }
    ca = it->second;
    return ca;
}

std::shared_ptr<CSLSRole> CSLSMapPublisher::get_publisher(std::string strAppStreamName)
{
    CSLSLock lock(&m_rwclock, false);

    // Copy the shared_ptr under the read lock so the caller holds a reference
    // that keeps the role alive even if the worker thread erases the map entry
    // (and drops its own reference) immediately after we return.
    std::shared_ptr<CSLSRole> publisher;
    std::map<std::string, std::shared_ptr<CSLSRole>>::iterator item;
    item = m_map_push_2_publisher.find(strAppStreamName);
    if (item != m_map_push_2_publisher.end())
    {
        publisher = item->second;
    }
    return publisher;
}

std::vector<std::string> CSLSMapPublisher::get_publisher_names()
{
    // Read lock: the worker thread mutates m_map_push_2_publisher concurrently
    // (set_push_2_publisher / remove), so iterating it unlocked is a data race.
    CSLSLock lock(&m_rwclock, false);
    std::vector<std::string> ret;
    for (const auto &val : m_map_push_2_publisher)
    {
        ret.push_back(val.first);
    }
    return ret;
}

std::map<std::string, std::shared_ptr<CSLSRole>> CSLSMapPublisher::get_publishers()
{
    CSLSLock lock(&m_rwclock, false); // Read lock
    // Return a copy of the map under the read lock. Copying bumps every
    // role's refcount, so each publisher stays alive for as long as the
    // caller holds the returned map — no role can be freed mid-iteration
    // even if the worker thread removes it concurrently.
    return m_map_push_2_publisher;
}

int CSLSMapPublisher::remove(CSLSRole *role)
{
    int ret = SLS_ERROR;

    CSLSLock lock(&m_rwclock, true);

    for (auto it = m_map_push_2_publisher.begin(); it != m_map_push_2_publisher.end(); ++it)
    {
        if (role == it->second.get())
        {
            spdlog::info("[{}] CSLSMapPublisher::remove, {}={}, live_key={}.", fmt::ptr(this),
                         it->second->get_role_name(), fmt::ptr(it->second.get()), it->first.c_str());
            m_map_push_2_publisher.erase(it);
            ret = SLS_OK;
            break;
        }
    }
    return ret;
}

void CSLSMapPublisher::add_waiting(const std::string &app_streamname, std::shared_ptr<CSLSRole> role)
{
    CSLSLock lock(&m_rwclock, true);
    m_map_waiting.emplace(app_streamname, std::move(role));
}

void CSLSMapPublisher::remove_waiting(const std::string &app_streamname, const CSLSRole *role)
{
    CSLSLock lock(&m_rwclock, true);
    const auto waiting = m_map_waiting.equal_range(app_streamname);
    const auto it =
        std::find_if(waiting.first, waiting.second, [role](const auto &entry) { return entry.second.get() == role; });
    if (it != waiting.second)
        m_map_waiting.erase(it);
}

bool CSLSMapPublisher::request_kick(const std::string &app_streamname)
{
    // One lock for both: a waiting role becomes the owner before it leaves the
    // waiting ones, so it is always in at least one of them.
    CSLSLock lock(&m_rwclock, false);
    bool found = false;
    const auto owner = m_map_push_2_publisher.find(app_streamname);
    if (owner != m_map_push_2_publisher.end() && owner->second)
    {
        owner->second->request_kick();
        found = true;
    }
    const auto waiting = m_map_waiting.equal_range(app_streamname);
    for (auto it = waiting.first; it != waiting.second; ++it)
    {
        it->second->request_kick();
        found = true;
    }
    return found;
}

void CSLSMapPublisher::limit_held_packets(int64_t max_packets, int64_t now_ms)
{
    struct Stream
    {
        int64_t held = 0;
        std::deque<std::pair<CSLSRole *, int>> sessions; // oldest first
    };
    std::map<std::string, Stream> streams;
    int64_t total = 0;
    const auto collect = [&](const auto &roles)
    {
        for (const auto &[name, role] : roles)
        {
            const int held = role ? role->held_packets() : 0;
            if (held == 0)
                continue;
            Stream &stream = streams[name];
            stream.sessions.emplace_back(role.get(), held);
            stream.held += held;
            total += held;
        }
    };
    // Exclusive, so that two listeners do not both act on one excess.
    CSLSLock lock(&m_rwclock, true);
    collect(m_map_push_2_publisher);
    collect(m_map_waiting);
    for (auto it = m_map_paused_until.begin(); it != m_map_paused_until.end();)
        it = it->second <= now_ms ? m_map_paused_until.erase(it) : std::next(it);
    while (total > max_packets)
    {
        auto &[name, stream] = *std::max_element(
            streams.begin(), streams.end(), [](const auto &a, const auto &b) { return a.second.held < b.second.held; });
        const auto [role, held] = stream.sessions.front();
        spdlog::info("[{}] CSLSMapPublisher::limit_held_packets, departed publishers hold {:d} packets, limit={:d}, "
                     "dropping {:d} of stream={}.",
                     fmt::ptr(this), total, max_packets, held, name);
        role->cut_drain();
        m_map_paused_until[name] = now_ms + HELD_MEDIA_PAUSE_MS;
        stream.sessions.pop_front();
        stream.held -= held;
        total -= held;
    }
}

bool CSLSMapPublisher::is_paused(const std::string &app_streamname, int64_t now_ms)
{
    CSLSLock lock(&m_rwclock, false);
    const auto it = m_map_paused_until.find(app_streamname);
    return it != m_map_paused_until.end() && now_ms < it->second;
}

void CSLSMapPublisher::clear()
{
    CSLSLock lock(&m_rwclock, true);
    spdlog::debug("[{}] CSLSMapPublisher::clear", fmt::ptr(this));
    m_map_waiting.clear();
    m_map_paused_until.clear();
    m_map_push_2_publisher.clear();
    m_map_live_2_uplive.clear();
    m_map_uplive_2_conf.clear();
}
