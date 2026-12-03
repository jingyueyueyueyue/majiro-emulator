// Included after the software pixel run(). No SDL dependency on the producer.
namespace {
struct DeferredPage {
    majiro::render::DisplayList list;
    std::vector<std::string> replay;
    std::set<int> sources;
};
bool gpu_enabled=false;
uint64_t gpu_identity=0,gpu_revision=0;
size_t gpu_source_bytes=0;
std::map<int,DeferredPage> gpu_pages;
using TextureKey=std::tuple<int,int,int>;
std::map<TextureKey,majiro::render::Texture> gpu_sources;

void gpu_invalidate(int page){
    auto it=gpu_sources.lower_bound({page,-1,0});
    while(it!=gpu_sources.end()&&std::get<0>(it->first)==page){
        gpu_source_bytes-=it->second.rgba->size();
        it=gpu_sources.erase(it);
    }
}
void gpu_invalidate_write(int page){
    gpu_invalidate(page);
    if(auto found=pages.find(page);found!=pages.end()&&found->second.antidata)
        gpu_invalidate(found->second.antidata);
}
void gpu_prune_sources(){
    for(auto it=gpu_sources.begin();it!=gpu_sources.end();){
        const int page=std::get<0>(it->first);
        if(pages.count(page)){
            it=gpu_sources.upper_bound({page,8191,4});
        }else{
            gpu_source_bytes-=it->second.rgba->size();
            it=gpu_sources.erase(it);
        }
    }
}
static void gpu_software_write(const std::string& operation,const std::string& request,
    const int64_t* typed,size_t count){
    // Invalidate actual destinations, including independently attached alpha
    // planes. Batch replay enters here once for every contained command.
    if(operation=="reset"||operation=="reset_pages"||operation=="checkpoint_rollback"){
        gpu_sources.clear();gpu_source_bytes=0;return;
    }
    if(operation=="alpha"){
        std::istringstream input(request);std::string ignored;int owner=0,mask=0;
        if(input>>ignored>>owner>>mask)gpu_invalidate(mask);
        return;
    }
    if(operation=="get"||operation=="pixel"||operation=="stats"||operation=="perf"||
       operation=="session"||operation=="checkpoint_export"||operation=="checkpoint_begin"||
       operation=="checkpoint_commit"||operation=="batch"||operation=="png"||operation=="cachebmp"||
       operation=="drawmode"||operation=="antidata"||operation=="alpha"||operation=="release"||
       operation=="fontfile"||operation=="font_dialog"||operation=="sha256"||
       operation.rfind("save_",0)==0||operation=="render"||operation=="renderfast"||
       operation=="renderref"||operation=="present"||operation=="presentview"||operation=="presentzoom")return;
    int argument=0;
    if(operation=="copy"||operation=="extcopy"||operation=="swap"||operation=="mosaic"||
       operation=="revmulcopy"||operation=="mulcopy"||operation=="modify"||operation=="thumbrect"||
       operation=="tablecopy"||operation=="fadetablecopy")argument=5;
    else if(operation=="thumbnail"||operation=="alphatable"||operation=="fuchidori"||operation=="projquad")argument=1;
    else if(operation=="textrun")argument=2;
    else if(operation=="smoothframe")argument=7;
    // All other current writers carry their destination as operand zero.
    std::istringstream input(request);std::string ignored;input>>ignored;
    auto operand=[&](int index){
        int value=0;
        if(typed){if(size_t(index)<count&&typed[index]>=std::numeric_limits<int>::min()&&
            typed[index]<=std::numeric_limits<int>::max())value=int(typed[index]);}
        else for(int n=0;n<=index;++n)if(!(input>>value))return 0;
        return value;
    };
    const int destination=operand(argument);
    if(destination>0)gpu_invalidate_write(destination);
    if(operation=="swap"){
        std::istringstream values(request);values>>ignored;int first=0,second=0;values>>first>>second;
        gpu_invalidate_write(first);
    }
}
void gpu_materialize(int page){
    auto found=gpu_pages.find(page);if(found==gpu_pages.end())return;
    auto replay=std::move(found->second.replay);gpu_pages.erase(found);
    for(const auto& request:replay)require(run(request).rfind("OK",0)==0,"GPU software replay failed");
}
void gpu_flush(){while(!gpu_pages.empty())gpu_materialize(gpu_pages.begin()->first);}
void gpu_prepare_write(int source){
    std::vector<int> dependents;
    for(const auto& entry:gpu_pages)if(entry.second.sources.count(source))dependents.push_back(entry.first);
    for(int destination:dependents)gpu_materialize(destination);
}
majiro::render::Texture gpu_texture(int page,int slot=-1,int scale=0){
    gpu_materialize(page);
    const TextureKey key{page,slot,scale};
    if(auto found=gpu_sources.find(key);found!=gpu_sources.end())return found->second;
    const auto& source=get(page);
    auto bytes=std::make_shared<std::vector<uint8_t>>();
    int width=source.w,height=source.h;
    if(slot>=0){
        // Glyph draws only read a single cell from each atlas. Keep immutable
        // snapshots of those cells across frames, including the alpha atlas.
        const int size=16*scale,sx=(slot%64)*size,sy=(slot/64)*size;
        require(sx+size<=source.w&&sy+size<=source.h,"glyph atlas bounds");
        width=height=size;
        const size_t row_bytes=size_t(size)*4;
        bytes->resize(row_bytes*size);
        for(int y=0;y<size;++y){
            const auto source_offset=(size_t(sy+y)*source.w+sx)*4;
            std::memcpy(bytes->data()+size_t(y)*row_bytes,source.rgba.data()+source_offset,row_bytes);
        }
    }else{
        *bytes=source.rgba;
    }
    majiro::render::Texture texture{++gpu_identity,width,height,bytes};
    constexpr size_t limit=96u*1024*1024;
    while(!gpu_sources.empty()&&gpu_source_bytes+bytes->size()>limit){
        gpu_source_bytes-=gpu_sources.begin()->second.rgba->size();gpu_sources.erase(gpu_sources.begin());
    }
    if(bytes->size()<=limit){gpu_source_bytes+=bytes->size();gpu_sources.emplace(key,texture);}
    return texture;
}
majiro::render::Draw gpu_source(int page,int slot=-1,int scale=0){
    majiro::render::Draw draw;draw.texture=gpu_texture(page,slot,scale);
    const auto& source=get(page);draw.source_alpha=source.alpha;draw.mode=source.drawmode;
    if(source.antidata)draw.mask=gpu_texture(source.antidata,slot,scale);
    return draw;
}
void gpu_dependencies(DeferredPage& pending,int source){
    pending.sources.insert(source);if(get(source).antidata)pending.sources.insert(get(source).antidata);
}
void gpu_rectangle(DeferredPage& pending,majiro::render::Draw draw,int sx,int sy,int w,int h,int x,int y){
    majiro::render::unit_rectangle(draw,pending.list.width,pending.list.height,sx,sy,w,h,x,y);
    if(draw.right>draw.left&&draw.bottom>draw.top)pending.list.draws.push_back(std::move(draw));
}
DeferredPage& gpu_pending(int page){
    if(!gpu_pages.count(page)){
        const auto& source=get(page);DeferredPage pending;
        pending.list={source.w,source.h,0,++gpu_revision,{}};
        auto draw=gpu_source(page);draw.kind=majiro::render::Draw::copy;
        draw.source_alpha=false;draw.mask={};
        gpu_rectangle(pending,std::move(draw),0,0,source.w,source.h,0,0);
        gpu_pages.emplace(page,std::move(pending));
    }
    return gpu_pages.at(page);
}
majiro::render::Draw gpu_solid(int width,int height,int left,int top,int right,int bottom,uint32_t color){
    majiro::render::Draw draw;draw.kind=majiro::render::Draw::copy;
    auto bytes=std::make_shared<std::vector<uint8_t>>(std::initializer_list<uint8_t>{
        uint8_t(color),uint8_t(color>>8),uint8_t(color>>16),255});
    draw.texture={++gpu_identity,1,1,bytes};draw.left=left;draw.top=top;draw.right=right;draw.bottom=bottom;
    draw.samples_x.assign(width,0);draw.samples_y.assign(height,0);return draw;
}
void gpu_home(majiro::render::DisplayList& list,int hx,int hy,int kind){
    if(hx==0&&hy==0)return;
    const int64_t dx=kind==1?-int64_t(hx):int64_t(hx),dy=kind==1?-int64_t(hy):int64_t(hy);
    auto clip=[](int64_t value,int limit){return int(std::clamp<int64_t>(value,0,limit));};
    auto backdrop=gpu_solid(list.width,list.height,clip(dx,list.width),clip(dy,list.height),
        clip(dx+list.width,list.width),clip(dy+list.height,list.height),list.clear);
    for(auto& draw:list.draws){
        draw.left=clip(draw.left+dx,list.width);draw.right=clip(draw.right+dx,list.width);
        draw.top=clip(draw.top+dy,list.height);draw.bottom=clip(draw.bottom+dy,list.height);
        if(draw.right<=draw.left||draw.bottom<=draw.top)continue;
        auto shift=[](std::vector<int32_t>& samples,int extent,int64_t amount,int& offset){
            if(samples.empty()){offset=int(int64_t(offset)-amount);return;}
            std::vector<int32_t> shifted(size_t(extent),-1);
            for(int n=0;n<extent;++n)if(int64_t(n)-amount>=0&&int64_t(n)-amount<extent)
                shifted[n]=samples[size_t(int64_t(n)-amount)];
            samples=std::move(shifted);
        };
        shift(draw.samples_x,list.width,dx,draw.offset_x);shift(draw.samples_y,list.height,dy,draw.offset_y);
    }
    list.draws.insert(list.draws.begin(),std::move(backdrop));list.clear=0;
}
bool gpu_sprite(majiro::render::DisplayList& list,int source,int sx,int sy,int w,int h,
                double x,double y,double xs,double ys,double angle,int anti,bool centered){
    const auto& page=get(source);
    if(page.depth!=32||!std::isfinite(x)||!std::isfinite(y)||!std::isfinite(xs)||!std::isfinite(ys)||
       !std::isfinite(angle)||angle!=0||std::abs(xs)>3.4028234663852886e38||
       std::abs(ys)>3.4028234663852886e38||anti<0||anti>255)return false;
    if(w<=0||h<=0||xs==0||ys==0||anti==255)return true;
    auto draw=gpu_source(source);draw.anti=anti;
    const double base_x=x-(centered?w/2.0:0),base_y=y-(centered?h/2.0:0);
    if(xs==1&&ys==1&&base_x==std::floor(base_x)&&base_y==std::floor(base_y)&&
       base_x>=-2147483647.0&&base_x<=2147483647.0&&base_y>=-2147483647.0&&base_y<=2147483647.0){
        // Unit kernels replace source alpha by the independent mask alpha;
        // the general transformed kernel blends the original fourth byte.
        draw.effective_alpha=true;
        majiro::render::unit_rectangle(draw,list.width,list.height,sx,sy,w,h,int(base_x),int(base_y));
    }else{
        draw.left=0;draw.top=0;draw.right=list.width;draw.bottom=list.height;
        if(!majiro::render::sample_axis(draw.samples_x,list.width,page.w,sx,w,x,xs,centered)||
           !majiro::render::sample_axis(draw.samples_y,list.height,page.h,sy,h,y,ys,centered))return false;
        // Match CPU's proven near-unit fast path, including mask alpha.
        auto unit=[](int extent,double base,double position,double scale,bool center){
            const double origin=center?extent/2.0:0;
            auto sample=[&](double n){return((base+n+0.5-position)/scale)+origin;};
            const double first=sample(0),last=sample(extent-1)-(extent-1),margin=0.000001;
            return first>margin&&first<1-margin&&last>margin&&last<1-margin&&sample(-1)<-margin&&sample(extent)>extent+margin;
        };
        if(xs>0&&ys>0&&base_x==std::floor(base_x)&&base_y==std::floor(base_y)&&
           unit(w,base_x,x,xs,centered)&&unit(h,base_y,y,ys,centered))draw.effective_alpha=true;
    }
    if(draw.right>draw.left&&draw.bottom>draw.top)list.draws.push_back(std::move(draw));return true;
}
std::optional<std::string> gpu_command(const std::string& request){
    if(!gpu_enabled||!host.display_list)return {};
    std::istringstream input(request);std::string operation;input>>operation;
    if(operation=="stats"||operation=="perf"||operation=="session")return {};
    if(operation=="present"||operation=="presentview"){
        int base,kind=0,hx=0,hy=0;std::string path;
        bool valid=bool(input>>base);
        if(operation=="presentview")valid=valid&&bool(input>>kind>>hx>>hy)&&(kind>=0&&kind<=2)&&
            (kind!=2||(hx==0&&hy==0));
        valid=valid&&bool(input>>path)&&path=="screen";
        std::string row;std::getline(input,row);
        if(!row.empty()&&row.find_first_not_of(" \t\r")==std::string::npos)row.clear();
        if(valid&&row.empty()&&get(base).depth==32){
            majiro::render::DisplayList list;
            auto found=gpu_pages.find(base);
            if(found!=gpu_pages.end())list=found->second.list;
            else{
                const auto& page=get(base);list={page.w,page.h,0,++gpu_revision,{}};
                auto draw=gpu_source(base);draw.kind=majiro::render::Draw::copy;
                // A render base starts from raw background bytes, without an
                // attached mask conversion. Opaque export happens at the end.
                draw.source_alpha=false;draw.mask={};
                majiro::render::unit_rectangle(draw,list.width,list.height,0,0,page.w,page.h,0,0);list.draws.push_back(std::move(draw));
            }
            while(valid&&std::getline(input,row)){
                if(row.empty())continue;
                int page,sx,sy,w,h,anti,centered;double x,y,xs,ys,angle;
                parse_render_row(row,page,sx,sy,w,h,x,y,xs,ys,angle,anti,centered);
                valid=gpu_sprite(list,page,sx,sy,w,h,x,y,xs,ys,angle,anti,centered!=0);
            }
            if(valid)gpu_home(list,hx,hy,kind);
            if(valid&&host.display_list(list)){
                if(operation=="presentview")screen_view.defer(list.width,list.height,[list]{return majiro::render::materialize(list);});
                return "OK gpu";
            }
        }
    }
    if(operation=="fill"){
        int page,x,y,w,h;uint32_t color;
        if(input>>page>>x>>y>>w>>h>>color){const auto& target=get(page);
            if(target.depth==32&&!target.antidata){
                gpu_prepare_write(page);
                if(x<=0&&y<=0&&int64_t(x)+w>=target.w&&int64_t(y)+h>=target.h){
                    DeferredPage pending;pending.list={target.w,target.h,color,++gpu_revision,{}};
                    pending.replay.push_back(request);gpu_pages[page]=std::move(pending);
                }else{
                    auto& pending=gpu_pending(page);
                    auto draw=gpu_solid(target.w,target.h,std::max(0,x),std::max(0,y),
                        int(std::min(int64_t(target.w),int64_t(x)+std::max(w,0))),
                        int(std::min(int64_t(target.h),int64_t(y)+std::max(h,0))),color);
                    if(draw.right>draw.left&&draw.bottom>draw.top)pending.list.draws.push_back(std::move(draw));
                    pending.replay.push_back(request);pending.list.revision=++gpu_revision;
                    if(pending.list.draws.size()>2048)gpu_materialize(page);
                }
                gpu_invalidate(page);return "OK";
            }
        }
    }
    if(operation=="blitmod"){
        int dest,source,x,y,w,h;uint32_t color;
        if(input>>dest>>source>>x>>y>>w>>h>>color&&dest!=source){
            const auto& s=get(source);const auto& d=get(dest);
            if(s.depth==32&&d.depth==32&&!d.antidata&&w>=0&&h>=0&&w<=s.w&&h<=s.h&&s.antidata!=dest){
                gpu_prepare_write(dest);auto draw=gpu_source(source);draw.kind=majiro::render::Draw::modulated;draw.color=color;
                auto& pending=gpu_pending(dest);gpu_rectangle(pending,std::move(draw),0,0,w,h,x,y);
                pending.replay.push_back(request);gpu_dependencies(pending,source);
                pending.list.revision=++gpu_revision;gpu_invalidate(dest);
                if(pending.list.draws.size()>2048)gpu_materialize(dest);return "OK";
            }
        }
    }
    if(operation=="glyph9"){
        int dest,white,black,slot,x,y,alpha,scale;uint32_t color;
        if(input>>dest>>white>>black>>slot>>x>>y>>color>>alpha>>scale&&dest!=white&&dest!=black&&
           slot>=0&&slot<8192&&scale>=1&&scale<=4&&alpha>=0&&alpha<=255&&
           get(dest).depth==32&&!get(dest).antidata&&get(white).depth==32&&get(black).depth==32&&
           x>=std::numeric_limits<int>::min()+scale&&x<=std::numeric_limits<int>::max()-scale&&
           y>=std::numeric_limits<int>::min()+scale&&y<=std::numeric_limits<int>::max()-scale){
            const int size=16*scale,sx=slot%64*size,sy=slot/64*size;
            if(sx+size<=get(white).w&&sy+size<=get(white).h&&sx+size<=get(black).w&&sy+size<=get(black).h&&
               get(white).antidata!=dest&&get(black).antidata!=dest){
                gpu_prepare_write(dest);
                auto white_draw=gpu_source(white,slot,scale),black_draw=gpu_source(black,slot,scale);
                white_draw.kind=majiro::render::Draw::glyph_foreground;black_draw.kind=majiro::render::Draw::glyph_outline;
                white_draw.color=(color&0xffffff)|(uint32_t(alpha)<<24);black_draw.color=uint32_t(alpha)<<24;
                constexpr int offsets[9][2]={{-1,-1},{0,-1},{1,-1},{-1,0},{1,0},{-1,1},{0,1},{1,1},{0,0}};
                auto& pending=gpu_pending(dest);
                for(int n=0;n<9;++n)
                    gpu_rectangle(pending,n==8?white_draw:black_draw,0,0,size,size,x+offsets[n][0]*scale,y+offsets[n][1]*scale);
                gpu_dependencies(pending,white);gpu_dependencies(pending,black);
                pending.replay.push_back(request);pending.list.revision=++gpu_revision;gpu_invalidate(dest);
                if(pending.list.draws.size()>2048)gpu_materialize(dest);return "OK";
            }
        }
    }
    if(operation=="copy"||operation=="extcopy"){
        int source,sx,sy,w,h,dest,x,y,anti=0;
        if(input>>source>>sx>>sy>>w>>h>>dest>>x>>y){
            bool profile=true;
            if(operation=="extcopy"){
                profile=bool(input>>anti);input>>std::ws;
                if(!input.eof()){int channels=4,indexed=1;profile=bool(input>>channels>>indexed)&&channels==4&&(indexed==0||indexed==1);}
            }
            const auto& s=get(source);const auto& d=get(dest);input>>std::ws;
            if(profile&&source!=dest&&s.depth==32&&d.depth==32&&!d.antidata&&s.antidata!=dest&&anti>=0&&anti<=255&&input.eof()){
                const bool copies_all_channels=operation=="copy"||(anti==0&&!s.alpha&&!s.antidata);
                gpu_prepare_write(dest);
                auto draw=gpu_source(source);
                draw.kind=copies_all_channels?majiro::render::Draw::copy:majiro::render::Draw::extcopy;
                draw.anti=anti;
                const int64_t offset_x=int64_t(sx)-x,offset_y=int64_t(sy)-y;
                if(copies_all_channels&&x<=0&&y<=0&&offset_x>=0&&offset_y>=0&&
                   int64_t(x)+w>=d.w&&int64_t(y)+h>=d.h&&offset_x+d.w<=s.w&&offset_y+d.h<=s.h){
                    // A complete overwrite does not read the previous destination.
                    DeferredPage replacement;
                    replacement.list={d.w,d.h,0,++gpu_revision,{}};
                    gpu_rectangle(replacement,std::move(draw),sx,sy,w,h,x,y);
                    gpu_dependencies(replacement,source);
                    replacement.replay.push_back(request);
                    gpu_pages.insert_or_assign(dest,std::move(replacement));
                    gpu_invalidate(dest);
                    return "OK";
                }
                auto& pending=gpu_pending(dest);gpu_rectangle(pending,std::move(draw),sx,sy,w,h,x,y);
                gpu_dependencies(pending,source);pending.replay.push_back(request);
                pending.list.revision=++gpu_revision;gpu_invalidate(dest);
                if(pending.list.draws.size()>2048)gpu_materialize(dest);return "OK";
            }
        }
    }
    if(operation=="paste"){
        int dest,source,sx,sy,w,h,anti,centered;double x,y,xs,ys,angle;
        if(input>>dest>>source>>sx>>sy>>w>>h>>x>>y>>xs>>ys>>angle>>anti>>centered&&
           dest!=source&&get(dest).depth==32&&!get(dest).antidata&&get(source).antidata!=dest){
            gpu_prepare_write(dest);
            majiro::render::DisplayList draws;draws.width=get(dest).w;draws.height=get(dest).h;
            if(gpu_sprite(draws,source,sx,sy,w,h,x,y,xs,ys,angle,anti,centered!=0)){
                auto& pending=gpu_pending(dest);
                for(auto& draw:draws.draws)pending.list.draws.push_back(std::move(draw));
                gpu_dependencies(pending,source);pending.replay.push_back(request);
                pending.list.revision=++gpu_revision;gpu_invalidate(dest);
                if(pending.list.draws.size()>2048)gpu_materialize(dest);return "OK";
            }
        }
    }
    // CPU reads, alias-sensitive writes, indexed storage, rotation and legacy
    // retained-border views replay their original commands before proceeding.
    gpu_flush();
    return {};
}
}

