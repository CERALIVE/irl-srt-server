# Configuration reference

This document catalogs the configuration directives that the IRL fork of `srt-live-server` adds on top of the upstream SLS project, plus the base directives whose behavior changed in this fork. The canonical example with inline comments is `src/sls.conf`.

For directives inherited unchanged from upstream SLS see the upstream wiki at `https://github.com/rstular/srt-live-server/wiki/Directives`. Feature deep dives live in [`BITRATE_LIMITING.md`](BITRATE_LIMITING.md) and [`PLAYER_KEY_IMPLEMENTATION.md`](PLAYER_KEY_IMPLEMENTATION.md). This file links to those rather than restating them.

## Conventions

- Directives live in one of three scopes: `srt { }` (global), `srt { server { } }` (per server), or `srt { server { app { } } }` (per app).
- Boolean values accept `true` / `false` or `1` / `0`. Strings may be optionally wrapped in single or double quotes; the quotes are stripped at parse time.
- Time values are in the unit the directive name implies (`_ms` suffix for milliseconds, `_timeout` is usually seconds unless otherwise noted, see the per directive entry).
- `-1` is the conventional "unlimited" sentinel for counted limits.

## Global scope (`srt { ... }`)

### Server runtime

| Directive | Type | Default | Notes |
|---|---|---|---|
| `worker_threads` | int | `1` | Worker threads handling SRT connections. Bump for many concurrent streams (more than 5). |
| `worker_connections` | int | `300` | Max concurrent SRT connections per worker. |
| `worker_reserved_connections` | int | `0` (none) | Worker slots held back from unreserved players. A player is reserved when its `on_event_url` authorization answers 200 with `{"reserved": true}`; publishers and listeners may always use the reserved slots. Unreserved players are dispatched only while a worker has more than this many free slots, so ordinary readers cannot fill the capacity hosted or internal readers need. Must be below `worker_connections` (otherwise ignored with a warning). Only meaningful with `on_event_url`: without it no player is reserved. |
| `pidfile` | path | `/tmp/sls/sls_server.pid` | PID file path; created on start, moved on reload, removed on stop. See [PID file and exit status](#pid-file-and-exit-status). |
| `user` | string | (unset) | Drop privileges to this user after binding. Only applies when started as root, otherwise ignored with a warning. |
| `group` | string | user's primary group | Drop privileges to this group. Pairs with `user`. |

#### PID file and exit status

The server exits with status 0 after a normal stop and 1 after a failed start. It also exits with 1 when a reload has closed the old listeners but cannot start the new ones. An invalid command line and the `-s` commands still exit with 0, even when they fail.

- **Start:** if the PID file already exists, the server refuses to start and leaves the file alone. A crash leaves the file behind, so delete it once you know the old process is gone.
- **Reload:** if `pidfile` changed, the server creates the new file and then removes the old one. If the new file already exists or cannot be written, the server keeps running with the old file and logs one error with the path and the reason. The other new settings still apply. Keep using the old path until you fix the problem and reload again.
- **Old file after a reload:** if the old file cannot be removed, or no longer holds this server's process number, the server uses the new file, leaves the old one in place and logs its path.
- **Containers:** a restarted container keeps its files, so after a crash every restart is refused until the PID file is deleted. Mount a `tmpfs` on the PID file's directory to start each run without it.

### HTTP stats and control API

| Directive | Type | Default | Notes |
|---|---|---|---|
| `http_port` | int | `8181` | Port for the HTTP stats / control API. Exposes `/stats`, `/healthz`, and the disconnect endpoints. |
| `cors_header` | string | `*` | Value sent in `Access-Control-Allow-Origin`. Restrict to a specific domain for production. |
| `api_keys` | string list | (unset) | Comma separated API keys. Clients pass one in `Authorization: <key>` to use the control endpoints without the `?publisher=` query. Compared in constant time. |
| `stat_post_url` | url | (unset) | Destination for stats JSON. Both URL and interval are required. Removing either on reload stops new POSTs. |
| `stat_post_interval` | int (seconds) | (unset) | Seconds between stats POSTs (1 to 60). The example sets `1`; omission keeps posting off. Explicit `0` and out-of-range values are invalid. |

Startup and a successful reload start a new interval. Workers collect stats when they adopt roles, so the first POST need not wait for a second interval. Each POST excludes closed connections, even if a replacement joined before the next refresh. A connected but silent publisher stays listed with `kbitrate` zero after one second.

A request already in flight finishes before another can start, even across reloads. If the new file fails to parse, the server keeps its current configuration and connections.

#### Publisher activity

`GET /stats` and `GET /stats?publisher=<key>` expose these fields under `publishers[<key>]`:

- `connectionId` is a positive integer unique within the server process. It survives stats resets and changes on every new publisher connection, even if the stream key and uptime look identical. Use it with the top-level `bootEpoch` because IDs can repeat after a server restart. It is not a player `sessionId`.
- `pktRecvTotal` counts received SRT data packets, including retransmissions, since this connection opened. It survives `?reset`. Unlike this total, `pktRcvRetrans` and `pktRcvDrop` cover the interval since the last reset. Compare plain reads on the same connection. An older server or an unavailable socket can omit the total. Missing means unknown.
- `mediaBytesReceived` is a cumulative 64-bit unsigned JSON number. It starts at zero for each new publisher connection and counts MPEG-TS payload bytes from authorized messages of one to seven whole 188-byte packets (1316 bytes maximum), before bitrate enforcement. It excludes transport headers and does not count packets again just because SRT retransmitted them. `?reset` does not clear it.
- `videoPicturesReceived` is an optional cumulative number on the same reads and connection. It survives `?reset` and needs no `timecode_sei`. It counts Annex B first slices on the first H.264 or HEVC track of the first program, not whole or decoded frames. Missing means unknown, including before the first picture and when the selected track disappears. Use only within one `bootEpoch` and `connectionId`. The scanner expects single-packet program tables, a complete PES header in the start packet and ordinary progressive video. Lost headers or slices can cause undercounts.
- `bitrate` is integer kbps. It starts at zero and returns to zero after one full sampling interval (1,000 ms) without a media read. The same rule applies to publisher `kbitrate` sent to `stat_post_url`. Both use a monotonic clock, so a wall clock adjustment cannot prolong a sample. This does not disconnect the publisher.
- `maxReaderBacklogMs` estimates peak reader lag using the last sampled rate even during silence. It stays zero if no usable rate is available.
- `players[].byteSentTotal` counts SRT data bytes sent to that reader, including packet headers and retransmissions. `players[].byteRetransTotal` counts the retransmitted subset. Do not add the two or infer bytes from `pktRetransTotal`.

Both reader totals are unsigned 64-bit JSON numbers. They start at zero per player session and refresh about once a second while the worker handles the player. A failed socket read leaves the last sample intact. `?reset` does not clear them. Compare samples by `bootEpoch`, publisher key and `sessionId`, not by array position or publisher `connectionId`. A new reader starts a new baseline. Missing fields or an absent reader are not a zero sample.

**After silence:** The first new media read advances `mediaBytesReceived` immediately, but the first rate sample includes the quiet period. With continuous delivery, `bitrate` and posted `kbitrate` can stay near zero for up to one more second. Samples update only on media reads, so sparse traffic can take longer. During recovery, `maxReaderBacklogMs` uses that new sample, not the pre-pause rate. A small positive rate can make the estimate unusually large. If the rate rounds down to zero, the estimate is zero even when `maxReaderBacklogBytes` is positive.

Compare fresh reads from the same connection. Establish a new baseline on reconnect or counter decrease. A flat counter means no new payload, not necessarily a closed socket. A rising counter cannot tell whether the picture is frozen.

`mbpsRecvRate` measures transport traffic including headers and retransmissions since the last reset or connection start. An authorized `?reset` returns the sample and clears shared interval statistics, including loss, drops, viewer backpressure and backlog. Use plain `/stats` for media progress without affecting other readers.

#### When a publisher disconnects

SRT holds received media for the negotiated latency before a viewer may have it. After a publisher disconnects, the server passes that media on at the normal pace and then drops the stream.

- `on_close` is sent when the publisher disconnects, not when its media has played out. This also holds for a publisher that disconnects while it still waits for the previous one.
- Until then the publisher stays in `/stats` under its `connectionId`, with its transport fields at zero.
- This ends at the latest one second after the latency window. Media that is still not due by then is dropped. For one that left while it waited, the time starts when its turn comes.
- All departed publishers together may hold `publisher_held_media_max_mb` of memory. In normal use they stay far below it.
- A new publisher for the same stream is accepted at once and stays connected. It appears in `/stats` when the old one is done. Viewers keep their connection and read on without a gap in the data.
- If the new publisher uses a shorter latency, it does not wait for the old one. The rest of the old media is dropped 500 ms after its own first media can be due.
- One that disconnects again while it waits keeps its place until its media has played out. At most four publishers of one stream can wait on a port at a time. The next one takes the place of the oldest, whose media is dropped. While one that waits is still connected, further publishers are refused.
- `POST /disconnect` still ends the stream immediately, together with every publisher that waits for it.

A publisher that is still connected keeps its stream as before.

#### Control endpoints

- `GET /stats` lists each player of a publisher with a `sessionId`: a positive integer, unique for the life of the process (it survives `SIGHUP` reloads and two sessions sharing one peer `ip:port` get different ids). Session ids start again at 1 when the process restarts, so every successful response also carries a top level `bootEpoch`: 16 lowercase hex characters drawn from the CSPRNG at startup, unchanged by reloads and different on every start. A player is identified by `bootEpoch`, its stream and its `sessionId` together. The players of every live configuration generation are listed: readers that keep playing in a manager retired by a reload stay under their stream, with their session ids, until they leave. An authorized response also carries a top level `logging` object, so the log pipeline can be monitored even when log lines are dropped: `droppedMessages` and `securityDroppedMessages` (lines lost to queue overrun), `suppressedRefusals` (refusal lines over either budget), `sinkStalled` (a log write has been blocked for at least 1 s right now), `sinkStallEvents`, and `securityEvents` with exact `authRefusals`, `admissionRefusals`, `kicks` and `adminDisconnects` counts.
- `POST /disconnect-player` kicks exactly one player. Parameters (query or form): `stream`, the publisher map key as listed in `/stats`; `session`, the player's `sessionId` (also sent to `on_event_url` as `session_id`); and `boot_epoch`, the `bootEpoch` of the process that issued the session (also sent to `on_event_url` as `boot_epoch`). Stream and session must match the same live player, and `boot_epoch` must be this process's, so a delayed kick from before a restart never closes the session that reused its number. Requires `Authorization: <api key>`. Answers 200 when the kick is queued (the player's own worker closes it within a few tens of milliseconds and `on_close` follows), 400 for a missing, repeated or malformed parameter (`session` must be 1 to 20 decimal digits, not 0; `boot_epoch` must be 16 lowercase hex characters), 401 without a valid key, 404 when no live player matches or `boot_epoch` belongs to another boot. It reaches players of managers still draining after a reload. Responses never echo the stream key. It is a separate route from `/disconnect`, so a request that drops a parameter can never kick a publisher.
- `POST /disconnect?stream=` (publisher kick) is unchanged, except that a publisher still served by a manager draining after a reload can now be kicked too. One call ends every publisher of that stream, in all `server` blocks and from before and after a reload.

### Logging

The fork ships a redesigned logging system designed to keep log volume sane on IRL setups where players and OBS reconnect frequently. The per category levels and the rate limiter together let an operator silence noisy subsystems without losing real errors.

| Directive | Type | Default | Notes |
|---|---|---|---|
| `log_file` | path | `logs/srt_server.log` | Log file path. |
| `log_level` | enum | `info` | Global log level (`trace`, `debug`, `info`, `warn`, `error`). |
| `log_format` | enum | `text` | `text` or `json`. JSON is useful for log aggregators. |
| `log_rate_limit_enabled` | bool | `1` | Enable per event rate limiting. |
| `log_rate_limit_window` | int (seconds) | `60` | Time window for the rate limit threshold. |
| `log_rate_limit_threshold` | int | `5` | Log every Nth occurrence of a repeated event. |
| `log_summary_enabled` | bool | `1` | Emit periodic operational summary (active publishers / players, connect counts, errors). |
| `log_summary_interval` | int (seconds) | `60` | Summary cadence. |
| `log_session_ids` | bool | `1` | Tag log lines with a short connection id like `[connection:a3f2]` for grep based correlation. |
| `log_level_connection` | enum | inherits `log_level` | Publisher / player connect and disconnect events. |
| `log_level_listener` | enum | inherits `log_level` | Listener lifecycle, accepts. |
| `log_level_stream` | enum | inherits `log_level` | Stream lifecycle (publishers). |
| `log_level_data` | enum | inherits `log_level` | Data path / packet trace. Very verbose. |
| `log_level_relay` | enum | inherits `log_level` | Puller and pusher operations. |
| `log_level_http` | enum | inherits `log_level` | HTTP API and webhooks. |
| `log_level_auth` | enum | inherits `log_level` | Authentication, player keys. |
| `log_level_system` | enum | inherits `log_level` | Startup, shutdown, config reload. |

#### Redaction and non blocking output

Every log line passes through one redacting sink before it reaches stdout or `log_file`, so credentials never leave the process, whichever call site printed them: values of `k`, `key`, `player_key` and `token` query parameters (also URL encoded), the value after the `cl_live_`, `cl_out_`, `hob_`, `pvw_`, `sbr_`, `opush_` and `ipush_` prefixes, the `play/r/<credential>` reader slot, the `/admission/<secret>` and `/sls/player-key/<secret>` path segments, quoted values after a word ending in `key`, and, as literals, the configured `on_event_url`, `player_key_auth_url` and `stat_post_url` paths, `api_keys` and `srt_passphrase`. Relay ids, app and stream names and peer addresses are kept.

Logging is asynchronous: lines are queued for background threads, and when a queue is full the oldest line is dropped and counted (`/stats` `logging.droppedMessages`). A stdout pipe nobody reads, a slow FIFO consumer or a hung disk therefore costs log lines, never media worker time. Security events (authorization and admission refusals, kicks, admin disconnects) use their own queue and are also counted exactly.

Malformed stream IDs have a separate process-wide budget of 15 detailed lines. A handshake refusal can use three lines: the server warning and two libsrt warnings. A full 10-second interval without a malformed ID restores the budget.

Every 10 seconds the watchdog queues one warning if the interval had malformed ID refusals and any details were suppressed. It runs even if no more callers arrive. On graceful shutdown the server queues any pending summary before disabling logging. The usual log level and queue limits still apply.

`refused` counts each server refusal once, including those logged in full. `peers` lists counts by address, ignoring ports, for the first eight distinct addresses in the interval. `top_ip` identifies the most frequent address. If more than eight addresses appear, the server keeps counting the first eight and replaces `top_ip` with `overflow_refusals` and `last_ip`. The former counts refusals from unlisted addresses, not distinct callers. The latter is the last address seen, listed or not.

Other refusals still allow 50 lines initially, then 20 lines/s, with a separate summary of suppressed lines every 10 seconds. `/stats` counts suppressed lines from both budgets together in `logging.suppressedRefusals`.

`SIGPIPE` is ignored, so a closed stdout does not stop the server. libsrt's own messages go through the same queues, as `[libsrt]` lines at SLS's `log_level` on SLS's sinks (stdout and `log_file`), instead of straight to stderr. At exit the queues get at most 2 s to drain; if a sink is still blocked, the remaining lines are dropped and their count is written to stderr if it takes the line within 0.5 s, through a non-blocking write, so exit takes at most 2.5 s past shutdown. A stderr that is a regular file gets no such line, since a non-blocking write cannot bound regular-file I/O. The operational queue holds 8192 lines; the `SLS_LOG_QUEUE_SIZE` environment variable (16 to 1048576) overrides it.

## Per server scope (`srt { server { ... } } }`)

### Listener ports

`listen_player`, `listen_publisher`, and `listen_publisher_srtla` each accept either a single port, a comma separated list, an inclusive range (`a-b`), or any mix. One SRT listener is created per port. SRTLA patches are enabled automatically on `listen_publisher_srtla` and disabled on `listen_publisher`.

| Directive | Type | Default | Notes |
|---|---|---|---|
| `listen_player` | port list | (required) | Player facing port(s). |
| `listen_publisher` | port list | (required for direct SRT publishers) | Direct SRT publisher port(s) (OBS, FFmpeg without SRTLA). |
| `listen_publisher_srtla` | port list | (required for SRTLA publishers) | SRTLA / bonded cellular publisher port(s) (used together with `srtla_rec`). |

### Latency and connection tuning

| Directive | Type | Default | Notes |
|---|---|---|---|
| `latency_min` | int (ms) | (per role default) | Minimum SRT latency for both publisher and player listeners. Floor enforced and warned when configured below the SRT default. |
| `latency_max` | int (ms) | (per role default) | Maximum latency for accepted connections. |
| `backlog` | int | `100` | Listen backlog for simultaneous connection attempts. |
| `idle_streams_timeout` | int (seconds) | `30` | Close streams idle for this long. `-1` disables. |
| `player_idle_streams_timeout` | int (seconds) | `0` (inherit `idle_streams_timeout`) | Idle timeout applied to player roles only. Set it higher than `idle_streams_timeout` so viewers ride out a publisher outage without being disconnected: when the publisher returns, surviving players re anchor at the live write head (with fresh PAT and PMT) instead of forcing every viewer client to reconnect. Publishers keep the shared `idle_streams_timeout`, so a dead publisher is still reaped promptly. `0` inherits `idle_streams_timeout`. `-1` disables the player idle reap entirely (viewers then only leave when their own socket dies or they disconnect). |
| `peer_idle_timeout` | int (ms) | `0` (libsrt default) | `SRTO_PEERIDLETIMEO` applied to every accepted socket. Bounds how long a peer may go silent (no data, no keepalive) before the link is declared broken. The belabox SRT fork raises the libsrt default so bonded cellular gaps do not kill healthy publishers; set a tighter value (for example `4000`) only when publishers reach SLS over a stable hop (a local `srtla_rec` terminating the bond). Avoid on direct bonded SRTLA listeners. |
| `publisher_first_data_grace` | int (ms) | `0` (built in `3000`) | First data probation for an accepted publisher. A connection that completes the SRT handshake, registers as a publisher, then never delivers a media packet (almost always a player or preview pointed at the ingest port, a valid stream key still authenticates) is reaped by `(negotiated latency + this grace)` instead of squatting the key for the full `idle_streams_timeout`. The latency term is required because SRT's TSBPD holds the first packet for the whole receive latency window, so a legitimate high latency encoder (Moblin around `3000`, Belabox `2000` to `3000`) surfaces its first byte only after that window. The grace covers RTT, encoder warmup, and TSBPD jitter on top of it. `0` applies the built in `3000`. `-1` disables probation. Works with the publisher takeover guard, which refuses a new connection for a key whose incumbent is actively delivering rather than evicting the live broadcaster. |
| `publisher_held_media_max_mb` | int (MB) | `0` (built in `256`) | Memory that publishers which have disconnected may hold together until their media has played out, counted per `server` block with 1500 bytes per packet. Over the limit, the stream that holds most loses its oldest session first, and further publishers of that stream are refused for two seconds, until SRT has freed the memory. Other streams keep their end and their reconnects. The default is enough for twelve streams of 20 Mbps that all end at once with a latency of 5000 ms. |

### Listener wide SRT encryption

These run during the SRT crypto handshake on every accepted connection (publishers and players). This is orthogonal to `player_key_auth_url`, which runs after the handshake on streamid lookup.

| Directive | Type | Default | Notes |
|---|---|---|---|
| `srt_passphrase` | string (10 to 79 bytes) | (unset, no encryption) | libsrt enforces this passphrase during the crypto handshake. Validated at listener start. |
| `srt_pbkeylen` | int (0, 16, 24, 32) | `0` (libsrt default, AES-128) | Key length in bytes. Validated at listener start. |

### Streamid routing

All ports require a stream ID such as `publish/live/feed` or
`#!::h=publish,sls_app=live,r=feed`. A bare ID can include a token such as
`publish/r/relay1?k=cl_live_example`. Use the bare form for tokens: the
structured parser skips fields containing a second `=`. Pass the decoded ID
to SRT, not literal percent escapes. When the listener hook detects a missing
or malformed ID in an SRT v5 handshake, it returns `SRT_REJX_BAD_REQUEST`
(1400) before any webhook runs. Packets rejected by SRT itself can fail
earlier. Direct, bonded, player and shared `listen` ports all check only
the format at this point. Authorization still runs after connection.
A publisher webhook denial closes that attempt without blocking a retry.

If SRT cannot install the handshake check at startup or on reload, the
server logs a warning with the port and keeps listening. On that port,
a malformed ID can complete the handshake, but the worker closes the
connection after accept, before authorization.

Each format refusal counts once in `/stats`. The warning gives the peer
address and port, not the ID. The warning, the two libsrt warnings for
reason 1400 and post-accept format refusals share the malformed ID budget.
They cannot spend the budget for authorization failures such as HTTP 403.
Other libsrt warnings, including a full listener backlog, use neither budget.
Behind SRTLA the peer is the bonding receiver, not the original device.

Unlike a close after connection, a handshake refusal can end a client's
reconnect attempts. Cerastream treats 1400 as permanent during
reconnect. SRTLA counts any handshake refusal as a failure, as it does a
shutdown before the first SRT ACK.

| Directive | Type | Default | Notes |
|---|---|---|---|
| `domain_player` | string | (required) | Domain segment used in the player streamid (`<domain_player>/<app>/<stream>`). |
| `domain_publisher` | string | (required) | Domain segment used in the publisher streamid. |
| `default_sid` | string | (unset) | Accepted for configuration compatibility. Does not replace a missing stream ID. |

The pair `domain_publisher` / `app_publisher` must not equal `domain_player` / `app_player` in the same server block.

### Webhooks

| Directive | Type | Default | Notes |
|---|---|---|---|
| `on_event_url` | url | (unset) | HTTP endpoint called on publisher and player connect / close. Callback shape: `?on_event=on_connect\|on_close&role_name=&srt_url=<stream_url>&remote_ip=&remote_port=`; player callbacks add `&session_id=<sessionId>&boot_epoch=<bootEpoch>`, the identity `/disconnect-player` takes (see Control endpoints). The publish auth response may include a `pushTargets` array that drives per publisher push destinations (see below). A player is held by its listener, unsent and outside any worker, until its `on_connect` call answers 200; the answer may carry `{"reserved": true}` (see `worker_reserved_connections`). A player refused at that point for the player limit gets `on_close`, because its `on_connect` was authorized. A `SIGHUP` reload does not drop a player still waiting for its answer: a worker of the retiring generation finishes its admission, and it gets exactly one `on_close` if it was authorized. |
| `auth_reject_cache_ttl` | int (0 to 3600) | ignored | Accepted for compatibility with existing configurations. Has no effect. |

### Pending players

With `on_event_url` set, an accepted player waits for its authorization. These caps bound the waiting players, since they never count against `max_players_per_stream`. A player over a cap is refused before any webhook call.

An internal reader is recognized before any of these caps: one whose player key the `player_key_auth_url` resolver answered with `"internal_class"` and a `"bound_peer"` equal to the connection's own address (a verified hosted or preview reader), and, unless `player_pending_count_loopback` is `1`, a loopback peer. Internal readers skip the per-stream and per-IP caps, and each listener keeps them a pending budget of their own (256 players) apart from the public one (1024), so a flood of public pending players can refuse neither hosted readers nor previews. A reserved key's internal grant belongs to the peer that presents it: while it is pending, the same key from any other peer is public, and one peer holds at most 4 reserved grants at a time, so a copied hosted or preview key cannot drain the internal budget before the webhook refuses it. A public player's `on_connect` request runs on its own HTTP thread pool, so public authorizations held open by a slow webhook cannot delay the player-key lookups and authorizations of internal readers. Each pool has half the cores in threads, at least 8 for the shared pool and 4 for the public one; the `SLS_HTTP_THREADS` environment variable (1 to 256) sets every pool's size. A `SIGHUP` keeps an internal reader's reservation: one still waiting for its verdict moves to a worker that may give it a reserved worker slot.

| Directive | Type | Default | Notes |
|---|---|---|---|
| `player_pending_max_per_stream` | int | `0` (built in `64`) | Players of one stream waiting for authorization. `-1` disables the cap. |
| `player_pending_max_per_ip` | int | `0` (no cap) | Players from one peer IP waiting for authorization, across all streams of the server block, plus that peer's player key validations in flight. Off by default because peers behind a shared address (a proxy, a NAT) would share it. |
| `player_pending_count_loopback` | bool | `0` | `0` treats loopback peers (`127.0.0.0/8`, `::1`) as internal readers, so on node readers such as previews are never refused by a flood; `1` counts them as public unless the resolver verified their key for them. |

### Player key authentication

When `player_key_auth_url` is set, player connections targeting the configured `domain_player` / `app_player` are validated against the API endpoint. The response maps the player key to the real stream id (and optionally to a per stream player limit). See [`PLAYER_KEY_IMPLEMENTATION.md`](PLAYER_KEY_IMPLEMENTATION.md) for the full protocol.

If the listener stops or is replaced during a key lookup, it closes the waiting connection. The viewer must reconnect. This is earlier than the `on_event_url` check, which workers can finish across a reload.

A directive below that is omitted takes the default shown, and `player_key_rate_limit_requests 0` counts as omitted. Before, an omitted directive read as `0`: `player_key_rate_limit_requests` then refused every validation request, the length bounds refused every key, and the timeout failed every lookup, so each had to be set explicitly.

| Directive | Type | Default | Notes |
|---|---|---|---|
| `player_key_auth_url` | url | (unset, disabled) | API endpoint for validating player keys. `GET <url>?player_key=<key>`. Expected JSON response: `{"stream_id": "publish/live/actualstream", "max_players_per_stream": 10}` (the limit is optional). The request also carries the connecting peer as `&remote_ip=<ip>&remote_port=<port>`. The resolver adds `"internal_class": "h"` (hosted) or `"p"` (preview) and `"bound_peer": "<ip>"` only after verifying the key's address binding; SLS treats the reader as internal (exempt from the public pending caps, on the internal pending budget and HTTP pool, see Pending players) only when `internal_class` is present and `bound_peer` equals the connection's peer address, both compared without an IPv4-mapped `::ffff:` prefix. Any other reader is public, whatever its key prefix. Answers are cached per key and peer address, so one peer's lookup never decides another's: a wrong peer that presents a key first cannot downgrade the key's bound peer for the cache window. |
| `player_key_auth_timeout` | int (ms) | `2000` | HTTP timeout for the validation call. |
| `player_key_cache_duration` | int (ms) | `60000` | Duration to cache successful validations (and briefly cache rejections to prevent API abuse). |
| `player_key_rate_limit_requests` | int | `-1` (unlimited) | Max validation requests per peer IP per window. |
| `player_key_rate_limit_window` | int (ms) | `60000` | Rate limit window. |
| `player_key_min_length` | int | `8` | Minimum accepted player key length. |
| `player_key_max_length` | int | `64` | Maximum accepted player key length. Valid characters are printable ASCII (hex `0x20` to `0x7E`). |

## Per app scope (`srt { server { app { ... } } }`)

### Routing

| Directive | Type | Default | Notes |
|---|---|---|---|
| `app_player` | string | (required) | App segment used in the player streamid. |
| `app_publisher` | string | (required) | App segment used in the publisher streamid. |

### IP access control (allow / deny)

`allow` and `deny` directives gate connections per role.

| Directive | Type | Notes |
|---|---|---|
| `allow publish <ip\|all>` | rule | Whitelist for publishers. |
| `deny publish <ip>` | rule | Blacklist for publishers. |
| `allow play <ip\|all>` | rule | Whitelist for players. |
| `deny play <ip>` | rule | Blacklist for players. |

**Known IPv6 limitation.** The ACL storage type (`sls_ip_access_t`) holds only an IPv4 address. As a result, specific IPv6 allow or deny rules are not enforced today. IPv6 peers match only the wildcard entry (`all`) and otherwise hit the documented default (currently "accept by default", matching the IPv4 no match path); a one shot warning per call is logged so operators know that explicit IPv6 ACL entries are being ignored. Tracking item: add IPv6 ACL matching to `conf.cpp` and `SLSListenerHandler.cpp`. Until then, an explicit `deny play <ipv6>` rule will not take effect.

### Per stream limits

| Directive | Type | Default | Notes |
|---|---|---|---|
| `max_players_per_stream` | int | `-1` (unlimited) | Cap on simultaneous authorized players per stream. A player whose `on_event_url` authorization is still pending does not count (the pending caps above bound those); the cap is checked when the player connects and again, atomically, when its authorization resolves, and a player over the cap is refused then without receiving media. Previously pending players counted too, so a burst of unauthorized connections could fill the cap. Without `on_event_url` every player is authorized on connect and the behavior is unchanged. May be overridden per session by `max_players_per_stream` in a player key validation response. |

### In band timecode

Some encoders carry SMPTE timecode inside the video elementary stream: H.264 puts it in a `pic_timing` SEI (payload type 1, decodable only once the stream's SPS/VUI has been parsed, and only if that SPS sets `pic_struct_present_flag`), HEVC in a `time_code` SEI (payload type 136). With `timecode_sei true`, the publisher ingest path reads it and reports the last decoded value per stream under `timecode` in `/stats`:

```json
"timecode": {
  "valid": true,
  "timecode": "01:02:03:04",
  "dropFrame": false,
  "codec": "h264",
  "videoPid": 256,
  "pts": 90000,
  "updates": 149
}
```

`timecode` is `HH:MM:SS:FF`, with a `;` before the frames on a drop frame timecode. `pts` is the 90 kHz PTS of the access unit the timecode came from, so it can be lined up against the rest of the stream. `updates` counts timecodes decoded since the last `/stats` poll that passed `clear`. The whole object is absent unless the app opted in, and `valid` stays `false` on a stream whose encoder emits no timecode SEI — which is most of them, including the usual Belabox and moblin encoder paths. Turn it on when you know your encoder emits timecode.

| Directive | Type | Default | Notes |
|---|---|---|---|
| `timecode_sei` | bool | `false` | Read in band SMPTE timecode from publisher video SEI and report it in `/stats`. Costs one scan of each access unit's leading 8 KB, plus an 8 KB buffer per publishing stream. |

### Bitrate limiting

See [`BITRATE_LIMITING.md`](BITRATE_LIMITING.md) for the algorithm.

| Directive | Type | Default | Notes |
|---|---|---|---|
| `max_input_bitrate_kbps` | int | (unset, disabled) | Sustained publisher bitrate ceiling in kbps. |
| `max_input_bitrate_violation_timeout` | int (seconds) | `30` | Disconnect after this many seconds of sustained violation. |
| `max_input_bitrate_spike_tolerance` | int (percent) | `120` | Spike multiplier in percent (`120` means trigger at 1.2x of `max_input_bitrate_kbps`). |

### Push destinations

Push destinations let the publish auth webhook drive per publisher SRT pushers. When `push_destination_max > 0` and the publish auth response includes a JSON body `{ "pushTargets": [{ "url": "srt://..." }, ...] }`, SLS spawns one `CSLSPusher` caller per accepted entry. Each URL is validated again at use time. Aggregate egress per stream is bounded by `push_destination_max * max_input_bitrate_kbps`.

| Directive | Type | Default | Notes |
|---|---|---|---|
| `push_destination_max` | int | `0` (feature disabled) | Maximum number of push targets accepted per publisher. `0` disables the feature regardless of webhook output. |
| `push_destination_allow_internal` | bool | `false` | When `false`, RFC1918, loopback, and link local destinations are rejected. |
| `push_destination_allow_self` | bool | `false` | When `false`, the server's own bind addresses are rejected as destinations. |
| `push_destination_allow_schemes` | string list | `srt` | Allowed URL schemes for destinations. |
| `push_destination_max_url_len` | int (bytes) | `1024` | Maximum accepted destination URL length. |

### Relay (`relay { }` block)

The per app `relay { }` block configures static pull or push relays. The static relay code path remains in the codebase but is largely superseded for push by the dynamic `pushTargets` mechanism described above. The pull direction is still in active use.

| Block field | Type | Notes |
|---|---|---|
| `type` | enum | `pull` or `push`. |
| `mode` | enum | `pull`: `loop` or `hash`. `push`: `all` or `hash`. |
| `reconnect_interval` | int (seconds) | Reconnect delay on failure. |
| `idle_streams_timeout` | int (seconds) | Idle teardown timeout. `-1` disables. |
| `upstreams` | url list | Space separated list of upstream SRT URLs. Templates like `{stream_name}` are substituted. |

TODO: confirm whether the static `relay { type push; }` direction is still preferred over dynamic `pushTargets` for any operator workflow; cross reference the resolution from plan 007 once it lands.

## See also

- [`BITRATE_LIMITING.md`](BITRATE_LIMITING.md). Sustained vs spike tolerance, disconnect criteria.
- [`PLAYER_KEY_IMPLEMENTATION.md`](PLAYER_KEY_IMPLEMENTATION.md). Full player key auth protocol and response schema.
- [`CLAUDE.md`](CLAUDE.md). Orientation for contributors and agents (build layout, sanitizer guidance, commit conventions).
