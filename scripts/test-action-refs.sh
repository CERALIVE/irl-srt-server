#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
workflow=$(mktemp)
trap 'rm -f "$workflow"' EXIT

# The name and the raw tag object both fetch successfully, but only the
# name may resolve to a different SHA (the underlying commit).
tag=a9c7b0f06e461e9d4b4d1711f154ee024b8d7ab8
commit=ed142fd0673e97e23eac54620cfb913e5ce36c25
check() {
	printf 'uses: aquasecurity/trivy-action@%s\n' "$1" > "$workflow"
	bash scripts/check-action-refs.sh "$workflow"
}

check v0.36.0 | grep -Fx "resolved aquasecurity/trivy-action@v0.36.0 -> $commit"
# The public fetch must not inherit the caller's Git configuration.
GIT_CONFIG_COUNT=1 GIT_CONFIG_KEY_0=protocol.https.allow GIT_CONFIG_VALUE_0=never check "$commit"
if output=$(check "$tag" 2>&1); then
	echo "Accepted a raw tag object as a commit" >&2
	exit 1
fi
[[ "$output" == *"invalid commit $commit"* ]] || { echo "$output" >&2; exit 1; }
if check 0000000000000000000000000000000000000000; then
	echo "Accepted a nonexistent commit" >&2
	exit 1
fi
echo 'Action pin contracts: PASS'
