#include "doctest.h"

#include <algorithm>
#include <arpa/inet.h>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <cstdlib>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <future>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>

#include "spdlog/async_logger.h"
#include "spdlog/details/thread_pool.h"
#include "spdlog/sinks/base_sink.h"
#include "spdlog/sinks/ostream_sink.h"
#include "spdlog/spdlog.h"

#include "SLSLog.hpp"
#include "SLSLogSink.hpp"
#include "SLSSrt.hpp"

namespace
{

// A sink whose writes block until released, standing in for a stdout pipe or
// FIFO nobody reads. Its bounded waits use system_clock deadlines on purpose:
// libstdc++ implements a steady_clock wait with pthread_cond_clockwait, which
// the GCC 11 ThreadSanitizer runtime does not intercept, so the TSan lane would
// report the waiting thread as still holding the mutex. A system_clock wait is
// pthread_cond_timedwait, which TSan sees.
class BlockingSink final : public spdlog::sinks::base_sink<std::mutex>
{
public:
    // Waits (bounded) until a write is blocked inside the sink.
    bool wait_until_blocked(std::chrono::milliseconds timeout)
    {
        std::unique_lock<std::mutex> lock(m_state_mutex);
        return m_cv.wait_until(lock, std::chrono::system_clock::now() + timeout, [this] { return m_blocked; });
    }

    void release()
    {
        std::lock_guard<std::mutex> lock(m_state_mutex);
        m_released = true;
        m_cv.notify_all();
    }

protected:
    void sink_it_(const spdlog::details::log_msg &) override
    {
        std::unique_lock<std::mutex> lock(m_state_mutex);
        m_blocked = true;
        m_cv.notify_all();
        // Bounded so a broken test cannot hang the suite forever.
        m_cv.wait_until(lock, std::chrono::system_clock::now() + std::chrono::seconds(30),
                        [this] { return m_released; });
    }
    void flush_() override {}

private:
    std::mutex m_state_mutex;
    std::condition_variable m_cv;
    bool m_blocked = false;
    bool m_released = false;
};

} // namespace

TEST_CASE("log pipeline: the root sink scrubs every line before any child sink sees it")
{
    std::ostringstream captured;
    auto root = std::make_shared<CSLSRedactingDistSink>();
    root->add_sink(std::make_shared<spdlog::sinks::ostream_sink_mt>(captured));
    spdlog::logger logger("redact-test", root);
    logger.set_level(spdlog::level::trace);

    // Call sites that never scrubbed: the sink must still catch them.
    logger.trace("Received stream_id 'play/r/cl_out_TRACEsecret1' from 127.0.0.1:4000");
    logger.debug("GET http://127.0.0.1:8090/sls/player-key/NODEsecret2?player_key=cl_out_KEYsecret3 completed");
    logger.info("new pub, key_stream_name=publish/r/relay9?k=cl_live_PUBsecret4.");
    logger.error("http refused, http_url='http://127.0.0.1:8090/admission/HOOKsecret5'");
    logger.flush();

    const std::string out = captured.str();
    for (const char *secret : {"TRACEsecret1", "NODEsecret2", "KEYsecret3", "PUBsecret4", "HOOKsecret5"})
    {
        CAPTURE(secret);
        CHECK(out.find(secret) == std::string::npos);
    }
    CHECK(out.find("relay9") != std::string::npos);
    CHECK(out.find("127.0.0.1:4000") != std::string::npos);
    CHECK(out.find("<redacted>") != std::string::npos);
}

TEST_CASE("log pipeline: a blocked sink drops the oldest lines and never blocks the caller")
{
    auto blocking = std::make_shared<BlockingSink>();
    auto root = std::make_shared<CSLSRedactingDistSink>();
    root->add_sink(blocking);
    auto pool = std::make_shared<spdlog::details::thread_pool>(16, 1);
    auto logger = std::make_shared<spdlog::async_logger>("stall-test", root, pool,
                                                         spdlog::async_overflow_policy::overrun_oldest);

    logger->info("first line, picked up by the logging thread and stuck in the sink");
    REQUIRE(blocking->wait_until_blocked(std::chrono::seconds(10)));
    CHECK(root->busy_since_ms() > 0);

    // The media worker's side of the contract: logging returns promptly
    // whatever the sink is doing. Run it on another thread with a deadline so
    // a regression fails the test instead of hanging it.
    auto producer = std::async(std::launch::async,
                               [&]
                               {
                                   for (int i = 0; i < 1000; i++)
                                       logger->warn("flood line {} with key=cl_live_FLOODsecret", i);
                               });
    REQUIRE(producer.wait_for(std::chrono::seconds(10)) == std::future_status::ready);
    producer.get();

    // 1000 lines into a 16-slot queue: at least 984 overwrote an older one.
    CHECK(pool->overrun_counter() >= 984);
    CHECK(root->busy_since_ms() > 0);

    blocking->release();
    logger->flush();
}

