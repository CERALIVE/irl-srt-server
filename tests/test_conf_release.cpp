#include "doctest.h"

#include <cstdio>
#include <cstdlib>
#include <atomic>
#include <string>
#include <thread>
#include <tuple>
#include <unistd.h>
#include <vector>

#include "conf.hpp"
#include "common.hpp"
#include "SLSListener.hpp"
#include "SLSManager.hpp"
#include "SLSPublisher.hpp"
#include "sls_sid.hpp"

TEST_CASE("streamid: listener split keeps thread-local tokens and handler edge behavior")
{
    const auto split = [](const char *sid)
    {
        char domain[URL_MAX_LEN] = {};
        char app[URL_MAX_LEN] = {};
        char stream[URL_MAX_LEN] = {};
        const int count = sls_split_listener_streamid(sid, domain, app, stream);
        return std::make_tuple(std::string(domain), std::string(app), std::string(stream), count);
    };
    CHECK(split("domain/app/stream") == std::make_tuple(std::string("domain"), std::string("app"),
                                                        std::string("stream"), 3));
    CHECK(split(" domain / app / stream ") == std::make_tuple(std::string("domain"), std::string("app"),
                                                              std::string("stream"), 3));
    CHECK(split("domain/app") == std::make_tuple(std::string("domain"), std::string("app"), std::string(), 2));
    CHECK(split("domain/app/stream/extra") ==
          std::make_tuple(std::string("domain"), std::string("app"), std::string("stream"), 3));
    CHECK(split("domain//stream") ==
          std::make_tuple(std::string("domain"), std::string("stream"), std::string(), 2));
    CHECK(split("domain/app/") == std::make_tuple(std::string("domain"), std::string("app"), std::string(), 2));
    CHECK(split("/app/stream") == std::make_tuple(std::string("app"), std::string("stream"), std::string(), 2));
    CHECK(split("") == std::make_tuple(std::string(), std::string(), std::string(), 0));
    CHECK(split(nullptr) == std::make_tuple(std::string(), std::string(), std::string(), 0));
    constexpr int kThreads = 32;
    constexpr int kIterations = 1000;
    std::atomic<int> ready{0};
    std::atomic<bool> start{false};
    std::atomic<int> failures{0};
    std::vector<std::thread> threads;
    threads.reserve(kThreads);

    for (int thread_id = 0; thread_id < kThreads; ++thread_id)
    {
        threads.emplace_back(
            [&, thread_id]
            {
                const std::string input = "domain" + std::to_string(thread_id) + "/app" +
                                          std::to_string(thread_id) + "/stream" + std::to_string(thread_id);
                const auto expected = std::make_tuple("domain" + std::to_string(thread_id),
                                                      "app" + std::to_string(thread_id),
                                                      "stream" + std::to_string(thread_id), 3);
                ready.fetch_add(1, std::memory_order_release);
                while (!start.load(std::memory_order_acquire))
                    std::this_thread::yield();
                for (int iteration = 0; iteration < kIterations; ++iteration)
                {
                    char domain[URL_MAX_LEN] = {};
                    char app[URL_MAX_LEN] = {};
                    char stream[URL_MAX_LEN] = {};
                    const int count = sls_split_listener_streamid(input.c_str(), domain, app, stream);
                    if (std::make_tuple(std::string(domain), std::string(app), std::string(stream), count) != expected)
                        failures.fetch_add(1, std::memory_order_relaxed);
                }
            });
    }

    while (ready.load(std::memory_order_acquire) != kThreads)
        std::this_thread::yield();
    start.store(true, std::memory_order_release);
    for (auto &thread : threads)
        thread.join();

    CHECK(failures.load(std::memory_order_relaxed) == 0);
}

