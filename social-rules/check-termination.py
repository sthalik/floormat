# Writes a copy of the engine for each deliberate mistake in termination.hpp, and one without a mistake.
import os
import shutil
import sys

out = sys.argv[1]
mistakes = {
    "none": ("", ""),
    "calculated-from-assumed-column": ("can_make_new_value(x) ? is_finite : assumed", "assumed"),
    "any-over-another-table": ("own_row.kind != op::any || own_row.fn != r.target", "own_row.kind != op::any"),
    "any-with-endless-columns": (" && has_finite_values(r, added, is_finite);", ";"),
    "any-with-other-values": ("ret &= is_compared_with_added;", ""),
    "id-from-nothing": ("if (is_new_id(x))\n", "if (false)\n"),
    "list-from-nothing": ("if (x.kind == op::value && predicate(", "if (false && predicate("),
    "equal-to-endless-column": ("return has_finite_values(r, j, assumed, max_equalities - 1);", "return j >= 0;"),
    "last-rule-left-out": ("i < num_rules; i++)\n                {", "i + 1 < num_rules; i++)\n                {"),
}
with open("termination.hpp", encoding="utf-8", newline="") as f:
    check = f.read()
with open("operator-tree.hpp", encoding="utf-8", newline="") as f:
    engine = f.read()
assert engine.count("consteval rule set(") == 1
for name, (old, new) in mistakes.items():
    assert not old or check.count(old) == 1, name
    os.mkdir(f"{out}/{name}")
    with open(f"{out}/{name}/termination.hpp", "w", encoding="utf-8", newline="") as f:
        f.write(check.replace(old, new) if old else check)
    with open(f"{out}/{name}/operator-tree.hpp", "w", encoding="utf-8", newline="") as f:
        f.write(engine.replace("consteval rule set(", "constexpr rule set("))
    for file in ("reserve-rows.hpp", "test-termination.cpp", "test-random-termination.cpp"):
        shutil.copy(file, f"{out}/{name}")
