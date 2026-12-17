#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
workflow="$work/action.yml"

# Fully qualified tag names also mask a missing option terminator.
# Require the terminator on successful fetches, then run the real Git.
cat > "$work/git" <<'EOF'
#!/usr/bin/env bash
if [[ " $* " == *" fetch "* && "${*: -3:1}" != -- ]]; then
	echo 'Missing -- before fetch URL and ref' >&2
	exit 1
fi
PATH=${PATH#*:} exec git "$@"
EOF
chmod +x "$work/git"
export PATH="$work:$PATH"

# The name and the raw tag object both fetch successfully, but only the
# name may resolve to a different SHA (the underlying commit).
tag=a9c7b0f06e461e9d4b4d1711f154ee024b8d7ab8
commit=ed142fd0673e97e23eac54620cfb913e5ce36c25
check() {
	printf 'uses: %s@%s\n' "${2:-aquasecurity/trivy-action}" "$1" > "$workflow"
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
# The untagged upstream commit stays fetchable even if the fork disappears.
for ref in aa104aeac141d90fb11544e4af23b56c89c836da 0f9f3aa320cb53abeb534aeb54048075d9697a0e --refetch main; do
	if check "$ref" actions/checkout; then
		echo "Accepted an untagged commit, option or branch: $ref" >&2
		exit 1
	fi
done
echo 'Action pin contracts: PASS'
