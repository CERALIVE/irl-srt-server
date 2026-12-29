#!/usr/bin/env bash
# A log sink can never stop media.
#   A. stdout is a pipe nobody reads: a handshake flood fills it while a
#      publisher and a reader stream. Media keeps flowing, the control plane
#      answers, /stats reports the stall and counts dropped lines; once the
#      pipe is drained again the stall clears and is reported.
#   B. stdout is a pipe whose reader has exited: with SIGPIPE ignored, SLS
#      survives the broken pipe and keeps streaming under the same flood.
#   C. SIGTERM while stdout is still blocked: SLS exits promptly and cleanly
#      instead of hanging on a final flush.
#   D. SIGHUP while stdout is blocked, with a log_file configured: the reload
#      adds the file sink without waiting on the blocked stdout write, so the
#      new listeners come back and media keeps flowing.
#   E. SIGTERM moments after stdout blocks, before /stats would report the
#      stall: exit drains the log queue for at most its deadline, counts what
#      it drops, and exits.
#   F. stdout and stderr share one pipe whose reader stops as the drain
#      begins: the drop report must not block exit either.
#   G. Malformed handshakes never connect. Their peer warnings and libsrt
#      diagnostics together stay within the malformed ID budget.
# Every wait is bounded: a hang fails the phase instead of the CI job.
E2E_NAME=LOG-RESILIENCE
source "$(dirname "$0")/lib_e2e.sh"

CONF="$E2E_DIR/sls-log-resilience.conf"
HTTP="http://127.0.0.1:8288"
API_KEY="log-resilience-test-key"
PUB_PORT=5721
PLAY_PORT=5720
STREAM_KEY="publish/live/resilience"
# A small queue so the flood overruns it quickly.
export SLS_LOG_QUEUE_SIZE=256

make_ts "$WORKDIR/in.ts" 120

# start_sls_on STDOUT STDERR: like start_sls, with stdout and stderr split.
start_sls_on() {
    SERVER_LOG="$2"
    assert_ports_free "$CONF"
    "$SRT_SERVER" -c "$CONF" >"$1" 2>"$2" &
    SERVER_PID=$!
    wait_until 10 curl -fsS "$HTTP/healthz" -o /dev/null || fail "srt_server control plane did not come up"
    wait_listening "$CONF"
}

logging() { stats | jq -c '.logging'; }
logging_field() { stats | jq -e "$1" >/dev/null 2>&1; }

# Stop before the first watchdog deadline. The second peer gets no detail
# lines, so only the exit summary can identify it.
SERVER_LOG="$WORKDIR/early-exit.log"
start_sls "$CONF"
for peer in 1 2; do
    count=5
    if (( peer == 2 )); then count=1; fi
    timeout 5 "$SLS_E2E_READER" --port "$PLAY_PORT" --bind-addr "127.0.0.$peer" \
        --streamid bad/EXITprivateMarker --flood "$count" --sockets 1 \
        >"$WORKDIR/exit-$peer.events" 2>"$WORKDIR/stderr-exit-$peer.log" || fail "exit caller failed"
    jq -e --argjson n "$count" '.attempts == $n and .connected == 0' "$WORKDIR/exit-$peer.events" >/dev/null ||
        fail "unexpected exit caller result"
done
logging_field '.logging | .securityEvents.admissionRefusals == 6 and .suppressedRefusals == 3' ||
    fail "expected six refusals with three suppressed lines: $(logging)"
grep -q 'Malformed stream ID summary' "$SERVER_LOG" && fail "watchdog already reported the refusals"
stop_sls
[[ "$(grep -c 'Malformed stream ID summary' "$SERVER_LOG")" == 1 ]] || fail "expected one summary on exit"
grep -Eq 'Malformed stream ID summary \| refused=6 peers=(::ffff:)?127\.0\.0\.1=5,(::ffff:)?127\.0\.0\.2=1 top_ip=(::ffff:)?127\.0\.0\.1$' "$SERVER_LOG" ||
    fail "missing exit peer counts"
