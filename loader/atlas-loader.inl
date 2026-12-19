#pragma once
#include "atlas-loader.hpp"
#include "atlas-loader-storage.hpp"
#include "loader.hpp"
#include "compat/assert.hpp"
#include "compat/debug.hpp"
#include "compat/exception.hpp"
#include "compat/enumerate.hpp"
#include <utility>
#include <cr/ArrayView.h>
#include <cr/Optional.h>
#include <cr/GrowableArray.h>

#if defined __GNUG__ || defined __clang__
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wswitch-default"
#endif

namespace floormat::detail::loader {

template<typename ATLAS, typename TRAITS>
atlas_loader<ATLAS, TRAITS>::atlas_loader(TRAITS&& traits): // NOLINT(*-rvalue-reference-param-not-moved)
      t{move(traits)}
{
    arrayReserve(s.missing_atlas_names, 8);
}

template<typename ATLAS, typename TRAITS>
atlas_loader<ATLAS, TRAITS>::atlas_loader() requires std::is_default_constructible_v<TRAITS>: atlas_loader{TRAITS{}} {}

template<typename ATLAS, typename TRAITS>
auto atlas_loader<ATLAS, TRAITS>::atlas_list() -> ArrayView<const Cell>
{
    if (!s.name_map.empty()) [[likely]]
        return { s.cell_array.data(), s.cell_array.size() };

    t.atlas_list(s);

    for (Cell& c : s.cell_array)
    {
        String& name{t.name_of(c)};
        fm_soft_assert(name != ::floormat::loader.INVALID);
        fm_soft_assert(::floormat::loader.check_atlas_name(name));
        if (name.isSmall()) name = String{AllocatedInit, name};
    }

    s.name_map.set_load_factor(s.name_map.size()+s.cell_array.size()+1);

    for (const auto& [i, c] : ::floormat::enumerate(s.cell_array))
        s.name_map[t.name_of(c)] = i;

    { const Cell& invalid_atlas{get_invalid_atlas()};
      usize sz{s.cell_array.size()};
      arrayAppend(s.cell_array, invalid_atlas);
      s.name_map[::floormat::loader.INVALID] = sz;
    }

    fm_assert(s.name_map.all_indices_below(s.cell_array.size()));

    fm_debug_assert(!s.name_map.empty());
    fm_debug_assert(!s.cell_array.isEmpty());

    s.name_map.set_load_factor();

    return { s.cell_array.data(), s.cell_array.size() };
}

template<typename ATLAS, typename TRAITS>
auto atlas_loader<ATLAS, TRAITS>::get_atlas(StringView name, const loader_policy p) -> const AtlasPtr&
{
    atlas_list();
    const AtlasPtr& invalid_atlas = t.atlas_of(get_invalid_atlas());

    fm_assert(p < loader_policy::COUNT);

    if (name == ::floormat::loader.INVALID) [[unlikely]]
    {
        switch (p)
        {
        using enum loader_policy;
        case COUNT: std::unreachable();
        case error:
            goto error;
        case ignore:
        case warn:
            return invalid_atlas;
        }
        std::unreachable();
    }

    fm_soft_assert(::floormat::loader.check_atlas_name(name));

    if (const usize* it = s.name_map.find(name)) [[likely]]
    {
        if (*it == -1uz) [[unlikely]]
        {
            switch (p)
            {
            using enum loader_policy;
            case COUNT: std::unreachable();
            case error:
                goto error;
            case warn:
            case ignore:
                return invalid_atlas;
            }
            std::unreachable();
        }
        else
        {
            Cell& c = s.cell_array[*it];
            fm_assert(t.name_of(c));
            AtlasPtr& atlas{t.atlas_of(c)};
            if (!atlas) [[unlikely]]
            {
                atlas = make_atlas(name, c);
                fm_assert(atlas);
                fm_assert(t.atlas_of(c) == atlas);
                //fm_assert(t.name_of(*atlas) == name);
                return atlas;
            }
            else
            {
                fm_debug_assert(t.name_of(c) == name);
                return atlas;
            }
        }
    }
    else if (Optional<Cell> cʹ{t.make_cell(name)})
    {
        fm_assert(t.name_of(*cʹ));
        fm_assert(!t.atlas_of(*cʹ));
        fm_assert(t.name_of(*cʹ) == name);
        String& name_{t.name_of(*cʹ)};
        if (name_.isSmall()) name_ = String{AllocatedInit, name_};
        // Build the atlas before publishing the cell, so a make_atlas() throw
        // can't leave a null-atlas cell behind or grow the array on every retry.
        t.atlas_of(*cʹ) = make_atlas(name, *cʹ);
        fm_debug_assert(t.atlas_of(*cʹ));
        const usize index{s.cell_array.size()};
        arrayAppend(s.cell_array, move(*cʹ));
        Cell& c{s.cell_array.back()};
        s.name_map[t.name_of(c)] = index;
        s.name_map.set_load_factor();
        return t.atlas_of(c);
    }
    else
    {
        fm_assert(p < loader_policy::COUNT);
        switch (p)
        {
        using enum loader_policy;
        case COUNT: std::unreachable();
        case error:
            goto error;
        case warn:
            goto missing_warn;
        case ignore:
            return invalid_atlas;
        }
        std::unreachable();
    }

error:
    fm_throw("no such atlas '{}'", name);

missing_warn:
    arrayAppend(s.missing_atlas_names, name);
    if (auto& back = s.missing_atlas_names.back(); back.isSmall()) back = String{AllocatedInit, back};
    String& back{s.missing_atlas_names.back()};
    if (back.isSmall()) back = String{AllocatedInit, back};
    s.name_map[back] = -1uz;

    if (name != ::floormat::loader.INVALID)
        DBG << t.loader_name() << quoted(name) << "doesn't exist";

    return invalid_atlas;
}

// TODO: get_atlas() should catch throws from here, follow loader_policy, and fall back to get_invalid_atlas().
template<typename ATLAS, typename TRAITS>
auto atlas_loader<ATLAS, TRAITS>::make_atlas(StringView name, const Cell& c) -> AtlasPtr
{
    fm_assert(name != "<invalid>"_s);
    fm_soft_assert(!t.name_of(c) || t.name_of(c) == name);
    fm_soft_assert(::floormat::loader.check_atlas_name(name));
    return t.make_atlas(name, c);
}

template<typename ATLAS, typename TRAITS>
auto atlas_loader<ATLAS, TRAITS>::get_invalid_atlas() -> const Cell&
{
    if (s.invalid_atlas) [[likely]]
        return *s.invalid_atlas;
    s.invalid_atlas = t.make_invalid_atlas(s);
    fm_assert(s.invalid_atlas);
    fm_assert(t.atlas_of(*s.invalid_atlas));
    //fm_assert(t.name_of(*s.invalid_atlas) == loader.INVALID);
    return *s.invalid_atlas;
}

template<typename ATLAS, typename TRAITS>
bool atlas_loader<ATLAS, TRAITS>::cell_exists(Corrade::Containers::StringView name)
{
    // -1uz marks a name looked up under warn/ignore that has no backing cell.
    const usize* it = s.name_map.find(name);
    return it && *it != -1uz;
}

template<typename ATLAS, typename TRAITS>
auto atlas_loader<ATLAS, TRAITS>::get_cell(StringView name) -> const Cell&
{
    const usize* it = s.name_map.find(name);
    fm_assert(it && *it != -1uz);
    return s.cell_array[*it];
}

template<typename ATLAS, typename TRAITS>
void atlas_loader<ATLAS, TRAITS>::register_cell(Cell&& c)
{
    String& name{t.name_of(c)};
    if (name.isSmall()) name = String{AllocatedInit, name};
    fm_assert(!s.name_map.contains(name));
    fm_soft_assert(::floormat::loader.check_atlas_name(name));
    const usize index{s.cell_array.size()};
    arrayAppend(s.cell_array, move(c));
    if (String& name_ = t.name_of(s.cell_array.back()); name_.isSmall()) name_ = String{AllocatedInit, name_};
    s.name_map[ t.name_of(s.cell_array.back()) ] = index;
}

} // namespace floormat::detail::loader

#if defined __GNUG__ || defined __clang__
#pragma GCC diagnostic pop
#endif
