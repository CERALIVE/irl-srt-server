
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

#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/types.h>

#include <netinet/in.h>
#include <arpa/inet.h>

#include <cstdarg>
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <netdb.h>
#include <pwd.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "spdlog/spdlog.h"

#include <algorithm>
#include <charconv>
#include <filesystem>
#include <string>
#include <system_error>
#include <vector>

#include "common.hpp"
#include "SLSManager.hpp"
#include "util.hpp"

#define HAVE_GETTIMEOFDAY 1

int64_t sls_gettime_ms(void) // rturn millisecond
{
    return sls_gettime() / 1000;
}

int64_t sls_gettime(void) // rturn micro-second
{
#if HAVE_GETTIMEOFDAY
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (int64_t)tv.tv_sec * 1000000 + tv.tv_usec;
#elif HAVE_GETSYSTEMTIMEASFILETIME
    FILETIME ft;
    int64_t t;
    GetSystemTimeAsFileTime(&ft);
    t = (int64_t)ft.dwHighDateTime << 32 | ft.dwLowDateTime;
    return t / 10 - 11644473600000000; /* Jan 1, 1601 */
#else
    return -1;
#endif
}

void sls_gettime_default_string(char *cur_time_buf, size_t cur_time_buf_len)
{
    if (NULL == cur_time_buf)
    {
        return;
    }
    int64_t cur_time_sec = sls_gettime() / 1000000;
    sls_gettime_fmt(cur_time_buf, cur_time_buf_len, cur_time_sec, "%Y-%m-%d %H:%M:%S");
}

void sls_gettime_fmt(char *dst, size_t dst_len, int64_t cur_time_sec, const char *fmt)
{
    time_t rawtime;
    struct tm timeinfo = {};
    char timef[32] = {0};

    time(&rawtime);
    rawtime = (time_t)cur_time_sec;
    // localtime_r: worker threads format times concurrently, and localtime()
    // shares one static buffer and re-reads TZ on every call.
    localtime_r(&rawtime, &timeinfo);
    strftime(timef, sizeof(timef), fmt, &timeinfo);
    strlcpy(dst, timef, dst_len);
    return;
}

char *sls_strupper(char *str)
{
    char *orign = str;
    for (; *str != '\0'; str++)
        *str = toupper(*str);
    return orign;
}

char *sls_strlower(char *str)
{
    char *orign = str;
    for (; *str != '\0'; str++)
        *str = tolower(*str);
    return orign;
}

#define sls_hash(key, c) ((uint32_t)key * 31 + c)
uint32_t sls_hash_key(const char *data, size_t len)
{
    // copy form ngx
    uint32_t i, key;

    key = 0;

    for (i = 0; i < len; i++)
    {
        key = sls_hash(key, data[i]);
    }
    return key;
}

int sls_gethostbyname(const char *hostname, char *ip)
{
    char *ptr;
    // char **pptr;
    struct hostent *hptr;
    // Must hold an IPv6 literal (up to 45 chars + NUL): a 32-byte buffer made
    // inet_ntop fail (NULL) for long IPv6 addresses, which then crashed the
    // strcpy below. ip must be >= INET6_ADDRSTRLEN; all callers pass IP_MAX_LEN.
    char str[INET6_ADDRSTRLEN];
    ptr = (char *)hostname;
    int ret = SLS_ERROR;

    if ((hptr = gethostbyname(ptr)) == NULL)
    {
        spdlog::warn("sls_gethostbyname: gethostbyname error for host: {0}", ptr);
        return ret;
    }

    /*
    printf("official hostname:%s\n",hptr->h_name);
     for(pptr = hptr->h_aliases; *pptr != NULL; pptr++)
         printf(" alias:%s\n",*pptr);
    */

    switch (hptr->h_addrtype)
    {
    case AF_INET:
    case AF_INET6:
    {
        // copy the 1st ip. inet_ntop returns NULL on failure (e.g. buffer too
        // small) — copying that with strcpy crashed, so guard it and bound the
        // copy to the destination contract (>= INET6_ADDRSTRLEN).
        const char *res = inet_ntop(hptr->h_addrtype, hptr->h_addr, str, sizeof(str));
        if (res == NULL)
        {
            spdlog::warn("sls_gethostbyname: inet_ntop failed for host: {0}", ptr);
            break;
        }
        strlcpy(ip, res, INET6_ADDRSTRLEN);
        ret = SLS_OK;
        break;
    }
    default:
        spdlog::warn("sls_gethostbyname: unknown address type");
        break;
    }

    return ret;
}

