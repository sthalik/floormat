cd "$(dirname "$0")"; mkdir -p mistakes
M='claims(who, event, suspect, source::sight, anything), acquainted(who, other), !claims(other, event, anything, anything, anything), can_tell(who, other, suspect)'
H='claims, other, event, suspect, source::gossip, who'
t() { v=$1; n=$2; { cat $v.txt; sed '/^constexpr u64 killer_/,$d' scenario.txt; echo "constexpr int f() { table<claim, 8> claims; table<acquaintance, 8> acquainted; auto can_tell = cpp_test{[](u64 a, u64 b, u64 c) { return a != b && b != c; }}; auto critters_near = cpp_rows{[](auto&& yield, u64 who) { yield(who + 1); }};
 auto [who, other, event, suspect, third] = vars<u64, u64, u32, u64, u64>(); $5 derive($3).when<true>($4); return 0; } static_assert(f() == 0);"; } > mistakes/$v-$n.cpp
 timeout 60 clang++ -std=c++26 -fsyntax-only -Wno-missing-braces -ferror-limit=1 mistakes/$v-$n.cpp > mistakes/$v-$n.log 2>&1; x=$?
 echo "$n | $v | $([ $x = 0 ] && echo COMPILES || echo "error, $(wc -l < mistakes/$v-$n.log) lines") | $(grep -m1 'error:' mistakes/$v-$n.log | sed 's/.*error: //' | cut -c1-120)"; }
for v in list-new list-checked; do
{ t $v 00-correct-rule "$H" "$M" & t $v 01-misspelt-variable "$H" "${M/acquainted(who/acquainted(whoo}" & t $v 02-event-compared-with-critter "$H" "${M/acquainted(who/acquainted(event}" & t $v 03-number-in-enum-column "$H" "${M/source::sight/1}" &
t $v 04-function-argument-type "$H" "${M/can_tell(who, other/can_tell(who, event}" & t $v 05-unbound-in-condition "$H" "${M/can_tell(who, other/can_tell(who, third}" & wait
t $v 06-unbound-in-result "${H/other/third}" "$M" & t $v 07-unbound-in-row-function "$H" "$M, critters_near(suspect, third)" & t $v 08-column-left-out "claims, other, event, suspect, source::gossip" "$M" & t $v 09-one-value-too-many "claims, other, other, event, suspect, source::gossip, who" "$M" &
t $v 10-goal-used-as-bool "$H" "$M" "if (acquainted(who, other)) return 1;" & t $v 11-swapped-same-type "claims, suspect, event, other, source::gossip, who" "$M" & t $v 12-event-in-critter-column-of-result "claims, event, event, suspect, source::gossip, who" "$M" & t $v 13-row-function-argument-type "$H" "claims(who, event, suspect, source::sight, anything), critters_near(other, event)" & wait; }; done | sort
cat list-checked.txt scenario.txt > check-list-checked.cpp; timeout 60 clang++ -std=c++26 -fsyntax-only -Wno-missing-braces -ferror-limit=3 check-list-checked.cpp > check-list-checked.log 2>&1; echo "telling test with checks: exit $?"; grep -m2 error check-list-checked.log | cut -c1-200
