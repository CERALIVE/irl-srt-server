#include "doctest.h"

#include <arpa/inet.h>
#include <chrono>
#include <functional>
#include <future>
#include <thread>
#include <utility>

#include "SLSGroup.hpp"
#include "publisher_path.hpp"

// One worker serves many streams, so no SRT call it makes may wait for a peer.

namespace
{
using Clock = std::chrono::steady_clock;

// Whether `step` comes back by itself. If it does not, closing `fd` ends its
// wait, so a failure is reported instead of hanging the test.
bool returns(const std::function<void()> &step, SRTSOCKET fd)
{
    std::future<void> done = std::async(std::launch::async, step);
    if (done.wait_for(std::chrono::seconds(5)) == std::future_status::ready)
        return true;
    srt_close(fd);
    done.wait();
    return false;
}
} // namespace

TEST_CASE("a caller that leaves before it is accepted does not stop the worker")
{
    PublisherPath path;
    SUBCASE("on the player port")
    {
        path.open(" allow publish all;", false, "", false);
    }
    SUBCASE("on the publisher port")
    {
        path.open(" allow publish all;");
    }
    const SRTSOCKET listener = path.listener->get_fd();
    CSLSGroup worker;
    REQUIRE(worker.init_epoll() == 0);
    worker.set_role_list(&path.roles);
    REQUIRE(path.roles.push(path.listener) == 0);
    const auto deadline = Clock::now() + std::chrono::seconds(10);
    while (path.roles.size() > 0 && Clock::now() < deadline)
        worker.handler();
    REQUIRE(path.roles.size() == 0);

    // The worker is busy elsewhere while the caller comes and goes.
    path.client = path.connect(AF_INET);
    SRT_EPOLL_EVENT event{};
    REQUIRE(srt_epoll_uwait(path.poll, &event, 1, 5000) == 1);
    REQUIRE(event.fd == listener);
    const SRTSOCKET caller = std::exchange(path.client, SRT_INVALID_SOCK);
    REQUIRE(srt_close(caller) == 0);
    // The cleanup pass that frees the caller's socket has also taken the caller
    // out of the listener's queue, but the listener still counts as ready.
    while (srt_getsockstate(caller) != SRTS_NONEXIST && Clock::now() < deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    REQUIRE(srt_getsockstate(caller) == SRTS_NONEXIST);

    int handled = -1;
    CHECK(returns([&] { handled = worker.handler(); }, listener));
    CHECK(handled == 0);
    CHECK(srt_epoll_uwait(path.poll, &event, 1, 0) == 0); // not ready any more, so the worker does not spin
    CHECK_FALSE(path.listener->is_invalid());

    path.listener->uninit();
    worker.uninit_epoll();
}

TEST_CASE("a publisher with nothing to read does not stop the worker")
{
    PublisherPath path;
    path.open(" allow publish all;");
    path.publish(AF_INET, true);
    const std::shared_ptr<CSLSRole> publisher = path.roles.pop();
    REQUIRE(publisher != nullptr);
    const int events = SRT_EPOLL_IN | SRT_EPOLL_ERR;
    REQUIRE(srt_epoll_add_usock(path.poll, publisher->get_fd(), &events) == 0);
    SRT_EPOLL_EVENT event{};
    REQUIRE(srt_epoll_uwait(path.poll, &event, 1, 5000) == 1);
    REQUIRE(publisher->handler() == TS_UDP_LEN);

    int read = SLS_ERROR;
    CHECK(returns([&] { read = publisher->handler(); }, publisher->get_fd()));
    CHECK(read == SLS_OK);
    CHECK(srt_getsockstate(path.client) == SRTS_CONNECTED);
    publisher->uninit();
}
