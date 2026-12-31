#!/usr/bin/env python3
"""No two types of the program have one name.

Two structs of one name in different files compile, and the linker then keeps one
of their destructors for both: memory is given back that never was taken. No
compiler says so without link-time optimisation. A type in a namespace without a
name, or inside another, is its own and is left out."""
import collections
import pathlib
import re
import sys

source = pathlib.Path(sys.argv[1] if len(sys.argv) > 1 else pathlib.Path(__file__).parent.parent / "src")
where = collections.defaultdict(set)
for path in sorted([*source.glob("*.h"), *source.glob("*.cpp")]):
    # The last of these can't be a digit separator, as in 1'000.
    text = re.sub(r'//[^\n]*|/\*.*?\*/|"(?:\\.|[^"\\\n])*"|(?<![0-9a-fA-F])\'(?:\\.|[^\'\\\n])*\'', "", path.read_text(), flags=re.S)
    depth = 0
    for line in text.split("\n"):
        found = re.match(r"(?:struct|class|enum class|enum)\s+(\w+)\b(?!::)[^;]*\{", line)
        if depth == 0 and found:
            where[found.group(1)].add(path.name)
        depth += line.count("{") - line.count("}")
twice = {name: files for name, files in where.items() if len(files) > 1}
for name, files in sorted(twice.items()):
    print(f"{name} is defined in {' and '.join(sorted(files))}")
print(f"{len(where)} types looked at")
sys.exit(1 if twice or len(where) < 100 else 0)