grep -qF EXITprivateMarker "$SERVER_LOG" && fail "exit caller ID leaked"
pass "SIGTERM reported all six refusals from two peers once"

stream_and_flood() {
    local tag="$1"
    cp "$WORKDIR/in.ts" "$WORKDIR/in-$tag.ts"
    start_publisher "$STREAM_KEY" "$WORKDIR/in-$tag.ts" "$tag"
    wait_until 15 publisher_live "$STREAM_KEY" || fail "[$tag] publisher never went live"
    start_reader "reader-$tag" --streamid play/live/resilience --duration-ms 120000
    wait_until 10 reader_at_least "reader-$tag" 0 65536 || fail "[$tag] reader received no media"
    # An unknown publishing app passes the format gate and costs exactly
    # one worker refusal. Wrong-port calls count twice, malformed IDs never
    # reach the worker.
    "$SLS_E2E_READER" --port "$PUB_PORT" --streamid "publish/unknown/junk-$tag" --flood 400 --sockets 4 \
        >"$WORKDIR/flood-$tag.events" 2>&1 &
    FLOOD_PID=$!
    CHILD_PIDS+=("$FLOOD_PID")
    local mark
    mark="$(reader_total "reader-$tag" 0)"
    wait_until 20 reader_at_least "reader-$tag" 0 $((mark + 262144)) ||
        fail "[$tag] media stalled while the log sink was blocked or broken"
    # Bounded: libsrt's own error lines once went to stderr, flushing the
    # blocked stdout from inside srt_accept, and the listener froze for good.
    wait_until 60 process_gone "$FLOOD_PID" || fail "[$tag] the junk flood never finished: SLS stopped taking handshakes"
    wait "$FLOOD_PID" || true
    mark="$(reader_total "reader-$tag" 0)"
    wait_until 20 reader_at_least "reader-$tag" 0 $((mark + 262144)) || fail "[$tag] media stalled after the flood"
    reader_closed "reader-$tag" 0 && fail "[$tag] the reader was disconnected"
    kill -0 "$SERVER_PID" 2>/dev/null || fail "[$tag] srt_server died"
    attempts="$(jq -r 'select(.event == "flood") | .attempts' "$WORKDIR/flood-$tag.events")"
    (( attempts >= 1000 )) || fail "[$tag] the flood made only $attempts handshakes"
    jq -e 'select(.event == "flood") | .connected >= 1000' "$WORKDIR/flood-$tag.events" >/dev/null ||
        fail "[$tag] fewer than 1000 handshakes completed"
}

# --- A. stdout blocked ---
mkfifo "$WORKDIR/blocked.fifo"
exec 8<>"$WORKDIR/blocked.fifo" # holds the pipe open; nothing reads it
start_sls_on "$WORKDIR/blocked.fifo" "$WORKDIR/stderr-a.log"
stream_and_flood a
wait_until 10 logging_field '.logging.sinkStalled == true' || fail "[a] /stats did not report the stalled sink: $(logging)"
logging_field '.logging.droppedMessages > 0 and .logging.sinkStallEvents >= 1' ||
    fail "[a] no dropped lines counted: $(logging)"
logging_field '.logging.securityEvents.admissionRefusals >= 1000' ||
    fail "[a] refusals were not all counted while their lines were dropped: $(logging)"
pass "[a] media flowed and the control plane answered with stdout blocked: $(logging)"

# 8>&-: the drain must not inherit our write end, or it never sees EOF.
cat "$WORKDIR/blocked.fifo" 8>&- >"$WORKDIR/drained-a.log" &
DRAIN_PID=$!
# Cleanup kills it if a step below fails; its bare wait would otherwise block
# on a drain that never sees end-of-file while we still hold fd 8.
LOAD_PIDS+=("$DRAIN_PID")
wait_until 10 logging_field '.logging.sinkStalled == false' || fail "[a] the stall did not clear after draining"
wait_until 10 grep -q "log sink was blocked for" "$WORKDIR/drained-a.log" || fail "[a] the stall was not reported"
wait_until 15 grep -q "log queue overrun:" "$WORKDIR/drained-a.log" || fail "[a] the overrun summary was not logged"
pass "[a] draining stdout cleared the stall; the stall and the overrun were reported"
stop_children
stop_sls
# Drop our own write end too, so the drain sees end-of-file.
exec 8>&-
wait "$DRAIN_PID" 2>/dev/null || true

