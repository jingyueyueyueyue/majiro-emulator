// Windows image I/O and bounded Majiro page operations.
// ABI: char* RuriPixels(const char*), void Delete(const char*).
// Pixel copies preserve all RGBA bytes, including transparent destination data.
#define NOMINMAX
#include <windows.h>
#include <bcrypt.h>
#include <commdlg.h>
#include <wincodec.h>
#include <wrl/client.h>
#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <cmath>
#include <cstdlib>
#include <cwchar>
#include <cstring>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <tuple>
#include <vector>
#include "../core/screen_view.hpp"
#include "../core/pixel_command.hpp"
#include "../core/screen_present.hpp"
#include "../core/page_checkpoint.hpp"
#include "../core/psp_projected_quad.hpp"
#include "../core/psp_runtime_data.hpp"
#include "../core/pixel_blend.hpp"
#include "../core/pixel_effects.hpp"
#include "../core/portable_pixels.hpp"
#include "../core/text_shadow.hpp"
#include "../core/standard_platform_clock.hpp"
using Microsoft::WRL::ComPtr;
using majiro::pixels::TriangleVertex;
struct Page {
    int w=0,h=0;
    int depth=32;
    int drawmode=0;
    int antidata=0;
    bool owns_alpha=false;
    bool release_requested=false;
    bool alpha=false;
    std::array<uint32_t,256> palette{};
    std::vector<uint8_t> rgba;
    uint64_t version=0;
    // A page can reuse bytes held by a live draw, but must not pin the
    // allocation once its LRU entry and all draws have been released.
    mutable std::weak_ptr<const std::vector<uint8_t>> immutable_snapshot;
};
static uint64_t next_page_version=1;
static void touch_page(Page& page) {
    page.version=next_page_version++;
    page.immutable_snapshot.reset();
}
static std::shared_ptr<const Page> snapshot_page(const Page& page) {
    auto copy=std::make_shared<Page>(page);
    copy->immutable_snapshot.reset();
    return copy;
}
static std::map<int,Page> pages;
using SavedPages = std::map<int,std::shared_ptr<const Page>>;
static SavedPages checkpoint_pages;
static SavedPages saved_pages;
static std::optional<SavedPages> staged_saved_pages;
static std::map<int,size_t> mask_refs;
static bool checkpoint_active=false;
static const SavedPages& active_saved_pages() {
    return staged_saved_pages?*staged_saved_pages:saved_pages;
}
static void drop_saved_pages() {
    if(checkpoint_active)staged_saved_pages.emplace();
    else saved_pages.clear();
}
static bool same_page(const Page& a,const Page& b) {
    return a.w==b.w&&a.h==b.h&&a.depth==b.depth&&a.drawmode==b.drawmode&&
        a.antidata==b.antidata&&a.owns_alpha==b.owns_alpha&&
        a.release_requested==b.release_requested&&a.alpha==b.alpha&&
        a.palette==b.palette&&a.rgba==b.rgba;
}
template<class Map> static bool same_pages(const Map& expected) {
    if(pages.size()!=expected.size())return false;
    auto live=pages.begin();
    for(const auto& [id,page]:expected){
        if(live->first!=id)return false;
        const auto& expected_page=majiro::checkpoint::page_value(page);
        if(live->second.version!=0&&live->second.version==expected_page.version){
            ++live;continue;
        }
        if(!same_page(live->second,expected_page))return false;
        ++live;
    }
    return true;
}
static void capture_saved_pages() {
    // Only the current save point and a pending transactional replacement can
    // retain pages. Share unchanged bytes with the previous point in O(1) via
    // globally monotonic page versions. Live pages always remain writable.
    const auto& previous=active_saved_pages();
    SavedPages captured;
    for(const auto& [id,page]:pages){
        const auto old=previous.find(id);
        if(old!=previous.end()&&page.version!=0&&old->second->version==page.version)
            captured.emplace(id,old->second);
        else
            captured.emplace(id,snapshot_page(page));
    }
    if(checkpoint_active)staged_saved_pages.emplace(std::move(captured));
    else saved_pages.swap(captured);
}
static std::vector<std::wstring> private_fonts;
static std::vector<uint8_t> last_presented;
static Page composition_scratch;
static majiro::screen::ZoomFrame composition_zoom;
static std::string last_target;
static int last_width=0,last_height=0;
static uint64_t graphics_revision=0,last_composed_revision=0;
static std::string last_composed_request;
static std::vector<int> last_composed_pages;
static majiro::screen::Frame screen_view;
static majiro::screen::SharedViewSink shared_view_sink;
static unsigned frame_session=0;
static std::mutex guard;
static void reset_presentation() {
    composition_scratch=Page{};
    composition_zoom=majiro::screen::ZoomFrame{};
    std::vector<uint8_t>().swap(last_presented);
    last_target.clear();last_composed_request.clear();last_composed_pages.clear();last_width=last_height=0;
}
static void invalidate_output(const std::string& path) {
    if(path==last_target){last_target.clear();last_composed_request.clear();}
}
// Raster cost of page composition, kept apart from the host's total tick time
// so a profile can tell VM work from pixel work. RuriPixels holds guard for the
// whole request, so this counter needs no further synchronisation.
static uint64_t compose_ns=0;
static unsigned compose_depth=0;
struct ComposeTimer{
    uint64_t began;
    bool active=true;
    ComposeTimer():began(uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count())){++compose_depth;}
    void finish(){
        if(!active)return;active=false;
        if(--compose_depth==0)compose_ns+=uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count())-began;
    }
    ~ComposeTimer(){finish();}
};
constexpr size_t PAGE_LIMIT=64u*1024*1024, TOTAL_LIMIT=256u*1024*1024;
static void require(bool value,const char* why) {if(!value)throw std::runtime_error(why);}
static void checked(HRESULT hr,const char* why) {
    if(FAILED(hr)) {std::ostringstream s;s<<why<<" HRESULT="<<std::hex<<uint32_t(hr);
        throw std::runtime_error(s.str());}
}
static std::wstring wide(const std::string& input) {
    int length=MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,input.data(),int(input.size()),nullptr,0);
    require(length>0,"invalid UTF-8 path");
    std::wstring result(length,L'\0');
    MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,input.data(),int(input.size()),&result[0],length);
    return result;
}
static std::wstring file_path(const std::string& input) {
    auto path=wide(input);
    if(path.rfind(L"\\\\?\\",0)==0)return path;
    DWORD length=GetFullPathNameW(path.c_str(),0,nullptr,nullptr);
    require(length>0,"absolute file path unavailable");
    std::wstring absolute(length,L'\0');
    DWORD got=GetFullPathNameW(path.c_str(),length,absolute.data(),nullptr);
    require(got>0&&got<length,"absolute file path truncated");
    absolute.resize(got);
    if(absolute.rfind(L"\\\\",0)==0)return L"\\\\?\\UNC\\"+absolute.substr(2);
    return L"\\\\?\\"+absolute;
}
static std::string utf8(const std::wstring& input){
    int length=WideCharToMultiByte(CP_UTF8,0,input.data(),int(input.size()),nullptr,0,nullptr,nullptr);
    std::string result(length,'\0');
    WideCharToMultiByte(CP_UTF8,0,input.data(),int(input.size()),result.data(),length,nullptr,nullptr);
    return result;
}
static int font_cell_offset(HDC dc,const TEXTMETRICW& metrics,int em_height){
    // GDI's internal leading includes both sides of the OpenType em.
    // Subtracting it all removes real ascenders. Align the em baseline
    // to the font's typographic ascender instead.
    std::array<uint8_t,2> units_bytes{},ascent_bytes{};
    int baseline=MulDiv(em_height,4,5);
    if(GetFontData(dc,0x64616568,18,units_bytes.data(),2)==2&&
       GetFontData(dc,0x322f534f,68,ascent_bytes.data(),2)==2){
        const int units=int(units_bytes[0])*256+units_bytes[1];
        const int ascent=int16_t(int(ascent_bytes[0])*256+ascent_bytes[1]);
        if(units>0&&ascent>0&&ascent<=2*units)baseline=MulDiv(em_height,ascent,units);
    }
    return metrics.tmAscent-baseline;
}
static size_t used() {size_t bytes=0;for(const auto& p:pages)bytes+=p.second.rgba.size();return bytes;}
static Page allocate(int w,int h,bool alpha) {
    require(w>0 && h>0 && w<=32768 && h<=32768,"invalid page dimensions");
    const size_t bytes=size_t(w)*size_t(h)*4;
    require(bytes<=PAGE_LIMIT && used()+bytes<=TOTAL_LIMIT,"page memory budget exceeded");
    Page p;p.w=w;p.h=h;p.alpha=alpha;p.rgba.resize(bytes,0);
    // Original indexed allocation (0x475030) installs a grayscale palette.
    // Alpha pages share allocation and can later become visible source pages.
    for(unsigned i=0;i<256;++i)p.palette[i]=0xff000000u|i*0x010101u;
    if(!alpha)for(size_t i=3;i<bytes;i+=4)p.rgba[i]=255;
    touch_page(p);
    return p;
}
static Page& get(int id) {
    auto item=pages.find(id);require(item!=pages.end(),"unknown page handle");return item->second;
}
// Only the destination and its attached alpha page can be overwritten by a blit.
static const Page& blit_source(int source,int destination,std::optional<Page>& snapshot) {
    const Page& page=get(source);
    const int destination_mask=get(destination).antidata;
    if(source==destination||(destination_mask&&source==destination_mask))
        return snapshot.emplace(page);
    return page;
}
static void collect_released() {
    mask_refs.clear();
    std::vector<int> pending;
    for(const auto& entry:pages){
        if(entry.second.antidata)++mask_refs[entry.second.antidata];
        if(entry.second.release_requested)pending.push_back(entry.first);
    }
    for(size_t index=0;index<pending.size();++index){
        const int id=pending[index];
        auto it=pages.find(id);
        if(it==pages.end()||mask_refs[id])continue;
        const Page page=std::move(it->second);
        if(page.antidata&&mask_refs[page.antidata])--mask_refs[page.antidata];
        if(page.antidata){
            auto alpha=pages.find(page.antidata);
            if(alpha!=pages.end()){
                if(page.owns_alpha&&!alpha->second.release_requested){
                    alpha->second.release_requested=true;
                    touch_page(alpha->second);
                }
                // A released mask may have been visited before its final
                // owner. Revisit when that reference disappears, regardless
                // of handle order or whether the owner allocated the mask.
                if(alpha->second.release_requested&&!mask_refs[page.antidata])
                pending.push_back(page.antidata);
            }
        }
        pages.erase(it);
    }
}
static uint8_t alpha_at(const Page& p,size_t pixel) {
    if(!p.antidata)return p.rgba[pixel*4+3];
    return uint8_t(255-get(p.antidata).rgba[pixel*4]);
}
static uint8_t alpha_at(const Page& p,const Page* mask,size_t pixel) {
#ifdef MAJIRO_PIXELS_DISABLE_C3
    (void)mask;return alpha_at(p,pixel);
#else
    return mask?uint8_t(255-mask->rgba[pixel*4]):p.rgba[pixel*4+3];
#endif
}
static const Page* loop_mask(const Page& p) {
#ifdef MAJIRO_PIXELS_DISABLE_C3
    (void)p;return nullptr;
#else
    return p.antidata?&get(p.antidata):nullptr;
#endif
}
static Page* loop_mask(Page& p) {
#ifdef MAJIRO_PIXELS_DISABLE_C3
    (void)p;return nullptr;
#else
    return p.antidata?&get(p.antidata):nullptr;
#endif
}
static void put(int id,Page&& value) {
    require(id>0 && pages.find(id)==pages.end(),"duplicate/invalid page handle");
    touch_page(value);
    pages.emplace(id,std::move(value));
}
static void track_graphics_revision(const std::string& op,const std::string& request,
    const int64_t* typed=nullptr,size_t typed_count=0) {
    // New operations invalidate conservatively; nested batches track their
    // individual commands. Read-only requests never change page storage.
    if(op=="get"||op=="pixel"||op=="stats"||op=="perf"||op=="batch"||
       op=="checkpoint_export"||op=="checkpoint_export_saved"||op=="checkpoint_capture"||
       op=="checkpoint_compare_saved"||op=="checkpoint_drop_saved"||
       op=="png"||op=="cachebmp"||op=="session"||op=="fontfile"||op=="font_dialog"||
       op=="sha256"||op.rfind("save_",0)==0||op=="render"||op=="renderfast"||
       op=="renderref"||op=="present"||op=="presentview"||op=="presentzoom")return;
    // A source may copy the displayed frame into independent history buffers.
    // These writes preserve the displayed base, sprite pages and alpha planes.
    // Keep its already composed screen; unknown operations still invalidate.
    if(!last_composed_request.empty()&&(op=="create"||op=="load"||op=="load8"||
       op=="release"||op=="copy"||op=="extcopy")){
        const char* at=request.c_str();
        while(*at&&std::isspace(static_cast<unsigned char>(*at)))++at;
        while(*at&&!std::isspace(static_cast<unsigned char>(*at)))++at;
        int target=0;bool parsed=true;
        const int argument=(op=="copy"||op=="extcopy")?5:0;
        if(typed) {
            parsed=typed_count>size_t(argument)&&typed[argument]>=std::numeric_limits<int>::min()&&
                typed[argument]<=std::numeric_limits<int>::max();
            if(parsed)target=int(typed[argument]);
        } else for(int n=0;n<=argument;++n){
            char* end=nullptr;const auto value=std::strtol(at,&end,10);
            if(end==at||value<std::numeric_limits<int>::min()||value>std::numeric_limits<int>::max()){
                parsed=false;break;
            }
            target=int(value);at=end;
        }
        auto depends=[](int id){return std::find(last_composed_pages.begin(),last_composed_pages.end(),id)
            !=last_composed_pages.end();};
        if(parsed&&target>0&&!depends(target)){
            const auto page=pages.find(target);
            if(page==pages.end()||!page->second.antidata||!depends(page->second.antidata))return;
        }
    }
    ++graphics_revision;
}
static ComPtr<IWICImagingFactory> factory() {
    ComPtr<IWICImagingFactory> value;
    checked(CoCreateInstance(CLSID_WICImagingFactory,nullptr,CLSCTX_INPROC_SERVER,
        IID_PPV_ARGS(value.GetAddressOf())),"WIC factory");
    return value;
}
struct ScopeCom {
    HRESULT hr;
    ScopeCom():hr(CoInitializeEx(nullptr,COINIT_MULTITHREADED)) {
        require(SUCCEEDED(hr)||hr==RPC_E_CHANGED_MODE,"COM unavailable");
    }
    ~ScopeCom(){if(SUCCEEDED(hr))CoUninitialize();}
};
static Page load(const std::string& path,bool alpha,bool indexed=false) {
    ScopeCom com;auto f=factory();
    ComPtr<IWICBitmapDecoder> decoder;
    checked(f->CreateDecoderFromFilename(file_path(path).c_str(),nullptr,GENERIC_READ,
        WICDecodeMetadataCacheOnLoad,decoder.GetAddressOf()),"decode PNG");
    ComPtr<IWICBitmapFrameDecode> frame;
    checked(decoder->GetFrame(0,frame.GetAddressOf()),"PNG frame");
    UINT w=0,h=0;checked(frame->GetSize(&w,&h),"PNG dimensions");
    Page page=allocate(int(w),int(h),alpha);
    if(indexed){
        WICPixelFormatGUID format;checked(frame->GetPixelFormat(&format),"index format");
        require(IsEqualGUID(format,GUID_WICPixelFormat8bppIndexed),"indexed PNG required");
        std::vector<uint8_t> indices(size_t(w)*h);
        checked(frame->CopyPixels(nullptr,w,UINT(indices.size()),indices.data()),"indexed pixels");
        ComPtr<IWICPalette> palette;checked(f->CreatePalette(palette.GetAddressOf()),"palette");
        checked(frame->CopyPalette(palette.Get()),"indexed palette");
        UINT actual=0;checked(palette->GetColors(256,page.palette.data(),&actual),"palette colors");
        page.depth=8;
        for(size_t i=0;i<indices.size();++i){
            page.rgba[i*4]=page.rgba[i*4+1]=page.rgba[i*4+2]=indices[i];
            page.rgba[i*4+3]=255;
        }
        return page;
    }
    ComPtr<IWICFormatConverter> converter;
    checked(f->CreateFormatConverter(converter.GetAddressOf()),"pixel converter");
    checked(converter->Initialize(frame.Get(),GUID_WICPixelFormat32bppRGBA,
        WICBitmapDitherTypeNone,nullptr,0,WICBitmapPaletteTypeCustom),"RGBA conversion");
    checked(converter->CopyPixels(nullptr,w*4,UINT(page.rgba.size()),page.rgba.data()),"PNG pixels");
    if(!alpha)for(size_t i=3;i<page.rgba.size();i+=4)page.rgba[i]=255;
    touch_page(page);
    return page;
}
static void png(const Page& p,const std::string& path) {
    ScopeCom com;auto f=factory();ComPtr<IWICStream> stream;
    checked(f->CreateStream(stream.GetAddressOf()),"PNG stream");
    checked(stream->InitializeFromFilename(file_path(path).c_str(),GENERIC_WRITE),"PNG output");
    ComPtr<IWICBitmapEncoder> encoder;
    checked(f->CreateEncoder(GUID_ContainerFormatPng,nullptr,encoder.GetAddressOf()),"PNG encoder");
    checked(encoder->Initialize(stream.Get(),WICBitmapEncoderNoCache),"PNG encoder initialize");
    ComPtr<IWICBitmapFrameEncode> frame;ComPtr<IPropertyBag2> properties;
    checked(encoder->CreateNewFrame(frame.GetAddressOf(),properties.GetAddressOf()),"PNG new frame");
    checked(frame->Initialize(properties.Get()),"PNG frame initialize");
    checked(frame->SetSize(p.w,p.h),"PNG size");
    WICPixelFormatGUID format=GUID_WICPixelFormat32bppBGRA;
    checked(frame->SetPixelFormat(&format),"PNG format");
    require(IsEqualGUID(format,GUID_WICPixelFormat32bppBGRA),"PNG encoder changed pixel format");
    std::vector<uint8_t> bgra=p.rgba;
    const Page* mask=loop_mask(p);
    for(size_t i=0;i<bgra.size();i+=4){
        if(p.depth==8){
            uint32_t color=p.palette[p.rgba[i]];
            bgra[i]=uint8_t(color);bgra[i+1]=uint8_t(color>>8);
            bgra[i+2]=uint8_t(color>>16);bgra[i+3]=255;
        }else {std::swap(bgra[i],bgra[i+2]);bgra[i+3]=alpha_at(p,mask,i/4);}
    }
    checked(frame->WritePixels(p.h,p.w*4,UINT(bgra.size()),bgra.data()),"PNG write");
    checked(frame->Commit(),"PNG frame commit");checked(encoder->Commit(),"PNG commit");
}
static uint32_t png_crc(const uint8_t* data,size_t length){
    static const auto table=[]{
        std::array<std::array<uint32_t,256>,8> t{};
        for(uint32_t i=0;i<256;++i){
            uint32_t c=i;for(int bit=0;bit<8;++bit)c=(c>>1)^((c&1)?0xedb88320u:0);
            t[0][i]=c;
        }
        for(int n=1;n<8;++n)for(int i=0;i<256;++i)
            t[n][i]=(t[n-1][i]>>8)^t[0][t[n-1][i]&255];
        return t;
    }();
    uint32_t crc=0xffffffffu;
    while(length>=8){
        uint32_t a,b;std::memcpy(&a,data,4);std::memcpy(&b,data+4,4);a^=crc;
        crc=table[7][a&255]^table[6][(a>>8)&255]^table[5][(a>>16)&255]^table[4][a>>24]^
            table[3][b&255]^table[2][(b>>8)&255]^table[1][(b>>16)&255]^table[0][b>>24];
        data+=8;length-=8;
    }
    while(length--)crc=(crc>>8)^table[0][(crc^*data++)&255];
    return ~crc;
}
static void png_fast(int width,int height,const std::vector<uint8_t>& rgba,const std::string& path){
    // Completed screens are opaque: RGB avoids transmitting redundant alpha.
    // PNG with stored DEFLATE blocks: identical visible pixels, no expensive
    // per-frame compression. Only the last two transient images are retained.
    const size_t row=size_t(width)*3,raw_size=(row+1)*height;
    std::vector<uint8_t> raw(raw_size);
    for(int y=0;y<height;++y){
        auto* target=raw.data()+size_t(y)*(row+1)+1;
        const auto* source=rgba.data()+size_t(y)*width*4;
        for(int x=0;x<width;++x){
            target[x*3]=source[x*4];target[x*3+1]=source[x*4+1];target[x*3+2]=source[x*4+2];
        }
    }
    uint32_t a=1,b=0;
    for(size_t offset=0;offset<raw.size();){
        const size_t end=std::min(raw.size(),offset+5552);
        for(;offset<end;++offset){a+=raw[offset];b+=a;}
        a%=65521;b%=65521;
    }
    std::vector<uint8_t> z;z.reserve(raw.size()+raw.size()/65535*5+16);
    z.push_back(0x78);z.push_back(0x01);
    for(size_t offset=0;offset<raw.size();){
        const uint16_t length=uint16_t(std::min(size_t(65535),raw.size()-offset));
        z.push_back(offset+length==raw.size()?1:0);
        z.push_back(uint8_t(length));z.push_back(uint8_t(length>>8));
        z.push_back(uint8_t(~length));z.push_back(uint8_t((~length)>>8));
        z.insert(z.end(),raw.begin()+offset,raw.begin()+offset+length);offset+=length;
    }
    auto be=[](std::vector<uint8_t>& out,uint32_t n){
        out.push_back(uint8_t(n>>24));out.push_back(uint8_t(n>>16));
        out.push_back(uint8_t(n>>8));out.push_back(uint8_t(n));
    };
    be(z,(b<<16)|a);
    std::vector<uint8_t> output{137,80,78,71,13,10,26,10};
    output.reserve(z.size()+80);
    auto chunk=[&](const char* type,const std::vector<uint8_t>& bytes){
        be(output,uint32_t(bytes.size()));size_t start=output.size();
        output.insert(output.end(),type,type+4);output.insert(output.end(),bytes.begin(),bytes.end());
        be(output,png_crc(output.data()+start,bytes.size()+4));
    };
    std::vector<uint8_t> header;be(header,uint32_t(width));be(header,uint32_t(height));
    header.insert(header.end(),{8,2,0,0,0});
    chunk("IHDR",header);chunk("IDAT",z);chunk("IEND",{});
    HANDLE file=CreateFileW(file_path(path).c_str(),GENERIC_WRITE,FILE_SHARE_READ,nullptr,
        CREATE_ALWAYS,FILE_ATTRIBUTE_TEMPORARY|FILE_FLAG_SEQUENTIAL_SCAN,nullptr);
    require(file!=INVALID_HANDLE_VALUE,"live PNG output unavailable");
    DWORD written=0;BOOL success=WriteFile(file,output.data(),DWORD(output.size()),&written,nullptr);
    CloseHandle(file);
    require(success&&written==output.size(),"live PNG output truncated");
}
static bool present_rgba(int width,int height,const std::vector<uint8_t>& rgba,
                         const std::string& path,bool comparable){
    if(comparable&&rgba==last_presented)return false;
    png_fast(width,height,rgba,path);
    last_presented=rgba;
    return true;
}
static bool present_rgba_owned(int width,int height,std::vector<uint8_t>& rgba,
                               const std::string& path,bool comparable){
    return present_rgba(width,height,rgba,path,comparable);
}
static void composite(Page& destination,const Page& source,int sx,int sy,int w,int h,
    double x,double y,double xs,double ys,double angle,int anti,bool centered,bool raw=false,
    int clipx=0,int clipy=0,int clipw=32768,int cliph=32768,bool allow_fast=true){
    ComposeTimer timer;
    if(xs==0||ys==0||w<=0||h<=0||anti>=255)return;
    const int mode=raw?0:source.drawmode;
    const bool special=mode==1||mode==3||mode==4;
    auto blend_mode=[&](uint8_t* out,const uint8_t* color){
        if(!special)return false;
        for(int c=0;c<(mode==3?3:4);++c){
            const int d=out[c],s=color[c];
            if(mode==1)out[c]=uint8_t(std::min(255,d+(anti==0?s:(s*(255-anti)>>8))));
            else if(mode==3)out[c]=uint8_t((((s+1)*d>>8)*(255-anti)+d*(anti+1))>>8);
            else out[c]=uint8_t(anti==0?std::max(d,s):
                (std::max(d,s)*(256-anti)+d*anti)>>8);
        }
        return true;
    };
    const uint8_t* mask_pixels=source.antidata?get(source.antidata).rgba.data():nullptr;
    Page* destination_mask=loop_mask(destination);
    const bool has_mask=source.alpha||mask_pixels;
    const double base_x=x-(centered?w/2.0:0),base_y=y-(centered?h/2.0:0);
    bool unit_samples=xs==1&&ys==1;
    if(allow_fast&&!unit_samples&&xs>0&&ys>0&&std::fmod(angle,360.0)==0&&
       base_x==std::floor(base_x)&&base_y==std::floor(base_y)){
        // Source float32 projection can produce e.g. 1.000000119 instead
        // of 1. Preserve that transform. Use the row kernel only when its
        // nearest pixel samples are provably identical across both axes.
        // The sample error is affine, so its extrema occur at the endpoints.
        // Check adjacent outside centers too: no extra border may be drawn.
        auto same_samples=[](int extent,double base,double position,double scale,bool center){
            const double origin=center?extent/2.0:0;
            auto sample=[&](double n){return((base+n+0.5-position)/scale)+origin;};
            constexpr double margin=0.000001;
            const double first=sample(0),last=sample(extent-1)-(extent-1);
            return first>margin&&first<1-margin&&last>margin&&last<1-margin&&
                sample(-1)<-margin&&sample(extent)>extent+margin;
        };
        unit_samples=same_samples(w,base_x,x,xs,centered)&&
            same_samples(h,base_y,y,ys,centered);
    }
    if(allow_fast&&source.depth==32&&unit_samples&&std::fmod(angle,360.0)==0&&
       base_x==std::floor(base_x)&&base_y==std::floor(base_y)){
        if(base_x>=destination.w||base_y>=destination.h||base_x+w<=0||base_y+h<=0)return;
        const int64_t dx0=int64_t(base_x),dy0=int64_t(base_y);
        const int64_t left=std::max({int64_t(0),-int64_t(sx),-dx0,int64_t(clipx)-dx0});
        const int64_t top=std::max({int64_t(0),-int64_t(sy),-dy0,int64_t(clipy)-dy0});
        const int64_t right=std::min({int64_t(w),int64_t(source.w)-sx,
            int64_t(destination.w)-dx0,int64_t(clipx)+clipw-dx0});
        const int64_t bottom=std::min({int64_t(h),int64_t(source.h)-sy,
            int64_t(destination.h)-dy0,int64_t(clipy)+cliph-dy0});
        if(right<=left||bottom<=top)return;
        touch_page(destination);
        if(raw&&destination.antidata)touch_page(destination_mask?*destination_mask:get(destination.antidata));
        for(int64_t yy=top;yy<bottom;++yy){
            size_t from=(size_t(sy+yy)*source.w+sx+left)*4;
            size_t to=(size_t(dy0+yy)*destination.w+dx0+left)*4;
            const size_t bytes=size_t(right-left)*4;
            if(!special&&!has_mask&&anti==0&&!destination.antidata){
                std::memcpy(destination.rgba.data()+to,source.rgba.data()+from,bytes);continue;
            }
            if(!special&&!raw&&!has_mask&&anti>0){
                majiro::raster::blend_constant(destination.rgba.data()+to,
                    source.rgba.data()+from,bytes,unsigned(anti));
                continue;
            }
            if(!special&&!raw&&has_mask&&anti>=0&&mask_pixels!=destination.rgba.data()){
                if(mask_pixels)majiro::raster::blend_masked<true>(destination.rgba.data()+to,
                    source.rgba.data()+from,mask_pixels+from,bytes/4,unsigned(anti));
                else majiro::raster::blend_masked<false>(destination.rgba.data()+to,
                    source.rgba.data()+from,nullptr,bytes/4,unsigned(anti));
                continue;
            }
            for(int64_t xx=left;xx<right;++xx,from+=4,to+=4){
                const uint8_t alpha=mask_pixels?uint8_t(255-mask_pixels[from]):source.rgba[from+3];
                auto* out=destination.rgba.data()+to;
                const auto* color=source.rgba.data()+from;
                if(blend_mode(out,color))continue;
                if(raw){
                    std::memcpy(out,color,4);out[3]=alpha;
                    if(destination.antidata){
                        auto& mask=destination_mask?*destination_mask:get(destination.antidata);
                        mask.rgba[to]=mask.rgba[to+1]=mask.rgba[to+2]=uint8_t(255-alpha);
                    }
                    continue;
                }
                const int transparency=(has_mask?255-alpha:0)+anti;
                if(transparency>=255||(has_mask&&anti!=0&&transparency>=254))continue;
                if(transparency==0){std::memcpy(out,color,4);out[3]=alpha;continue;}
                for(int c=0;c<3;++c)out[c]=uint8_t(
                    (out[c]*(transparency+1)+color[c]*(256-transparency))>>8);
                out[3]=uint8_t((out[3]*(transparency+1)+alpha*(256-transparency))>>8);
            }
        }
        return;
    }
    const double radians=angle*3.14159265358979323846/180.0;
    const double cs=std::cos(radians),sn=std::sin(radians);
    const double origin_x=centered?w/2.0:0,origin_y=centered?h/2.0:0;
    const bool axis_aligned=angle==0;
    double min_x=1e30,max_x=-1e30,min_y=1e30,max_y=-1e30;
    for(int yy:{0,h})for(int xx:{0,w}){
        const double u=(xx-origin_x)*xs,v=(yy-origin_y)*ys;
        const double dx=x+cs*u-sn*v,dy=y+sn*u+cs*v;
        min_x=std::min(min_x,dx);max_x=std::max(max_x,dx);
        min_y=std::min(min_y,dy);max_y=std::max(max_y,dy);
    }
    if(max_x<=0||max_y<=0||min_x>=destination.w||min_y>=destination.h)return;
    int left=int(std::max(0.0,std::floor(min_x))),right=int(std::min(double(destination.w),std::ceil(max_x)));
    int top=int(std::max(0.0,std::floor(min_y))),bottom=int(std::min(double(destination.h),std::ceil(max_y)));
    left=std::max(left,clipx);right=int(std::min(int64_t(right),int64_t(clipx)+clipw));
    top=std::max(top,clipy);bottom=int(std::min(int64_t(bottom),int64_t(clipy)+cliph));
    if(right<=left||bottom<=top)return;
    touch_page(destination);
    if(raw&&destination.antidata)touch_page(destination_mask?*destination_mask:get(destination.antidata));
#ifndef MAJIRO_PIXELS_DISABLE_C4
    std::vector<int32_t> axis_pixels;
    if(axis_aligned&&allow_fast){
        axis_pixels.assign(size_t(right-left),-1);
        for(int dx=left;dx<right;++dx){
            const double rx=dx+0.5-x;
            const double u=rx/xs+origin_x;
            if(u<0||u>=w)continue;
            const int64_t px=int64_t(sx)+int64_t(std::floor(u));
            if(px>=0&&px<source.w)axis_pixels[size_t(dx-left)]=int32_t(px);
        }
    }
#endif
    for(int dy=top;dy<bottom;++dy){
        int64_t axis_py=0;
        if(axis_aligned){
            const double ry=dy+0.5-y;
            const double v=ry/ys+origin_y;
            if(v<0||v>=h)continue;
            axis_py=int64_t(sy)+int64_t(std::floor(v));
            if(axis_py<0||axis_py>=source.h)continue;
        }
#ifndef MAJIRO_PIXELS_DISABLE_C4
        const bool row_copy=raw&&!mask_pixels&&!destination.antidata;
        const bool row_blend=!raw&&(!has_mask||!mask_pixels)&&anti>=0;
        if(!axis_pixels.empty()&&source.depth==32&&!special&&(row_copy||row_blend)){
            int dx=left;
            while(dx<right){
                const int px=axis_pixels[size_t(dx-left)];
                if(px<0){++dx;continue;}
                int end=dx+1;
                while(end<right&&axis_pixels[size_t(end-left)]==px+(end-dx))++end;
                const size_t count=size_t(end-dx);
                const size_t from=(size_t(axis_py)*source.w+px)*4;
                const size_t to=(size_t(dy)*destination.w+dx)*4;
                auto* out=destination.rgba.data()+to;
                const auto* color=source.rgba.data()+from;
                if(row_copy||(!has_mask&&anti==0))std::memcpy(out,color,count*4);
                else if(has_mask)majiro::raster::blend_masked<false>(out,color,nullptr,count,unsigned(anti));
                else majiro::raster::blend_constant(out,color,count*4,unsigned(anti));
                dx=end;
            }
            continue;
        }
#endif
        for(int dx=left;dx<right;++dx){
            const double rx=dx+0.5-x;
            double u;int64_t px,py;
            if(axis_aligned){
#ifndef MAJIRO_PIXELS_DISABLE_C4
                if(!axis_pixels.empty()){
                    px=axis_pixels[size_t(dx-left)];py=axis_py;
                    if(px<0)continue;
                }else
#endif
                {
                    u=rx/xs+origin_x;
                    if(u<0||u>=w)continue;
                    px=int64_t(sx)+int64_t(std::floor(u));py=axis_py;
                }
            }else{
                const double ry=dy+0.5-y;
                const double v=(-sn*rx+cs*ry)/ys+origin_y;
                u=(cs*rx+sn*ry)/xs+origin_x;
                if(u<0||v<0||u>=w||v>=h)continue;
                px=int64_t(sx)+int64_t(std::floor(u));py=int64_t(sy)+int64_t(std::floor(v));
            }
            if(px<0||py<0||px>=source.w||py>=source.h)continue;
            const size_t from=(size_t(py)*source.w+px)*4,to=(size_t(dy)*destination.w+dx)*4;
            uint8_t color[4];
            if(source.depth==8){
                uint32_t p=source.palette[source.rgba[from]];
                color[0]=uint8_t(p>>16);color[1]=uint8_t(p>>8);color[2]=uint8_t(p);color[3]=255;
            }else for(int c=0;c<4;++c)color[c]=source.rgba[from+c];
            if(blend_mode(destination.rgba.data()+to,color))continue;
            if(raw){
                color[3]=mask_pixels?uint8_t(255-mask_pixels[from]):source.rgba[from+3];
                std::memcpy(destination.rgba.data()+to,color,4);
                if(destination.antidata){
                    auto& mask=destination_mask?*destination_mask:get(destination.antidata);
                    mask.rgba[to]=mask.rgba[to+1]=mask.rgba[to+2]=uint8_t(255-color[3]);
                }
                continue;
            }
            const int mask=has_mask?(mask_pixels?mask_pixels[from]:255-source.rgba[from+3]):0;
            const int transparency=mask+anti;
            if(transparency>=255||(has_mask&&anti!=0&&transparency>=254))continue;
            if(transparency==0){std::memcpy(destination.rgba.data()+to,color,4);continue;}
            for(int c=0;c<4;++c)destination.rgba[to+c]=uint8_t(
                (destination.rgba[to+c]*(transparency+1)+color[c]*(256-transparency))>>8);
        }
    }
}
static std::string path_arg(std::istream& in) {
    std::string path;std::getline(in>>std::ws,path);
    require(!path.empty() && path.find('\n')==std::string::npos,"missing/invalid path");return path;
}
static void parse_render_row(const std::string& row,int& page,int& sx,int& sy,int& w,int& h,
                             double& x,double& y,double& xs,double& ys,double& angle,
                             int& anti,int& centered) {
    const char* cursor=row.c_str();
    auto whitespace=[&](){while(*cursor&&std::isspace(static_cast<unsigned char>(*cursor)))++cursor;};
    auto integer=[&](int& value){
        whitespace();char* end=nullptr;const long parsed=std::strtol(cursor,&end,10);
        require(end!=cursor&&parsed>=std::numeric_limits<int>::min()&&
            parsed<=std::numeric_limits<int>::max(),"render integer row");
        value=int(parsed);cursor=end;
    };
    auto real=[&](double& value){
        whitespace();char* end=nullptr;value=std::strtod(cursor,&end);
        require(end!=cursor,"render number row");cursor=end;
    };
    integer(page);integer(sx);integer(sy);integer(w);integer(h);
    real(x);real(y);real(xs);real(ys);real(angle);integer(anti);integer(centered);
    whitespace();require(*cursor=='\0',"render row trailing data");
}
struct GlyphSourceSnapshot {
    std::vector<uint8_t> rgba;
    std::vector<uint8_t> alpha;
};
struct GlyphPassPixel {
    uint16_t x=0,y=0;
    std::array<uint8_t,4> value{};
    uint8_t anti=255;
};
struct CachedGlyph {
    GlyphSourceSnapshot white,black;
    std::vector<GlyphPassPixel> outline,foreground;
    uint64_t used=0;
};
using GlyphCacheKey=std::tuple<int,int,int,uint32_t,int,int>;
static std::map<GlyphCacheKey,CachedGlyph> glyph_cache;
static uint64_t glyph_cache_clock=0;
static uint8_t glyph_source_alpha(const Page& source,const Page* mask,size_t pixel) {
    return mask?uint8_t(255-mask->rgba[pixel*4]):source.rgba[pixel*4+3];
}
static GlyphSourceSnapshot snapshot_glyph_source(const Page& source,int sx,int sy,int size) {
    GlyphSourceSnapshot result;
    const size_t count=size_t(size)*size;
    result.rgba.resize(count*4);result.alpha.resize(count);
    const Page* mask=source.antidata?&get(source.antidata):nullptr;
    for(int y=0;y<size;++y)for(int x=0;x<size;++x){
        const size_t from=(size_t(sy+y)*source.w+sx+x)*4,to=(size_t(y)*size+x)*4;
        std::memcpy(result.rgba.data()+to,source.rgba.data()+from,4);
        result.alpha[size_t(y)*size+x]=glyph_source_alpha(source,mask,from/4);
    }
    return result;
}
static bool same_glyph_source(const GlyphSourceSnapshot& cached,const Page& source,int sx,int sy,int size) {
    const Page* mask=source.antidata?&get(source.antidata):nullptr;
    for(int y=0;y<size;++y){
        const size_t from=size_t(sy+y)*source.w+sx,to=size_t(y)*size;
        if(std::memcmp(cached.rgba.data()+to*4,source.rgba.data()+from*4,size_t(size)*4)!=0)return false;
        for(int x=0;x<size;++x){
            if(cached.alpha[to+x]!=glyph_source_alpha(source,mask,from+x))return false;
        }
    }
    return true;
}
static const CachedGlyph& cached_glyph(int white,int black,int slot,uint32_t color,int alpha,int scale) {
    const int size=16*scale,sx=(slot%64)*size,sy=(slot/64)*size;
    const GlyphCacheKey key{white,black,slot,color,alpha,scale};
    auto found=glyph_cache.find(key);
    const auto& w=get(white);const auto& b=get(black);
    if(found!=glyph_cache.end()&&same_glyph_source(found->second.white,w,sx,sy,size)&&
       same_glyph_source(found->second.black,b,sx,sy,size)){
        found->second.used=++glyph_cache_clock;return found->second;
    }
    CachedGlyph entry;
    entry.white=snapshot_glyph_source(w,sx,sy,size);
    entry.black=snapshot_glyph_source(b,sx,sy,size);
    const auto prepare=[&](const GlyphSourceSnapshot& source,std::vector<GlyphPassPixel>& pixels,bool foreground){
        for(int y=0;y<size;++y)for(int x=0;x<size;++x){
            const size_t at=size_t(y)*size+x;
            const unsigned anti=255-unsigned(source.alpha[at])*unsigned(alpha)/255;
            if(anti==255)continue;
            GlyphPassPixel pixel;pixel.x=uint16_t(x);pixel.y=uint16_t(y);pixel.anti=uint8_t(anti);
            for(int c=0;c<4;++c)pixel.value[c]=foreground?
                (c<3?uint8_t((color>>(c*8))&255):255):source.rgba[at*4+c];
            pixels.push_back(pixel);
        }
    };
    prepare(entry.black,entry.outline,false);
    prepare(entry.white,entry.foreground,true);
    if(found==glyph_cache.end()&&glyph_cache.size()>=128){
        auto oldest=glyph_cache.begin();
        for(auto it=std::next(glyph_cache.begin());it!=glyph_cache.end();++it)
            if(it->second.used<oldest->second.used)oldest=it;
        glyph_cache.erase(oldest);
    }
    entry.used=++glyph_cache_clock;
    return glyph_cache.insert_or_assign(key,std::move(entry)).first->second;
}
template<bool ReuseEdgeTerms = false>
static void raster_triangle(Page& d,Page* mask,int scale,uint32_t color,bool additive,
                            std::array<TriangleVertex,3> v) {
    for(const auto& p:v)require(std::isfinite(p.x)&&std::isfinite(p.y)&&std::isfinite(p.alpha)&&
        p.alpha>=0&&p.alpha<=255,"triangle vertex");
    auto edge=[](const TriangleVertex& a,const TriangleVertex& b,float x,float y){return (b.x-a.x)*(y-a.y)-(b.y-a.y)*(x-a.x);};
    float area=edge(v[0],v[1],v[2].x,v[2].y);
    require(std::isfinite(area),"triangle area overflow");
    if(area==0)return;
    if(area<0){std::swap(v[1],v[2]);area=-area;}
    const int width=std::min(480,(d.w+scale-1)/scale),height=std::min(272,(d.h+scale-1)/scale);
    const int left=int(std::clamp(std::min({v[0].x,v[1].x,v[2].x}),0.f,float(width)));
    const int right=std::min(width,int(std::clamp(std::max({v[0].x,v[1].x,v[2].x}),0.f,float(width)))+1);
    const int top=int(std::clamp(std::min({v[0].y,v[1].y,v[2].y}),0.f,float(height)));
    const int bottom=std::min(height,int(std::clamp(std::max({v[0].y,v[1].y,v[2].y}),0.f,float(height)))+1);
    if(left>=right||top>=bottom)return;
    touch_page(d);
    if(mask)touch_page(*mask);
    struct TriangleEdge {float x,y,dx,dy;};
    TriangleEdge edges[3];
    bool tops[3];
    for(int n=0;n<3;++n){
        const auto& a=v[(n+1)%3];
        const auto& b=v[(n+2)%3];
        if constexpr(ReuseEdgeTerms)edges[n]={a.x,a.y,b.x-a.x,b.y-a.y};
        tops[n]=b.y<a.y||(b.y==a.y&&b.x>a.x);
    }
    // Sector fans evaluate the same x-dependent edge terms over every row.
    // Store them as binary32 and preserve the original subtraction order.
    std::array<std::array<float,3>,480> column_terms;
    if constexpr(ReuseEdgeTerms){
        for(int x=left;x<right;++x)for(int n=0;n<3;++n)
            column_terms[x][n]=edges[n].dy*(float(x)+.5f-edges[n].x);
    }
    const unsigned source[3]={color&255u,(color>>8)&255u,(color>>16)&255u};
    for(int y=top;y<bottom;++y){
        float row_terms[3];
        if constexpr(ReuseEdgeTerms){
            for(int n=0;n<3;++n)row_terms[n]=edges[n].dx*(float(y)+.5f-edges[n].y);
        }
        const int yend=std::min(d.h,(y+1)*scale);
        for(int x=left;x<right;++x){
            float weights[3];
            bool inside=true;
            for(int n=0;n<3;++n){
                if constexpr(ReuseEdgeTerms)weights[n]=row_terms[n]-column_terms[x][n];
                else weights[n]=edge(v[(n+1)%3],v[(n+2)%3],float(x)+.5f,float(y)+.5f);
                if(weights[n]<0||(weights[n]==0&&!tops[n])){inside=false;break;}
            }
            if(!inside)continue;
            const int alpha=int(((v[0].alpha*weights[0]+v[1].alpha*weights[1])+v[2].alpha*weights[2])/area);
            if(alpha<=0)continue;
            unsigned added[3],weighted[3];
            for(int c=0;c<3;++c){added[c]=source[c]*unsigned(alpha)>>8;weighted[c]=source[c]*unsigned(alpha+1);}
            const int xend=std::min(d.w,(x+1)*scale);
            if(!additive&&alpha==255){
                const uint8_t rgba[4]={uint8_t(source[0]),uint8_t(source[1]),uint8_t(source[2]),255};
                uint32_t packed;std::memcpy(&packed,rgba,4);
                for(int yy=y*scale;yy<yend;++yy)for(int xx=x*scale;xx<xend;++xx){
                    const size_t at=(size_t(yy)*d.w+xx)*4;
                    std::memcpy(d.rgba.data()+at,&packed,4);
                    if(mask)mask->rgba[at]=mask->rgba[at+1]=mask->rgba[at+2]=0;
                }
                continue;
            }
            for(int yy=y*scale;yy<yend;++yy)for(int xx=x*scale;xx<xend;++xx){
                const size_t at=(size_t(yy)*d.w+xx)*4;
                if(additive)for(int c=0;c<3;++c)
                    d.rgba[at+c]=uint8_t(std::min(255u,unsigned(d.rgba[at+c])+added[c]));
                else{
                    for(int c=0;c<3;++c)
                        d.rgba[at+c]=uint8_t((unsigned(d.rgba[at+c])*(256-alpha)+weighted[c])>>8);
                    d.rgba[at+3]=uint8_t((unsigned(d.rgba[at+3])*(256-alpha)+255u*unsigned(alpha+1))>>8);
                }
                if(mask){const auto reverse=uint8_t(unsigned(mask->rgba[at])*(256-alpha)>>8);
                    mask->rgba[at]=mask->rgba[at+1]=mask->rgba[at+2]=reverse;}
            }
        }
    }
}

