#pragma once

#include "integer-types.hpp"
#include "move.hpp"
#include <cr/Tags.h>
#include <mg/Magnum.h>

// todo add colors prefix thing
#define ERR_nospace (::Corrade::Utility::Error{::Corrade::Utility::Debug::Flag::NoSpace})

#define DBG (::Corrade::Utility::Debug{})
#define WARN (::Corrade::Utility::Warning{})
#define ERR (::Corrade::Utility::Error{})

namespace Corrade::Containers::Literals {}
namespace Magnum::Math::Literals {}

namespace floormat {
    using namespace ::Magnum;
    using namespace ::Corrade::Containers;
    using namespace ::Corrade::Containers::Literals;
    using namespace ::Magnum::Math::Literals;
    using Debug [[maybe_unused]] = ::Corrade::Utility::Debug;
    using Error [[maybe_unused]] = ::Corrade::Utility::Error;
    constexpr inline InPlaceInitT InPlace = InPlaceInit;
} // namespace floormat

namespace floormat::Path {}
