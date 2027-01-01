#pragma once
#include <cr/StringView.h>
#include <mg/Vector4.h>

namespace floormat::entities::erased_constraints {

struct range final
{
    using U = std::common_type_t<usize, u64>;
    using I = std::make_signed_t<U>;
    enum type_ : unsigned char {
        type_none,
        type_float, type_uint, type_int,
        type_float4, type_uint4, type_int4,
    };
    union element {
        float f;
        U u;
        I i = 0;
        Math::Vector4<float> f4;
        Math::Vector4<U> u4;
        Math::Vector4<I> i4;
    };

    element min, max;
    type_ type = type_none;
    bool is_slider_logarithmic = false;

    template<typename T> Pair<T, T> convert() const;
    friend bool operator==(const range& a, const range& b);
};

struct max_length final {
    usize value = usize(-1);
    constexpr operator usize() const { return value; }
};

} // namespace floormat::entities::erased_constraints