# --- B. stdout broken (reader gone) ---
mkfifo "$WORKDIR/broken.fifo"
head -c 2048 "$WORKDIR/broken.fifo" >/dev/null &
HEAD_PID=$!
start_sls_on "$WORKDIR/broken.fifo" "$WORKDIR/stderr-b.log"
wait "$HEAD_PID" || true
stream_and_flood b
expect_status 200 "/stats with stdout broken" GET "/stats" -H "Authorization: $API_KEY"
pass "[b] SLS survived a closed stdout pipe and kept streaming: $(logging)"
stop_children
stop_sls

# --- C. SIGTERM while stdout is blocked ---
mkfifo "$WORKDIR/exit.fifo"
exec 9<>"$WORKDIR/exit.fifo"
start_sls_on "$WORKDIR/exit.fifo" "$WORKDIR/stderr-c.log"
status=0
timeout 60 "$SLS_E2E_READER" --port "$PUB_PORT" --streamid publish/unknown/junk-c --flood 200 --sockets 4 >/dev/null 2>&1 || status=$?
(( status != 124 )) || fail "[c] the junk flood never finished: SLS stopped taking handshakes"
wait_until 10 logging_field '.logging.sinkStalled == true' || fail "[c] the sink never stalled: $(logging)"
pid="$SERVER_PID"
SERVER_PID=""
kill "$pid"
for _ in $(seq 100); do kill -0 "$pid" 2>/dev/null || break; sleep 0.1; done
kill -0 "$pid" 2>/dev/null && { kill -9 "$pid"; fail "[c] SLS hung on exit with stdout blocked"; }
status=0
wait "$pid" || status=$?
(( status == 0 )) || fail "[c] SLS exited with status $status"
exec 9>&-
pass "[c] SLS exited promptly with status 0 while stdout was blocked"

# --- D. SIGHUP while stdout is blocked ---
sed "/log_level debug;/a\\    log_file $WORKDIR/sls-file.log;" "$E2E_DIR/sls-log-resilience.conf" >"$WORKDIR/sls-log-file.conf"
grep -q "log_file $WORKDIR/sls-file.log;" "$WORKDIR/sls-log-file.conf" || fail "[d] could not add log_file to the config"
CONF="$WORKDIR/sls-log-file.conf"
mkfifo "$WORKDIR/reload.fifo"
exec 6<>"$WORKDIR/reload.fifo" # holds the pipe open; nothing reads it
start_sls_on "$WORKDIR/reload.fifo" "$WORKDIR/stderr-d.log"
stream_and_flood d
wait_until 10 logging_field '.logging.sinkStalled == true' || fail "[d] the sink never stalled: $(logging)"
kill -HUP "$SERVER_PID"
# The reloaded generation's listeners take a new publisher and a new reader.
cp "$WORKDIR/in.ts" "$WORKDIR/in-d2.ts"
start_publisher "publish/live/afterreload" "$WORKDIR/in-d2.ts" d2
wait_until 20 publisher_live "publish/live/afterreload" ||
    fail "[d] the listeners did not come back after a SIGHUP with stdout blocked"
start_reader reader-d2 --streamid play/live/afterreload --duration-ms 60000
wait_until 10 reader_at_least reader-d2 0 65536 || fail "[d] a reader of the reloaded generation received no media"
mark="$(reader_total reader-d 0)"
wait_until 10 reader_at_least reader-d 0 $((mark + 131072)) || fail "[d] the reader from before the reload stopped"
logging_field '.logging.sinkStalled == true' || fail "[d] stdout was not blocked through the reload: $(logging)"
pass "[d] with stdout blocked, SIGHUP brought the listeners back and media kept flowing"
cat "$WORKDIR/reload.fifo" 6>&- >/dev/null &
DRAIN_PID=$!
LOAD_PIDS+=("$DRAIN_PID")
wait_until 10 logging_field '.logging.sinkStalled == false' || fail "[d] the stall did not clear after draining"
stop_children
stop_sls
exec 6>&-
wait "$DRAIN_PID" 2>/dev/null || true