int sls_derive_rcv_buf_mb()
{
    const auto generation = sls_conf_get_root_shared();
    const auto *root = static_cast<const sls_conf_srt_t *>(generation.get());
    // Explicit override always wins.
    if (root && root->rcv_buf_mb > 0)
        return root->rcv_buf_mb;

    int max_kbps = (root && root->rcv_sizing_max_bitrate_kbps > 0) ? root->rcv_sizing_max_bitrate_kbps : 20000;
    int max_lat_ms = (root && root->rcv_sizing_max_latency_ms > 0) ? root->rcv_sizing_max_latency_ms : 8000;

    // required bytes = (kbps * 1000 / 8) bytes/s * (ms / 1000) s * 2.5 headroom
    //               = kbps * 125 * ms * 25 / 10000   (integer, no precision loss)
    // The 2.5x headroom covers the SRT retransmission window on top of the raw
    // latency buffer. Mirrors how the application ring is sized from bitrate x
    // latency, applied here to the SRT transport buffer.
    int64_t bytes = (int64_t)max_kbps * 125 * max_lat_ms * 25 / 10000;
    int mb = (int)((bytes + (1 << 20) - 1) >> 20); // ceil to whole MB
    if (mb < 8)
        mb = 8; // floor: keep low-latency streams from under-buffering
    if (mb > 100)
        mb = 100; // ceiling: bound pre-auth memory (global cap + rate limit bound the rest)
    return mb;
}

int sls_mkdir_p(const char *path)
{
    if (!path || !*path)
        return -1;

    std::error_code ec;
    std::filesystem::create_directories(path, ec);
    if (ec)
        return -1;

    // Preserve the historical 0755 mode the predecessor mkdir(2) call set
    // explicitly. create_directories honours the process umask, which is
    // typically 022 (yielding 0755), but downstream HLS recording flows may
    // run under a tighter umask; pin the mode here so behaviour is stable.
    std::filesystem::permissions(path,
                                 std::filesystem::perms::owner_all | std::filesystem::perms::group_read |
                                     std::filesystem::perms::group_exec | std::filesystem::perms::others_read |
                                     std::filesystem::perms::others_exec,
                                 std::filesystem::perm_options::replace, ec);
    if (ec)
        return -1;

    return 0;
}

void sls_remove_marks(char *s)
{
    int len = strlen(s);
    if (len < 2) // pair
        return;

    if ((s[0] == '\'' && s[len - 1] == '\'') || (s[0] == '"' && s[len - 1] == '"'))
    {
        for (int i = 0; i < len - 2; i++)
        {
            s[i] = s[i + 1];
        }
        s[len - 2] = 0x0;
    }
}

// Streamid components flow into filesystem paths (HLS recording dir,
// on_event_url) and map keys. Without sanitisation a crafted streamid like
// "domain/app/../../../tmp/evil" gives an unauthenticated client a write
// primitive via mkdir_p. Reject empty, path separators, control chars,
// and bare "." / ".." here so everything downstream is safe by construction.
bool sls_is_safe_name(const char *s)
{
    if (!s || !*s)
        return false;
    if (s[0] == '.' && (s[1] == 0 || (s[1] == '.' && s[2] == 0)))
        return false;
    for (const unsigned char *p = (const unsigned char *)s; *p; p++)
    {
        if (*p == '/' || *p == '\\')
            return false;
        // URL-significant characters that have no place in a streamid
        // component. When the pull relay is enabled the stream name is
        // concatenated into an outbound srt:// URL; allowing these would
        // let a player splice query parameters into the relay leg. ':' and
        // '@' are left alone — they have legitimate uses in URL authority
        // and could appear in opaque identifiers the operator already
        // accepts; the injection vector is the query/fragment, not the
        // authority.
        if (*p == '#' || *p == '&' || *p == '%' || *p == ' ')
            return false;
        if (*p < 0x20 || *p == 0x7f)
            return false;
    }
    return true;
}

