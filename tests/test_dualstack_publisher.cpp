#include "doctest.h"

#include <arpa/inet.h>
#include <algorithm>
#include <chrono>
#include <memory>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "SLSGroup.hpp"
#include "SLSManager.hpp"
#include "SLSPublisher.hpp"
#include "SLSPuller.hpp"
#include "publisher_path.hpp"
#include "spdlog/sinks/ostream_sink.h"

TEST_CASE("publisher and puller store and count whole TS messages or refuse the entire message")
{
    for (const bool pull : {false, true})
    {
        struct Message
        {
            int size;
            bool retry = false;
        };
        for (const Message message : {Message{188}, {1000}, {1316}, {1317}, {1456}, {1317, true}})
        {
            const int size = message.size;
            const bool retry = message.retry;
            CAPTURE(pull);
            CAPTURE(size);
            CAPTURE(retry);
            PublisherPath path;
            // The pinned dual-stack receive queue reserves IPv6 header space
            // even for mapped IPv4 peers. Use native IPv4 for the full MTU.
            const bool full_mtu = size == SRT_LIVE_MAX_PLSIZE;
            struct IPv4Listener
            {
                SRTSOCKET fd = SRT_INVALID_SOCK;
                ~IPv4Listener()
                {
                    if (fd != SRT_INVALID_SOCK)
                        srt_close(fd);
                }
            } ipv4;
            if (full_mtu)
            {
                REQUIRE(initialize_logger() == SLS_OK);
                REQUIRE(srt_startup() == 0);
                ipv4.fd = srt_create_socket();
                REQUIRE(ipv4.fd != SRT_INVALID_SOCK);
                sockaddr_in address{};
                address.sin_family = AF_INET;
                address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
                auto *addr = reinterpret_cast<sockaddr *>(&address);
                int len = sizeof(address);
                REQUIRE(srt_bind(ipv4.fd, addr, len) == 0);
                REQUIRE(srt_getsockname(ipv4.fd, addr, &len) == 0);
                path.port = ntohs(address.sin_port);
                REQUIRE(srt_listen(ipv4.fd, 1) == 0);
                path.poll = srt_epoll_create();
                REQUIRE(path.poll >= 0);
                const int listen_events = SRT_EPOLL_IN | SRT_EPOLL_ERR;
                REQUIRE(srt_epoll_add_usock(path.poll, ipv4.fd, &listen_events) == 0);
            }
            else
                path.open(" allow publish all;");
            const auto stream = std::string(pull ? "publish/live/pull" : "publish/live/pub") + std::to_string(size);
            path.client = path.connect(AF_INET, 0, stream, 0, SRT_LIVE_MAX_PLSIZE);
            SRT_EPOLL_EVENT event{};
            REQUIRE(srt_epoll_uwait(path.poll, &event, 1, 5000) == 1);
            REQUIRE(event.fd == (full_mtu ? ipv4.fd : path.listener->get_fd()));
            REQUIRE(srt_epoll_remove_usock(path.poll, event.fd) == 0);

            std::shared_ptr<CSLSRole> reader;
            if (pull || full_mtu)
            {
                const auto fd = srt_accept(event.fd, nullptr, nullptr);
                REQUIRE(fd != SRT_INVALID_SOCK);
                auto socket = std::make_unique<CSLSSrt>();
                REQUIRE(socket->libsrt_set_fd(fd) == SLS_OK);
                if (pull)
                    reader = std::make_shared<CSLSPuller>();
                else
                    reader = std::make_shared<CSLSPublisher>();
                REQUIRE(reader->init() == SLS_OK);
                REQUIRE(reader->set_srt(socket.release()) == SLS_OK);
                reader->set_map_data(stream.c_str(), &path.data);
                reader->set_idle_streams_timeout(-1);
            }
            else
            {
                REQUIRE(path.listener->handler() == 1);
                reader = path.roles.pop();
                REQUIRE(reader != nullptr);
            }

            // Anchor a viewer before sending so even a partial write is observable.
            auto *key = reader->get_map_data_key();
            REQUIRE(path.data.add(key) == SLS_OK);
            SLSRecycleArrayID cursor{};
            cursor.bFirst = true;
            char stored[SRT_LIVE_MAX_PLSIZE]{};
            REQUIRE(path.data.get(key, stored, sizeof(stored), &cursor) == 0);
            const int events = SRT_EPOLL_IN | SRT_EPOLL_ERR;
            REQUIRE(srt_epoll_add_usock(path.poll, reader->get_fd(), &events) == 0);
            const std::string payload(size, 'x');
            REQUIRE(srt_sendmsg(path.client, payload.data(), size, -1, 1) == size);
            REQUIRE(srt_epoll_uwait(path.poll, &event, 1, 5000) == 1);
            REQUIRE((event.events & SRT_EPOLL_IN) != 0);

            std::ostringstream captured;
            auto previous = spdlog::default_logger();
            auto log =
                std::make_shared<spdlog::logger>("payload", std::make_shared<spdlog::sinks::ostream_sink_mt>(captured));
            log->set_pattern("%v");
            log->set_level(spdlog::level::warn);
            spdlog::set_default_logger(log);
            const int result = reader->handler();
            spdlog::set_default_logger(previous);

            const bool accepted = size == 188 || size == 1316;
            const int expected = accepted ? size : 0;
            CHECK(result == (accepted ? size : SLS_ERROR));
            CHECK(reader->get_media_bytes_received() == static_cast<uint64_t>(expected));
            CHECK(path.data.get(key, stored, sizeof(stored), &cursor) == expected);
            const auto lines = captured.str();
            if (accepted)
            {
                CHECK(std::string(stored, size) == payload);
                CHECK(lines.empty());
            }
            else if (retry)
                CHECK(lines.empty());
            else
            {
                CHECK(std::count(lines.begin(), lines.end(), '\n') == 1);
                CHECK(lines.find(std::to_string(size) + " bytes") != std::string::npos);
                CHECK(lines.find("1316") != std::string::npos);
                CHECK(lines.find("stream=" + stream + ",") != std::string::npos);
            }
            reader->uninit();
        }
    }
}

