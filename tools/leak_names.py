#!/usr/bin/env python3
"""
leak_names.py -- recover real function names from Darkest.exe.

Darkest.exe has no PDB and no exports, but three things leak identifiers:

  1. Lambda RTTI. A lambda defined inside a function gets a mangled type name
     that embeds the *enclosing function's* mangled name, e.g.
        .?AV<lambda_1>@?1??Initialize@PlayFabAndSteamP2PManagement@...@@QEAAXXZ@
     -> Network::PlayFabAndSteam::PlayFabAndSteamP2PManagement::Initialize
  2. Assert / log format strings, which the shipped build kept, e.g.
        "Network::MultiplayerAPI::AddGameCommandHandler: Game Message: %d"
  3. Embedded source paths (source_code\\game\\state.raid\battle.cpp).

Together these give a large, high-confidence symbol set to anchor hooks
against, without a disassembler.

Outputs into ../research/:
    leaked_function_names.txt   sorted Scope::Function list from lambda RTTI
    named_log_strings.txt       log/assert strings that contain a Scope::Function
"""

import os
import re
import sys
from collections import Counter

HERE = os.path.dirname(os.path.abspath(__file__))
RESEARCH = os.path.join(HERE, "..", "research")

# ?? Name @ Scope @ Scope @ @ <signature starting with a cv/access char>
LAMBDA_RE = re.compile(
    r"\?\?"                                   # start of the nested-name marker
    r"([A-Za-z_][A-Za-z0-9_]{1,60})@"         # enclosing function name
    r"((?:[A-Za-z_][A-Za-z0-9_?$<>]{0,60}@){0,6})"  # enclosing scopes, innermost first
    r"@"                                      # end of qualified name
)

# Scope::Function style identifiers appearing verbatim in strings
CPPNAME_RE = re.compile(r"\b(?:[A-Za-z_][A-Za-z0-9_]*::){1,4}[A-Za-z_][A-Za-z0-9_]*\b")


def main():
    # rtti_raw.txt drops '<'/'>' so lambda type names are truncated there;
    # strings_ascii.txt keeps them intact, so scan both.
    corpus = ""
    for fn in ("rtti_raw.txt", "strings_ascii.txt"):
        p = os.path.join(RESEARCH, fn)
        if os.path.exists(p):
            corpus += open(p, encoding="utf-8", errors="ignore").read() + "\n"
    names = Counter()
    for m in LAMBDA_RE.finditer(corpus):
        fn = m.group(1)
        scopes = [p for p in m.group(2).split("@") if p]
        if fn.startswith("lambda") or "$" in fn:
            continue
        full = "::".join(list(reversed(scopes)) + [fn])
        names[full] += 1

    out = sorted(names)
    with open(os.path.join(RESEARCH, "leaked_function_names.txt"), "w", encoding="utf-8") as f:
        f.write("\n".join(out))
    print("[*] lambda-leaked function names: %d" % len(out))

    strs = open(os.path.join(RESEARCH, "strings_ascii.txt"), encoding="utf-8", errors="ignore").read().splitlines()
    named = []
    for line in strs:
        if line.startswith(".?A"):
            continue
        hits = CPPNAME_RE.findall(line)
        if hits:
            named.append(line)
    named = sorted(set(named))
    with open(os.path.join(RESEARCH, "named_log_strings.txt"), "w", encoding="utf-8") as f:
        f.write("\n".join(named))
    print("[*] log/assert strings carrying a Scope::Function name: %d" % len(named))

    if len(sys.argv) > 1:
        kws = [k.lower() for k in sys.argv[1:]]
        print("\n--- lambda-leaked names matching %s ---" % ", ".join(kws))
        for n in out:
            if any(k in n.lower() for k in kws):
                print("  " + n)


if __name__ == "__main__":
    main()