int sls_read_pid()
{
    struct stat stat_file;
    int ret = stat(pid_file_name, &stat_file);
    if (0 != ret)
    {
        spdlog::warn("no pid file='{0}'.", pid_file_name);
        return 0;
    }

    int fd = open(pid_file_name, O_RDONLY);
    if (fd < 0)
    {
        spdlog::error("open file='{0}' failed.", pid_file_name);
        return 0;
    }
    char pid[128];
    size_t used = 0;
    while (used < sizeof(pid))
    {
        ssize_t n = read(fd, pid + used, sizeof(pid) - used);
        if (n < 0 && errno == EINTR)
            continue;
        if (n < 0)
        {
            spdlog::error("read file='{0}' failed, '{1}'.", pid_file_name, strerror(errno));
            close(fd);
            return -1;
        }
        if (n == 0)
            break;
        used += n;
    }
    close(fd);
    auto parsed = std::from_chars(pid, pid + used, ret);
    if (used == sizeof(pid) || parsed.ec != std::errc{} || parsed.ptr != pid + used || ret <= 0)
    {
        spdlog::error("Invalid PID file content");
        return -1;
    }
    return ret;
}

static const char *configured_pid_path()
{
    sls_conf_srt_t *conf_srt = (sls_conf_srt_t *)sls_conf_get_root_conf();
    return conf_srt->pidfile[0] ? conf_srt->pidfile : DEFAULT_PIDFILE;
}

int sls_load_pid_filename()
{
    strlcpy(pid_file_name, configured_pid_path(), sizeof(pid_file_name));
    return SLS_OK;
}

// Creates a complete PID file, or returns why it could not.
static std::error_code write_pid_at(const char *path, int pid)
{
    auto parent = std::filesystem::path(path).parent_path();
    std::error_code ec;
    if (!parent.empty())
        std::filesystem::create_directories(parent, ec);
    if (ec)
        return ec;

    // O_EXCL refuses an existing file, or a symlink pre-planted at this path
    // (the PID dir lives in shared /tmp). Mode 0644 drops the group-write bit so
    // a peer process cannot rewrite our PID. fd 0 is a valid descriptor, so test
    // fd<0.
    int fd = open(path, O_WRONLY | O_CREAT | O_EXCL, S_IRUSR | S_IWUSR | S_IRGRP | S_IROTH);
    if (fd < 0)
        return {errno, std::generic_category()};
    char buf[128] = {0};
    snprintf(buf, sizeof(buf), "%d", pid);
    size_t length = strlen(buf);
    int error = 0;
    for (size_t done = 0; done < length;)
    {
        ssize_t n = write(fd, buf + done, length - done);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
        {
            error = n < 0 ? errno : EIO;
            break;
        }
        done += n;
    }
    if (close(fd) < 0 && !error)
        error = errno;
    if (error)
    {
        if (unlink(path) != 0)
            spdlog::error("Could not remove incomplete PID file '{}': {}", path, strerror(errno));
        return {error, std::generic_category()};
    }
    spdlog::info("write pid ok, file='{0}', pid={1}.", path, buf);
    return {};
}

int sls_write_pid(int pid)
{
    const std::error_code ec = write_pid_at(pid_file_name, pid);
    if (!ec)
        return SLS_OK;
    spdlog::error("Could not write PID file '{}': {}", pid_file_name, ec.message());
    if (ec == std::errc::file_exists)
    {
        spdlog::error("If no copy of SRT Live Server is running, delete it and try again.");
        spdlog::error("If you are trying to run multiple instances of SRT Live Server,");
        spdlog::error("use a separate configuration file specifying a different PID file.");
    }
    return SLS_ERROR;
}

// Two paths to one directory entry, such as /var/run/sls.pid and /run/sls.pid.
// The names must match too: a symlink to our file at the new path is refused.
static bool same_pid_file(const std::filesystem::path &a, const std::filesystem::path &b)
{
    std::error_code ec;
    return a == b ||
           (a.filename() == b.filename() && std::filesystem::equivalent(a.parent_path(), b.parent_path(), ec));
}

int sls_reload_pid()
{
    const char *next = configured_pid_path();
    if (same_pid_file(next, pid_file_name))
        return sls_load_pid_filename();
    // The current file stays in use until its replacement is complete, so a
    // failure here changes nothing and the next reload tries again.
    if (const std::error_code ec = write_pid_at(next, getpid()))
    {
        spdlog::error("Could not move the PID file to '{}': {}. Still serving with PID file '{}'.", next, ec.message(),
                      pid_file_name);
        return SLS_ERROR;
    }
    // The new file is good even if the old one is gone or cannot be removed.
    sls_remove_pid();
    return sls_load_pid_filename();
}

