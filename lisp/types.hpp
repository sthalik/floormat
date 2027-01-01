#pragma once
#include "error-message.hpp"
#include <utility>

namespace floormat::lisp {

template<usize N> struct fixed_string
{
    char chars[N]{};
    consteval fixed_string(const char (&s)[N]): fixed_string{StringView{s, N - 1}} {}
    consteval fixed_string(StringView s)
    {
        for (u32 i = 0; i < s.size(); i++)
            chars[i] = s[i];
    }
};
template<fixed_string Text> constexpr inline StringView view_of{Text.chars, sizeof(Text.chars) - 1};

// What an item of any kind but a list holds. The types below convert to it, so one function can take all of them.
struct atom
{
    item_kind kind = item_kind::list;
    StringView text{}; // a name, or a string's characters
    fixed_point number{};
    char32_t character = 0;
    bool is_true = false;
};
struct any_list
{
    constexpr operator atom() const { return {}; }
};

template<fixed_string Name> struct symbol_type
{
    constexpr operator atom() const { return {.kind = item_kind::symbol, .text = view_of<Name>}; }
};
template<fixed_string Name> struct variable_type
{
    constexpr operator atom() const { return {.kind = item_kind::variable, .text = view_of<Name>}; }
};
template<fixed_string Text> struct string_type
{
    constexpr operator atom() const { return {.kind = item_kind::string, .text = view_of<Text>}; }
};
template<fixed_point Value> struct number_type
{
    constexpr operator atom() const { return {.kind = item_kind::number, .number = Value}; }
};
template<bool Value> struct boolean_type
{
    constexpr operator atom() const { return {.kind = item_kind::boolean, .is_true = Value}; }
};
template<char32_t Value> struct character_type
{
    constexpr operator atom() const { return {.kind = item_kind::character, .character = Value}; }
};

// Where each item of a list starts. The rest of a dotted list comes last.
template<u32 N> struct item_positions
{
    text_position of_item[N ? N : 1]{};
};
// The list holds the positions, so a name's type is the same everywhere.
template<char Opener, auto Positions, typename... Items> struct list_type : any_list {};
template<char Opener, auto Positions, typename Rest, typename... Items> struct dotted_list_type : any_list {};

template<u32 N> consteval item_positions<N> positions_of(const item* first)
{
    item_positions<N> positions;
    for (u32 i = 0; i < N; i++)
        positions.of_item[i] = first[i].position;
    return positions;
}

template<const auto& Tree, item_kind Kind, u32 I, bool IsDotted, typename Indices> struct type_at;

// Passing symbol_index lets every occurrence of a name use the same specialization of type_at.
template<const auto& Tree, u32 I>
using type_of_item = type_at<Tree, Tree.items[I].kind, Tree.items[I].has_name() ? Tree.items[I].symbol_index : I,
                             Tree.items[I].is_dotted_list(),
                             std::make_integer_sequence<u32, Tree.items[I].num_items_before_dot()>>::type;

template<const auto& Tree, u32 I> struct type_at<Tree, item_kind::symbol, I, false, std::integer_sequence<u32>>
{
    using type = symbol_type<fixed_string<Tree.symbols().name(I).size() + 1>{Tree.symbols().name(I)}>;
};
template<const auto& Tree, u32 I> struct type_at<Tree, item_kind::variable, I, false, std::integer_sequence<u32>>
{
    using type = variable_type<fixed_string<Tree.symbols().name(I).size() + 1>{Tree.symbols().name(I)}>;
};
template<const auto& Tree, u32 I> struct type_at<Tree, item_kind::string, I, false, std::integer_sequence<u32>>
{
    using type = string_type<fixed_string<Tree.items[I].char_range.size + 1>{Tree.text_of(Tree.items[I])}>;
};
template<const auto& Tree, u32 I> struct type_at<Tree, item_kind::number, I, false, std::integer_sequence<u32>>
{
    using type = number_type<Tree.items[I].number>;
};
template<const auto& Tree, u32 I> struct type_at<Tree, item_kind::boolean, I, false, std::integer_sequence<u32>>
{
    using type = boolean_type<Tree.items[I].is_true>;
};
template<const auto& Tree, u32 I> struct type_at<Tree, item_kind::character, I, false, std::integer_sequence<u32>>
{
    using type = character_type<Tree.items[I].character>;
};
template<const auto& Tree, u32 I, u32... J> struct type_at<Tree, item_kind::list, I, false, std::integer_sequence<u32, J...>>
{
    static constexpr u32 first = Tree.items[I].list.range.first;
    using type = list_type<Tree.items[I].list.opener, positions_of<sizeof...(J)>(Tree.items.data() + first),
                           type_of_item<Tree, first + J>...>;
};
template<const auto& Tree, u32 I, u32... J> struct type_at<Tree, item_kind::list, I, true, std::integer_sequence<u32, J...>>
{
    static constexpr u32 first = Tree.items[I].list.range.first;
    using type = dotted_list_type<Tree.items[I].list.opener, positions_of<sizeof...(J) + 1>(Tree.items.data() + first),
                                  type_of_item<Tree, first + sizeof...(J)>, type_of_item<Tree, first + J>...>;
};

template<const auto& Tree, typename Indices> struct type_of_top;
template<const auto& Tree, u32... J> struct type_of_top<Tree, std::integer_sequence<u32, J...>>
{
    static_assert(!Tree.has_error(), message_of(Tree));
    static constexpr u32 first = Tree.top.list.range.first;
    using type = list_type<0, positions_of<sizeof...(J)>(Tree.items.data() + first), type_of_item<Tree, first + J>...>;
};
template<const auto& Tree> using type_of = type_of_top<Tree, std::make_integer_sequence<u32, Tree.top.list.range.size>>::type;

// Returns a copy of Tree without its unused entries, for code that reads the tree at run time.
template<const auto& Tree> consteval syntax_tree<Tree.num_items, Tree.num_chars, Tree.num_symbols> shrink_to_fit()
{
    static_assert(!Tree.has_error(), message_of(Tree));
    syntax_tree<Tree.num_items, Tree.num_chars, Tree.num_symbols> tree{
        .num_items = Tree.num_items, .num_chars = Tree.num_chars, .num_symbols = Tree.num_symbols,
        .top = Tree.top, .file_name = Tree.file_name};
    copy_used_items({Tree.items.data(), Tree.items.size()}, Tree.num_items, tree.items.data(), tree.top);
    for (u32 i = 0; i < Tree.num_chars; i++)
        tree.chars[i] = Tree.chars[i];
    for (u32 i = 0; i < Tree.num_symbols; i++)
    {
        tree.symbol_ranges[i] = Tree.symbol_ranges[i];
        tree.sorted_symbols[i] = Tree.sorted_symbols[i];
    }
    return tree;
}

} // namespace floormat::lisp
