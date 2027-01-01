# Lisp reader and rules

Reads Lisp text into a tree, at compile time or at run time. A tree read at compile time can also be turned into a C++ type. Animation and wall definitions and the lists of ground, wall, scenery and vobj atlases are written in it. It is also meant for NPC rules, and maybe for scripts.

Rules written in C++ source are matched on their type at compile time and become machine code. An interpreter runs only the rules that are loaded at run time. This is settled.

```cpp
#include "lisp/types.hpp"

constexpr auto rules = floormat::lisp::read_literal(R"(
    (<- (claims $l $event $suspect [$t $x])
        (claims $t $event $suspect [$x])
        (acquainted $t $l)
        (!= $l $x))
)");                                              // text -> value
using rules_type = floormat::lisp::type_of<rules>; // value -> type
```

In this rule, a listener `$l` learns what their acquaintance `$t` claims about an event. `[$t $x]` lists who told whom, the latest teller first. It matches exactly two tellers, and `[$t $x . $earlier]` matches two or more.

- `reader.hpp` reads text into a tree. It uses `character.hpp`, `fixed-point.hpp` and `symbol-table.hpp`.
- `error-message.hpp` writes the text of an error.
- `types.hpp` turns a tree into a type.
- `heap-tree.hpp` and `heap-tree.cpp` read text at run time.
- `writer.hpp` and `writer.cpp` write text at run time. They use `decimal.hpp`.

## Syntax

**Lists** go in `()`, `[]` or `{}`. The closing bracket has to match the opening one, and the tree keeps which kind it was. A `.` before the last item marks that item as the rest of the list: `(a b . $rest)`. As in Lisp, a list after the dot continues the list around it, so `(foo . (bar . (baz . ())))` is `(foo bar baz)`, and `(foo . (bar . baz))` is `(foo bar . baz)`. Some texts with dots are easy to misread:

- `(a . '())` is `(a quote ())`, because `'()` is `(quote ())`. A list ends in `. ()`.
- In `(a . [b])` the brackets differ, so the rest stays a list of its own. Scheme reads `(a b)`. An empty list after the dot ends any list, whatever its brackets.
- `(a .5)` is a list of two items, `a` and 0.5, while `(a . 5)` is a dotted list. `(a .(b))` is `(a b)`, but `(a .'b)` is an error, because a `'` doesn't end a name. A `,` does, so `(a .,b)` is `(a unquote b)`, where Guile reads a name `.,b`.

**Names** differ in upper and lower case. They may hold any UTF-8 character, which is compared byte by byte and never decoded, so invalid UTF-8 and a no-break space become part of the name. As in Common Lisp, `\` takes the next character literally and `|…|` takes everything up to the next `|`: `|sym|` is the name `sym`, and `|12|` is a name, never a number. A name can't start or end with an unescaped `.`, because `[$t .$up]` with its space missing would otherwise be a list of two items.

**Variables** are a `$` and a name: `$x`, `$12`, `$|a b|`. A `$` inside a name is an ordinary character, and `\$x` is a name.

**Numbers** are fixed-point, a signed 32-bit whole part and 32 bits of fraction. `1` and `1.0` are the same number. `+5` and `-.5` are numbers, `1.`, `1/2` and `1e5` are errors, because Common Lisp reads them as numbers and this reader can't. `1+`, `2k+1` and `12b` are names, and so is `1d5`, though Common Lisp reads it as a number too. A fraction takes at most 19 digits. Parsing, `*` and `/` round to nearest, with ties away from zero. An operation whose result is out of range doesn't compile, and aborts at run time.

**Booleans** are `#t` and `#f`.

**Characters** are `#\` and one of these:

- A single character, which may be white space or a bracket: `#\a`, `#\(`. The next character belongs to it too unless it ends a name, so `#\(a` is an error, as in R7RS.
- A name in any case: `alarm`, `backspace`, `delete`, `escape`, `newline`, `null`, `return`, `space` and `tab` from R7RS, `linefeed`, `page` and `rubout` from Common Lisp, `esc`, `nul` and `vtab` from R6RS.
- A lower-case `x` and a hexadecimal code: `#\x41` is `A`.

A character is one code point, so an `é` written as `e` and a combining accent is an error. `encode_utf8_character()` returns its UTF-8 bytes, for joining it to a string. In a file, write `#\space`: an editor that strips spaces at the end of a line turns `#\` and a space into the newline character.

**Strings** go in `"…"` and know the escapes `\"`, `\\`, `\n` and `\t`. A string that ends in `)` ends a plain `R"(…)"` literal, so such a text needs a delimiter: `R"x(…)x"`.

