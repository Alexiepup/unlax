#!/usr/bin/env python3
# scrub-transcript.py - remove identifying text from a Claude Code transcript.
#
# Reads a JSONL transcript on stdin and writes the scrubbed text to stdout.
#
# Generic patterns are built in: e-mail addresses, home-directory paths,
# and access tokens.  Names that identify a person or private project are
# not kept in this file.  They come from a literal list, one per line, as
# "text<TAB>replacement", in the file named by UNLAX_SCRUB_FILE (default
# ~/.config/unlax/scrub.txt, outside the repository).  Without that file the
# script refuses to run, so an unscrubbed transcript cannot be written here.
#
# Matching for literals is case-insensitive.  Lines starting with # are ignored.
import os
import re
import sys

GENERIC = [
    (re.compile(r'[A-Za-z0-9._%+-]+@[A-Za-z0-9.-]+\.[A-Za-z]{2,}'), '[email]'),
    (re.compile(r'/var/home/[^/\s"\\]+'), '/var/home/user'),
    (re.compile(r'/home/[^/\s"\\]+'), '/home/user'),
    (re.compile(r'eyJ[A-Za-z0-9_-]{10,}\.[A-Za-z0-9_-]{10,}\.[A-Za-z0-9_-]{10,}'), '[token]'),
    (re.compile(r'gh[pousr]_[A-Za-z0-9]{20,}'), '[token]'),
    (re.compile(r'sk-[A-Za-z0-9_-]{20,}'), '[token]'),
    (re.compile(r'AKIA[0-9A-Z]{16}'), '[token]'),
    (re.compile(r'https?://claude\.ai/\S*'), '[link]'),
    (re.compile(r'session_[0-9A-Za-z]{16,}'), '[session]'),
]


def load_literals(path):
    rules = []
    with open(path, encoding='utf-8') as f:
        for line in f:
            line = line.rstrip('\n')
            if not line.strip() or line.lstrip().startswith('#'):
                continue
            if '\t' not in line:
                sys.exit('scrub: %s: line needs "text<TAB>replacement": %r' % (path, line))
            text, repl = line.split('\t', 1)
            rules.append((re.compile(re.escape(text), re.IGNORECASE), repl))
    # longest first, so a full name is replaced before its parts
    rules.sort(key=lambda r: -len(r[0].pattern))
    return rules


def main():
    path = os.environ.get('UNLAX_SCRUB_FILE') or os.path.expanduser('~/.config/unlax/scrub.txt')
    if not os.path.isfile(path):
        sys.exit('scrub: no literal list at %s; refusing to scrub without it' % path)
    rules = GENERIC + load_literals(path)
    for line in sys.stdin:
        for pattern, repl in rules:
            line = pattern.sub(repl, line)
        sys.stdout.write(line)


if __name__ == '__main__':
    main()