static void raster_glyph9(int dest,int white,int black,int slot,int dx,int dy,uint32_t color,int alpha,int scale){
        require(slot>=0&&slot<8192&&alpha>=0&&alpha<=255&&scale>=1&&scale<=4,"glyph batch bounds");
        auto& d=get(dest);const auto& w=get(white);const auto& b=get(black);
        require(white!=dest&&black!=dest&&w.depth==32&&b.depth==32&&d.depth==32,"glyph batch pages");
        const int size=16*scale,sx=(slot%64)*size,sy=(slot/64)*size;
        require(sx+size<=w.w&&sy+size<=w.h&&sx+size<=b.w&&sy+size<=b.h,"glyph atlas bounds");
        constexpr int offsets[9][2]={{-1,-1},{0,-1},{1,-1},{-1,0},{1,0},{-1,1},{0,1},{1,1},{0,0}};
        const CachedGlyph& cached=cached_glyph(white,black,slot,color,alpha,scale);
        Page* mask=d.antidata?&get(d.antidata):nullptr;
        touch_page(d);
        if(mask)touch_page(*mask);
        for(int pass=0;pass<9;++pass){
            const int64_t x0=int64_t(dx)+offsets[pass][0]*scale,y0=int64_t(dy)+offsets[pass][1]*scale;
            const auto& pixels=pass==8?cached.foreground:cached.outline;
            for(const auto& pixel:pixels){
                const int64_t x=x0+pixel.x,y=y0+pixel.y;
                if(x<0||y<0||x>=d.w||y>=d.h)continue;
                const size_t to=(size_t(y)*d.w+x)*4;
                const unsigned anti=pixel.anti;
                for(int c=0;c<4;++c){
                    const unsigned value=pixel.value[c];
                    d.rgba[to+c]=anti?uint8_t((unsigned(d.rgba[to+c])*(anti+1)+value*(256-anti))>>8):uint8_t(value);
                }
                if(mask){const auto value=uint8_t(unsigned(mask->rgba[to])*(anti+1)>>8);
                    mask->rgba[to]=mask->rgba[to+1]=mask->rgba[to+2]=value;}
            }
        }
}