int sls_remove_pid()
{
    int pid_from_file = sls_read_pid();
    if (pid_from_file == 0)
    {
        // Check if PIDfile exists
        spdlog::warn("Could not remove non-existent PID file");
        return SLS_ERROR;
    }
    else if (pid_from_file != getpid())
    {
        // Check if we own the PID file
        spdlog::error("PID file '{}' not owned by current process [my_pid={:d} file_pid={:d}]", pid_file_name, getpid(),
                      pid_from_file);
        return SLS_ERROR;
    }
    else
    {

        // Try to remove PID file
        std::error_code ec;
        if (!std::filesystem::remove(pid_file_name, ec))
        {
            spdlog::warn("Could not remove PID file '{}' [errno={:d} msg='{}']", pid_file_name, ec.value(),
                         ec.message());
            return SLS_ERROR;
        }
        else
        {
            spdlog::info("Removed PID file");
            return SLS_OK;
        }
    }
}

int sls_send_cmd(const char *cmd)
{
    if (NULL == cmd)
    {
        spdlog::error("sls_send_cmd failed, cmd is null.");
        return SLS_ERROR;
    }
    int pid = sls_read_pid();
    if (0 >= pid)
    {
        spdlog::error("sls_send_cmd failed, pid is invalid [pid={0:d}].", pid);
        return SLS_OK;
    }

    // reload?
    if (strcmp(cmd, "reload") == 0)
    {
        // reload the existed sls
        spdlog::info("sls_send_cmd ok, reload, sls pid = {0:d}, send SIGUP to it.", pid);
        kill(pid, SIGHUP);
        return SLS_OK;
    }

    // ctrl + c
    if (strcmp(cmd, "stop") == 0)
    {
        //
        spdlog::info("sls_send_cmd ok, stop, sls pid = {0:d}, send SIGINT to it.", pid);
        kill(pid, SIGINT);
        return SLS_OK;
    }
    return SLS_OK;
}

int sls_drop_privileges(const char *user, const char *group)
{
    bool want_user = (user != NULL && user[0] != '\0');
    bool want_group = (group != NULL && group[0] != '\0');

    if (!want_user && !want_group)
        return SLS_OK;

    if (want_group && !want_user)
    {
        spdlog::critical("sls_drop_privileges: 'group' set without 'user'. Configure both or neither.");
        return SLS_ERROR;
    }

    if (geteuid() != 0)
    {
        spdlog::warn("sls_drop_privileges: not running as root, ignoring user='{}' group='{}'.", user ? user : "",
                     group ? group : "");
        return SLS_OK;
    }

    errno = 0;
    struct passwd *pw = getpwnam(user);
    if (!pw)
    {
        spdlog::critical("sls_drop_privileges: user '{}' not found (errno={}).", user, errno);
        return SLS_ERROR;
    }
    uid_t target_uid = pw->pw_uid;
    gid_t target_gid = pw->pw_gid;

    if (want_group)
    {
        errno = 0;
        struct group *gr = getgrnam(group);
        if (!gr)
        {
            spdlog::critical("sls_drop_privileges: group '{}' not found (errno={}).", group, errno);
            return SLS_ERROR;
        }
        target_gid = gr->gr_gid;
    }

    if (initgroups(user, target_gid) != 0)
    {
        spdlog::critical("sls_drop_privileges: initgroups('{}', {}) failed: {}.", user, (int)target_gid,
                         strerror(errno));
        return SLS_ERROR;
    }

    if (setgid(target_gid) != 0)
    {
        spdlog::critical("sls_drop_privileges: setgid({}) failed: {}.", (int)target_gid, strerror(errno));
        return SLS_ERROR;
    }

    if (setuid(target_uid) != 0)
    {
        spdlog::critical("sls_drop_privileges: setuid({}) failed: {}.", (int)target_uid, strerror(errno));
        return SLS_ERROR;
    }

    // Paranoia: confirm the drop is irreversible.
    if (target_uid != 0 && setuid(0) == 0)
    {
        spdlog::critical("sls_drop_privileges: privilege drop did not stick; setuid(0) succeeded.");
        return SLS_ERROR;
    }

    spdlog::info("sls_drop_privileges: dropped to uid={} gid={} (user='{}', group='{}').", (int)target_uid,
                 (int)target_gid, user, want_group ? group : "(from passwd)");
    return SLS_OK;
}

#define ADD_VECTOR_END(v, i) (v).push_back((i))

