#include "doctest.h"
#include "SLSClient.hpp"
#include "TSFileTimeReader.hpp"
#include "spdlog/spdlog.h"

#include <cerrno>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>

int sls_capture_write(int &fd, const char *path, const char *data, int size);
int sls_capture_close(int &fd);

namespace
{
enum class Fault
{
    none,
    interrupt,
    short_write,
    partial_failure,
    full,
    zero
};
Fault fault = Fault::none;

struct Recording
{
    char dir[32] = "recording.XXXXXX";
    std::string ts, cache;
    CTSFileTimeReader reader;
    int fd = -1;

    Recording()
    {
        REQUIRE(mkdtemp(dir) != nullptr);
        ts = std::string(dir) + "/video.ts";
        cache = ts + ".rts";
        spdlog::set_level(spdlog::level::err);
    }
    ~Recording()
    {
        fault = Fault::none;
        if (fd >= 0)
            ::close(fd);
        reader.close();
        std::filesystem::remove_all(dir);
    }
};

void save(const std::string &path, const std::string &bytes)
{
    std::ofstream out(path, std::ios::binary);
    out << bytes;
    out.close();
    REQUIRE(out.good());
}

std::string load(const std::string &path)
{
    std::ifstream in(path, std::ios::binary);
    REQUIRE(in.good());
    return {std::istreambuf_iterator<char>(in), {}};
}

// One video PES per seven TS packets, 900 ticks (10 ms) apart.
std::string video(int packets)
{
    std::string bytes;
    for (int i = 0; i < packets; ++i)
    {
        std::string packet(TS_PACK_LEN, char(i + 1));
        packet.replace(0, 4, "\x47\x01\x00\x10", 4);
        packet[3] |= i % 16;
        if (i % 7 == 0)
        {
            packet[1] = 0x41;
            packet.replace(4, 12, "\0\0\1\xe0\0\0\x80\x80\5\x21\0\1", 12);
            int pts = (1 + i / 7) * 900;
            packet[16] = char(pts >> 7);
            packet[17] = char((pts << 1) | 1);
        }
        bytes += packet;
    }
    return bytes;
}

std::string expected_cache(std::string bytes)
{
    while (bytes.size() % TS_UDP_LEN)
        bytes += std::string("\x47\x1f\xff\x10", 4) + std::string(184, '\xff');
    std::string result;
    int64_t pts = 900;
    for (size_t pos = 0; pos < bytes.size(); pos += TS_UDP_LEN, pts += 900)
    {
        result.append(reinterpret_cast<const char *>(&pts), sizeof(pts));
        result += bytes.substr(pos, TS_UDP_LEN);
    }
    return result;
}
} // namespace

extern "C" ssize_t __real_write(int, const void *, size_t);
extern "C" ssize_t __wrap_write(int fd, const void *data, size_t size)
{
    if (fd > STDERR_FILENO)
    {
        Fault next = fault;
        fault = Fault::none;
        switch (next)
        {
        case Fault::interrupt:
            fault = Fault::short_write;
            errno = EINTR;
            return -1;
        case Fault::partial_failure:
            fault = Fault::full;
            return __real_write(fd, data, size / 2);
        case Fault::short_write:
            return __real_write(fd, data, size / 2);
        case Fault::full:
            errno = ENOSPC;
            return -1;
        case Fault::zero:
            return 0;
        case Fault::none:
            break;
        }
    }
    return __real_write(fd, data, size);
}

TEST_CASE("capture replaces stale bytes, retries interruptions and appends only received bytes")
{
    Recording f;
    save(f.ts, video(21));
    auto bytes = video(14);
    REQUIRE(load(f.ts).size() == 3948);
    fault = Fault::interrupt;
    CHECK(sls_capture_write(f.fd, f.ts.c_str(), bytes.data(), TS_UDP_LEN) == SLS_OK);
    CHECK(fault == Fault::none);
    CHECK(sls_capture_write(f.fd, f.ts.c_str(), bytes.data() + TS_UDP_LEN, TS_PACK_LEN) == SLS_OK);
    CHECK(load(f.ts).size() == 1504);
    bool exact = load(f.ts) == bytes.substr(0, 1504);
    REQUIRE(exact);
    MESSAGE("capture exact: 1316 + 188 = 1504 bytes");
}

