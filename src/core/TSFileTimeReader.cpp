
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

#include <sys/stat.h>
#include <sys/types.h>
#include <cstdarg>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "spdlog/spdlog.h"

#include "SLSLog.hpp"
#include "TSFileTimeReader.hpp"
#include "util.hpp"

#define RTS_PACK_LEN (TS_UDP_LEN + sizeof(int64_t))
#define RTS_BUF_SIZE (RTS_PACK_LEN * 100)

bool sls_recording_write_all(int fd, const void *data, size_t size)
{
    auto bytes = static_cast<const uint8_t *>(data);
    while (size)
    {
        ssize_t n = ::write(fd, bytes, size);
        if (n < 0 && errno == EINTR)
            continue;
        if (n == 0)
            errno = EIO;
        if (n <= 0)
            return false;
        bytes += n;
        size -= n;
    }
    return true;
}

static int read_record(int fd, uint8_t *data, int size)
{
    int used = 0;
    while (used < size)
    {
        ssize_t n = ::read(fd, data + used, size - used);
        if (n < 0 && errno == EINTR)
            continue;
        if (n < 0)
            return -1;
        if (!n)
            break;
        // read returns at most size - used bytes, so the sum fits in int.
        used += static_cast<int>(n);
    }
    return used;
}

CTSFileTimeReader::CTSFileTimeReader()
{
    m_rts_fd = -1;
    m_loop = true;
    m_dts_pid = INVALID_PID;
    m_dts = INVALID_DTS_PTS;
    m_pts = INVALID_DTS_PTS;
    m_readed_count = 0;
    m_udp_duration = 0;

    memset(m_file_name, 0, URL_MAX_LEN);
}

CTSFileTimeReader::~CTSFileTimeReader()
{
    close();
}

int CTSFileTimeReader::open(const char *ts_file_name, bool loop)
{
    if (NULL == ts_file_name || strlen(ts_file_name) == 0)
    {
        spdlog::info("[{}] CTSFileTimeReader::open, wrong file_name='{}'.", fmt::ptr(this), m_file_name);
        return SLS_ERROR;
    }

    if (generate_rts_file(ts_file_name) != SLS_OK)
    {
        spdlog::error("Cannot prepare timestamp cache for '{}'", ts_file_name);
        return SLS_ERROR;
    }
    m_array_data.setSize(RTS_BUF_SIZE);

    m_loop = loop;
    m_readed_count = 0;
    spdlog::info("[{}] CTSFileTimeReader::open, ok, fd={:d}, file_name='{}', loop={:d}.", fmt::ptr(this), m_rts_fd,
                 m_file_name, m_loop);
    return SLS_OK;
}

int CTSFileTimeReader::close()
{
    if (m_rts_fd >= 0)
    {
        spdlog::info("[{}] CTSFileTimeReader::close, ok, fd={:d}, file_name='{}'.", fmt::ptr(this), m_rts_fd,
                     m_file_name);
        ::close(m_rts_fd);
        m_rts_fd = -1;
    }
    return SLS_OK;
}

int CTSFileTimeReader::get(uint8_t *data, int size, int64_t &tm_ms, bool &jitter)
{
    jitter = false;
    if (m_rts_fd < 0)
    {
        spdlog::error("[{}] CTSFileTimeReader::get, failed, fd={:d}, file_name='{}'.", fmt::ptr(this), m_rts_fd,
                      m_file_name);
        return SLSERROR(EIO);
    }

    if (m_array_data.count() == 0)
    {
        uint8_t rts_data[RTS_BUF_SIZE];
        int n = read_record(m_rts_fd, rts_data, RTS_BUF_SIZE);
        if (n == 0 && !m_loop && m_readed_count > 0)
            return SLSERROR_EOF;
        if (n == 0 && m_loop)
        {
            // Keep the validated inode even if the path has since changed.
            if (lseek(m_rts_fd, 0, SEEK_SET) < 0)
                return SLSERROR(EIO);
            m_readed_count = 0;
            n = read_record(m_rts_fd, rts_data, RTS_BUF_SIZE);
        }
        if (n <= 0 || n % RTS_PACK_LEN)
        {
            spdlog::error("Timestamp cache read failed or incomplete: '{}'", m_file_name);
            return SLSERROR(EIO);
        }
        m_array_data.put(rts_data, n);
    }

    int64_t rts = INVALID_DTS_PTS;
    int ret = m_array_data.get((uint8_t *)&rts, sizeof(rts));
    if (ret != sizeof(rts))
    {
        spdlog::error("[{}] CTSFileTimeReader::get, failed, m_array_data.get rts, file='{}', ret={:d}.", fmt::ptr(this),
                      m_file_name, ret);
        return SLSERROR(EIO);
    }
    tm_ms = rts / 90; // rts is 90K clock

    ret = m_array_data.get(data, size);
    if (ret > 0)
    {
        m_readed_count += ret;
    }
    if (ret != size)
    {
        spdlog::error("[{}] CTSFileTimeReader::get, failed, m_array_data.get data, file='{}', ret={:d}, not {:d}.",
                      fmt::ptr(this), m_file_name, ret, size);
        return SLSERROR(EIO);
    }
    return SLS_OK;
}

