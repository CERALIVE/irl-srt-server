# Upstream hard-fork ledger — CERALIVE `irl-srt-server` commits vs upstream `a86dd8a`

Base of comparison: `irlserver/irl-srt-server` HEAD
`a86dd8abd3659baea8ca8315bb4842410d4bc292` (2026-09-13, "feat(core): list each
stream's players in /stats and fix max_players"), which is the hard-clone base for
the CERALIVE SLS rewrite (draft decision D1). SLS behaviour on the new base is
100% upstream (D20/D11): the server source stays byte-identical to upstream, so
only CI/CD and genuinely-not-upstream defect fixes are candidates for carrying
forward. The one deliberate exception is Section E: fork-only player admission
and logging changes the owner approved on 2026-11-06, carried locally and never
offered upstream.

Two sections, one table each:

- **Section A** — the 19 post-ledger commits in
  `c4557ff07c4025c87166065d0150cc966b7ffbbd..origin/legacy` (`origin/legacy` =
  `ae229f96e38ff23ab880913c3c8d9c8e933e0f77`). These were not covered by the
  earlier explorer ledger.
- **Section B** — the earlier explorer ledger rows #1-#19, merged in verbatim
  from the plan draft's D20 decision.

Disposition vocabulary (exactly one per row): `drop`, `port`, `already-upstream`.

Classification rule (draft G2, applied mechanically, no judgment):

1. mechanism present in upstream `a86dd8a` ⇒ `already-upstream` (the hard clone
   already has it; nothing to carry)
2. `ci:` subject ⇒ `port`
3. `fix(auth)` / `fix(core)` subject whose mechanism is absent from `a86dd8a`
   ⇒ `port` (security class)
4. anything touching the SLS receive profiles, the L1-L3 mode table, or
   audio-gap concealment ⇒ `drop`
5. otherwise ⇒ `drop`

Carrying forward is always a **re-implementation** against the upstream tree
(draft D2) — never a `git cherry-pick` across the hard-fork boundary.

Upstream evidence column: an upstream `path:line` anchor when the mechanism is
present at `a86dd8a`, or the literal `none` when a direct search of `a86dd8a`
found no equivalent mechanism.

## Topology note

`origin/legacy` (the preserved pre-swap canonical branch) reaches `c4557ff` through the **second** parent of the PR-#22
merge: `sync/irlserver-ba2b04a` = `c4557ff` + the 18 non-merge commits below, and
`ae229f9` merged that branch into the then-canonical tip `02fd73e`. Tree-level, the
whole range is `34 files changed, 758 insertions(+), 249 deletions(-)`.
`c4557ff` itself is the fork's merge of upstream `ba2b04a`, and `a86dd8a` is
`ba2b04a` plus one upstream commit — so every Section-A commit is strictly
post-upstream-sync CERALIVE work, and an `already-upstream` verdict there could
only come from upstream having the same mechanism independently.

## Section A — the 19 post-ledger commits (`c4557ff..ae229f9`)

The `Files (legacy commit)` column is what the **legacy** SHA touched on
`origin/legacy` (verified with `git show --stat <SHA>`). The `Port @ main`
column is what the **re-implementation** actually touched when it landed on
`main` as a `port(sls):` commit, which is not always the same set: a port can
absorb a `drop` row's prerequisite (A5 absorbs A4's two files) or add a unit
test the legacy commit lacked. `n/a` means no port commit exists for the row.

