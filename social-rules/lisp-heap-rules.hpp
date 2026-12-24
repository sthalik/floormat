#pragma once
#include "lisp-rules.hpp"

namespace floormat::lisp {

struct heap_rules
{
    HeapArray<rule[]> rules; // Their locations have no file name.
    error_message error;

    bool has_error() const;
};

// Pass the other rules that run on the same world too, because two sets that both stop may not stop together.
heap_rules read_rules(StringView text, StringView file_name, ArrayView<const named_item> names,
                      ArrayView<const rule> other_rules = {});

} // namespace floormat::lisp
