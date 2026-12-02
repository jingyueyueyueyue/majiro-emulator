#pragma once
#include <cstdint>
#include <map>
#include <vector>

namespace majiro::psp_host {
// Host extension only. The game still reads original PSP active-high Buttons
// and unfiltered 0..255 analog bytes through its unchanged controller routine.
struct GamepadSample { uint32_t buttons=0; int16_t x=0,y=0; };
struct ControllerSample {
    uint32_t sequence=0,buttons=0;
    uint8_t x=128,y=128;
    int poll_result=-1;
    uint32_t sources=0;
};
inline uint32_t keyboard_buttons(const std::map<int,bool>& down) {
    // VK codes after the production SDL mapping. Android touch controls send
    // genuine SDL down/up events through exactly the same owner path.
    constexpr int mapping[][2]={{8,0x0001},{9,0x0008},
        {38,0x0010},{39,0x0020},{40,0x0040},{37,0x0080},
        {81,0x0100},{87,0x0200},{83,0x1000},{65,0x8000},
        {13,0x2000},{90,0x2000},{27,0x4000},{32,0x4000},{88,0x4000}};
    uint32_t buttons=0;
    for(const auto& entry:mapping){
        const auto it=down.find(entry[0]);
        if(it!=down.end()&&it->second)buttons|=uint32_t(entry[1]);
    }
    return buttons;
}
inline uint8_t analog_byte(int16_t value) {
    return uint8_t((int(value)+32768)/256);
}
class Controller {
    uint32_t sequence_=0;
public:
    ControllerSample sample(const std::map<int,bool>& down,
                            const std::vector<GamepadSample>& pads,
                            bool focused,bool poll_ok=true) {
        ControllerSample result;
        result.sequence=++sequence_;
        result.poll_result=poll_ok?1:-1;
        // Bit0: real SDL keyboard/touch path; bit1: opened SDL gamepad;
        // bit8: foreground window. Focus loss is a valid neutral sample.
        result.sources=1u|(pads.empty()?0u:2u)|(focused?0x100u:0u);
        if(!focused||!poll_ok)return result;
        result.buttons=keyboard_buttons(down);
        for(const auto& pad:pads)result.buttons|=pad.buttons;
        // Lowest SDL joystick instance ID is the primary analog device.
        if(!pads.empty()){
            result.x=analog_byte(pads.front().x);
            result.y=analog_byte(pads.front().y);
        }
        return result;
    }
};
}
