#!/usr/bin/env bash
set -euo pipefail

git fetch --no-tags origin "refs/heads/${BASE_REF:?}:refs/remotes/origin/$BASE_REF"
if ! base=$(git merge-base "origin/$BASE_REF" HEAD) || [[ -z "$base" ]]; then
	echo "::error::no merge base with origin/$BASE_REF" >&2
	exit 1
fi
head=$(git rev-parse HEAD)
if [[ "$base" == "$head" ]]; then
	echo "No changes since $base."
	exit 0
fi

if [[ "$1" == format ]]; then
	diff=$(git clang-format --binary clang-format --diff "$base" -- src/) || {
		echo "$diff"
		exit 1
	}
	case "$diff" in
		""|"no modified files to format"|"clang-format did not modify any files") exit 0 ;;
	esac
	echo "$diff"
	echo "::error::clang-format would reformat changed lines. Run: git clang-format $base -- src/"
	exit 1
fi

test "$1" = tidy
git diff -U0 "$base" HEAD -- src/core src/srt-live-server.cpp src/srt-live-client.cpp |
	python3 /usr/local/bin/clang-tidy-diff.py \
		-p1 -path build-tidy -clang-tidy-binary scripts/checked-clang-tidy.sh -quiet \
		2>&1 | tee clang-tidy-diff.log
if grep -E ': (warning|error):|^Failed:' clang-tidy-diff.log >/dev/null; then
	echo "::error::clang-tidy failed or reported new findings on changed lines."
	exit 1
else
	test "$?" -eq 1
fi
