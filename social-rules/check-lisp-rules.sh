# usage: floormat=CHECKOUT [run=COMMAND] [link_flags=FLAGS] check-lisp-rules.sh OUT PART…
# CHECKOUT needs a built build/clang-release. OUT is an empty directory. COMMAND runs each test.
cd "$(dirname "$0")" || exit
out=$1; shift
. ./include-flags.sh
flags="$include_flags -std=c++26 -fno-rtti -Wall -Wextra -Wno-missing-braces -Wno-undefined-internal -Wno-logical-op-parentheses
    -Wno-missing-designated-field-initializers -include compat/prelude.hpp"
sanitizers="-O1 -g -fsanitize=undefined,address"

compile() # name, flags and sources
{
    name=$1; shift
    timeout 170 clang++ $flags "$@" > "$out/$name.build" 2>&1
}
run_test() # name, source, directory of the headers, flags
{
    if compile "$1" $4 $sanitizers $3/$2.cpp $3/lisp-heap-rules.cpp ../lisp/heap-tree.cpp $floormat/compat/scratch-buffer.cpp $floormat/compat/spinlock.cpp $floormat/compat/atomic.cpp $linked_files -fuse-ld=lld $link_flags -o "$out/$1.exe"
    then
        timeout 60 $run "$out/$1.exe" > "$out/$1.log" 2>&1
        echo "$1: exit $?, $(tail -${LINES_SHOWN:-2} "$out/$1.log" | cut -c1-200 | tr '\n' '|')"
    else
        echo "$1: not built, $(grep -m1 -o 'error: .*' "$out/$1.build" | cut -c1-200)"
    fi
}
# The mistake is noticed when a test doesn't build or exits with an error.
defect() # name, file, perl edit
{
    copy=$out/$1/social-rules
    mkdir -p "$copy" "$out/$1/lisp" && cp ./*.hpp ./*.cpp "$copy" && cp ../lisp/*.hpp "$out/$1/lisp" && perl -0pi -e "$3" "$copy/$2"
    if cmp -s "$2" "$copy/$2"
    then
        echo "$1: THE EDIT CHANGED NOTHING"
    else
        result=$(run_test "$1-messages" test-lisp-rule-errors "$copy")
        case $result in *": exit 0,"*) result=$(run_test "$1-rows" test-same-lisp-rules "$copy");; esac
        case $result in *": exit 0,"*) result=$(run_test "$1-unify" test-unify "$copy");; esac
        case $result in *": exit 0,"*) result=$(run_test "$1-long" test-long-rules "$copy");; esac
        echo "$result" | grep -q "not built\|exit [1-9]" && echo "$1: noticed" || echo "$1: NOT NOTICED"
        echo "$result" | grep "not built\|exit [1-9]" | cut -c1-${WIDTH_SHOWN:-230} | sed 's/^/    /'
    fi
}
for part; do
case $part in
syntax)
    for mistake in 0 1 2 3 4 5; do
        compile "syntax-$mistake" -fsyntax-only -DMISTAKE=$mistake test-lisp-rules.cpp
        echo "mistake $mistake: exit $?"; grep -o 'error: .*' "$out/syntax-$mistake.build" | cut -c1-260
    done ;;
messages) run_test messages test-lisp-rule-errors . ;;
rows) run_test rows test-same-lisp-rules . ;;
random) run_test random test-random-lisp-rules . ;;
unify) run_test unify test-unify . ;;
long) run_test long test-long-rules . ;;
converters)
    run_test random-texts test-random-lisp-rules . > /dev/null
    for first in 0 1000000 2000000 3000000; do
        "$out/random-texts.exe" 100 $first > "$out/texts-$first.inl"
        run_test converters-$first test-same-converted-rules . "-DTEXTS=\"$out/texts-$first.inl\"" &
    done; wait ;;
machine-code)
    export flags out
    for level in O2 O3; do for rule in $(seq 0 23); do for is_lisp in 0 1; do
        echo "$level $rule $is_lisp"
    done; done; done | xargs -P ${jobs:-4} -L 1 sh -c 'name=$out/$0-$1-$2
        timeout 100 clang++ $flags -$0 -DRULE_INDEX=$1 -DIS_LISP=$2 -c test-same-machine-code.cpp -o "$name.o" 2> "$name.build" || exit 0
        llvm-objdump -dr --no-show-raw-insn --no-leading-addr -M intel "$name.o" | grep -v "file format" > "$name.asm"'
    num_same=0
    for level in O2 O3; do for rule in $(seq 0 23); do
        if [ -s "$out/$level-$rule-0.asm" ] && cmp -s "$out/$level-$rule-0.asm" "$out/$level-$rule-1.asm"
        then
            num_same=$((num_same + 1))
        else
            echo "rule $rule at -$level: no machine code, or not the same"
        fi
    done; done
    echo "machine code: $num_same of 48 the same" ;;
defects-1)
    defect end-of-list-ignored rule-builder.hpp 's/if \(column < row\.table->parameters\.size\(\)\)\n            add_comparison\(list, op::equal/if (false)\n            add_comparison(list, op::equal/'
    defect list-order-unchecked rule-builder.hpp 's/if \(!can_order_lists\(\)\)/if (false)/'
    defect type-negated-condition-ignored lisp-rules.hpp 's/IsNegated \? add_negation\(call\) : call/call/'
    defect loader-negated-member lisp-heap-rules.cpp 's/parts\[2\], !is_negated\)/parts[2], true)/' ;;
defects-2)
    defect list-value-can-be-0 rule-builder.hpp 's/if \(x\.kind == item_kind::variable\)\n            add_comparison/if (false)\n            add_comparison/'
    defect 0-in-every-list rule-builder.hpp 's/r\.t\[value\]\.kind == op::literal && r\.t\[value\]\.literal\)/true)/'
    defect unlimited-depth rule-builder.hpp 's/num_open_calls == max_nested_calls/false/'
    defect loader-listed-value-not-compared lisp-heap-rules.cpp 's/v && v->row\.slot == slot/v/' ;;
defects-3)
    defect long-list-cut-off rule-builder.hpp 's/&& num_columns > num_columns_left/&& false/'
    defect largest-number-rejected rule-builder.hpp 's/u64\(value\) > type\.max_value/u64(value) >= type.max_value/'
    defect type-next-argument lisp-rules.hpp 's/\(\(i\+\+ == indices\[column\] \? match_argument/((++i == indices[column] ? match_argument/'
    defect loader-negated-condition-ignored lisp-heap-rules.cpp 's/is_negated \? add_negation\(call\) : call/call/' ;;
defects-4)
    defect rest-compared-too-short rule-builder.hpp 's/std::max\(v->num_columns, u32\(/std::min(v->num_columns, u32(/'
    defect type-negated-equality lisp-rules.hpp 's/P\.of_item\[2\], !IsNegated, at/P.of_item[2], true, at/'
    defect type-position-of-row lisp-rules.hpp 's/match_argument\(list, row, column, Items\{\}, P\.of_item\[i - 1\]\)/match_argument(list, row, column, Items{}, P.of_item[0])/' ;;
defects-5)
    defect repeated-variable rule-builder.hpp 's/v->is_from\(row, column\)\)\n            v->num_uses/v->row.slot == row.slot)\n            v->num_uses/'
    defect type-negated-inequality lisp-rules.hpp 's/P\.of_item\[2\], IsNegated, at/P.of_item[2], false, at/'
    defect type-rest-position lisp-rules.hpp 's/match_rest\(list, row, column \+ sizeof\.\.\.\(Items\), Rest\{\}, P\.of_item\[sizeof\.\.\.\(Items\)\]\)/match_rest(list, row, column + sizeof...(Items), Rest{}, P.of_item[0])/'
    defect loader-other-rules-ignored lisp-heap-rules.cpp 's/find_endless_rule\(all_rules, names\)/find_endless_rule({all_rules.get(), new_rules.size()}, names)/' ;;
defects-6)
    defect same-row-id rule-builder.hpp 's/\{&table, int\(r\.from\.size\(\)\)\}/{&table, 0}/'
    defect type-negated-member lisp-rules.hpp 's/list->type\}\), !IsNegated\)/list->type}), true)/'
    defect type-termination-assumed lisp-rules.hpp 's/(constexpr void convert\(Rule x, text_position at\) \{ convert_rule\(x, at\);)/$1 r.is_termination_assumed = true;/'
    defect loader-file-name-kept lisp-heap-rules.cpp 's/ret\.rules\[i\]\.location\.file_name = \{\};//' ;;
defects-7)
    defect sign-lost rule-builder.hpp 's/\.literal = u64\(value\)\}\)/.literal = u32(value)})/'
    defect type-listed-value-not-compared lisp-rules.hpp 's/v && v->row\.slot == slot/v/'
    defect loader-negated-equality lisp-heap-rules.cpp 's/is_same_text\(name, "="_s\) != is_negated/is_same_text(name, "="_s)/'
    defect loader-termination-assumed lisp-heap-rules.cpp 's/r\.is_termination_assumed = is_assumed/r.is_termination_assumed = true/' ;;
defects-8)
    defect unify-nobody-with-unknown operator-tree.hpp 's/if \(a != b && \(!a \|\| !b\)\)/if (false)/'
    defect unify-shorter-list-only rule-builder.hpp 's/i < std::max\(a\.nodes\.size\(\), b\.nodes\.size\(\)\)/i < std::min(a.nodes.size(), b.nodes.size())/'
    defect unify-value-with-list rule-builder.hpp 's/if \(a\.is_list != b\.is_list\)/if (false)/'
    defect type-negated-unify lisp-rules.hpp 's/\*is_unknown, IsNegated, at/*is_unknown, false, at/' ;;
defects-9)
    defect unify-conditions-apart rule-builder.hpp 's/is_negated \? -1 : last_unified_pair/-1/'
    defect negated-unify-sees-replacements rule-builder.hpp 's/is_negated \? -1 : last_unified_pair/last_unified_pair/'
    defect unify-termination termination.hpp 's/ \|\| x\.kind == op::unify \|\| x\.kind == op::apply_substitution//'
    defect loader-negated-unify lisp-heap-rules.cpp 's/\*is_unknown, is_negated, x\.position/*is_unknown, false, x.position/' ;;
defects-10)
    defect interpreter-pairs-apart operator-tree.hpp 's/unify_pair\(w, x\.fn, apply_substitution\(t, x\.arg\[2\], arg\(0\), e\), apply_substitution\(t, x\.arg\[2\], arg\(1\), e\)/unify_pair(w, x.fn, arg(0), arg(1)/'
    defect compiled-last-replacement-only operator-tree.hpp 's/ *v = apply_substitution_compiled<[^\n]*\n//'
    defect new-value-not-replaced rule-builder.hpp 's/is_new_value && type == unknown_type/false/'
    defect new-rest-not-replaced rule-builder.hpp 's/set_column\(column \+ i, add_substitution\(value, [^\n]*\n/set_column(column + i, value);\n/' ;;
defects-11)
    defect first-test-of-pair-too-strict operator-tree.hpp 's/return unify_pair\(w, is_unknown, a, b, unused\)/return a == b/'
    defect negated-unify-last-pair-only rule-builder.hpp 's/add_operator\(op::both, is_unified, last_pair\)/last_pair/' ;;
defects-12)
    defect condition-tested-too-early operator-tree.hpp 's/known\.sources\[usize\(source\)\] = int\(k\) \+ 1/known.sources[usize(source)] = int(k)/'
    defect small-node-index operator-tree.hpp 's/nodes\.add\(x\); return size\(\) - 1/nodes.add(x); return i8(size() - 1)/' ;;
esac
done