TEST_CASE("bonded publisher stats distinguish connected silence from media progress across resets")
{
    PublisherPath path;
    path.open(" allow publish all;", true);
    path.publish(AF_INET, true);
    auto publisher = path.roles.pop();
    REQUIRE(publisher != nullptr);
    CSLSManager manager;
    const auto stats = [&](int clear) { return manager.create_json_stats_for_publisher(publisher.get(), clear); };
    CHECK(stats(0).value("mediaBytesReceived", -1) == 0);
    CHECK_FALSE(stats(0).contains("videoPicturesReceived"));

    const int events = SRT_EPOLL_IN | SRT_EPOLL_ERR;
    REQUIRE(srt_epoll_add_usock(path.poll, publisher->get_fd(), &events) == 0);
    const auto receive = [&](int expected)
    {
        SRT_EPOLL_EVENT event{};
        REQUIRE(srt_epoll_uwait(path.poll, &event, 1, 5000) == 1);
        REQUIRE((static_cast<unsigned>(event.events) & static_cast<unsigned>(SRT_EPOLL_IN)) != 0);
        REQUIRE(publisher->handler() == expected);
    };

    // Read the fixture's first message after a complete bitrate interval.
    std::this_thread::sleep_for(std::chrono::milliseconds(1050));
    receive(TS_UDP_LEN);
    const auto live = stats(1);
    REQUIRE(live.at("pktRecvTotal") == 1);
    REQUIRE(live.at("bitrate") > 0);
    CHECK(live.at("mbpsRecvRate") > 0);
    CHECK(live.value("mediaBytesReceived", 0) == TS_UDP_LEN);

    // Collect one live worker snapshot, then leave that cache untouched.
    // The POST path must still expire its rate when the publisher goes quiet.
    publisher->set_idle_streams_timeout(10); // The ACL fixture otherwise reaps on the first worker pass.
    CSLSGroup worker;
    REQUIRE(worker.init_epoll() == 0);
    worker.set_role_list(&path.roles);
    worker.set_stat_post_interval(0);
    REQUIRE(path.roles.push(publisher) == 0);
    std::vector<stat_info_t> posted;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (posted.empty() && std::chrono::steady_clock::now() < deadline)
    {
        worker.handler();
        worker.get_stat_info(posted);
    }
    REQUIRE(posted.size() == 1);
    REQUIRE(posted.front().kbitrate > 0);

    std::this_thread::sleep_for(std::chrono::milliseconds(1050));
    REQUIRE(srt_getsockstate(path.client) == SRTS_CONNECTED);
    posted.clear();
    worker.get_stat_info(posted);
    REQUIRE(posted.size() == 1);
    CHECK(posted.front().kbitrate == 0);
    const auto silent = stats(0);
    CHECK(silent.at("pktRecvTotal") == 1);
    CHECK(silent.at("mbpsRecvRate") == 0);
    CHECK(silent.at("bitrate") == 0);
    CHECK(silent.value("mediaBytesReceived", 0) == TS_UDP_LEN);

    char payload[TS_PACK_LEN * 6]{};
    REQUIRE(srt_sendmsg(path.client, payload, sizeof(payload), -1, 1) == sizeof(payload));
    receive(sizeof(payload));
    const auto resumed = stats(0);
    CHECK(resumed.at("pktRecvTotal") == 2);
    CHECK(resumed.at("bitrate") > 0);
    CHECK(resumed.value("mediaBytesReceived", 0) == TS_UDP_LEN + sizeof(payload));
    const unsigned char video[3][TS_PACK_LEN] = {
        {0x47, 0x40, 0, 0x10, 0, 0, 0xb0, 13, 0, 1, 0xc1, 0, 0, 0, 1, 0xf0, 0},
        {0x47, 0x50, 0, 0x10, 0, 2, 0xb0, 18, 0, 1, 0xc1, 0, 0, 0xe1, 0, 0xf0, 0, 0x1b, 0xe1, 0, 0xf0, 0},
        {0x47, 0x41, 0, 0x10, 0, 0, 1, 0xe0, 0, 0, 0x80, 0, 0, 0, 0, 1, 0x65, 0x88}};
    REQUIRE(srt_sendmsg(path.client, reinterpret_cast<const char *>(video), sizeof(video), -1, 1) == sizeof(video));
    receive(sizeof(video));
    CHECK(stats(1).at("videoPicturesReceived") == 1);
    CHECK(stats(0).at("videoPicturesReceived") == 1);
    CHECK(stats(0).at("pktRecvTotal") == 3);
    posted.clear();
    worker.get_stat_info(posted);
    REQUIRE(posted.size() == 1);
    CHECK(posted.front().kbitrate > 0);
    publisher->uninit();
    worker.uninit_epoll();
}

