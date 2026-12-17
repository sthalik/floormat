#pragma once
#include "name-of.hpp"
#include "accessor.hpp"
#include "field.hpp"
#include "concepts.hpp"
#include <utility>
#include <array>
#include <tuple>
#include <cr/StringView.h>

namespace floormat::entities::detail {

template<typename T> struct decay_tuple_;
template<typename... Ts> struct decay_tuple_<std::tuple<Ts...>> { using type = std::tuple<std::decay_t<Ts>...>; };
template<typename T> using decay_tuple = decay_tuple_<T>::type;

} // namespace floormat::entities::detail

namespace floormat::entities {

// GCC 16.2 with -flto ICEs on a structured binding pack in a function it generates code for.
// TODO: use a pack once floormat requires GCC 17. https://gcc.gnu.org/bugzilla/show_bug.cgi?id=123970
template<typename F, typename Tuple>
constexpr void visit_tuple(F&& fun, Tuple&& tuple)
{
    std::apply([&](auto&&... elements) { (fun(elements), ...); }, tuple);
}

template<typename F, typename Tuple>
constexpr bool find_in_tuple(F&& fun, Tuple&& tuple)
{
    return std::apply([&](auto&&... elements) { return (fun(elements) || ...); }, tuple);
}

struct inspect_intent_t   {};
struct serialize_intent_t {};
struct report_intent_t    {};

template<typename T, typename Intent> struct entity_accessors;

template<typename Obj>
struct Entity final {
    static_assert(std::is_same_v<Obj, std::decay_t<Obj>>);

    template<typename Type>
    struct type final
    {
        template<FieldReader<Obj, Type> R, FieldWriter<Obj, Type> W, typename... Ts>
        struct field final : entity_field<Obj, Type, R, W, Ts...>
        {
            constexpr field(StringView field_name, R r, W w, Ts&&... ts) noexcept :
                entity_field<Obj, Type, R, W, Ts...>{field_name, r, w, forward<Ts>(ts)...}
            {}
        };

        template<FieldReader<Obj, Type> R, FieldWriter<Obj, Type> W, typename... Ts>
        field(StringView name, R r, W w, Ts&&... ts) -> field<R, W, Ts...>;
    };
};

constexpr inline auto ignored_write = []<typename O, typename T>(O&, T) {};

} // namespace floormat::entities

namespace floormat {

template<typename T, typename Intent>
class entity_metadata final {
    static_assert(std::is_same_v<T, std::decay_t<T>>);

    template<typename Tuple>
    static consteval auto erased_helper(const Tuple& tuple);

public:
    static constexpr StringView class_name = name_of<T>;
    static constexpr auto accessors = entities::entity_accessors<T, Intent>::accessors();
    static constexpr usize size = std::tuple_size_v<std::decay_t<decltype(accessors)>>;
    static constexpr auto erased_accessors = erased_helper(accessors);

    entity_metadata() = default;
};

template<typename T, typename Intent>
template<typename Tuple>
consteval auto entity_metadata<T, Intent>::erased_helper(const Tuple& tuple)
{
    const auto& [...fields] = tuple;
    return std::array<entities::erased_accessor, sizeof...(fields)> { fields.erased()..., };
}

} // namespace floormat
