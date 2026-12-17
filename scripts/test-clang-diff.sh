#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
root=$PWD
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
cd "$work"
ln -s "$root/scripts" scripts
export BASE_REF=main PATH="$work:$PATH"

git() {
	case "$1" in
		fetch|diff) [[ "$scenario" != "$1" ]] ;;
		merge-base)
			[[ "$scenario" != merge-base ]] || return 1
			if [[ "$scenario" != empty ]]; then echo base; fi ;;
		rev-parse) echo head ;;
		clang-format)
			[[ "$scenario" != crash ]] || return 2
			if [[ "$scenario" == finding ]]; then echo 'diff --git a/src/test.cpp b/src/test.cpp'; fi ;;
		*) return 2 ;;
	esac
}
python3() {
	[[ "$scenario" != driver ]] || return 2
	# Like LLVM 14, forward the child's output but not its exit status.
	while [[ "$1" != -clang-tidy-binary ]]; do shift; done
	"$2" || return 0
}
export -f git python3
cat > clang-tidy <<'EOF'
#!/bin/sh
case "$scenario" in
	crash) exit 139 ;;
	finding) echo 'src/test.cpp:1:2: warning: new warning' ;;
esac
EOF
chmod +x clang-tidy

for mode in tidy format; do
	scenario=clean bash scripts/check-clang-diff.sh "$mode"
	failures=(fetch merge-base empty crash finding)
	if [[ "$mode" == tidy ]]; then failures+=(diff driver); fi
	for scenario in "${failures[@]}"; do
		if scenario="$scenario" bash scripts/check-clang-diff.sh "$mode" >result.log 2>&1; then
			cat result.log
			echo "Unexpected pass: $mode $scenario" >&2
			exit 1
		fi
	done
done
echo 'Clang diff contracts: PASS'
