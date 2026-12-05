#!/bin/sh
# save-transcript.sh - copy this project's Claude Code session transcripts
# into transcripts/<session-id>/ in the repository, scrubbed of identifying
# text by tools/scrub-transcript.py.
#
# Run by the Stop hook in .claude/settings.json.  The hook passes its input
# as JSON on stdin; this script reads the session id and the transcript path
# from it.  Subagent transcripts, which sit beside the session transcript,
# are copied too.  Files are copied, not committed: commit them as you would
# any other change.  If scrubbing fails, nothing is written.
set -eu

cd "${CLAUDE_PROJECT_DIR:-$(git rev-parse --show-toplevel)}"

scrub_copy() {
	# scrub_copy SOURCE DEST: write the scrubbed transcript to DEST, or nothing
	if python3 tools/scrub-transcript.py < "$1" > "$2.tmp"; then
		mv "$2.tmp" "$2"
	else
		rm -f "$2.tmp"
		echo "save-transcript: scrubbing failed for $1" >&2
		exit 1
	fi
}

input=$(cat)
src=$(printf '%s' "$input" | python3 -c 'import json,sys; print(json.load(sys.stdin)["transcript_path"])')
sid=$(printf '%s' "$input" | python3 -c 'import json,sys; print(json.load(sys.stdin)["session_id"])')

dest="transcripts/$sid"
mkdir -p "$dest"
scrub_copy "$src" "$dest/session.jsonl"

subdir="$(dirname "$src")/$sid/subagents"
if [ -d "$subdir" ]; then
	mkdir -p "$dest/subagents"
	for f in "$subdir"/*.jsonl; do
		[ -e "$f" ] || continue
		scrub_copy "$f" "$dest/subagents/$(basename "$f")"
	done
fi
