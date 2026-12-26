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

#pragma once

#include <map>
#include <memory>
#include <string>
#include <vector>

#include "conf.hpp"
#include "SLSLock.hpp"
#include "SLSRole.hpp"

class CSLSMapPublisher
{
public:
    CSLSMapPublisher();
    virtual ~CSLSMapPublisher();

    int set_conf(std::string key, sls_conf_base_t *ca);
    int set_live_2_uplive(std::string strLive, std::string strUplive);
    // Fails if another role holds the name, unless that role is `predecessor`.
    int set_push_2_publisher(const std::string &app_streamname, std::shared_ptr<CSLSRole> role,
                             const CSLSRole *predecessor = nullptr);
    int remove(CSLSRole *role);
    void clear();

    // A publisher its listener still holds back. It does not own the name yet,
    // but request_kick() has to reach it.
    void add_waiting(const std::string &app_streamname, std::shared_ptr<CSLSRole> role);
    void remove_waiting(const std::string &app_streamname, const CSLSRole *role);
    // Asks the owner of the name and everyone waiting for it to end. False if
    // there is nobody. Any thread.
    bool request_kick(const std::string &app_streamname);
    // Bounds what departed publishers hold in total, on air and waiting. The
    // stream that holds most loses its oldest session first, so a flood under
    // one name cannot cost another stream its end. That stream is then paused:
    // libsrt frees the memory of a closed connection up to two seconds late, so
    // new ones would fill it faster than it is freed. Any thread.
    void limit_held_packets(int64_t max_packets, int64_t now_ms);
    // Whether the stream may not have another publisher yet. Any thread.
    bool is_paused(const std::string &app_streamname, int64_t now_ms);

    std::string get_uplive(std::string key_app);
    sls_conf_base_t *get_ca(std::string key_app);

    // Returns a shared_ptr COPY taken under the read lock, so the caller owns a
    // reference for the whole time it uses the publisher. This is the core of
    // the cross-thread UAF fix: the worker thread can erase the map entry (and
    // drop its own reference) while the HTTP stats / control thread still holds
    // this copy — the role object stays alive until the caller is done.
    std::shared_ptr<CSLSRole> get_publisher(std::string strAppStreamName);
    std::vector<std::string> get_publisher_names();
    std::map<std::string, std::shared_ptr<CSLSRole>> get_publishers();

private:
    std::map<std::string, std::string> m_map_live_2_uplive;                  // 'hostname/live':'hostname/uplive'
    std::map<std::string, sls_conf_base_t *> m_map_uplive_2_conf;            // 'hostname/uplive':sls_app_conf_t
    std::map<std::string, std::shared_ptr<CSLSRole>> m_map_push_2_publisher; // 'hostname/uplive/steam_name':publisher'
    std::multimap<std::string, std::shared_ptr<CSLSRole>> m_map_waiting;     // the same names, not published yet
    std::map<std::string, int64_t> m_map_paused_until;                       // the same names, steady clock ms

    CSLSRWLock m_rwclock;
};
