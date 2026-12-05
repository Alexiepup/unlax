# Session transcripts

Each Claude Code session on this project is copied here as
`transcripts/<session-id>/session.jsonl`, with the transcripts of its
subagents in `transcripts/<session-id>/subagents/`.

The Stop hook in `.claude/settings.json` runs `tools/save-transcript.sh`
after each turn, so a copy is kept current. The copies are files, not
commits: commit them with the rest of the work if you want them in history.
