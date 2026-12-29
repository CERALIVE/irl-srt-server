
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

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <chrono>
#include <map>
#include <mutex>
#include <string_view>
#include <thread>
#include <utility>
#include <cerrno>
#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>
#include <stdio.h>
#include <string.h>
#include <stddef.h>
#include <strings.h>
#include "spdlog/spdlog.h"
#include "spdlog/async.h"
#include "spdlog/async_logger.h"
#include "spdlog/sinks/ansicolor_sink.h"
#include "spdlog/sinks/basic_file_sink.h"

#include "SLSLog.hpp"
#include "SLSJsonSink.hpp"
#include "SLSLock.hpp"
#include "SLSLogSink.hpp"

std::mutex LOGGER_MUTEX;

// Global logging infrastructure
static sls_log_config_t g_log_config;
static CSLSLogRateLimiter g_rate_limiter;
static CSLSSummaryLogger g_summary_logger;
static std::string g_log_file_path;

namespace
{
// Queue depth of the operational logger; SLS_LOG_QUEUE_SIZE overrides it.
constexpr size_t kDefaultLogQueueSize = 8192;
constexpr size_t kSecurityLogQueueSize = 1024;
constexpr int64_t kStallThresholdMs = 1000;
// At exit the log threads get this long to write what is queued.
constexpr int64_t kExitDrainDeadlineMs = 2000;
// After a successful exit drain, the longest the joins at exit may take.
constexpr int64_t kExitBackstopMs = 10000;
// After a failed exit drain, the longest the drop report may wait for stderr.
constexpr int64_t kExitReportMs = 500;
constexpr int64_t kSummaryIntervalMs = 10000;
constexpr double kRefusalBurst = 50.0;
constexpr double kRefusalPerSecond = 20.0;
const char SECURITY_LOGGER_NAME[] = "srt-live-security";

// Created once in initialize_logger() and kept for the life of the process.
// The async loggers hold their thread pools only weakly, so these handles are
// what keep the logging threads alive.
std::shared_ptr<CSLSRedactingDistSink> g_root_sink;
std::shared_ptr<spdlog::details::thread_pool> g_log_pool;
std::shared_ptr<spdlog::details::thread_pool> g_security_pool;
std::shared_ptr<spdlog::logger> g_security_logger;

std::atomic<uint64_t> g_security_events[static_cast<int>(SLSSecurityEvent::COUNT)];
std::atomic<uint64_t> g_stall_events{0};
std::atomic<bool> g_stalled{false};

struct RefusalBudget
{
    std::mutex mutex;
    explicit RefusalBudget(double burst) : tokens(burst) {}
    double tokens;
    int64_t refill_ms = 0;
    std::atomic<uint64_t> suppressed{0};

    bool allow()
    {
        std::lock_guard<std::mutex> lock(mutex);
        const int64_t now = CSLSRedactingDistSink::steady_now_ms();
        const double elapsed_s = static_cast<double>(now - refill_ms) / 1000.0;
        refill_ms = now;
        tokens = std::min(kRefusalBurst, tokens + elapsed_s * kRefusalPerSecond);
        return take_locked();
    }

    bool take_locked()
    {
        if (tokens >= 1.0)
        {
            tokens -= 1.0;
            return true;
        }
        suppressed.fetch_add(1, std::memory_order_relaxed);
        return false;
    }
};

RefusalBudget g_refusals{kRefusalBurst};
constexpr double kMalformedBurst = 15; // Five refusals with both libsrt warnings.
RefusalBudget g_malformed_ids{kMalformedBurst};

// Protected by g_malformed_ids.mutex. Never rank a partial set of callers.
struct MalformedWindow
{
    uint64_t refused = 0;
    bool suppressed = false;
    std::map<std::string, uint64_t> peers;
    uint64_t overflow_refusals = 0;
    std::string last;
};
MalformedWindow g_window;

// Main-loop state for sls_log_watchdog_tick.
int64_t g_stall_started_ms = 0;
uint64_t g_dropped_at_stall = 0;
int64_t g_last_summary_ms = 0;
uint64_t g_summarised_dropped = 0;
uint64_t g_summarised_suppressed = 0;

size_t log_queue_size()
{
    const char *env = std::getenv("SLS_LOG_QUEUE_SIZE");
    if (env == nullptr || *env == '\0')
        return kDefaultLogQueueSize;
    char *end = nullptr;
    unsigned long long value = std::strtoull(env, &end, 10);
    if (end == env || *end != '\0' || value < 16 || value > 1048576)
        return kDefaultLogQueueSize;
    return static_cast<size_t>(value);
}

uint64_t pool_overruns(const std::shared_ptr<spdlog::details::thread_pool> &pool)
{
    return pool ? static_cast<uint64_t>(pool->overrun_counter()) : 0;
}
} // namespace

