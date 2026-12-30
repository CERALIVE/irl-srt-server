#include "doctest.h"

#include <arpa/inet.h>
#include <chrono>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "SLSGroup.hpp"
#include "SLSManager.hpp"
#include "publisher_path.hpp"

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
    CHECK(silent.at("mbpsRecvRate") == 0);
    CHECK(silent.at("bitrate") == 0);
    CHECK(silent.value("mediaBytesReceived", 0) == TS_UDP_LEN);

    char payload[TS_PACK_LEN * 6]{};
    REQUIRE(srt_sendmsg(path.client, payload, sizeof(payload), -1, 1) == sizeof(payload));
    receive(sizeof(payload));
    const auto resumed = stats(0);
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
