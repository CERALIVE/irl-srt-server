#include "doctest.h"

#include <chrono>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "httplib.h"

#include "SLSGroup.hpp"
#include "publisher_path.hpp"

// What a publisher leaves behind when it says goodbye, over real SRT sockets.
// SRT holds received media for the latency window, so at the goodbye the server
// still owes the viewers up to that many seconds of the stream.

namespace
{
using Clock = std::chrono::steady_clock;

// "a0 a1 a2 ": the packets a sender numbered, in order.
std::string numbered(char sender, int count)
{
    std::string media;
    for (int i = 0; i < count; ++i)
        media += sender + std::to_string(i) + " ";
    return media;
}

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
        const auto deadline = Clock::now() + limit;
        while (!done())
        {
            if (Clock::now() >= deadline)
                return false;
            front.handler();
            read();
        }
        return true;
    }

    SRTSOCKET publisher(int latency_ms)
    {
        callers.push_back(path.connect(AF_INET, latency_ms));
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
        REQUIRE(until(
            [&]
            {
                int unconfirmed = 0;
                int size = sizeof(unconfirmed);
                return srt_getsockflag(caller, SRTO_SNDDATA, &unconfirmed, &size) == 0 && unconfirmed == 0;
            }));
        REQUIRE(srt_close(caller) == 0);
    }

    bool empty() { return path.publishers.get_publishers().empty(); }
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
    std::mutex mutex;
    std::vector<std::string> hooks;
    httplib::Server backend;
    backend.Post("/hook",
                 [&](const httplib::Request &request, httplib::Response &response)
                 {
                     const std::lock_guard<std::mutex> lock(mutex);
                     hooks.push_back(request.get_param_value("on_event"));
                     response.set_content("OK", "text/plain");
                 });
    const int port = backend.bind_to_any_port("127.0.0.1");
    REQUIRE(port > 0);
    std::thread server([&] { backend.listen_after_bind(); });
    const auto posted = [&]
    {
        const std::lock_guard<std::mutex> lock(mutex);
        return hooks;
    };
    {
        Relay relay(" on_event_url http://127.0.0.1:" + std::to_string(port) + "/hook;\n");
        const SRTSOCKET a = relay.publisher(1500);
        REQUIRE(Relay::send(a, 'a', 40));
        relay.goodbye(a);
        CHECK(relay.until([&] { return posted().size() == 2; }));
        CHECK(relay.received.empty());
        const SRTSOCKET b = relay.publisher(1500);
        REQUIRE(Relay::send(b, 'b', 40));

        CHECK(relay.until([&] { return relay.packets >= 80; }));
        CHECK(relay.received == numbered('a', 40) + numbered('b', 40));
        CHECK(srt_getsockstate(b) == SRTS_CONNECTED);
        CHECK(posted() == std::vector<std::string>{"on_connect", "on_close", "on_connect"});
    }
    backend.stop();
    server.join();
}