| # | SHA | Subject | Files (legacy commit) | Port @ `main` (SHA — files) | Upstream evidence @ `a86dd8a` | Category | Disposition |
|---|-----|---------|-----------------------|-----------------------------|-------------------------------|----------|-------------|
| A1 | `bb7f9d05c640e678fd32e5a7dbb1dc91f1492de6` | `fix(auth): advance silent publisher authorization on worker ticks` | `src/core/SLSPublisher.cpp`, `src/core/SLSPublisher.hpp`, `tests/e2e/publisher_auth_probation.sh`, `tests/e2e/sls-publisher-auth.conf` | `b294de0` — `src/core/SLSPublisher.cpp`, `src/core/SLSPublisher.hpp`, `tests/e2e/publisher_auth_probation.sh`, `tests/e2e/sls-publisher-auth.conf` | none | fix(auth) | port |
| A2 | `783ba140c94106266456d06495200bd42d3c953c` | `ci: gate silent publisher authorization probation` | `.github/workflows/ci.yml` | `5a23e9e` — `.github/workflows/ci.yml` | none | ci | port |
| A3 | `e710925a204c12dc6340fee8ef07c44a9a441584` | `fix(auth): bound publisher authorization lifecycle` | `src/core/AsyncHttpClient.cpp`, `src/core/SLSListenerHandler.cpp`, `src/core/SLSPublisher.cpp`, `src/core/SLSRole.cpp`, `src/core/SLSRole.hpp`, `tests/e2e/publisher_auth_probation.sh` | `80f5ff4` — `src/core/AsyncHttpClient.cpp`, `src/core/SLSListenerHandler.cpp`, `src/core/SLSPublisher.cpp`, `src/core/SLSRole.cpp`, `src/core/SLSRole.hpp`, `tests/e2e/publisher_auth_probation.sh` | none | fix(auth) | port |
| A4 | `66ac24b7b3193bfac7c8fc90020a30c95ab090a9` | `refactor(auth): add listener-owned publisher admission state` | `src/core/SLSListener.hpp`, `src/core/SLSListenerCore.cpp` | n/a (authored inside A5's port `fcf0df4`, see rationale) | none | refactor(auth) | drop |
| A5 | `93359e24edee3633ff521b962901a0bd80e1cc8a` | `fix(auth): publish publishers only after authorization` | `src/core/SLSListenerHandler.cpp`, `tests/e2e/publisher_auth_probation.sh` | `fcf0df4` — `src/core/SLSListener.hpp`, `src/core/SLSListenerCore.cpp`, `src/core/SLSListenerHandler.cpp`, `tests/e2e/publisher_auth_probation.sh` | none | fix(auth) | port |
| A6 | `cbe93daee7c26c1f412c8e4ac395d6839d70f31c` | `fix(auth): serialize pending admission with teardown` | `src/core/SLSListenerHandler.cpp`, `tests/e2e/publisher_auth_probation.sh` | `6fb21f7` — `src/core/SLSListenerHandler.cpp`, `tests/e2e/publisher_auth_probation.sh` | none | fix(auth) | port |
| A7 | `5efa27e950bd8b4a7519804cbe862ea5730481da` | `fix(core): close rts generation race` | `src/core/TSFileTimeReader.cpp` | `7bfdbe8` — `src/core/TSFileTimeReader.cpp` | none | fix(core) | port |
| A8 | `346346e382cc61adfb9c8dbf56b72b42f7a9f368` | `refactor(config): make parser paths tidy-clean` | `src/core/common.cpp`, `src/core/common.hpp`, `src/core/conf.cpp`, `src/core/conf.hpp` | n/a | `src/core/conf.cpp`, `src/core/common.cpp` (upstream owns these files in its own form) | refactor | drop |
| A9 | `3216cfe0e5f23f9bcfa614849978f60318b098fb` | `refactor(srt): make transport declarations tidy-clean` | `src/core/SLSSrt.cpp`, `src/core/SLSSrt.hpp` | n/a | `src/core/SLSSrt.hpp` (upstream owns this file in its own form) | refactor | drop |
| A10 | `93f0132b3e96245d109dcabd075d30aed4cdd7f6` | `refactor(auth): make authorization paths tidy-clean` | `src/core/AsyncHttpClient.cpp`, `src/core/SLSRole.cpp`, `src/core/SLSRole.hpp` | n/a | `src/core/SLSRole.cpp:920` (upstream owns `check_http_passed` and the surrounding role paths) | refactor | drop |
| A11 | `3a603f1ec16e45817d2a2392f665d3413fa16d2f` | `refactor(core): make stream diagnostics tidy-clean` | `src/core/SLSMapData.cpp`, `src/core/SLSPublisher.cpp`, `src/core/SLSRecycleArray.cpp` | n/a | `src/core/SLSMapData.cpp` (upstream owns these files in its own form) | refactor | drop |
| A12 | `a8ebe94d581e542cb6252287c7ed59c2ba41535b` | `refactor(relay): avoid relay config copies` | `src/core/SLSMapRelay.cpp`, `src/core/SLSMapRelay.hpp` | n/a | `src/core/SLSMapRelay.hpp` (upstream owns this file in its own form) | refactor | drop |
| A13 | `a95750029cdd84f9fed879a508cc04a11082ec5b` | `refactor(relay): make puller paths tidy-clean` | `src/core/SLSPuller.cpp`, `src/core/SLSPullerManager.cpp` | n/a | `src/core/SLSPullerManager.cpp` (upstream owns these files in its own form) | refactor | drop |
| A14 | `24413d414db60bff1c8aad84482154e959972c62` | `refactor(relay): make pusher paths tidy-clean` | `src/core/SLSPusherManager.cpp`, `src/core/SLSRelay.cpp`, `src/core/SLSRelayManager.cpp` | n/a | `src/core/SLSPusherManager.cpp` (upstream owns these files in its own form) | refactor | drop |
| A15 | `23a37b582b7cebf2cbdae91bfee4e903e5e8b66c` | `refactor(client): make client paths tidy-clean` | `src/core/SLSClient.cpp`, `src/core/SLSSyncClock.cpp`, `src/srt-live-client.cpp` | n/a | `src/core/SLSClient.cpp` (upstream owns these files in its own form) | refactor | drop |
| A16 | `3feb14eb218752dde24e1ed6df6d2bca2346fa2f` | `refactor(listener): make listener paths tidy-clean` | `src/core/SLSListenerConfig.cpp`, `src/core/SLSListenerHandler.cpp` | n/a | `src/core/SLSListenerHandler.cpp` (upstream owns these files in its own form) | refactor | drop |
| A17 | `a9056a5e5516cf8e6c5df44a36ee2893aa246c3e` | `refactor(stats): make publisher stats tidy-clean` | `src/core/SLSManager.cpp`, `src/core/SLSManager.hpp` | n/a | `src/core/SLSManager.hpp` (upstream owns this file in its own form) | refactor | drop |
| A18 | `a9e59c412655843b588e52a24cf1a47e6a41a3d8` | `style(core): format reconnect worker` | `src/core/SLSGroup.cpp` | n/a | `src/core/SLSGroup.cpp` (upstream owns this file in its own form) | style | drop |
| A19 | `ae229f96e38ff23ab880913c3c8d9c8e933e0f77` | `Merge pull request #22 from CERALIVE/sync/irlserver-ba2b04a` | (merge commit — no content of its own) | n/a | n/a (merge of A1-A18 into `02fd73e`) | merge | drop |

Row count: 19 (18 non-merge + 1 merge commit).

### Section A per-row rationale

- **A1 `bb7f9d0` — port.** Adds a `CSLSPublisher::on_worker_tick()` override that
  calls `check_http_passed()` on every worker pass, so a publisher that connects
  and then sends nothing still has its pending server-level authorization
  advanced. Upstream has the tick hook itself (`src/core/SLSRole.hpp:98` base
  no-op, dispatched at `src/core/SLSGroup.cpp:274`) and a `CSLSListener`
  override for **player**-key validation
  (`src/core/SLSListenerHandler.cpp:1172`), but there is no `CSLSPublisher`
  override and therefore no publisher-side equivalent. A direct search of
  `a86dd8a` for the publisher-side mechanism returns nothing.
- **A2 `783ba14` — port.** Adds a debug-matrix CI step running
  `tests/e2e/publisher_auth_probation.sh`. Upstream's `ci.yml` runs only
  `tests/e2e/stats_snapshot.sh` (:569) and `tests/e2e/reconnect_replay.sh`
  (:575); it has no probation gate and no such script. `ci:` ⇒ carry forward.
  Depends on the e2e script introduced by A1; the re-implementation lands the
  script and the gate together.
- **A3 `e710925` — port.** Introduces `m_http_auth_deadline_ms` plus
  `kHttpAuthorizationDeadlineMs` / `kHttpRequestTimeoutSeconds`, a `set_max_timeout`
  ceiling on the httplib client, fail-closed handling when a gate is configured
  but no request is in flight, and `on_connect()` returning `SLS_OK` when no
  webhook URL is configured. None of those symbols exist anywhere in `a86dd8a`.
- **A4 `66ac24b` — drop.** `PendingPublisherConnection`,
  `m_pending_publisher_connections`, `finish_publisher_accept`, and
  `drive_pending_publisher_connections` are all absent from `a86dd8a`, so this is
  not upstream — but the subject is `refactor(auth)`, which rule 3 does not
  admit, and rule 5 therefore applies. It is a pure structural prerequisite of A5
  and A6: no behaviour of its own. Because the plan carries A5/A6 forward as
  re-implementations rather than cherry-picks (D2), the listener-owned admission
  struct is authored as part of those two rows and never as its own commit. This
  row is `drop` as a *commit*, not as a *mechanism* — the follow-up task that
  lands A5/A6 must create the equivalent state or A5/A6 will not compile.
- **A5 `93359e2` — port.** Replaces publisher takeover-at-accept with deferred,
  listener-owned admission: an accepted publisher socket is held (capped at
  `MAX_PENDING_PUBLISHER_CONNECTIONS = 1024`, deduplicated per
  `key_stream_name`) and is only entered into `m_map_publisher` / handed to a
  role worker after authorization succeeds, so concurrent stats and takeover
  logic can never observe a partially admitted role. Absent from `a86dd8a`.
  The port (`fcf0df4`) touches two files the legacy commit did not:
  `src/core/SLSListener.hpp` and `src/core/SLSListenerCore.cpp`. Those are
  A4's listener-owned admission state (`PendingPublisherConnection`,
  `m_pending_publisher_connections`, `finish_publisher_accept`,
  `drive_pending_publisher_connections`), authored inside this port exactly as
  the A4 rationale requires. A4 stays `drop` as a commit; its mechanism lives
  here.
