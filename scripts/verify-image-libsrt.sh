#!/bin/sh
set -eu

work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
cat > "$work/sls.conf" <<EOF
srt {
    worker_threads 1;
    worker_connections 100;
    log_level info;
    http_bind_addr 127.0.0.1;
    pidfile $work/sls.pid;
    server {
        listen_publisher_srtla 4002;
        backlog 100;
        domain_publisher publish;
        domain_player play;
        app {
            app_publisher live;
            app_player live;
        }
    }
}
EOF

# SLS handles SIGTERM. GNU timeout reports 124 even on clean shutdown.
status=0
timeout 6 srt_server -c "$work/sls.conf" </dev/null > "$work/boot.log" 2>&1 || status=$?
cat "$work/boot.log"
case "$status" in
    0|124) ;;
    *) exit "$status" ;;
esac
grep -q 'Initialized libsrt v1\.5\.7$' "$work/boot.log"
grep -q 'srtla_patches=on$' "$work/boot.log"
if grep -Fq 'SRTO_SRTLAPATCHES failure' "$work/boot.log"; then
    exit 1
else
    test "$?" -eq 1
fi
