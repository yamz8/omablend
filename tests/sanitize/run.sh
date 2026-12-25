#!/bin/bash
# Runs the tests of a build made with OMABLEND_SANITIZE, and fails for anything
# the sanitizers say, in the tests or in the programs they start:
#
#   cmake -S . -B build-asan -DOMABLEND_SANITIZE=address,undefined && cmake --build build-asan
#   tests/sanitize/run.sh build-asan [ctest's options, such as -R scene]
#
# What they say goes to files, as a test may expect the program it starts to
# fail and would hide it.
#
# A build with OMABLEND_SANITIZE=thread always has reports, to be read by hand.
# Qt, Embree and TBB aren't built for it, so it can't see how they wait for each
# other, and what one of their threads leaves for the next looks like a race. One
# of ours has code of ours on both sides, not only on one. They aren't left out by
# library, as Qt is in nearly every stack, and ours would be left out with them.
here=$(dirname "$(realpath "$0")"); build=$(realpath "$1") || exit 2; shift
grep -q '^OMABLEND_SANITIZE:STRING=.' "$build/CMakeCache.txt" || { echo "$build has no sanitizers"; exit 2; }
said=$build/sanitizers; rm -rf "$said"; mkdir -p "$said"
# Freed memory is held back to catch who still uses it: 64 MB of it rather than
# 256, as several tests run side by side.
export ASAN_OPTIONS="log_path=$said/address:quarantine_size_mb=64:detect_stack_use_after_return=1:$ASAN_OPTIONS"
export UBSAN_OPTIONS="log_path=$said/undefined:print_stacktrace=1:$UBSAN_OPTIONS"
export LSAN_OPTIONS="suppressions=$here/leaks.txt:print_suppressions=0:$LSAN_OPTIONS"
export TSAN_OPTIONS="log_path=$said/thread:second_deadlock_stack=1:exitcode=0:report_signal_unsafe=0:$TSAN_OPTIONS"
# Embree's threads come from TBB, which loads a library in a way the sanitizers
# end the program for, unless it is told.
export TBB_ENABLE_SANITIZERS=1
export QT_QPA_PLATFORM=offscreen
# The tests' own limits on time are for a build without sanitizers.
export QTEST_FUNCTION_TIMEOUT=1200000
ctest --test-dir "$build" --timeout 3600 --output-on-failure "$@"; code=$?
reports=$(find "$said" -type f -size +0 | wc -l)
[ "$reports" = 0 ] && echo "The sanitizers had nothing to say" || { echo "$reports reports in $said:"; grep -hE "^SUMMARY|runtime error" -r "$said" | sort | uniq -c | sort -rn | head -40; code=1; }
exit $code
