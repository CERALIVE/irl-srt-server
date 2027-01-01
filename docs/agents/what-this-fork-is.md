<!-- Moved verbatim from AGENTS.md on 2026-10-05 by lean-rules-docs-landing-latam -->

## WHAT THIS FORK IS

- **Server source follows upstream with ledgered fixes.** The hard-fork base is
  `a86dd8abd3659baea8ca8315bb4842410d4bc292` ("feat(core): list each stream's players in
  /stats and fix max_players"); that is also the last-merged upstream SHA, and the next
  sync's merge base is computed from it. `git diff --stat <base>..HEAD -- src/` must print nothing
  beyond the ledgered rows (see below). Fork changes include the C7 publisher stats fix, the C8 publisher goodbye fix, the C9 frozen worker fix, C10 reader byte totals, the C11 listener backlog fix, the C13 message size check on publisher and puller inputs, the C14 client recording fix, the C15 PID file and exit status fix, the C16 standalone client file fix and the
  owner-approved, fork-only player admission and logging changes of ledger Section E
  (2026-11-06); they are never offered upstream.
- **What CERALIVE owns:** the libsrt pin (`Dockerfile`, `.github/workflows/ci.yml`), the CI/CD
  layer (`ci.yml`, `build-check.yml`, `publish-image.yml`), the repository contract scripts
  under `scripts/`, a small set of security-class `fix(auth)`/`fix(core)` ports, the Section E
  player admission and logging changes, and these docs.
- **Version follows upstream unless deliberately patched.**
  `project(srt-live-server VERSION 3.2.0)` in `CMakeLists.txt` is the
  CERALIVE minor release for the Section E player admission and logging
  changes, published on 2026-11-07 as `ghcr.io/ceralive/irl-srt-server:3.2.0`
  with git tag `v3.2.0`; the previous baseline was `3.1.1`. The image tag
  equals PROJECT_VERSION and the git tag is `v<PROJECT_VERSION>`, created only
  after signed-image verification. Semver, never CalVer.
- **Consumers:** `ceralive-platform` pulls `ghcr.io/ceralive/irl-srt-server:<PROJECT_VERSION>`
  by digest. The bonded uplink arrives through `srtla_rec` (CERALIVE/srtla) on
  `listen_publisher_srtla`; direct SRT publishers use `listen_publisher`.

