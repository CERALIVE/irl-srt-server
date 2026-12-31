// Standalone fixture: compile srt-live-server.cpp with main=pid_startup.
// Link-time wrappers keep the server offline, script its manager starts and
// inject faults only during PID I/O.
#include "common.hpp"
#include "conf.hpp"
#include <cerrno>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <iterator>
#include <sstream>
#include <string>
#include <sys/socket.h>
#include <unistd.h>
#include "spdlog/sinks/ostream_sink.h"
#include "spdlog/spdlog.h"

namespace fs = std::filesystem;
int pid_startup(int, char **);
static int failures;
static void check(bool ok, const char *name)
{
    std::cout << (ok ? "PASS " : "FAIL ") << name << '\n';
    failures += !ok;
}

enum class Fault { none, partial, interrupted, full, zero, close_error };
static Fault fault;
static int calls;
extern "C" ssize_t __real_write(int, const void *, size_t);
extern "C" int __real_close(int);

extern "C" ssize_t __wrap_write(int fd, const void *data, size_t size)
{
    if (fault != Fault::none)
    {
        ++calls;
        if (calls == 1 && (fault == Fault::partial || fault == Fault::full))
            return __real_write(fd, data, 1);
        if (calls == 1 && fault == Fault::interrupted)
        {
            errno = EINTR;
            return -1;
        }
        if (fault == Fault::full)
        {
            errno = ENOSPC;
            return -1;
        }
        if (fault == Fault::zero)
            return 0;
    }
    return __real_write(fd, data, size);
}

extern "C" int __wrap_close(int fd)
{
    int result = __real_close(fd);
    if (fault == Fault::close_error)
    {
        errno = EIO;
        return -1;
    }
    return result;
}

extern "C" int __wrap__ZN7CSLSSrt11libsrt_initEv() { return 0; }
extern "C" int __wrap__ZN7CSLSSrt13libsrt_uninitEv() { return 0; }
extern "C" int __wrap__Z17initialize_loggerv() { return 0; }
extern "C" bool __wrap__Z22sls_log_drain_for_exitv() { return true; }
// The server logs that it has no HTTP port and carries on.
extern "C" int __wrap_bind(int, const struct sockaddr *, socklen_t)
{
    errno = EADDRINUSE;
    return -1;
}

// Called with 1 for the start at boot and 2 for the start after a reload.
static std::function<int(int)> on_manager_start;
static int manager_starts;
extern "C" int __wrap__ZN11CSLSManager5startEv(void *)
{
    if (!on_manager_start)
        std::abort();
    return on_manager_start(++manager_starts);
}

static std::string contents(const fs::path &path)
{
    std::ifstream file(path);
    return {std::istreambuf_iterator<char>(file), {}};
}

