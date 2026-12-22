#include "doctest.h"

#include <arpa/inet.h>
#include <chrono>
#include <cstring>
#include <memory>
#include <string>
#include <thread>
#include <unistd.h>
#include <vector>

#include "SLSGroup.hpp"
#include "SLSListener.hpp"
#include "SLSLog.hpp"
#include "SLSManager.hpp"
#include "SLSMapData.hpp"
#include "SLSMapRelay.hpp"

namespace
{
struct PublisherPath
{
    CSLSMapData data;
    CSLSMapPublisher publishers;
    CSLSMapRelay pullers;
    CSLSMapRelay pushers;
    CSLSRoleList roles;
    std::shared_ptr<CSLSRole> listener;
    SRTSOCKET client = SRT_INVALID_SOCK;
    int poll = -1;
    std::string config_path;
    bool configured = false;

    ~PublisherPath()
    {
        if (listener)
            listener->uninit();
        roles.erase();
        publishers.clear();
        listener.reset();
        if (client != SRT_INVALID_SOCK)
            srt_close(client);
        if (poll >= 0)
            srt_epoll_release(poll);
        if (configured)
            sls_conf_close();
        if (!config_path.empty())
            unlink(config_path.c_str());
        srt_cleanup();
    }

    void open(const std::string &rules, bool bonded = false)
    {
        REQUIRE(initialize_logger() == SLS_OK);
        REQUIRE(srt_startup() == 0);
        REQUIRE(sls_conf_srt_t::runtime_conf.destroy_fn != nullptr);
        REQUIRE(sls_conf_server_t::runtime_conf.destroy_fn != nullptr);
        REQUIRE(sls_conf_app_t::runtime_conf.destroy_fn != nullptr);
        int reservation = ::socket(AF_INET6, SOCK_DGRAM, 0);
        REQUIRE(reservation >= 0);
        sockaddr_in6 address{};
        address.sin6_family = AF_INET6;
        address.sin6_addr = in6addr_any;
        REQUIRE(::bind(reservation, reinterpret_cast<sockaddr *>(&address), sizeof(address)) == 0);
        socklen_t size = sizeof(address);
        REQUIRE(::getsockname(reservation, reinterpret_cast<sockaddr *>(&address), &size) == 0);
        const int port = ntohs(address.sin6_port);
        ::close(reservation);

        const std::string directive = bonded ? " listen_publisher_srtla " : " listen_publisher ";
        const std::string conf = "srt {\n worker_threads 1;\n server {\n" + directive + std::to_string(port) +
                                 ";\n"
                                 " backlog 16;\n domain_player play;\n domain_publisher publish;\n"
                                 " app {\n app_player live;\n app_publisher live;\n" +
                                 rules + "\n }\n }\n}\n";
        char path[] = "dualstack-publisher-XXXXXX";
        const int fd = mkstemp(path);
        REQUIRE(fd >= 0);
        config_path = path;
        const auto written = ::write(fd, conf.data(), conf.size());
        ::close(fd);
        REQUIRE(written == static_cast<ssize_t>(conf.size()));
        REQUIRE(sls_conf_open(config_path.c_str()) == SLS_OK);
        configured = true;
        auto *root = reinterpret_cast<sls_conf_srt_t *>(sls_conf_get_root_conf());
        REQUIRE(root != nullptr);
        REQUIRE(root->child != nullptr);
        auto pending = std::make_unique<CSLSListener>();
        pending->set_conf(root->child);
        pending->set_role_list(&roles);
        pending->set_map_publisher(&publishers);
        pending->set_map_puller(&pullers);
        pending->set_map_pusher(&pushers);
        pending->set_map_data("publish/live", &data);
        pending->set_listener_type(true);
        if (bonded)
            pending->set_srtla_mode(true);
        pending->set_port_override(port);
        REQUIRE(pending->init() == SLS_OK);
        REQUIRE(pending->start() == SLS_OK);
        // start() transfers the sole shared ownership to the handoff list.
        pending.release();
        listener = roles.pop();
        REQUIRE(listener != nullptr);
        bool patches = false;
        int option_size = sizeof(patches);
        REQUIRE(srt_getsockflag(listener->get_fd(), SRTO_SRTLAPATCHES, &patches, &option_size) == 0);
        REQUIRE(patches == bonded);
        poll = srt_epoll_create();
        REQUIRE(poll >= 0);
        const int events = SRT_EPOLL_IN | SRT_EPOLL_ERR;
        REQUIRE(srt_epoll_add_usock(poll, listener->get_fd(), &events) == 0);
    }

    void publish(int family, bool accepted)
    {
        client = srt_create_socket();
        REQUIRE(client != SRT_INVALID_SOCK);
        const int timeout = 1000;
        const bool sender = true;
        REQUIRE(srt_setsockflag(client, SRTO_CONNTIMEO, &timeout, sizeof(timeout)) == 0);
        REQUIRE(srt_setsockflag(client, SRTO_SENDER, &sender, sizeof(sender)) == 0);
        const std::string stream = "publish/live/fixture";
        REQUIRE(srt_setsockflag(client, SRTO_STREAMID, stream.data(), stream.size()) == 0);
        sockaddr_in6 bound{};
        int length = sizeof(bound);
        REQUIRE(srt_getsockname(listener->get_fd(), reinterpret_cast<sockaddr *>(&bound), &length) == 0);
        sockaddr_storage target{};
        if (family == AF_INET6)
        {
            auto *v6 = reinterpret_cast<sockaddr_in6 *>(&target);
            v6->sin6_family = AF_INET6;
            v6->sin6_addr = in6addr_loopback;
            v6->sin6_port = bound.sin6_port;
            length = sizeof(*v6);
        }
        else
        {
            auto *v4 = reinterpret_cast<sockaddr_in *>(&target);
            v4->sin_family = AF_INET;
            v4->sin_addr.s_addr = htonl(INADDR_LOOPBACK);
            v4->sin_port = bound.sin6_port;
            length = sizeof(*v4);
        }
        // The SRT handshake succeeds before application ACL handling. A
        // transport rejection must never stand in for an ACL-denial result.
        REQUIRE(srt_connect(client, reinterpret_cast<sockaddr *>(&target), length) == 0);
        const bool asynchronous = false;
        REQUIRE(srt_setsockflag(client, SRTO_SNDSYN, &asynchronous, sizeof(asynchronous)) == 0);
        REQUIRE(srt_setsockflag(client, SRTO_RCVSYN, &asynchronous, sizeof(asynchronous)) == 0);
        char payload[TS_UDP_LEN]{};
        REQUIRE(srt_sendmsg(client, payload, sizeof(payload), -1, 1) == sizeof(payload));
        SRT_EPOLL_EVENT event{};
        REQUIRE(srt_epoll_uwait(poll, &event, 1, 5000) == 1);
        REQUIRE(event.fd == listener->get_fd());
        REQUIRE((event.events & SRT_EPOLL_IN) != 0);
        REQUIRE(srt_epoll_remove_usock(poll, listener->get_fd()) == 0);
        REQUIRE(listener->handler() == 1);
        CHECK(roles.size() == (accepted ? 1 : 0));
        CHECK(publishers.get_publishers().size() == (accepted ? 1u : 0u));
    }
};
} // namespace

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