int64_t CTSFileTimeReader::generate_rts_file(const char *ts_file_name)
{
    int ret = SLS_ERROR;
    if (NULL == ts_file_name || strlen(ts_file_name) == 0)
    {
        spdlog::info("[{}] CTSFileTimeReader::generate_rts_file, failed, ts_file_name='{}'.", fmt::ptr(this),
                     ts_file_name);
        return ret;
    }
    close();
    int length = snprintf(m_file_name, sizeof(m_file_name), "%s.rts", ts_file_name);
    if (length < 0 || size_t(length) >= sizeof(m_file_name))
        return SLS_ERROR;

    int ts_fd = ::open(ts_file_name, O_RDONLY);
    if (ts_fd < 0)
    {
        spdlog::info("[{}] CTSFileTimeReader::generate_rts_file, open file='{}' failed, '{}'.", fmt::ptr(this),
                     ts_file_name, strerror(errno));
        return ret;
    }

    // The format has no source identity or checksum. Verify existing records
    // against the source, including timestamps, rather than trusting file size.
    int cache = ::open(m_file_name, O_RDONLY | O_NOFOLLOW | O_NONBLOCK);
    bool creating = cache < 0 && errno == ENOENT;
    std::string temp = std::string(m_file_name) + ".XXXXXX";
    if (creating)
        cache = mkstemp(temp.data());
    struct stat st;
    if (cache < 0 || fstat(cache, &st) < 0 || !S_ISREG(st.st_mode))
    {
        if (cache >= 0)
            ::close(cache);
        if (creating && cache >= 0)
            unlink(temp.c_str());
        ::close(ts_fd);
        return SLS_ERROR;
    }

    m_array_data.setSize(TS_UDP_LEN * 1000);
    m_dts = INVALID_DTS_PTS;
    m_udp_duration = 0;
    auto emit = [&](int64_t timestamp)
    {
        uint8_t record[RTS_PACK_LEN];
        memcpy(record, &timestamp, sizeof(timestamp));
        auto payload = record + sizeof(timestamp);
        int used = m_array_data.get(payload, TS_UDP_LEN);
        if (used <= 0 || used % TS_PACK_LEN)
            return false;
        for (int i = used; i < TS_UDP_LEN; i += TS_PACK_LEN)
        {
            memset(payload + i, 0xff, TS_PACK_LEN);
            payload[i] = 0x47;
            payload[i + 1] = 0x1f;
            payload[i + 3] = 0x10;
        }
        if (creating)
        {
            if (sls_recording_write_all(cache, record, sizeof(record)))
                return true;
            spdlog::error("Timestamp cache write failed: {}", strerror(errno));
            return false;
        }
        uint8_t existing[RTS_PACK_LEN];
        return read_record(cache, existing, sizeof(existing)) == sizeof(existing) &&
               memcmp(record, existing, sizeof(record)) == 0;
    };

    uint8_t ts_pack[TS_PACK_LEN] = {0};
    int ts_index = 0;
    int dts_index = 0;
    ts_info ti;
    sls_init_ts_info(&ti);
    bool ok = true;
    while (ok)
    {
        int n = read_record(ts_fd, ts_pack, TS_PACK_LEN);
        if (n == 0)
            break;
        if (n != TS_PACK_LEN || ts_pack[0] != TS_SYNC_BYTE)
        {
            ok = false;
            break;
        }
        sls_parse_ts_info((const uint8_t *)ts_pack, TS_PACK_LEN, &ti);
        if (INVALID_DTS_PTS == ti.dts)
        {
            m_array_data.put(ts_pack, TS_PACK_LEN);
            ts_index++;
            continue;
        }
        if (INVALID_DTS_PTS == m_dts)
        {
            // the 1st dts
            spdlog::info(
                "[{}] CTSFileTimeReader::generate_rts_file, ts_index={:d}, dts_index={:d}, ti.es_pid={:d}, dts={:d}.",
                fmt::ptr(this), ts_index, dts_index, ti.es_pid, ti.dts);
            m_dts = ti.dts;
            m_pts = ti.pts;
            ti.dts = INVALID_DTS_PTS;
            ti.pts = INVALID_DTS_PTS;
            m_dts_pid = ti.es_pid;

            m_array_data.put(ts_pack, TS_PACK_LEN);
            ts_index++;
            dts_index++;
            continue;
        }
        // write the rts packet
        int ts_count = m_array_data.count();
        int ts_udp_count = ts_count / TS_UDP_LEN;
        if (ts_udp_count > 0)
        {
            m_udp_duration = (ti.dts - m_dts) / ts_udp_count;
            int64_t rts = m_dts;
            for (int i = 0; ok && i < ts_udp_count; i++)
            {
                ok = emit(rts);
                rts += m_udp_duration;
            }
            m_dts = ti.dts;
            m_pts = ti.pts;
        }
        spdlog::info(
            "[{}] CTSFileTimeReader::generate_rts_file, ts_index={:d}, dts_index={:d}, m_dts_pid={:d}, dts={:d}.",
            fmt::ptr(this), ts_index, dts_index, m_dts_pid, ti.dts);
        ti.dts = INVALID_DTS_PTS;
        ti.pts = INVALID_DTS_PTS;

        m_array_data.put(ts_pack, TS_PACK_LEN);
        ts_index++;
        dts_index++;
    }
    int64_t rts = m_dts;
    while (ok && m_array_data.count())
    {
        ok = emit(rts);
        rts += m_udp_duration;
    }
    ::close(ts_fd);
    ok = ok && ts_index > 0;
    if (creating)
    {
        // Publish only a closed, complete file. link never overwrites a
        // concurrent generator's result; this reader keeps its own copy.
        if (::close(cache) < 0)
            ok = false;
        cache = ok ? ::open(temp.c_str(), O_RDONLY | O_NOFOLLOW) : -1;
        ok = cache >= 0 && (::link(temp.c_str(), m_file_name) == 0 || errno == EEXIST);
        ::unlink(temp.c_str());
    }
    else
    {
        uint8_t extra;
        ok = ok && read_record(cache, &extra, 1) == 0 && lseek(cache, 0, SEEK_SET) == 0;
    }
    if (!ok)
    {
        if (cache >= 0)
            ::close(cache);
        return SLS_ERROR;
    }
    m_rts_fd = cache;
    return SLS_OK;
}