- **A6 `cbe93da` — port.** Takes the listener mutex at the top of
  `CSLSListener::on_worker_tick()` and returns early when the listener socket is
  gone or invalid, serializing pending admission against teardown. Upstream's
  `on_worker_tick` (`src/core/SLSListenerHandler.cpp:1172`) takes no such lock
  and has no such guard.
- **A7 `5efa27e` — port.** Replaces a `stat()`-then-`open(O_WRONLY|O_CREAT)`
  time-of-check/time-of-use window with a single atomic
  `open(O_WRONLY|O_CREAT|O_EXCL)` plus `EEXIST` handling, and corrects two
  `fd <= 0` checks to `fd < 0` (fd `0` is a legal descriptor). Upstream still
  has both the `stat()` pre-check (`src/core/TSFileTimeReader.cpp:198`) and the
  non-exclusive create (`src/core/TSFileTimeReader.cpp:212`), so the defect is
  live upstream and the fix is not there.
- **A8-A18 — drop.** Eleven `refactor(...)`/`style(...)` "tidy-clean" commits: no
  behaviour change, only clang-tidy-driven const/reference/loop/declaration
  cleanups and formatting on fork-local source. The hard clone takes upstream's
  copy of every one of these files byte-identical (D11/D20), so there is nothing
  for a cleanup of the fork's own divergent copy to apply to. None of them matches
  a rule-2 or rule-3 subject.
- **A19 `ae229f9` — drop.** The PR-#22 merge commit. It carries no content beyond
  A1-A18, which are individually classified above.

## Section B — earlier explorer ledger (rows #1-#19, from draft D20)

| # | Item | Upstream evidence @ `a86dd8a` | Category | Disposition |
|---|------|-------------------------------|----------|-------------|
| B1 | Security remediation bundle (part 1) | `src/core/SLSManager.hpp:124-140` | security | already-upstream |
| B2 | Per-source-IP handshake `ConnRateLimiter` | none | security | drop |
| B3 | Security remediation bundle (part 2) | `src/core/SLSMapData.cpp:70-128` | security | already-upstream |
| B4 | Security remediation bundle (part 3) | `src/core/SLSRole.cpp:998-1007` | security | already-upstream |
| B5 | Audio-gap concealment filler | removed upstream in `47e3ac4` | feature | drop |
| B6 | Publisher stats | upstream `src/core/SLSManager.cpp` stats path | feature | already-upstream |
| B7 | Viewer replay / egress | upstream PR #16 | feature | already-upstream |
| B8 | Stock-libsrt compat probe (CI leg only) | none | ci | port |
| B9 | SLS receive profiles + L1-L3 mode table | none | feature | drop |
| B10 | Native CI matrix (CERALIVE-srt leg, ASan/UBSan/TSan, changed-line clang-format, baselined clang-tidy, fuzz smoke, coverage, API/reconnect E2E) | none | ci | port |
| B11 | Docker build-check (multi-arch, binary verification, Trivy, CycloneDX SBOM, advisory CodeQL) | none | ci | port |
| B12 | `publish-image.yml` + its contract scripts (retagged semver per D18) | none | ci | port |
| B13 | `scripts/check-srt-pin.sh` (4-site pin contract) | none | ci | port |
| B14 | Repository contract scripts (`check-action-refs.sh`, `check-tracked-workspace-evidence.sh`, `validate-image-release.sh`, `check-image-tags-unused.sh`, `check-image-publish-workflow.rb`, `test-image-publish-contracts.sh`) | none | ci | port |
| B15 | Fuzz CI policy | none | ci | port |
| B16 | Config / loopback E2E (`srt_loopback.sh`, multi-listener fixture) | none | ci | port |
| B17 | C++ RAII / concurrency cleanup | upstream `src/core/SLSLock.hpp` + role lifecycle | refactor | already-upstream |
| B18 | Fork documentation, part 1 (verbatim fork docs) | none | docs | drop |
| B19 | Fork documentation, part 2 (verbatim fork docs) | none | docs | drop |

Row count: 19.

### Section B notes

- **B2 `drop`, not `already-upstream`.** The per-source-IP handshake limiter
  never reached upstream, but SLS is deployed behind a protecting proxy, so every
  client presents the proxy's source address and the limiter would throttle
  legitimate traffic collectively — a regression, not a hardening.
- **B5 `drop`.** Upstream deliberately removed gap concealment in `47e3ac4`:
  concealment moves to an OBS media-source plugin on the playback side and the
  server relays the TS opaquely again. Rule 4 also excludes it outright.
- **B9 `drop`.** Rule 4: the receive-profile table and its L1-L3 tiers are
  explicitly out of scope for the new base.
- **B8 `port` is narrow.** Only the CI leg that proves SLS still builds against
  stock Haivision libsrt is carried; no source-level fallbacks, because the SLS
  source stays byte-identical to upstream. What makes it compile is the compat
  enumerator in the CERALIVE `srt` fork, not a change here.

## Section C — `src/` commits on `main` that are not a Section-A port

Every commit in `a86dd8a..main` that touches `src/` and is **not** one of the
five Section-A ports (`b294de0`, `80f5ff4`, `fcf0df4`, `6fb21f7`, `7bfdbe8`).
Four are `port(sls):` follow-ups that restore a CERALIVE-`master` detail the
first port dropped, or answer a clang-tidy/clang-analyzer finding the port
brought into the diff gate's scope; two are whitespace-only `style(core):`
commits for the changed-lines clang-format gate. C7 fixes publisher stats, C8 the end of a publisher's stream, C9 a worker that froze. C10 adds reader byte totals. C11 handles callers queued before registration. C15 covers PID files and exit status. C16 covers standalone client file I/O. None of them has a legacy row
because none of them corresponds to a single legacy commit.