TEST_CASE("short write alone and replacement of a longer recording")
{
    for (auto injected : {Fault::none, Fault::short_write})
    {
        Recording f;
        save(f.ts, video(21));
        auto bytes = video(8);
        fault = injected;
        CHECK(sls_capture_write(f.fd, f.ts.c_str(), bytes.data(), TS_UDP_LEN) == SLS_OK);
        CHECK(sls_capture_write(f.fd, f.ts.c_str(), bytes.data() + TS_UDP_LEN, TS_PACK_LEN) == SLS_OK);
        CHECK(load(f.ts).size() == 1504);
        bool exact = load(f.ts) == bytes;
        CHECK(exact);
    }
}

TEST_CASE("capture and timestamp writes report failure instead of publishing partial data")
{
    for (auto failure : {Fault::full, Fault::zero, Fault::partial_failure})
    {
        Recording f;
        auto bytes = video(7);
        fault = failure;
        CHECK(sls_capture_write(f.fd, f.ts.c_str(), bytes.data(), bytes.size()) == SLSERROR(EIO));
        CHECK(fault == Fault::none);
        fault = Fault::none;
        save(f.ts, bytes);
        fault = failure;
        CHECK(f.reader.open(f.ts.c_str(), false) == SLS_ERROR);
        CHECK(fault == Fault::none);
        CHECK_FALSE(std::filesystem::exists(f.cache));
        f.reader.close();
        REQUIRE(f.reader.open(f.ts.c_str(), false) == SLS_OK);
        bool exact = load(f.cache) == expected_cache(bytes);
        CHECK(exact);
    }
}

TEST_CASE("timestamp cache and playback preserve full groups and every short tail")
{
    for (int count = 1; count <= 14; ++count)
    {
        CAPTURE(count);
        Recording f;
        auto bytes = video(count);
        save(f.ts, bytes);
        if (count == 13)
            fault = Fault::interrupt;
        REQUIRE(f.reader.open(f.ts.c_str(), true) == SLS_OK);
        auto expected = expected_cache(bytes);
        bool exact = load(f.cache) == expected;
        CHECK(exact);
        if (exact)
            MESSAGE(count << " TS units: exact " << expected.size() << " cache bytes");
        int groups = (count + 6) / 7;
        for (int i = 0; i <= groups; ++i)
        {
            uint8_t data[TS_UDP_LEN];
            int64_t ms = -1;
            bool jitter = true;
            int group = i % groups;
            int status = f.reader.get(data, sizeof(data), ms, jitter);
            CHECK(status == SLS_OK);
            if (status == SLS_OK)
            {
                CHECK(ms == (group + 1) * 10);
                CHECK(memcmp(data, expected.data() + group * 1324 + 8, TS_UDP_LEN) == 0);
            }
        }
    }
}

TEST_CASE("existing cache must match source, timestamps and complete record count")
{
    auto bytes = video(14);
    auto good = expected_cache(bytes);
    auto stale = good;
    stale.back() ^= 1;
    for (const auto &bad : {std::string(), good.substr(0, 1324), good.substr(0, 1325), good + "x", stale,
                            std::string(8, '\0') + good.substr(8)})
    {
        Recording f;
        save(f.ts, bytes);
        save(f.cache, bad);
        int status = f.reader.open(f.ts.c_str(), false);
        CHECK(status == SLS_ERROR);
        bool unchanged = load(f.cache) == bad;
        CHECK(unchanged);
        if (status == SLS_ERROR && unchanged)
            MESSAGE("rejected damaged cache, unchanged: " << bad.size() << " bytes");
    }
    Recording f;
    save(f.ts, bytes);
    save(f.cache, good);
    REQUIRE(f.reader.open(f.ts.c_str(), false) == SLS_OK);
    CHECK(load(f.cache) == good);
    save(f.ts, bytes + "x");
    CHECK(f.reader.open(f.ts.c_str(), false) == SLS_ERROR);
}