int initialize_logger()
{
    g_root_sink = std::make_shared<CSLSRedactingDistSink>();
    g_root_sink->add_sink(std::make_shared<spdlog::sinks::ansicolor_stdout_sink_mt>());

    g_log_pool = std::make_shared<spdlog::details::thread_pool>(log_queue_size(), 1);
    g_security_pool = std::make_shared<spdlog::details::thread_pool>(kSecurityLogQueueSize, 1);

    auto combined_logger = std::make_shared<spdlog::async_logger>(APP_NAME, g_root_sink, g_log_pool,
                                                                  spdlog::async_overflow_policy::overrun_oldest);
    combined_logger->set_level(DEFAULT_LOG_LEVEL);
    spdlog::set_default_logger(combined_logger);

    g_security_logger = std::make_shared<spdlog::async_logger>(SECURITY_LOGGER_NAME, g_root_sink, g_security_pool,
                                                               spdlog::async_overflow_policy::overrun_oldest);
    g_security_logger->set_level(DEFAULT_LOG_LEVEL);

    // Initialize log configuration with defaults
    g_log_config.rate_limit_enabled = true;
    g_log_config.rate_limit_window_sec = 60;
    g_log_config.rate_limit_threshold = 5;
    g_log_config.summary_enabled = true;
    g_log_config.summary_interval_sec = 60;
    g_log_config.session_ids_enabled = true;
    g_log_config.json_format = false;

    // Initialize all category levels as "not set"
    for (int i = 0; i < static_cast<int>(SLSLogCategory::COUNT); i++)
    {
        g_log_config.category_level_set[i] = false;
        g_log_config.category_levels[i] = spdlog::level::info;
    }

    return 0;
}

int sls_set_log_level(char *log_level)
{
    log_level = sls_strlower(log_level); // to upper
    std::string log_level_str(log_level);
    spdlog::level::level_enum new_level = spdlog::level::from_str(log_level_str);
    spdlog::get(APP_NAME)->set_level(new_level);
    if (g_security_logger)
        g_security_logger->set_level(new_level);
    spdlog::warn("Setting logging level to {}", spdlog::level::to_string_view(new_level));
    return SLS_OK;
}

int sls_set_log_file(char *log_file)
{
    if (log_file && strlen(log_file) > 0)
    {
        g_log_file_path = log_file;

        spdlog::sink_ptr file_sink;

        // Use JSON sink if JSON format is enabled
        if (g_log_config.json_format)
        {
            file_sink = std::make_shared<json_file_sink_mt>(log_file);
        }
        else
        {
            file_sink = std::make_shared<spdlog::sinks::basic_file_sink_mt>(log_file);
        }

        // The file sits behind the redacting root sink like stdout does.
        // add_sink never waits for a write in progress, so a reload is not
        // held up by a logging thread blocked on stdout (SLSLogSink.hpp).
        if (g_root_sink)
        {
            g_root_sink->add_sink(file_sink);
        }
        else
        {
            LOGGER_MUTEX.lock();
            spdlog::get(APP_NAME)->sinks().push_back(file_sink);
            LOGGER_MUTEX.unlock();
        }
        return SLS_OK;
    }
    return SLS_ERROR;
}

