cd "$1" || exit 1
. ./include-flags.sh
X="/usr/bin/clang++ $include_flags -std=c++26 -fno-rtti -Wno-missing-braces -Wno-undefined-internal"
S="-fsanitize=undefined,bounds,address -fno-omit-frame-pointer -fno-optimize-sibling-calls"
instructions() { grep instructions "$1" | cut -d, -f1; }
unit() {
    label=$1; shift
    perf stat -x, -e instructions:u -o p $X -O2 "$@" -c twenty-rules.cpp -o u.o 2> u.err || { echo "unit $label failed"; grep -m3 error: u.err | cut -c1-250; return; }
    printf "unit %s: %s M compiler instructions, " "$label" $(( $(instructions p) / 1000000 )); size u.o | tail -1 | awk '{printf "text %s data %s,", $1, $2}'
    case $label in interpreted|compiled|typed) ;; *) echo; return;; esac
    for kind in release debug; do
        flags="-O3 -ggdb"; [ $kind = debug ] && flags="$flags $S"
        printf " %s" $kind
        for i in 1 2 3; do s=$EPOCHREALTIME; taskset -c 1 $X $flags "$@" -c twenty-rules.cpp -o u.o; e=$EPOCHREALTIME; printf " %d" $(( (${e/./} - ${s/./}) / 1000 )); done
    done; echo " ms"
}
forms=(- interpreted compiled typed by-hand)
for has_check in 1 0; do for form in 1 2 3 4; do
    exe=t-$form-$has_check
    $X -O2 -DFORM=$form -DHAS_CHECK=$has_check timed-rule.cpp $warning_source -o $exe 2> t.err || { echo "$exe failed"; grep -m3 error: t.err | cut -c1-250; continue; }
    for scene in a b c; do
        perf stat -x, -e instructions:u -o p1 ./$exe $scene r 100 > /dev/null; perf stat -x, -e instructions:u -o p2 ./$exe $scene r 1100 > /dev/null
        echo "rule ${forms[form]} check=$has_check scene $scene: $(( ($(instructions p2) - $(instructions p1)) / 1000 )) instructions, ns: $(taskset -c 1 ./$exe $scene r)"
    done
    if [ $form = 2 ] && [ $has_check = 0 ]; then for scene in a b c; do for mode in c m; do
        perf stat -x, -e instructions:u -o p1 ./$exe $scene $mode 100 > /dev/null; perf stat -x, -e instructions:u -o p2 ./$exe $scene $mode 1100 > /dev/null
        echo "mode $mode scene $scene: $(( ($(instructions p2) - $(instructions p1)) / 1000 )) instructions, ns: $(taskset -c 1 ./$exe $scene $mode)"
    done; done; fi
done; done
unit engine-array -DFORM=2 -DENGINE_ONLY
unit engine-typed -DFORM=3 -DENGINE_ONLY
unit interpreted -DFORM=1
unit compiled -DFORM=2
unit compiled-own-rows -DFORM=2 -DHAS_OWN_ROWS=1
unit typed-one-type -DFORM=3 -DHAS_ONE_TYPE=1
unit typed -DFORM=3
unit typed-own-rows -DFORM=3 -DHAS_OWN_ROWS=1
