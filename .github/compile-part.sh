#!/bin/bash
set -euo pipefail

# Compiles one of several parts of the app and its tests, to fill the compiler's
# cache: compile-part.sh 0 8 is the first of eight. Asking Ninja for a test's
# object, or for the window's files as a source, builds the whole library before
# it. So Ninja only makes what Qt's moc does, and the rest is each file's own
# command, just as the build will run it.
part=$1 parts=$2
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DCMAKE_AUTOGEN_ORIGIN_DEPENDS=OFF >/dev/null
cd build
ninja -t targets all > targets.txt
# Runs the command of each target it is given, several at once.
run() { while read -r target; do ninja -t commands -s "$target"; done | tr '\n' '\0' | xargs -0 -P "$(nproc)" -n 1 bash -c; }
sed -nE 's/^([^/:]*_autogen): phony$/\1/p' targets.txt | xargs ninja -j"$(nproc)" >/dev/null
sed -nE 's/^([^/:][^:]*\/qrc_[^/:]*\.cpp): CUSTOM_COMMAND$/\1/p' targets.txt | run

# Every file goes to the part with the least to do so far, the largest first.
# Qt's headers are most of what a small one takes, so each counts as some 40 KB
# more than it is, and a picture or a font written out as bytes is quick for its
# size, so none counts as more than 200 KB.
sed -nE 's/^(CMakeFiles\/[^:]*\.(cpp|c)\.o): .*/\1/p' targets.txt | sort -u |
  while read -r object; do
    source=${object#*.dir/}
    size=$(stat -c %s "../${source%.o}" 2>/dev/null || echo 0)
    echo "$(((size < 200000 ? size : 200000) + 40000)) $object"
  done | sort -k1,1nr -k2 |
  awk -v part="$part" -v parts="$parts" '{
    least = 0
    for (i = 1; i < parts; ++i) if (load[i] < load[least]) least = i
    load[least] += $1
    if (least == part) print $2
  }' > part.txt
echo "Part $part of $parts: $(wc -l < part.txt) of $(grep -cE '^CMakeFiles/[^:]*\.(cpp|c)\.o: ' targets.txt) files"
xargs dirname < part.txt | sort -u | xargs mkdir -p
run < part.txt
