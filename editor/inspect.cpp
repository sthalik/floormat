#include "inspect.hpp"
#include "imgui-raii.hpp"
#include "compat/assert.hpp"
#include "entity/accessor.hpp"
#include <cstdio>
#include <utility>
#include <imgui_internal.h>
#include <cr/StructuredBindings.h>
#include <cr/ArrayView.h>
#include <cr/String.h>
#include <mg/Functions.h>
#include <mg/Vector3.h>
#include <mg/Color.h>

namespace floormat::entities {

namespace {

template<typename T> struct IGDT_;
template<> struct IGDT_<u8> : std::integral_constant<int, ImGuiDataType_U8> {};
template<> struct IGDT_<i8> : std::integral_constant<int, ImGuiDataType_S8> {};
template<> struct IGDT_<u16> : std::integral_constant<int, ImGuiDataType_U16> {};
template<> struct IGDT_<i16> : std::integral_constant<int, ImGuiDataType_S16> {};
template<> struct IGDT_<u32> : std::integral_constant<int, ImGuiDataType_U32> {};
template<> struct IGDT_<i32> : std::integral_constant<int, ImGuiDataType_S32> {};
template<> struct IGDT_<u64> : std::integral_constant<int, ImGuiDataType_U64> {};
template<> struct IGDT_<i64> : std::integral_constant<int, ImGuiDataType_S64> {};
template<> struct IGDT_<float> : std::integral_constant<int, ImGuiDataType_Float> {};
template<typename T> constexpr auto IGDT = IGDT_<T>::value;

template<typename T> requires std::is_integral_v<T> constexpr bool eqv(T a, T b) { return a == b; }
bool eqv(float a, float b) { return std::fabs(a - b) < 1e-8f; }
bool eqv(const String& a, const String& b) { return a == b; }
template<typename T, usize N> constexpr bool eqv(const Math::Vector<N, T>& a, const Math::Vector<N, T>& b) { return a == b; }

int on_string_resize(ImGuiInputTextCallbackData* data)
{
    if (data->EventFlag == ImGuiInputTextFlags_CallbackResize)
    {
        auto& str = *static_cast<String*>(data->UserData);
        fm_assert(str.data() == data->Buf);
        if ((usize)data->BufSize > str.size()+1)
        {
            auto str2 = String{ValueInit, (usize)data->BufSize};
            str = move(str2);
            data->Buf = str.data();
        }
    }
    return 0;
}

using namespace imgui;

template<typename T>
bool do_inspect_field(void* datum, const erased_accessor& accessor, field_repr repr,
                      const ArrayView<const std::pair<StringView, usize>>& list,
                      usize label_width)
{
    if (list.isEmpty())
        fm_assert(accessor.check_field_type<T>());
    fm_assert(!list.isEmpty() == (repr == field_repr::cbx));

    char buf[128];
    bool should_disable = false;

    const auto enabled = accessor.is_enabled(datum);
    fm_assert(enabled < field_status::COUNT);
    switch (enabled)
    {
    using enum field_status;
    case COUNT: fm_assert(false);
    case hidden: return false;
    case readonly: should_disable = true; break;
    case enabled: should_disable = false; break;
    }
    should_disable = should_disable || !accessor.can_write();
    auto _ = begin_disabled(should_disable);
    bool ret = false, committed = false;
    const char* const label = label_left(accessor.field_name, buf, (float)label_width);
    T value{};
    accessor.read_fun(datum, accessor.reader, &value);
    auto orig = value;

    if constexpr(std::is_same_v<T, StringView>)
        ret = ImGui::InputText(label, const_cast<char*>(value.data()), value.size(), ImGuiInputTextFlags_ReadOnly);
    else if constexpr(std::is_same_v<T, String>)
    {
        ret = ImGui::InputText(label, value.begin(), value.size()+1, ImGuiInputTextFlags_CallbackResize, on_string_resize, &value);
        if (ret)
        {
            auto size = value.size();
            if (auto ptr = value.find('\0')) // XXX hack
                size = Math::min(size, (usize)(ptr.data() - value.data()));
            if (auto max_len = accessor.get_max_length(datum); value.size() > max_len)
                size = Math::min(size, max_len.value);
            if (size != value.size())
                value = value.prefix(size);
        }
    }
    else if constexpr(std::is_same_v<T, bool>)
        ret = ImGui::Checkbox(label, &value);
    else if constexpr (std::is_same_v<T, Color3ub>)
    {
        auto vec = Vector3(value) * (1.f/255);
        ret = ImGui::ColorEdit3(label, vec.data());
        value = Color3ub(vec * 255);
    }
    else if constexpr (std::is_same_v<T, Color4ub>)
    {
        auto vec = Vector4(value) * (1.f/255);
        ret = ImGui::ColorEdit4(label, vec.data());
        value = Color4ub(vec * 255);
    }
    else if constexpr (!Math::IsVector<T>())
    {
        const auto range = accessor.get_range(datum);
        auto [min, max] = range.template convert<T>();
        constexpr auto igdt = IGDT<T>;
        constexpr T step(!std::is_floating_point_v<T> ? T(1) : T(1.f)),
                    step2(!std::is_floating_point_v<T> ? T(10) : T(.25f));
        const auto slider_flags = range.is_slider_logarithmic ? ImGuiSliderFlags_Logarithmic : ImGuiSliderFlags_None;
        switch (repr)
        {
        default: fm_warn_once("invalid repr enum value '%zu'", (usize)repr); break;
        case field_repr::input:  ret = ImGui::InputScalar(label, igdt, &value, &step, &step2); break;
        case field_repr::slider: ret = ImGui::SliderScalar(label, igdt, &value, &min, &max, nullptr, slider_flags); break;
        case field_repr::drag:   ret = ImGui::DragScalar(label, igdt, &value, 1, &min, &max); break;
        case field_repr::input_with_slider: {
            // ImGui draws no text past the ##, and rounds the value to the precision after it.
            constexpr auto* format = std::is_floating_point_v<T> ? "##%.3f" : "##";
            const float spacing = ImGui::GetStyle().ItemInnerSpacing.x;
            const float width = ImGui::CalcItemWidth() - spacing, input_width = Math::floor(width * 2/3);
            auto _ = push_id(label);
            ImGui::BeginGroup();
            ImGui::SetNextItemWidth(input_width);
            ret = ImGui::InputScalar("##input", igdt, &value, &step, &step2);
            ImGui::SameLine(0, spacing);
            ImGui::SetNextItemWidth(width - input_width);
            ret |= ImGui::SliderScalar("##slider", igdt, &value, &min, &max, format,
                                       slider_flags | ImGuiSliderFlags_NoInput);
            ImGui::EndGroup();
            break;
        }
        case field_repr::cbx: {
            if constexpr(std::is_integral_v<T>)
            {
                StringView preview = "<invalid>"_s;
                const auto old_value = (usize)static_cast<std::make_unsigned_t<T>>(value);
                for (const auto& [str, x] : list)
                    if (x == old_value)
                    {
                        preview = str;
                        break;
                    }
                if (auto _ = begin_combo(label, preview))
                    for (const auto& [str, x] : list)
                    {
                        const bool is_selected = x == (usize)old_value;
                        if (ImGui::Selectable(str.data(), is_selected))
                            value = T(x), ret = true;
                        if (is_selected)
                            ImGui::SetItemDefaultFocus();
                    }
                break;
            }
        }
        }
        value = Math::clamp(value, min, max);
    }
    else
    {
        using U = T::Type;
        auto [min, max] = accessor.get_range(datum).convert<T>();
        constexpr auto igdt = IGDT<U>;
        constexpr T step(!std::is_floating_point_v<U> ? U(1) : U(1.f)),
                    step2(!std::is_floating_point_v<U> ? U(10) : U(0.25f));
        switch (repr)
        {
        default:
            fm_warn_once("invalid repr enum value '%zu'", (usize)repr);
            break;
        case field_repr::input:
            ret = ImGui::InputScalarN(label, igdt, &value, T::Size, &step, &step2);
            break;
        case field_repr::drag:
            fm_warn_once("can't use imgui input drag mode for vector type");
            [[fallthrough]];
        case field_repr::slider:
            ret = ImGui::SliderScalarN(label, igdt, &value, T::Size, &min, &max);
            break;
        }
        // imgui parses InputScalar text only on the deactivation frame, so a setter branching
        // on IsItemDeactivatedAfterEdit needs the write even when nothing changed.
        committed = ImGui::IsItemDeactivatedAfterEdit();

        value = Math::clamp(value, min, max);
    }

    const bool changed = ret && !eqv(value, orig);
    if (should_disable)
        return false;
    if (!committed && !changed)
        return false;
    if (accessor.is_enabled(datum) < field_status::enabled)
        return false;

    accessor.write_fun(datum, accessor.writer, &value);

    T new_value{};
    accessor.read_fun(datum, accessor.reader, &new_value);
    if (value != new_value)
    {
        auto* state = ImGui::GetInputTextState(GImGui->ActiveId);
        if (state && GImGui->ActiveId == ImGui::GetItemID())
            state->WantReloadUserBuf = true;
    }
    return true;
}

} // namespace

#define MAKE_SPEC(type, repr)                                                                                                   \
    template<>                                                                                                                  \
    bool inspect_field<type>(void* datum, const erased_accessor& accessor,                                                      \
                             const ArrayView<const std::pair<StringView, usize>>& list,                                        \
                             usize label_width)                                                                                \
    {                                                                                                                           \
        return do_inspect_field<type>(datum, accessor, (repr), list, label_width);                                              \
    }

#define MAKE_SPEC2(type, repr)                                                                                                  \
    template<>                                                                                                                  \
    bool inspect_field<field_repr_<type, field_repr, repr>>(void* datum, const erased_accessor& accessor,                       \
                                                            const ArrayView<const std::pair<StringView, usize>>& list,         \
                                                            usize label_width)                                                 \
    {                                                                                                                           \
        return do_inspect_field<type>(datum, accessor, (repr), list, label_width);                                              \
    }

#define MAKE_SPEC_REPRS(type)                                                                                                   \
    MAKE_SPEC2(type, field_repr::input)                                                                                         \
    MAKE_SPEC2(type, field_repr::slider)                                                                                        \
    MAKE_SPEC2(type, field_repr::drag)                                                                                          \
    MAKE_SPEC(type, field_repr::input)

#define MAKE_SPEC_REPRS2(type)                                                                                                  \
    MAKE_SPEC_REPRS(Math::Vector2<type>)                                                                                        \
    MAKE_SPEC_REPRS(Math::Vector3<type>)                                                                                        \
    MAKE_SPEC_REPRS(Math::Vector4<type>)                                                                                        \
    MAKE_SPEC_REPRS(type)                                                                                                       \
    MAKE_SPEC2(type, field_repr::cbx)                                                                                           \
    MAKE_SPEC2(type, field_repr::input_with_slider)

MAKE_SPEC_REPRS2(u8)
MAKE_SPEC_REPRS2(i8)
MAKE_SPEC_REPRS2(u16)
MAKE_SPEC_REPRS2(i16)
MAKE_SPEC_REPRS2(u32)
MAKE_SPEC_REPRS2(i32)
MAKE_SPEC_REPRS2(u64)
MAKE_SPEC_REPRS2(i64)
MAKE_SPEC_REPRS2(float)
MAKE_SPEC(bool, field_repr::input)
MAKE_SPEC(String, field_repr::input)
MAKE_SPEC(StringView, field_repr::input)
MAKE_SPEC(Color3ub, field_repr::input)
MAKE_SPEC(Color4ub, field_repr::input)

} // namespace floormat::entities
