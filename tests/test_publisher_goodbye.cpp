#include "doctest.h"

#include <algorithm>
#include <chrono>
#include <functional>
#include <future>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "httplib.h"

#include "AsyncHttpClient.hpp"
#include "SLSGroup.hpp"
#include "SLSManager.hpp"
#include "publisher_path.hpp"

// What a publisher leaves behind when it says goodbye, over real SRT sockets.
// SRT holds received media for the latency window, so at the goodbye the server
// still owes the viewers up to that many seconds of the stream.

namespace
{
using Clock = std::chrono::steady_clock;

// "a0 a1 a2 ": the packets a sender numbered in one byte, in order.
std::string numbered(char sender, int count)
{
    std::string media;
    for (int i = 0; i < count; ++i)
        media += sender + std::to_string(i % 256) + " ";
    return media;
}

// Runs `step` until `done` holds.
bool step_until(const std::function<void()> &step, const std::function<bool()> &done, std::chrono::milliseconds limit)
{
    const auto deadline = Clock::now() + limit;
    while (!done())
    {
        if (Clock::now() >= deadline)
            return false;
        step();
    }
    return true;
}

// Whether the server has confirmed everything `caller` sent.
bool all_confirmed(SRTSOCKET caller)
{
    int unconfirmed = 0;
    int size = sizeof(unconfirmed);
    return srt_getsockflag(caller, SRTO_SNDDATA, &unconfirmed, &size) == 0 && unconfirmed == 0;
}

// The webhook backend of a server: records every event.
class Backend
{
public:
    // `single_session` refuses a publisher as long as another one has not closed.
    explicit Backend(bool single_session = false)
    {
        m_server.Post("/hook",
                      [this, single_session](const httplib::Request &request, httplib::Response &response)
                      {
                          const std::string event = request.get_param_value("on_event");
                          std::shared_future<void> verdict;
                          {
                              const std::lock_guard<std::mutex> lock(m_mutex);
                              m_events.push_back(event);
                              m_open += event == "on_connect" ? 1 : -1;
                              if (single_session && m_open > 1)
                                  response.status = 409;
                              if (event == "on_connect")
                                  verdict = m_verdict;
                          }
                          if (verdict.valid())
                              verdict.wait_for(std::chrono::seconds(4));
                          response.set_content("OK", "text/plain");
                      });
        m_port = m_server.bind_to_any_port("127.0.0.1");
        REQUIRE(m_port > 0);
        m_thread = std::thread([this] { m_server.listen_after_bind(); });
    }

    ~Backend()
    {
        m_server.stop();
        m_thread.join();
    }

    std::string directive() const
    {
        return " on_event_url http://127.0.0.1:" + std::to_string(m_port) + "/hook;\n";
    }

    std::vector<std::string> events()
    {
        const std::lock_guard<std::mutex> lock(m_mutex);
        return m_events;
    }

    std::ptrdiff_t connects()
    {
        const std::lock_guard<std::mutex> lock(m_mutex);
        return std::count(m_events.begin(), m_events.end(), "on_connect");
    }

    // Answers later publishers only once `verdict` is ready.
    void hold(std::shared_future<void> verdict)
    {
        const std::lock_guard<std::mutex> lock(m_mutex);
        m_verdict = std::move(verdict);
    }

private:
    httplib::Server m_server;
    std::thread m_thread;
    int m_port = 0;
    std::mutex m_mutex;
    std::vector<std::string> m_events;
    int m_open = 0;
    std::shared_future<void> m_verdict;
};

using Events = std::vector<std::string>;

// The listener runs on a worker driven by the test, every publisher on a second
// worker thread, and the test reads the stream's ring the way a player does.
struct Relay
{
    PublisherPath path;
    CSLSGroup front;
    CSLSGroup back;
    std::vector<SRTSOCKET> callers;
    char key[21] = "publish/live/fixture";
    SLSRecycleArrayID position{};
    std::string received;
    int packets = 0;

    explicit Relay(const std::string &directives = "")
    {
        path.open(" allow publish all;", false,
                  " latency_min 100;\n latency_max 10000;\n idle_streams_timeout 30;\n" + directives);
        REQUIRE(path.data.add(key) == SLS_OK);
        position.bFirst = true;
        read();
        REQUIRE(front.init_epoll() == 0);
        front.set_role_list(&path.roles);
        front.set_worker_connections(1); // the listener, so publishers go to the other worker
        REQUIRE(path.roles.push(path.listener) == 0);
        REQUIRE(until([&] { return path.roles.size() == 0; }));
        back.set_role_list(&path.roles);
        back.set_worker_number(1);
        REQUIRE(back.init_epoll() == 0);
        REQUIRE(back.start() == 0);
    }

