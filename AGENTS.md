# irl-srt-server

Parent: [workspace rules](https://github.com/CERALIVE/ceralive/blob/master/AGENTS.md)

<!-- workspace-hard-rules:begin -->
## Workspace hard rules (identical in every CeraLive AGENTS.md)
- Commits and PRs carry the human author only: no Co-authored-by, no AI attribution.
- Start from the updated canonical branch; rebase to update; never `reset --hard` or discard others' work.
- One focused PR per repo, opened against CERALIVE/<repo>; the root policy PR merges first.
- A repo is self-contained: no path above its root; consume @ceralive packages from the registry, never link:/file:.
- Never delete, skip or weaken a test; every behavior change ships with a test.
- A user-visible change updates docs.ceralive.tv in English and Spanish (es-419), and any ceralive.tv claim it touches, in the same release.
- AGENTS.md holds rules and routing only, within budget; contracts and history live in docs/agents/.
- Full canon: https://github.com/CERALIVE/ceralive/blob/master/AGENTS.md
<!-- workspace-hard-rules:end -->

## ROLE

Cloud-edge SRT receiver and re-server downstream of SRTLA. Uses installed system libsrt from the pinned CERALIVE fork, not stock Haivision. Canonical branch: `main`.

## STRUCTURE

`src/`, `lib/`, `tests/`, `docs/`, `scripts/`, `tools/`, `plans/`, `.github/`; submodules listed in HARD RULES.

## COMMANDS

```bash
bash scripts/check-action-refs.sh
bash scripts/check-action-refs.sh .github/workflows/build-check.yml
bash scripts/check-action-refs.sh .github/workflows/ci.yml
bash scripts/check-tracked-workspace-evidence.sh
bash scripts/check-srt-pin.sh
bash scripts/test-clang-diff.sh
bash scripts/test-image-publish-contracts.sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug -DSLS_BUILD_TESTS=ON -DCMAKE_C_COMPILER_LAUNCHER=ccache -DCMAKE_CXX_COMPILER_LAUNCHER=ccache -DCMAKE_CXX_FLAGS="-Werror=return-type -Werror=format-security -Werror=nonnull -Werror=address -Werror=sizeof-pointer-memaccess"
cmake --build build -j
ctest --test-dir build --output-on-failure
```

## WHERE TO LOOK

| Task / code surface | Contract |
|---|---|
| Before changing anything else here, open docs/agents/README.md and read the contract for the subsystem you touch | [Contract index](docs/agents/README.md) |
| Overview | [overview.md](docs/agents/overview.md) |
| WHAT THIS FORK IS | [what-this-fork-is.md](docs/agents/what-this-fork-is.md) |
| UPSTREAM RELATIONSHIP (bidirectional) | [upstream-relationship-bidirectional.md](docs/agents/upstream-relationship-bidirectional.md) |
| LIBSRT PIN CONTRACT | [libsrt-pin-contract.md](docs/agents/libsrt-pin-contract.md) |
| THE THREE CERALIVE SOCKET OPTIONS (`CERALIVE/srt` `srtcore/srt.h`) | [the-three-ceralive-socket-options-ceralive-srt-srtcore-sr.md](docs/agents/the-three-ceralive-socket-options-ceralive-srt-srtcore-sr.md) |
| CI LANES | [ci-lanes.md](docs/agents/ci-lanes.md) |
| Stats POST interval, reconnect and reload (local fix D2) | `CONFIGURATION.md`; `tests/e2e/stat_post_interval.sh`; `tests/test_dualstack_publisher.cpp`; `tests/test_conf_release.cpp` |
| Public action refs | `scripts/check-action-refs.sh` (anonymous Git only) |
| Build and release image boot checks | `scripts/verify-image-libsrt.sh`, `scripts/test-image-publish-contracts.sh` |
| Alpine base digest and runtime package minimums | `Dockerfile`, [image notes](README.md#ceralive-fork) |
| BUILD AND TEST (local) | [build-and-test-local.md](docs/agents/build-and-test-local.md) |
| RELEASE PROCEDURE | [release-procedure.md](docs/agents/release-procedure.md) |
| ANTI-PATTERNS (things the legacy fork did that this base does NOT) | [anti-patterns-things-the-legacy-fork-did-that-this-base-d.md](docs/agents/anti-patterns-things-the-legacy-fork-did-that-this-base-d.md) |
| DOCS DISCIPLINE | [docs-discipline.md](docs/agents/docs-discipline.md) |
| Relay pusher connection readiness and regression | [Local fix ledger](docs/notes/upstream-hardfork-sls-ledger.md#section-d--relay-pusher-connection-fix); `tests/test_pusher_connect.cpp` |
| Publisher identity, incoming packet total (HTTP), media progress and rate expiry | `CONFIGURATION.md` (HTTP stats), ledger C7, `tests/test_dualstack_publisher.cpp`, `tests/test_thread_races.cpp` |
| Publisher picture starts (HTTP only) | `CONFIGURATION.md`, ledger C7, `tests/test_timecode.cpp` |
| End of a publisher's stream, and its replacement | `CONFIGURATION.md` (when a publisher disconnects), ledger C8, `tests/test_publisher_goodbye.cpp` |
| SRT calls on a worker thread (accept, read, write): none may block | Ledger C9, `tests/test_worker_never_waits.cpp` |
| Initial accept logs, queued roles at shutdown and pending viewer keys on reload | Ledger C11, `tests/test_worker_never_waits.cpp`, `tests/test_log_pipeline.cpp` |
| Reader byte totals: sample on the worker only | `CONFIGURATION.md` (HTTP stats), ledger C10, `tests/test_reader_bytes.cpp`, `tests/test_player_registry.cpp`, `tests/e2e/stats_snapshot.sh` |
| Stream ID checks and refusal summaries | `CONFIGURATION.md` (Streamid routing), ledger C12 and E13, `tests/test_listener_handshake.cpp`, `tests/test_refusal_budget.cpp`, `tests/e2e/log_resilience.sh` |
| Server PID file, startup and reload exit status | `CONFIGURATION.md` (PID file and exit status), ledger C15, `tests/test_pid_file_io.cpp` |
| Player kick, admission caps, log redaction and async logging | [Ledger Section E](docs/notes/upstream-hardfork-sls-ledger.md#section-e--fork-only-player-admission-and-logging); `CONFIGURATION.md`; `tests/e2e/player_admission.sh` |

## HARD RULES

- Use installed SYSTEM libsrt; no srt submodule. The production/CI install must use the pinned CERALIVE/srt release.
- Keep submodules: spdlog, json, thread-pool, cpp-httplib, CxxUrl.
- Canonical/default branch is `main`; preserve `legacy` history, never force-push or delete it.
- Server source stays upstream except ledgered, tested security ports, the C7 publisher stats fix, the C8 publisher goodbye fix (owner request, 2026-12-26), the C9 frozen worker fix, C10 reader byte totals, the C11 listener backlog fix, the C13 message size check, the C14 client recording fix, the C15 PID file and exit status fix, the C16 standalone client file fix, the D1 relay readiness fix and the owner-approved Section E changes (2026-11-06); this fork does not offer fixes upstream (owner decision, 2026-10-28).
- Keep all four libsrt pin inputs aligned; pair server and device libsrt release pins and reject retired SHAs.
- Socket option numbers 118, 119 and 120 are ABI; never renumber them or add a compat shim to SLS.
- Stock-libsrt negative CI passes only on SRTO_SRTLAPATCHES compile failure; never add a source fallback.
- The TSan lane links a libsrt built with `-fsanitize=thread` and runs unsuppressed; never silence races in an uninstrumented library.
- Release tags are immutable SemVer equal to PROJECT_VERSION; no CalVer, latest, moved tags, or auto-sync.
- Publish only CI-green main ancestors at the exact validated SHA; verify both architecture gates and signed digest before tagging.
- Relay TS opaquely: no receive modes, lossmaxttl tuning, audio-gap concealment, or per-source-IP connection limiter.
- Ledger C13: read full live SRT messages for publishers and pullers. Reject sizes above 1316 or not divisible by 188 before counting or storing bytes. Keep the per-stream warning and `tests/test_dualstack_publisher.cpp`.
- Ledger C14: `srt_client` must record exactly the bytes of each message and stop if a write fails (`tests/test_client_recording.cpp`).
- Ledger C16: finish short writes, validate timestamp caches, keep final TS packets and report file errors separately from EOF and SIGINT (`tests/test_recording_file_io.cpp`).
- Remove transient upstream remotes before any push/PR; retain only origin.
- Additional fork exception: keep the ledgered D2 stats POST interval fix and its loopback test together.
- Register C12 format checks before listen on every port. If registration fails, warn and continue with post-accept checks (`tests/test_listener_fallback.cpp`). Use application codes from `srt/access_control.h` and leave authorization to the post-accept path.
- Keep malformed ID refusals and the two libsrt warnings for reason 1400 on one budget separate from other refusals (`tests/test_refusal_budget.cpp`, `tests/test_log_pipeline.cpp`).
- Keep counts for the first eight peer addresses and report overflow separately. Queue any pending summary before disabling logging on exit (`tests/e2e/log_resilience.sh`).