static std::wstring save_path(const std::string& name){
    require(!name.empty()&&name.size()<=120&&name.front()!='.'&&
        name.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-.")==std::string::npos,
        "invalid port-save filename");
    CreateDirectoryW(file_path("savedata-dev").c_str(),nullptr);
    CreateDirectoryW(file_path("savedata-dev/port-data").c_str(),nullptr);
    return file_path("savedata-dev/port-data/"+name);
}
static std::string run(const std::string& request) {
    require(request.size()<=65536,"request too long");
    ComposeTimer parse_timer;
    majiro::pixels::CommandInput in(request);std::string op;in>>op;
    track_graphics_revision(op,request);
    parse_timer.finish();
    if(op=="font_dialog"){
        auto split=request.find('\n');require(split!=std::string::npos,"font family missing");
        auto face=wide(request.substr(split+1));
        if(face==L"ＭＳ ゴシック"||face==L"MS Gothic")face=L"Source Han Sans SC";
        LOGFONTW font{};font.lfHeight=-20;font.lfWeight=FW_NORMAL;font.lfCharSet=DEFAULT_CHARSET;
        wcsncpy_s(font.lfFaceName,face.c_str(),_TRUNCATE);
        HWND owner=nullptr;
        EnumWindows([](HWND window,LPARAM value)->BOOL{
            DWORD pid=0;GetWindowThreadProcessId(window,&pid);
            if(pid==GetCurrentProcessId()&&IsWindowVisible(window)&&!GetWindow(window,GW_OWNER)){
                *reinterpret_cast<HWND*>(value)=window;return FALSE;
            }return TRUE;
        },reinterpret_cast<LPARAM>(&owner));
        CHOOSEFONTW choice{};choice.lStructSize=sizeof(choice);choice.hwndOwner=owner;
        choice.lpLogFont=&font;choice.Flags=CF_SCREENFONTS|CF_INITTOLOGFONTSTRUCT|
            CF_FORCEFONTEXIST|CF_NOVERTFONTS|CF_NOSIZESEL|CF_NOSTYLESEL;
        if(ChooseFontW(&choice))return "OK selected\n"+utf8(font.lfFaceName);
        require(CommDlgExtendedError()==0,"font chooser failed");
        return "OK cancelled";
    }
    if(op=="save_exists"||op=="save_read"||op=="save_delete"||op=="save_write"){
        std::string name;require(bool(in>>name),"save filename missing");
        auto path=save_path(name);
        if(op=="save_exists")return GetFileAttributesW(path.c_str())==INVALID_FILE_ATTRIBUTES?"OK 0":"OK 1";
        if(op=="save_delete"){
            BOOL success=DeleteFileW(path.c_str());
            require(success||GetLastError()==ERROR_FILE_NOT_FOUND,"save cleanup failed");
            return "OK";
        }
        if(op=="save_read"){
            HANDLE file=CreateFileW(path.c_str(),GENERIC_READ,FILE_SHARE_READ|FILE_SHARE_DELETE,
                nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr);
            if(file==INVALID_HANDLE_VALUE){
                require(GetLastError()==ERROR_FILE_NOT_FOUND,"save file unavailable");
                return "OK absent";
            }
            LARGE_INTEGER size{};BOOL valid=GetFileSizeEx(file,&size);
            if(!valid||size.QuadPart<0||size.QuadPart>64000){CloseHandle(file);throw std::runtime_error("save chunk size");}
            std::string data(size_t(size.QuadPart),'\0');DWORD got=0;
            BOOL success=ReadFile(file,data.data(),DWORD(data.size()),&got,nullptr);CloseHandle(file);
            require(success&&got==data.size(),"save chunk truncated");
            require(data.find('\0')==std::string::npos,"binary data in ASCII save chunk");
            return "OK data\n"+data;
        }
        size_t split=request.find('\n');require(split!=std::string::npos,"save data missing");
        auto data=request.substr(split+1);auto temporary=path+L".writing";
        HANDLE file=CreateFileW(temporary.c_str(),GENERIC_WRITE,0,nullptr,CREATE_ALWAYS,
            FILE_ATTRIBUTE_NORMAL,nullptr);
        if(file==INVALID_HANDLE_VALUE)throw std::runtime_error(
            "temporary save file unavailable win32="+std::to_string(GetLastError()));
        DWORD written=0;BOOL success=WriteFile(file,data.data(),DWORD(data.size()),&written,nullptr);
        BOOL flushed=FlushFileBuffers(file);CloseHandle(file);
        if(!success||written!=data.size()||!flushed){DeleteFileW(temporary.c_str());throw std::runtime_error("save write failed");}
        if(!MoveFileExW(temporary.c_str(),path.c_str(),MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH)){
            DeleteFileW(temporary.c_str());throw std::runtime_error("save publish failed");
        }
        return "OK";
    }
    if(op=="sha256"){
        auto split=request.find('\n');require(split!=std::string::npos,"hash data missing");
        const auto data=request.substr(split+1);
        BCRYPT_ALG_HANDLE algorithm=nullptr;BCRYPT_HASH_HANDLE hash=nullptr;
        require(BCryptOpenAlgorithmProvider(&algorithm,BCRYPT_SHA256_ALGORITHM,nullptr,0)>=0,
            "SHA256 provider unavailable");
        DWORD object_size=0,returned=0;
        auto status=BCryptGetProperty(algorithm,BCRYPT_OBJECT_LENGTH,
            reinterpret_cast<PUCHAR>(&object_size),sizeof(object_size),&returned,0);
        std::vector<uint8_t> object(object_size);std::array<uint8_t,32> digest{};
        if(status>=0)status=BCryptCreateHash(algorithm,&hash,object.data(),object_size,nullptr,0,0);
        if(status>=0)status=BCryptHashData(hash,
            reinterpret_cast<PUCHAR>(const_cast<char*>(data.data())),ULONG(data.size()),0);
        if(status>=0)status=BCryptFinishHash(hash,digest.data(),ULONG(digest.size()),0);
        if(hash)BCryptDestroyHash(hash);BCryptCloseAlgorithmProvider(algorithm,0);
        require(status>=0,"SHA256 operation failed");
        static const char digits[]="0123456789abcdef";
        std::string result="OK ";
        for(auto value:digest){result+=digits[value>>4];result+=digits[value&15];}
        return result;
    }
    if(op=="batch"){
        size_t offset=request.find('\n');require(offset!=std::string::npos,"batch missing");
        ++offset;
        while(offset<request.size()){
            size_t end=request.find('\n',offset);require(end!=std::string::npos,"batch length missing");
            const size_t length=std::stoul(request.substr(offset,end-offset));
            offset=end+1;require(length>0&&length<=request.size()-offset,"batch command truncated");
            auto command=request.substr(offset,length);
            require(command.find("batch")!=0,"nested native batch");
            auto result=run(command);require(result.rfind("OK",0)==0,"batch command failed");
            offset+=length;
        }
        return "OK";
    }
    if(op=="reset"||op=="reset_pages"){
        pages.clear();mask_refs.clear();reset_presentation();
        if(op=="reset"){
            screen_view.reset();drop_saved_pages();
        }
        compose_ns=0;
        return "OK";
    }
    if(op=="drawmode"){
        int id,mode;require(bool(in>>id>>mode),"drawmode arguments");
        auto& page=get(id);require(page.depth==32,"drawmode requires 32-bit page");
        require(mode>=0&&mode<=4,"unsupported drawmode");
        page.drawmode=mode;touch_page(page);return "OK";
    }
    if(op=="session"){
        // Only our reserved, flat frame-cache filenames are considered.
        // Other running game processes retain their own cache files.
        WIN32_FIND_DATAW item{};
        HANDLE search=FindFirstFileW(L"savedata-dev\\ruri_live_*.*",&item);
        if(search!=INVALID_HANDLE_VALUE){
            do{
                if(item.dwFileAttributes&FILE_ATTRIBUTE_DIRECTORY)continue;
                const std::wstring name=item.cFileName;
                if(name.find(L"ruri_live_")!=0)continue;
                if(name.size()<4||(name.substr(name.size()-4)!=L".png"&&
                   name.substr(name.size()-4)!=L".bmp"))continue;
                const size_t end=name.find(L'_',10);
                if(end==std::wstring::npos)continue; // legacy non-PID cache
                const auto digits=name.substr(10,end-10);
                if(digits.empty()||digits.find_first_not_of(L"0123456789")!=std::wstring::npos)continue;
                const DWORD pid=DWORD(std::wcstoul(digits.c_str(),nullptr,10));
                bool expired=pid==GetCurrentProcessId();
                if(!expired){
                    HANDLE process=OpenProcess(SYNCHRONIZE,FALSE,pid);
                    if(process){expired=WaitForSingleObject(process,0)==WAIT_OBJECT_0;CloseHandle(process);}
                    else expired=GetLastError()==ERROR_INVALID_PARAMETER;
                }
                if(expired)DeleteFileW((L"savedata-dev\\"+name).c_str());
            }while(FindNextFileW(search,&item));
            FindClose(search);
        }
        return "OK "+std::to_string(GetCurrentProcessId())+"_"+std::to_string(++frame_session);
    }
    if(op=="fontfile"){
        auto path=wide(path_arg(in));
        if(std::find(private_fonts.begin(),private_fonts.end(),path)==private_fonts.end()){
            require(AddFontResourceExW(path.c_str(),FR_PRIVATE,nullptr)>0,"private UI font unavailable");
            private_fonts.push_back(path);
        }
        return "OK";
    }
    if(op=="create"){int id,w,h,a;require(bool(in>>id>>w>>h>>a),"create arguments");
        int depth=32;in>>depth;require(depth==8||depth==32,"invalid pixel depth");
        auto p=allocate(w,h,a!=0);p.depth=depth;put(id,std::move(p));return "OK";}
    if(op=="checkpoint_capture"){capture_saved_pages();return "OK";}
    if(op=="checkpoint_drop_saved"){drop_saved_pages();return "OK";}
    if(op=="checkpoint_compare_saved")return same_pages(active_saved_pages())?"OK 1":"OK 0";
    if(op=="checkpoint_export"||op=="checkpoint_export_saved"){
        in>>std::ws;
        if(op=="checkpoint_export"&&in.eof())return majiro::checkpoint::export_pages(pages);
        int id;size_t offset;
        require(bool(in>>id>>offset),"checkpoint cursor arguments");
        in>>std::ws;require(in.eof(),"checkpoint cursor trailing arguments");
        if(op=="checkpoint_export_saved")return majiro::checkpoint::export_chunk(active_saved_pages(),id,offset);
        return majiro::checkpoint::export_chunk(pages,id,offset);
    }
    if(op=="page_state"||op=="page_meta"){
        int id,w,h,depth,mode,mask,owned,released,alpha;std::string palette;
        require(bool(in>>id>>w>>h>>depth>>mode>>mask>>owned>>released>>alpha>>palette),
                "checkpoint page arguments");
        require((depth==8||depth==32)&&mode>=0&&mode<=4&&mask>=0&&owned>=0&&owned<=1&&
            released>=0&&released<=1&&alpha>=0&&alpha<=1&&palette.size()==2048&&
            (!owned||mask>0)&&(!mask||depth==32),
            "invalid checkpoint page metadata");
        auto p=op=="page_state"?allocate(w,h,alpha!=0):get(id);
        require(p.w==w&&p.h==h,"checkpoint resource dimensions changed");
        p.alpha=alpha!=0;p.depth=depth;p.drawmode=mode;p.antidata=mask;
        p.owns_alpha=owned!=0;p.release_requested=released!=0;
        size_t at=0;for(auto& color:p.palette)color=majiro::checkpoint::unhex(palette,at);
        touch_page(p);
        if(op=="page_meta")pages.at(id)=std::move(p);else put(id,std::move(p));return "OK";
    }
    if(op=="page_pixels"){
        int id;size_t offset;std::string data;
        require(bool(in>>id>>offset>>data),"checkpoint pixel arguments");
        auto& page=get(id);
        // A malformed later run can throw after earlier pixels were written.
        // Invalidate first so rollback will never reuse that partial buffer.
        touch_page(page);
        majiro::checkpoint::restore_pixels(page,offset,data);
        return "OK";
    }
    if(op=="checkpoint_begin"){
        require(!checkpoint_active,"nested graphics checkpoint transaction");
        const auto& saved=active_saved_pages();
        checkpoint_pages.clear();
        for(const auto& [id,page]:pages){
            const auto found=saved.find(id);
            if(found!=saved.end()&&page.version!=0&&found->second->version==page.version)
                checkpoint_pages.emplace(id,found->second);
            else
                checkpoint_pages.emplace(id,snapshot_page(page));
        }
        checkpoint_active=true;return "OK";
    }
    if(op=="checkpoint_compare"){
        require(checkpoint_active,"graphics checkpoint transaction missing");
        return same_pages(checkpoint_pages)?"OK 1":"OK 0";
    }
    if(op=="checkpoint_rollback"){
        require(checkpoint_active,"graphics checkpoint transaction missing");
        std::map<int,Page> restored;
        for(const auto& [id,snap]:checkpoint_pages){
            auto live=pages.find(id);
            if(live!=pages.end()&&snap->version!=0&&live->second.version==snap->version)
                restored.emplace(id,std::move(live->second));
            else
                restored.emplace(id,*snap);
        }
        pages.swap(restored);
        checkpoint_pages.clear();mask_refs.clear();
        staged_saved_pages.reset();
        checkpoint_active=false;return "OK";
    }
    if(op=="checkpoint_commit"){
        require(checkpoint_active,"graphics checkpoint transaction missing");
        for(const auto& entry:pages)if(entry.second.antidata){
            const auto& p=entry.second;const auto& mask=get(p.antidata);
            require(entry.first!=p.antidata&&mask.depth==8&&p.w==mask.w&&p.h==mask.h,
                    "invalid checkpoint alpha association");
        }
        if(staged_saved_pages)saved_pages.swap(*staged_saved_pages);
        staged_saved_pages.reset();
        checkpoint_pages.clear();checkpoint_active=false;return "OK";
    }
    if(op=="frame"){
        int id;require(bool(in>>id)&&id>0,"movie frame arguments");
        auto p=load(path_arg(in),false);
        auto found=pages.find(id);
        if(found!=pages.end()){
            require(found->second.depth==32,"movie frame page must be true color");
            p.drawmode=found->second.drawmode;p.antidata=found->second.antidata;
            p.owns_alpha=found->second.owns_alpha;
            if(p.antidata){const auto& mask=get(p.antidata);
                require(mask.w==p.w&&mask.h==p.h,"movie frame alpha dimensions changed");}
            touch_page(p);
            found->second=std::move(p);
        }else put(id,std::move(p));
        return "OK";
    }
    if(op=="load"||op=="load8"){int id,a;require(bool(in>>id>>a),"load arguments");
        put(id,load(path_arg(in),a!=0,op=="load8"));return "OK";}
    if(op=="release"){int id;require(bool(in>>id),"release arguments");
        auto& p=get(id);if(!p.release_requested){p.release_requested=true;touch_page(p);}
        collect_released();return "OK";}
    if(op=="alpha"){int id,mask,extract;require(bool(in>>id>>mask>>extract),"alpha arguments");
        Page& p=get(id);require(p.depth==32 && !p.antidata,"alpha owner invalid");
        Page m=allocate(p.w,p.h,false);m.depth=8;
        for(size_t i=0;i<m.rgba.size();i+=4){
            auto value=uint8_t(extract?255-p.rgba[i+3]:0);
            m.rgba[i]=m.rgba[i+1]=m.rgba[i+2]=value;m.rgba[i+3]=255;
        }
        put(mask,std::move(m));p.antidata=mask;p.owns_alpha=true;touch_page(p);return "OK";}
    if(op=="antidata"){int id,mask;require(bool(in>>id>>mask),"antidata arguments");
        Page& p=get(id);require(p.depth==32,"alpha owner must be 32-bit");
        if(mask){Page& m=get(mask);require(m.depth==8,"alpha page must be indexed");
            require(p.w==m.w && p.h==m.h,"alpha dimensions mismatch");}
        if(p.owns_alpha){auto& owned=get(p.antidata);owned.release_requested=true;touch_page(owned);}
        p.antidata=mask;p.owns_alpha=false;touch_page(p);collect_released();return "OK";}
    if(op=="swap"){
        int source,sx,sy,w,h,dest,dx,dy;
        require(bool(in>>source>>sx>>sy>>w>>h>>dest>>dx>>dy),"swap arguments");
        if(w<=0||h<=0)return "OK";
        Page& s=get(source);Page& d=get(dest);
        if(s.depth!=d.depth)return "OK";
        const int64_t left=std::max({int64_t(0),-int64_t(sx),-int64_t(dx)});
        const int64_t top=std::max({int64_t(0),-int64_t(sy),-int64_t(dy)});
        const int64_t right=std::min({int64_t(w),int64_t(s.w)-sx,int64_t(d.w)-dx});
        const int64_t bottom=std::min({int64_t(h),int64_t(s.h)-sy,int64_t(d.h)-dy});
        if(right<=left||bottom<=top)return "OK";
        const size_t bytes=size_t(right-left)*4;
        std::vector<uint8_t> row(bytes);
        auto exchange=[&](Page& a,Page& b){
            touch_page(a);touch_page(b);
            // Original 0x47DC30 walks upward when source y < target y;
            // same-row overlap uses one saved target row and memmove.
            for(int64_t i=0;i<bottom-top;++i){
                const int64_t y=sy<dy?bottom-1-i:top+i;
                auto* from=a.rgba.data()+(size_t(int64_t(sy)+y)*a.w+size_t(int64_t(sx)+left))*4;
                auto* to=b.rgba.data()+(size_t(int64_t(dy)+y)*b.w+size_t(int64_t(dx)+left))*4;
                std::memcpy(row.data(),to,bytes);
                std::memmove(to,from,bytes);
                std::memcpy(from,row.data(),bytes);
            }
        };
        exchange(s,d);
        // The original swaps masks only when both pages own one.
        if(s.antidata&&d.antidata)exchange(get(s.antidata),get(d.antidata));
        return "OK";
    }
    if(op=="reverse"){
        int id,x,y,w,h;require(bool(in>>id>>x>>y>>w>>h),"reverse arguments");
        auto& p=get(id);
        if(p.depth!=32||w<=0||h<=0)return "OK";
        touch_page(p);
        for(int64_t yy=std::max(y,0);yy<std::min(int64_t(p.h),int64_t(y)+h);++yy)
            for(int64_t xx=std::max(x,0);xx<std::min(int64_t(p.w),int64_t(x)+w);++xx){
                const auto at=(size_t(yy)*p.w+xx)*4;
                for(int c=0;c<3;++c)p.rgba[at+c]=uint8_t(255-p.rgba[at+c]);
            }
        return "OK";
    }
    if(op=="overlayfill"){
        int id,x,y,w,h;uint32_t color;
        require(bool(in>>id>>x>>y>>w>>h>>color),"overlay fill arguments");
        auto& p=get(id);if(p.depth!=32||w<=0||h<=0)return "OK";
        touch_page(p);
        for(int64_t yy=std::max(y,0);yy<std::min(int64_t(p.h),int64_t(y)+h);++yy)
            for(int64_t xx=std::max(x,0);xx<std::min(int64_t(p.w),int64_t(x)+w);++xx){
                const size_t at=(size_t(yy)*p.w+xx)*4;
                for(unsigned c=0;c<3;++c){
                    const unsigned a=p.rgba[at+c],b=(color>>(c*8))&255;
                    p.rgba[at+c]=uint8_t(a<128?(2*a*b/255):(2*(a+b-a*b/255)+1));
                }
            }
        return "OK";
    }
    if(op=="mosaic"){
        int source,sx,sy,w,h,dest,dx,dy,block;uint32_t seed;
        require(bool(in>>source>>sx>>sy>>w>>h>>dest>>dx>>dy>>block>>seed),"mosaic arguments");
        auto& s=get(source);auto& d=get(dest);
        require(block>0,"mosaic block size must be positive");
        if(s.depth!=32||d.depth!=32)return "OK "+std::to_string(seed);
        w=std::max(1,w);h=std::max(1,h);
        const int64_t left=std::max({int64_t(0),-int64_t(sx),-int64_t(dx)});
        const int64_t top=std::max({int64_t(0),-int64_t(sy),-int64_t(dy)});
        const int64_t right=std::min({int64_t(w),int64_t(s.w)-sx,int64_t(d.w)-dx});
        const int64_t bottom=std::min({int64_t(h),int64_t(s.h)-sy,int64_t(d.h)-dy});
        if(right<=left||bottom<=top)return "OK "+std::to_string(seed);
        touch_page(d);
        sx+=int(left);sy+=int(top);dx+=int(left);dy+=int(top);
        w=int(right-left);h=int(bottom-top);
        auto random=[&](){seed=seed*214013u+2531011u;return(seed>>16)&32767u;};
        for(int64_t bx=int64_t(dx)+(w%block)/2-block;bx<int64_t(dx)+w;bx+=block)
            for(int64_t by=int64_t(dy)+(h%block)/2-block;by<int64_t(dy)+h;by+=block){
                const int64_t x0=std::max<int64_t>(dx,bx),y0=std::max<int64_t>(dy,by);
                const int64_t x1=std::min<int64_t>(int64_t(dx)+w,bx+block);
                const int64_t y1=std::min<int64_t>(int64_t(dy)+h,by+block);
                if(x1<=x0||y1<=y0)continue;
                unsigned average[3]={0,0,0};
                for(int sample=0;sample<3;++sample){
                    const auto yy=sy+(y0-dy)+random()%unsigned(y1-y0);
                    const auto xx=sx+(x0-dx)+random()%unsigned(x1-x0);
                    const size_t at=(size_t(yy)*s.w+size_t(xx))*4;
                    for(int c=0;c<3;++c)average[c]+=s.rgba[at+c];
                }
                for(int64_t yy=y0;yy<y1;++yy)for(int64_t xx=x0;xx<x1;++xx){
                    const size_t at=(size_t(yy)*d.w+size_t(xx))*4;
                    for(int c=0;c<3;++c)d.rgba[at+c]=uint8_t(average[c]/3);
                }
            }
        return "OK "+std::to_string(seed);
    }
    if(op=="revmulcopy"||op=="mulcopy"){
        int source,sx,sy,w,h,dest,dx,dy;
        require(bool(in>>source>>sx>>sy>>w>>h>>dest>>dx>>dy),"revmulcopy arguments");
        auto& s=get(source);auto& d=get(dest);
        if(s.depth!=8||d.depth!=8||w<=0||h<=0)return "OK";
        const int64_t left=std::max({int64_t(0),-int64_t(sx),-int64_t(dx)});
        const int64_t top=std::max({int64_t(0),-int64_t(sy),-int64_t(dy)});
        const int64_t right=std::min({int64_t(w),int64_t(s.w)-sx,int64_t(d.w)-dx});
        const int64_t bottom=std::min({int64_t(h),int64_t(s.h)-sy,int64_t(d.h)-dy});
        if(left<right&&top<bottom)touch_page(d);
        // Original 0x47D090 walks live source/destination bytes in row order.
        for(int64_t y=top;y<bottom;++y)for(int64_t x=left;x<right;++x){
            const size_t from=(size_t(sy+y)*s.w+sx+x)*4,to=(size_t(dy+y)*d.w+dx+x)*4;
            const uint8_t value=op=="mulcopy"?uint8_t((unsigned(s.rgba[from])+1)*d.rgba[to]>>8):
                uint8_t(255-((255-d.rgba[to])*(256-s.rgba[from])>>8));
            d.rgba[to]=d.rgba[to+1]=d.rgba[to+2]=value;
        }
        return "OK";
    }
    if(op=="copy" || op=="extcopy"){
        ComposeTimer timer;
        int source,sx,sy,w,h,dest,dx,dy;
        require(bool(in>>source>>sx>>sy>>w>>h>>dest>>dx>>dy),"copy arguments");
        int anti=0,color_bytes=4,indexed_extcopy=1;
        if(op=="extcopy"){
            in>>anti;
            if(in>>color_bytes)require(bool(in>>indexed_extcopy),"extcopy storage profile");
            require((color_bytes==3||color_bytes==4)&&(indexed_extcopy==0||indexed_extcopy==1),
                "extcopy storage profile invalid");
        }
        require(anti>=0 && anti<=255,"transparency out of range");
        if(w<=0||h<=0)return "OK";
        Page& s=get(source);Page& d=get(dest);
        if(op=="extcopy"&&!indexed_extcopy&&d.depth==8)return "OK";
        const int64_t left=std::max({int64_t(0),-int64_t(sx),-int64_t(dx)});
        const int64_t top=std::max({int64_t(0),-int64_t(sy),-int64_t(dy)});
        const int64_t right=std::min({int64_t(w),int64_t(s.w)-sx,int64_t(d.w)-dx});
        const int64_t bottom=std::min({int64_t(h),int64_t(s.h)-sy,int64_t(d.h)-dy});
        if(right>left && bottom>top){
            const size_t row_bytes=size_t(right-left)*4;
            const bool copying=op=="copy";
            // Original 0x47DB50 expands indexed pixels through their palette;
            // 0x47D970 takes the red channel when copying RGB to an 8-bit page.
            // Extended RGB -> indexed is rejected by the original wrapper.
            if(s.depth!=d.depth){
                if(!copying&&d.depth==8)return "OK";
                touch_page(d);
                for(int64_t yy=top;yy<bottom;++yy)for(int64_t xx=left;xx<right;++xx){
                    const size_t from=(size_t(sy+yy)*s.w+size_t(sx+xx))*4;
                    const size_t to=(size_t(dy+yy)*d.w+size_t(dx+xx))*4;
                    if(d.depth==8){
                        d.rgba[to]=d.rgba[to+1]=d.rgba[to+2]=s.rgba[from];
                    }else{
                        const uint32_t color=s.palette[s.rgba[from]];
                        for(int c=0;c<3;++c){
                            const unsigned value=(color>>((2-c)*8))&255;
                            // Palette extcopy uses two separately truncated
                            // lookup tables, unlike the packed RGB row blend.
                            d.rgba[to+c]=copying?uint8_t(value):uint8_t(
                                ((unsigned(d.rgba[to+c])*(anti+1))>>8)+
                                ((value*(256-anti))>>8));
                        }
                    }
                }
                return "OK";
            }
            const bool masked=s.alpha||s.antidata;
            touch_page(d);
            if(masked&&d.antidata)touch_page(get(d.antidata));
            if(!copying){
                const int64_t span=right-left,rows=bottom-top;
                if(masked){
                    const Page* source_mask=loop_mask(s);
                    Page* target_mask=loop_mask(d);
                    // Masked RGB kernels walk live pixels left-to-right,
                    // top-to-bottom. The reverse-alpha union is a separate
                    // pass after every color row, even for overlapping pages.
#ifndef MAJIRO_PIXELS_DISABLE_C3
                    if(color_bytes==4&&source!=dest&&s.antidata!=dest&&
                       d.antidata!=source&&s.antidata!=0&&source_mask){
                        for(int64_t yy=top;yy<bottom;++yy){
                            const size_t from=(size_t(sy+yy)*s.w+size_t(sx+left))*4;
                            const size_t to=(size_t(dy+yy)*d.w+size_t(dx+left))*4;
                            majiro::raster::blend_extcopy_masked_4ch(
                                d.rgba.data()+to,s.rgba.data()+from,
                                source_mask->rgba.data()+from,size_t(span),unsigned(anti));
                        }
                    }else
#endif
                    for(int64_t yy=top;yy<bottom;++yy)for(int64_t xx=left;xx<right;++xx){
                        const size_t from=(size_t(sy+yy)*s.w+size_t(sx+xx))*4;
                        const size_t to=(size_t(dy+yy)*d.w+size_t(dx+xx))*4;
                        const int transparency=255-alpha_at(s,source_mask,from/4)+anti;
                        if(transparency>=255||((color_bytes==3||anti>0)&&transparency>=254))continue;
                        const bool direct=transparency<=(color_bytes==3?1:0);
                        for(int c=0;c<color_bytes;++c)
                            d.rgba[to+c]=direct?s.rgba[from+c]:uint8_t(
                                (unsigned(d.rgba[to+c])*(transparency+1)+
                                 unsigned(s.rgba[from+c])*(256-transparency))>>8);
                    }
                    if(d.antidata)for(int64_t yy=top;yy<bottom;++yy)for(int64_t xx=left;xx<right;++xx){
                        const size_t from=(size_t(sy+yy)*s.w+size_t(sx+xx))*4;
                        const size_t to=(size_t(dy+yy)*d.w+size_t(dx+xx))*4;
                        auto& target=target_mask?*target_mask:get(d.antidata);
                        const unsigned mask=255-alpha_at(s,source_mask,from/4);
                        const auto value=uint8_t(unsigned(target.rgba[to])*(mask+1)>>8);
                        target.rgba[to]=target.rgba[to+1]=target.rgba[to+2]=value;
                    }
                }else{
                    if(source!=dest){
                        // Distinct buffers cannot observe traversal order.
                        // Avoid byte-view division and scratch allocation.
                        const int channels=s.depth==8?3:color_bytes;
                        for(int64_t yy=top;yy<bottom;++yy){
                            size_t from=(size_t(sy+yy)*s.w+size_t(sx+left))*4;
                            size_t to=(size_t(dy+yy)*d.w+size_t(dx+left))*4;
                            if(channels==4){
                                if(anti==0)std::memcpy(d.rgba.data()+to,s.rgba.data()+from,row_bytes);
                                else if(anti<255)majiro::raster::blend_constant(
                                    d.rgba.data()+to,s.rgba.data()+from,row_bytes,unsigned(anti));
                                continue;
                            }
                            for(int64_t xx=left;xx<right;++xx,from+=4,to+=4)
                                for(int c=0;c<channels;++c)d.rgba[to+c]=uint8_t(
                                    (unsigned(d.rgba[to+c])*(anti+1)+
                                     unsigned(s.rgba[from+c])*(256-anti))>>8);
                        }
                        return "OK";
                    }
                    // Original uniform-alpha MMX kernel handles the 1/2-byte
                    // prefix forward, then four-byte blocks backward. BGR24
                    // blocks cross pixel boundaries; map that byte view onto
                    // RGBA storage instead of freezing the source rectangle.
                    const int bytes=s.depth==8?1:color_bytes;
                    const int64_t length=span*bytes,prefix=length%4;
                    for(int64_t row=0;row<rows;++row){
                        const int64_t yy=sy>dy?top+row:bottom-1-row;
                        const size_t from=(size_t(sy+yy)*s.w+size_t(sx+left))*4;
                        const size_t to=(size_t(dy+yy)*d.w+size_t(dx+left))*4;
                        auto at=[&](size_t start,int64_t offset){
                            const int channel=bytes==1?0:offset%bytes==3?3:2-int(offset%bytes);
                            return start+size_t(offset/bytes)*4+channel;
                        };
                        auto block=[&](int64_t offset,int count){
                            uint8_t values[4]{};
                            for(int i=0;i<count;++i)values[i]=uint8_t(
                                (unsigned(d.rgba[at(to,offset+i)])*(anti+1)+
                                 unsigned(s.rgba[at(from,offset+i)])*(256-anti))>>8);
                            for(int i=0;i<count;++i){
                                const size_t target=at(to,offset+i);
                                d.rgba[target]=values[i];
                                if(bytes==1)d.rgba[target+1]=d.rgba[target+2]=values[i];
                            }
                        };
                        for(int64_t i=0;i<prefix;++i)block(i,1);
                        for(int64_t i=length-4;i>=prefix;i-=4)block(i,4);
                    }
                }
                return "OK";
            }
            if(!masked){
                // A direction-aware row memmove gives the same original
                // copy pixels without a full-frame scratch and unused mask.
                for(int64_t row=0;row<bottom-top;++row){
                    const int64_t y=source==dest&&dy>sy?bottom-1-row:top+row;
                    std::memmove(d.rgba.data()+(size_t(int64_t(dy)+y)*d.w+size_t(int64_t(dx)+left))*4,
                        s.rgba.data()+(size_t(int64_t(sy)+y)*s.w+size_t(int64_t(sx)+left))*4,row_bytes);
                }
                return "OK";
            }
            // Independent color/alpha buffers cannot observe copy traversal.
            // Copy the row directly and flatten alpha in place; only aliases
            // need the original frozen rectangle and frozen-mask allocation.
            if(source!=dest&&s.antidata!=dest&&d.antidata!=source&&
               (!s.antidata||s.antidata!=d.antidata)){
                const auto* source_mask=s.antidata?&get(s.antidata):nullptr;
                auto* target_mask=d.antidata?&get(d.antidata):nullptr;
                for(int64_t y=top;y<bottom;++y){
                    const size_t from=(size_t(int64_t(sy)+y)*s.w+size_t(int64_t(sx)+left))*4;
                    const size_t to=(size_t(int64_t(dy)+y)*d.w+size_t(int64_t(dx)+left))*4;
                    std::memcpy(d.rgba.data()+to,s.rgba.data()+from,row_bytes);
                    if(source_mask||target_mask)for(size_t x=0;x<size_t(right-left);++x){
                        const uint8_t alpha=source_mask?uint8_t(255-source_mask->rgba[from+x*4]):s.rgba[from+x*4+3];
                        if(source_mask)d.rgba[to+x*4+3]=alpha;
                        if(target_mask){const auto anti=uint8_t(255-alpha);
                            auto* pixel=target_mask->rgba.data()+to+x*4;
                            pixel[0]=pixel[1]=pixel[2]=anti;}
                    }
                }
                return "OK";
            }
            std::vector<uint8_t> frozen(row_bytes*size_t(bottom-top));
            std::vector<uint8_t> frozen_mask(d.antidata?size_t(right-left)*size_t(bottom-top):0);
            const Page* source_mask=loop_mask(s);
            Page* target_mask=loop_mask(d);
            for(int64_t y=top;y<bottom;++y) {
                std::memcpy(frozen.data()+size_t(y-top)*row_bytes,
                    s.rgba.data()+(size_t(int64_t(sy)+y)*s.w+size_t(int64_t(sx)+left))*4,row_bytes);
                if(masked)for(int64_t x=left;x<right;++x){
                    const auto alpha=alpha_at(s,source_mask,size_t(int64_t(sy)+y)*s.w+size_t(int64_t(sx)+x));
                    if(d.antidata)frozen_mask[size_t(y-top)*size_t(right-left)+size_t(x-left)]=uint8_t(255-alpha);
                    frozen[size_t(y-top)*row_bytes+size_t(x-left)*4+3]=alpha;
                }
            }
            for(int64_t y=top;y<bottom;++y) {
                auto* destination=d.rgba.data()+(size_t(int64_t(dy)+y)*d.w+size_t(int64_t(dx)+left))*4;
                const auto* from=frozen.data()+size_t(y-top)*row_bytes;
                std::memcpy(destination,from,row_bytes);
                // Original grp_copy copies an associated mask only when
                // both pages have one. An ordinary RGB caption/button
                // strip must retain the destination's existing silhouette.
                if(d.antidata&&masked)for(int64_t x=left;x<right;++x){
                    const size_t pixel=size_t(int64_t(dy)+y)*d.w+size_t(int64_t(dx)+x);
                    auto& mask=target_mask?*target_mask:get(d.antidata);
                    const uint8_t value=frozen_mask[size_t(y-top)*size_t(right-left)+size_t(x-left)];
                    mask.rgba[pixel*4]=mask.rgba[pixel*4+1]=mask.rgba[pixel*4+2]=value;
                }
            }
        }return "OK";
    }
    if(op=="fill"||op=="extfill"||op=="mulfill"){ComposeTimer timer;int id,x,y,w,h;uint32_t color;
        require(bool(in>>id>>x>>y>>w>>h>>color),"fill arguments");
        int amount=255;if(op=="extfill")require(bool(in>>amount),"extended fill amount");
        amount=std::clamp(amount,0,255);
        if(w<=0||h<=0)return "OK";
        Page& p=get(id);
        const bool multiply=op=="mulfill";
        const uint8_t value[4]={uint8_t(color),
            p.depth==8?uint8_t(color):uint8_t(color>>8),
            p.depth==8?uint8_t(color):uint8_t(color>>16),255};
        const int64_t right=std::min(int64_t(p.w),int64_t(x)+w);
        const int64_t bottom=std::min(int64_t(p.h),int64_t(y)+h);
        if(op=="fill"){
            const int64_t left=std::max(x,0),top=std::max(y,0);
            if(left>=right||top>=bottom)return "OK";
            touch_page(p);
            uint32_t packed;std::memcpy(&packed,value,4);
            for(int64_t yy=top;yy<bottom;++yy)
                std::fill_n(reinterpret_cast<uint32_t*>(p.rgba.data())+size_t(yy)*p.w+left,
                    size_t(right-left),packed);
            return "OK";
        }
        if(std::max(y,0)<bottom&&std::max(x,0)<right)touch_page(p);
        for(int64_t yy=std::max(y,0);yy<bottom;++yy)
            for(int64_t xx=std::max(x,0);xx<right;++xx){
                auto at=(size_t(yy)*p.w+size_t(xx))*4;
                for(int c=0;c<4;++c){
                    if(multiply){
                        if(c<3)p.rgba[at+c]=uint8_t((p.rgba[at+c]*(value[c]+1))>>8);
                    }else {
                        // grp_extboxfill uses reverse alpha, like extcopy.
                        // Original kernels weight old*(anti+1) and fill*(256-anti):
                        // anti=255 preserves the existing color/mask exactly.
                        p.rgba[at+c]=uint8_t(
                            (p.rgba[at+c]*(amount+1)+value[c]*(256-amount))>>8);
                    }
                }
            }return "OK";
    }
    if(op=="pixel"){int id,x,y;require(bool(in>>id>>x>>y),"pixel arguments");Page& p=get(id);
        require(x>=0 && y>=0 && x<p.w && y<p.h,"pixel bounds");
        size_t at=(size_t(y)*p.w+x)*4;std::ostringstream out;out<<"OK";
        for(int c=0;c<3;++c)out<<' '<<int(p.rgba[at+c]);
        out<<' '<<int(alpha_at(p,at/4));return out.str();
    }
    if(op=="set"||op=="get"){
        int id,x,y;require(bool(in>>id>>x>>y),"point arguments");Page& p=get(id);
        uint32_t color=0;if(op=="set")require(bool(in>>color),"point color");
        if(x<0||y<0||x>=p.w||y>=p.h)return op=="get"?"OK -1":"OK";
        const size_t at=(size_t(y)*p.w+x)*4;
        if(op=="get")return "OK "+std::to_string(p.depth==8?p.rgba[at]:
            uint32_t(p.rgba[at])+(uint32_t(p.rgba[at+1])<<8)+(uint32_t(p.rgba[at+2])<<16));
        p.rgba[at]=uint8_t(color);p.rgba[at+1]=p.depth==8?uint8_t(color):uint8_t(color>>8);
        p.rgba[at+2]=p.depth==8?uint8_t(color):uint8_t(color>>16);p.rgba[at+3]=255;
        touch_page(p);
        return "OK";
    }
    if(op=="projquad"){
        ComposeTimer timer;
        int source,dest,w,h,scale,left,top,right,bottom;uint32_t color;std::array<float,12> points;
        require(bool(in>>source>>dest>>w>>h>>scale>>color>>left>>top>>right>>bottom),"projected quad arguments");
        for(auto& value:points)require(bool(in>>value),"projected quad vertices");
        const auto& s=get(source);auto& d=get(dest);
        require(s.depth==32&&d.depth==32&&w>0&&h>0&&w<=s.w&&h<=s.h,"projected quad source bounds");
        std::vector<uint32_t> texture(size_t(w)*h);
        const Page* source_mask=loop_mask(s);
        for(int y=0;y<h;++y)for(int x=0;x<w;++x){const auto at=(size_t(y)*s.w+x)*4;
            texture[size_t(y)*w+x]=s.rgba[at]|uint32_t(s.rgba[at+1])<<8|uint32_t(s.rgba[at+2])<<16|uint32_t(alpha_at(s,source_mask,at/4))<<24;}
        touch_page(d);
        majiro::psp::projected_quad(d.rgba,d.w,d.h,texture,w,h,points,color,left,top,right,bottom,scale);
        return "OK";
    }
    if(op=="textrun"){
        ComposeTimer timer;
        int white,black,dest,visible,dx,dy,scale;
        require(bool(in>>white>>black>>dest>>visible>>dx>>dy>>scale)&&scale>=1&&scale<=4,"text run arguments");
        std::string text;std::getline(in,text);std::getline(in,text,'\0');
        struct Glyph{int slot,x,y;};
        static std::map<std::string,std::vector<Glyph>> programs;
        require(text.size()%14==0&&text.size()<=14u*8192,"packed text size");
        auto found=programs.find(text);
        if(found==programs.end()){
            std::vector<Glyph> glyphs;
            for(size_t n=0;n<text.size();n+=14){
                char field[6];
                auto number=[&](size_t offset,size_t width){std::memcpy(field,text.data()+n+offset,width);field[width]='\0';return std::atoi(field);};
                const int slot=number(0,4);
                require(slot>=0&&slot<8192,"packed text slot");
                glyphs.push_back({slot,number(4,5),number(9,5)});
            }
            if(programs.size()>=64)programs.erase(programs.begin());
            found=programs.emplace(text,std::move(glyphs)).first;
        }
        auto& destination=get(dest);
        require(white!=dest&&black!=dest,"text atlas aliases destination");
        constexpr int offsets[9][2]={{-1,-1},{0,-1},{1,-1},{-1,0},{1,0},{-1,1},{0,1},{1,1},{0,0}};
        const int count=std::min(std::max(visible,0),int(found->second.size()));
        if(count==0)return "OK 0";
        const auto& white_page=get(white);const auto& black_page=get(black);
        for(int n=0;n<count;++n){const auto& glyph=found->second[n];
            for(int pass=0;pass<9;++pass)composite(destination,pass==8?white_page:black_page,
                glyph.slot%64*16*scale,glyph.slot/64*16*scale,16*scale,16*scale,
                double(int64_t(glyph.x)+dx+offsets[pass][0])*scale,double(int64_t(glyph.y)+dy+offsets[pass][1])*scale,
                1,1,0,0,false);
        }
        return "OK "+std::to_string(count);
    }
    if(op=="filltri"){
        ComposeTimer timer;
        int dest,scale,additive;
        uint32_t color;
        std::array<TriangleVertex,3> vertices;
        require(bool(in>>dest>>scale),"triangle destination/scale");
        for(auto& vertex:vertices)require(bool(in>>vertex.x>>vertex.y>>vertex.alpha),"triangle vertex");
        require(bool(in>>color>>additive)&&scale>=1&&scale<=4&&(additive==0||additive==1),"triangle arguments");
        auto& destination=get(dest);require(destination.depth==32,"triangle destination depth");
        auto* mask=destination.antidata?&get(destination.antidata):nullptr;
        raster_triangle(destination,mask,scale,color,additive!=0,vertices);
        return "OK";
    }
    if(op=="blitmod"){
        ComposeTimer timer;
        int dest,source,dx,dy,w,h;uint32_t color;
        require(bool(in>>dest>>source>>dx>>dy>>w>>h>>color),"modulated blit arguments");
        std::optional<Page> snapshot;
        const auto& s=blit_source(source,dest,snapshot);auto& d=get(dest);
        require(s.depth==32&&d.depth==32&&w>=0&&h>=0&&w<=s.w&&h<=s.h,"modulated blit bounds");
        const int64_t left=std::max(int64_t(0),-int64_t(dx)),top=std::max(int64_t(0),-int64_t(dy));
        const int64_t right=std::min(int64_t(w),int64_t(d.w)-dx),bottom=std::min(int64_t(h),int64_t(d.h)-dy);
        if(left>=right||top>=bottom)return "OK";
        const Page* source_mask=s.antidata?&get(s.antidata):nullptr;
        Page* mask=d.antidata?&get(d.antidata):nullptr;
        touch_page(d);
        if(mask)touch_page(*mask);
        if(!mask&&source_mask!=&d){
            for(int64_t y=top;y<bottom;++y){
                const size_t from=(size_t(y)*s.w+left)*4,to=(size_t(y+dy)*d.w+left+dx)*4;
                if(source_mask)majiro::raster::modulated_blit<true>(d.rgba.data()+to,s.rgba.data()+from,
                    source_mask->rgba.data()+from,size_t(right-left),color);
                else majiro::raster::modulated_blit<false>(d.rgba.data()+to,s.rgba.data()+from,
                    nullptr,size_t(right-left),color);
            }
            return "OK";
        }
        const unsigned color_gain[4]={((color)&255u)+1,((color>>8)&255u)+1,
            ((color>>16)&255u)+1,((color>>24)&255u)+1};
        for(int64_t y=top;y<bottom;++y)for(int64_t x=left;x<right;++x){
            const size_t from=(size_t(y)*s.w+x)*4,to=(size_t(y+dy)*d.w+x+dx)*4;
            const unsigned source_alpha=glyph_source_alpha(s,source_mask,from/4);
            const unsigned anti=255-(source_alpha*color_gain[0]>>8);
            if(anti==255)continue;
            for(int c=0;c<4;++c){
                const unsigned value=c<3?unsigned(s.rgba[from+c])*color_gain[c+1]>>8:source_alpha;
                d.rgba[to+c]=anti?uint8_t((unsigned(d.rgba[to+c])*(anti+1)+value*(256-anti))>>8):uint8_t(value);
            }
            if(mask){const auto value=uint8_t(unsigned(mask->rgba[to])*(anti+1)>>8);
                mask->rgba[to]=mask->rgba[to+1]=mask->rgba[to+2]=value;}
        }
        return "OK";
    }
    if(op=="glyph9"){
        ComposeTimer timer;
        int dest,white,black,slot,dx,dy,alpha,scale;uint32_t color;
        require(bool(in>>dest>>white>>black>>slot>>dx>>dy>>color>>alpha>>scale),"glyph batch arguments");
        raster_glyph9(dest,white,black,slot,dx,dy,color,alpha,scale);
        return "OK";
    }
    if(op=="smoothframe"){
        ComposeTimer timer;
        int source,sx,sy,nx,ny,w,h,dest,anti;
        require(bool(in>>source>>sx>>sy>>nx>>ny>>w>>h>>dest>>anti),"smooth frame arguments");
        std::optional<Page> snapshot;
        const Page& s=blit_source(source,dest,snapshot);auto& d=get(dest);
        require(s.depth==32&&d.depth==32&&w==d.w&&h==d.h&&anti>=0&&anti<=255,"smooth frame format");
        require(sx>=0&&sy>=0&&nx>=0&&ny>=0&&int64_t(sx)+w<=s.w&&int64_t(nx)+w<=s.w&&
            int64_t(sy)+h<=s.h&&int64_t(ny)+h<=s.h,"smooth animation frame outside page");
        Page* out=d.antidata?&get(d.antidata):nullptr;
        const Page* source_mask=loop_mask(s);
        touch_page(d);
        if(out)touch_page(*out);
        if(anti==255){
            for(int y=0;y<h;++y){
                const size_t from=(size_t(sy+y)*s.w+sx)*4,to=size_t(y)*w*4;
                std::memcpy(d.rgba.data()+to,s.rgba.data()+from,size_t(w)*4);
                if(out)for(int x=0;x<w;++x){
                    const size_t pixel=(size_t(sy+y)*s.w+sx+x),at=(size_t(y)*w+x)*4;
                    out->rgba[at]=out->rgba[at+1]=out->rgba[at+2]=uint8_t(255-alpha_at(s,source_mask,pixel));
                }
            }
            return "OK";
        }
        if(!out){
            for(int y=0;y<h;++y){
                const size_t from=(size_t(sy+y)*s.w+sx)*4,next=(size_t(ny+y)*s.w+nx)*4;
                majiro::raster::interpolate_frames(d.rgba.data()+size_t(y)*w*4,
                    s.rgba.data()+from,s.rgba.data()+next,size_t(w)*4,unsigned(anti));
            }
            return "OK";
        }
        if(source_mask!=out){
            for(int y=0;y<h;++y){
                const size_t from=(size_t(sy+y)*s.w+sx)*4,next=(size_t(ny+y)*s.w+nx)*4;
                const size_t to=size_t(y)*w*4;
                majiro::raster::interpolate_frames(d.rgba.data()+to,
                    s.rgba.data()+from,s.rgba.data()+next,size_t(w)*4,unsigned(anti));
                if(source_mask)majiro::raster::interpolate_mask_rgb<true>(out->rgba.data()+to,
                    source_mask->rgba.data()+from,source_mask->rgba.data()+next,size_t(w),unsigned(anti));
                else majiro::raster::interpolate_mask_rgb<false>(out->rgba.data()+to,
                    s.rgba.data()+from,s.rgba.data()+next,size_t(w),unsigned(anti));
            }
            return "OK";
        }
        for(int y=0;y<h;++y)for(int x=0;x<w;++x){
            const size_t from=(size_t(sy+y)*s.w+sx+x)*4,next=(size_t(ny+y)*s.w+nx+x)*4;
            const size_t to=(size_t(y)*w+x)*4;
            for(int c=0;c<4;++c)d.rgba[to+c]=uint8_t((s.rgba[from+c]*(anti+1)+s.rgba[next+c]*(256-anti))>>8);
            if(out){
                const auto a=255-alpha_at(s,source_mask,from/4),b=255-alpha_at(s,source_mask,next/4);
                const auto value=(a*(anti+1)+b*(256-anti))>>8;
                out->rgba[to]=out->rgba[to+1]=out->rgba[to+2]=uint8_t(value);}
        }
        return "OK";
    }
    if(op=="thumbrect"){
        int source,sx,sy,w,h,dest,dx,dy,dw,dh;
        require(bool(in>>source>>sx>>sy>>w>>h>>dest>>dx>>dy>>dw>>dh),"thumbnail rectangle arguments");
        std::optional<Page> snapshot;
        const Page& frozen=blit_source(source,dest,snapshot);auto& output=get(dest);
        if(frozen.depth!=32||output.depth!=32)return "OK";
        require(w>0&&h>0&&dw>0&&dh>0&&dw<=32768&&dh<=32768,"thumbnail dimensions");
        require(sx>=0&&sy>=0&&int64_t(sx)+w<=frozen.w&&int64_t(sy)+h<=frozen.h,
            "thumbnail source rectangle outside page");
        const int cw=w/dw,ch=h/dh;
        const int offsets[4][2]={{cw/5,ch/5},{2*cw/5,3*ch/5},{3*cw/5,4*ch/5},{4*cw/5,2*ch/5}};
        Page* target_mask=loop_mask(output);
        touch_page(output);
        if(output.antidata)touch_page(target_mask?*target_mask:get(output.antidata));
        for(int64_t y=std::max(int64_t(0),-int64_t(dy));y<std::min<int64_t>(dh,int64_t(output.h)-dy);++y)
            for(int64_t x=std::max(int64_t(0),-int64_t(dx));x<std::min<int64_t>(dw,int64_t(output.w)-dx);++x){
                const int px=sx+int(int64_t(w)*x/dw),py=sy+int(int64_t(h)*y/dh);
                const size_t to=(size_t(y+dy)*output.w+size_t(x+dx))*4;
                for(int c=0;c<3;++c){
                    int total=0;
                    for(const auto& shift:offsets)
                        total+=frozen.rgba[(size_t(py+shift[1])*frozen.w+size_t(px+shift[0]))*4+c];
                    output.rgba[to+c]=uint8_t(total/4);
                }
                if(output.antidata){auto& mask=target_mask?*target_mask:get(output.antidata);
                    mask.rgba[to]=mask.rgba[to+1]=mask.rgba[to+2]=0;}
            }
        return "OK";
    }
    if(op=="tablecopy"||op=="fadetablecopy"){
        ComposeTimer timer;
        int source,sx,sy,w,h,dest,dx,dy,control;
        require(bool(in>>source>>sx>>sy>>w>>h>>dest>>dx>>dy>>control),"table copy arguments");
        auto& s=get(source);auto& d=get(dest);
        // The control page is read-only except when it aliases the output's
        // reverse-alpha plane. Freeze only that overlapping case.
        std::optional<Page> mask_snapshot;
        if(control==dest||control==d.antidata)mask_snapshot=get(control);
        const Page& mask=mask_snapshot?*mask_snapshot:get(control);
        require(s.depth==32&&d.depth==32&&mask.depth==8,"table copy depth");
        require(mask.w==s.w&&mask.h==s.h,"table copy mask dimensions");
        std::array<uint8_t,256> table{};
        if(op=="fadetablecopy"){
            int frame,duration,hard,invert;
            require(bool(in>>frame>>duration>>hard>>invert)&&duration>0&&frame>=0&&frame<=duration&&
                (hard==0||hard==1)&&(invert==0||invert==1),"fade table parameters");
            const int progress=int(int64_t(frame)*(hard?256:512)/duration)+(hard?256:0);
            for(int n=0;n<256;++n){const int level=std::max(512-progress-(n^(invert?255:0)),0);
                table[n]=uint8_t(255-(level>(hard?0:255)?255:level));}
        }else for(auto& value:table){uint32_t bits;require(bool(in>>bits),"table copy lookup");
            int64_t signed_value=bits<0x80000000u?bits:int64_t(bits)-0x100000000ll;
            value=uint8_t(std::clamp<int64_t>(signed_value,0,255));}
        const int64_t left=std::max({int64_t(0),-int64_t(sx),-int64_t(dx)});
        const int64_t top=std::max({int64_t(0),-int64_t(sy),-int64_t(dy)});
        const int64_t right=std::min({int64_t(w),int64_t(s.w)-sx,int64_t(d.w)-dx});
        const int64_t bottom=std::min({int64_t(h),int64_t(s.h)-sy,int64_t(d.h)-dy});
        if(left>=right||top>=bottom)return "OK";
        // Keep live source traversal, as the original row blender does.
        Page* destination_mask=d.antidata?&get(d.antidata):nullptr;
        touch_page(d);
        if(destination_mask)touch_page(*destination_mask);
#ifndef MAJIRO_PIXELS_DISABLE_C5
        if(source!=dest&&!destination_mask&&control!=dest){
            const size_t count=size_t(right-left);
            for(int64_t y=top;y<bottom;++y){
                const size_t from=(size_t(sy+y)*s.w+sx+left)*4;
                const size_t to=(size_t(dy+y)*d.w+dx+left)*4;
                majiro::raster::blend_table(d.rgba.data()+to,s.rgba.data()+from,
                    mask.rgba.data()+from,count,table.data());
            }
        }else if(source!=dest)for(int64_t y=top;y<bottom;++y){
            int64_t x=left;
            while(x<right){
                const size_t from=(size_t(sy+y)*s.w+sx+x)*4;
                const unsigned anti=table[mask.rgba[from]];
                int64_t end=x+1;
                while(end<right&&table[mask.rgba[(size_t(sy+y)*s.w+sx+end)*4]]==anti)++end;
                const size_t to=(size_t(dy+y)*d.w+dx+x)*4,count=size_t(end-x);
                if(anti!=255){
                    if(anti==0)std::memcpy(d.rgba.data()+to,s.rgba.data()+from,count*4);
                    else majiro::raster::blend_constant(d.rgba.data()+to,s.rgba.data()+from,count*4,anti);
                    if(destination_mask)for(size_t n=0;n<count;++n){
                        const size_t at=to+n*4;const unsigned previous=destination_mask->rgba[at];
                        const auto value=uint8_t((previous*(anti+1))>>8);
                        destination_mask->rgba[at]=destination_mask->rgba[at+1]=destination_mask->rgba[at+2]=value;
                    }
                }
                x=end;
            }
        }else
#endif
        for(int64_t y=top;y<bottom;++y)for(int64_t x=left;x<right;++x){
            const size_t from=(size_t(sy+y)*s.w+sx+x)*4,to=(size_t(dy+y)*d.w+dx+x)*4;
            const unsigned anti=table[mask.rgba[from]];
            if(anti==255)continue;
            if(anti==0)std::memcpy(d.rgba.data()+to,s.rgba.data()+from,4);
            else for(int c=0;c<4;++c)
                d.rgba[to+c]=uint8_t((d.rgba[to+c]*(anti+1)+s.rgba[from+c]*(256-anti))>>8);
            if(destination_mask){const unsigned previous=destination_mask->rgba[to];
                const auto value=uint8_t((previous*(anti+1))>>8);
                destination_mask->rgba[to]=destination_mask->rgba[to+1]=destination_mask->rgba[to+2]=value;}
        }
        return "OK";
    }
    if(op=="fuchidori"){
        int source,dest,control,dx,dy;
        require(bool(in>>source>>dest>>control>>dx>>dy),"fuchidori arguments");
        auto& s=get(source);auto& d=get(dest);auto& mask=get(control);
        require(s.depth==32&&d.depth==32&&mask.depth==8,"fuchidori depth");
        std::array<uint32_t,256> table{};
        for(auto& value:table)require(bool(in>>value),"fuchidori lookup");
        const int64_t width=std::min(s.w,mask.w),height=std::min(s.h,mask.h);
        const bool alpha=s.antidata&&d.antidata;
        Page* source_mask=alpha?loop_mask(s):nullptr;
        Page* destination_mask=alpha?loop_mask(d):nullptr;
        touch_page(d);
        if(alpha)touch_page(destination_mask?*destination_mask:get(d.antidata));
        for(int64_t y=std::max(int64_t(0),-int64_t(dy));y<std::min<int64_t>(height,int64_t(d.h)-dy);++y)
            for(int64_t x=std::max(int64_t(0),-int64_t(dx));x<std::min<int64_t>(width,int64_t(d.w)-dx);++x){
                const size_t from=(size_t(y)*s.w+x)*4,to=(size_t(y+dy)*d.w+size_t(x+dx))*4;
                const uint32_t entry=table[mask.rgba[(size_t(y)*mask.w+x)*4]];
                const unsigned code=entry>>24,group=code&0xc0,sub=code&0x30,amount=code&15;
                bool source_alpha=false;
                if(code==0){for(int c=0;c<4;++c)d.rgba[to+c]=s.rgba[from+c];source_alpha=true;}
                else if(code==128||group==128){
                    for(int c=0;c<3;++c)d.rgba[to+c]=uint8_t(entry>>((2-c)*8));
                    if(alpha){
                        auto& a=source_mask?*source_mask:get(s.antidata);
                        auto& b=destination_mask?*destination_mask:get(d.antidata);
                        const auto value=code==128?uint8_t(unsigned(a.rgba[from])*b.rgba[to]>>8):
                            std::min({a.rgba[from],b.rgba[to],uint8_t(amount*17)});
                        b.rgba[to]=b.rgba[to+1]=b.rgba[to+2]=value;}
                }else if(group==0||group==64){
                    for(int c=0;c<3;++c){
                        const int base=group==0?s.rgba[from+c]:d.rgba[to+c];
                        const int color=(entry>>((2-c)*8))&255;
                        if(sub==16)d.rgba[to+c]=uint8_t(std::min(255,base+color));
                        else if(sub==32)d.rgba[to+c]=uint8_t(std::max(0,base-color));
                        else if(sub==0&&group==0)
                            d.rgba[to+c]=uint8_t((s.rgba[from+c]*(15-amount)+d.rgba[to+c]*amount)/15);
                    }
                    source_alpha=group==0&&sub!=48;
                }
                if(alpha&&source_alpha){
                    auto& a=source_mask?*source_mask:get(s.antidata);
                    auto& b=destination_mask?*destination_mask:get(d.antidata);
                    b.rgba[to]=b.rgba[to+1]=b.rgba[to+2]=a.rgba[from];}
            }
        return "OK";
    }
    if(op=="cachebmp"){
        int id;require(bool(in>>id),"cache bitmap page");const auto& p=get(id);
        require(p.depth==32,"cache bitmap requires a color page");
        const uint32_t stride=uint32_t((p.w*3+3)&~3),bytes=stride*uint32_t(p.h),size=54+bytes;
        std::vector<uint8_t> data(size,0);
        auto u16=[&](size_t at,uint16_t value){data[at]=uint8_t(value);data[at+1]=uint8_t(value>>8);};
        auto u32=[&](size_t at,uint32_t value){for(int i=0;i<4;++i)data[at+i]=uint8_t(value>>(i*8));};
        data[0]='B';data[1]='M';u32(2,size);u32(10,54);u32(14,40);
        u32(18,uint32_t(p.w));u32(22,uint32_t(p.h));u16(26,1);u16(28,24);u32(34,bytes);
        for(int y=0;y<p.h;++y)for(int x=0;x<p.w;++x){
            const size_t from=(size_t(y)*p.w+x)*4,to=54+size_t(p.h-y-1)*stride+size_t(x)*3;
            for(int c=0;c<3;++c)data[to+c]=p.rgba[from+2-c];
        }
        static const char hex[]="0123456789abcdef";std::string result="OK data ";
        result.reserve(result.size()+data.size()*2);
        for(auto value:data){result+=hex[value>>4];result+=hex[value&15];}
        return result;
    }
    if(op=="thumbnail"){
        int source,dest;require(bool(in>>source>>dest),"thumbnail arguments");
        std::optional<Page> snapshot;
        const Page& frozen=blit_source(source,dest,snapshot);auto& output=get(dest);
        require(frozen.depth==32&&output.depth==32,"thumbnail depth");
        int cw=frozen.w/output.w,ch=frozen.h/output.h;
        touch_page(output);
        const int offsets[4][2]={{cw/5,ch/5},{2*cw/5,3*ch/5},
            {3*cw/5,4*ch/5},{4*cw/5,2*ch/5}};
        for(int y=0;y<output.h;++y)for(int x=0;x<output.w;++x){
            const int sx=frozen.w*x/output.w,sy=frozen.h*y/output.h;
            const size_t to=(size_t(y)*output.w+x)*4;
            for(int c=0;c<3;++c){
                int total=0;
                for(const auto& shift:offsets){
                    int px=std::min(frozen.w-1,sx+shift[0]),py=std::min(frozen.h-1,sy+shift[1]);
                    total+=frozen.rgba[(size_t(py)*frozen.w+px)*4+c];
                }
                output.rgba[to+c]=uint8_t(total/4);
            }
            output.rgba[to+3]=255;
        }
        return "OK";
    }
    if(op=="sepia"){
        int id,x,y,w,h,amount= -1;uint32_t low,high;
        require(bool(in>>id>>x>>y>>w>>h>>low>>high),"sepia arguments");in>>amount;
        Page& p=get(id);require(p.depth==32 && w>=0&&h>=0,"sepia page/depth");
        const int right=int(std::min(int64_t(p.w),int64_t(x)+w));
        const int bottom=int(std::min(int64_t(p.h),int64_t(y)+h));
        if(std::max(0,y)<bottom&&std::max(0,x)<right)touch_page(p);
        for(int yy=std::max(0,y);yy<bottom;++yy)for(int xx=std::max(0,x);xx<right;++xx){
            const size_t at=(size_t(yy)*p.w+xx)*4;
            const int luminance=2*p.rgba[at]+4*p.rgba[at+1]+p.rgba[at+2]+1;
            for(int c=0;c<3;++c){
                int tint=(int((high>>(c*8))&255)*luminance+
                    int((low>>(c*8))&255)*(2049-luminance))/2048;
                if(amount>=0)tint=(tint*(256-amount)+p.rgba[at+c]*(amount+1))/256;
                p.rgba[at+c]=uint8_t(tint);
            }
        }return "OK";
    }
    if(op=="alphatable"){
        int source,dest;require(bool(in>>source>>dest),"alpha table pages");
        auto& s=get(source);auto& d=get(dest);
        require(s.depth==8 && d.depth==8 && s.w==d.w&&s.h==d.h,"alpha table formats");
        std::array<uint8_t,256> table{};
        for(auto& v:table){int value;require(bool(in>>value),"alpha lookup truncated");v=uint8_t(std::clamp(value,0,255));}
        touch_page(d);
        for(size_t at=0;at<d.rgba.size();at+=4){
            const auto value=table[s.rgba[at]];
            d.rgba[at]=d.rgba[at+1]=d.rgba[at+2]=value;d.rgba[at+3]=255;
        }return "OK";
    }
    if(op=="glyphs"){
        int id,height,half;int64_t x,y;uint32_t color,shadow;
        require(bool(in>>id>>x>>y>>height>>half>>color>>shadow),"glyph arguments");
        Page& p=get(id);require(p.depth==32&&height>0&&height<=256&&half>0&&half<=256,"glyph page/font");
        std::string face,advances,message;
        std::getline(in,face);std::getline(in,face);std::getline(in,advances);std::getline(in,message,'\0');
        const auto unicode=wide(message),font_face=wide(face);
        std::istringstream metrics(advances);std::vector<int> dx;int total=0,step;
        for(size_t at=0;at<unicode.size();++at){
            require(bool(metrics>>step)&&step>=0&&step<=512,"glyph advance missing");
            if(unicode[at]>=0xd800&&unicode[at]<=0xdbff&&at+1<unicode.size()){
                dx.push_back(0);++at;
            }
            dx.push_back(step);total+=step;
        }
        const auto effects=majiro::text_shadow(height,shadow);
        const int pad=std::max(4,height/9+2);
        const int rw=total+2*pad,rh=height+2*pad+8;
        require(rw>0&&size_t(rw)*rh<=16*1024*1024,"glyph raster budget");
        const int scale=3,sw=rw*scale,sh=rh*scale;
        HDC dc=CreateCompatibleDC(nullptr);require(dc!=nullptr,"glyph GDI context");
        HFONT font=CreateFontW(-height*scale,0,0,0,FW_NORMAL,FALSE,FALSE,FALSE,DEFAULT_CHARSET,
            OUT_DEFAULT_PRECIS,CLIP_DEFAULT_PRECIS,ANTIALIASED_QUALITY,DEFAULT_PITCH,font_face.c_str());
        require(font!=nullptr,"glyph font");
        auto oldfont=SelectObject(dc,font);
        BITMAPINFO info={};info.bmiHeader.biSize=sizeof(BITMAPINFOHEADER);
        info.bmiHeader.biWidth=sw;info.bmiHeader.biHeight=-sh;info.bmiHeader.biPlanes=1;
        info.bmiHeader.biBitCount=32;info.bmiHeader.biCompression=BI_RGB;
        void* bits=nullptr;HBITMAP bitmap=CreateDIBSection(dc,&info,DIB_RGB_COLORS,&bits,nullptr,0);
        require(bitmap&&bits,"glyph bitmap");auto oldbitmap=SelectObject(dc,bitmap);
        std::memset(bits,0,size_t(sw)*sh*4);SetTextColor(dc,RGB(255,255,255));SetBkMode(dc,TRANSPARENT);
        TEXTMETRICW tm{};GetTextMetricsW(dc,&tm);
        for(auto& advance:dx)advance*=scale;
        ExtTextOutW(dc,pad*scale,pad*scale-font_cell_offset(dc,tm,height*scale),
            0,nullptr,unicode.data(),UINT(unicode.size()),dx.data());
        const auto* raster=static_cast<const uint8_t*>(bits);
        std::vector<uint8_t> coverage(size_t(rw)*rh);
        for(int yy=0;yy<rh;++yy)for(int xx=0;xx<rw;++xx){
            int sum=0;
            for(int sy=0;sy<scale;++sy)for(int sx=0;sx<scale;++sx)
                sum+=raster[(size_t(yy*scale+sy)*sw+xx*scale+sx)*4];
            coverage[size_t(yy)*rw+xx]=uint8_t((sum+scale*scale/2)/(scale*scale));
        }
        auto paint=[&](int xx,int yy,int alpha,uint32_t rgb){
            int64_t px=x+xx-pad,py=y+yy-pad;
            // CONSOLE_WROTE copies exactly this cell rectangle. Ink outside
            // it would survive the source's clear/copy and leak on black.
            if(!alpha||px<0||py<0||px>=p.w||py>=p.h||
               px<x||py<y||px>=x+total||py>=y+height)return;
            const size_t at=(size_t(py)*p.w+px)*4;
            if(p.antidata){
                auto& mask=get(p.antidata);
                int prior=255-mask.rgba[at],out=alpha+(prior*(255-alpha)+127)/255;
                for(int c=0;c<3;++c){
                    p.rgba[at+c]=uint8_t((((rgb>>(c*8))&255)*alpha+
                        (p.rgba[at+c]*prior*(255-alpha)+127)/255+out/2)/std::max(1,out));
                    mask.rgba[at+c]=uint8_t(255-out);
                }
            }else for(int c=0;c<3;++c)p.rgba[at+c]=uint8_t(
                (p.rgba[at+c]*(255-alpha)+((rgb>>(c*8))&255)*alpha+127)/255);
            p.rgba[at+3]=255;
        };
        for(const auto& effect:effects)for(int yy=0;yy<rh;++yy)for(int xx=0;xx<rw;++xx)
            paint(xx+effect.x,yy+effect.y,coverage[size_t(yy)*rw+xx],effect.color);
        for(int yy=0;yy<rh;++yy)for(int xx=0;xx<rw;++xx)
            paint(xx,yy,coverage[size_t(yy)*rw+xx],color);
        touch_page(p);
        if(p.antidata)touch_page(get(p.antidata));
        SelectObject(dc,oldbitmap);SelectObject(dc,oldfont);
        DeleteObject(bitmap);DeleteObject(font);DeleteDC(dc);
        return "OK "+std::to_string(total)+" "+std::to_string(height);
    }
    if(op=="text"){
        int id,height,width,boxw,boxh,align;int64_t x,y;uint32_t color;
        require(bool(in>>id>>x>>y>>height>>width>>color>>boxw>>boxh>>align),"text arguments");
        Page& p=get(id);require(p.depth==32 && height>0&&height<=256,"text page/font");
        std::string face,message;std::getline(in,face);std::getline(in,face);std::getline(in,message,'\0');
        require(!message.empty(),"text content missing");
        const auto unicode=wide(message),font_face=wide(face);
        HDC dc=CreateCompatibleDC(nullptr);require(dc!=nullptr,"GDI device context");
        const int scale=3;
        HFONT font=CreateFontW(-height*scale,width*scale,0,0,FW_NORMAL,FALSE,FALSE,FALSE,DEFAULT_CHARSET,
            OUT_DEFAULT_PRECIS,CLIP_DEFAULT_PRECIS,ANTIALIASED_QUALITY,DEFAULT_PITCH,font_face.c_str());
        require(font!=nullptr,"GDI font");
        auto previous_font=SelectObject(dc,font);
        RECT measure={0,0,boxw>0?boxw*scale:32768,0};
        UINT flags=DT_NOPREFIX|DT_LEFT|DT_TOP|(boxw>0?DT_WORDBREAK:DT_SINGLELINE);
        DrawTextW(dc,unicode.c_str(),int(unicode.size()),&measure,flags|DT_CALCRECT);
        TEXTMETRICW tm{};GetTextMetricsW(dc,&tm);
        int rw=std::max(1,(int(measure.right)+scale-1)/scale),
            rh=std::max(1,(int(measure.bottom)-int(tm.tmInternalLeading)+scale-1)/scale);
        require(size_t(rw)*rh<=16*1024*1024,"text raster budget");
        if(boxw>0){if(align==0)x+=(boxw-rw)/2;else if(align==-2)x+=boxw-rw;}
        BITMAPINFO info={};info.bmiHeader.biSize=sizeof(BITMAPINFOHEADER);
        const int sw=rw*scale,sh=rh*scale;
        info.bmiHeader.biWidth=sw;info.bmiHeader.biHeight=-sh;
        info.bmiHeader.biPlanes=1;info.bmiHeader.biBitCount=32;info.bmiHeader.biCompression=BI_RGB;
        void* bits=nullptr;HBITMAP bitmap=CreateDIBSection(dc,&info,DIB_RGB_COLORS,&bits,nullptr,0);
        require(bitmap&&bits,"GDI raster bitmap");
        auto previous_bitmap=SelectObject(dc,bitmap);
        std::memset(bits,0,size_t(sw)*sh*4);SetTextColor(dc,RGB(255,255,255));SetBkMode(dc,TRANSPARENT);
        RECT rectangle={0,-font_cell_offset(dc,tm,height*scale),sw,sh};
        DrawTextW(dc,unicode.c_str(),int(unicode.size()),&rectangle,flags);
        const auto* coverage=static_cast<const uint8_t*>(bits);
        if(boxh>0){
            int first=sh,last=-1;
            for(int yy=0;yy<sh;++yy)for(int xx=0;xx<sw;++xx)
                if(coverage[(size_t(yy)*sw+xx)*4]>16){
                    first=std::min(first,yy);last=std::max(last,yy);
                }
            if(last>=first){
                const int top=first/scale,bottom=(last+scale)/scale;
                y+=(boxh-(bottom-top))/2-top;
            }else y+=(boxh-height)/2;
        }
        for(int yy=0;yy<rh;++yy)for(int xx=0;xx<rw;++xx){
            const int64_t dx=x+xx,dy=y+yy;if(dx<0||dy<0||dx>=p.w||dy>=p.h)continue;
            int sum=0;
            for(int sy=0;sy<scale;++sy)for(int sx=0;sx<scale;++sx)
                sum+=coverage[(size_t(yy*scale+sy)*sw+xx*scale+sx)*4];
            const int alpha=(sum+scale*scale/2)/(scale*scale);
            const size_t at=(size_t(dy)*p.w+dx)*4;
            if(p.antidata&&alpha){
                auto& mask=get(p.antidata);
                for(int c=0;c<3;++c){
                    p.rgba[at+c]=uint8_t(color>>(c*8));
                    mask.rgba[at+c]=std::min(mask.rgba[at+c],uint8_t(255-alpha));
                }
            }else for(int c=0;c<3;++c)p.rgba[at+c]=uint8_t(
                (p.rgba[at+c]*(255-alpha)+((color>>(c*8))&255)*alpha+127)/255);
            if(alpha)p.rgba[at+3]=255;
        }
        touch_page(p);
        if(p.antidata)touch_page(get(p.antidata));
        SelectObject(dc,previous_bitmap);SelectObject(dc,previous_font);
        DeleteObject(bitmap);DeleteObject(font);DeleteDC(dc);
        return "OK "+std::to_string(rw)+" "+std::to_string(rh);
    }
    if(op=="png"){int id;require(bool(in>>id),"png arguments");
        auto path=path_arg(in);invalidate_output(path);png(get(id),path);return "OK";}
    if(op=="modify"){
        int source,sx,sy,sw,sh,dest,dx,dy,dw,dh;double angle,xs,ys;
        require(bool(in>>source>>sx>>sy>>sw>>sh>>dest>>dx>>dy>>dw>>dh>>angle>>xs>>ys),
            "modify arguments");
        require(std::isfinite(angle)&&std::isfinite(xs)&&std::isfinite(ys)&&std::abs(xs)<=3.4028234663852886e38&&
            std::abs(ys)<=3.4028234663852886e38&&dw>=0&&dh>=0&&dw<=32768&&dh<=32768,"modify bounds");
        const bool inplace_identity=source==dest&&sx==dx&&sy==dy&&sw==dw&&sh==dh&&xs==1&&ys==1&&
            std::fmod(angle,360.0)==0&&get(dest).depth==32&&!get(dest).antidata;
        if(inplace_identity)return "OK";
        std::optional<Page> snapshot;
        const Page& frozen=blit_source(source,dest,snapshot);
        auto& destination=get(dest);
        // A whole-page, size-doubling raw copy samples each texel four
        // times at integer coordinates. Duplicate the rows and alpha
        // values directly, CPU-side, when the affine call has that shape.
        if(sx==0&&sy==0&&dx==0&&dy==0&&sw==frozen.w&&sh==frozen.h&&
           int64_t(sw)*2==dw&&int64_t(sh)*2==dh&&dw==destination.w&&dh==destination.h&&
           xs==2&&ys==2&&angle==0&&frozen.depth==32&&destination.depth==32){
            ComposeTimer timer;
            const auto* source_mask=frozen.antidata?get(frozen.antidata).rgba.data():nullptr;
            auto* target_mask=destination.antidata?get(destination.antidata).rgba.data():nullptr;
            touch_page(destination);
            if(destination.antidata)touch_page(get(destination.antidata));
            const size_t target_stride=size_t(dw)*4;
            for(int y=0;y<sh;++y){
                const size_t source_offset=size_t(y)*sw*4;
                auto* target=destination.rgba.data()+size_t(2*y)*target_stride;
                for(int x=0;x<sw;++x){
                    const size_t from=source_offset+size_t(x)*4;
                    const size_t to=size_t(x)*8;
                    uint8_t pixel[4];
                    std::memcpy(pixel,frozen.rgba.data()+from,4);
                    if(source_mask)pixel[3]=uint8_t(255-source_mask[from]);
                    std::memcpy(target+to,pixel,4);
                    std::memcpy(target+to+4,pixel,4);
                    if(target_mask){
                        const uint8_t anti=uint8_t(255-pixel[3]);
                        auto* mask=target_mask+size_t(2*y)*target_stride+to;
                        std::memset(mask,anti,3);
                        std::memset(mask+4,anti,3);
                        std::memset(mask+target_stride,anti,3);
                        std::memset(mask+target_stride+4,anti,3);
                    }
                }
                std::memcpy(target+target_stride,target,target_stride);
            }
            return "OK";
        }
        composite(destination,frozen,sx,sy,sw,sh,dx+dw/2.0,dy+dh/2.0,xs,ys,angle,0,true,true,
            dx,dy,dw,dh);
        return "OK";
    }
    if(op=="paste"){
        int dest,page,sx,sy,w,h,anti,centered;double x,y,xs,ys,angle;
        require(bool(in>>dest>>page>>sx>>sy>>w>>h>>x>>y>>xs>>ys>>angle>>anti>>centered),
            "paste sprite arguments");
        // SUMIRE uses sprite_tl_set(-1) while composing its save thumbnail.
        // Preserve the original signed blend weights; clamping to 0 changes
        // masked edge pixels. Negative values use the scalar compositor.
        require(std::isfinite(x)&&std::isfinite(y)&&std::isfinite(xs)&&std::isfinite(ys)&&
            std::isfinite(angle)&&std::abs(xs)<=3.4028234663852886e38&&std::abs(ys)<=3.4028234663852886e38&&anti>=-1&&anti<=255,
            "paste geometry bounds");
        std::optional<Page> snapshot;
        const Page& source=blit_source(page,dest,snapshot);
        composite(get(dest),source,sx,sy,w,h,x,y,xs,ys,angle,anti,centered!=0);
        return "OK";
    }
    if(op=="render"||op=="present"||op=="presentview"||op=="presentzoom"||op=="renderfast"||op=="renderref"){
        const bool presenting=op=="present"||op=="presentview"||op=="presentzoom";
        if(presenting&&last_composed_request==request&&last_composed_revision==graphics_revision)
            return "OK unchanged";
        ComposeTimer timer;
        int base;require(bool(in>>base),"render base");
        int kind=0;int32_t home_x=0,home_y=0;
        int zoom=0;
        if(op=="presentview"||op=="presentzoom")require(bool(in>>kind>>home_x>>home_y),"screen view arguments");
        if(op=="presentzoom")require(bool(in>>zoom)&&zoom>0&&zoom<=32768,"screen zoom arguments");
        std::string path;std::getline(in>>std::ws,path);
        require(!path.empty(),"render path");
        const Page& background=get(base);
        std::vector<int> composed_pages{base};
        if(background.antidata)composed_pages.push_back(background.antidata);
        Page& result=composition_scratch;
        result.w=background.w;result.h=background.h;
        const bool has_rows=in.peek()!=std::char_traits<char>::eof();
        if(has_rows)result.rgba=background.rgba;
        else{
            // Copy RGB and flatten the completed client alpha in one pass.
            result.rgba.resize(background.rgba.size());
            majiro::screen::copy_opaque(result.rgba.data(),background.rgba.data(),result.rgba.size());
        }
        std::string row;
        while(std::getline(in,row)){
            if(row.empty())continue;
            int page,sx,sy,w,h,anti,centered;double x,y,xs,ys,angle;
            parse_render_row(row,page,sx,sy,w,h,x,y,xs,ys,angle,anti,centered);
            composed_pages.push_back(page);
            if(get(page).antidata)composed_pages.push_back(get(page).antidata);
            // Source transforms are float32, not capped at 128x. Inverse
            // sampling already clips work to the destination framebuffer.
            require(std::isfinite(x)&&std::isfinite(y)&&std::isfinite(xs)&&std::isfinite(ys)&&
                std::isfinite(angle)&&std::abs(xs)<=3.4028234663852886e38&&
                std::abs(ys)<=3.4028234663852886e38,"render geometry bounds");
            composite(result,get(page),sx,sy,w,h,x,y,xs,ys,angle,anti,centered!=0,false,
                0,0,32768,32768,op!="renderref");
        }
        // A completed Majiro screen is opaque. Page alpha is meaningful for
        // later source operations, but exporting it causes Artemis to blend
        // the already-composited screen a second time over an old frame.
        if(has_rows)majiro::screen::copy_opaque(result.rgba.data(),result.rgba.data(),result.rgba.size());
        const std::vector<uint8_t>* output=&result.rgba;
        // At zero home the ordinary client is exactly the raster scratch.
        // A sharing sink retains it for both the owner and any later legacy
        // border read, even if this publication is replaced before drawing.
        const bool share_view=op=="presentview"&&path=="screen"&&home_x==0&&home_y==0&&
            kind>=0&&kind<=2&&shared_view_sink;
        if(!share_view&&(op=="presentview"||op=="presentzoom"))
            output=&screen_view.compose(result.rgba,result.w,result.h,home_x,home_y,
                static_cast<majiro::screen::Kind>(kind));
        if(zoom&&(zoom!=result.w||zoom!=result.h)){
            // The retained, unzoomed client is independent of the output buffer.
            composition_zoom.compose(result.rgba,*output,result.w,result.h,zoom);
            output=&result.rgba;
        }
        // The host measures publication/export I/O separately from raster work.
        timer.finish();
        if(presenting){
            const bool comparable=last_target==path&&last_width==result.w&&last_height==result.h;
            last_target.clear();last_composed_request.clear();
            bool changed;
            if(share_view){
                auto snapshot=shared_view_sink(result.w,result.h,result.rgba,comparable);
                screen_view.retain(result.w,result.h,std::move(snapshot));
                changed=true;
            }else if(output==&result.rgba){
                changed=present_rgba_owned(result.w,result.h,result.rgba,path,comparable);
            }else{
                changed=present_rgba(result.w,result.h,*output,path,comparable);
            }
            last_target=path;last_width=result.w;last_height=result.h;
            last_composed_request=request;last_composed_revision=graphics_revision;
            last_composed_pages=std::move(composed_pages);
            return changed?"OK changed":"OK unchanged";
        }
        invalidate_output(path);
        if(op=="renderfast")png_fast(result.w,result.h,result.rgba,path);else png(result,path);
        return "OK";
    }
    if(op=="stats"){return "OK "+std::to_string(pages.size())+" "+std::to_string(used());}
    if(op=="perf"){return "OK "+std::to_string(compose_ns/1000);}
    throw std::runtime_error("unknown pixel operation");
}
extern "C" __declspec(dllexport) char* __cdecl RuriPixels(const char* input) {
    std::lock_guard<std::mutex> lock(guard);std::string result;
    try{require(input!=nullptr,"null request");result=run(input);}
    catch(const std::exception& e){result="ERR "+std::string(e.what());}
    auto* output=static_cast<char*>(std::malloc(result.size()+1));
    if(!output)return nullptr;std::memcpy(output,result.c_str(),result.size()+1);return output;
}
extern "C" __declspec(dllexport) void __cdecl Delete(const char* output){std::free(const_cast<char*>(output));}
// Analysis ABI exercises exactly the production kernels, with no PNG tunnel.
extern "C" __declspec(dllexport) int __cdecl PspGlyph9Batch(int dest,int white,int black,
    const majiro::pixels::GlyphPlacement* glyphs,size_t count,uint32_t color,int alpha,int scale){
    std::lock_guard<std::mutex> lock(guard);
    try{require(count<=1024&&(!count||glyphs),"glyph placement batch bounds");
        if(!count)return 0;
        ComposeTimer timer;++graphics_revision;
        for(size_t n=0;n<count;++n){const auto& glyph=glyphs[n];
            raster_glyph9(dest,white,black,glyph.slot,glyph.x,glyph.y,color,alpha,scale);}
        return 0;
    }catch(...){return -1;}
}
extern "C" __declspec(dllexport) int __cdecl PspTextureRgba(int id,int w,int h,uint32_t* output,size_t count){
    std::lock_guard<std::mutex> lock(guard);
    try{const auto& page=get(id);require(w>0&&h>0&&w<=page.w&&h<=page.h&&count==size_t(w)*h&&output,"texture ABI bounds");
        const Page* mask=loop_mask(page);
        for(int y=0;y<h;++y)for(int x=0;x<w;++x){const size_t at=(size_t(y)*page.w+x)*4;
            output[size_t(y)*w+x]=page.rgba[at]|uint32_t(page.rgba[at+1])<<8|uint32_t(page.rgba[at+2])<<16|uint32_t(alpha_at(page,mask,at/4))<<24;}
        return 0;
    }catch(...){return -1;}
}
extern "C" __declspec(dllexport) int __cdecl PspStandardClock(int32_t* words,size_t count,
    int action,int32_t a,int32_t b,int32_t c,int32_t now,int32_t* result){
    if(!words||count!=majiro::psp::ClockWords||!result)return -1;
    try{majiro::psp::ClockState state{};
        const auto mask=majiro::psp::clock_read_mask(action,a,b);
        for(size_t n=0;n<count;++n)if(mask&(1u<<n))state[n]=words[n];
        const auto value=majiro::psp::standard_clock(state,action,a,b,c,now);
        if(!majiro::psp::clock_read_only(action))std::copy(state.begin(),state.end(),words);
        *result=value;return 0;
    }catch(...){return -1;}
}
extern "C" __declspec(dllexport) int __cdecl PspProjectedQuad(int dest,const uint32_t* texture,size_t count,
    int w,int h,const float* points,uint32_t color,int left,int top,int right,int bottom,int scale,float* uv){
    std::lock_guard<std::mutex> lock(guard);
    try{require(w>0&&h>0&&count==size_t(w)*h&&count<=16u*1024*1024&&texture&&points&&uv,"quad ABI bounds");
        ComposeTimer timer;++graphics_revision;auto& d=get(dest);touch_page(d);
        std::array<float,12> vertices;std::copy_n(points,12,vertices.begin());
        const auto result=majiro::psp::projected_quad(d.rgba,d.w,d.h,std::vector<uint32_t>(texture,texture+count),w,h,
            vertices,color,left,top,right,bottom,scale);
        if(result){uv[0]=(*result)[0];uv[1]=(*result)[1];return 1;}return 0;
    }catch(...){return -1;}
}
extern "C" __declspec(dllexport) void* __cdecl PspDataCreate(const uint8_t* bytes,size_t count){
    try{if(!bytes||count>128u*1024*1024)return nullptr;return new majiro::psp::RuntimeData({bytes,bytes+count});}
    catch(...){return nullptr;}
}
extern "C" __declspec(dllexport) void __cdecl PspDataFree(void* data){delete static_cast<majiro::psp::RuntimeData*>(data);}
extern "C" __declspec(dllexport) char* __cdecl PspDataQuery(void* handle,int action,int value){
    std::string result;
    try{require(handle,"PSP data handle missing");auto& data=*static_cast<majiro::psp::RuntimeData*>(handle);
        if(action==0)result="OK "+data.chunk(value);
        else if(action==1)result="OK "+std::to_string(data.byte(value));
        else if(action==2)result="OK "+std::to_string(data.u16(value));
        else if(action==3)result="OK "+data.text(value);
        else if(action==4)result="OK "+data.byte_hex(value);
        else if(action>=5&&action<=7)result="OK "+data.lookup(action-5,value);
        else throw std::runtime_error("PSP data action invalid");
    }catch(const std::exception& error){result="ERR "+std::string(error.what());}
    auto* output=static_cast<char*>(std::malloc(result.size()+1));
    if(output)std::memcpy(output,result.c_str(),result.size()+1);return output;
}