# --- E. SIGTERM moments after stdout blocks ---
# A 4 KiB pipe fills within a short flood, so the stall is fresh at SIGTERM:
# exit must not join a log thread blocked on it.
CONF="$E2E_DIR/sls-log-resilience.conf"
mkfifo "$WORKDIR/fresh.fifo"
exec 5<>"$WORKDIR/fresh.fifo" # holds the pipe open; nothing reads it
# 1031 is F_SETPIPE_SZ.
python3 -I -c 'import fcntl, sys; fcntl.fcntl(int(sys.argv[1]), 1031, 4096)' 5 || fail "[e] could not shrink the pipe"
# stderr is a pipe into stderr-e.log: the drop report is never written to a
# regular file, whose writes O_NONBLOCK cannot bound.
mkfifo "$WORKDIR/stderr-e.fifo"
cat "$WORKDIR/stderr-e.fifo" 5>&- >"$WORKDIR/stderr-e.log" &
ERR_READER_PID=$!
LOAD_PIDS+=("$ERR_READER_PID")
SERVER_LOG="$WORKDIR/stderr-e.log"
assert_ports_free "$CONF"
"$SRT_SERVER" -c "$CONF" >"$WORKDIR/fresh.fifo" 2>"$WORKDIR/stderr-e.fifo" &
SERVER_PID=$!
wait_until 10 curl -fsS "$HTTP/healthz" -o /dev/null || fail "[e] srt_server control plane did not come up"
wait_listening "$CONF"
status=0
timeout 60 "$SLS_E2E_READER" --port "$PUB_PORT" --streamid publish/unknown/junk-e --flood 50 --sockets 2 >/dev/null 2>&1 || status=$?
(( status != 124 )) || fail "[e] the junk flood never finished: SLS stopped taking handshakes"
pid="$SERVER_PID"
SERVER_PID=""
kill "$pid"
wait_until 10 process_gone "$pid" || { kill -9 "$pid"; fail "[e] SLS hung on exit moments after stdout blocked"; }
status=0
wait "$pid" || status=$?
(( status == 0 )) || fail "[e] SLS exited with status $status"
wait_until 10 process_gone "$ERR_READER_PID" || fail "[e] the stderr reader never saw end-of-file"
exit_line="$(grep -m1 '\[log\] exit: a log sink was still blocked' "$WORKDIR/stderr-e.log")" ||
    fail "[e] exit did not report the lines it dropped"
exec 5>&-
pass "[e] SLS exited within the drain deadline with stdout just blocked: ${exit_line#*; }"

# --- F. stdout and stderr on one pipe that stalls as the drain begins ---
# A junk flood keeps lines coming while SIGTERM lands and the reader stops, so
# the 4 KiB pipe fills during the drain; the drop report goes to that same
# full pipe.
mkfifo "$WORKDIR/shared.fifo"
exec 4<>"$WORKDIR/shared.fifo" # holds the pipe open
python3 -I -c 'import fcntl, sys; fcntl.fcntl(int(sys.argv[1]), 1031, 4096)' 4 || fail "[f] could not shrink the pipe"
cat "$WORKDIR/shared.fifo" 4>&- >"$WORKDIR/stderr-f.log" &
READER_PID=$!
LOAD_PIDS+=("$READER_PID")
# The reader's copy of the pipe is the server log, sanitizer scan included.
SERVER_LOG="$WORKDIR/stderr-f.log"
assert_ports_free "$CONF"
"$SRT_SERVER" -c "$CONF" >"$WORKDIR/shared.fifo" 2>&1 &
SERVER_PID=$!
wait_until 10 curl -fsS "$HTTP/healthz" -o /dev/null || fail "[f] srt_server control plane did not come up"
wait_listening "$CONF"
timeout 60 "$SLS_E2E_READER" --port "$PUB_PORT" --streamid publish/unknown/junk-f --flood 2000 --sockets 4 >/dev/null 2>&1 &
FLOOD_PID=$!
CHILD_PIDS+=("$FLOOD_PID")
refused="$(stats | jq '.logging.securityEvents.admissionRefusals')"
wait_until 10 logging_field ".logging.securityEvents.admissionRefusals >= $((refused + 50))" ||
    fail "[f] the flood was not refused: $(logging)"