    ~Relay()
    {
        back.stop();
        back.uninit_epoll();
        path.listener->uninit();
        for (const SRTSOCKET caller : callers)
            srt_close(caller);
        front.uninit_epoll();
    }

    void read()
    {
        char media[DATA_BUFF_SIZE];
        int size = 0;
        while ((size = path.data.get(key, media, sizeof(media), &position, TS_UDP_LEN)) > 0)
        {
            for (int at = 0; at < size; at += TS_UDP_LEN, ++packets)
                received += media[at + 4] + std::to_string(static_cast<unsigned char>(media[at + 5])) + " ";
        }
    }

    // Runs the listener's worker until `done` holds.
    bool until(const std::function<bool()> &done, std::chrono::milliseconds limit = std::chrono::seconds(8))
    {
        return step_until(
            [this]
            {
                front.handler();
                read();
            },
            done, limit);
    }

    SRTSOCKET publisher(int latency_ms, const std::string &stream = "publish/live/fixture")
    {
        callers.push_back(path.connect(AF_INET, latency_ms, stream));
        return callers.back();
    }

    // False once the server has closed the connection. `ahead` stamps the
    // media for playout that much later than now.
    static bool send(SRTSOCKET caller, char sender, int count, std::chrono::microseconds ahead = {})
    {
        for (int i = 0; i < count; ++i)
        {
            char media[TS_UDP_LEN]{};
            for (int at = 0; at < TS_UDP_LEN; at += TS_PACK_LEN)
            {
                media[at] = 0x47; // a null packet, so no parser reads the numbering
                media[at + 1] = 0x1f;
                media[at + 2] = static_cast<char>(0xff);
                media[at + 3] = 0x10;
            }
            media[4] = sender;
            media[5] = static_cast<char>(i);
            SRT_MSGCTRL control = srt_msgctrl_default;
            if (ahead.count() > 0)
                control.srctime = srt_time_now() + ahead.count();
            if (srt_sendmsg2(caller, media, sizeof(media), &control) != TS_UDP_LEN)
                return false;
        }
        return true;
    }

    // Closes a publisher the way an encoder does: once the server has confirmed
    // everything that was sent.
    void goodbye(SRTSOCKET caller)
    {
        REQUIRE(until([&] { return all_confirmed(caller); }));
        REQUIRE(srt_close(caller) == 0);
    }

    // A whole short session, until the backend has heard of its end.
    void visit(Backend &backend, char sender, int count, const std::string &stream = "publish/live/fixture")
    {
        const size_t before = backend.events().size();
        const SRTSOCKET caller = publisher(3000, stream);
        REQUIRE(send(caller, sender, count));
        goodbye(caller);
        REQUIRE(until([&] { return backend.events().size() == before + 2; }));
    }

    bool empty() { return path.publishers.get_publishers().empty(); }
};

// A whole server on one worker, which the test drives.
struct Server
{
    PublisherPath path;
    CSLSManager manager;

    explicit Server(const std::string &directives, bool twin = false)
    {
        path.configure(" allow publish all;", false,
                       " latency_min 100;\n latency_max 10000;\n idle_streams_timeout 30;\n" + directives, 0, twin);
        REQUIRE(manager.start() == SLS_OK);
        REQUIRE(manager.is_single_thread());
        // Adopts the listeners, so their events are not missed. A pass adopts at
        // most one, and not every pass looks for one.
        for (int pass = 0; pass < 10; ++pass)
            manager.single_thread_handler();
    }

    ~Server()
    {
        manager.stop();
    }

    bool until(const std::function<bool()> &done, std::chrono::milliseconds limit = std::chrono::seconds(8))
    {
        return step_until([this] { manager.single_thread_handler(); }, done, limit);
    }

    bool on_air()
    {
        return !manager.generate_json_for_publisher("publish/live/fixture", 0).at("publishers").empty();
    }
};
} // namespace

