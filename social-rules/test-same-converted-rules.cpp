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
    rule r{};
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
    template<auto P, typename... Rules> static constexpr converted_text convert(lisp::list_type<0, P, Rules...>)
    {
        lisp::rule_matcher<names> matcher{{.names = {names.data(), names.size()}, .file_name = {}}};
        if constexpr (sizeof...(Rules) == 1)
            matcher.convert(Rules...[0]{}, P.of_item[0]);
        std::array<rule, 1> rules{matcher.r};
        if (matcher.has_error())
            return with_message(matcher.error);
        auto message = lisp::message_of(check_termination(rules), {rules.data(), rules.size()}, {names.data(), names.size()});
        if (message.size())
            return with_message(message);
        else
            return {matcher.r};
    }
    static constexpr converted_text value = [] {
        if constexpr (tree.has_error())
            return with_message(message_of(tree));
        else
            return convert(lisp::type_of<tree>{});
    }();
};

static bool is_same_node(const node& a, const node& b)
{
    return a.kind == b.kind && a.col == b.col && a.slot == b.slot && a.arg == b.arg && a.literal == b.literal && a.id == b.id && a.fn == b.fn;
}
static bool is_same_rule(const rule& a, const rule& b)
{
    for (usize i = 0; i < a.t.n.size(); i++)
        if (!is_same_node(a.t.n[i], b.t.n[i]))
            return false;
    for (usize i = 0; i < a.from.size(); i++)
        if (a.from[i].fn != b.from[i].fn || a.from[i].id != b.from[i].id || a.from[i].range != b.from[i].range
            || a.plans[i].order != b.plans[i].order || a.plans[i].key != b.plans[i].key || a.plans[i].level != b.plans[i].level)
            return false;
    return a.t.count == b.t.count && a.from_count == b.from_count && a.conj_count == b.conj_count && a.width == b.width && a.conj == b.conj
        && a.set == b.set && a.target == b.target && a.location.line == b.location.line && a.location.column == b.location.column
        && a.is_termination_assumed == b.is_termination_assumed;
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
            bool is_same = lisp::is_same_text(message, read.error) && (read.rules.size() != 1 || is_same_rule(compiled.r, read.rules[0]));
            if (!is_same && num_differences++ < 10)
                std::printf("%s\n  at compile time: %.*s\n  at run time: %.*s\n", texts[I], int(message.size()), message.data(),
                            int(read.error.size()), read.error.data());
        }(), ...);
    }(std::make_index_sequence<std::size(texts)>{});
    std::printf("%u rules, %u errors, %u differences\n", num_rules, num_errors, num_differences);
    return num_differences || !num_rules || !num_errors;
}
