#pragma once
#include <cmath>
#include <cstdint>
#include <set>
#include <tuple>

namespace majiro::android_host {
// A gesture keeps its first contact as owner; releasing it never promotes a
// second finger into another click. Coordinates have already passed SDL's
// window-to-logical conversion, so letterbox margins are outside this range.
class DirectPointer {
    using Key=std::tuple<int,uint64_t,uint64_t>;
    std::set<Key> contacts_;
    Key owner_{};
    bool active_=false;
public:
    static bool inside(float x,float y,int width,int height){
        return std::isfinite(x)&&std::isfinite(y)&&x>=0&&y>=0&&x<width&&y<height;
    }
    bool down(int kind,uint64_t device,uint64_t id,float x,float y,int width,int height){
        const Key key{kind,device,id};const bool first=contacts_.empty();
        if(!contacts_.insert(key).second||!first||!inside(x,y,width,height))return false;
        owner_=key;active_=true;return true;
    }
    bool owns(int kind,uint64_t device,uint64_t id)const{
        return active_&&owner_==Key{kind,device,id};
    }
    void up(int kind,uint64_t device,uint64_t id){
        const Key key{kind,device,id};contacts_.erase(key);
        if(owner_==key)active_=false;
    }
    bool active()const{return active_;}
    void cancel(){contacts_.clear();active_=false;}
};
}