TEST_CASE("everything held at a publisher's goodbye still reaches the viewers")
{
    Relay relay;
    const SRTSOCKET a = relay.publisher(1500);
    REQUIRE(Relay::send(a, 'a', 40));
    relay.goodbye(a);
    REQUIRE(relay.received.empty()); // all of it is still inside the latency window

    CHECK(relay.until([&] { return relay.empty(); }));
    CHECK(relay.received == numbered('a', 40));
    CHECK(relay.path.data.get_stream_count() == 0);
}

TEST_CASE("a publisher that said goodbye is replaced at once, and no media of either is lost")
{
    Relay relay;
    const SRTSOCKET a = relay.publisher(1500);
    REQUIRE(Relay::send(a, 'a', 40));
    relay.goodbye(a);
    const SRTSOCKET b = relay.publisher(1500);
    REQUIRE(Relay::send(b, 'b', 40));
    REQUIRE(relay.received.empty());

    CHECK(relay.until([&] { return relay.packets >= 80; }));
    CHECK(relay.received == numbered('a', 40) + numbered('b', 40));
    CHECK(srt_getsockstate(b) == SRTS_CONNECTED);
    CHECK(relay.path.publishers.get_publishers().size() == 1);
    CHECK(Relay::send(b, 'c', 5));
    CHECK(relay.until([&] { return relay.packets >= 85; }));
}

TEST_CASE("a replacement that leaves again while it waits is played out in order")
{
    Relay relay;
    const SRTSOCKET a = relay.publisher(1500);
    REQUIRE(Relay::send(a, 'a', 40));
    relay.goodbye(a);
    const SRTSOCKET b = relay.publisher(1500);
    REQUIRE(Relay::send(b, 'b', 40));
    relay.goodbye(b);
    const SRTSOCKET c = relay.publisher(1500);
    REQUIRE(Relay::send(c, 'c', 40));
    REQUIRE(relay.received.empty());

    CHECK(relay.until([&] { return relay.packets >= 120; }));
    CHECK(relay.received == numbered('a', 40) + numbered('b', 40) + numbered('c', 40));
    CHECK(srt_getsockstate(c) == SRTS_CONNECTED);
}

TEST_CASE("a replacement that waited longer than workers may take to pick it up is not dropped")
{
    Relay relay;
    const SRTSOCKET a = relay.publisher(6000);
    REQUIRE(Relay::send(a, 'a', 40));
    relay.goodbye(a);
    const SRTSOCKET b = relay.publisher(6000);
    REQUIRE(Relay::send(b, 'b', 40));

    CHECK(relay.until([&] { return relay.packets >= 80; }, std::chrono::seconds(10)));
    CHECK(relay.received == numbered('a', 40) + numbered('b', 40));
    CHECK(srt_getsockstate(b) == SRTS_CONNECTED);
}

TEST_CASE("a replacement with a shorter latency does not wait for the old one to play out")
{
    Relay relay;
    const SRTSOCKET a = relay.publisher(6000);
    REQUIRE(Relay::send(a, 'a', 40));
    relay.goodbye(a);
    const SRTSOCKET b = relay.publisher(200);
    REQUIRE(Relay::send(b, 'b', 40));

    CHECK(relay.until([&] { return relay.packets >= 40; }, std::chrono::seconds(3)));
    CHECK(relay.received == numbered('b', 40));
    CHECK(srt_getsockstate(b) == SRTS_CONNECTED);
}

TEST_CASE("media that never comes due cannot keep a departed publisher")
{
    Relay relay;
    const SRTSOCKET a = relay.publisher(200);
    // Media that arrived ends the probation for silent publishers, which would
    // otherwise close this one.
    REQUIRE(Relay::send(a, 'a', 10));
    REQUIRE(relay.until([&] { return relay.packets == 10; }));
    REQUIRE(Relay::send(a, 'b', 40, std::chrono::seconds(60)));
    relay.goodbye(a);

    CHECK(relay.until([&] { return relay.empty(); }, std::chrono::seconds(4)));
    CHECK(relay.received == numbered('a', 10));
}

TEST_CASE("a live publisher is not replaced")
{
    Relay relay;
    const SRTSOCKET a = relay.publisher(200);
    REQUIRE(Relay::send(a, 'a', 40));
    REQUIRE(relay.until([&] { return relay.packets == 40; }));
    const SRTSOCKET b = relay.publisher(200);
    CHECK(relay.until([&] { return srt_getsockstate(b) != SRTS_CONNECTED; }));

    CHECK(srt_getsockstate(a) == SRTS_CONNECTED);
    CHECK(Relay::send(a, 'a', 40));
    CHECK(relay.until([&] { return relay.packets == 80; }));
    CHECK(relay.received == numbered('a', 40) + numbered('a', 40));
}