**Abbreviations** become lists with Scheme's names: `'x` is `(quote x)`, `` `x `` is `(quasiquote x)`, `,x` is `(unquote x)` and `,@x` is `(unquote-splicing x)`. A `'` quotes only at the start of an item. Inside or after a name it belongs to the name, so `don't`, `x'` and `$x'` are names or variables, `'Bob'` is `(quote Bob')`, and `(claims'a)` is a list of one name.

**Comments** run from `;` to the end of the line, or between `#|` and `|#`, which nest. Scheme's `#;` skips the item after it, such as a whole condition: `#;(!= $l $x)`. The skipped item still has to be valid, and nothing of it reaches the tree. `#;#;a b` skips both items. A `#` inside a name belongs to the name, so in `(a#;b)` the name is `a#`, and `;b)` is a comment. Only comments that Scheme or Common Lisp has are supported.

Any other `#…` at the start of an item is an error and stays free for later. `#(…)`, Scheme's vector, isn't needed because every list can be indexed. A control character in a name or a string is an error, except a tab or a line break in `|…|` or `"…"`, or after a `\` in a name.

## The tree

- A list is the index of its first item and a number of items, so it can be indexed and looped over with `items_of()`. There are no conses, and the reader joins the lists that dots would chain together. Conses would help macros keep the line numbers of the code they rearrange, but no macros are planned.
- An item holds its kind, its line and column, and a union of what only one kind needs. It takes 24 bytes.
- `text_of()` returns a name or a string's characters, with escapes resolved.
- `symbol_table` keeps names in order of first appearance and finds them by binary search. Each text has a table of its own, so symbol indices from two texts can't be compared, and a new name shifts later indices when a text is reloaded.
- No function recurses into lists, so nesting uses no stack.

At compile time, `read_literal()` returns a `syntax_tree` on `std::array`s, because a `constexpr` variable can't own heap memory. A text used only through its type or in constants leaves nothing in the object file. Code that indexes the tree at run time puts all of it into read-only data, unused entries included; `shrink_to_fit<rules>()` returns a copy without them.

At run time, `read_text(text, file_name, first_line)` returns a `heap_syntax_tree` on `HeapArray`s. Each array is allocated at the most that a text of this length can need, 55 bytes per character in all, and the used part is copied into arrays of the exact size. There is no maximum length below 2 GiB, where it aborts. Items and views stay valid when the tree is moved. To reload a text, read it into a new tree, check it, and only then move it over the old one, so a typo leaves the old tree working.

## The type

`type_of<rules>` is a `list_type` of the text's top-level items. A list becomes `list_type<'(', Positions, Items...>`, or `dotted_list_type` when it has a `.`. `Positions` holds the line and column of each item, which error messages need, so the same rule written in two places is two types. The other items become `symbol_type<"x">`, `variable_type<"x">`, `number_type`, `string_type`, `boolean_type` and `character_type`. They hold no position, so a name has one type wherever it appears.

Every one of these types converts to `atom`, a plain struct with the item's kind and value. A function that takes an `atom` is therefore compiled once for all of them.

`rules` needs static storage: namespace scope, or `static constexpr`. Lists can nest up to about 1,000 deep, which is clang's limit on nested instantiations.

## Rules

```cpp
#include "lisp-heap-rules.hpp"
using namespace floormat::lisp;

constexpr auto names = make_names<&social::claims, &social::acquainted, &can_tell, &nobody>();
constexpr auto gossip = make_rules<names, rules>(); // matched on type_of<rules>
run_compiled<gossip, 0>(&w);                        // the machine code of the first rule

auto loaded = read_rules(text, "gossip.lisp", {names.data(), names.size()}, {gossip.data(), gossip.size()});
for (usize i = 0; i < loaded.rules.size(); i++)
    run(&w, loaded.rules[i]);                       // the interpreter
```

`make_names` takes the tables, C++ functions, constants and enumerators that rules can name. It finds their names in the text of `__PRETTY_FUNCTION__`, which differs between compilers, because clang 23 has no reflection.

`(<- new-row condition…)` adds the new row for every choice of rows that meets all conditions. The conditions are:

- `(table value…)`: the table has such a row. `(table {column value …})` names the columns, in any order. A column left out is an error unless the list ends with `. $_`, because it would silently match anything.
- `(function value…)`: a C++ function returns true.
- `(= a b)`, `(!= a b)` and `(member value $list)`.
- `(unify a b)`: two values or two lists can be the same once unknown people are identified. See "Unknown people".
- `(not condition)`, for any of the above.
- `(in $x (function value…))`: `$x` is each value in turn of the list that a C++ function returns.

A value is a variable, a number, `#t`, `#f`, a character, a constant's name, or a call of a C++ function. `$_` stands for any value. A variable used only once is an error unless its name starts with `_`, because it is probably misspelt.

A table can have its last columns written as one list, such as `[$t . $earlier]`, where `$earlier` is the rest of the list and may be empty. A rule adds no row when the new list would need more columns than the table has for it. The first 0 ends the list. A literal 0 or a constant that is 0 is an error there, but a variable or a function's result that is 0 ends the list early. No list has 0 as a member, so `(member $x $list)` is false when `$x` is 0 or the list is empty.

