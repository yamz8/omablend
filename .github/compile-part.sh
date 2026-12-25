#!/bin/bash
set -euo pipefail

# Compiles one of several parts of the app and its tests, to fill the compiler's
# cache: compile-part.sh 0 6 is the first of six. Every file goes to the part with
# the least to do so far, the largest first; Qt's headers are most of what a small
# one takes, so each counts as some 40 KB more than it is.
part=$1 parts=$2
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release >/dev/null
ninja -C build -t targets all | sed -nE 's/^(CMakeFiles\/[^:]*\.(cpp|c)\.o): .*/\1/p' | sort -u |
  while read -r object; do
    source=${object#*.dir/}
    echo "$(($(stat -c %s "${source%.o}" 2>/dev/null || echo 0) + 40000)) $object"
  done | sort -k1,1nr -k2 |
  awk -v part="$part" -v parts="$parts" '{
    least = 0
    for (i = 1; i < parts; ++i) if (load[i] < load[least]) least = i
    load[least] += $1
    if (least == part) print $2
  }' > build/part.txt
echo "Part $part of $parts: $(wc -l < build/part.txt) files"
xargs ninja -C build -j"$(nproc)" < build/part.txt