TEST_CASE("the close hook is posted once, at the goodbye, so a gated replacement is authorized after it")
{
    Backend backend;
    Relay relay(backend.directive());
    const SRTSOCKET a = relay.publisher(1500);
    REQUIRE(Relay::send(a, 'a', 40));
    relay.goodbye(a);
    CHECK(relay.until([&] { return backend.events().size() == 2; }));
    CHECK(relay.received.empty());
    const SRTSOCKET b = relay.publisher(1500);
    REQUIRE(Relay::send(b, 'b', 40));

    CHECK(relay.until([&] { return relay.packets >= 80; }));
    CHECK(relay.received == numbered('a', 40) + numbered('b', 40));
    CHECK(srt_getsockstate(b) == SRTS_CONNECTED);
    CHECK(backend.events() == Events{"on_connect", "on_close", "on_connect"});
}

TEST_CASE("the close hook of a replacement that leaves while it waits does not wait either")
{
    Backend backend(true); // so a late close hook locks the next publisher out
    Relay relay(backend.directive());
    for (const char sender : {'a', 'b'})
        relay.visit(backend, sender, 40);
    CHECK(relay.received.empty()); // the first one still plays out
    const SRTSOCKET c = relay.publisher(3000);
    CHECK(Relay::send(c, 'c', 40));

    CHECK(relay.until([&] { return relay.packets >= 120; }));
    CHECK(relay.received == numbered('a', 40) + numbered('b', 40) + numbered('c', 40));
    CHECK(srt_getsockstate(c) == SRTS_CONNECTED);
    CHECK(backend.events() == Events{"on_connect", "on_close", "on_connect", "on_close", "on_connect"});
}

TEST_CASE("one stream may not queue publishers without limit")
{
    Backend backend;
    Relay relay(backend.directive());
    // The first plays out, the other four take every place its stream has.
    for (const char sender : {'a', 'b', 'c', 'd', 'e'})
        relay.visit(backend, sender, 5);
    const SRTSOCKET f = relay.publisher(3000);
    CHECK(Relay::send(f, 'f', 5));
    relay.publisher(200, "publish/live/other");
    CHECK(relay.until([&] { return relay.path.publishers.get_publisher("publish/live/other") != nullptr; }));
    REQUIRE(relay.received.empty());

    // The oldest of those that waited made room for the newest.
    CHECK(relay.until([&] { return relay.packets >= 25; }));
    CHECK(relay.received ==
          numbered('a', 5) + numbered('c', 5) + numbered('d', 5) + numbered('e', 5) + numbered('f', 5));
    CHECK(srt_getsockstate(f) == SRTS_CONNECTED);
    CHECK(backend.connects() == 7); // six and the other stream
}

TEST_CASE("a waiting publisher that is still connected is not pushed out by the next one")
{
    Backend backend;
    Relay relay(backend.directive());
    for (const char sender : {'a', 'b', 'c', 'd'})
        relay.visit(backend, sender, 5);
    const SRTSOCKET e = relay.publisher(3000);
    REQUIRE(Relay::send(e, 'e', 5));
    REQUIRE(relay.until([&] { return backend.connects() == 5; }));
    const SRTSOCKET refused = relay.publisher(3000);
    Relay::send(refused, 'f', 5);

    CHECK(relay.until([&] { return relay.packets >= 25; }));
    CHECK(relay.received ==
          numbered('a', 5) + numbered('b', 5) + numbered('c', 5) + numbered('d', 5) + numbered('e', 5));
    CHECK(srt_getsockstate(e) == SRTS_CONNECTED);
    CHECK(backend.connects() == 5);
}

