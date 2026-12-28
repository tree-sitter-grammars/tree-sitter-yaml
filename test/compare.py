#!/usr/bin/env python3
"""Compare the parser with an older version on randomly mutated YAML files.

usage: test/compare.py [--schema core|json|legacy] [--seed N] [--count N] <old repo> <file.yaml>...

This is meant for refactorings of the grammar or scanner, for example with a worktree of the master branch and
the files of https://github.com/yaml/yaml-test-suite. It lists all files that only one version parses without
errors, or for which the trees differ, and exits with 1 if there are any. Requires the tree-sitter CLI.
"""

import argparse
import collections
import os
import random
import re
import subprocess
import sys
import tempfile
from pathlib import Path

FRAGMENTS = [
    "\n", "\n  ", " ", "\t", "\r\n", "- ", "-", "? ", ": ", ":", '"', "'", "#", " #c", "[", "]", "{", "}", ",",
    "|", ">", "|-\n", "&a ", "*a", "!!str ", "!t ", "---\n", "\n---\n", "...\n", "a", "1", "a: b", "\n- x", "\\", "%",
]


def mutate(text, sources):
    for _ in range(random.choice([1, 1, 2, 3])):
        kind = random.choices(["insert", "delete", "change line"], [5, 3, 2])[0]
        position = random.randrange(len(text) + 1)
        if kind == "insert":
            text = text[:position] + random.choice(FRAGMENTS) + text[position:]
        elif kind == "delete":
            text = text[:position] + text[position + random.choice([1, 1, 2, 5]):]
        else:
            lines = text.split("\n")
            i = random.randrange(len(lines))
            other = random.choice(sources).split("\n")[0]
            lines[i] = random.choice([" " + lines[i], lines[i][1:], lines[i] + other])
            text = "\n".join(lines)
    return text


def build(repo, output, schema):
    env = os.environ | {"CFLAGS": f"-DYAML_SCHEMA={schema}"}
    subprocess.run(["tree-sitter", "build", "-o", output, repo], check=True, env=env)


def parse(library, files):
    paths = library.with_suffix(".txt")
    paths.write_text("\n".join(files))
    command = ["tree-sitter", "parse", "--lib-path", library, "--lang-name", "yaml", "--paths", paths]
    output = subprocess.run(command, capture_output=True, encoding="utf8", errors="replace").stdout
    # a tree with errors is followed by a line with the path and the first error
    results = []
    for tree in re.split(r"^(?=\()", output, flags=re.MULTILINE)[1:]:
        tree, *error = re.split(r"\n(?=\S)", tree.strip())
        results.append((tree, bool(error)))
    if len(results) != len(files):
        sys.exit(f"{library}: only {len(results)} of {len(files)} files were parsed")
    return results


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--schema", default="core", choices=["core", "json", "legacy"])
    parser.add_argument("--seed", type=int, default=0)
    parser.add_argument("--count", type=int, default=2500)
    parser.add_argument("old_repo", type=Path)
    parser.add_argument("files", nargs="+", type=Path)
    args = parser.parse_args()
    random.seed(args.seed)

    directory = Path(tempfile.mkdtemp(prefix="tree-sitter-yaml-"))
    libraries = [directory / "old.lib", directory / "new.lib"]
    build(args.old_repo, libraries[0], args.schema)
    build(Path(__file__).parent.parent, libraries[1], args.schema)

    sources = [path.read_bytes().decode("utf8") for path in args.files]
    files = []
    for i in range(args.count):
        path = directory / f"{i}.yaml"
        path.write_bytes(mutate(random.choice(sources), sources).encode("utf8"))
        files.append(str(path))

    results = collections.Counter()
    failed = False
    for path, (old, old_error), (new, new_error) in zip(files, *(parse(library, files) for library in libraries)):
        if old_error and new_error:
            result = "both have errors"
        elif old == new:
            result = "same tree"
        else:
            result = "error only in old" if old_error else "error only in new" if new_error else "different trees"
            failed = True
            print(f"{result}: {path}")
        results[result] += 1
    print(", ".join(f"{result}: {count}" for result, count in results.items()))
    sys.exit(failed)


if __name__ == "__main__":
    main()
