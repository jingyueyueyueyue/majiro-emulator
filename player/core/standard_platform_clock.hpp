#pragma once
#include <array>
#include <cstdint>
#include <cstring>
#include <stdexcept>

namespace majiro::psp {
// Exact lowering of the game's standard millisecond-clock MJO. State belongs
// to its Majiro integer array; this kernel owns no host timer or global clock.
enum ClockWord { Generation, Running, Anchor, Low, High, CapLow, CapHigh,
    Initialized, Vcount, Remainder, Alive, CapturedGeneration, CapRunning,
    Epoch, DisplayValid, DisplayCount, DisplayEpoch, DisplayLow, DisplayHigh,
    SampleValid, SampleInput, ClockWords };
enum ClockAction { AddWords=1, Update, Create, Start, Stop, Erase, Set,
    Capture, Field, DisplayCapture, DisplayField, WaitMilliseconds, NowWords };
using ClockState=std::array<std::int32_t,ClockWords>;
inline bool clock_read_only(int action) {
    return action==Field||action==DisplayField||action==WaitMilliseconds;
}
inline std::uint32_t clock_read_mask(int action,int a,int b) {
    if(action==WaitMilliseconds)return 1u<<Remainder;
    if(action==Field){
        const int fields[]={CapturedGeneration,CapLow,CapHigh,CapRunning};
        return (1u<<Generation)|(1u<<Alive)|(1u<<CapturedGeneration)|
            (b>=0&&b<4?1u<<fields[b]:0);
    }
    if(action==DisplayField){
        const int fields[]={DisplayValid,DisplayCount,DisplayLow,DisplayHigh,DisplayEpoch};
        return (1u<<DisplayValid)|(a>=0&&a<5?1u<<fields[a]:0);
    }
    return (1u<<ClockWords)-1;
}
inline std::int32_t clock_signed(std::uint32_t value) {
    std::int32_t result;std::memcpy(&result,&value,sizeof(result));return result;
}
inline std::int32_t clock_add(std::int32_t a,std::int32_t b) {
    return clock_signed(std::uint32_t(a)+std::uint32_t(b));
}
inline void clock_add_words(ClockState& s,std::int32_t low,std::int32_t high) {
    const auto previous=std::uint32_t(s[Low]);
    const auto result=previous+std::uint32_t(low);
    s[High]=clock_signed(std::uint32_t(s[High])+std::uint32_t(high)+(result<previous));
    s[Low]=clock_signed(result);
}
inline void clock_update(ClockState& s,std::int32_t now) {
    if(s[SampleValid]&&now==s[SampleInput])return;
    s[SampleInput]=now;s[SampleValid]=1;
    if(!s[Initialized]){s[Anchor]=now;s[Initialized]=1;s[Epoch]=1;return;}
    const auto delta=clock_signed(std::uint32_t(now)-std::uint32_t(s[Anchor]));
    s[Anchor]=now;
    if(delta<0||delta>250){s[Remainder]=0;s[Epoch]=clock_add(s[Epoch],1);return;}
    if(s[Running])clock_add_words(s,delta*1000,0);
    const auto ticks=clock_add(delta*60,s[Remainder]);
    s[Remainder]=ticks%1001;s[Vcount]=clock_add(s[Vcount],ticks/1001);
}
inline std::int32_t standard_clock(ClockState& s,int action,std::int32_t a,
    std::int32_t b,std::int32_t c,std::int32_t now) {
    switch(action){
    case AddWords:clock_add_words(s,a,b);return 0;
    case Update:clock_update(s,now);return 0;
    case Create:
        clock_update(s,now);
        s[Generation]=s[Generation]>=INT32_MAX?1:clock_add(s[Generation],1);
        s[Alive]=1;s[Running]=s[Low]=s[High]=s[CapturedGeneration]=0;
        return s[Generation];
    case Start:case Stop:case Erase:case Set:case Capture:case Field:case NowWords:
        if(!s[Alive]||a!=s[Generation])return action==NowWords?
            clock_signed(std::uint32_t(UINT64_MAX/58)):-1;
        if(action==Field){
            if(s[CapturedGeneration]!=a)return -1;
            switch(b){case 0:return s[CapturedGeneration];case 1:return s[CapLow];
                case 2:return s[CapHigh];case 3:return s[CapRunning];default:return -1;}
        }
        clock_update(s,now);
        if(action==Capture||action==NowWords){s[CapLow]=s[Low];s[CapHigh]=s[High];
            s[CapRunning]=s[Running];s[CapturedGeneration]=s[Generation];
            if(action==NowWords)return clock_signed(std::uint32_t(
                ((std::uint64_t(std::uint32_t(s[High]))<<32)|std::uint32_t(s[Low]))/58));
            return 0;}
        if(action==Set){s[Low]=b;s[High]=c;}
        else s[Running]=action==Start?1:0;
        s[CapturedGeneration]=0;if(action==Erase)s[Alive]=0;return 0;
    case DisplayCapture:
        clock_update(s,now);s[DisplayCount]=s[Vcount];s[DisplayEpoch]=s[Epoch];
        s[DisplayLow]=s[Low];s[DisplayHigh]=s[High];s[DisplayValid]=1;return 1;
    case DisplayField:
        if(!s[DisplayValid])return -1;
        switch(a){case 0:return 1;case 1:return s[DisplayCount];case 2:return s[DisplayLow];
            case 3:return s[DisplayHigh];case 4:return s[DisplayEpoch];default:return -1;}
    case WaitMilliseconds:return clock_signed(1060u-std::uint32_t(s[Remainder]))/60;
    default:throw std::runtime_error("invalid standard clock action");
    }
}
}