TEST_CASE("same-key publisher reconnect changes connectionId even before either sender delivers media")
{
    PublisherPath path;
    path.open(" allow publish all;", true);
    path.publish(AF_INET, true);
    CSLSManager manager;
    auto first = path.roles.pop();
    REQUIRE(first != nullptr);
    const auto id = manager.create_json_stats_for_publisher(first.get(), 0).at("connectionId").get<uint64_t>();
    REQUIRE(id > 0);
    CHECK(manager.create_json_stats_for_publisher(first.get(), 1).at("connectionId") == id);
    first->uninit();
    REQUIRE(srt_close(path.client) == 0);
    path.client = SRT_INVALID_SOCK;

    const int events = SRT_EPOLL_IN | SRT_EPOLL_ERR;
    REQUIRE(srt_epoll_add_usock(path.poll, path.listener->get_fd(), &events) == 0);
    path.publish(AF_INET, true);
    auto second = path.roles.pop();
    REQUIRE(second != nullptr);
    const auto fresh = manager.create_json_stats_for_publisher(second.get(), 0);
    CHECK(fresh.at("connectionId") != id);
    CHECK(fresh.at("mediaBytesReceived") == 0);
    CHECK_FALSE(fresh.contains("videoPicturesReceived"));
}

TEST_CASE("stats POST lists only the replacement publisher after a reconnect within one refresh interval")
{
    PublisherPath path;
    path.open(" allow publish all;", true);
    CSLSGroup worker;
    REQUIRE(worker.init_epoll() == 0);
    worker.set_role_list(&path.roles);
    worker.set_stat_post_interval(60);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    const auto adopt = [&]
    {
        path.publish(AF_INET, true);
        auto publisher = path.roles.pop();
        REQUIRE(publisher != nullptr);
        publisher->set_idle_streams_timeout(10);
        REQUIRE(path.roles.push(publisher) == 0);
        while (path.roles.size() && std::chrono::steady_clock::now() < deadline)
            worker.handler();
        REQUIRE(path.roles.size() == 0);
        return publisher;
    };
    const auto posted = [&]
    {
        std::vector<stat_info_t> rows;
        worker.get_stat_info(rows);
        return rows;
    };

    auto first = adopt();
    REQUIRE(posted().size() == 1);
    first->mark_invalid();
    CHECK(posted().empty());
    while (!path.publishers.get_publishers().empty() && std::chrono::steady_clock::now() < deadline)
        worker.handler();
    REQUIRE(path.publishers.get_publishers().empty());
    CHECK(posted().empty()); // A pending close callback can still own the uninitialized role.
    first.reset();
    REQUIRE(srt_close(path.client) == 0);
    path.client = SRT_INVALID_SOCK;

    const int events = SRT_EPOLL_IN | SRT_EPOLL_ERR;
    REQUIRE(srt_epoll_add_usock(path.poll, path.listener->get_fd(), &events) == 0);
    auto second = adopt();
    REQUIRE(std::chrono::steady_clock::now() < deadline);
    const auto rows = posted();
    REQUIRE(rows.size() == 1);
    CHECK(rows.front().remote_port == second->get_stat_info().remote_port);
    second->uninit();
    worker.uninit_epoll();
}

