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
using TextureKey=std::tuple<int,uint32_t,int>;
std::map<TextureKey,majiro::render::Texture> gpu_sources;

void gpu_invalidate(int page){
    for(auto it=gpu_sources.begin();it!=gpu_sources.end();){
        if(std::get<0>(it->first)==page){gpu_source_bytes-=it->second.rgba->size();it=gpu_sources.erase(it);}
        else ++it;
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
majiro::render::Texture gpu_texture(int page,uint32_t color=0xffffffffu,int kind=0){
    gpu_materialize(page);
    const TextureKey key{page,color,kind};
    if(auto found=gpu_sources.find(key);found!=gpu_sources.end())return found->second;
    const auto& source=get(page);require(source.depth==32,"GPU source requires RGBA");
    auto bytes=std::make_shared<std::vector<uint8_t>>(source.rgba);
    for(size_t at=0;at<bytes->size();at+=4){
        unsigned alpha=source.alpha||source.antidata?alpha_at(source,at/4):255;
        for(int c=0;c<3;++c){
            if(kind==1)(*bytes)[at+c]=uint8_t(unsigned(source.rgba[at+c])*(((color>>((c+1)*8))&255)+1)>>8);
            else if(kind==2)(*bytes)[at+c]=uint8_t(color>>(c*8));
        }
        if(kind==1)alpha=alpha*((color&255)+1)>>8;
        else if(kind==2||kind==3)alpha=alpha*((color>>24)&255)/255;
        else if(kind==5){const unsigned anti=255-(color>>24);alpha=alpha>anti?alpha-anti:0;}
        (*bytes)[at+3]=uint8_t(alpha);
    }
    majiro::render::Texture texture{++gpu_identity,source.w,source.h,bytes};
    constexpr size_t limit=96u*1024*1024;
    while(!gpu_sources.empty()&&gpu_source_bytes+bytes->size()>limit){
        gpu_source_bytes-=gpu_sources.begin()->second.rgba->size();gpu_sources.erase(gpu_sources.begin());
    }
    if(bytes->size()<=limit){gpu_source_bytes+=bytes->size();gpu_sources.emplace(key,texture);}
    return texture;
}
void gpu_draw(DeferredPage& page,majiro::render::Texture texture,int sx,int sy,int w,int h,int x,int y,bool blend=true){
    page.list.draws.push_back({std::move(texture),float(sx),float(sy),float(w),float(h),float(x),float(y),float(w),float(h),blend});
}
std::optional<std::string> gpu_command(const std::string& request){
    if(!gpu_enabled||!host.display_list)return {};
    std::istringstream input(request);std::string operation;input>>operation;
    if(operation=="stats"||operation=="perf"||operation=="session")return {};
    if(operation=="present"||operation=="presentview"){
        int page;std::string path;input>>page>>path;
        if(operation=="presentview"){
            input.clear();input.str(request);int kind,hx,hy;input>>operation>>page>>kind>>hx>>hy>>path;
            if(kind!=2&&(hx||hy)){gpu_flush();return {};}
        }
        input>>std::ws;
        if(path=="screen"&&input.eof()){
            auto found=gpu_pages.find(page);
            if(found!=gpu_pages.end()&&host.display_list(found->second.list))return "OK gpu";
        }
    }
    if(operation=="fill"){
        int page,x,y,w,h;uint32_t color;
        if(input>>page>>x>>y>>w>>h>>color){const auto& target=get(page);
            if(x==0&&y==0&&w==target.w&&h==target.h&&target.depth==32&&!target.antidata){
                gpu_prepare_write(page);gpu_invalidate(page);
                DeferredPage pending;pending.list={w,h,color,++gpu_revision,{}};pending.replay.push_back(request);
                gpu_pages[page]=std::move(pending);return "OK";
            }
        }
    }
    if(operation=="blitmod"){
        int dest,source,x,y,w,h;uint32_t color;
        if(input>>dest>>source>>x>>y>>w>>h>>color&&dest!=source&&gpu_pages.count(dest)){
            const auto& s=get(source);const auto& d=get(dest);
            if(s.depth==32&&d.depth==32&&!d.antidata&&w>=0&&h>=0&&w<=s.w&&h<=s.h){
                gpu_prepare_write(dest);
                auto texture=gpu_texture(source,color,1);auto& pending=gpu_pages.at(dest);
                gpu_draw(pending,std::move(texture),0,0,w,h,x,y);pending.replay.push_back(request);
                pending.sources.insert(source);
                pending.list.revision=++gpu_revision;gpu_invalidate(dest);
                if(pending.list.draws.size()>2048)gpu_materialize(dest);
                return "OK";
            }
        }
    }
    if(operation=="glyph9"){
        int dest,white,black,slot,x,y,alpha,scale;uint32_t color;
        if(input>>dest>>white>>black>>slot>>x>>y>>color>>alpha>>scale&&dest!=white&&dest!=black&&
           slot>=0&&slot<8192&&scale>=1&&scale<=4&&alpha>=0&&alpha<=255&&gpu_pages.count(dest)&&!get(dest).antidata){
            const int size=16*scale,sx=slot%64*size,sy=slot/64*size;
            if(sx+size<=get(white).w&&sy+size<=get(white).h&&sx+size<=get(black).w&&sy+size<=get(black).h){
                gpu_prepare_write(dest);
                auto white_texture=gpu_texture(white,(color&0xffffff)|(uint32_t(alpha)<<24),2);
                auto black_texture=gpu_texture(black,uint32_t(alpha)<<24,3);
                constexpr int offsets[9][2]={{-1,-1},{0,-1},{1,-1},{-1,0},{1,0},{-1,1},{0,1},{1,1},{0,0}};
                auto& pending=gpu_pages.at(dest);
                for(int n=0;n<9;++n)gpu_draw(pending,n==8?white_texture:black_texture,sx,sy,size,size,x+offsets[n][0]*scale,y+offsets[n][1]*scale);
                pending.sources.insert(white);pending.sources.insert(black);
                pending.replay.push_back(request);pending.list.revision=++gpu_revision;gpu_invalidate(dest);
                if(pending.list.draws.size()>2048)gpu_materialize(dest);
                return "OK";
            }
        }
    }
    if(operation=="copy"||operation=="extcopy"){
        int source,sx,sy,w,h,dest,x,y,anti=0;
        if(input>>source>>sx>>sy>>w>>h>>dest>>x>>y){
            if(operation=="extcopy")input>>anti;
            const auto& s=get(source);const auto& d=get(dest);
            // Keep clipping and uncommon storage profiles in the exact CPU path.
            input>>std::ws;
            if(source!=dest&&gpu_pages.count(dest)&&s.depth==32&&d.depth==32&&!d.antidata&&
               sx>=0&&sy>=0&&w>0&&h>0&&int64_t(sx)+w<=s.w&&int64_t(sy)+h<=s.h&&
               anti>=0&&anti<=255&&input.eof()){
                gpu_prepare_write(dest);
                auto texture=gpu_texture(source,uint32_t(255-anti)<<24,operation=="copy"?4:5);
                auto& pending=gpu_pages.at(dest);
                gpu_draw(pending,std::move(texture),sx,sy,w,h,x,y,operation!="copy");
                pending.sources.insert(source);pending.replay.push_back(request);
                pending.list.revision=++gpu_revision;gpu_invalidate(dest);
                if(pending.list.draws.size()>2048)gpu_materialize(dest);
                return "OK";
            }
        }
    }
    // Unknown operations and CPU reads form an explicit materialization
    // barrier. This preserves framebuffer effects, indexed masks and saves.
    gpu_flush();
    if(operation!="present"&&operation!="png"&&operation!="pixel"&&operation!="get"&&operation!="checkpoint_export"){
        // Conservative invalidation for uncommon operations, including writes
        // to an independently attached alpha page.
        gpu_sources.clear();gpu_source_bytes=0;
    }
    return {};
}
}