| # | `main` SHA | Subject | Files | Category | Disposition |
|---|------------|---------|-------|----------|-------------|
| C1 | `29a1299` | `port(sls): fix(auth): start first-media probation at authorization` | `src/core/SLSRole.cpp`, `src/core/sls_idle.hpp`, `tests/test_idle.cpp` | fix(auth) | port |
| C2 | `3e2b0c8` | `port(sls): fix(http): widen the max-timeout multiplication before conversion` | `src/core/AsyncHttpClient.cpp` | fix(http) | port |
| C3 | `78ae705` | `port(sls): style(core): use nullptr in the listener null checks` | `src/core/SLSListenerHandler.cpp` | style | port |
| C4 | `9dd6cdb` | `port(sls): fix(core): document the destructor VirtualCall suppression` | `src/core/SLSRole.cpp` | fix(core) | port |
| C5 | `acfb5e5` | `style(core): drop stray blank lines flagged by the clang-format gate` | `src/core/SLSRole.hpp`, `src/core/SLSRoleList.cpp` | style | style-only (whitespace) |
| C6 | `3c88a1c` | `style(core): join the prune_locked lambda brace for clang-format 14` | `src/core/SLSPlayerRegistry.cpp` | style | style-only (whitespace) |
| C7 | pending | `fix(stats): report publisher media progress and expire silent bitrate` | `src/core/SLSRole.cpp`, `src/core/SLSRole.hpp`, `src/core/SLSManager.cpp`, `src/core/SLSGroup.cpp`, `src/core/SLSGroup.hpp`, `src/core/SLSTimecode.cpp`, `src/core/SLSTimecode.hpp`, `src/srt-live-server.cpp` | fix(stats) | fork-only |
| C8 | pending | `fix(core): deliver held media after a publisher's goodbye` | `src/core/SLSPublisher.cpp`, `src/core/SLSPublisher.hpp`, `src/core/SLSRole.cpp`, `src/core/SLSRole.hpp`, `src/core/SLSListener.hpp`, `src/core/SLSListenerConfig.cpp`, `src/core/SLSListenerCore.cpp`, `src/core/SLSListenerHandler.cpp`, `src/core/SLSManager.cpp`, `src/core/SLSMapPublisher.cpp`, `src/core/SLSMapPublisher.hpp`, `src/core/SLSMapData.cpp`, `src/core/SLSMapData.hpp`, `src/core/SLSRoleList.cpp`, `src/core/constants.hpp`, `src/srt-live-server.cpp` | fix(core) | fork-only |
| C9 | pending | `fix(core): never let a worker wait in accept or read` | `src/core/SLSSrt.cpp`, `src/core/SLSListenerHandler.cpp` | fix(core) | fork-only |
| C10 | pending | `feat(metering): report sent and retransmitted bytes per reader` | `src/core/SLSRole.cpp`, `src/core/SLSPlayerRegistry.cpp`, `src/core/SLSPlayerRegistry.hpp`, `src/core/SLSManager.cpp` | feat(metering) | fork-only |
| C11 | pending | `fix(core): accept callers queued before listener registration` | `src/core/SLSListener.hpp`, `src/core/SLSListenerHandler.cpp`, `src/core/SLSListenerCore.cpp`, `src/core/SLSListenerAuth.cpp`, `src/core/SLSManager.cpp`, `src/core/SLSLog.cpp`, `src/core/conf.cpp`, `src/core/sls_sid.cpp`, `src/core/sls_sid.hpp` | fix(core) | fork-only |
| C12 | pending | `fix(core): install stream ID checks before listening` | `src/core/CMakeLists.txt`, `src/core/SLSListenerCore.cpp`, `src/core/SLSListenerConfig.cpp`, `src/core/SLSListenerHandler.cpp`, `src/core/SLSListener.hpp`, `src/core/SLSLog.cpp`, `src/core/SLSLog.hpp`, `src/core/SLSManager.cpp`, `src/core/SLSManager.hpp`, `src/core/SLSRole.cpp`, `src/core/SLSRole.hpp`, `src/core/auth_reject_cache.cpp` (deleted), `src/core/auth_reject_cache.hpp` (deleted), `src/core/sls_sid.cpp`, `src/core/sls_sid.hpp`, `src/sls.conf` | fix(core) | fork-only |
| C13 | pending | `fix(core): refuse publisher messages the server would cut` | `src/core/SLSRole.cpp`, `src/core/SLSLogRateLimiter.cpp`, `src/core/SLSLogRateLimiter.hpp` | fix(core) | fork-only |
| C14 | pending | `fix(client): record exactly the bytes received` | `src/core/SLSClient.cpp` | fix(client) | fork-only |
| C15 | pending | `fix(core): write complete PID files and report failed starts and reloads` | `src/core/common.cpp`, `src/srt-live-server.cpp` | fix(core) | fork-only |
| C16 | pending | `fix(client): finish recordings and validate timestamp caches` | `src/core/SLSClient.cpp`, `src/core/TSFileTimeReader.cpp`, `src/srt-live-client.cpp` | fix(client) | fork-only |

Row count: 16.

- **C16 (standalone client, D23, D25 and D32).** C14 already writes the
  received length. A shorter recording still kept old bytes, and a short
  write stopped it. Truncate once and finish interrupted and short writes.
  A7 prevented competing creates but exposed incomplete caches. Write a
  private file, close it and link it without replacing another writer's file.
  Compare existing records with the source and loop on the validated file.
  Pad the last one to six packets with null packets instead of losing them.
  Report file failures separately from EOF and intentional SIGINT.
  `tests/test_recording_file_io.cpp` injects write faults, checks one to
  fourteen packets, replaces a cache path and checks child exit codes.

- **C15 (owner approval, 2026-12-27 and 2026-12-28; reload rule, 2026-12-31).**
  The PID writer ignored short, interrupted and failed writes, and a reload kept
  writing the old path. A failed start or reload exited with status 0. A refused
  start deleted the existing file if it held the same number as its own process.
  Writes are now completed or cleaned up. A failed start, or a reload that
  cannot start the new listeners, exits with status 1. Only a file this process
  created is removed.
  A reload never stops the server over its PID file (owner decision). It creates
  the new file before it removes the old one. If it cannot create the new file,
  it logs one error with the path and the reason, applies the other new settings,
  keeps the old file and tries again on the next reload. If the old file is gone
  or cannot be removed, it uses the new one. Two paths to one directory entry
  count as the same file.
  `tests/test_pid_file_io.cpp` checks the file helpers with injected write and
  close errors. It also runs the server's entry point through startup, SIGHUP
  and SIGINT with scripted manager starts, without opening a listener.
