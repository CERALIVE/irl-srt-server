#include "publisher_path.hpp"

// Fail only hook installation. Binding, listening and accepting use real SRT.
extern "C" int __wrap_srt_listen_callback(SRTSOCKET, srt_listen_callback_fn *, void *)
{
    return SRT_ERROR;
}

TEST_CASE("a failed handshake hook leaves stream ID validation to the worker")
{
    PublisherPath path;
    path.configure(" allow publish all;", false, "", 0);
    CSLSManager previous;
    SUBCASE("startup") {}
    SUBCASE("replacement after reload")
    {
        REQUIRE(previous.start() == SLS_OK);
        std::shared_ptr<sls_conf_base_t> candidate;
        REQUIRE(sls_conf_read(path.config_path.c_str(), candidate) == SLS_OK);
        REQUIRE(previous.reload() == SLS_OK);
        sls_conf_publish(std::move(candidate));
    }

    CSLSManager manager;
    REQUIRE(manager.start() == SLS_OK);
    REQUIRE(manager.is_single_thread());
    manager.single_thread_handler();
    path.client = path.connect(AF_INET, 0, "publish/live");
    REQUIRE(srt_getsockstate(path.client) == SRTS_CONNECTED);
    // A successful connect can precede receive-queue adoption. Wait for an
    // ACK so the caller can observe the worker's immediate shutdown packet.
    char payload[TS_UDP_LEN]{};
    REQUIRE(srt_sendmsg(path.client, payload, sizeof(payload), -1, 1) == sizeof(payload));
    SRT_TRACEBSTATS stats{};
    const auto ready = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (srt_bstats(path.client, &stats, 0) == 0 && stats.pktRecvACKTotal == 0 &&
           std::chrono::steady_clock::now() < ready)
        std::this_thread::yield();
    REQUIRE(stats.pktRecvACKTotal > 0);

    const auto admission = static_cast<int>(SLSSecurityEvent::ADMISSION_REFUSAL);
    const auto before = sls_get_log_health();
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (srt_getsockstate(path.client) == SRTS_CONNECTED && std::chrono::steady_clock::now() < deadline)
        manager.single_thread_handler();
    CHECK(srt_getsockstate(path.client) != SRTS_CONNECTED);
    CHECK(sls_get_log_health().security_events[admission] == before.security_events[admission] + 1);
    manager.stop();
    previous.stop();
}
