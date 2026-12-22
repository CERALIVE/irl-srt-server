#!/usr/bin/env bash
# Observe the sender, not the worker's independently timed snapshot refresh.
E2E_NAME=STAT-POST-INTERVAL
source "$(dirname "$0")/lib_e2e.sh"

HTTP="http://127.0.0.1:8282"
API_KEY=stats-shape-test-key
PUB_PORT=5401
STREAM=publish/live/interval
CONF="$WORKDIR/stats.conf"
HOOK_PORT=8292
start_hooks "$HOOK_PORT" --hold-max-ms 8000

configure_posts() {
    local interval="$1" destination="$2"
    awk -v interval="$interval" -v dest="$destination" -v port="$HOOK_PORT" '
        $1 == "stat_post_interval" {
            if (interval != "") print "    stat_post_interval " interval ";"
            if (dest != "") print "    stat_post_url http://127.0.0.1:" port "/stats-" dest ";"
            next
        }
        { print }
    ' "$E2E_DIR/sls-stats.conf" >"$CONF"
}

log_count() { grep -Fc "$1" "$SERVER_LOG" || true; }
log_advanced() { (( $(log_count "$1") > $2 )); }
reload() {
    local message="${1:-Reloaded successfully.}" before
    before="$(log_count "$message")"
    kill -HUP "$SERVER_PID"
    wait_until 5 log_advanced "$message" "$before" || fail "expected: $message"
}

check_disabled() {
    local before
    before="$(hook_count '.method == "POST"')"
    sleep 2.5 # Longer than the previous two-second interval.
    curl -fsS "$HTTP/healthz" -o /dev/null || fail "server exited instead of disabling posting"
    [[ "$(hook_count '.method == "POST"')" == "$before" ]] || fail "unexpected POST without $1"
    pass "no POST without $1"
}

check_posts() {
    local seconds="$1" filter gap
    filter=".method == \"POST\" and .path == \"/stats-$seconds\""
    wait_until 10 hook_count_at_least "$filter" 2 || fail "missing posts at ${seconds}s interval"
    hooks "$filter" | jq -es '.[0].roles | index("listener-publisher") != null and index("listener-player") != null' \
        >/dev/null || fail "first POST at ${seconds}s did not contain the listeners"
    # Monotonic arrivals allow a little loopback jitter and scheduling
    # delay, but neither a tight loop nor a missed interval.
    gap="$(hooks "$filter" | jq -s '.[1].t - .[0].t')"
    jq -en --argjson gap "$gap" --argjson seconds "$seconds" \
        '$gap >= $seconds - 0.1 and $gap <= $seconds + 0.5' >/dev/null ||
        fail "configured ${seconds}s, observed ${gap}s between posts"
    pass "configured ${seconds}s, observed ${gap}s between posts"
}

same_stream_advanced() {
    stats | jq -e --arg key "$STREAM" --argjson id "$1" --argjson bytes "$2" \
        '.publishers[$key] | .connectionId == $id and .mediaBytesReceived > $bytes' >/dev/null
}

make_ts "$WORKDIR/in.ts" 40
configure_posts 1 1
start_sls "$CONF"
check_posts 1
start_publisher "$STREAM" "$WORKDIR/in.ts" interval
wait_until 10 publisher_live "$STREAM" || fail "publisher never sent media"
id="$(stats | jq -er --arg key "$STREAM" '.publishers[$key].connectionId')"
for invalid in 0 61; do
    configure_posts "$invalid" invalid
    reload "Reload rejected, keeping the current configuration."
    bytes="$(stats | jq -er --arg key "$STREAM" '.publishers[$key].mediaBytesReceived')"
    wait_until 3 same_stream_advanced "$id" "$bytes" || fail "publisher interrupted by interval $invalid"
    prior="$(hook_count '.path == "/stats-1"')"
    wait_until 3 hook_count_at_least '.path == "/stats-1"' "$((prior + 1))" || fail "old POST settings lost"
    wait_listening "$CONF"
    pass "interval $invalid rejected without replacing publisher or stopping posts"
done
stop_children
configure_posts 2 2
reload
check_posts 2
configure_posts 1 ""
reload
check_disabled stat_post_url
configure_posts "" omitted
reload
check_disabled stat_post_interval

configure_posts 1 held
reload
wait_until 4 hook_count_at_least '.path == "/stats-held"' 1 || fail "no POST to hold"
configure_posts 1 resumed
reload
sleep 1.5 # The new destination is due, but the previous request is still pending.
curl -fsS "http://127.0.0.1:$HOOK_PORT/held" | jq -e '.held == 1' >/dev/null || fail "old POST not held"
[[ "$(hook_count '.path == "/stats-resumed"')" == 0 ]] || fail "overlapping POST across reload"
release_hooks "$HOOK_PORT"
wait_until 3 hook_count_at_least '.path == "/stats-resumed"' 1 || fail "posting did not resume after release"
pass "in-flight POST survives reload and blocks the next request until release"
stop_sls