TEST_CASE("log pipeline: adding a sink never waits for a write blocked in another sink")
{
    // A SIGHUP reload adds the log file from the main thread, with its
    // listeners closed, while a logging thread may be stuck on a stdout
    // nobody reads. add_sink must not wait for that write.
    auto blocking = std::make_shared<BlockingSink>();
    auto root = std::make_shared<CSLSRedactingDistSink>();
    root->add_sink(blocking);
    auto pool = std::make_shared<spdlog::details::thread_pool>(16, 1);
    auto logger = std::make_shared<spdlog::async_logger>("reload-test", root, pool,
                                                         spdlog::async_overflow_policy::overrun_oldest);
    logger->info("first line, stuck in the blocked sink");
    REQUIRE(blocking->wait_until_blocked(std::chrono::seconds(10)));

    std::ostringstream captured;
    auto file_sink = std::make_shared<spdlog::sinks::ostream_sink_mt>(captured);
    auto adder = std::async(std::launch::async, [&] { root->add_sink(file_sink); });
    const bool added_while_blocked = adder.wait_for(std::chrono::seconds(10)) == std::future_status::ready;
    blocking->release();
    adder.get();
    REQUIRE(added_while_blocked);

    // Once the stall clears, the added sink gets the lines written after it.
    spdlog::logger direct("reload-direct", root);
    direct.info("after the reload, key=cl_live_RELOADsecret");
    const std::string out = captured.str();
    CHECK(out.find("after the reload") != std::string::npos);
    CHECK(out.find("RELOADsecret") == std::string::npos);
    logger->flush();
}

TEST_CASE("log pipeline: refusal lines share one budget and the excess is counted")
{
    const uint64_t suppressed_before = sls_get_log_health().suppressed_refusals;
    int allowed = 0;
    for (int i = 0; i < 500; i++)
    {
        if (sls_refusal_log_allowed())
            allowed++;
    }
    // Burst of 50 plus whatever refilled during the loop (20/s).
    CHECK(allowed >= 1);
    CHECK(allowed <= 60);
    CHECK(sls_get_log_health().suppressed_refusals - suppressed_before == static_cast<uint64_t>(500 - allowed));
}

TEST_CASE("log pipeline: security events are counted even when their line is suppressed")
{
    auto before = sls_get_log_health();
    // Drain the refusal budget so the lines below are suppressed.
    while (sls_refusal_log_allowed())
    {
    }
    for (int i = 0; i < 25; i++)
        SLS_REFUSAL_LOG(SLSSecurityEvent::AUTH_REFUSAL, warn, "suppressed refusal {}", i);
    SLS_SECURITY_LOG(SLSSecurityEvent::KICK, info, "kick");
    SLS_SECURITY_LOG(SLSSecurityEvent::ADMIN_DISCONNECT, info, "admin disconnect");
    sls_count_security_event(SLSSecurityEvent::ADMISSION_REFUSAL);

    auto after = sls_get_log_health();
    auto delta = [&](SLSSecurityEvent e)
    { return after.security_events[static_cast<int>(e)] - before.security_events[static_cast<int>(e)]; };
    CHECK(delta(SLSSecurityEvent::AUTH_REFUSAL) == 25);
    CHECK(delta(SLSSecurityEvent::KICK) == 1);
    CHECK(delta(SLSSecurityEvent::ADMIN_DISCONNECT) == 1);
    CHECK(delta(SLSSecurityEvent::ADMISSION_REFUSAL) == 1);
    CHECK(after.suppressed_refusals - before.suppressed_refusals >= 25);
}