- **C14 (owner approval, 2026-12-26).** `srt_client` read at most 1316
  bytes of a message and always wrote 1316 bytes, so a recording held
  unrelated bytes after a short message and lost the end of a long one.
  It now reads up to 1456 bytes and writes what it received. It ignored
  failed writes. Now it logs the failure and stops.
  `tests/test_client_recording.cpp` compares the file with one message of
  each size from one to seven TS packets and one of 1456 bytes, and
  records to `/dev/full` for the failure.
- **C13 (owner approval, 2026-12-26).** A 1316-byte receive buffer
  hid oversized messages: SRT returned a prefix that looked like seven
  complete TS packets. Publishers and pullers now read up to 1456 bytes
  and reject the whole message before counting or storing it if it exceeds
  1316 bytes or is not a multiple of 188. The size warning names the stream
  and has its own one-minute limit per stream. It replaces the error that
  every misaligned message logged before. Each limiter owns its cleanup
  counter so workers never update a shared counter under different locks.
  On publisher ports, messages above 1452 bytes are dropped by the SRT
  library first: a dual-stack socket has room for 1500 minus 48 bytes. The
  server then closes the connection as silent and cannot log the size.
  Pulled streams are dialed over IPv4 and receive all 1456 bytes.
  `tests/test_dualstack_publisher.cpp` checks bytes, counters and warnings
  at 188, 1000, 1316, 1317 and 1456 bytes and on a reconnect.

- **C12.** The pinned libsrt refuses hooks installed after listen and reserves
  internal reject codes for itself. Register before listen and use application
  reason 1400 for malformed IDs on HSv5. If registration fails, warn and keep
  listening with post-accept validation. `tests/test_listener_fallback.cpp`
  covers startup and reload. Remove the unused publisher denial cache and its unit tests, keeping
  the old setting as a no-op. A denial can be temporary. Authorization stays
  after accept. `tests/test_listener_handshake.cpp` covers both listener roles.
  `tests/e2e/log_resilience.sh` drives worker refusals with an unknown app
  and checks the combined peer and libsrt log budget with malformed IDs.
  It checks that SIGTERM reports both peers before the first deadline
  and does not repeat a summary already sent by the watchdog.
  `tests/test_log_pipeline.cpp` checks that backlog and other rejection
  warnings still reach the log when malformed IDs exhaust the budget.
  `tests/test_refusal_budget.cpp` checks that the full authorization burst
  remains available after a flood of all three malformed ID warnings.

- **C11.** At startup and after a configuration reload, a new listener can
  receive callers before its worker registers with epoll. The pinned libsrt
  does not replay their notifications. On a live listener the worker makes
  at most one extra nonblocking accept per tick until an accept reports
  `SRT_EASYNCRCV` (nothing pending). Normal epoll handling continues.
  `SRT_ESCLOSED` can mean a caller disappeared after removal from the queue.
  That error and admission refusals do not stop the checks. This bounds work
  per tick, not the number of ticks or the time to admission. The log handler
  forwards only the pinned fork's empty-queue diagnostic at debug instead
  of error. Recheck that text on a pin change (`tests/test_log_pipeline.cpp`).
  `tests/test_worker_never_waits.cpp` waits for a fresh server notification
  per viewer before worker registration at startup and on a replacement
  listener. A separate case closes one real accepted socket and simulates
  `SRT_ESCLOSED` to check admission of the remaining viewer. It does not
  force the race inside libsrt or exercise a live reload signal.
  The same suite fills the only worker slot with the listener and checks
  that a queued publisher removes itself before its map is cleared. It
  also holds a key lookup open across stop and reload. The listener closes
  these sockets under its lock because they have no player role yet. The
  later `on_event_url` handoff on reload is unchanged.

- **C10.** Player rates and packet counts cannot tell how many bytes a reader
  used. The worker samples cumulative SRT bytes into the session snapshot.
  `tests/test_player_registry.cpp` checks independent 64-bit totals and
  `tests/e2e/stats_snapshot.sh` checks both GET shapes and progress across reset.
  The pinned SRT `BytesPackets::bytesWithHdr` uses a 32-bit packet count
  with a 64-bit payload count. Each wrap drops 44 bytes per packet for
  the preceding 2^32 packets. The worker restores that header contribution
  independently for sent and retransmitted data. This assumes fewer than
  2^32 packets between successful samples. Recheck the compensation on an
  SRT pin change. `tests/test_reader_bytes.cpp` drives both wraps.

- **C7.** The receive callback cannot update bitrate during silence. At readout,
  expire the sample after one interval and report cumulative media bytes even
  on reset. `tests/test_dualstack_publisher.cpp` checks a connected publisher
  before media, during delivery, through silence, on resumption and across a
  same-key reconnect. `tests/test_thread_races.cpp` covers monotonic expiry,
  posted rates, backlog duration and concurrent reads.
  The publisher also reports cumulative first-slice observations in HTTP stats.
  `tests/test_timecode.cpp` covers picture detection without timecode SEI.
  HTTP stats include the incoming packet total from the same successful SRT
  reading. The publisher loopback test checks that the total survives a reset.
- **C8 (owner request, 2026-12-26).** A goodbye closed the publisher at once and
  threw away what SRT held for the latency window. The publisher now drains:
  its worker tick reads each held packet when it is due, for at most the
  latency plus one second. libsrt sends no read events after a goodbye, which
  is why the tick does it. A replacement waits in the listener's pending list,
  connected, and then takes over the ring, so its first packets reach the
  viewers too. It waits no longer than its own latency plus 500 ms. Takeover
  of a publisher that is still connected is unchanged. `on_close` is still sent
  at the goodbye, also by a publisher that leaves while it waits: the platform
  admits a same-key reconnect by it. Four publishers per stream may wait; the
  next one takes the place of the oldest, which has always left by then. What
  bounds the memory is `publisher_held_media_max_mb`: each departed publisher
  can hold a full receive buffer, 48 MB, so the listener's tick adds up what
  libsrt still holds for all of them, on air and waiting, and over the limit
  drops the oldest session of the stream that holds most. That stream gets no
  new publisher for two seconds, because libsrt frees a closed connection that
  late and a flood would fill memory faster. The handoff list's 5 s limit counts from the
  handover, not from the connect, or it would drop whoever waited longer.
  `/disconnect` ends the waiting ones too, in every `server` block and every
  live generation, because one may only wait where another is on air. One whose
  `on_connect` verdict is open is ended when the verdict arrives, so the
  backend still gets its `on_close`. What is not recovered is media behind a
  packet that never arrived, because libsrt skips such a gap only while the
  connection is up, and media that libsrt itself drops: it frees a departed
  connection after 60 cleanup passes, and every closed socket in the process
  triggers one. Pullers do not drain.
  `tests/test_publisher_goodbye.cpp` covers it over real SRT sockets,
  `tests/e2e/reload_under_load.sh` covers `/disconnect` after a reload.