TEST_CASE("loop stays on the validated file when a damaged cache replaces its path")
{
    Recording f;
    auto bytes = video(7);
    save(f.ts, bytes);
    save(f.cache, expected_cache(bytes));
    REQUIRE(f.reader.open(f.ts.c_str(), true) == SLS_OK);
    uint8_t data[TS_UDP_LEN];
    int64_t ms = -1;
    bool jitter = true;
    REQUIRE(f.reader.get(data, sizeof(data), ms, jitter) == SLS_OK);
    REQUIRE(std::filesystem::remove(f.cache));
    save(f.cache, std::string(1324, '\0'));
    REQUIRE(f.reader.get(data, sizeof(data), ms, jitter) == SLS_OK);
    CHECK(ms == 10);
    CHECK(memcmp(data, bytes.data(), TS_UDP_LEN) == 0);
}

namespace
{
enum class Run
{
    write_error,
    open_error,
    read_error,
    eof,
    stop,
    close_error,
    invalid_cache
};
Run scenario;

// Supply prerecorded data instead of a transport. The CLI, file operations,
// SIGINT handler and process exit status are real.
struct FileClient
{
    CTSFileTimeReader reader;
    int fd = -1;
    std::string path;
    int calls = 0;

    int push(const char *, const char *name, bool loop)
    {
        int status = reader.open(name, loop);
        if (scenario == Run::invalid_cache)
            return status;
        if (status != SLS_OK)
            _exit(90);
        if (scenario == Run::read_error)
            std::filesystem::resize_file(std::string(name) + ".rts", 9);
        return SLS_OK;
    }

    int play(const char *, const char *name)
    {
        path = name;
        return SLS_OK;
    }

    int handler()
    {
        if (++calls > 2)
            _exit(91);
        if (path.empty())
        {
            uint8_t data[TS_UDP_LEN];
            int64_t ms;
            bool jitter;
            int ret = reader.get(data, sizeof(data), ms, jitter);
            return ret == SLS_OK ? TS_UDP_LEN : ret;
        }
        auto bytes = video(7);
        if (scenario == Run::write_error)
            fault = Fault::partial_failure;
        int ret = sls_capture_write(fd, path.c_str(), bytes.data(), bytes.size());
        if (ret != SLS_OK)
            return SLS_ERROR; // Same public result as CSLSClient::read_data_handler.
        raise(SIGINT);
        return TS_UDP_LEN;
    }

    int close()
    {
        if (calls != (scenario == Run::eof ? 2 : 1) || fault != Fault::none)
            _exit(92);
        if (scenario == Run::close_error)
            ::close(fd);
        return sls_capture_close(fd);
    }
};
} // namespace

#define CSLSClient FileClient
#define main recording_client_main
#include "../src/srt-live-client.cpp"
#undef main
#undef CSLSClient

TEST_CASE("recording CLI reports file failures but accepts EOF and intentional SIGINT")
{
    for (auto run : {Run::write_error, Run::open_error, Run::read_error, Run::eof, Run::stop, Run::close_error,
                     Run::invalid_cache})
    {
        Recording f;
        bool input = run == Run::eof || run == Run::read_error || run == Run::invalid_cache;
        if (input)
            save(f.ts, video(7));
        if (run == Run::invalid_cache)
            save(f.cache, "broken");
        std::string path = run == Run::open_error ? f.dir : f.ts;
        std::cout.flush();
        fflush(nullptr);
        pid_t child = fork();
        REQUIRE(child >= 0);
        if (child == 0)
        {
            scenario = run;
            char name[] = "srt_client", flag[] = "-r", local[] = "local", option[] = "-o";
            if (input)
                option[1] = 'i';
            char *args[] = {name, flag, local, option, path.data(), nullptr};
            _exit(recording_client_main(5, args));
        }
        int status;
        REQUIRE(waitpid(child, &status, 0) == child);
        REQUIRE(WIFEXITED(status));
        const char *names[] = {"partial write",      "open",         "cache read", "EOF", "SIGINT",
                               "close after SIGINT", "invalid cache"};
        MESSAGE(std::string(names[int(run)]) << " exit=" << WEXITSTATUS(status));
        CHECK(WEXITSTATUS(status) == ((run == Run::eof || run == Run::stop) ? 0 : 1));
        if (run == Run::write_error)
            CHECK(load(f.ts) == video(7).substr(0, TS_UDP_LEN / 2));
        if (run == Run::stop || run == Run::close_error)
            CHECK(load(f.ts) == video(7));
    }
}
