#!/usr/bin/env bash
# Observe the sender, not the worker's independently timed snapshot refresh.
E2E_NAME=STAT-POST-INTERVAL
source "$(dirname "$0")/lib_e2e.sh"

HTTP="http://127.0.0.1:8282"
CONF="$WORKDIR/stats.conf"
HOOK_PORT=8292
start_hooks "$HOOK_PORT"

configure_posts() {
    sed "s|stat_post_interval 1;|stat_post_interval $1;\\n    stat_post_url http://127.0.0.1:$HOOK_PORT/stats-$1;|" \
        "$E2E_DIR/sls-stats.conf" >"$CONF"
}

check_posts() {
    local seconds="$1" filter gap
    filter=".method == \"POST\" and .path == \"/stats-$seconds\""
    wait_until 10 hook_count_at_least "$filter" 2 || fail "missing posts at ${seconds}s interval"
    # The hook records monotonic arrival times. Allow 100 ms of loopback
    # scheduling jitter between dispatch and observation.
    gap="$(hooks "$filter" | jq -s '.[1].t - .[0].t')"
    jq -en --argjson gap "$gap" --argjson seconds "$seconds" '$gap >= $seconds - 0.1' >/dev/null ||
        fail "configured ${seconds}s, observed ${gap}s between posts"
    pass "configured ${seconds}s, observed ${gap}s between posts"
}

configure_posts 1
start_sls "$CONF"
check_posts 1
configure_posts 2
kill -HUP "$SERVER_PID"
check_posts 2
stop_sls
