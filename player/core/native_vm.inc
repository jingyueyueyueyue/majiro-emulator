// Included inside lua_script.cpp's private namespace: execute validated compact
// numeric bytecode directly, retaining Lua's frames, globals and stack ABI.
struct NativeScalar { double value; int type; };
double native_signed(double value) {
    value=std::fmod(value,4294967296.0);
    if(value==0)return 0;
    if(value<0)value+=4294967296.0;
    return value>=2147483648.0?value-4294967296.0:value;
}
double native_float(double value) {
    volatile float rounded=static_cast<float>(value);
    return rounded;
}
bool native_integer32(double value) {
    return value>=-2147483648.0&&value<=2147483647.0&&std::trunc(value)==value;
}
double native_convert_integer(double value,bool x87) {
    if(x87) {
        if(!std::isfinite(value)||value>=9223372036854775808.0||value< -9223372036854775808.0)return 0;
    }else if(!std::isfinite(value)||value>=2147483648.0||value< -2147483648.0)return -2147483648.0;
    return native_signed(std::trunc(value));
}
int native_field(lua_State* lua,int index,const char* name) {
    lua_getfield(lua,index,name);return lua_gettop(lua);
}
void native_number_field(lua_State* lua,int index,const char* name,double value) {
    lua_pushnumber(lua,value);lua_setfield(lua,index,name);
}
int compact_vm_run(lua_State* lua) {
    const int initial=lua_gettop(lua);
    auto stopped=[&](){lua_settop(lua,initial);lua_pushinteger(lua,0);return 1;};
    if(!lua_istable(lua,1)||!lua_isnumber(lua,2))return stopped();
    // No instruction may bypass diagnostic counters, tracing or user hooks.
    lua_getfield(lua,1,"before_instruction");const bool hook=!lua_isnil(lua,-1);lua_pop(lua,1);
    lua_getfield(lua,1,"stats_enabled");const bool stats=lua_toboolean(lua,-1)!=0;lua_pop(lua,1);
    lua_getfield(lua,1,"trace_limit");const double trace=lua_tonumber(lua,-1);lua_pop(lua,1);
    if(hook||stats||trace>0)return stopped();
    const double requested=lua_tonumber(lua,2);
    if(!std::isfinite(requested)||requested<1)return stopped();
    const int budget=static_cast<int>(std::min(requested,256.0));
    const int frames=native_field(lua,1,"frames");
    if(!lua_istable(lua,frames)||lua_objlen(lua,frames)==0)return stopped();
    lua_rawgeti(lua,frames,int(lua_objlen(lua,frames)));const int frame=lua_gettop(lua);
    if(!lua_istable(lua,frame))return stopped();
    const int script=native_field(lua,frame,"script");
    if(!lua_istable(lua,script))return stopped();
    const int code=native_field(lua,script,"code");
    if(!lua_isuserdata(lua,code)||!lua_getmetatable(lua,code))return stopped();
    luaL_getmetatable(lua,"majiro.compact_code");
    const bool compact=lua_rawequal(lua,-1,-2)!=0;lua_pop(lua,2);
    if(!compact)return stopped();
    auto& data=*static_cast<CompactCode*>(lua_touserdata(lua,code));
    lua_getfield(lua,frame,"index");const double raw_index=lua_tonumber(lua,-1);lua_pop(lua,1);
    if(raw_index<1||raw_index>data.offsets.size()||std::trunc(raw_index)!=raw_index)return stopped();
    size_t index=size_t(raw_index)-1;
    lua_getfield(lua,frame,"stack_base");const double raw_base=lua_tonumber(lua,-1);lua_pop(lua,1);
    const int stack=native_field(lua,1,"stack");
    const int types=native_field(lua,1,"stack_types");
    if(!lua_istable(lua,stack)||!lua_istable(lua,types)||raw_base<0||std::trunc(raw_base)!=raw_base)return stopped();
    const size_t original=lua_objlen(lua,stack);
    if(raw_base>original)return stopped();
    const size_t base=size_t(raw_base);
    constexpr size_t capacity=1024;
    if(base>original||original-base>capacity)return stopped();
    std::array<NativeScalar,capacity> values;
    size_t count=original-base;
    for(size_t n=0;n<count;++n){
        lua_rawgeti(lua,stack,int(base+n+1));
        if(lua_type(lua,-1)!=LUA_TNUMBER)return stopped();
        const double value=lua_tonumber(lua,-1);lua_pop(lua,1);
        lua_rawgeti(lua,types,int(base+n+1));
        const double raw_type=lua_isnil(lua,-1)?(std::isfinite(value)&&std::trunc(value)==value?0:1):lua_tonumber(lua,-1);
        lua_pop(lua,1);if(raw_type!=0&&raw_type!=1)return stopped();
        const int type=int(raw_type);
        values[n]={value,type};
    }
    lua_getfield(lua,1,"numeric_profile");const char* profile=lua_tostring(lua,-1);
    const bool x87=profile&&std::strcmp(profile,"x87")==0;lua_pop(lua,1);
    const int globals=native_field(lua,1,"globals");
    int consumed=0;uint32_t last_offset=0;
    while(consumed<budget&&index<data.offsets.size()){
        const uint32_t offset=data.offsets[index];const auto* bytes=data.bytes.data()+offset;
        const uint16_t opcode=u16(bytes);
        size_t next=index+1;
        bool supported=true;
        if(opcode==0x800||opcode==0x803){
            if(count==capacity)break;
            double value;
            if(opcode==0x800)value=int32_t(u32(bytes+2));
            else {const auto bits=u32(bytes+2);float real;std::memcpy(&real,&bits,4);value=real;}
            values[count++]={value,opcode==0x803?1:0};
        }else if(opcode==0x82f){
            if(!count)break;--count;
        }else if(opcode==0x82c||opcode==0x82d||opcode==0x82e){
            if(opcode!=0x82c&&!count)break;
            bool branch=true;
            if(opcode!=0x82c){
                const auto value=values[count-1];
                bool condition=value.value!=0;
                if(x87&&value.type==1&&std::isnan(value.value))condition=false;
                branch=condition==(opcode==0x82d);
            }
            if(branch){
                const int64_t target=int64_t(offset)+6+int32_t(u32(bytes+2));
                if(target<0||target>4294967295ll)break;
                const auto found=std::lower_bound(data.offsets.begin(),data.offsets.end(),uint32_t(target));
                if(found==data.offsets.end()||*found!=target)break;
                next=size_t(found-data.offsets.begin());
            }
            if(opcode!=0x82c)--count;
        }else if(opcode==0x802||opcode==0x1b0||opcode==0x1b1||opcode==0x210||opcode==0x211){
            const uint16_t flags=u16(bytes+2);
            const unsigned scope=(flags/32)%8,type=(flags/256)%8;
            const int16_t local_offset=int16_t(u16(bytes+8));
            const bool load=opcode==0x802;
            if((flags&31)!=0||flags/2048%4!=0||scope>3||type>1||
               (scope==3&&local_offset<0)||(!load&&scope==0)||
               (!load&&type!=unsigned(opcode&1))||(load&&count==capacity)||(!load&&!count))break;
            const int saved_top=lua_gettop(lua);
            if(scope==3)lua_getfield(lua,frame,"locals");else lua_rawgeti(lua,globals,int(scope));
            const int bank=lua_gettop(lua);
            if(!lua_istable(lua,bank)){lua_settop(lua,saved_top);break;}
            const double key=scope==3?double(local_offset):double(u32(bytes+4));
            lua_pushnumber(lua,key);lua_rawget(lua,bank);
            const bool missing=lua_isnil(lua,-1);
            if((missing&&scope==3)||(!missing&&lua_type(lua,-1)!=LUA_TNUMBER)){
                lua_settop(lua,saved_top);break;
            }
            const double previous=missing?0:lua_tonumber(lua,-1);lua_pop(lua,1);
            if(load){
                if(missing){lua_pushnumber(lua,key);lua_pushnumber(lua,0);lua_rawset(lua,bank);}
                values[count++]={previous,int(type)};
            }else{
                auto value=values[count-1];value.value=type==1?native_float(value.value):native_convert_integer(value.value,x87);
                value.type=int(type);
                lua_pushnumber(lua,key);lua_pushnumber(lua,value.value);lua_rawset(lua,bank);
                if(opcode==0x210||opcode==0x211)--count;else values[count-1]=value;
            }
            lua_settop(lua,saved_top);
        }else if(opcode==0x190||opcode==0x198||opcode==0x1a0||opcode==0x1a1||opcode==0x83e||opcode==0x83f){
            if(!count)break;
            const auto value=values[count-1];double result=0;int type=0;
            if(opcode==0x190)result=value.value==0?1:0;
            else if(opcode==0x198||opcode==0x1a0){
                if(!native_integer32(value.value))break;
                result=opcode==0x198?double(~int32_t(value.value)):native_signed(-value.value);
            }else if(opcode==0x1a1){result=native_float(-value.value);type=1;}
            else if(opcode==0x83f){result=native_float(value.value);type=1;}
            else result=native_convert_integer(value.value,x87);
            values[count-1]={result,type};
        }else if(opcode==0x191||opcode==0x1a8||opcode==0x1a9){
            // Documented no-op instructions still consume their instruction.
        }else{
            if(count<2)break;
            const double a=values[count-2].value,b=values[count-1].value;
            double result=0;int type=0;
            const bool real=opcode==0x101||opcode==0x109||opcode==0x119||opcode==0x121;
            if(opcode==0x100||opcode==0x108||opcode==0x110||opcode==0x118||opcode==0x120||
               opcode==0x128||opcode==0x130||opcode==0x168||opcode==0x180||opcode==0x188){
                if(!native_integer32(a)||!native_integer32(b))break;
                const int32_t ia=int32_t(a),ib=int32_t(b);
                if((opcode==0x108||opcode==0x110)&&ia==std::numeric_limits<int32_t>::min()&&ib==-1)break;
                switch(opcode){
                    case 0x100:result=double(int32_t(uint32_t(uint64_t(uint32_t(ia))*uint32_t(ib))));break;
                    case 0x108:result=b==0?native_signed(a*10000):native_signed(std::trunc(a/b));break;
                    case 0x110:result=b==0?0:native_signed(a-std::trunc(a/b)*b);break;
                    case 0x118:result=native_signed(a+b);break;
                    case 0x120:result=native_signed(a-b);break;
                    case 0x128:result=std::floor(a/std::ldexp(1.0,unsigned(ib)&31));break;
                    case 0x130:result=double(int32_t(uint32_t(ia)<<(unsigned(ib)&31)));break;
                    case 0x168:result=double(ia^ib);break;
                    case 0x180:result=double(ia&ib);break;
                    case 0x188:result=double(ia|ib);break;
                }
            }else if(real){
                if(opcode==0x101)result=a*b;
                else if(opcode==0x109)result=a/((b==0||(x87&&std::isnan(b)))?0.00001:b);
                else if(opcode==0x119)result=a+b;else result=a-b;
                result=native_float(result);type=1;
            }else if(opcode==0x170||opcode==0x178){
                result=opcode==0x170?(a!=0&&b!=0):(a!=0||b!=0);
            }else if((opcode>=0x138&&opcode<=0x161)&&(opcode&7)<=1){
                const bool real_compare=(opcode&7)==1;
                double left=a,right=b;
                if(real_compare&&!x87){left=native_float(a);right=native_float(b);}
                const int operation=(opcode-0x138)/8;
                if(real_compare&&(std::isnan(left)||std::isnan(right))){
                    result=x87?(operation==1?-1:(operation==0||operation==4?1:0)):(operation==5?1:0);
                }else switch(operation){
                    case 0:result=left<=right?1:0;break;
                    case 1:result=(real_compare?-1.0:1.0)*double(left<right);break;
                    case 2:result=-1.0*double(left>=right);break;
                    case 3:result=left>right?1:0;break;
                    case 4:result=left==right?1:0;break;
                    case 5:result=left!=right?1:0;break;
                }
            }else supported=false;
            if(!supported)break;
            values[count-2]={result,type};--count;
        }
        index=next;last_offset=offset;++consumed;
    }
    if(!consumed)return stopped();
    for(size_t n=0;n<count;++n){
        lua_pushnumber(lua,values[n].value);lua_rawseti(lua,stack,int(base+n+1));
        lua_pushinteger(lua,values[n].type);lua_rawseti(lua,types,int(base+n+1));
    }
    for(size_t n=base+count;n<original;++n){
        lua_pushnil(lua);lua_rawseti(lua,stack,int(n+1));lua_pushnil(lua);lua_rawseti(lua,types,int(n+1));
    }
    native_number_field(lua,frame,"index",double(index+1));
    native_number_field(lua,1,"current_offset",last_offset);
    lua_getfield(lua,1,"steps");const double steps=lua_tonumber(lua,-1);lua_pop(lua,1);
    native_number_field(lua,1,"steps",steps+consumed);
    lua_settop(lua,initial);lua_pushinteger(lua,consumed);return 1;
}