TEST_CASE("conf: string splitting keeps each thread's tokens independent")
{
    constexpr int kThreads = 32;
    constexpr int kIterations = 1000;
    std::atomic<int> ready{0};
    std::atomic<bool> start{false};
    std::atomic<int> failures{0};
    std::vector<std::thread> threads;
    threads.reserve(kThreads);

    for (int thread_id = 0; thread_id < kThreads; ++thread_id)
    {
        threads.emplace_back(
            [&, thread_id]
            {
                const std::string expected = "domain" + std::to_string(thread_id) + " app" + std::to_string(thread_id) +
                                             " stream" + std::to_string(thread_id);
                ready.fetch_add(1, std::memory_order_release);
                while (!start.load(std::memory_order_acquire))
                    std::this_thread::yield();

                for (int iteration = 0; iteration < kIterations; ++iteration)
                {
                    const auto tokens = sls_conf_string_split(expected.c_str(), " ");
                    if (tokens.size() != 3 || tokens[0] != "domain" + std::to_string(thread_id) ||
                        tokens[1] != "app" + std::to_string(thread_id) ||
                        tokens[2] != "stream" + std::to_string(thread_id))
                        failures.fetch_add(1, std::memory_order_relaxed);
                }
            });
    }

    while (ready.load(std::memory_order_acquire) != kThreads)
        std::this_thread::yield();
    start.store(true, std::memory_order_release);
    for (auto &thread : threads)
        thread.join();

    CHECK(failures.load(std::memory_order_relaxed) == 0);
}

// Before the fix sls_conf_release deleted every node through sls_conf_base_t *.
// ASan reports that as new-delete-type-mismatch, and the std::vector members of
// the srt and app blocks were never destroyed, so the sanitizer legs aborted the
// first time a server shut down.
TEST_CASE("conf: every block type registers a typed destroy function")
{
    CHECK(sls_conf_srt_t::runtime_conf.destroy_fn != nullptr);
    CHECK(sls_conf_server_t::runtime_conf.destroy_fn != nullptr);
    CHECK(sls_conf_app_t::runtime_conf.destroy_fn != nullptr);
}

TEST_CASE("conf: omitted stats interval stays disabled and rejected reloads preserve the published tree")
{
    const auto load = [](const std::string &directive)
    {
        char path[] = "/tmp/sls_stats_conf_XXXXXX";
        const int fd = mkstemp(path);
        REQUIRE(fd >= 0);
        const std::string text = "srt {\n stat_post_url http://127.0.0.1:8292/stats;\n" + directive + "\n}\n";
        REQUIRE(write(fd, text.data(), text.size()) == static_cast<ssize_t>(text.size()));
        close(fd);
        const int result = sls_conf_open(path);
        unlink(path);
        return result;
    };
    REQUIRE(load("") == 0);
    const auto current = sls_conf_get_root_shared();
    REQUIRE(current != nullptr);
    CHECK(static_cast<sls_conf_srt_t *>(current.get())->stat_post_interval == 0);
    for (const auto *invalid : {"stat_post_interval 0;", "stat_post_interval 61;"})
    {
        CHECK(load(invalid) != 0);
        CHECK(sls_conf_get_root_shared() == current);
        CHECK(sls_conf_get_root_conf() == current.get());
    }
    REQUIRE(load("stat_post_interval 60;") == 0);
    CHECK(static_cast<sls_conf_srt_t *>(sls_conf_get_root_conf())->stat_post_interval == 60);
    sls_conf_close();
}

TEST_CASE("conf: a parsed tree is released through each node's own type")
{
    char path[] = "/tmp/sls_conf_release_XXXXXX";
    int fd = mkstemp(path);
    REQUIRE(fd >= 0);
    const std::string conf = "srt {\n"
                             "    worker_threads 1;\n"
                             "    api_keys first-key,second-key;\n"
                             "    server {\n"
                             "        listen_player 5990;\n"
                             "        listen_publisher 5991;\n"
                             "        domain_player play;\n"
                             "        domain_publisher publish;\n"
                             "        app {\n"
                             "            app_player live;\n"
                             "            app_publisher live;\n"
                             "            allow publish all;\n"
                             "            allow play all;\n"
                             "        }\n"
                             "    }\n"
                             "}\n";
    REQUIRE(write(fd, conf.data(), conf.size()) == static_cast<ssize_t>(conf.size()));
    close(fd);

    REQUIRE(sls_conf_open(path) == SLS_OK);
    auto *root = reinterpret_cast<sls_conf_srt_t *>(sls_conf_get_root_conf());
    REQUIRE(root != nullptr);
    CHECK(root->api_keys.size() == 2);
    auto *server = reinterpret_cast<sls_conf_server_t *>(root->child);
    REQUIRE(server != nullptr);
    auto *app = reinterpret_cast<sls_conf_app_t *>(server->child);
    REQUIRE(app != nullptr);
    CHECK(app->ip_actions.publish.size() == 1);

    // The last reference frees the tree. Under ASan a base-typed delete here
    // aborts the test binary.
    sls_conf_close();
    CHECK(sls_conf_get_root_conf() == nullptr);
    unlink(path);
}
