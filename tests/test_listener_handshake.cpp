#include "doctest.h"

#include <atomic>
#include <cstdio>
#include <srt/access_control.h>

#include "httplib.h"
#include "publisher_path.hpp"

namespace
{
// No accept loop: a post-accept close cannot masquerade as a handshake rejection.
void expect_rejection(PublisherPath &path, const std::string &sid, int reason)
{
    path.client = srt_create_socket();
    REQUIRE(path.client != SRT_INVALID_SOCK);
    const int timeout = 1000;
    REQUIRE(srt_setsockflag(path.client, SRTO_CONNTIMEO, &timeout, sizeof(timeout)) == 0);
    if (!sid.empty())
        REQUIRE(srt_setsockflag(path.client, SRTO_STREAMID, sid.data(), sid.size()) == 0);
    sockaddr_in target{};
    target.sin_family = AF_INET;
    target.sin_port = htons(path.port);
    target.sin_addr.s_addr = htonl(INADDR_LOOPBACK);

    REQUIRE(srt_connect(path.client, reinterpret_cast<sockaddr *>(&target), sizeof(target)) == SRT_ERROR);
    CHECK(srt_getlasterror(nullptr) == SRT_ECONNREJ);
    CHECK(srt_getrejectreason(path.client) == reason);
}

// Refuse the first publisher, then let the next on_connect through.
struct Admission
{
    std::atomic<int> connects{0};
    httplib::Server hook;
    std::thread thread;
    PublisherPath path;
    CSLSManager manager;
    int bonded = 0;

    Admission(int first_status, bool legacy_player)
    {
        hook.Post("/hook", [this, first_status](const httplib::Request &req, httplib::Response &res)
        {
            if (req.get_param_value("on_event") == "on_connect" && ++connects == 1)
            {
                res.status = first_status;
                res.set_content(first_status == 401 ? R"({"allow":false,"reason":"invalid_key"})"
                                                    : R"({"allow":false,"reason":"admission_unavailable"})",
                                "application/json");
                return;
            }
            res.set_content("OK", "text/plain");
        });
        const int port = hook.bind_to_any_port("127.0.0.1");
        REQUIRE(port > 0);
        path.configure(" allow publish all;", false,
                       " auth_reject_cache_ttl 3600;\n idle_streams_timeout 30;\n on_event_url http://127.0.0.1:" +
                           std::to_string(port) + "/hook;\n",
                       0, true);
        auto *root = reinterpret_cast<sls_conf_srt_t *>(sls_conf_get_root_conf());
        REQUIRE(root != nullptr);
        auto *first = reinterpret_cast<sls_conf_server_t *>(root->child);
        REQUIRE(first != nullptr);
        if (legacy_player)
        {
            // The very same triple is a publisher in A and a player in B.
            auto *second = reinterpret_cast<sls_conf_server_t *>(first->sibling);
            REQUIRE(second != nullptr);
            second->listen_publisher[0] = '\0';
            second->listen = path.twin_port;
            std::snprintf(second->domain_player, sizeof(second->domain_player), "publish");
            std::snprintf(second->domain_publisher, sizeof(second->domain_publisher), "other");
        }
        do
            bonded = PublisherPath::free_port();
        while (bonded == path.port || bonded == path.twin_port);
        std::snprintf(first->listen_publisher_srtla, sizeof(first->listen_publisher_srtla), "%d", bonded);
        REQUIRE(manager.start() == SLS_OK);
        REQUIRE(manager.is_single_thread());
        thread = std::thread([this] { hook.listen_after_bind(); });
        // As in the goodbye fixture, adopt listeners before callers arrive.
        for (int pass = 0; pass < 10; ++pass)
            manager.single_thread_handler();
    }

    ~Admission()
    {
        manager.stop();
        hook.stop();
        thread.join();
    }

    template <typename Predicate>
    bool until(Predicate done)
    {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (!done() && std::chrono::steady_clock::now() < deadline)
            manager.single_thread_handler();
        return done();
    }

    bool live()
    {
        return !manager.generate_json_for_publisher("publish/live/fixture", 0).at("publishers").empty();
    }
};
} // namespace

