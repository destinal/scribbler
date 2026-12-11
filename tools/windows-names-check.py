#!/usr/bin/env python3
"""Fails when the C of our QEMU machines (qemu/: .c, .h, .inc) uses a name that Windows' headers
take for a macro: far and near (windef.h: nothing), small (rpcndr.h: char) and interface
(objbase.h: struct).  The emulators for Windows are built against windows.h, so such a name -
a variable, a field, a parameter, even a macro of its own - either does not compile there or
quietly becomes something else.  0.1.25's Windows build failed on a variable named `far`.

Comments, string and character literals and the file names of #include lines are left out, so
words in them are fine.

usage: python3 tools/windows-names-check.py [FOLDER ...]   (default: qemu, beside this script)
exit status 0: none found; 1: found (each printed as FILE:LINE: NAME and the line)"""
import os
import re
import sys

NAMES = {"far", "near", "small", "interface"}
WORD = re.compile(r"[A-Za-z_][A-Za-z_0-9]*")


def code_only(text):
    """The text with comments, string and character literals and #include file names blanked out
    (line breaks kept, so line numbers stay)."""
    out = []
    i, n = 0, len(text)
    line_start = True
    while i < n:
        c = text[i]
        if text.startswith("//", i):
            j = text.find("\n", i)
            j = n if j < 0 else j
            out.append(" " * (j - i))
            i = j
        elif text.startswith("/*", i):
            j = text.find("*/", i + 2)
            j = n if j < 0 else j + 2
            out.append(re.sub(r"[^\n]", " ", text[i:j]))
            i = j
        elif c in "\"'":
            j = i + 1
            while j < n and text[j] != c and text[j] != "\n":
                j += 2 if text[j] == "\\" else 1
            j = min(j + 1, n)
            out.append(c + re.sub(r"[^\n]", " ", text[i + 1:j - 1]) + (c if j - 1 > i else ""))
            i = j
        elif line_start and re.match(r"[ \t]*#[ \t]*include\b", text[i:]):
            j = text.find("\n", i)
            j = n if j < 0 else j
            out.append(" " * (j - i))
            i = j
        else:
            out.append(c)
            i += 1
            line_start = c == "\n" or (line_start and c in " \t")
            continue
        line_start = False
    return "".join(out)


def check(path):
    with open(path, encoding="utf-8", errors="replace") as f:
        text = f.read()
    found = []
    lines = text.split("\n")
    for no, line in enumerate(code_only(text).split("\n"), 1):
        for m in WORD.finditer(line):
            if m.group(0) in NAMES:
                found.append((no, m.group(0), lines[no - 1].strip()))
    return found


def main():
    here = os.path.dirname(os.path.abspath(__file__))
    folders = sys.argv[1:] or [os.path.normpath(os.path.join(here, "..", "qemu"))]
    bad = 0
    for folder in folders:
        for root, _, files in os.walk(folder):
            for name in sorted(files):
                if not name.endswith((".c", ".h", ".inc")):
                    continue
                path = os.path.join(root, name)
                shown = os.path.relpath(path)
                shown = path if shown.startswith("..") else shown
                for no, word, line in check(path):
                    print("%s:%d: %s (a macro in Windows' headers): %s" % (shown, no, word, line))
                    bad += 1
    if bad:
        print("%d use(s) of far, near, small or interface: rename them (the Windows build would fail)" % bad)
        return 1
    print("no far, near, small or interface in the C of %s" % ", ".join(
        p if os.path.relpath(p).startswith("..") else os.path.relpath(p) for p in folders))
    return 0


if __name__ == "__main__":
    sys.exit(main())