- **C9 (2026-12-26).** Listeners were blocking, so `srt_accept()` on an empty
  queue slept until the next caller, and every stream of that worker with it.
  libsrt reports a listener as ready with an empty queue in two cases: it queues
  a caller before it raises the event, so the server can accept in between, and
  it forgets a caller that leaves while it waits without taking the event back.
  `libsrt_setup()` now turns `SRTO_RCVSYN` off, and a listener that cannot do so
  does not start. Accepted sockets inherit the option, so publisher reads do not
  wait either; the empty read was already handled. Players and relays set it
  themselves. An empty accept takes the event back, so the worker does not spin.
  libsrt itself reports each one as an error (`no pending connection available at
  the moment`); see C11 for the server's debug classification.
  `tests/test_worker_never_waits.cpp` covers both ports and the
  publisher read over real SRT sockets.

- **C1 `29a1299`.** The A5/A6 ports carried the first-data probation window but
  not the authorization carve-out CERALIVE `master` had alongside it, so a
  webhook slower than the window consumed the whole budget and the publisher was
  reaped right after being published. Restores `master`'s shape:
  `sls_should_reap_role()` takes `authorization_pending` (`sls_idle.hpp`) and
  `check_http_passed()` rebases `m_invalid_begin_tm` when the gate opens
  (`SLSRole.cpp`); `tests/test_idle.cpp` pins it.
- **C2-C4.** One-file follow-ups to findings the ports put in the clang-tidy
  diff gate's scope (`bugprone-implicit-widening-of-multiplication-result`,
  `modernize-use-nullptr`, `clang-analyzer-optin.cplusplus.VirtualCall`). Each
  restores the exact spelling CERALIVE `master` already had.
- **C5-C6.** Whitespace only. `SLSRoleList.cpp` and `SLSPlayerRegistry.cpp` are
  otherwise untouched by any port; they enter the `src/` diff only through these
  two commits.

## Section D — relay pusher connection fix

| # | Change | Files | Category | Disposition |
|---|--------|-------|----------|-------------|
| D1 | `fix(core): wait for pusher connection before sending media` | `src/core/SLSPusher.cpp`, `tests/test_pusher_connect.cpp`, `tests/CMakeLists.txt`, `.github/workflows/ci.yml` | fix(core) | port |

D1 prevents an asynchronous caller from writing during `SRTS_CONNECTING`.
Only `SRTS_CONNECTED` enters the write handler; terminal states return an
error to the existing worker-owned close/reconnect lifecycle. The separate
doctest integration target gates the handshake, verifies exact delivered
bytes, and exercises timeout and rejection through manager reconnection.
No blocking connect, new timer, or permanent writable epoll arm is added.
The TSan lane builds the pinned libsrt itself with `-fsanitize=thread` and runs
this target unsuppressed. TSan does not observe synchronisation inside
uninstrumented code, so an ordinary libsrt hides its own atomic
socket-retirement handoff and the live-socket suite then reports `srt::CUDT`
destructor races that do not occur against the instrumented library. There is
no suppression file; the cache key and build are separate from the other
libsrt lanes.
This is a local fix merged in PR #25 at
`9bede7e2c8a2443e09b6fef9fe4014c7328d446a`, not a released upstream port.
The deliberate `3.1.1` patch selects a new immutable patch version and is
released: tag `v3.1.1`, image `ghcr.io/ceralive/irl-srt-server:3.1.1`, digest
`sha256:97c6857fd7bc897f5203f5077f6df7c266aef5659453ef15304be1503920c243`.
Upstream offers are not pursued, by the owner's decision on 2026-10-28.

### D2: stats POST interval

`src/srt-live-server.cpp` compares elapsed milliseconds with the configured
seconds converted to milliseconds. Both settings are required. An old POST
remains in flight across reloads. `SLSGroup.cpp` includes newly adopted roles
before the first periodic refresh and checks the atomic role state in
`SLSRole.hpp` at POST time. `tests/test_dualstack_publisher.cpp` checks
that a same-key reconnect leaves just the replacement in the posted rows.
`conf.cpp` and `conf.hpp` stage the new
tree before listener retirement. `common.cpp` and `SLSPushUrlValidator.cpp`
hold their configuration reference during concurrent reads.

`tests/e2e/stat_post_interval.sh` checks actual spacing, first payloads,
disabled and held requests, and live media through invalid reloads. The
preceding snapshot test waits for server exit before reusing its ports.

## Section E — fork-only player admission and logging

Owner-approved deviation (2026-11-06), on the condition that each change is a
proven improvement with no regression: "if irl-srt-server is and improvement
and doesnt introduce regressions but gains lets do it"; "SLS changes: Yes,
include both (Recommended)". These are CERALIVE features, not upstream ports:
upstream `a86dd8a` has none of the mechanisms (evidence `none` on every row),
and the fork does not offer them upstream. E8-E12 are the exceptions: defects
that are live upstream at `a86dd8a`, found by running the server itself under
the sanitizers and through reloads, carried as `port` rows. A future upstream sync touching these files needs a semantic merge and
must keep every Section E test green.