TEST_CASE("publisher denials do not prevent a fresh handshake or authorization")
{
    int status = 401;
    bool legacy_player = false;
    bool bonded = false;
    bool other_server = false;
    SUBCASE("a 401 permits the same ID on the same port") {}
    SUBCASE("a 401 on direct SRT permits a structured retry on the bonded port") { bonded = true; }
    SUBCASE("a 401 on direct SRT permits the other server to authorize the same ID") { other_server = true; }
    SUBCASE("a legacy player in the other block uses the denied publisher ID") { legacy_player = true; }
    SUBCASE("temporary admission outage allows immediate recovery on the same port") { status = 403; }

    Admission server(status, legacy_player);
    auto &path = server.path;
    path.client = path.connect(AF_INET, 200);
    REQUIRE(server.until([&] { return srt_getsockstate(path.client) != SRTS_CONNECTED; }));
    REQUIRE(server.connects.load() == 1);
    REQUIRE_FALSE(server.live());
    REQUIRE(srt_close(path.client) == 0);
    path.client = SRT_INVALID_SOCK;

    // Deferred denials close the socket one listener tick before retirement.
    // Unlike stats, /disconnect also sees waiting publishers: require a miss.
    server.manager.single_thread_handler();
    REQUIRE(server.manager.disconnect_stream("publish/live/fixture").at("status") == "error");
    if (bonded)
        path.client = path.connect(AF_INET, 200, "#!::r=fixture,h=publish,sls_app=live", server.bonded);
    else
        path.client = path.connect(AF_INET, 200, "publish/live/fixture",
                                   other_server || legacy_player ? path.twin_port : path.port);
    if (legacy_player)
    {
        // No publisher in B: only the handshake is under test here.
        CHECK(srt_getsockstate(path.client) == SRTS_CONNECTED);
        return;
    }
    REQUIRE(server.until([&] { return server.live(); }));
    CHECK(server.connects.load() == 2);
    CHECK(srt_getsockstate(path.client) == SRTS_CONNECTED);
    // Registration can precede worker adoption. Retire the publisher while
    // its maps still exist, rather than leaving it on the handoff list.
    REQUIRE(server.manager.disconnect_stream("publish/live/fixture").at("status") == "ok");
    REQUIRE(server.until([&] { return !server.live() && srt_getsockstate(path.client) != SRTS_CONNECTED; }));
}

TEST_CASE("publisher and player callers receive bad request for a missing stream name")
{
    PublisherPath path;
    SUBCASE("publisher")
    {
        path.open(" allow publish all;");
    }
    SUBCASE("player")
    {
        path.open(" allow play all;", false, "", false);
    }
    const int admission = static_cast<int>(SLSSecurityEvent::ADMISSION_REFUSAL);
    const auto before = sls_get_log_health();
    expect_rejection(path, "example.com/live", SRT_REJX_BAD_REQUEST);
    CHECK(sls_get_log_health().security_events[admission] == before.security_events[admission] + 1);
}

TEST_CASE("publisher listeners refuse a missing ID even with default_sid configured")
{
    PublisherPath path;
    const std::string defaults = " default_sid publish/live/fixture;\n";
    SUBCASE("direct SRT")
    {
        path.open(" allow publish all;", false, defaults);
    }
    SUBCASE("SRTLA")
    {
        path.open(" allow publish all;", true, defaults);
    }
    SUBCASE("legacy")
    {
        path.open(" allow publish all;", false, defaults, true, true);
    }
    const int admission = static_cast<int>(SLSSecurityEvent::ADMISSION_REFUSAL);
    const auto before = sls_get_log_health();
    expect_rejection(path, "", SRT_REJX_BAD_REQUEST);
    CHECK(sls_get_log_health().security_events[admission] == before.security_events[admission] + 1);
}

TEST_CASE("valid stream IDs still complete the listener handshake")
{
    PublisherPath path;
    SUBCASE("direct publisher with a legacy token")
    {
        path.open(" allow publish all;");
        path.client = path.connect(AF_INET, 0, "publish/live/feed?token=abc");
    }
    SUBCASE("bonded publisher with a relay key")
    {
        path.open(" allow publish all;", true);
        path.client = path.connect(AF_INET, 0, "publish/r/relay1?k=cl_live_fixture");
    }
    SUBCASE("player port with a reader key")
    {
        path.open(" allow play all;", false, "", false);
        path.client = path.connect(AF_INET, 0, "play/live/hob_fixture");
    }
    SUBCASE("legacy port with a structured player ID")
    {
        path.open(" allow play all;", false, "", true, true);
        path.client = path.connect(AF_INET, 0, "#!::h=play,sls_app=live,r=fixture,m=request");
    }
    SUBCASE("legacy port with a bare player ID")
    {
        path.open(" allow play all;", false, "", true, true);
        path.client = path.connect(AF_INET, 0, "play/live/fixture");
    }
    CHECK(srt_getsockstate(path.client) == SRTS_CONNECTED);
}