// Clients occasionally paste a streamid with a stray newline or surrounding
// whitespace (copy/paste from chat, config files with trailing \n). Those
// bytes would otherwise fail sls_is_safe_name (control chars) or silently
// produce a distinct map key / on_event_url, so trim once at the parse
// boundary and everything downstream sees the clean value.
std::string sls_trim(const std::string &str)
{
    const char *ws = " \t\r\n\f\v";
    string::size_type first = str.find_first_not_of(ws);
    if (first == string::npos)
        return "";
    string::size_type last = str.find_last_not_of(ws);
    return str.substr(first, last - first + 1);
}

void sls_split_string(std::string str, std::string separator, std::vector<std::string> &result, int count)
{
    result.clear();
    string::size_type position = str.find(separator);
    string::size_type lastPosition = 0;
    uint32_t separatorLength = (uint32_t)separator.length();

    int i = 0;
    while (position != str.npos)
    {
        ADD_VECTOR_END(result, str.substr(lastPosition, position - lastPosition));
        lastPosition = position + separatorLength;
        position = str.find(separator, lastPosition);
        i++;
        if (i == count)
            break;
    }
    ADD_VECTOR_END(result, str.substr(lastPosition, string::npos));
}

std::string sls_find_string(std::vector<std::string> &src, std::string &dst, bool caseSensitive)
{
    if (!caseSensitive)
        std::transform(dst.begin(), dst.end(), dst.begin(), ::tolower);

    std::string ret = std::string("");
    std::vector<std::string>::iterator it;
    for (it = src.begin(); it != src.end();)
    {
        std::string str = *it;
        if (!caseSensitive)
            std::transform(str.begin(), str.end(), str.begin(), ::tolower);
        it++;

        string::size_type pos = str.find(dst);
        if (pos != std::string::npos)
        {
            ret = str;
            break;
        }
    }
    return ret;
}

/**
 * parse ts
 */
enum
{
    H264_NAL_UNSPECIFIED = 0,
    H264_NAL_SLICE = 1,
    H264_NAL_DPA = 2,
    H264_NAL_DPB = 3,
    H264_NAL_DPC = 4,
    H264_NAL_IDR_SLICE = 5,
    H264_NAL_SEI = 6,
    H264_NAL_SPS = 7,
    H264_NAL_PPS = 8,
    H264_NAL_AUD = 9,
};

static int64_t ff_parse_pes_pts(const uint8_t *buf, int len)
{
    // Length-driven: the 5-byte PTS/DTS field must fit in the buffer.
    if (len < 5)
        return INVALID_DTS_PTS;

    int64_t pts = 0;
    int64_t tmp = (int64_t)((buf[0] & 0x0e) << 29);
    pts = pts | tmp;
    tmp = (int64_t)((((int64_t)(buf[1] & 0xFF) << 8) | (buf[2]) >> 1) << 15);
    pts = pts | tmp;
    tmp = (int64_t)((((int64_t)(buf[3] & 0xFF) << 8) | (buf[4])) >> 1);
    pts = pts | tmp;
    return pts;
}

