#include "doctest.h"

#include <arpa/inet.h>
#include <chrono>
#include <functional>
#include <future>
#include <sstream>
#include <thread>
#include <utility>
#include <vector>

#include "httplib.h"
#include "AsyncHttpClient.hpp"
#include "SLSGroup.hpp"
#include "publisher_path.hpp"
#include "sls_sid.hpp"
#include "spdlog/sinks/ostream_sink.h"

// One worker serves many streams, so no SRT call it makes may wait for a peer.

namespace
{
using Clock = std::chrono::steady_clock;

thread_local SRTSOCKET publisher_listener = SRT_INVALID_SOCK;
thread_local SRTSOCKET player_listener = SRT_INVALID_SOCK;
thread_local SRTSOCKET accepted_player = SRT_INVALID_SOCK;
thread_local bool drop_next_player = false;
thread_local bool closed_during_accept = false;

// Each caller needs a fresh watch: a level-triggered notice for the first
// viewer would otherwise satisfy the wait for the second one too.
void watch_listener(int poll, SRTSOCKET listener)
{
    REQUIRE(listener != SRT_INVALID_SOCK);
    const int events = SRT_EPOLL_ACCEPT | SRT_EPOLL_ERR;
    REQUIRE(srt_epoll_add_usock(poll, listener, &events) == 0);
    SRT_EPOLL_EVENT event{};
    REQUIRE(srt_epoll_uwait(poll, &event, 1, 0) == 0);
}

void wait_for_queue(int poll, SRTSOCKET listener)
{
    SRT_EPOLL_EVENT event{};
    REQUIRE(srt_epoll_uwait(poll, &event, 1, 2000) == 1);
    REQUIRE(event.fd == listener);
    REQUIRE((event.events & SRT_EPOLL_ACCEPT) != 0);
    REQUIRE((event.events & SRT_EPOLL_ERR) == 0);
    REQUIRE(srt_epoll_remove_usock(poll, listener) == 0);
}

// Whether `step` comes back by itself. If it does not, closing `fd` ends its
// wait, so a failure is reported instead of hanging the test.
bool returns(const std::function<void()> &step, SRTSOCKET fd)
{
    std::future<void> done = std::async(std::launch::async, step);
    if (done.wait_for(std::chrono::seconds(5)) == std::future_status::ready)
        return true;
    srt_close(fd);
    done.wait();
    return false;
}
} // namespace

// The hook identifies the listener even when libsrt rejects registration
// after listen(). Preserve the real result so the manager takes its normal path.
extern "C" int __real_srt_listen_callback(SRTSOCKET, srt_listen_callback_fn *, void *);
extern "C" int __wrap_srt_listen_callback(SRTSOCKET fd, srt_listen_callback_fn *hook, void *opaque)
{
    if (hook == sls_publisher_listen_callback)
        publisher_listener = fd;
    else if (hook == sls_player_listen_callback)
        player_listener = fd;
    return __real_srt_listen_callback(fd, hook, opaque);
}

// Model the fork's failed lookup after a real queue removal. Do not depend
// on scheduling its garbage collector between the pop and the lookup.
extern "C" SRTSOCKET __real_srt_accept(SRTSOCKET, sockaddr *, int *);
extern "C" SRTSOCKET __wrap_srt_accept(SRTSOCKET fd, sockaddr *address, int *length)
{
    closed_during_accept = false;
    const SRTSOCKET child = __real_srt_accept(fd, address, length);
    if (fd == player_listener && child != SRT_INVALID_SOCK)
        accepted_player = child;
    if (!drop_next_player || fd != player_listener || child == SRT_INVALID_SOCK)
        return child;
    drop_next_player = false;
    CHECK(srt_close(child) == 0);
    closed_during_accept = true;
    return SRT_INVALID_SOCK;
}

extern "C" int __real_srt_getlasterror(int *);
extern "C" int __wrap_srt_getlasterror(int *system_error)
{
    if (!closed_during_accept)
        return __real_srt_getlasterror(system_error);
    if (system_error)
        *system_error = 0;
    return SRT_ESCLOSED;
}

extern "C" const char *__real_srt_getlasterror_str();
extern "C" const char *__wrap_srt_getlasterror_str()
{
    return closed_during_accept ? srt_strerror(SRT_ESCLOSED, 0) : __real_srt_getlasterror_str();
}