TEST_CASE("publisher ACL runtime covers native IPv6 wildcard and mapped IPv4 paths")
{
    char v6[INET6_ADDRSTRLEN]{};
    char v4[INET_ADDRSTRLEN]{};
    in_addr loopback{};
    loopback.s_addr = htonl(INADDR_LOOPBACK);
    REQUIRE(inet_ntop(AF_INET6, &in6addr_loopback, v6, sizeof(v6)) != nullptr);
    REQUIRE(inet_ntop(AF_INET, &loopback, v4, sizeof(v4)) != nullptr);
    const std::string allow6 = std::string(" allow publish ") + v6 + ";\n";
    const std::string deny6 = std::string(" deny publish ") + v6 + ";\n";
    const std::string allow4 = std::string(" allow publish ") + v4 + ";\n";
    const std::string deny4 = std::string(" deny publish ") + v4 + ";\n";
    PublisherPath path;
    SUBCASE("native IPv6 exact allow precedes wildcard deny")
    {
        path.open(allow6 + " deny publish all;");
        path.publish(AF_INET6, true);
    }
    SUBCASE("native IPv6 exact deny precedes wildcard allow")
    {
        path.open(deny6 + " allow publish all;");
        path.publish(AF_INET6, false);
    }
    SUBCASE("wildcard allows native IPv6")
    {
        path.open(" allow publish all;");
        path.publish(AF_INET6, true);
    }
    SUBCASE("wildcard denies native IPv6")
    {
        path.open(" deny publish all;");
        path.publish(AF_INET6, false);
    }
    SUBCASE("mapped IPv4 uses the IPv4 deny")
    {
        path.open(deny4 + " allow publish all;");
        path.publish(AF_INET, false);
    }
    SUBCASE("mapped IPv4 uses the IPv4 allow")
    {
        path.open(allow4 + " deny publish all;");
        path.publish(AF_INET, true);
    }
    SUBCASE("native IPv6 does not match an IPv4 deny")
    {
        path.open(deny4 + " allow publish all;");
        path.publish(AF_INET6, true);
    }
    SUBCASE("mapped IPv4 does not match an IPv6 deny")
    {
        path.open(deny6 + " allow publish all;");
        path.publish(AF_INET, true);
    }
    SUBCASE("bonded native IPv6 publisher passes its exact allow")
    {
        path.open(allow6 + " deny publish all;", true);
        path.publish(AF_INET6, true);
    }
    SUBCASE("bonded native IPv6 publisher cannot use the IPv4 allow")
    {
        path.open(allow4 + " deny publish all;", true);
        path.publish(AF_INET6, false);
    }
    SUBCASE("bonded mapped IPv4 publisher passes its exact allow")
    {
        path.open(allow4 + " deny publish all;", true);
        path.publish(AF_INET, true);
    }
    SUBCASE("bonded mapped IPv4 publisher cannot use the IPv6 allow")
    {
        path.open(allow6 + " deny publish all;", true);
        path.publish(AF_INET, false);
    }
}
