#pragma once
#include <cstdint>
#include <memory>
#include <vector>

namespace majiro::render {
struct Texture {
    uint64_t identity=0;
    int width=0,height=0;
    std::shared_ptr<const std::vector<uint8_t>> rgba;
};
struct Draw {
    Texture texture;
    float sx=0,sy=0,sw=0,sh=0,x=0,y=0,w=0,h=0;
    bool blend=true;
};
// Immutable after publication. Textures own their bytes across page release,
// slot reuse, a device reset and a producer advancing to the following frame.
struct DisplayList {
    int width=0,height=0;
    uint32_t clear=0;
    uint64_t revision=0;
    std::vector<Draw> draws;
};
}