`(new-id)` in the new row marks a column that `commit()` numbers. Rules that might add rows forever are rejected, at compile time and in `read_rules()`. `(assume-termination rule)` accepts one that stops for a reason inside C++.

A rule can have any number of tables, conditions, variables and values, and a table any number of columns. A rule in C++ source is converted twice at compile time, first to count what it needs and then to fill arrays of that size. A rule loaded at run time uses heap arrays. What still ends:

- Calls can be nested 256 deep, because each level uses stack. The interpreter also uses stack for each table and each pair of values in `unify`, and doesn't check it.
- A rule in C++ source has to fit in the compiler's limit on steps (see "Limits at compile time"). The longest one in the tests, with 45 pairs of values in `unify` over 6 tables, takes between a quarter and half of clang's default.

Each form of a condition has its own overload in `rule_matcher`, which takes the type of the list. The resulting `rule` is used only as a template argument of `run_compiled`, so each rule becomes a function of its own, which never calls the interpreter.

The 24 rules in `lisp-and-cpp-rules.hpp` cover every kind of condition except `unify`, which rules written with C++ operators don't have. Compiled one at a time with clang at `-O2` and `-O3`, each gives exactly the same machine code as a C++ rule with the same conditions in the same order. Conditions in another order usually give different code. Lists also add comparisons that a C++ rule can leave out when another condition implies them: `[$first . $rest]` requires the first value to differ from 0, and `(member $x $list)` compares `$x` with 0 and with every column of the list, unused ones included.

`read_rules()` walks the items of the tree instead, because a text loaded at run time has no type. It gives the same rules and the same messages, and returns no rules when one of them is wrong.

### Unknown people

An unknown person is stored as an id with a mark, `unknown_person(n)` in the tests, and has the same id in every row that means them. A variable used twice, `=` and `member` compare stored ids. The same unknown person therefore matches, while two different ones never do, and neither does an unknown and a known person. 0 is nobody, never somebody unknown.

`(unify a b)` is true when both can be the same person, or both lists can name the same people in the same order. An unknown person can be anybody except nobody, so lists of different length never match. The world has to provide a C++ function `is_unknown` that takes one value and returns a bool.

```lisp
; only an example. It combines any two claims about an event that can name the same people, related or not.
(<- (guesses $who $event $suspect $tellers)
    (claims $who $event $suspect $tellers)
    (claims $who $event $other $others)
    (unify $suspect $other)
    (unify $tellers $others))
```

Bob heard from somebody that Alice did it, and from Dave that an unknown person did it. This rule adds the guess that Dave said Alice did it. Nothing suggests that the two claims are the same story, so an NPC with many claims about unknown people would collect many such guesses. Rules for a game should add conditions of their own, and neither the rule nor the columns of `claims` are meant to stay as they are.

- All `unify` conditions of a rule hold together: somebody who is Dave in one of them can't be Alice in another.
- Unknown people are replaced only in the new row, in every value of the type that `is_unknown` takes. The rule's other conditions compare stored ids, and rows stored earlier keep their unknowns. When both sides are unknown, the new row holds the id from `b`.
- `(not (unify a b))` is true when the two can't be the same. It replaces nothing and ignores what the rule's other `unify` conditions replace.
- A match is no proof. It shows only that two claims could be about the same people, so the new row belongs in a table of guesses. Among `claims`, it would be something nobody said.
- Every claim also matches itself, so `guesses` holds the plain claims too.
- Guesses can contradict each other. After a third claim, that Frank did it, Bob has one guess that names Alice and one that names Frank for the same unknown person. Rules only add rows, so what a rule concluded from the first guess stays after the second one arrives. An NPC should store only what can't be undone, such as an accusation already made, and work out the current suspect from all guesses each time. `find_only_suspect()` in `test-lisp-rules.cpp` does that, and returns nobody when two guesses name different known people. A rule can call it too, but still acts before a later claim arrives.
- The rule above combines two claims. When one claim names the suspect, another the teller and a third whom the teller heard it from, no guess holds all three. A rule with a third `claims` condition, and `unify` conditions between it and the first, finds that guess (`combine_three_claims` in `test-lisp-rules.cpp`). `test-long-rules.cpp` combines six.
- A rule that reads `guesses` to extend them (`extend_guesses`) also finds it, but can combine claims that contradict each other. A stored guess no longer says whom an unknown person was replaced by, so the same unknown person can be Alice in one step and Dave in the next.
- The rule above compares every two claims that a person has about an event. A rule with a third claim goes on to it only when the two chosen before it can name the same people.

## Errors

An error carries the file and line of the C++ source, and says where the other bracket is:

