#pragma once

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

// A real listener, for publishers unless told otherwise, on an ephemeral
// loopback port, with the maps a manager would give it.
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
    int port = 0;
    int twin_port = 0;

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

    static int free_port()
    {
        int reservation = ::socket(AF_INET6, SOCK_DGRAM, 0);
        REQUIRE(reservation >= 0);
        sockaddr_in6 address{};
        address.sin6_family = AF_INET6;
        address.sin6_addr = in6addr_any;
        REQUIRE(::bind(reservation, reinterpret_cast<sockaddr *>(&address), sizeof(address)) == 0);
        socklen_t size = sizeof(address);
        REQUIRE(::getsockname(reservation, reinterpret_cast<sockaddr *>(&address), &size) == 0);
        ::close(reservation);
        return ntohs(address.sin6_port);
    }

    // Loads a configuration with one publisher listener on a free port, or two
    // server blocks that differ only in their port.
    void configure(const std::string &rules, bool bonded, const std::string &directives, int worker_threads,
                   bool twin = false)
    {
        REQUIRE(initialize_logger() == SLS_OK);
        REQUIRE(srt_startup() == 0);
        REQUIRE(sls_conf_srt_t::runtime_conf.destroy_fn != nullptr);
        REQUIRE(sls_conf_server_t::runtime_conf.destroy_fn != nullptr);
        REQUIRE(sls_conf_app_t::runtime_conf.destroy_fn != nullptr);
        const auto server = [&](int listen)
        {
            return std::string(" server {\n") + (bonded ? " listen_publisher_srtla " : " listen_publisher ") +
                   std::to_string(listen) +
                   ";\n"
                   " backlog 16;\n domain_player play;\n domain_publisher publish;\n" +
                   directives + " app {\n app_player live;\n app_publisher live;\n" + rules + "\n }\n }\n";
        };
        port = free_port();
        std::string conf =
            "srt {\n worker_threads " + std::to_string(worker_threads) + ";\n worker_connections 16;\n" + server(port);
        if (twin)
        {
            do
                twin_port = free_port();
            while (twin_port == port);
            conf += server(twin_port);
        }
        conf += "}\n";
        char path[] = "dualstack-publisher-XXXXXX";
        const int fd = mkstemp(path);
        REQUIRE(fd >= 0);
        config_path = path;
        const auto written = ::write(fd, conf.data(), conf.size());
        ::close(fd);
        REQUIRE(written == static_cast<ssize_t>(conf.size()));
        REQUIRE(sls_conf_open(config_path.c_str()) == SLS_OK);
        configured = true;
    }

    void open(const std::string &rules, bool bonded = false, const std::string &directives = "", bool publisher = true,
              bool legacy = false)
    {
        configure(rules, bonded, directives, 1);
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
        pending->set_listener_type(publisher);
        if (legacy)
            pending->set_legacy_mode(true);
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

    // `to`: a port other than the first listener's.
    SRTSOCKET connect(int family, int latency_ms = 0, const std::string &stream = "publish/live/fixture", int to = 0,
                      int payload_size = 0)
    {
        const uint16_t network_port = htons(static_cast<uint16_t>(to > 0 ? to : port));
        const SRTSOCKET caller = srt_create_socket();
        REQUIRE(caller != SRT_INVALID_SOCK);
        const int timeout = 1000;
        const bool sender = true;
        REQUIRE(srt_setsockflag(caller, SRTO_CONNTIMEO, &timeout, sizeof(timeout)) == 0);
        REQUIRE(srt_setsockflag(caller, SRTO_SENDER, &sender, sizeof(sender)) == 0);
        if (payload_size > 0)
            REQUIRE(srt_setsockflag(caller, SRTO_PAYLOADSIZE, &payload_size, sizeof(payload_size)) == 0);
        if (latency_ms > 0)
            REQUIRE(srt_setsockflag(caller, SRTO_LATENCY, &latency_ms, sizeof(latency_ms)) == 0);
        REQUIRE(srt_setsockflag(caller, SRTO_STREAMID, stream.data(), stream.size()) == 0);
        int length = 0;
        sockaddr_storage target{};
        if (family == AF_INET6)
        {
            auto *v6 = reinterpret_cast<sockaddr_in6 *>(&target);
            v6->sin6_family = AF_INET6;
            v6->sin6_addr = in6addr_loopback;
            v6->sin6_port = network_port;
            length = sizeof(*v6);
        }
        else
        {
            auto *v4 = reinterpret_cast<sockaddr_in *>(&target);
            v4->sin_family = AF_INET;
            v4->sin_addr.s_addr = htonl(INADDR_LOOPBACK);
            v4->sin_port = network_port;
            length = sizeof(*v4);
        }
        // The SRT handshake succeeds before application ACL handling. A
        // transport rejection must never stand in for an ACL-denial result.
        REQUIRE(srt_connect(caller, reinterpret_cast<sockaddr *>(&target), length) == 0);
        return caller;
    }

    void publish(int family, bool accepted)
    {
        client = connect(family);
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