static int sls_pes2es(const uint8_t *pes_frame, int pes_len, ts_info *ti, int pid)
{
    if (!pes_frame)
    {
        spdlog::error("pes2es: pes_frame is null.");
        return SLS_ERROR;
    }
    uint8_t *pes = (uint8_t *)pes_frame;
    uint8_t *pes_end = (uint8_t *)pes_frame + pes_len;

    // Length-driven: each advance below is guarded against pes_end so a
    // truncated PES payload can never drive a read past the packet buffer.
    if (pes_len < 3 || pes[0] != 0x00 || pes[1] != 0x00 || pes[2] != 0x01)
    {
        return SLS_ERROR;
    }
    pes += 3;

    /* it must be an MPEG-2 PES stream */
    if (pes >= pes_end)
        return SLS_ERROR;
    int stream_id = (pes[0] & 0xFF);
    if (stream_id != 0xE0 && stream_id != 0xC0)
    {
        spdlog::error("pes2es: pid={0:d}, wrong pes stream_id={1:#x}.", pid, stream_id);
        return SLS_ERROR;
    }
    pes++;

    if (pes + 2 > pes_end)
        return SLS_ERROR;
    int total_size = ((int)(pes[0] << 8)) | pes[1];
    pes += 2;
    /* NOTE: a zero total size means the PES size is
     * unbounded */
    if (0 == total_size)
        total_size = MAX_PES_PAYLOAD;

    // two PES header flag bytes + PES_header_data_length
    if (pes + 3 > pes_end)
        return SLS_ERROR;
    int flags = 0;
    /*
    '10'                        :2,
    PES_scrambling_control      :2,
    PES_priority                :1,
    data_alignment_indicator    :1,
    copyright                   :1,
    original_or_copy            :1
     */
    flags = (pes[0] & 0x7F);
    pes++;

    /*
    PTS_DTS_flags               :2,
    ESCR_flag                   :1,
    ES_rate_flag:1,
    DSM_trick_mode_flag:1,
    additional_copy_info_flag:1,
    PES_CRC_flag:1,
    PES_extension_flag:1,
     */
    flags = (pes[0] & 0xFF);
    pes++;

    // PES_header_data_length. Not needed here: this function only extracts
    // PTS/DTS, whose bytes are consumed explicitly below.
    pes++;
    ti->dts = INVALID_DTS_PTS;
    ti->pts = INVALID_DTS_PTS;
    if ((flags & 0xc0) == 0x80)
    {
        if (pes + 5 > pes_end)
            return SLS_ERROR;
        ti->dts = ti->pts = ff_parse_pes_pts(pes, (int)(pes_end - pes));
        pes += 5;
    }
    else if ((flags & 0xc0) == 0xc0)
    {
        if (pes + 10 > pes_end)
            return SLS_ERROR;
        ti->pts = ff_parse_pes_pts(pes, (int)(pes_end - pes));
        pes += 5;
        ti->dts = ff_parse_pes_pts(pes, (int)(pes_end - pes));
        pes += 5;
    }

    return SLS_OK;
}

static int sls_parse_pat(const uint8_t *pat_data, int len, ts_info *ti)
{
    // Need the 8-byte section header; this also guarantees the buffer[len-4..]
    // CRC read below stays in bounds (len >= 8 > 4).
    if (len < 8)
        return SLS_ERROR;

    uint8_t *buffer = (uint8_t *)pat_data;
    int table_id = buffer[0];
    int section_syntax_indicator = buffer[1] >> 7;
    int zero = buffer[1] >> 6 & 0x1;
    int reserved_1 = buffer[1] >> 4 & 0x3;
    int section_length = (buffer[1] & 0x0F) << 8 | buffer[2];
    int transport_stream_id = buffer[3] << 8 | buffer[4];
    int reserved_2 = buffer[5] >> 6;
    int version_number = buffer[5] >> 1 & 0x1F;
    int current_next_indicator = (buffer[5] << 7) >> 7;
    int section_number = buffer[6];
    int last_section_number = buffer[7];

    int CRC_32 = (buffer[len - 4] & 0x000000FF) << 24 | (buffer[len - 3] & 0x000000FF) << 16 |
                 (buffer[len - 2] & 0x000000FF) << 8 | (buffer[len - 1] & 0x000000FF);

    // Each program entry is the 4 bytes buffer[8+n .. 11+n]. Clamp the loop to
    // the smaller of the declared section length and the actual buffer so a
    // crafted section_length (e.g. 0xFFF) can never read past len.
    int prog_end = section_length - 12;
    if (prog_end > len - 11)
        prog_end = len - 11; // last read buffer[11+n] needs 11+n <= len-1
    int n = 0;
    for (n = 0; n < prog_end; n += 4)
    {
        unsigned program_num = buffer[8 + n] << 8 | buffer[9 + n];
        int reserved_3 = buffer[10 + n] >> 5;
        int network_PID = 0x00;
        if (program_num == 0x00)
        {
            network_PID = (buffer[10 + n] & 0x1F) << 8 | buffer[11 + n];
        }
        else
        {
            ti->pmt_pid = (buffer[10 + n] & 0x1F) << 8 | buffer[11 + n];
        }
    }
    return SLS_OK;
}

void sls_init_ts_cc_state(ts_cc_state *st)
{
    if (st != nullptr)
    {
        st->n_pids = 0;
    }
}

