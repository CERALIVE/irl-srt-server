#include "doctest.h"

#include <algorithm>
#include <arpa/inet.h>
#include <sstream>
#include "spdlog/sinks/ostream_sink.h"
#include "SLSLog.hpp"
#include "sls_sid.hpp"

TEST_CASE("malformed handshakes leave the entire publisher authorization log burst available")
{
    REQUIRE(srt_startup() == 0);
    const auto socket = srt_create_socket();
    REQUIRE(socket != SRT_INVALID_SOCK);
    std::ostringstream output;
    auto previous = spdlog::default_logger();
    auto logger = std::make_shared<spdlog::logger>("mixed", std::make_shared<spdlog::sinks::ostream_sink_mt>(output));
    logger->set_pattern("%v");
    spdlog::set_default_logger(logger);

    sls_malformed_id_tick(0);
    sockaddr_in peer{};
    peer.sin_family = AF_INET;
    // One listener warning and two pinned libsrt warnings per rejected ID.
    for (int i = 0; i < 20; ++i)
    {
        peer.sin_addr.s_addr = htonl(i == 19 ? 0xc0000201 : 0xc0000202);
        peer.sin_port = htons(5000 + i);
        CHECK(sls_publisher_listen_callback(nullptr, socket, 5, reinterpret_cast<sockaddr *>(&peer), "missing") == -1);
        sls_libsrt_log_handler(nullptr, 4, nullptr, 0, nullptr,
                               "@42:newConnection: connection rejected due to: INTERNAL REJECTION - ERROR:PREDEFINED:400");
        sls_libsrt_log_handler(nullptr, 4, nullptr, 0, nullptr,
                               "processConnectRequest: rsp(REJECT): 2400 - Application-defined rejection reason");
    }
    const auto malformed = output.str();
    output.str("");
    CHECK(std::count(malformed.begin(), malformed.end(), '\n') == 15);
    CHECK(malformed.find("192.0.2.2:5004") != std::string::npos);
    CHECK(malformed.find("missing") == std::string::npos);
    CHECK(sls_get_log_health().suppressed_refusals == 45);
    sls_malformed_id_tick(9999);
    CHECK(output.str().empty());
    sls_malformed_id_tick(10000);
    CHECK(output.str() == "[listener] Malformed stream ID summary | refused=20 peers=192.0.2.1=1,192.0.2.2=19 "
                          "top_ip=192.0.2.2\n");
    output.str("");

    // A continuing flood gets no fresh burst. The final partial interval
    // needs no more callbacks, even after the bounded peer table fills.
    for (int i = 1; i <= 10; ++i)
        CHECK_FALSE(sls_malformed_id_log_allowed(("192.0.2." + std::to_string(i)).c_str()));
    sls_malformed_id_tick(20000);
    CHECK(output.str() == "[listener] Malformed stream ID summary | refused=10 peers=192.0.2.1=1,192.0.2.2=1,"
                          "192.0.2.3=1,192.0.2.4=1,192.0.2.5=1,192.0.2.6=1,192.0.2.7=1,192.0.2.8=1 "
                          "overflow_refusals=2 last_ip=192.0.2.10\n");
    output.str("");
    // Repeated unlisted refusals are not distinct IPs. Listed peers keep counting.
    for (int i = 1; i <= 9; ++i)
        CHECK_FALSE(sls_malformed_id_log_allowed(("::" + std::to_string(i)).c_str()));
    CHECK_FALSE(sls_malformed_id_log_allowed("::9"));
    CHECK_FALSE(sls_malformed_id_log_allowed("::1"));
    sls_malformed_id_tick(30000);
    sls_malformed_id_tick(40000);
    CHECK(output.str() == "[listener] Malformed stream ID summary | refused=11 peers=::1=2,::2=1,::3=1,::4=1,::5=1,"
                          "::6=1,::7=1,::8=1 overflow_refusals=2 last_ip=::1\n");
    CHECK(sls_malformed_id_log_allowed("::1"));
    output.str("");
    for (int i = 0; i < 50; ++i)
        SLS_REFUSAL_LOG(SLSSecurityEvent::AUTH_REFUSAL, error, "publisher http refused, status={}", 403);
    spdlog::set_default_logger(previous);
    srt_close(socket);
    srt_cleanup();

    CHECK(malformed.find("Malformed stream ID") != std::string::npos);
    CHECK(malformed.find("PREDEFINED:400") != std::string::npos);
    CHECK(malformed.find("rsp(REJECT): 2400") != std::string::npos);
    const auto verdicts = output.str();
    CHECK(verdicts.find("status=403") != std::string::npos);
    CHECK(std::count(verdicts.begin(), verdicts.end(), '\n') == 50);
}
