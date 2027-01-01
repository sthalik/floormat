#include "pass-mode.hpp"
#include "corrade-string.hpp"
#include "lisp-helper.hpp"
#include "compat/exception.hpp"
#include "compat/slab-allocator.inl"
#include <nlohmann/json.hpp>
#include <cr/Optional.h>
#include <cr/String.h>

namespace floormat {

namespace {

constexpr struct {
    pass_mode mode;
    StringView str;
} table[] = {
    { pass_mode::shoot_through, "shoot-through"_s },
    { pass_mode::pass, "pass"_s },
    { pass_mode::blocked, "blocked"_s },
    { pass_mode::see_through, "see-through"_s },
};

StringView pass_mode_to_name(pass_mode val)
{
    for (const auto [mode, str] : table)
        if (mode == val)
            return str;
    fm_throw("invalid pass mode '{}'", usize(val));
}

Optional<pass_mode> pass_mode_from_name(StringView name)
{
    for (const auto [mode, str] : table)
        if (str == name)
            return mode;
    return {};
}

} // namespace

void read_value(const lisp_file& file, const lisp::item& x, pass_mode& value) noexcept(false)
{
    StringView name = file.symbol_name_of(x);
    if (auto mode = pass_mode_from_name(name))
        value = *mode;
    else
        file.error_at(x, "invalid pass mode '{}'", name);
}

void write_value(lisp::writer& writer, pass_mode value) noexcept(false)
{
    writer.write_symbol(pass_mode_to_name(value));
}

} // namespace floormat

namespace nlohmann {

using namespace floormat;

void adl_serializer<pass_mode>::to_json(floormat::nlohmann_json& j, pass_mode val) { j = pass_mode_to_name(val); }

void adl_serializer<pass_mode>::from_json(const floormat::nlohmann_json& j, pass_mode& val)
{
    StringView value = j;
    if (auto mode = pass_mode_from_name(value))
        val = *mode;
    else
        fm_throw("invalid pass mode '{}'", value);
}

} // namespace nlohmann
