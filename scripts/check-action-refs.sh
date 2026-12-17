#!/usr/bin/env bash
set -euo pipefail

workflow="${1:-.github/workflows/publish-image.yml}"
timeout_seconds="${ACTION_REF_TIMEOUT_SECONDS:-20}"

[[ "${timeout_seconds}" =~ ^[1-9][0-9]*$ ]] || {
	echo "action reference check: timeout must be a positive integer" >&2
	exit 1
}

resolve_ref() {
	local repository="$1"
	local ref="$2"

	if [[ -n "${ACTION_REF_RESOLVER:-}" ]]; then
		timeout "${timeout_seconds}" "${ACTION_REF_RESOLVER}" "${repository}" "${ref}"
		return
	fi

	# Isolate each public fetch from checkout credentials and earlier objects.
	local dir url="https://github.com/${repository}.git"
	dir=$(mktemp -d "$work/repo.XXXXXXXX") || return
	local -a public_git=(env -i PATH="$PATH" HOME="$dir" GIT_CONFIG_NOSYSTEM=1
		GIT_TERMINAL_PROMPT=0 git -C "$dir")
	"${public_git[@]}" init --bare -q || return
	if [[ "$ref" =~ ^[0-9a-fA-F]{40}$ ]]; then
		# A fork-only object can be fetched through the upstream URL.
		timeout "$timeout_seconds" "${public_git[@]}" ls-remote --tags -- "$url" > "$dir/tags" || return
		if ! grep -q "^${ref,,}[[:space:]]refs/tags/" "$dir/tags"; then
			echo "$ref is not advertised by an upstream tag in $repository" >&2
			return 1
		fi
	else
		ref="refs/tags/$ref"
		"${public_git[@]}" check-ref-format "$ref" || return
	fi
	timeout "$timeout_seconds" "${public_git[@]}" fetch -q --depth=1 --no-tags --filter=tree:0 \
		-- "$url" "$ref" || return
	"${public_git[@]}" rev-parse --verify 'FETCH_HEAD^{commit}'
}

work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
refs_file="$work/refs"

ruby -ryaml -e '
		def each_value(value, &block)
		  case value
		  when Hash
		    value.each do |key, child|
		      yield child if key == "uses"
		      each_value(child, &block)
		    end
		  when Array
		    value.each { |child| each_value(child, &block) }
		  end
		end

		workflow = YAML.load_file(ARGV.fetch(0))
		each_value(workflow) do |action|
		  next if action.start_with?("./", "docker://")

		  match = action.match(%r{\A([A-Za-z0-9_-]+/[A-Za-z0-9_.-]+)(?:/[^@\s]+)*@([^@\s]+)\z})
		  abort("action reference check: malformed external action #{action}") unless match
		  puts [action, match[1], match[2]].join("\t")
		end
	' "${workflow}" > "${refs_file}"

checked=0
declare -A resolved=()
while IFS=$'\t' read -r action repository ref; do
	[[ -n "${action}" ]] || continue
	key="$repository@$ref"
	if [[ -n "${resolved[$key]:-}" ]]; then
		resolved_sha="${resolved[$key]}"
	elif resolved_sha="$(resolve_ref "${repository}" "${ref}" 2>&1)"; then
		# Named tags may peel to a commit; a SHA pin must already be that commit.
		if [[ ! "$resolved_sha" =~ ^[0-9a-f]{40}$ ]] ||
			[[ "$ref" =~ ^[0-9a-fA-F]{40}$ && "${ref,,}" != "$resolved_sha" ]]; then
			printf 'action reference check: %s resolved to invalid commit %q\n' \
				"${action}" "${resolved_sha}" >&2
			exit 1
		fi
		resolved[$key]=$resolved_sha
	else
		status=$?
		printf 'action reference check: cannot resolve %s (status %s)\n' \
			"${action}" "${status}" >&2
		printf '%s\n' "${resolved_sha}" >&2
		exit 1
	fi
	printf 'resolved %s -> %s\n' "${action}" "${resolved_sha}"
	checked=$((checked + 1))
done < "${refs_file}"

((checked > 0)) || {
	echo "action reference check: workflow contains no external actions" >&2
	exit 1
}
printf 'action reference check: PASS (%s external references)\n' "${checked}"