TEST_CASE("viewers connected before their listener joins the worker are admitted without another arrival")
{
    PublisherPath path;
    const int port = PublisherPath::free_port();
    path.configure(" allow publish all;\n allow play all;", false,
                   " idle_streams_timeout 30;\n listen_player " + std::to_string(port) + ";\n", 0);
    REQUIRE(port != path.port);

    CSLSManager previous;
    size_t viewers = 1;
    bool departure = false;
    SUBCASE("at startup") {}
    SUBCASE("a viewer remains queued when the first accept loses its caller")
    {
        departure = true;
    }
    SUBCASE("on the replacement listener after configuration reload")
    {
        REQUIRE(previous.start() == SLS_OK);
        std::shared_ptr<sls_conf_base_t> candidate;
        REQUIRE(sls_conf_read(path.config_path.c_str(), candidate) == SLS_OK);
        REQUIRE(previous.reload() == SLS_OK);
        sls_conf_publish(std::move(candidate));
        viewers = 2;
    }

    CSLSManager manager;
    publisher_listener = player_listener = SRT_INVALID_SOCK;
    REQUIRE(manager.start() == SLS_OK);
    REQUIRE(manager.is_single_thread());
    // Only the publisher listener is adopted on the first pass. No other
    // thread drives the worker while the viewers complete their handshakes.
    manager.single_thread_handler();
    path.poll = srt_epoll_create();
    REQUIRE(path.poll >= 0);
    watch_listener(path.poll, publisher_listener);
    path.client = path.connect(AF_INET);
    wait_for_queue(path.poll, publisher_listener);
    char payload[TS_UDP_LEN]{};
    REQUIRE(srt_sendmsg(path.client, payload, sizeof(payload), -1, 1) == sizeof(payload));
    std::vector<SRTSOCKET> callers;
    const size_t connections = departure ? viewers + 1 : viewers;
    for (size_t i = 0; i < connections; ++i)
    {
        watch_listener(path.poll, player_listener);
        callers.push_back(path.connect(AF_INET, 0, "play/live/fixture", port));
        REQUIRE(srt_getsockstate(callers.back()) == SRTS_CONNECTED);
        wait_for_queue(path.poll, player_listener);
    }

    const std::string stream = "publish/live/fixture";
    const auto deadline = Clock::now() + std::chrono::seconds(2);
    size_t admitted = 0;
    bool published = false;
    drop_next_player = departure;
    while ((!published || admitted < viewers) && Clock::now() < deadline)
    {
        manager.single_thread_handler();
        closed_during_accept = false;
        const auto publishers = manager.generate_json_for_publisher(stream, 0).at("publishers");
        if (publishers.contains(stream))
        {
            const auto &publisher = publishers.at(stream);
            published = publisher.at("mediaBytesReceived") == sizeof(payload);
            admitted = publisher.at("players").size();
        }
    }
    const bool missed_departure = std::exchange(drop_next_player, false);
    CHECK_FALSE(missed_departure);
    CHECK(published);
    CHECK(admitted == viewers);
    for (const auto caller : callers)
        CHECK(srt_close(caller) == 0);
    manager.stop();
    previous.stop();
}

TEST_CASE("shutdown lets a queued publisher remove itself before its map is destroyed")
{
    PublisherPath path;
    path.configure(" allow publish all;", false, "", 0);
    auto *root = reinterpret_cast<sls_conf_srt_t *>(sls_conf_get_root_conf());
    REQUIRE(root != nullptr);
    root->worker_connections = 1; // The listener fills the only slot, regardless of housekeeping timing.
    CSLSManager manager;
    publisher_listener = SRT_INVALID_SOCK;
    REQUIRE(manager.start() == SLS_OK);
    path.poll = srt_epoll_create();
    REQUIRE(path.poll >= 0);
    watch_listener(path.poll, publisher_listener);
    path.client = path.connect(AF_INET);
    wait_for_queue(path.poll, publisher_listener);
    manager.single_thread_handler(); // adopt the listener
    manager.single_thread_handler(); // publish and queue its caller
    const std::string stream = "publish/live/fixture";
    CHECK(manager.generate_json_for_publisher(stream, 0).at("publishers").contains(stream));

    // Observe synchronous removal, not just absence of a crash: clear()
    // can leave the destroyed map's storage allocated.
    std::ostringstream captured;
    auto previous = spdlog::default_logger();
    auto capture =
        std::make_shared<spdlog::logger>("stop-capture", std::make_shared<spdlog::sinks::ostream_sink_mt>(captured));
    capture->set_level(spdlog::level::debug);
    spdlog::set_default_logger(capture);
    manager.stop();
    spdlog::set_default_logger(previous);
    const auto log = captured.str();
    const auto queued = log.find("release rolelist, size=1.");
    const auto removed = log.find("CSLSMapPublisher::remove, publisher=");
    const auto cleared = log.find("CSLSMapPublisher::clear");
    REQUIRE(cleared != std::string::npos);
    CHECK(queued < removed);
    CHECK(removed < cleared);
}

