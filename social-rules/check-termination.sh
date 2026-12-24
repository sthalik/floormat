# Every line but "none" is a deliberate mistake that at least one of the two tests has to notice.
cd "$(dirname "$0")"; out=${out:-$(mktemp -d)}
. ./include-flags.sh
python -I check-termination.py "$out" || exit 1
flags="$include_flags -std=c++26 -fno-rtti -Wno-missing-braces -Wno-undefined-internal"
for directory in "$out"/*/
do
    (
        cd "$directory" || exit
        timeout 100 clang++ $flags -fsyntax-only test-termination.cpp > fixed.txt 2>&1
        timeout 100 clang++ $flags -O2 test-random-termination.cpp $warning_source -o random.exe > build.txt 2>&1 || echo "build failed"
        timeout 60 ./random.exe 0 20000 > random.txt 2>&1; status=$?
        echo "$(basename "$directory"): $(grep -c error: fixed.txt) errors, random test exit $status, $(tail -n 1 random.txt)"
    ) &
done
wait
