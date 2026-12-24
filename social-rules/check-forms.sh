cd "$(dirname "$0")"
. ./include-flags.sh
X="timeout 100 clang++ $include_flags -std=c++26 -fno-rtti -Wno-missing-braces -Wno-undefined-internal -fsyntax-only -ferror-limit=2"
for f in 1 2 3 4; do for h in 0 1; do $X -DFORM=$f -DHAS_CHECK=$h timed-rule.cpp 2>&1 | grep -m2 -A2 error: | cut -c1-300; done; done
for v in "-DFORM=2" "-DFORM=1" "-DFORM=3" "-DFORM=2 -DHAS_OWN_ROWS=1" "-DFORM=3 -DHAS_OWN_ROWS=1" "-DFORM=3 -DHAS_ONE_TYPE=1"; do $X $v twenty-rules.cpp 2>&1 | grep -m2 -A2 error: | cut -c1-300; done; echo checked