TEST_CASE("listener retirement closes a viewer still waiting for a key lookup")
{
    bool reload = false;
    SUBCASE("stop") {}
    SUBCASE("reload")
    {
        reload = true;
    }

    std::promise<void> requested;
    std::promise<void> release;
    auto verdict = release.get_future();
    bool released = false;
    httplib::Server resolver;
    resolver.Get("/key",
                 [&](const httplib::Request &, httplib::Response &response)
                 {
                     requested.set_value();
                     released = verdict.wait_for(std::chrono::seconds(8)) == std::future_status::ready;
                     response.set_content(R"({"stream_id":"publish/live/fixture"})", "application/json");
                 });
    const int port = resolver.bind_to_any_port("127.0.0.1");
    REQUIRE(port > 0);
    PublisherPath path;
    path.open(" allow play all;", false,
              " player_key_auth_url http://127.0.0.1:" + std::to_string(port) +
                  "/key;\n player_key_auth_timeout 10000;\n",
              false);
    path.client = path.connect(AF_INET, 0, "play/live/uncachedkey");
    wait_for_queue(path.poll, player_listener);
    auto listener = std::static_pointer_cast<CSLSListener>(path.listener);
    accepted_player = SRT_INVALID_SOCK;
    std::thread server([&] { resolver.listen_after_bind(); });
    resolver.wait_until_ready();
    listener->on_worker_tick();
    const auto lookup = requested.get_future().wait_for(std::chrono::seconds(5));
    const auto before = srt_getsockstate(accepted_player);
    if (reload)
        listener->uninit_for_reload();
    else
        listener->uninit();
    const auto after = srt_getsockstate(accepted_player);
    release.set_value();
    resolver.stop();
    server.join();

    // Let the HTTP pool finish logging before the next fixture changes loggers.
    const auto &http = AsyncHttpClient::instance();
    const auto deadline = Clock::now() + std::chrono::seconds(5);
    while (http.get_tasks_running() != 0 && Clock::now() < deadline)
        std::this_thread::yield();
    CHECK(http.get_tasks_running() == 0);
    REQUIRE(lookup == std::future_status::ready);
    REQUIRE(released);
    REQUIRE(before == SRTS_CONNECTED);
    CHECK((after == SRTS_CLOSED || after == SRTS_NONEXIST));
    listener->on_worker_tick();
    CHECK(path.roles.size() == 0);
}

TEST_CASE("a caller that leaves before it is accepted does not stop the worker")
{
    PublisherPath path;
    SUBCASE("on the player port")
    {
        path.open(" allow publish all;", false, "", false);
    }
    SUBCASE("on the publisher port")
    {
        path.open(" allow publish all;");
    }
    const SRTSOCKET listener = path.listener->get_fd();
    CSLSGroup worker;
    REQUIRE(worker.init_epoll() == 0);
    worker.set_role_list(&path.roles);
    REQUIRE(path.roles.push(path.listener) == 0);
    const auto deadline = Clock::now() + std::chrono::seconds(10);
    while (path.roles.size() > 0 && Clock::now() < deadline)
        worker.handler();
    REQUIRE(path.roles.size() == 0);

    // The worker is busy elsewhere while the caller comes and goes.
    path.client = path.connect(AF_INET);
    SRT_EPOLL_EVENT event{};
    REQUIRE(srt_epoll_uwait(path.poll, &event, 1, 5000) == 1);
    REQUIRE(event.fd == listener);
    const SRTSOCKET caller = std::exchange(path.client, SRT_INVALID_SOCK);
    REQUIRE(srt_close(caller) == 0);
    // The cleanup pass that frees the caller's socket has also taken the caller
    // out of the listener's queue, but the listener still counts as ready.
    while (srt_getsockstate(caller) != SRTS_NONEXIST && Clock::now() < deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    REQUIRE(srt_getsockstate(caller) == SRTS_NONEXIST);

    int handled = -1;
    CHECK(returns([&] { handled = worker.handler(); }, listener));
    CHECK(handled == 0);
    CHECK(srt_epoll_uwait(path.poll, &event, 1, 0) == 0); // not ready any more, so the worker does not spin
    CHECK_FALSE(path.listener->is_invalid());

    path.listener->uninit();
    worker.uninit_epoll();
}

TEST_CASE("a publisher with nothing to read does not stop the worker")
{
    PublisherPath path;
    path.open(" allow publish all;");
    path.publish(AF_INET, true);
    const std::shared_ptr<CSLSRole> publisher = path.roles.pop();
    REQUIRE(publisher != nullptr);
    const int events = SRT_EPOLL_IN | SRT_EPOLL_ERR;
    REQUIRE(srt_epoll_add_usock(path.poll, publisher->get_fd(), &events) == 0);
    SRT_EPOLL_EVENT event{};
    REQUIRE(srt_epoll_uwait(path.poll, &event, 1, 5000) == 1);
    REQUIRE(publisher->handler() == TS_UDP_LEN);

    int read = SLS_ERROR;
    CHECK(returns([&] { read = publisher->handler(); }, publisher->get_fd()));
    CHECK(read == SLS_OK);
    CHECK(srt_getsockstate(path.client) == SRTS_CONNECTED);
    publisher->uninit();
}
