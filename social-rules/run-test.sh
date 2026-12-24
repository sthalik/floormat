cd "$(dirname "$0")"; out=${out:-$(mktemp -d)}
name=$1; shift
. ./include-flags.sh
timeout 170 clang++ $include_flags -std=c++26 -fno-rtti -Wno-missing-braces -Wno-undefined-internal -O1 -g -fsanitize=undefined "$@" "$name.cpp" $warning_source -o "$out/$name.exe" > "$out/$name.build" 2>&1 || { echo "build failed"; grep -m6 -A3 'error:' "$out/$name.build" | cut -c1-400; exit 1; }
timeout 60 "$out/$name.exe" > "$out/$name.log" 2>&1; echo "$name exit $?"; cut -c1-300 "$out/$name.log" | head -30