TEST_CASE("log pipeline: malformed ID throttling preserves backlog and other libsrt warnings")
{
    std::ostringstream captured;
    auto previous = spdlog::default_logger();
    auto capture =
        std::make_shared<spdlog::logger>("rejections", std::make_shared<spdlog::sinks::ostream_sink_mt>(captured));
    capture->set_pattern("%v");
    spdlog::set_default_logger(capture);

    auto burst = [&](const char *message)
    {
        captured.str("");
        for (int i = 0; i < 100; ++i)
            sls_libsrt_log_handler(nullptr, 4, nullptr, 0, nullptr, message);
        const auto lines = captured.str();
        return std::count(lines.begin(), lines.end(), '\n');
    };
    const auto before = sls_get_log_health().suppressed_refusals;
    const auto connection = burst("@42:newConnection: connection rejected due to: INTERNAL REJECTION - ERROR:PREDEFINED:400");
    const auto response = burst("processConnectRequest: rsp(REJECT): 2400 - Application-defined rejection reason");
    const auto suppressed = sls_get_log_health().suppressed_refusals;
    const auto backlog = burst("processConnectRequest: rsp(REJECT): 1005 - Listener's backlog exceeded");
    const auto other = burst("@43:newConnection: connection rejected due to: INTERNAL REJECTION - ERROR:PREDEFINED:0");
    spdlog::set_default_logger(previous);

    CHECK(connection < 100);
    CHECK(response < 100);
    CHECK(suppressed - before == static_cast<uint64_t>(200 - connection - response));
    CHECK(backlog == 100);
    CHECK(other == 100);
    CHECK(sls_get_log_health().suppressed_refusals == suppressed);
}

TEST_CASE("log pipeline: libsrt's own lines go to the logger, never straight to stderr")
{
    std::ostringstream captured;
    auto previous = spdlog::default_logger();
    auto capture =
        std::make_shared<spdlog::logger>("libsrt-capture", std::make_shared<spdlog::sinks::ostream_sink_mt>(captured));
    capture->set_level(spdlog::level::trace);
    spdlog::set_default_logger(capture);
    REQUIRE(CSLSSrt::libsrt_init() == SLS_OK);
    // libsrt logs an error from inside srt_accept, the call that stopped
    // behind a blocked stdout while holding libsrt's global lock.
    const SRTSOCKET sock = srt_create_socket();
    CHECK(srt_accept(sock, nullptr, nullptr) == SRT_INVALID_SOCK);
    srt_close(sock);
    spdlog::set_default_logger(previous);

    const std::string out = captured.str();
    CHECK(out.find("[libsrt]") != std::string::npos);
    CHECK(out.find("not in listening state") != std::string::npos);
}

TEST_CASE("log pipeline: an empty nonblocking accept is debug but a lost caller is an error")
{
    REQUIRE(CSLSSrt::libsrt_init() == SLS_OK);
    const SRTSOCKET listener = srt_create_socket();
    REQUIRE(listener != SRT_INVALID_SOCK);
    sockaddr_in local{};
    local.sin_family = AF_INET;
    local.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    const bool blocking = false;
    REQUIRE(srt_setsockflag(listener, SRTO_RCVSYN, &blocking, sizeof(blocking)) == 0);
    REQUIRE(srt_bind(listener, reinterpret_cast<sockaddr *>(&local), sizeof(local)) == 0);
    REQUIRE(srt_listen(listener, 1) == 0);

    std::ostringstream captured;
    auto previous = spdlog::default_logger();
    auto capture =
        std::make_shared<spdlog::logger>("accept-capture", std::make_shared<spdlog::sinks::ostream_sink_mt>(captured));
    capture->set_pattern("%l %v");
    capture->set_level(spdlog::level::debug);
    spdlog::set_default_logger(capture);
    const auto result = srt_accept(listener, nullptr, nullptr);
    const int error = srt_getlasterror(nullptr);
    sls_libsrt_log_handler(nullptr, 3, "api.cpp", 0, "accept",
                           "/worker: srt_accept: pending connection has unexpectedly closed");
    spdlog::set_default_logger(previous);
    CHECK(srt_close(listener) == 0);
    REQUIRE(result == SRT_INVALID_SOCK);
    REQUIRE(error == SRT_EASYNCRCV);
    std::istringstream output(captured.str());
    std::string line;
    bool saw_empty = false;
    while (std::getline(output, line))
    {
        if (line.find("srt_accept: no pending connection available at the moment") != std::string::npos)
        {
            saw_empty = true;
            CHECK(line.find("debug [libsrt]") == 0);
        }
    }
    CHECK(saw_empty);
    CHECK(captured.str().find("error [libsrt]/worker: srt_accept: pending connection has unexpectedly closed") !=
          std::string::npos);
}