int sls_set_category_log_level(SLSLogCategory category, const char *log_level)
{
    std::string log_level_str(log_level);
    spdlog::level::level_enum new_level = spdlog::level::from_str(log_level_str);

    int cat_idx = static_cast<int>(category);
    g_log_config.category_levels[cat_idx] = new_level;
    g_log_config.category_level_set[cat_idx] = true;

    return SLS_OK;
}

sls_log_config_t &sls_get_log_config()
{
    return g_log_config;
}

CSLSLogRateLimiter &sls_get_rate_limiter()
{
    return g_rate_limiter;
}

CSLSSummaryLogger &sls_get_summary_logger()
{
    return g_summary_logger;
}

bool sls_should_log_category(SLSLogCategory category, spdlog::level::level_enum level)
{
    int cat_idx = static_cast<int>(category);

    // Check category-specific level if set
    if (g_log_config.category_level_set[cat_idx])
    {
        return level >= g_log_config.category_levels[cat_idx];
    }

    // Fall back to global level
    return level >= spdlog::get(APP_NAME)->level();
}

void sls_count_security_event(SLSSecurityEvent event)
{
    const int idx = static_cast<int>(event);
    if (idx >= 0 && idx < static_cast<int>(SLSSecurityEvent::COUNT))
        g_security_events[idx].fetch_add(1, std::memory_order_relaxed);
}

bool sls_refusal_log_allowed()
{
    return g_refusals.allow();
}

bool sls_malformed_id_log_allowed(const char *ip)
{
    std::lock_guard<std::mutex> lock(g_malformed_ids.mutex);
    if (ip)
    {
        ++g_window.refused;
        if (g_window.peers.size() == 8 && !g_window.peers.count(ip))
            ++g_window.overflow_refusals;
        else
            ++g_window.peers[ip];
        if (g_window.overflow_refusals)
            g_window.last = ip;
    }
    const bool allowed = g_malformed_ids.take_locked();
    if (!allowed)
        g_window.suppressed = true;
    return allowed;
}

static void report_malformed_window()
{
    MalformedWindow window;
    {
        std::lock_guard<std::mutex> lock(g_malformed_ids.mutex);
        window = std::exchange(g_window, MalformedWindow{});
        // A quiet interval restores detail. Never reopen the burst mid-flood.
        if (!window.refused)
            g_malformed_ids.tokens = kMalformedBurst;
    }
    if (!window.suppressed || !window.refused)
        return;

    std::string peers;
    for (const auto &[ip, count] : window.peers)
    {
        if (!peers.empty())
            peers += ',';
        peers += fmt::format("{}={}", ip, count);
    }
    if (window.overflow_refusals)
        peers += fmt::format(" overflow_refusals={} last_ip={}", window.overflow_refusals, window.last);
    else
    {
        const auto top = std::max_element(window.peers.begin(), window.peers.end(),
                                          [](const auto &a, const auto &b) { return a.second < b.second; });
        peers += fmt::format(" top_ip={}", top->first);
    }
    sls_security_logger()->warn("[listener] Malformed stream ID summary | refused={} peers={}", window.refused, peers);
}

void sls_malformed_id_tick(int64_t now_ms)
{
    static int64_t next_ms = 0;
    if (!next_ms)
        next_ms = now_ms + kSummaryIntervalMs;
    if (now_ms < next_ms)
        return;
    next_ms = now_ms + kSummaryIntervalMs;
    report_malformed_window();
}

std::shared_ptr<spdlog::logger> sls_security_logger()
{
    if (g_security_logger)
        return g_security_logger;
    return spdlog::default_logger();
}

sls_log_health_t sls_get_log_health()
{
    sls_log_health_t health;
    health.dropped = pool_overruns(g_log_pool);
    health.security_dropped = pool_overruns(g_security_pool);
    health.suppressed_refusals = g_refusals.suppressed.load(std::memory_order_relaxed) +
                                 g_malformed_ids.suppressed.load(std::memory_order_relaxed);
    health.stall_events = g_stall_events.load(std::memory_order_relaxed);
    health.stalled = sls_log_is_stalled();
    for (int i = 0; i < static_cast<int>(SLSSecurityEvent::COUNT); i++)
        health.security_events[i] = g_security_events[i].load(std::memory_order_relaxed);
    return health;
}

