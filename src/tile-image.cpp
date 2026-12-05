#include "tile-image.hpp"

namespace floormat {

template<typename Atlas> bool image_proto_<Atlas>::operator==(const image_proto_& b) const noexcept = default;
template<typename Atlas> image_proto_<Atlas>::operator bool() const noexcept { return atlas != nullptr; }

template struct image_proto_<ground_atlas>;
template struct image_proto_<wall_atlas>;

} // namespace floormat