int sls_ts_check_continuity(const uint8_t *data, int len, ts_cc_state *st)
{
    if (data == nullptr || st == nullptr)
        return 0;

    int breaks = 0;
    for (int i = 0; i + TS_PACK_LEN <= len; i += TS_PACK_LEN)
    {
        const uint8_t *p = data + i;
        if (p[0] != 0x47)
            continue;
        int pid = ((p[1] & 0x1F) << 8) | p[2];
        if (pid == 0x1FFF)
            continue; // null packets carry no meaningful CC

        int afc = (p[3] >> 4) & 0x3;
        bool has_payload = (afc & 0x1) != 0;
        uint8_t cc = p[3] & 0x0F;
        bool declared_discontinuity = (afc & 0x2) && p[4] > 0 && (p[5] & 0x80) != 0;

        int slot = -1;
        for (int s = 0; s < st->n_pids; s++)
        {
            if (st->pid[s] == pid)
            {
                slot = s;
                break;
            }
        }
        if (slot < 0)
        {
            // First sight of this PID: record, nothing to compare against.
            if (st->n_pids < TS_CC_MAX_PIDS)
            {
                slot = st->n_pids++;
                st->pid[slot] = pid;
                st->last_cc[slot] = cc;
            }
            continue;
        }

        if (has_payload)
        {
            uint8_t expected = (st->last_cc[slot] + 1) & 0x0F;
            // Equal CC = spec-legal duplicate packet, not a break.
            if (cc != expected && cc != st->last_cc[slot] && !declared_discontinuity)
                breaks++;
            st->last_cc[slot] = cc; // resync tracker to the stream either way
        }
        // Payload-less packets do not increment CC; nothing to check.
    }
    return breaks;
}

int sls_parse_ts_info(const uint8_t *packet, int len, ts_info *ti)
{
    // Every read below indexes within a single 188-byte TS packet, so require a
    // full packet up front; partial tails are rejected rather than parsed OOB.
    if (NULL == packet || len < TS_PACK_LEN)
        return SLS_ERROR;

    if (packet[0] != TS_SYNC_BYTE)
    {
        spdlog::error("ts2es: packet[0]={0:#x} not 0x47.\n", packet[0]);
        return SLS_ERROR;
    }

    int is_start = packet[1] & 0x40;
    if (0 == is_start)
    {
        // no start indicatore
        return SLS_ERROR;
    }

    int pid = (int)((packet[1] & 0x1F) << 8) | (packet[2] & 0xFF);
    if (PAT_PID != pid)
    {
        if (ti->pmt_pid == pid)
        {
            // A PMT section is not a PES; nothing to demux out of it here.
            return SLS_OK;
        }
        if (INVALID_PID != ti->es_pid)
        {
            if (pid != ti->es_pid)
            {
                // not available pid
                return SLS_ERROR;
            }
        }
    }

    // start to parse the dts
    int afc = (packet[3] >> 4) & 3;
    if (afc == 0) /* reserved value */
        return SLS_ERROR;
    int has_adaptation = afc & 2;
    int has_payload = afc & 1;
    bool is_discontinuity = (has_adaptation == 1) && (packet[4] != 0) && /* with length > 0 */
                            ((packet[5] & 0x80) != 0);                   /* and discontinuity indicated */

    if ((packet[1] & 0x80) != 0)
    {
        // Log.i(TAG, "SrsTSToES, Packet had TEI flag set; marking as corrupt ");
    }

    int pos = 4;
    int p = (packet[pos] & 0xFF);
    if (has_adaptation != 0)
    {
        int64_t pcr_h;
        int pcr_l;
        // if (parse_pcr(&pcr_h, &pcr_l, packet) == 0)
        // ts->last_pcr = pcr_h * 300 + pcr_l;
        /* skip adaptation field */
        pos += p + 1;
        // printf("ts2es: adaptation, pos=%d.", pos);
    }
    /* if past the end of packet, ignore */
    if (pos >= TS_PACK_LEN || 1 != has_payload)
    {
        spdlog::error("ts2es: pid={0:d}, payload len={1:d}, >188.\n", pid, pos);
        return SLS_ERROR;
    }

    if (pid == PAT_PID)
    {
        if (is_start)
            pos++;
        return sls_parse_pat(packet + pos, TS_PACK_LEN - pos, ti);
    }

    int ret = sls_pes2es(packet + pos, TS_PACK_LEN - pos, ti, pid);
    if (ti->dts != INVALID_DTS_PTS)
    {
        ti->es_pid = pid;
    }
    return ret;
}

void sls_init_ts_info(ts_info *ti)
{
    if (NULL != ti)
    {
        ti->es_pid = INVALID_PID;
        ti->dts = INVALID_DTS_PTS;
        ti->pts = INVALID_DTS_PTS;
        ti->pmt_pid = INVALID_PID;
    }
}