| # | Change | Files | Tests | Disposition |
|---|--------|-------|-------|-------------|
| E1 | Per-player disconnect. Process-unique player session ids (`sls_next_player_session_id`); `POST /disconnect-player?stream=&session=&boot_epoch=` matches stream and session together and flags the registry entry, and the owning worker (or listener) tears the player down; `session_id` in player `on_connect`/`on_close`; `sessionId` in `/stats` players. A per-process boot epoch (`sls_boot_epoch`) is `boot_epoch` in player hooks and `bootEpoch` in `/stats`, and a kick with another boot's epoch is a 404, since session ids restart at 1. | `SLSPlayerRegistry.{hpp,cpp}`, `SLSRole.{hpp,cpp}`, `SLSManager.{hpp,cpp}`, `SLSListenerHandler.cpp`, `srt-live-server.cpp` | `tests/test_player_registry.cpp`, `tests/test_dispatch.cpp`, `tests/e2e/player_admission.sh` (two readers on one UDP port; restart reusing a session id), `tests/fixtures/stats-shape.json` | fork-only |
| E2 | Manager lifetime across reload and shutdown. HTTP handlers use `shared_ptr` snapshots of every live generation (`SLSGenerationSet.hpp`) and that manager's own config generation; manager HTTP reads hold a shared lock that `stop()` takes exclusively; shutdown stops and joins the HTTP server first. `/disconnect` also reaches retiring generations, and `/stats` lists the players of every live generation. | `SLSGenerationSet.hpp`, `SLSManager.{hpp,cpp}`, `srt-live-server.cpp` | `tests/test_generation_set.cpp`, `tests/e2e/reload_under_load.sh` (debug and ASan lanes; run under TSan locally, see `docs/agents/ci-lanes.md`) | fork-only |
| E3 | Authorized-only `max_players_per_stream`. A player waiting for `on_event_url` is held by its listener, outside the workers, and admitted atomically against the limit when authorization resolves; pending caps per stream (default 64) and per peer IP (off by default; see the HARD RULES per-source-IP limiter rule), loopback exempt unless `player_pending_count_loopback`. Internal readers (a resolver `internal_class` whose `bound_peer` is the connection's own address, or loopback; the resolver lookup carries `remote_ip` and `remote_port`, and its answer is cached per key and peer) are classed before the caps and have their own pending budget; a reserved key's grant is bound to its peer, one pending grant per key and at most 4 per peer; a public player's authorization request runs on its own HTTP pool, so a pending public flood cannot delay internal readers' lookups and authorizations. A reload hands the players still waiting for their verdict to the workers in the same locked step that closes the listener (accepts take that lock too), keeping an internal reader's reserved worker slot; the workers finish their admission, and one not yet adopted (its peer may have left) has its verdict read in the backlog, which keeps a retired worker up until it is in, so each authorized one gets one `on_close`. | `SLSPlayerRegistry.{hpp,cpp}`, `SLSListener.hpp`, `SLSListenerAuth.cpp`, `SLSListenerConfig.cpp`, `SLSListenerCore.cpp`, `SLSListenerHandler.cpp`, `SLSPlayer.{hpp,cpp}`, `SLSRole.{hpp,cpp}`, `SLSRoleList.{hpp,cpp}`, `SLSGroup.cpp`, `SLSManager.cpp`, `AsyncHttpClient.{hpp,cpp}` | `tests/test_player_registry.cpp`, `tests/test_dispatch.cpp`, `tests/e2e/player_admission.sh`, `tests/e2e/reload_under_load.sh` | fork-only |
| E4 | `worker_reserved_connections`: worker slots unreserved players cannot take; the authorization webhook reserves a player with `{"reserved": true}`. | `SLSGroup.{hpp,cpp}`, `SLSRoleList.{hpp,cpp}`, `SLSPlayer.{hpp,cpp}`, `SLSRole.{hpp,cpp}`, `SLSManager.{hpp,cpp}` | `tests/test_dispatch.cpp`, `tests/e2e/player_admission.sh` | fork-only |
| E5 | In-process credential redaction in the root log sink, plus literal secrets from the loaded config. The connect lines of a player-key streamid no longer print the key. | `SLSLogRedact.{hpp,cpp}`, `SLSLogSink.hpp`, `SLSLog.cpp`, `SLSManager.cpp`, `SLSListenerHandler.cpp` | `tests/test_log_redact.cpp`, `tests/test_log_pipeline.cpp`, `tests/e2e/log_scan.sh` (every level) | fork-only |
| E6 | Non-blocking logging: async loggers with overrun-oldest queues, a separate security queue, exact security-event counters, stall detection, `/stats` `logging`. `SLS_MALFORMED_ID_LOG` shares its budget with the two C12 library warnings, separate from `SLS_REFUSAL_LOG`. The root sink's child list is copy-on-write, so a reload adding the log file never waits on a blocked write. libsrt's own lines go through the async loggers (`srt_setloghandler`): written to `std::cerr` they flushed the tied stdout from inside `srt_accept` under libsrt's global lock, and a blocked stdout froze the listener. Exit drains the queues for at most 2 s, then drops the rest and reports the count through a non-blocking write of at most 0.5 s, skipped for a regular-file stderr. | `SLSLog.{hpp,cpp}`, `SLSLogSink.hpp`, `SLSSrt.cpp`, `SLSRole.cpp`, `SLSListenerAuth.cpp`, `SLSListenerHandler.cpp`, `SLSManager.cpp`, `srt-live-server.cpp` | `tests/test_log_pipeline.cpp`, `tests/test_refusal_budget.cpp`, `tests/e2e/log_resilience.sh` | fork-only |
| E7 | `SIGPIPE` ignored, so a closed stdout no longer stops the server; a blocked stdout no longer hangs exit. | `srt-live-server.cpp` | `tests/e2e/log_resilience.sh` | fork-only |
| E8 | Typed release of the config tree. `sls_conf_release` deleted every node through `sls_conf_base_t *`: a new-delete-type-mismatch that also skipped the `std::vector` members' destructors, so every ASan server shutdown aborted. Each block now registers a `destroy_fn` that deletes through its concrete type. | `conf.hpp`, `conf.cpp` | `tests/test_conf_release.cpp`; the ASan legs of the Section E E2E scripts | port |
| E9 | Retiring a reloaded manager's workers. `CSLSManager::check_invalid` cached `end()` before erasing, so when two workers had exited by the same pass the second was deleted twice and `erase()` ran on `end()`; `reload_under_load.sh` aborted with "double free or corruption". The loop is now `sls_retire_exited`. | `SLSManager.hpp`, `SLSManager.cpp` | `tests/test_worker_retire.cpp`, `tests/e2e/reload_under_load.sh` | port |
| E10 | `CSLSEpollThread::work` logged `m_th_id` while the starting thread was still storing it, a data race the TSan E2E legs report; it now logs `pthread_self()`. | `SLSEpollThread.cpp` | `tests/test_thread_races.cpp` (fails on the TSan ctest leg); local TSan runs of the Section E E2E scripts | port |
| E11 | Cross-thread reads the server E2Es report under TSan: `m_kbitrate` and `m_state` are atomic (read by `/stats` and by a worker while the main thread uninits listeners); `get_statistics` and socket deletion share a mutex, since `/stats` read a publisher's `m_srt` while its worker deleted it; `sls_gettime_fmt` uses `localtime_r`, with `tzset()` once before any thread starts; `CSLSGroup::m_reload` is atomic, since the main thread sets it on reload while the worker reads it every pass. | `SLSRole.hpp`, `SLSRole.cpp`, `common.cpp`, `srt-live-server.cpp`, `SLSGroup.{hpp,cpp}` | `tests/test_thread_races.cpp` (fails on the TSan ctest leg); local TSan runs of the Section E E2E scripts | port |
| E12 | Omitted player-key directives read 0, because `create_conf()` zeroes the server block: the length bounds then refused every key, `player_key_rate_limit_requests` refused every validation request and `player_key_auth_timeout` failed every lookup. `sls_player_key_settings` gives each omitted directive its documented default. | `SLSListener.hpp`, `SLSListenerConfig.cpp` | `tests/test_player_key_conf.cpp`; `tests/e2e/player_admission.sh` phase 5, whose config omits them | port |
| E13 | Share 15 detailed lines with the C12 library warnings. For intervals with suppressed details and server refusals, queue one warning every 10 seconds or at graceful exit. Count only server refusals. List counts for the first eight addresses and the most frequent IP. On overflow keep those counts but replace the ranking with the number of unlisted refusals and the last IP seen. | `SLSLog.{hpp,cpp}`, `SLSListenerHandler.cpp`, `sls_sid.cpp` | `tests/test_refusal_budget.cpp`, `tests/e2e/log_resilience.sh` | fork-only |

Row count: 13. `src/core/CMakeLists.txt` lists the new sources.

The original Section E changes (E1 through E12) merged in PR #28 at `b6b1ad87f8d7354cb60e06d22fc7d43240f558a2`. The
`3.2.0` minor version ships it and is released: tag `v3.2.0`, image
`ghcr.io/ceralive/irl-srt-server:3.2.0`, digest
`sha256:294af2a31d296b8b94c65c1fa58b2ac0cc02eac49d9fb61dc14f65b5b663ade5`.

## Exact-set check — `src/` diff vs the recorded port touch set

`git diff --name-only a86dd8abd3659baea8ca8315bb4842410d4bc292..HEAD -- src/`
lists fifty-four files. The union of the `Port @ main`
column over the Section-A `port` rows plus the `Files` columns over Sections
C, D and E, restricted to `src/`, is the same fifty-four:

| File | Recorded by |
|------|-------------|
| `src/core/AsyncHttpClient.cpp` | A3, C2, E3 |
| `src/core/AsyncHttpClient.hpp` | E3 |
| `src/core/CMakeLists.txt` | C12, E (new sources) |
| `src/core/SLSClient.cpp` | C14, C16 |
| `src/core/SLSEpollThread.cpp` | E10 |
| `src/core/SLSGenerationSet.hpp` | E2 |
| `src/core/SLSGroup.cpp` | C7, D2, E3, E4, E11 |
| `src/core/SLSGroup.hpp` | C7, E4, E11 |
| `src/core/SLSListener.hpp` | A5, C8, C11, C12, E3, E12 |
| `src/core/SLSListenerAuth.cpp` | C11, E3, E6 |
| `src/core/SLSListenerConfig.cpp` | C8, C12, E3, E12 |
| `src/core/SLSListenerCore.cpp` | A5, C8, C11, C12, E3 |
| `src/core/SLSListenerHandler.cpp` | A3, A5, A6, C3, C8, C9, C11, C12, E1, E3, E5, E6, E13 |
| `src/core/SLSLog.cpp` | C11, C12, E5, E6, E13 |
| `src/core/SLSLog.hpp` | C12, E6, E13 |
| `src/core/SLSLogRateLimiter.cpp` | C13 |
| `src/core/SLSLogRateLimiter.hpp` | C13 |
| `src/core/SLSLogRedact.cpp` | E5 |
| `src/core/SLSLogRedact.hpp` | E5 |
| `src/core/SLSLogSink.hpp` | E5, E6 |
| `src/core/SLSManager.cpp` | C7, C8, C10, C11, C12, E1, E2, E3, E4, E5, E6, E9 |
| `src/core/SLSManager.hpp` | C12, E1, E2, E4, E9 |
| `src/core/SLSMapData.cpp` | C8 |
| `src/core/SLSMapData.hpp` | C8 |
| `src/core/SLSMapPublisher.cpp` | C8 |
| `src/core/SLSMapPublisher.hpp` | C8 |
| `src/core/SLSPlayer.cpp` | E3, E4 |
| `src/core/SLSPlayer.hpp` | E3, E4 |
| `src/core/SLSPlayerRegistry.cpp` | C6, C10, E1, E3 |
| `src/core/SLSPlayerRegistry.hpp` | C10, E1, E3 |
| `src/core/SLSPublisher.cpp` | A1, A3, C8 |
| `src/core/SLSPublisher.hpp` | A1, C8 |
| `src/core/SLSPushUrlValidator.cpp` | D2 |
| `src/core/SLSPusher.cpp` | D1 |
| `src/core/SLSRole.cpp` | A3, C1, C4, C7, C8, C10, C12, C13, E1, E3, E4, E6, E11 |
| `src/core/SLSRole.hpp` | A3, C5, C7, C8, C12, D2, E1, E3, E4, E11 |
| `src/core/SLSRoleList.cpp` | C5, C8, E3, E4 |
| `src/core/SLSRoleList.hpp` | E3, E4 |
| `src/core/SLSSrt.cpp` | C9, E6 |
| `src/core/SLSTimecode.cpp` | C7 |
| `src/core/SLSTimecode.hpp` | C7 |
| `src/core/TSFileTimeReader.cpp` | A7, C16 |
| `src/core/auth_reject_cache.cpp` | C12 |
| `src/core/auth_reject_cache.hpp` | C12 |
| `src/core/common.cpp` | C15, D2, E11 |
| `src/core/conf.cpp` | C11, D2, E8 |
| `src/core/conf.hpp` | D2, E8 |
| `src/core/constants.hpp` | C8 |
| `src/core/sls_idle.hpp` | C1 |
| `src/core/sls_sid.cpp` | C11, C12, E13 |
| `src/core/sls_sid.hpp` | C11, C12 |
| `src/sls.conf` | C12 |
| `src/srt-live-client.cpp` | C16 |
| `src/srt-live-server.cpp` | C7, C8, C15, D2, E1, E2, E6, E7, E11 |

Neither side lists a file the other does not. When a new `src/` commit lands on
`main`, add it to Section A's `Port @ main` column (if it re-implements a legacy
row), to Section E (if it extends a fork-only feature) or to Section C
(otherwise) so this table stays exact.

## Roll-up

| Disposition | Section A | Section B | Total |
|-------------|-----------|-----------|-------|
| `port` | 6 | 8 | 14 |
| `drop` | 13 | 5 | 18 |
| `already-upstream` | 0 | 6 | 6 |
| **Total rows** | **19** | **19** | **38** |

Section C is outside the roll-up: it records commits on `main`, not
classification verdicts over the legacy history.

Every Section-A `port` row has a `fix(auth)`, `fix(core)`, or `ci:` subject and
upstream evidence `none`. No row whose subject or item text names the receive
profiles, the mode table, or audio-gap concealment is carried forward.

Sections A and B are classification only; nothing from either was applied to the
tree by the change that introduced this file. The `Port @ main` column and
Section C were added after the ports landed, to describe what they touched.
