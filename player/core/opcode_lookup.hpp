#pragma once
#include "majiro_opcodes.hpp"
#include <array>

namespace majiro {
// Every generated table is ordered by the unsigned opcode value.
static_assert([]{
    for(size_t i=1;i<kOpcodes.size();++i)
        if(kOpcodes[i-1].code>=kOpcodes[i].code)return false;
    return true;
}(),"generated opcodes must be unique and sorted");
inline auto opcode_definition(uint16_t code) {
    constexpr auto first=kOpcodes.front().code;
    constexpr auto last=kOpcodes.back().code;
    static constexpr auto indices=[] {
        std::array<uint16_t,kOpcodes.back().code-kOpcodes.front().code+1> lookup{};
        for(size_t i=0;i<kOpcodes.size();++i)
            lookup[kOpcodes[i].code-kOpcodes.front().code]=uint16_t(i+1);
        return lookup;
    }();
    if(code<first||code>last)return kOpcodes.end();
    const auto index=indices[code-first];
    return index?kOpcodes.begin()+index-1:kOpcodes.end();
}
}