TEST_CASE("log pipeline: the exit drain gives up on a blocked sink at its deadline")
{
    auto blocking = std::make_shared<BlockingSink>();
    auto root = std::make_shared<CSLSRedactingDistSink>();
    root->add_sink(blocking);
    auto pool = std::make_shared<spdlog::details::thread_pool>(16, 1);
    auto security_pool = std::make_shared<spdlog::details::thread_pool>(16, 1);
    auto logger =
        std::make_shared<spdlog::async_logger>("drain-test", root, pool, spdlog::async_overflow_policy::overrun_oldest);
    logger->info("first line, stuck in the sink");
    REQUIRE(blocking->wait_until_blocked(std::chrono::seconds(10)));
    for (int i = 0; i < 8; i++)
        logger->info("queued line {}", i);

    // Exit's side of the contract: the drain returns, unfinished, instead of
    // waiting on the sink.
    auto drain = std::async(std::launch::async, [&] { return sls_log_wait_idle(*pool, *security_pool, *root, 200); });
    REQUIRE(drain.wait_for(std::chrono::seconds(10)) == std::future_status::ready);
    CHECK_FALSE(drain.get());
    CHECK(pool->queue_size() == 8);

    // Once the sink takes writes again, the same drain completes.
    blocking->release();
    CHECK(sls_log_wait_idle(*pool, *security_pool, *root, 10000));
    CHECK(pool->queue_size() == 0);
}

TEST_CASE("log pipeline: the exit report gives up on a full pipe instead of blocking")
{
    int fds[2];
    REQUIRE(pipe(fds) == 0);
    // Fill the pipe nobody reads, then make its write end blocking again, as an
    // inherited stderr would be.
    char chunk[4096];
    memset(chunk, 'x', sizeof(chunk));
    REQUIRE(fcntl(fds[1], F_SETFL, O_NONBLOCK) == 0);
    while (write(fds[1], chunk, sizeof(chunk)) > 0)
    {
    }
    REQUIRE(fcntl(fds[1], F_SETFL, 0) == 0);

    const auto start = std::chrono::steady_clock::now();
    auto report = std::async(std::launch::async, [&] { return sls_write_nonblocking(fds[1], "line\n", 5, 200); });
    REQUIRE(report.wait_for(std::chrono::seconds(10)) == std::future_status::ready);
    CHECK_FALSE(report.get());
    CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(2));
    // The shared descriptor keeps its flags.
    CHECK((fcntl(fds[1], F_GETFL) & O_NONBLOCK) == 0);
    close(fds[0]);
    close(fds[1]);
}

TEST_CASE("log pipeline: the exit report completes a long line through partial writes")
{
    int fds[2];
    REQUIRE(pipe(fds) == 0);
    // Three times the pipe's capacity: it only fits while a reader drains it.
    const std::string line(3 * 65536, 'y');
    auto reader = std::async(std::launch::async,
                             [&]
                             {
                                 std::string got;
                                 char buf[8192];
                                 ssize_t n;
                                 while ((n = read(fds[0], buf, sizeof(buf))) > 0)
                                     got.append(buf, static_cast<size_t>(n));
                                 return got;
                             });
    CHECK(sls_write_nonblocking(fds[1], line.data(), line.size(), 10000));
    close(fds[1]);
    REQUIRE(reader.wait_for(std::chrono::seconds(10)) == std::future_status::ready);
    CHECK(reader.get() == line);
    close(fds[0]);
}

TEST_CASE("log pipeline: the exit report never writes a regular file, which O_NONBLOCK cannot bound")
{
    char path[] = "/tmp/sls-exit-report-XXXXXX";
    const int fd = mkstemp(path);
    REQUIRE(fd >= 0);
    unlink(path);
    CHECK_FALSE(sls_write_nonblocking(fd, "line\n", 5, 200));
    struct stat st;
    REQUIRE(fstat(fd, &st) == 0);
    CHECK(st.st_size == 0);
    close(fd);
}
