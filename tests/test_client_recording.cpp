#include "doctest.h"

#include <arpa/inet.h>
#include <chrono>
#include <fstream>
#include <iterator>
#include <string>
#include <unistd.h>

#include "SLSClient.hpp"
#include "SLSLog.hpp"

namespace
{
// srt_client in play mode, connected to a server that sends to it.
struct ClientRecording
{
    SRTSOCKET listener = SRT_INVALID_SOCK;
    SRTSOCKET server = SRT_INVALID_SOCK;
    int poll = -1;
    CSLSClient client;

    ~ClientRecording()
    {
        client.close();
        if (server != SRT_INVALID_SOCK)
            srt_close(server);
        if (listener != SRT_INVALID_SOCK)
            srt_close(listener);
        if (poll >= 0)
            srt_epoll_release(poll);
        srt_cleanup();
    }

    void play(const char *file)
    {
        REQUIRE(initialize_logger() == SLS_OK);
        REQUIRE(srt_startup() == 0);
        listener = srt_create_socket();
        REQUIRE(listener != SRT_INVALID_SOCK);
        const int payload_size = SRT_LIVE_MAX_PLSIZE;
        REQUIRE(srt_setsockflag(listener, SRTO_PAYLOADSIZE, &payload_size, sizeof(payload_size)) == 0);
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        auto *bound = reinterpret_cast<sockaddr *>(&address);
        int length = sizeof(address);
        REQUIRE(srt_bind(listener, bound, length) == 0);
        REQUIRE(srt_getsockname(listener, bound, &length) == 0);
        REQUIRE(srt_listen(listener, 1) == 0);
        poll = srt_epoll_create();
        REQUIRE(poll >= 0);
        const int events = SRT_EPOLL_IN | SRT_EPOLL_ERR;
        REQUIRE(srt_epoll_add_usock(poll, listener, &events) == 0);

        const auto port = std::to_string(ntohs(address.sin_port));
        const std::string url = "srt://127.0.0.1:" + port + "?streamid=play/live/fixture";
        REQUIRE(client.play(url.c_str(), file) == SLS_OK);
        SRT_EPOLL_EVENT event{};
        REQUIRE(srt_epoll_uwait(poll, &event, 1, 5000) == 1);
        server = srt_accept(listener, nullptr, nullptr);
        REQUIRE(server != SRT_INVALID_SOCK);
    }

    // Sends one message and returns the client's result for it.
    int pass(const std::string &message)
    {
        const int size = static_cast<int>(message.size());
        REQUIRE(srt_sendmsg(server, message.data(), size, -1, 1) == size);
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        int result = SLS_OK;
        while (result == SLS_OK && std::chrono::steady_clock::now() < deadline)
            result = client.handler(); // Waits for the message on the client's own epoll.
        return result;
    }
};
} // namespace

TEST_CASE("a client recording holds exactly the bytes of every message")
{
    char path[] = "client-recording-XXXXXX";
    const int file = mkstemp(path);
    REQUIRE(file >= 0);
    ::close(file);

    ClientRecording recording;
    recording.play(path);
    std::string sent;
    char fill = 'a';
    // One to seven TS packets, then the largest message SRT allows.
    for (const int size : {188, 376, 564, 752, 940, 1128, 1316, 1456})
    {
        CAPTURE(size);
        const std::string message(size, fill++);
        CHECK(recording.pass(message) == size);
        sent += message;
    }

    std::ifstream input(path, std::ios::binary);
    const std::string recorded((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
    unlink(path);
    CHECK(recorded.size() == sent.size());
    CHECK((recorded == sent));
}

TEST_CASE("a client recording that cannot be written ends with an error")
{
    ClientRecording recording;
    recording.play("/dev/full");
    CHECK(recording.pass(std::string(1316, 'x')) == SLS_ERROR);
}