```
rules.cpp:12:15: expected ']' but found ')'; the '[' is at 12:12
```

`type_of` prints it with `static_assert`, and `message_of(tree)` returns it. Errors in rules have the same form, such as `there is no table or condition aquainted`, and one compile reports the first error of every wrong rule. A position can be off:

- The line is one too low for each line break between `read_literal(` and the opening quote.
- On the literal's first line, the column counts from the start of the text instead of the source line.
- In a macro's argument the line is wrong. `literal-line-numbers.cpp` shows what each compiler reports.
- Columns count bytes.

## Limits at compile time

Every compiler limits the steps of one constant evaluation. Each `read_literal()` has its own budget, so rules split over several literals don't add up. The conversion of each rule has its own budget too, also for rules in one text. The rule above, repeated in one text:

|                         | clang 23.1.8 | GCC 16.2.0 | cl 19.53        |
|-------------------------|--------------|------------|-----------------|
| Default limit           | 1,048,576    | 33,554,432 | about 1,048,576 |
| Steps per rule          | 2,124        | 30,474     | 2,130           |
| Most rules in one text  | 493          | 1,063      | 496             |

The rule counted here is the first one on this page. The numbers for GCC and `cl` were taken with an earlier version of the reader. The limit is raised with `-fconstexpr-steps=`, `-fconstexpr-ops-limit=` and `-constexpr:steps`. Steps grow linearly with the text, except that each new name moves the sorted indices after it. Rules with names or numbers of their own cost more; `timings/` has counts for ten kinds of rules, taken with an earlier version of the reader. Building the type lowers none of these maxima.

On clang, a rule takes about 2.6 ms to read and 5 ms to turn into a type. 300 rules in one text took 2.5 s and 200 MB in all.

`reader` and `symbol_table` hold plain pointers, because clang counts every call of a view's member as a step.

## Compilers

The reader's compile-time test passes with clang 23.1, on libstdc++ and on libc++. It passed with GCC 16.2.0 and `cl` 19.53 before lists held positions and items converted to `atom`, and hasn't been tried with them since. `cl` lacks `static_assert` messages that are expressions. clang-cl hasn't been tried. The run-time tests and the rules have been compiled with clang only.

## Tests

`floormat-test lisp-reader lisp-heap-tree lisp-writer` runs them.

- `lisp-reader`: most checks in `test/lisp-reader.cpp` are `static_assert`s. The run-time ones read every text of 6 characters from `()[]{}a`, random texts again after writing them out, pairs of numbers and every code point.
- `lisp-heap-tree` compares the run-time tree with the compile-time one, and reads `samples/life.cl`, Conway's Game of Life from CMU's AI Repository.
- `lisp-writer` reads back what the writer wrote: the files in `samples/`, random texts, names, characters and numbers.

Leave the step limit alone when compiling `test/lisp-reader.cpp`: with warnings off, clang takes 2.8 s at the default and over 100 s at 200 million, because it evaluates constant calls while it parses.

## Scripts in the same syntax

Undecided, and nothing is written: scripts would need an interpreter of their own, which tests for overflow before each operation, because `fixed_point` aborts. The syntax would suit scripts that list C++ commands with waits between them, such as quests and scenes. The state scripts of Uncharted 2 work this way: states, `(on (event) …)` handlers, and commands that run in order until a `[wait-…]`. Once a script needs arithmetic, loops or its own functions, taking a finished language such as daslang saves writing them here.

Such scripts need no garbage collector if a variable can hold only these values:

- **A number, a boolean or a character.**
- **A symbol.** All scripts need to share one table that only grows, and a save has to store the name, because indices change. The table stays small only if scripts can't make symbols from strings. Ruby allowed that, and those symbols were never freed until [2.2 moved them to the garbage-collected heap](https://bugs.ruby-lang.org/issues/9634).
- **An object id.** Ids are never reused, and `world::find_object()` returns an empty pointer for an object that is gone. `find_object<critter>()` throws when the id belongs to another type of object, so the interpreter has to check the type first.
- **A view into the script's own tree**, which includes the strings written in it. A reload replaces the tree, so a saved variable can't hold one.

Scripts then can't build lists or strings. A command that needs a composed text takes a format string and its arguments, and C++ builds and owns the result.

Lexical scoping is easy without closures: each `$x` gets a slot when the script is read, so a misspelt variable is an error at that point. A closure is [a vector of a code pointer and the captured values, with assigned variables in boxes on the heap](https://www.schemeworkshop.org/2012/papers/keep-hearn-dybvig-paper-sfp12.pdf). It has no fixed size, so something has to own it, and boxes are shared between closures. One that captures nothing is a constant, here a position in the tree. Handlers can be that kind and use the script's own variables.

A waiting script can be saved as the name of its state, the index of the command and the variables' values. An edited script restarts the state by name.