TEST_CASE("held media over the limit costs the stream that holds most its oldest sessions, and a short pause")
{
    Backend backend;
    Relay relay(backend.directive() + " publisher_held_media_max_mb 1;\n"); // 699 packets
    // One on air and one waiting have to go before the rest fits.
    relay.visit(backend, 'a', 5);
    relay.visit(backend, 'b', 400);
    relay.visit(backend, 'c', 400);
    const auto paused = [&] { return relay.path.publishers.is_paused("publish/live/fixture", sls_steady_ms()); };
    REQUIRE(relay.until(paused));
    relay.publisher(3000); // refused before the backend is asked
    relay.publisher(3000, "publish/live/other");
    CHECK(relay.until([&] { return relay.path.publishers.get_publisher("publish/live/other") != nullptr; }));
    CHECK(backend.connects() == 4);

    CHECK(relay.until([&] { return !paused(); }));
    const SRTSOCKET d = relay.publisher(3000);
    CHECK(relay.until([&] { return backend.connects() == 5; }));
    CHECK(srt_getsockstate(d) == SRTS_CONNECTED);
    CHECK(relay.until([&] { return relay.packets >= 400; }));
    CHECK(relay.received == numbered('c', 400));
}

TEST_CASE("a flood under one name does not cost another stream its end")
{
    Backend backend;
    Relay relay(backend.directive() + " publisher_held_media_max_mb 1;\n");
    relay.visit(backend, 'a', 200);
    relay.visit(backend, 'x', 300, "publish/live/other");
    relay.visit(backend, 'y', 400, "publish/live/other");
    REQUIRE(relay.until([&] { return relay.path.publishers.is_paused("publish/live/other", sls_steady_ms()); }));
    REQUIRE(relay.received.empty());

    CHECK(relay.until([&] { return relay.packets >= 200; }));
    CHECK(relay.received == numbered('a', 200));
}

TEST_CASE("/disconnect also ends the publisher that waits behind one that said goodbye")
{
    bool authorized = false;
    SUBCASE("once it is authorized")
    {
        authorized = true;
    }
    SUBCASE("while the backend still decides about it") {}
    Backend backend;
    Server server(backend.directive());
    const SRTSOCKET a = server.path.connect(AF_INET, 3000);
    REQUIRE(Relay::send(a, 'a', 40));
    REQUIRE(server.until([&] { return server.on_air() && all_confirmed(a); }));
    REQUIRE(srt_close(a) == 0);
    REQUIRE(server.until([&] { return backend.events().size() == 2; }));
    std::promise<void> verdict;
    if (!authorized)
        backend.hold(verdict.get_future().share());
    const SRTSOCKET b = server.path.connect(AF_INET, 3000);
    REQUIRE(Relay::send(b, 'b', 40));
    REQUIRE(server.until([&] { return backend.events().size() == 3; }));
    if (authorized)
    {
        const AsyncHttpClient &client = AsyncHttpClient::instance();
        REQUIRE(server.until([&] { return client.get_tasks_queued() + client.get_tasks_running() == 0; }));
        server.manager.single_thread_handler(); // reads the verdict
    }
    REQUIRE(server.on_air()); // the first one, still playing out

    CHECK(server.manager.disconnect_stream("publish/live/fixture").at("status") == "ok");
    if (!authorized)
        verdict.set_value();
    // Long before the first one would have played out.
    CHECK(server.until([&] { return backend.events().size() == 4 && !server.on_air(); },
                       std::chrono::milliseconds(1500)));
    CHECK(backend.events() == Events{"on_connect", "on_close", "on_connect", "on_close"});
    CHECK(server.until([&] { return srt_getsockstate(b) != SRTS_CONNECTED; }));
    CHECK_FALSE(server.on_air());
    srt_close(b);
}

TEST_CASE("/disconnect ends a live publisher although another server block has one waiting under its name")
{
    Backend backend;
    Server server(backend.directive(), true);
    const SRTSOCKET live = server.path.connect(AF_INET, 200, "publish/live/fixture", server.path.twin_port);
    REQUIRE(Relay::send(live, 'a', 40));
    REQUIRE(server.until([&] { return server.on_air(); }));
    std::promise<void> verdict;
    backend.hold(verdict.get_future().share());
    const SRTSOCKET waiting = server.path.connect(AF_INET, 200);
    REQUIRE(server.until([&] { return backend.connects() == 2; }));

    CHECK(server.manager.disconnect_stream("publish/live/fixture").at("status") == "ok");
    CHECK(server.until([&] { return !server.on_air(); }, std::chrono::milliseconds(1500)));
    verdict.set_value();
    CHECK(server.until([&] { return backend.events().size() == 4; }));
    CHECK(backend.events() == Events{"on_connect", "on_connect", "on_close", "on_close"});
    CHECK_FALSE(server.on_air());
    srt_close(live);
    srt_close(waiting);
}
