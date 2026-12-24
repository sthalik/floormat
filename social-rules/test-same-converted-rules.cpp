// Compares the rules and the errors that a text gives at compile time and at run time.
#include "lisp-world.hpp"
#include "lisp-heap-rules.hpp"
#include <cstdio>
[[noreturn]] void rule_error(const char* message)
{
    std::puts(message);
    std::abort();
}

namespace lisp = floormat::lisp;
using floormat::StringView;

constexpr const char* texts[]{
#include TEXTS
};
constexpr StringView text_at(usize i) { return {texts[i], __builtin_strlen(texts[i])}; }

struct converted_text
{
    rule_sizes sizes{};
    std::array<char, 300> message{};
    usize message_size = 0;
};
template<usize I> struct compiled_text
{
    static constexpr auto tree = lisp::read_text<300>(text_at(I));

    static constexpr converted_text with_message(const lisp::error_message& message)
    {
        converted_text x;
        for (char ch : StringView{message})
            x.message[x.message_size++] = ch;
        return x;
    }
    template<auto P, typename... Rules> static constexpr auto convert(lisp::list_type<0, P, Rules...>)
    {
        lisp::rule_matcher<names> matcher{{.names = {names.data(), names.size()}, .file_name = {}}};
        if constexpr (sizeof...(Rules) == 1)
            matcher.convert(Rules...[0]{}, P.of_item[0]);
        return matcher;
    }
    static constexpr converted_text value = [] {
        if constexpr (tree.has_error())
            return with_message(message_of(tree));
        else
        {
            auto matcher = convert(lisp::type_of<tree>{});
            if (matcher.has_error())
                return with_message(matcher.error);
            std::array rules{matcher.r.view()};
            auto message = lisp::message_of(check_termination(rules), {rules.data(), rules.size()}, {names.data(), names.size()});
            return message.size() ? with_message(message) : converted_text{.sizes = matcher.r.sizes()};
        }
    }();
    static constexpr auto arrays = [] {
        if constexpr (value.message_size)
            return rule_arrays<rule_sizes{}>{heap_rule{}};
        else
            return rule_arrays<value.sizes>{convert(lisp::type_of<tree>{}).r};
    }();
};

static bool is_same_node(const node& a, const node& b)
{
    return a.kind == b.kind && a.col == b.col && a.slot == b.slot && a.arg == b.arg && a.literal == b.literal && a.id == b.id && a.fn == b.fn;
}
static bool is_same_source(const row_source& a, const row_source& b) { return a.fn == b.fn && a.id == b.id && a.range == b.range; }
static bool is_same_step(const plan_step& a, const plan_step& b) { return a.source == b.source && a.key == b.key; }
static bool is_same_level(const condition_level& a, const condition_level& b)
{
    return a.level == b.level && a.first_test_level == b.first_test_level;
}
template<typename T, typename F> static bool has_same_items(floormat::ArrayView<const T> a, floormat::ArrayView<const T> b, F is_same)
{
    return std::equal(a.begin(), a.end(), b.begin(), b.end(), is_same);
}
static bool is_same_rule(const rule& a, const rule& b)
{
    return has_same_items(a.t.nodes, b.t.nodes, is_same_node) && has_same_items(a.from, b.from, is_same_source)
        && has_same_items(a.conj, b.conj, std::equal_to{}) && has_same_items(a.set, b.set, std::equal_to{})
        && has_same_items(a.plan_steps, b.plan_steps, is_same_step) && has_same_items(a.condition_levels, b.condition_levels, is_same_level)
        && a.target == b.target && a.location.line == b.location.line && a.location.column == b.location.column
        && a.num_unified_pairs == b.num_unified_pairs && a.is_termination_assumed == b.is_termination_assumed;
}

int main()
{
    u32 num_rules = 0, num_errors = 0, num_differences = 0;
    [&]<usize... I>(std::index_sequence<I...>) {
        ([&] {
            static constexpr auto& compiled = compiled_text<I>::value;
            auto read = lisp::read_rules(text_at(I), {}, {names.data(), names.size()});
            StringView message{compiled.message.data(), compiled.message_size};
            num_errors += read.has_error();
            num_rules += u32(read.rules.size());
            bool is_same = lisp::is_same_text(message, read.error) && (read.rules.size() != 1 || is_same_rule(compiled_text<I>::arrays.view(), read.rules[0]));
            if (!is_same && num_differences++ < 10)
                std::printf("%s\n  at compile time: %.*s\n  at run time: %.*s\n", texts[I], int(message.size()), message.data(),
                            int(read.error.size()), read.error.data());
        }(), ...);
    }(std::make_index_sequence<std::size(texts)>{});
    std::printf("%u rules, %u errors, %u differences\n", num_rules, num_errors, num_differences);
    return num_differences || !num_rules || !num_errors;
}