pid="$SERVER_PID"
SERVER_PID=""
kill "$pid"
kill -STOP "$READER_PID"
wait_until 10 process_gone "$pid" || { kill -9 "$pid"; fail "[f] SLS hung on exit with stdout and stderr on one stalled pipe"; }
status=0
wait "$pid" || status=$?
(( status == 0 )) || fail "[f] SLS exited with status $status"
kill -CONT "$READER_PID"
stop_children
exec 4>&-
wait_until 10 process_gone "$READER_PID" || fail "[f] the pipe's reader never saw end-of-file"
pass "[f] SLS exited within the bound with stdout and stderr on one pipe that stalled as the drain began"

# --- G. malformed IDs, with both output streams captured and drained ---
SERVER_LOG="$WORKDIR/malformed.log"
start_sls "$CONF"
started="$(awk '{print $1}' /proc/uptime)"
timeout 60 "$SLS_E2E_READER" --port "$PLAY_PORT" --streamid 'bad/FLOODprivateMarker' --flood 400 --sockets 4 \
    >"$WORKDIR/malformed.events" 2>"$WORKDIR/stderr-g.log" || fail "[g] malformed flood failed"
finished="$(awk '{print $1}' /proc/uptime)"
jq -e 'select(.event == "flood") | .attempts == 1600 and .connected == 0' "$WORKDIR/malformed.events" >/dev/null ||
    fail "[g] expected 1600 attempts and no completed handshake"
logging_field '.logging | .securityEvents.admissionRefusals >= 1000 and .suppressedRefusals > 0 and
    .droppedMessages == 0 and .securityDroppedMessages == 0' ||
    fail "[g] missing refusals, no suppression or queue loss: $(logging)"
refused="$(stats | jq '.logging.securityEvents.admissionRefusals')"
summary_complete() {
    awk -F'refused=' -v expected="$refused" '/Malformed stream ID summary/ {total += $2}
        END {exit total != expected}' "$SERVER_LOG"
}
wait_until 15 summary_complete || fail "[g] watchdog did not report $refused refusals after the flood"
stop_sls
summary_complete || fail "[g] shutdown changed the total after the watchdog reported it"
grep -Eq 'Malformed stream ID \| peer=(127\.0\.0\.1|\[::ffff:127\.0\.0\.1\]):[1-9][0-9]*' "$SERVER_LOG" ||
    fail "[g] no refusal with caller address and port"
if grep -qF 'FLOODprivateMarker' "$SERVER_LOG"; then
    fail "[g] malformed stream ID leaked into logs"
fi
# /proc/uptime is truncated to hundredths. Round the refill up by one line.
budget="$(awk -v start="$started" -v end="$finished" 'BEGIN {print 51 + int(20 * (end - start))}')"
lines="$(grep -Eic 'Malformed stream ID|\[libsrt\].*reject|newConnection: connection rejected due to:|processConnectRequest: rsp\(REJECT\)' "$SERVER_LOG")"
(( lines <= budget )) || fail "[g] $lines refusal lines exceeded the shared budget of $budget"
summaries="$(grep -Ec 'Malformed stream ID summary .*top_ip=(::ffff:)?127\.0\.0\.1$' "$SERVER_LOG")"
(( summaries >= 1 && lines == 15 + summaries )) || fail "[g] expected 15 details plus periodic summaries"
pass "[g] $refused refusals produced $lines lines including $summaries summaries"

for log in "$WORKDIR"/stderr-*.log; do
    grep -Eq "$SANITIZER_PATTERN" "$log" && { cat "$log" >&2; fail "sanitizer finding in $(basename "$log")"; }
done
echo "LOG-RESILIENCE PASS"
