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
bool native_argument(lua_State* lua,int frame,int argument,int declared_type,NativeScalar& result) {
    const int args=native_field(lua,frame,"args");
    // The Lua interpreter resolves slots beyond argc from caller frames.
    if(!lua_istable(lua,args)||size_t(argument)>lua_objlen(lua,args))return false;
    lua_rawgeti(lua,args,argument);
    if(lua_type(lua,-1)!=LUA_TNUMBER)return false;
    result={lua_tonumber(lua,-1),declared_type};
    const int arg_types=native_field(lua,frame,"arg_types");
    if(!lua_istable(lua,arg_types))return !lua_toboolean(lua,arg_types);
    lua_rawgeti(lua,arg_types,argument);
    if(!lua_toboolean(lua,-1))return true;
    const double kind=lua_tonumber(lua,-1);
    if(lua_type(lua,-1)!=LUA_TNUMBER||(kind!=0&&kind!=1))return false;
    result.type=int(kind);
    return true;
}
struct NativeArraySlot { int array,values,element; };
bool native_array_slot(lua_State* lua,int globals,const uint8_t* bytes,int type,
                       double index,NativeArraySlot& result) {
    const uint16_t flags=u16(bytes+2);
    const int scope=(flags>>5)&7;
    if((scope!=1&&scope!=2)||flags!=(0x800|(scope<<5)|(type<<8))||
       !native_integer32(index))return false;
    lua_rawgeti(lua,globals,scope);
    if(!lua_istable(lua,-1))return false;
    lua_pushnumber(lua,u32(bytes+4));lua_rawget(lua,-2);
    const int array=lua_gettop(lua);
    if(!lua_istable(lua,array)||lua_getmetatable(lua,array))return false;
    lua_getfield(lua,array,"kind");
    size_t kind_size=0;
    const char* kind=lua_tolstring(lua,-1,&kind_size);
    if(kind_size!=5||std::memcmp(kind,"array",5)!=0)return false;
    lua_pop(lua,1);
    lua_getfield(lua,array,"element_type");
    if(lua_type(lua,-1)!=LUA_TNUMBER||lua_tonumber(lua,-1)!=type)return false;
    lua_pop(lua,1);
    lua_getfield(lua,array,"dims");
    if(!lua_istable(lua,-1)||lua_getmetatable(lua,-1)||lua_objlen(lua,-1)!=1)return false;
    lua_rawgeti(lua,-1,1);
    const double size=lua_tonumber(lua,-1);
    if(lua_type(lua,-1)!=LUA_TNUMBER||size<1||!native_integer32(size))return false;
    lua_pop(lua,2);
    const int values=native_field(lua,array,"values");
    if(!lua_istable(lua,values)||lua_getmetatable(lua,values))return false;
    // Lua's modulo wraps negative indices into the array.
    const int extent=int(size),remainder=int(index)%extent;
    result={array,values,remainder<0?remainder+extent:remainder};
    return true;
}
bool native_store_array(lua_State* lua,int globals,const uint8_t* bytes,int type,
                        const NativeScalar& value,const NativeScalar& index) {
    NativeArraySlot slot;
    if(value.type!=type||!native_array_slot(lua,globals,bytes,type,index.value,slot))return false;
    lua_getfield(lua,slot.array,"revision");
    if(lua_toboolean(lua,-1)&&lua_type(lua,-1)!=LUA_TNUMBER)return false;
    const double next_revision=lua_tonumber(lua,-1)+1;
    lua_pop(lua,1);

    // A matched numeric type assigns the exact Lua value.
    lua_pushnumber(lua,value.value);lua_rawseti(lua,slot.values,slot.element);
    native_number_field(lua,slot.array,"revision",next_revision);
    return true;
}
bool native_load_array(lua_State* lua,int globals,const uint8_t* bytes,NativeScalar& index) {
    const int type=(u16(bytes+2)>>8)&7;
    NativeArraySlot slot;
    if(type>1||!native_array_slot(lua,globals,bytes,type,index.value,slot))return false;
    lua_rawgeti(lua,slot.values,slot.element);
    if(lua_isnil(lua,-1)){
        lua_pushnumber(lua,0);lua_rawseti(lua,slot.values,slot.element);
        index={0,type};
    }else{
        if(lua_type(lua,-1)!=LUA_TNUMBER)return false;
        index={lua_tonumber(lua,-1),type};
    }
    return true;
}
bool native_check_arguments(lua_State* lua,int frame,const uint8_t* bytes) {
    const auto count=u16(bytes+2);
    if(!count)return true;
    const int args=native_field(lua,frame,"args");
    if(!lua_istable(lua,args)||lua_getmetatable(lua,args)||lua_objlen(lua,args)<count)return false;
    const int types=native_field(lua,frame,"arg_types");
    const bool explicit_types=lua_toboolean(lua,types);
    if(explicit_types&&(!lua_istable(lua,types)||lua_getmetatable(lua,types)))return false;
    for(unsigned n=0;n<count;++n){
        const int expected=bytes[4+n];
        if(expected>1)return false;
        if(explicit_types){
            lua_rawgeti(lua,types,int(n+1));
            if(lua_toboolean(lua,-1)){
                if(lua_type(lua,-1)!=LUA_TNUMBER||lua_tonumber(lua,-1)!=expected)return false;
                lua_pop(lua,1);
                continue;
            }
            lua_pop(lua,1);
        }
        lua_rawgeti(lua,args,int(n+1));
        if(lua_type(lua,-1)!=LUA_TNUMBER)return false;
        const double value=lua_tonumber(lua,-1);
        const int actual=std::isfinite(value)&&std::trunc(value)==value?0:1;
        lua_pop(lua,1);
        if(actual!=expected)return false;
    }
    return true;
}
bool native_allocate_locals(lua_State* lua,int frame,const uint8_t* bytes) {
    const auto count=u16(bytes+2);
    if(!count)return true;
    const int locals=native_field(lua,frame,"locals");
    if(!lua_istable(lua,locals)||lua_getmetatable(lua,locals))return false;
    for(unsigned n=0;n<count;++n)if(bytes[4+n]>1)return false;
    for(unsigned n=0;n<count;++n){lua_pushnumber(lua,0);lua_rawseti(lua,locals,int(n));}
    return true;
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
    lua_getfield(lua,1,"native_line");const bool native_line=lua_isnil(lua,-1)||lua_toboolean(lua,-1);lua_pop(lua,1);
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
    if(raw_index<1||raw_index>data.parsed->offsets.size()||std::trunc(raw_index)!=raw_index)return stopped();
    size_t index=size_t(raw_index)-1;
    // Calls and other Lua-only instructions frequently sit
    // between short numeric batches. Leave their operands in Lua.
    const uint16_t first_opcode=u16(data.parsed->bytes.data()+data.parsed->offsets[index]);
    if(first_opcode>=0x220&&first_opcode!=0x2d0&&first_opcode!=0x2d1&&
       first_opcode!=0x800&&first_opcode!=0x802&&first_opcode!=0x803&&first_opcode!=0x829&&
       first_opcode!=0x836&&first_opcode!=0x837&&first_opcode!=0x850&&(first_opcode!=0x83a||!native_line)&&
       (first_opcode<0x82c||first_opcode>0x82f)&&first_opcode!=0x83e&&first_opcode!=0x83f)return stopped();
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
    lua_getfield(lua,1,"line_changed");const bool line_hook=!lua_isnil(lua,-1);lua_pop(lua,1);
    int consumed=0;uint32_t last_offset=0;
    auto publish=[&](){
        for(size_t n=0;n<count;++n){
            lua_pushnumber(lua,values[n].value);lua_rawseti(lua,stack,int(base+n+1));
            lua_pushinteger(lua,values[n].type);lua_rawseti(lua,types,int(base+n+1));
        }
        for(size_t n=base+count;n<original;++n){
            lua_pushnil(lua);lua_rawseti(lua,stack,int(n+1));lua_pushnil(lua);lua_rawseti(lua,types,int(n+1));
        }
    };
    auto finish=[&](bool reset){
        publish();native_number_field(lua,frame,"index",double(index+1));
        native_number_field(lua,1,"current_offset",last_offset);
        lua_getfield(lua,1,"steps");const double steps=lua_tonumber(lua,-1);lua_pop(lua,1);
        native_number_field(lua,1,"steps",steps+consumed);
        if(reset)lua_settop(lua,initial);lua_pushinteger(lua,consumed);return 1;
    };
    while(consumed<budget&&index<data.parsed->offsets.size()){
        const uint32_t offset=data.parsed->offsets[index];const auto* bytes=data.parsed->bytes.data()+offset;
        const uint16_t opcode=u16(bytes);
        size_t next=index+1;
        bool supported=true;
        if(opcode==0x83a){
            if(!native_line)break;
            const uint16_t raw_line=u16(bytes+2);
            native_number_field(lua,frame,"line",raw_line>=32768?int(raw_line)-65536:int(raw_line));
            if(line_hook){
                index=next;last_offset=offset;++consumed;finish(false);
                lua_getfield(lua,1,"line_changed");lua_pushvalue(lua,1);lua_pushvalue(lua,frame);
                if(lua_pcall(lua,2,0,0)!=0)return lua_error(lua);
                lua_settop(lua,initial);lua_pushinteger(lua,consumed);return 1;
            }
        }else if(opcode==0x800||opcode==0x803){
            if(count==capacity)break;
            double value;
            if(opcode==0x800)value=int32_t(u32(bytes+2));
            else {const auto bits=u32(bytes+2);float real;std::memcpy(&real,&bits,4);value=real;}
            values[count++]={value,opcode==0x803?1:0};
        }else if(opcode==0x82f){
            if(!count)break;--count;
        }else if(opcode==0x829||opcode==0x836){
            const int saved_top=lua_gettop(lua);
            const bool valid=opcode==0x829?native_allocate_locals(lua,frame,bytes):native_check_arguments(lua,frame,bytes);
            lua_settop(lua,saved_top);
            if(!valid)break;
        }else if(opcode==0x82c||opcode==0x82d||opcode==0x82e||opcode==0x850){
            if(opcode!=0x82c&&!count)break;
            bool branch=true;
            unsigned relative_at=2;
            if(opcode==0x850){
                const auto choices=u16(bytes+2);
                const double value=values[count-1].value;
                if(!choices||!std::isfinite(value)||std::trunc(value)!=value)break;
                const auto selection=value>=0&&value<choices?unsigned(value):unsigned(choices-1);
                relative_at=4+4*selection;
            }else if(opcode!=0x82c){
                const auto value=values[count-1];
                bool condition=value.value!=0;
                if(x87&&value.type==1&&std::isnan(value.value))condition=false;
                branch=condition==(opcode==0x82d);
            }
            if(branch){
                const int64_t target=int64_t(offset)+relative_at+4+int32_t(u32(bytes+relative_at));
                if(target<0||target>4294967295ll)break;
                const auto found=std::lower_bound(data.parsed->offsets.begin(),data.parsed->offsets.end(),uint32_t(target));
                if(found==data.parsed->offsets.end()||*found!=target)break;
                next=size_t(found-data.parsed->offsets.begin());
            }
            if(opcode!=0x82c)--count;
        }else if(opcode==0x802||opcode==0x1b0||opcode==0x1b1||opcode==0x210||opcode==0x211){
            const uint16_t flags=u16(bytes+2);
            const unsigned scope=(flags/32)%8,type=(flags/256)%8;
            const int16_t local_offset=int16_t(u16(bytes+8));
            const bool load=opcode==0x802;
            if((flags&31)!=0||flags/2048%4!=0||scope>3||type>1||
               (!load&&scope==0)||
               (!load&&type!=unsigned(opcode&1))||(load&&count==capacity)||(!load&&!count))break;
            const int saved_top=lua_gettop(lua);
            if(scope==3&&local_offset<0){
                if(!load||local_offset==-1)break;
                const bool numeric=native_argument(lua,frame,-local_offset-1,int(type),values[count]);
                lua_settop(lua,saved_top);
                if(!numeric)break;
                ++count;
            }else{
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
            }
        }else if(opcode==0x837){
            if(!count)break;
            const int saved_top=lua_gettop(lua);
            const bool loaded=native_load_array(lua,globals,bytes,values[count-1]);
            lua_settop(lua,saved_top);
            if(!loaded)break;
        }else if(opcode==0x2d0||opcode==0x2d1){
            if(count<2)break;
            const int saved_top=lua_gettop(lua);
            const bool stored=native_store_array(lua,globals,bytes,opcode&1,values[count-2],values[count-1]);
            lua_settop(lua,saved_top);
            if(!stored)break;
            count-=2;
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
    return finish(true);
}
