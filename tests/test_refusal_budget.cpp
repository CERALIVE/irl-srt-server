#include "doctest.h"

#include <algorithm>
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

    // One listener warning and two pinned libsrt warnings per rejected ID.
    for (int i = 0; i < 20; ++i)
    {
        CHECK(sls_publisher_listen_callback(nullptr, socket, 5, nullptr, "missing") == -1);
        sls_libsrt_log_handler(nullptr, 4, nullptr, 0, nullptr,
                               "@42:newConnection: connection rejected due to: INTERNAL REJECTION - ERROR:PREDEFINED:400");
        sls_libsrt_log_handler(nullptr, 4, nullptr, 0, nullptr,
                               "processConnectRequest: rsp(REJECT): 2400 - Application-defined rejection reason");
    }
    const auto malformed = output.str();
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