int main()
{
    char dir[] = "./pid-test-XXXXXX";
    if (!mkdtemp(dir))
        return 2;
    const fs::path root(dir), first = root / "one.pid", second = root / "nested/two.pid";
    const std::string mine = std::to_string(getpid());
    std::string config = (root / "test.conf").string();
    auto write_config = [&](const fs::path &path)
    {
        std::ofstream(config) << "srt {\n pidfile " << path.string() << ";\n server {\n }\n}\n";
    };
    auto configure = [&](const fs::path &path)
    {
        write_config(path);
        return sls_conf_open(config.c_str()) == SLS_OK;
    };
    if (!configure(first) || sls_load_pid_filename() != SLS_OK)
    {
        fs::remove_all(root);
        return 2;
    }
    for (Fault scenario : {Fault::partial, Fault::interrupted, Fault::full, Fault::zero, Fault::close_error})
    {
        calls = 0;
        fault = scenario;
        int result = sls_write_pid(123456);
        fault = Fault::none;
        if (scenario == Fault::partial || scenario == Fault::interrupted)
            check(calls == 2 && result == SLS_OK && contents(first) == "123456",
                  scenario == Fault::partial ? "complete PID after short write" : "complete PID after EINTR");
        else
            check(calls == (scenario == Fault::full ? 2 : 1) && result == SLS_ERROR && !fs::exists(first),
                  scenario == Fault::full ? "clean ENOSPC after prefix" :
                  scenario == Fault::zero ? "clean zero write" : "clean close error");
        fs::remove(first);
    }
    std::ofstream(first) << mine << "junk";
    check(sls_remove_pid() == SLS_ERROR && contents(first) == mine + "junk", "reject malformed owner");
    fs::remove(first);
    check(sls_write_pid(getpid()) == SLS_OK && contents(first) == mine, "initial PID");
    const fs::path occupied = root / "occupied.pid";
    std::ofstream(occupied) << "stale";
    std::ostringstream logged;
    auto errors = std::make_shared<spdlog::sinks::ostream_sink_mt>(logged);
    errors->set_level(spdlog::level::err);
    errors->set_pattern("%v");
    spdlog::default_logger()->sinks().push_back(errors);
    check(configure(occupied) && sls_reload_pid() == SLS_ERROR && contents(first) == mine &&
              contents(occupied) == "stale" && sls_read_pid() == getpid(),
          "failed reload preserves both files");
    spdlog::default_logger()->sinks().pop_back();
    const std::string error = logged.str();
    check(error.find('\n') == error.size() - 1 && error.find(occupied.string()) != std::string::npos &&
              error.find(strerror(EEXIST)) != std::string::npos,
          "failed reload logs one error with the path and the reason");
    check(configure(second) && sls_reload_pid() == SLS_OK && !fs::exists(first) && contents(second) == mine,
          "reload selects new path");
    check(sls_reload_pid() == SLS_OK && contents(second) == mine, "unchanged reload");
    // Like /var/run/sls.pid and /run/sls.pid: another path to the same file.
    fs::create_directory_symlink("nested", root / "alias");
    check(configure(root / "alias/two.pid") && sls_reload_pid() == SLS_OK && contents(second) == mine,
          "reload onto another path to the same file");
    check(sls_remove_pid() == SLS_OK && !fs::exists(second), "stop");
    check(sls_write_pid(getpid()) == SLS_OK && contents(second) == mine && sls_remove_pid() == SLS_OK,
          "restart on new path");
    check(configure(first) && sls_reload_pid() == SLS_OK && contents(first) == mine,
          "reload replaces a PID file that was deleted");
    std::ofstream(first) << "1";
    check(configure(second) && sls_reload_pid() == SLS_OK && contents(second) == mine && contents(first) == "1",
          "reload leaves an old PID file it does not own");
    fs::remove(second);
    sls_conf_close();

    // A stale file can contain our own numeric PID after PID reuse.
    fs::create_directories(second.parent_path());
    std::ofstream(second) << mine;
    check(contents(second) == mine, "stale fixture exists");
    char program[] = "test", option[] = "-c";
    char *args[] = {program, option, config.data(), nullptr};
    int status = pid_startup(3, args);
    check(status == EXIT_FAILURE && contents(second) == mine, "startup refuses stale PID without deleting it");
    fs::remove(config);
    status = pid_startup(3, args);
    check(status == EXIT_FAILURE && contents(second) == mine, "missing config fails without PID cleanup");

    auto serve = [&](std::function<int(int)> script)
    {
        fs::remove(first);
        write_config(first);
        manager_starts = 0;
        on_manager_start = std::move(script);
        int result = pid_startup(3, args);
        std::cout << "server returned " << result << " after " << manager_starts << " manager start(s)\n";
        return result;
    };
    status = serve([](int) { return SLS_ERROR; });
    check(status == EXIT_FAILURE && manager_starts == 1 && !fs::exists(first), "failed start reports failure");

    // PID locations the server cannot use: taken, below a file, a directory, and
    // a free path on a full disk. The last reload retries that path with space.
    const fs::path next = root / "next.pid";
    const fs::path unusable[] = {occupied, occupied / "next.pid", root, next};
    const int refusals = std::size(unusable);
    bool kept = true, moved = false;
    status = serve(
        [&](int start)
        {
            fault = Fault::none;
            if (start > refusals + 1)
            {
                moved = !fs::exists(first) && contents(next) == mine;
                return SLS_ERROR; // Ends the run.
            }
            kept = kept && contents(first) == mine && contents(occupied) == "stale" && !fs::exists(next);
            if (start <= refusals)
                write_config(unusable[start - 1]);
            calls = 0;
            if (start == refusals)
                fault = Fault::full;
            raise(SIGHUP);
            return SLS_OK;
        });
    fault = Fault::none;
    check(manager_starts > refusals && kept, "reload onto an unusable PID path keeps the server and its PID file");
    check(status == EXIT_FAILURE && manager_starts == refusals + 2 && moved && !fs::exists(next),
          "a later reload retries the PID path");

    status = serve(
        [](int start)
        {
            if (start > 1)
                return SLS_ERROR;
            raise(SIGHUP);
            return SLS_OK;
        });
    check(status == EXIT_FAILURE && manager_starts == 2 && !fs::exists(first), "failed reload reports failure");

    // Last: nothing clears the flag SIGINT sets.
    moved = false;
    status = serve(
        [&](int start)
        {
            if (start > 1)
            {
                moved = !fs::exists(first) && contents(next) == mine;
                raise(SIGINT);
                return SLS_OK;
            }
            write_config(next);
            raise(SIGHUP);
            return SLS_OK;
        });
    check(status == EXIT_SUCCESS && manager_starts == 2 && moved && !fs::exists(next),
          "reload moves the PID file and a stop reports success");
    fs::remove_all(root);
    return failures ? 1 : 0;
}