bool sls_log_is_stalled()
{
    if (!g_root_sink)
        return false;
    const int64_t busy_since = g_root_sink->busy_since_ms();
    return busy_since > 0 && CSLSRedactingDistSink::steady_now_ms() - busy_since >= kStallThresholdMs;
}

bool sls_log_wait_idle(spdlog::details::thread_pool &pool, spdlog::details::thread_pool &security_pool,
                       const CSLSRedactingDistSink &sink, int64_t timeout_ms)
{
    const int64_t deadline = CSLSRedactingDistSink::steady_now_ms() + timeout_ms;
    for (;;)
    {
        if (pool.queue_size() == 0 && security_pool.queue_size() == 0 && sink.busy_since_ms() == 0)
            return true;
        if (CSLSRedactingDistSink::steady_now_ms() >= deadline)
            return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
}

bool sls_log_drain_for_exit()
{
    if (!g_root_sink || !g_log_pool || !g_security_pool)
        return true;
    // Listeners and libsrt have stopped. Queue only what the watchdog left.
    report_malformed_window();
    // From here on the queues only shrink.
    spdlog::default_logger_raw()->set_level(spdlog::level::off);
    if (g_security_logger)
        g_security_logger->set_level(spdlog::level::off);

    if (sls_log_wait_idle(*g_log_pool, *g_security_pool, *g_root_sink, kExitDrainDeadlineMs))
    {
        // A log thread can still pick up a line it dequeued just before the
        // check; should its sink block, the join at exit would never return.
        std::thread(
            []
            {
                std::this_thread::sleep_for(std::chrono::milliseconds(kExitBackstopMs));
                std::_Exit(0);
            })
            .detach();
        return true;
    }

    uint64_t security_events = 0;
    for (const auto &count : g_security_events)
        security_events += count.load(std::memory_order_relaxed);
    char line[256];
    const int n = snprintf(line, sizeof(line),
                           "[log] exit: a log sink was still blocked after %lld ms; dropped %zu queued lines (%zu "
                           "security); %llu security events counted\n",
                           static_cast<long long>(kExitDrainDeadlineMs), g_log_pool->queue_size(),
                           g_security_pool->queue_size(), static_cast<unsigned long long>(security_events));
    // stderr may be the same blocked pipe, or stall right after it had room.
    if (n > 0)
        sls_write_nonblocking(STDERR_FILENO, line, std::min(static_cast<size_t>(n), sizeof(line) - 1), kExitReportMs);
    return false;
}

bool sls_write_nonblocking(int fd, const char *buf, size_t len, int64_t timeout_ms)
{
    // O_NONBLOCK does not bound I/O to a regular file: a stalled disk or
    // network filesystem still blocks the write, so none is attempted.
    struct stat st;
    if (fstat(fd, &st) == 0 && S_ISREG(st.st_mode))
        return false;
    // A private non-blocking open of the same file leaves the flags of the
    // descriptor shared with the parent (a terminal, a pipe) alone. A socket
    // cannot be reopened; send() with MSG_DONTWAIT does the same.
    char path[32];
    snprintf(path, sizeof(path), "/proc/self/fd/%d", fd);
    const int out = open(path, O_WRONLY | O_NONBLOCK | O_NOCTTY | O_CLOEXEC);
    const int64_t deadline = CSLSRedactingDistSink::steady_now_ms() + timeout_ms;
    size_t done = 0;
    while (done < len)
    {
        const ssize_t n = out >= 0 ? write(out, buf + done, len - done)
                                   : send(fd, buf + done, len - done, MSG_DONTWAIT | MSG_NOSIGNAL);
        if (n > 0)
        {
            done += static_cast<size_t>(n);
            continue;
        }
        if (n < 0 && errno == EINTR)
            continue;
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
        {
            const int64_t left = deadline - CSLSRedactingDistSink::steady_now_ms();
            if (left <= 0)
                break;
            struct pollfd pfd = {out >= 0 ? out : fd, POLLOUT, 0};
            if (poll(&pfd, 1, static_cast<int>(left)) < 0 && errno != EINTR)
                break;
            continue;
        }
        break; // EPIPE, not a socket, or nothing written
    }
    if (out >= 0)
        close(out);
    return done == len;
}

void sls_libsrt_log_handler(void *opaque, int level, const char *file, int line, const char *area, const char *message)
{
    (void)opaque;
    (void)file;
    (void)line;
    (void)area;
    // The pinned libsrt reports reason 1400 as predefined 400 and wire type 2400.
    // Prefixes vary by thread and socket. Other reasons include a full backlog.
    if (level == 4 && message)
    {
        const std::string_view text(message);
        const auto ends_with = [text](std::string_view suffix)
        { return text.size() >= suffix.size() && text.substr(text.size() - suffix.size()) == suffix; };
        if ((ends_with("newConnection: connection rejected due to: INTERNAL REJECTION - ERROR:PREDEFINED:400") ||
             ends_with("processConnectRequest: rsp(REJECT): 2400 - Application-defined rejection reason")) &&
            !sls_malformed_id_log_allowed())
            return;
    }

    // libsrt passes syslog severities: 2 crit, 3 err, 4 warning, 5 notice,
    // 6 info, 7 debug.
    spdlog::level::level_enum spd_level = spdlog::level::debug;
    if (level <= 2)
        spd_level = spdlog::level::critical;
    else if (level == 3)
    {
        // The pinned fork logs would-block before srt_accept returns. Its
        // prefix ends in ": " with or without a thread name. Keep every
        // other accept failure (including a vanished caller) at error.
        constexpr std::string_view empty = ": srt_accept: no pending connection available at the moment";
        const std::string_view text = message ? message : "";
        if (text.size() < empty.size() || text.substr(text.size() - empty.size()) != empty)
            spd_level = spdlog::level::err;
    }
    else if (level == 4)
        spd_level = spdlog::level::warn;
    else if (level <= 6)
        spd_level = spdlog::level::info;
    spdlog::log(spd_level, "[libsrt]{}", message ? message : "");
}

void sls_log_watchdog_tick()
{
    if (!g_root_sink)
        return;
    const int64_t now = CSLSRedactingDistSink::steady_now_ms();
    sls_malformed_id_tick(now);
    const bool stalled_now = sls_log_is_stalled();
    const uint64_t dropped = pool_overruns(g_log_pool);

    if (stalled_now && !g_stalled.load(std::memory_order_relaxed))
    {
        g_stalled.store(true, std::memory_order_relaxed);
        g_stall_events.fetch_add(1, std::memory_order_relaxed);
        g_stall_started_ms = g_root_sink->busy_since_ms();
        g_dropped_at_stall = dropped;
    }
    else if (!stalled_now && g_stalled.load(std::memory_order_relaxed))
    {
        g_stalled.store(false, std::memory_order_relaxed);
        g_security_logger->warn("[system] log sink was blocked for {} ms; {} log line(s) dropped meanwhile",
                                now - g_stall_started_ms, dropped - g_dropped_at_stall);
    }

    if (g_last_summary_ms == 0)
        g_last_summary_ms = now;
    if (now - g_last_summary_ms < kSummaryIntervalMs)
        return;
    const uint64_t suppressed = g_refusals.suppressed.load(std::memory_order_relaxed);
    if (dropped != g_summarised_dropped)
    {
        g_security_logger->warn("[system] log queue overrun: {} line(s) dropped in the last {} s ({} in total)",
                                dropped - g_summarised_dropped, (now - g_last_summary_ms) / 1000, dropped);
    }
    if (suppressed != g_summarised_suppressed)
    {
        g_security_logger->info("[system] suppressed {} unauthenticated refusal log line(s) in the last {} s",
                                suppressed - g_summarised_suppressed, (now - g_last_summary_ms) / 1000);
    }
    g_summarised_dropped = dropped;
    g_summarised_suppressed = suppressed;
    g_last_summary_ms = now;
}
