// Included after the software pixel run(). No SDL dependency on the producer.
namespace {
struct DeferredPage {
    majiro::render::DisplayList list;
    std::vector<std::string> replay;
    std::set<int> sources;
    bool immutable_copy=false;
};
bool gpu_enabled=false;
uint64_t gpu_identity=0,gpu_revision=0;
size_t gpu_source_bytes=0;
std::map<int,DeferredPage> gpu_pages;
using TextureKey=std::tuple<int,int,int>;
struct SourceEntry {
    majiro::render::Texture texture;
    std::list<TextureKey>::iterator lru;
};
std::map<TextureKey,SourceEntry> gpu_sources;
std::list<TextureKey> gpu_source_lru;
struct DeferredSavedPage {
    Page meta;
    majiro::render::DisplayList list;
};
using DeferredSavedMap=std::map<int,std::shared_ptr<const DeferredSavedPage>>;
DeferredSavedMap deferred_saved_pages;
std::optional<DeferredSavedMap> staged_deferred_saved_pages;
using UploadOrigin=majiro::render::Texture::UploadOrigin;
std::map<int,UploadOrigin> gpu_upload_origins;
struct PackedGlyphAtlas {
    int white=0,black=0,white_mask=0,black_mask=0;
    majiro::render::Texture texture;
};
std::optional<PackedGlyphAtlas> gpu_glyph_atlas;
std::map<int,std::set<int>> gpu_readers;
bool gpu_precise_barrier_enabled=!std::getenv("MAJIRO_GPU_PRECISE_BARRIER")||
    std::string(std::getenv("MAJIRO_GPU_PRECISE_BARRIER"))!="0";
bool gpu_scaled_modify_enabled=!std::getenv("MAJIRO_GPU_SCALED_MODIFY")||
    std::string(std::getenv("MAJIRO_GPU_SCALED_MODIFY"))!="0";
bool gpu_deferred_forward_enabled=!std::getenv("MAJIRO_GPU_DEFERRED_FORWARD")||
    std::string(std::getenv("MAJIRO_GPU_DEFERRED_FORWARD"))!="0";
uint64_t gpu_materializations=0,gpu_cpu_barriers=0,gpu_cpu_replayed_pages=0;
uint64_t gpu_last_replay_pages=0,gpu_active_replay_pages=0,gpu_replay_serial=0;
uint64_t gpu_dependency_queries=0,gpu_dependency_candidates=0,gpu_dependency_full_scans=0;
uint64_t gpu_scaled_modify_draws=0,gpu_deferred_source_forwards=0;
bool gpu_cpu_barrier_active=false;
std::array<uint64_t,64> gpu_replay_page_history{};
void gpu_precision_barrier(bool enabled){gpu_precise_barrier_enabled=enabled;}
void gpu_scaled_modify(bool enabled){gpu_scaled_modify_enabled=enabled;}
void gpu_deferred_forward(bool enabled){gpu_deferred_forward_enabled=enabled;}
uint64_t gpu_replay_pages_at(uint64_t serial){
    if(serial>=gpu_replay_serial||serial+gpu_replay_page_history.size()<gpu_replay_serial)return ~uint64_t(0);
    return gpu_replay_page_history[size_t(serial%gpu_replay_page_history.size())];
}
struct GpuCpuBarrier {
    GpuCpuBarrier(){gpu_active_replay_pages=0;gpu_cpu_barrier_active=true;}
    ~GpuCpuBarrier(){
        gpu_last_replay_pages=gpu_active_replay_pages;
        gpu_replay_page_history[size_t(gpu_replay_serial%gpu_replay_page_history.size())]=gpu_active_replay_pages;
        ++gpu_replay_serial;++gpu_cpu_barriers;gpu_cpu_replayed_pages+=gpu_active_replay_pages;
        gpu_cpu_barrier_active=false;
    }
};
void gpu_mark_cpu_barrier(int page){
    if(!gpu_enabled)return;
    const auto found=pages.find(page);
    if(found==pages.end())return;
    gpu_upload_origins[page]=UploadOrigin::cpu_barrier;
    if(const auto mask=found->second.antidata)gpu_upload_origins[mask]=UploadOrigin::cpu_barrier;
}

void gpu_clear_sources(){
    gpu_sources.clear();
    gpu_source_lru.clear();
    gpu_source_bytes=0;
}
auto gpu_erase_source(std::map<TextureKey,SourceEntry>::iterator it){
    gpu_source_bytes-=it->second.texture.rgba->size();
    gpu_source_lru.erase(it->second.lru);
    return gpu_sources.erase(it);
}
void gpu_invalidate(int page){
    if(gpu_glyph_atlas&&(gpu_glyph_atlas->white==page||gpu_glyph_atlas->black==page||
       gpu_glyph_atlas->white_mask==page||gpu_glyph_atlas->black_mask==page))
        gpu_glyph_atlas.reset();
    auto it=gpu_sources.lower_bound({page,-1,0});
    while(it!=gpu_sources.end()&&std::get<0>(it->first)==page){
        it=gpu_erase_source(it);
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
            it=gpu_erase_source(it);
        }
    }
}
static void gpu_software_write(const std::string& operation,const std::string& request,
    const int64_t* typed,size_t count){
    // Invalidate actual destinations, including independently attached alpha
    // planes. Batch replay enters here once for every contained command.
    if(operation=="reset"||operation=="reset_pages"||operation=="checkpoint_rollback"){
        gpu_clear_sources();gpu_upload_origins.clear();gpu_glyph_atlas.reset();
        if(operation=="reset"){
            if(checkpoint_active)staged_deferred_saved_pages.emplace();
            else deferred_saved_pages.clear();
        }else if(operation=="checkpoint_rollback"){
            staged_deferred_saved_pages.reset();
        }
        return;
    }
    if(operation=="alpha"){
        std::istringstream input(request);std::string ignored;int owner=0,mask=0;
        if(input>>ignored>>owner>>mask){gpu_invalidate(owner);gpu_invalidate(mask);gpu_upload_origins.erase(mask);}
        return;
    }
    if(operation=="antidata"){
        std::istringstream input(request);std::string ignored;int owner=0;
        if(input>>ignored>>owner)gpu_invalidate(owner);
        return;
    }
    if(operation=="release"){
        std::istringstream input(request);std::string ignored;int page=0;
        if(input>>ignored>>page){gpu_invalidate(page);gpu_upload_origins.erase(page);}
        return;
    }
    if(operation=="get"||operation=="pixel"||operation=="stats"||operation=="perf"||
       operation=="session"||operation=="checkpoint_export"||operation=="checkpoint_begin"||operation=="checkpoint_compare"||
       operation=="checkpoint_capture"||operation=="checkpoint_export_saved"||
       operation=="checkpoint_compare_saved"||operation=="checkpoint_drop_saved"||
       operation=="checkpoint_commit"||operation=="batch"||operation=="png"||operation=="cachebmp"||
       operation=="drawmode"||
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
    int destination=0;
    if(typed){
        if(size_t(argument)<count&&typed[argument]>=std::numeric_limits<int>::min()&&
           typed[argument]<=std::numeric_limits<int>::max())destination=int(typed[argument]);
    }else{
        std::istringstream input(request);std::string ignored;input>>ignored;
        for(int n=0;n<=argument;++n)if(!(input>>destination))return;
    }
    if(destination>0){
        gpu_invalidate_write(destination);
        gpu_upload_origins.erase(destination);
        if(auto found=pages.find(destination);found!=pages.end()&&found->second.antidata)
            gpu_upload_origins.erase(found->second.antidata);
        if(operation=="load"||operation=="load8")gpu_upload_origins[destination]=UploadOrigin::asset;
    }
    if(operation=="swap"){
        std::istringstream values(request);std::string ignored;int first=0;values>>ignored>>first;
        gpu_invalidate_write(first);
        gpu_upload_origins.erase(first);
    }
}
void gpu_untrack_dependencies(int page,const DeferredPage& pending){
    for(int source:pending.sources){
        const auto readers=gpu_readers.find(source);if(readers==gpu_readers.end())continue;
        readers->second.erase(page);if(readers->second.empty())gpu_readers.erase(readers);
    }
}
void gpu_replace_pending(int page,DeferredPage&& pending){
    if(const auto found=gpu_pages.find(page);found!=gpu_pages.end()){
        gpu_untrack_dependencies(page,found->second);gpu_pages.erase(found);
    }
    const auto inserted=gpu_pages.emplace(page,std::move(pending));
    for(int source:inserted.first->second.sources)gpu_readers[source].insert(page);
}
void gpu_make_immutable(int page,DeferredPage& pending){
    gpu_untrack_dependencies(page,pending);pending.sources.clear();pending.replay.clear();pending.immutable_copy=true;
}
void gpu_materialize(int page){
    auto found=gpu_pages.find(page);if(found==gpu_pages.end())return;
    ++gpu_materializations;if(gpu_cpu_barrier_active)++gpu_active_replay_pages;
    gpu_untrack_dependencies(page,found->second);
    auto pending=std::move(found->second);
    gpu_pages.erase(found);
    if(pending.immutable_copy){
        ComposeTimer timer;
        auto& target=get(page);
        target.rgba=majiro::render::materialize(pending.list,false);
        touch_page(target);
        ++graphics_revision;
    }else{
        for(int source:pending.sources)gpu_materialize(source);
        for(const auto& request:pending.replay)require(run(request).rfind("OK",0)==0,"GPU software replay failed");
        if(auto target=pages.find(page);target!=pages.end())touch_page(target->second);
    }
    gpu_mark_cpu_barrier(page);
}
void gpu_flush(){while(!gpu_pages.empty())gpu_materialize(gpu_pages.begin()->first);}
Page copy_page_meta(const Page& page){
    Page meta;
    meta.w=page.w;meta.h=page.h;meta.depth=page.depth;meta.drawmode=page.drawmode;
    meta.antidata=page.antidata;meta.owns_alpha=page.owns_alpha;
    meta.release_requested=page.release_requested;meta.alpha=page.alpha;
    meta.palette=page.palette;meta.version=page.version;
    return meta;
}
bool same_page_meta(const Page& a,const Page& b){
    return a.w==b.w&&a.h==b.h&&a.depth==b.depth&&a.drawmode==b.drawmode&&
        a.antidata==b.antidata&&a.owns_alpha==b.owns_alpha&&
        a.release_requested==b.release_requested&&a.alpha==b.alpha&&
        a.palette==b.palette;
}
DeferredSavedMap& active_deferred_saved_mut(){
    return staged_deferred_saved_pages?*staged_deferred_saved_pages:deferred_saved_pages;
}
const DeferredSavedMap& active_deferred_saved(){
    return staged_deferred_saved_pages?*staged_deferred_saved_pages:deferred_saved_pages;
}
SavedPages& active_saved_pages_mut(){
    return staged_saved_pages?*staged_saved_pages:saved_pages;
}
void materialize_saved_page(int id){
    auto& def=active_deferred_saved_mut();
    const auto found=def.find(id);
    if(found==def.end())return;
    auto page=std::make_shared<Page>(found->second->meta);
    page->rgba=majiro::render::materialize(found->second->list,false);
    page->immutable_snapshot.reset();
    active_saved_pages_mut().insert_or_assign(id,std::move(page));
    def.erase(found);
}
void gpu_materialize_all_deferred_saved(){
    const auto flush_map=[](DeferredSavedMap& def,SavedPages& target){
        for(auto& [id,entry]:def){
            auto page=std::make_shared<Page>(entry->meta);
            page->rgba=majiro::render::materialize(entry->list,false);
            page->immutable_snapshot.reset();
            target.insert_or_assign(id,std::move(page));
        }
        def.clear();
    };
    flush_map(deferred_saved_pages,saved_pages);
    if(staged_deferred_saved_pages&&staged_saved_pages)
        flush_map(*staged_deferred_saved_pages,*staged_saved_pages);
}
void gpu_capture_saved_pages(){
    const auto& prev_saved=active_saved_pages();
    const auto& prev_deferred=active_deferred_saved();
    std::vector<int> ids;
    ids.reserve(pages.size());
    for(const auto& [id,_]:pages)ids.push_back(id);
    SavedPages captured_saved;
    DeferredSavedMap captured_deferred;
    std::set<uint64_t> seen_textures;
    size_t total_retained=0;
    for(int id:ids){
        const auto& page=pages.at(id);
        const auto pending=gpu_pages.find(id);
        if(pending!=gpu_pages.end()){
            const auto& list=pending->second.list;
            // Only retain operations whose DisplayList reproduces every raw
            // channel. Other draw modes must replay their original CPU commands.
            const bool within_draws=list.draws.size()<=32&&std::all_of(list.draws.begin(),list.draws.end(),[](const auto& draw){
                using Draw=majiro::render::Draw;
                return draw.kind==Draw::copy||draw.kind==Draw::extcopy||draw.kind==Draw::modulated||
                       draw.kind==Draw::glyph_batch;
            });
            size_t page_bytes=0,added_bytes=0;
            std::set<uint64_t> page_seen;
            if(within_draws){
                for(const auto& draw:list.draws){
                    for(const auto* texture:{&draw.texture,&draw.mask}){
                        if(!texture->rgba)continue;
                        if(page_seen.insert(texture->identity).second){
                            page_bytes+=texture->rgba->size();
                            if(!seen_textures.count(texture->identity))added_bytes+=texture->rgba->size();
                        }
                    }
                }
            }
            const size_t page_cap=std::min<size_t>(
                8u*1024*1024,std::max<size_t>(page.rgba.size()*2,64u*1024));
            if(within_draws&&page_bytes<=page_cap&&total_retained+added_bytes<=16u*1024*1024){
                for(uint64_t tex_id:page_seen)seen_textures.insert(tex_id);
                total_retained+=added_bytes;
                const auto old_def=prev_deferred.find(id);
                if(old_def!=prev_deferred.end()&&page.version!=0&&
                   old_def->second->meta.version==page.version){
                    captured_deferred.emplace(id,old_def->second);
                }else{
                    auto entry=std::make_shared<DeferredSavedPage>();
                    entry->meta=copy_page_meta(page);
                    entry->list=list;
                    captured_deferred.emplace(id,std::move(entry));
                }
                continue;
            }
            gpu_materialize(id);
        }
        const auto& live=pages.at(id);
        const auto old_saved=prev_saved.find(id);
        if(old_saved!=prev_saved.end()&&live.version!=0&&old_saved->second->version==live.version)
            captured_saved.emplace(id,old_saved->second);
        else
            captured_saved.emplace(id,snapshot_page(live));
    }
    if(checkpoint_active){
        staged_saved_pages.emplace(std::move(captured_saved));
        staged_deferred_saved_pages.emplace(std::move(captured_deferred));
    }else{
        saved_pages.swap(captured_saved);
        deferred_saved_pages.swap(captured_deferred);
    }
}
std::string gpu_export_saved_chunk(int id,size_t offset){
    require(id>=0&&(id!=0||offset==0),"invalid checkpoint page cursor");
    auto& saved=active_saved_pages_mut();
    auto& def=active_deferred_saved_mut();
    int target_id=id;
    if(target_id==0){
        if(saved.empty()&&def.empty())return "OK 0 0\n";
        if(saved.empty())target_id=def.begin()->first;
        else if(def.empty())target_id=saved.begin()->first;
        else target_id=std::min(saved.begin()->first,def.begin()->first);
    }
    if(def.count(target_id))materialize_saved_page(target_id);
    const auto entry=saved.find(target_id);
    require(entry!=saved.end(),"unknown checkpoint page cursor");
    std::string body;
    offset=majiro::checkpoint::export_block(*entry,offset,[&](const std::string& command){
        require(command.size()<55000,"checkpoint pixel command too large");
        body+=std::to_string(command.size())+"\n"+command;
    });
    int next_id=target_id;
    if(offset==entry->second->rgba.size()/4){
        offset=0;
        const auto next_saved=std::next(entry);
        const auto next_def=def.upper_bound(target_id);
        if(next_saved==saved.end()&&next_def==def.end())next_id=0;
        else if(next_saved==saved.end())next_id=next_def->first;
        else if(next_def==def.end())next_id=next_saved->first;
        else next_id=std::min(next_saved->first,next_def->first);
    }
    require(body.size()<55000,"checkpoint pixel chunk too large");
    return "OK "+std::to_string(next_id)+" "+std::to_string(offset)+"\n"+body;
}
bool gpu_compare_saved(){
    auto& saved=active_saved_pages_mut();
    auto& def=active_deferred_saved_mut();
    if(pages.size()!=saved.size()+def.size())return false;
    for(const auto& [id,live]:pages){
        if(const auto s=saved.find(id);s!=saved.end()){
            if(!same_page_meta(live,*s->second))return false;
        }else if(const auto d=def.find(id);d!=def.end()){
            if(!same_page_meta(live,d->second->meta))return false;
        }else return false;
    }
    for(const auto& [id,live]:pages){
        const auto pending=gpu_pages.find(id);
        if(const auto d=def.find(id);d!=def.end()){
            if(pending!=gpu_pages.end()&&live.version!=0&&d->second->meta.version==live.version)continue;
            if(pending!=gpu_pages.end()&&majiro::render::same_display_inputs(d->second->list,pending->second.list))continue;
            materialize_saved_page(id);
            const auto& expected=*saved.at(id);
            if(pending!=gpu_pages.end()){
                if(majiro::render::materialize(pending->second.list,false)!=expected.rgba)return false;
            }else if(live.rgba!=expected.rgba)return false;
            continue;
        }
        const auto& expected=*saved.at(id);
        if(pending==gpu_pages.end()){
            if(live.version!=0&&live.version==expected.version)continue;
            if(live.rgba!=expected.rgba)return false;
        }else if(majiro::render::materialize(pending->second.list,false)!=expected.rgba)return false;
    }
    return true;
}
bool gpu_has_glyph_batch(const majiro::render::DisplayList& list){
    return std::any_of(list.draws.begin(),list.draws.end(),[](const auto& draw){
        return draw.kind==majiro::render::Draw::glyph_batch;
    });
}
bool gpu_can_copy_list(const majiro::render::DisplayList& list,int destination,bool appending_glyph=false){
    using Draw=majiro::render::Draw;
    if(list.draws.size()>32)return false;
    const bool has_glyphs=appending_glyph||gpu_has_glyph_batch(list);
    // Each draw must reconstruct every raw channel on a later CPU read.
    for(const auto& draw:list.draws)
        if(draw.kind!=Draw::copy&&draw.kind!=Draw::modulated&&draw.kind!=Draw::extcopy&&
           draw.kind!=Draw::glyph_batch&&
           !(has_glyphs&&draw.kind==Draw::composite&&draw.mode==0&&draw.anti==0&&draw.effective_alpha))return false;

    // Page copies can retain sources after their original handles are gone.
    // Count each immutable snapshot once, including the shared glyph atlas.
    size_t bytes=0;
    std::set<uint64_t> seen;
    const auto add=[&](const majiro::render::DisplayList& candidate){
        for(const auto& draw:candidate.draws){
            for(const auto* texture:{&draw.texture,&draw.mask})
                if(texture->rgba&&seen.insert(texture->identity).second)bytes+=texture->rgba->size();
        }
        return bytes<=64u*1024*1024;
    };
    if(!add(list))return false;
    for(const auto& [page,pending]:gpu_pages)
        if(page!=destination&&pending.immutable_copy&&!add(pending.list))return false;
    return true;
}
void gpu_prepare_write(int source){
    ++gpu_dependency_queries;
    const auto found=gpu_readers.find(source);if(found==gpu_readers.end())return;
    std::vector<int> dependents;
    for(auto reader=found->second.begin();reader!=found->second.end();){
        const auto pending=gpu_pages.find(*reader);
        if(pending!=gpu_pages.end()&&pending->second.sources.count(source)){
            dependents.push_back(*reader);++reader;
        }else reader=found->second.erase(reader);
    }
    if(found->second.empty())gpu_readers.erase(found);
    gpu_dependency_candidates+=dependents.size();
    for(int destination:dependents)gpu_materialize(destination);
}
void gpu_prepare_raster_write(int destination){
    if(gpu_pages.empty())return;
    // Replay pending readers before the rasterizer changes either pixel plane.
    const int mask=get(destination).antidata;
    gpu_prepare_write(destination);
    if(mask)gpu_prepare_write(mask);
    gpu_materialize(destination);
}
majiro::render::Texture gpu_texture(int page,int slot=-1,int scale=0){
    gpu_materialize(page);
    const TextureKey key{page,slot,scale};
    if(auto found=gpu_sources.find(key);found!=gpu_sources.end()){
        gpu_source_lru.splice(gpu_source_lru.begin(),gpu_source_lru,found->second.lru);
        return found->second.texture;
    }
    const auto& source=get(page);
    std::shared_ptr<const std::vector<uint8_t>> bytes;
    int width=source.w,height=source.h;
    if(slot>=0){
        // Glyph draws only read a single cell from each atlas. Keep immutable
        // snapshots of those cells across frames, including the alpha atlas.
        const int size=16*scale,sx=(slot%64)*size,sy=(slot/64)*size;
        require(sx+size<=source.w&&sy+size<=source.h,"glyph atlas bounds");
        width=height=size;
        const size_t row_bytes=size_t(size)*4;
        auto cell=std::make_shared<std::vector<uint8_t>>(row_bytes*size);
        for(int y=0;y<size;++y){
            const auto source_offset=(size_t(sy+y)*source.w+sx)*4;
            std::memcpy(cell->data()+size_t(y)*row_bytes,source.rgba.data()+source_offset,row_bytes);
        }
        bytes=std::move(cell);
    }else{
        bytes=source.immutable_snapshot.lock();
        if(!bytes){
            bytes=std::make_shared<const std::vector<uint8_t>>(source.rgba);
            source.immutable_snapshot=bytes;
        }
    }
    majiro::render::Texture texture{++gpu_identity,width,height,bytes};
    if(auto origin=gpu_upload_origins.find(page);origin!=gpu_upload_origins.end())texture.upload_origin=origin->second;
    if(slot<0&&texture.upload_origin!=UploadOrigin::asset)texture.source_page=page;
    constexpr size_t limit=96u*1024*1024;
    if(bytes->size()<=limit){
        while(!gpu_source_lru.empty()&&gpu_source_bytes+bytes->size()>limit){
            const auto victim=gpu_sources.find(gpu_source_lru.back());
            if(victim!=gpu_sources.end())gpu_erase_source(victim);
            else gpu_source_lru.pop_back();
        }
        gpu_source_lru.push_front(key);
        gpu_source_bytes+=bytes->size();
        gpu_sources.emplace(key,SourceEntry{texture,gpu_source_lru.begin()});
    }
    return texture;
}
// A render base and the initial destination of a deferred write both
// start from raw page bytes. Only subsequent source draws need a mask.
majiro::render::Draw gpu_base_draw(int page){
    majiro::render::Draw draw;
    draw.texture=gpu_texture(page);
    draw.mode=get(page).drawmode;
    draw.kind=majiro::render::Draw::copy;
    return draw;
}
majiro::render::Draw gpu_source(int page,int slot=-1,int scale=0){
    majiro::render::Draw draw;draw.texture=gpu_texture(page,slot,scale);
    const auto& source=get(page);draw.source_alpha=source.alpha;draw.mode=source.drawmode;
    if(source.antidata)draw.mask=gpu_texture(source.antidata,slot,scale);
    return draw;
}
void gpu_dependencies(int destination,DeferredPage& pending,int source){
    const auto depend=[&](int page){
        if(pending.sources.insert(page).second)gpu_readers[page].insert(destination);
    };
    depend(source);if(get(source).antidata)depend(get(source).antidata);
}
void gpu_rectangle(DeferredPage& pending,majiro::render::Draw draw,int sx,int sy,int w,int h,int x,int y){
    majiro::render::unit_rectangle(draw,pending.list.width,pending.list.height,sx,sy,w,h,x,y);
    if(draw.right>draw.left&&draw.bottom>draw.top)pending.list.draws.push_back(std::move(draw));
}
DeferredPage& gpu_pending(int page,bool append_exact=false){
    // Incremental software replay must begin with the copied raw page.
    if(auto found=gpu_pages.find(page);found!=gpu_pages.end()&&found->second.immutable_copy&&
       (!append_exact||!gpu_has_glyph_batch(found->second.list)))
        gpu_materialize(page);
    if(!gpu_pages.count(page)){
        const auto& source=get(page);DeferredPage pending;
        pending.list={source.w,source.h,0,++gpu_revision,{}};
        gpu_rectangle(pending,gpu_base_draw(page),0,0,source.w,source.h,0,0);
        gpu_pages.emplace(page,std::move(pending));
    }
    return gpu_pages.at(page);
}
majiro::render::Draw gpu_solid(int left,int top,int right,int bottom,uint32_t color){
    majiro::render::Draw draw;draw.kind=majiro::render::Draw::copy;
    auto bytes=std::make_shared<std::vector<uint8_t>>(std::initializer_list<uint8_t>{
        uint8_t(color),uint8_t(color>>8),uint8_t(color>>16),255});
    draw.texture={++gpu_identity,1,1,bytes};draw.left=left;draw.top=top;draw.right=right;draw.bottom=bottom;
    return draw;
}
bool gpu_forward_deferred_clip(const std::string& request,int source,int destination,int sx,int sy,int w,int h,int x,int y){
    if(!gpu_deferred_forward_enabled)return false;
    const auto from=gpu_pages.find(source);
    if(from==gpu_pages.end()||!gpu_can_copy_list(from->second.list,destination))return false;
    const auto& list=from->second.list;
    const bool has_glyphs=gpu_has_glyph_batch(list);
    const auto& target=get(destination);
    const auto dx=int64_t(x)-sx,dy=int64_t(y)-sy;
    const int64_t left=std::max({int64_t(sx),int64_t(0),-dx});
    const int64_t top=std::max({int64_t(sy),int64_t(0),-dy});
    const int64_t right=std::min({int64_t(sx)+w,int64_t(list.width),target.w-dx});
    const int64_t bottom=std::min({int64_t(sy)+h,int64_t(list.height),target.h-dy});
    if(left>=right||top>=bottom)return true;
    if(const auto existing=gpu_pages.find(destination);existing!=gpu_pages.end()&&
       (!gpu_can_copy_list(existing->second.list,destination,has_glyphs)||
        existing->second.list.draws.size()+list.draws.size()+1>32))return false;
    const int left_destination=int(left+dx),top_destination=int(top+dy);
    const int right_destination=int(right+dx),bottom_destination=int(bottom+dy);
    std::vector<majiro::render::Draw> clipped;
    clipped.push_back(gpu_solid(left_destination,top_destination,
        right_destination,bottom_destination,list.clear));
    for(const auto& item:list.draws){
        const auto begin_x=std::max<int64_t>(left,item.left),end_x=std::min<int64_t>(right,item.right);
        const auto begin_y=std::max<int64_t>(top,item.top),end_y=std::min<int64_t>(bottom,item.bottom);
        if(begin_x>=end_x||begin_y>=end_y)continue;
        auto draw=item;
        draw.left=int(begin_x+dx);draw.right=int(end_x+dx);
        draw.top=int(begin_y+dy);draw.bottom=int(end_y+dy);
        const auto move_axis=[](std::vector<int32_t>& samples,int size,int begin,int end,int64_t delta,int& offset){
            if(samples.empty()){offset=int(int64_t(offset)-delta);return;}
            std::vector<int32_t> map(size_t(size),-1);
            for(int p=begin;p<end;++p)map[size_t(p)]=samples[size_t(p-delta)];
            samples=std::move(map);
        };
        move_axis(draw.samples_x,target.w,draw.left,draw.right,dx,draw.offset_x);
        move_axis(draw.samples_y,target.h,draw.top,draw.bottom,dy,draw.offset_y);
        clipped.push_back(std::move(draw));
    }
    auto& pending=gpu_pending(destination);
    for(auto& draw:clipped)pending.list.draws.push_back(std::move(draw));
    pending.replay.push_back(request);gpu_dependencies(destination,pending,source);
    pending.list.revision=++gpu_revision;gpu_invalidate(destination);touch_page(get(destination));
    ++gpu_deferred_source_forwards;return true;
}
bool gpu_glyph9_batch(int destination,int white,int black,const GlyphPlacement* positions,
    size_t count,uint32_t color,int alpha,int scale){
    using namespace majiro::render;
    if(!gpu_enabled||!host.display_list||destination==white||destination==black||
       alpha<0||alpha>255||scale<1||scale>4)return false;
    const auto& target=get(destination);
    const auto& light=get(white);
    const auto& dark=get(black);
    if(target.depth!=32||target.antidata||light.depth!=32||dark.depth!=32||
       light.antidata==destination||dark.antidata==destination||light.w!=dark.w||light.h!=dark.h||
       (light.h&1)||light.w>4096||light.h>4096)return false;
    const int edge=16*scale;
    Draw draw;
    draw.kind=Draw::glyph_batch;
    draw.color=(color&0xffffffu)|(uint32_t(alpha)<<24);
    draw.left=target.w;draw.top=target.h;
    auto batch=std::make_shared<GlyphBatch>();
    batch->scale=scale;
    batch->positions.reserve(count);
    for(size_t n=0;n<count;++n){
        const auto& glyph=positions[n];
        if(glyph.slot<0||glyph.slot>=8192||((glyph.slot%64)+1)*edge>light.w||
           ((glyph.slot/64)+1)*edge>light.h)return false;
        const int64_t left=int64_t(glyph.x)-scale,top=int64_t(glyph.y)-scale;
        const int64_t right=int64_t(glyph.x)+17*scale,bottom=int64_t(glyph.y)+17*scale;
        if(right<=0||bottom<=0||left>=target.w||top>=target.h)continue;
        batch->positions.push_back({glyph.slot,glyph.x,glyph.y});
        draw.left=std::min(draw.left,int(std::max<int64_t>(0,left)));
        draw.top=std::min(draw.top,int(std::max<int64_t>(0,top)));
        draw.right=std::max(draw.right,int(std::min<int64_t>(target.w,right)));
        draw.bottom=std::max(draw.bottom,int(std::min<int64_t>(target.h,bottom)));
    }
    if(batch->positions.empty()||alpha==0)return true;
    if(const auto current=gpu_pages.find(destination);current!=gpu_pages.end()&&
       (!gpu_can_copy_list(current->second.list,destination,true)||current->second.list.draws.size()>=32))return false;
    if(!gpu_glyph_atlas||gpu_glyph_atlas->white!=white||gpu_glyph_atlas->black!=black||
       gpu_glyph_atlas->white_mask!=light.antidata||gpu_glyph_atlas->black_mask!=dark.antidata){
        gpu_materialize(white);gpu_materialize(black);
        if(light.antidata)gpu_materialize(light.antidata);
        if(dark.antidata)gpu_materialize(dark.antidata);
        const Page* white_mask=light.antidata?&get(light.antidata):nullptr;
        const Page* black_mask=dark.antidata?&get(dark.antidata):nullptr;
        const auto color_start=size_t(light.w)*light.h*2;
        const auto packed_height=light.h/2+glyph_outline_rows(light.w);
        auto bytes=std::make_shared<std::vector<uint8_t>>(size_t(light.w)*packed_height*4);
        std::array<bool,256> outline_seen{};
        const auto reject_atlas=[&]{
            gpu_glyph_atlas=PackedGlyphAtlas{white,black,light.antidata,dark.antidata,{}};
            return false;
        };
        for(int row=0;row<light.h;++row)for(int column=0;column<light.w;++column){
            const auto at=(size_t(row)*light.w+column)*4;
            const auto to=(size_t(row/2)*light.w+column)*4+2*(row%2);
            const auto a=dark.rgba[at+3];
            // The packed atlas uses a single value for the outline's blend
            // coverage and raw fourth channel. Modified masks use CPU replay.
            if(black_mask&&a!=255-black_mask->rgba[at])return reject_atlas();
            if(a){
                // BitmapFactory can alter decoded RGB through premultiplication.
                // A fixed outline still has one exact decoded RGB per alpha.
                auto* ink=bytes->data()+color_start+size_t(a)*4;
                const auto* exact=dark.rgba.data()+at;
                if(outline_seen[a]){
                    if(!std::equal(exact,exact+3,ink))return reject_atlas();
                }else{
                    std::copy_n(exact,3,ink);
                    outline_seen[a]=true;
                }
            }
            (*bytes)[to]=white_mask?255-white_mask->rgba[at]:light.rgba[at+3];
            (*bytes)[to+1]=a;
        }
        gpu_glyph_atlas=PackedGlyphAtlas{white,black,light.antidata,dark.antidata,
            {++gpu_identity,light.w,packed_height,std::move(bytes),UploadOrigin::asset}};
    }
    if(!gpu_glyph_atlas->texture.rgba)return false;
    draw.texture=gpu_glyph_atlas->texture;
    draw.glyphs=batch;
    gpu_prepare_write(destination);
    auto current=gpu_pages.find(destination);
    auto& pending=current==gpu_pages.end()?gpu_pending(destination):current->second;
    if(!pending.list.draws.empty()){
        auto& previous=pending.list.draws.back();
        if(previous.kind==Draw::glyph_batch&&previous.texture.identity==draw.texture.identity&&
           previous.color==draw.color&&previous.glyphs->scale==batch->scale&&
           previous.offset_x==0&&previous.offset_y==0&&
           previous.glyphs->positions.size()+batch->positions.size()<=1024){
            auto combined=std::make_shared<GlyphBatch>(*previous.glyphs);
            combined->positions.insert(combined->positions.end(),batch->positions.begin(),batch->positions.end());
            previous.glyphs=std::move(combined);
            previous.left=std::min(previous.left,draw.left);previous.top=std::min(previous.top,draw.top);
            previous.right=std::max(previous.right,draw.right);previous.bottom=std::max(previous.bottom,draw.bottom);
        }else pending.list.draws.push_back(std::move(draw));
    }else pending.list.draws.push_back(std::move(draw));
    gpu_make_immutable(destination,pending);
    pending.list.revision=++gpu_revision;gpu_invalidate(destination);touch_page(get(destination));
    return true;
}
void gpu_home(majiro::render::DisplayList& list,int hx,int hy,int kind){
    if(hx==0&&hy==0)return;
    const int64_t dx=kind==1?-int64_t(hx):int64_t(hx),dy=kind==1?-int64_t(hy):int64_t(hy);
    auto clip=[](int64_t value,int limit){return int(std::clamp<int64_t>(value,0,limit));};
    auto backdrop=gpu_solid(clip(dx,list.width),clip(dy,list.height),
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
bool gpu_cpu_page(const std::vector<std::string>& tokens,size_t operand,std::vector<int>& result){
    if(operand+1>=tokens.size())return false;
    const auto& token=tokens[operand+1];char* end=nullptr;
    const long value=std::strtol(token.c_str(),&end,10);
    if(end==token.c_str()||*end||value<=0||value>std::numeric_limits<int>::max())return false;
    result.push_back(int(value));return true;
}
bool gpu_cpu_pages(const std::string& request,std::vector<int>& reads,std::vector<int>& writes){
    std::istringstream input(request);std::vector<std::string> tokens;std::string token;
    while(input>>token)tokens.push_back(token);if(tokens.empty())return false;
    const auto& op=tokens.front();
    const auto read=[&](std::initializer_list<size_t> at){for(size_t n:at)if(!gpu_cpu_page(tokens,n,reads))return false;return true;};
    const auto write=[&](std::initializer_list<size_t> at){for(size_t n:at)if(!gpu_cpu_page(tokens,n,writes))return false;return true;};
    if(op=="batch"||op=="reset"||op=="reset_pages"||op=="checkpoint_begin"||
       op=="checkpoint_compare"||op=="checkpoint_capture"||op=="checkpoint_compare_saved"||
       op=="checkpoint_rollback"||op=="checkpoint_commit")return false;
    if(op=="checkpoint_export"){
        if(tokens.size()==1)return false;return read({0});
    }
    if(op=="stats"||op=="perf"||op=="session"||op=="fontfile"||
       op=="checkpoint_export_saved"||op=="checkpoint_drop_saved"||
       op=="font_dialog"||op=="sha256"||op.rfind("save_",0)==0)return true;
    if(op=="drawmode")return write({0});
    if(op=="get"||op=="pixel"||op=="cachebmp"||op=="png")return read({0});
    if(op=="create"||op=="load"||op=="load8"||op=="frame"||op=="release"||
       op=="page_state"||op=="page_meta"||op=="page_pixels"||op=="fill"||op=="extfill"||
       op=="mulfill"||op=="set"||op=="reverse"||op=="overlayfill"||op=="sepia"||
       op=="filltri"||op=="glyphs"||op=="text")return write({0});
    if(op=="alpha"||op=="antidata")return read({1})&&write({0,1});
    if(op=="swap")return read({0,5})&&write({0,5});
    if(op=="copy"||op=="extcopy"||op=="mosaic"||op=="revmulcopy"||op=="mulcopy"||
       op=="modify"||op=="thumbrect")return read({0})&&write({5});
    if(op=="tablecopy"||op=="fadetablecopy")return read({0,8})&&write({5});
    if(op=="thumbnail"||op=="alphatable")return read({0})&&write({1});
    if(op=="projquad")return read({0})&&write({1});
    if(op=="textrun")return read({0,1})&&write({2});
    if(op=="blitmod")return read({1})&&write({0});
    if(op=="glyph9")return read({1,2})&&write({0});
    if(op=="smoothframe")return read({0})&&write({7});
    if(op=="fuchidori")return read({0,2})&&write({1});
    if(op=="paste")return read({1})&&write({0});
    if(op=="render"||op=="present"||op=="presentview"||op=="presentzoom"||
       op=="renderfast"||op=="renderref"){
        if(!read({0}))return false;
        const auto newline=request.find('\n');if(newline==std::string::npos)return true;
        std::istringstream rows(request.substr(newline+1));std::string row;
        while(std::getline(rows,row)){
            if(row.empty())continue;std::istringstream values(row);int page=0;
            if(!(values>>page)||page<=0)return false;reads.push_back(page);
        }
        return true;
    }
    return false;
}
void gpu_prepare_cpu_pages(std::vector<int> reads,std::vector<int> writes){
    const auto expand=[&](std::vector<int>& selected){
        std::set<int> unique(selected.begin(),selected.end());
        for(int page:selected)if(const auto found=pages.find(page);found!=pages.end()&&found->second.antidata)
            unique.insert(found->second.antidata);
        selected.assign(unique.begin(),unique.end());
    };
    expand(reads);expand(writes);
    for(int page:writes)gpu_prepare_write(page);
    for(int page:reads)gpu_materialize(page);
    for(int page:writes)gpu_materialize(page);
}
template<class ResolvePages> void gpu_prepare_cpu_command(ResolvePages resolve){
    GpuCpuBarrier barrier;
    if(gpu_pages.empty())gpu_readers.clear();
    if(gpu_precise_barrier_enabled){
        std::vector<int> reads,writes;
        if(resolve(reads,writes)){
            gpu_prepare_cpu_pages(std::move(reads),std::move(writes));return;
        }
    }
    ++gpu_dependency_full_scans;gpu_flush();
}
std::optional<std::string> gpu_command(const std::string& request){
    if(!gpu_enabled||!host.display_list)return {};
    std::istringstream input(request);std::string operation;input>>operation;
    if(operation=="checkpoint_capture"){gpu_capture_saved_pages();return "OK";}
    if(operation=="checkpoint_drop_saved"){
        drop_saved_pages();
        if(checkpoint_active)staged_deferred_saved_pages.emplace();
        else deferred_saved_pages.clear();
        return "OK";
    }
    if(operation=="checkpoint_compare_saved")return gpu_compare_saved()?"OK 1":"OK 0";
    if(operation=="checkpoint_export_saved"){
        int id=0;size_t offset=0;
        require(bool(input>>id>>offset),"checkpoint cursor arguments");
        input>>std::ws;require(input.eof(),"checkpoint cursor trailing arguments");
        return gpu_export_saved_chunk(id,offset);
    }
    if(operation=="checkpoint_rollback"){
        require(checkpoint_active,"graphics checkpoint transaction missing");
        std::map<int,uint64_t> pre_versions;
        for(const auto& [id,page]:pages)pre_versions.emplace(id,page.version);
        const auto unchanged=[&](int id){
            if(id==0)return true;
            if(gpu_pages.count(id))return false;
            const auto pre=pre_versions.find(id);
            const auto snap=checkpoint_pages.find(id);
            return pre!=pre_versions.end()&&snap!=checkpoint_pages.end()&&
                snap->second->version!=0&&pre->second==snap->second->version;
        };
        if(gpu_glyph_atlas&&(!unchanged(gpu_glyph_atlas->white)||!unchanged(gpu_glyph_atlas->black)||
           !unchanged(gpu_glyph_atlas->white_mask)||!unchanged(gpu_glyph_atlas->black_mask)))
            gpu_glyph_atlas.reset();
        for(const auto& [id,_]:pre_versions)if(!unchanged(id)){gpu_invalidate(id);gpu_upload_origins.erase(id);}
        for(const auto& [id,_]:checkpoint_pages)if(!unchanged(id)){gpu_invalidate(id);gpu_upload_origins.erase(id);}
        std::map<int,Page> restored;
        for(const auto& [id,snap]:checkpoint_pages){
            auto live=pages.find(id);
            if(live!=pages.end()&&unchanged(id))restored.emplace(id,std::move(live->second));
            else restored.emplace(id,*snap);
        }
        gpu_pages.clear();gpu_readers.clear();
        pages.swap(restored);
        checkpoint_pages.clear();mask_refs.clear();
        staged_saved_pages.reset();staged_deferred_saved_pages.reset();
        checkpoint_active=false;
        return "OK";
    }
    if(operation=="checkpoint_commit"){
        require(checkpoint_active,"graphics checkpoint transaction missing");
        for(const auto& entry:pages)if(entry.second.antidata){
            const auto& p=entry.second;const auto& mask=get(p.antidata);
            require(entry.first!=p.antidata&&mask.depth==8&&p.w==mask.w&&p.h==mask.h,
                    "invalid checkpoint alpha association");
        }
        if(staged_saved_pages){
            saved_pages.swap(*staged_saved_pages);
            if(staged_deferred_saved_pages)deferred_saved_pages.swap(*staged_deferred_saved_pages);
            else deferred_saved_pages.clear();
        }
        staged_saved_pages.reset();staged_deferred_saved_pages.reset();
        checkpoint_pages.clear();checkpoint_active=false;
        return "OK";
    }
    if(operation=="reset"||operation=="reset_pages"){
        gpu_pages.clear();gpu_readers.clear();gpu_clear_sources();
        gpu_upload_origins.clear();gpu_glyph_atlas.reset();
        pages.clear();mask_refs.clear();reset_presentation();
        if(operation=="reset"){
            screen_view.reset();drop_saved_pages();
            if(checkpoint_active)staged_deferred_saved_pages.emplace();
            else deferred_saved_pages.clear();
        }
        compose_ns=0;
        return "OK";
    }
    if(operation=="modify"){
        int source,sx,sy,sw,sh,dest,dx,dy,dw,dh;double angle,xs,ys;
        if(input>>source>>sx>>sy>>sw>>sh>>dest>>dx>>dy>>dw>>dh>>angle>>xs>>ys){
            const bool valid=std::isfinite(angle)&&std::isfinite(xs)&&std::isfinite(ys)&&
                std::abs(xs)<=3.4028234663852886e38&&std::abs(ys)<=3.4028234663852886e38&&
                dw>=0&&dh>=0&&dw<=32768&&dh<=32768;
            const auto found=pages.find(source);
            const bool inplace_identity=valid&&source==dest&&sx==dx&&sy==dy&&sw==dw&&sh==dh&&
                xs==1&&ys==1&&std::fmod(angle,360.0)==0&&found!=pages.end()&&
                found->second.depth==32&&!found->second.antidata;
            if(inplace_identity)return "OK";
            if(gpu_scaled_modify_enabled&&valid&&angle==0&&source!=dest&&found!=pages.end()){
                const auto& s=found->second;const auto& d=get(dest);
                if(s.depth==32&&d.depth==32&&!d.antidata&&s.antidata!=dest){
                    if(xs==0||ys==0||sw<=0||sh<=0)return "OK";
                    const double x=dx+dw/2.0,y=dy+dh/2.0;
                    const double origin_x=sw/2.0,origin_y=sh/2.0;
                    double min_x=1e30,max_x=-1e30,min_y=1e30,max_y=-1e30;
                    for(int yy:{0,sh})for(int xx:{0,sw}){
                        const double u=(xx-origin_x)*xs,v=(yy-origin_y)*ys;
                        const double px=x+u,py=y+v;
                        min_x=std::min(min_x,px);max_x=std::max(max_x,px);
                        min_y=std::min(min_y,py);max_y=std::max(max_y,py);
                    }
                    if(max_x<=0||max_y<=0||min_x>=d.w||min_y>=d.h)return "OK";
                    int left=int(std::max(0.0,std::floor(min_x))),right=int(std::min(double(d.w),std::ceil(max_x)));
                    int top=int(std::max(0.0,std::floor(min_y))),bottom=int(std::min(double(d.h),std::ceil(max_y)));
                    left=std::max(left,dx);right=int(std::min(int64_t(right),int64_t(dx)+dw));
                    top=std::max(top,dy);bottom=int(std::min(int64_t(bottom),int64_t(dy)+dh));
                    if(left>=right||top>=bottom)return "OK";
                    majiro::render::Draw draw;draw.kind=majiro::render::Draw::copy;
                    draw.left=left;draw.top=top;draw.right=right;draw.bottom=bottom;
                    if(majiro::render::sample_axis(draw.samples_x,d.w,s.w,sx,sw,x,xs,true)&&
                       majiro::render::sample_axis(draw.samples_y,d.h,s.h,sy,sh,y,ys,true)){
                        gpu_prepare_write(dest);
                        auto source_draw=gpu_source(source);
                        source_draw.kind=majiro::render::Draw::copy;
                        source_draw.left=left;source_draw.top=top;source_draw.right=right;source_draw.bottom=bottom;
                        source_draw.samples_x=std::move(draw.samples_x);source_draw.samples_y=std::move(draw.samples_y);
                        auto& pending=gpu_pending(dest,true);pending.list.draws.push_back(std::move(source_draw));
                        if(!pending.immutable_copy){gpu_dependencies(dest,pending,source);pending.replay.push_back(request);}
                        pending.list.revision=++gpu_revision;gpu_invalidate(dest);touch_page(get(dest));++gpu_scaled_modify_draws;
                        if(pending.list.draws.size()>2048)gpu_materialize(dest);return "OK";
                    }
                }
            }
        }
    }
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
                auto draw=gpu_base_draw(base);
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
                if(operation=="presentview")screen_view.defer(list.width,list.height,
                    [list=std::move(list)]{return majiro::render::materialize(list);});
                return "OK gpu";
            }
        }
    }
    if(operation=="fill"||operation=="extfill"){
        int page,x,y,w,h,anti=0;uint32_t color;
        if((input>>page>>x>>y>>w>>h>>color)&&(operation=="fill"||bool(input>>anti))){
            if(w<=0||h<=0)return "OK";
            const auto& target=get(page);
            if(target.depth==32&&!target.antidata){
                anti=std::clamp(anti,0,255);
                if(anti==255)return "OK";
                gpu_prepare_write(page);
                if(anti==0&&x<=0&&y<=0&&int64_t(x)+w>=target.w&&int64_t(y)+h>=target.h){
                    DeferredPage pending;pending.list={target.w,target.h,color,++gpu_revision,{}};
                    pending.replay.push_back(request);gpu_replace_pending(page,std::move(pending));
                }else{
                    auto found=gpu_pages.find(page);
                    auto& pending=found!=gpu_pages.end()?found->second:gpu_pending(page);
                    auto draw=gpu_solid(std::max(0,x),std::max(0,y),
                        int(std::min(int64_t(target.w),int64_t(x)+w)),
                        int(std::min(int64_t(target.h),int64_t(y)+h)),color);
                    if(anti>0){draw.kind=majiro::render::Draw::extcopy;draw.anti=anti;}
                    if(draw.right>draw.left&&draw.bottom>draw.top)pending.list.draws.push_back(std::move(draw));
                    if(!pending.immutable_copy)pending.replay.push_back(request);
                    pending.list.revision=++gpu_revision;
                    if(pending.list.draws.size()>(pending.immutable_copy?32u:2048u))gpu_materialize(page);
                }
                gpu_invalidate(page);touch_page(get(page));return "OK";
            }
        }
    }
    if(operation=="blitmod"){
        int dest,source,x,y,w,h;uint32_t color;
        if(input>>dest>>source>>x>>y>>w>>h>>color&&dest!=source){
            const auto& s=get(source);const auto& d=get(dest);
            if(s.depth==32&&d.depth==32&&!d.antidata&&w>=0&&h>=0&&w<=s.w&&h<=s.h&&s.antidata!=dest){
                gpu_prepare_write(dest);auto draw=gpu_source(source);draw.kind=majiro::render::Draw::modulated;draw.color=color;
                auto& pending=gpu_pending(dest,true);gpu_rectangle(pending,std::move(draw),0,0,w,h,x,y);
                if(!pending.immutable_copy){pending.replay.push_back(request);gpu_dependencies(dest,pending,source);}
                pending.list.revision=++gpu_revision;gpu_invalidate(dest);touch_page(get(dest));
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
            const auto pending=gpu_pages.find(dest);
            const auto& light=get(white);
            if(pending!=gpu_pages.end()&&((light.w==2048&&light.h==4096)||
                                        gpu_has_glyph_batch(pending->second.list))){
                const GlyphPlacement placement{slot,x,y};
                if(gpu_glyph9_batch(dest,white,black,&placement,1,color,alpha,scale))return "OK";
            }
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
                gpu_dependencies(dest,pending,white);gpu_dependencies(dest,pending,black);
                pending.replay.push_back(request);pending.list.revision=++gpu_revision;gpu_invalidate(dest);touch_page(get(dest));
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
                if(copies_all_channels&&!s.antidata&&s.w==d.w&&s.h==d.h&&
                   sx==0&&sy==0&&x==0&&y==0&&w==d.w&&h==d.h){
                    const auto found=gpu_pages.find(source);
                    if(found!=gpu_pages.end()&&gpu_can_copy_list(found->second.list,dest)){
                        DeferredPage replacement;
                        replacement.list=found->second.list;
                        replacement.list.revision=++gpu_revision;
                        replacement.immutable_copy=true;
                        gpu_replace_pending(dest,std::move(replacement));
                        gpu_invalidate(dest);touch_page(get(dest));
                        return "OK";
                    }
                }
                if(copies_all_channels&&!s.antidata&&gpu_forward_deferred_clip(request,source,dest,sx,sy,w,h,x,y))
                    return "OK";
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
                    gpu_dependencies(dest,replacement,source);
                    replacement.replay.push_back(request);
                    gpu_replace_pending(dest,std::move(replacement));
                    gpu_invalidate(dest);touch_page(get(dest));
                    return "OK";
                }
                auto& pending=gpu_pending(dest,true);gpu_rectangle(pending,std::move(draw),sx,sy,w,h,x,y);
                if(!pending.immutable_copy){gpu_dependencies(dest,pending,source);pending.replay.push_back(request);}
                pending.list.revision=++gpu_revision;gpu_invalidate(dest);touch_page(get(dest));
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
                gpu_dependencies(dest,pending,source);pending.replay.push_back(request);
                pending.list.revision=++gpu_revision;gpu_invalidate(dest);touch_page(get(dest));
                if(pending.list.draws.size()>2048)gpu_materialize(dest);return "OK";
            }
        }
    }
    // Ordinary pixel batches do not read or replace the saved point.
    if(operation=="batch"&&request.find("checkpoint_")!=std::string::npos)
        gpu_materialize_all_deferred_saved();
    // CPU reads, alias-sensitive writes, indexed storage, rotation and legacy
    // retained-border views replay their original commands before proceeding.
    gpu_prepare_cpu_command([&](auto& reads,auto& writes){return gpu_cpu_pages(request,reads,writes);});
    return {};
}
}

