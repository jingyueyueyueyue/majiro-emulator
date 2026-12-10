#include "pixel_effects.hpp"
#include "portable_pixels.hpp"
#include <algorithm>
#include <chrono>
#include <iostream>
#include <random>
#include <sstream>
#include <string>
#include <vector>
using Buffer=std::vector<uint8_t>;
static uint64_t checks=0;
static void check(bool valid,const char* why){if(!valid)throw std::runtime_error(why);++checks;}
static void scalar_blit(Buffer& out,const Buffer& source,const Buffer* mask,uint32_t color){
 const unsigned gain[4]={(color&255)+1,((color>>8)&255)+1,((color>>16)&255)+1,((color>>24)&255)+1};
 for(size_t at=0;at<out.size();at+=4){const unsigned alpha=mask?255-(*mask)[at]:source[at+3];
  const unsigned anti=255-(alpha*gain[0]>>8);if(anti==255)continue;
  for(int c=0;c<4;++c){const unsigned value=c<3?unsigned(source[at+c])*gain[c+1]>>8:alpha;
   out[at+c]=anti?uint8_t((unsigned(out[at+c])*(anti+1)+value*(256-anti))>>8):uint8_t(value);}}
}
static void scalar_smooth(Buffer& out,const Buffer& first,const Buffer& second,unsigned anti){
 for(size_t at=0;at<out.size();++at)out[at]=uint8_t((unsigned(first[at])*(anti+1)+unsigned(second[at])*(256-anti))>>8);
}
static uint64_t hash(const std::string& value){uint64_t result=14695981039346656037ull;for(unsigned char byte:value){result^=byte;result*=1099511628211ull;}return result;}
int main(int argc,char** argv){try{
 std::mt19937 random(91123);std::vector<uint64_t> production;
 for(int test=0;test<240;++test){
  const int width=1+int(random()%35),height=1+int(random()%23);
  majiro::Image a,b;a.width=b.width=width;a.height=b.height=height;
  a.rgba.resize(size_t(width)*height*4);b.rgba.resize(a.rgba.size());
  for(auto& byte:a.rgba)byte=uint8_t(random());for(auto& byte:b.rgba)byte=uint8_t(random());
  majiro::pixels::Host host;host.load=[&](const std::string& name,bool){return name=="a"?a:b;};
  majiro::pixels::install(std::move(host));
  auto command=[&](const std::string& value){auto reply=majiro::pixels::command(value);check(reply.rfind("OK",0)==0,"production effect failed");return reply;};
  command("load 1 1 a");command("load 2 1 b");
  if(test%3==0)command("alpha 1 3 1");if(test%4==0)command("alpha 2 4 1");
  const int destination=test%5==0?1:2;
  const int dx=int(random()%unsigned(width*2+1))-width,dy=int(random()%unsigned(height*2+1))-height;
  command("blitmod "+std::to_string(destination)+" 1 "+std::to_string(dx)+" "+std::to_string(dy)+" "+std::to_string(width)+" "+std::to_string(height)+" "+std::to_string(random()));
  production.push_back(hash(command("checkpoint_export")));
  const unsigned anti=test%5==0?0:test%5==1?255:random()%256;
  command("smoothframe 1 0 0 0 0 "+std::to_string(width)+" "+std::to_string(height)+" "+std::to_string(destination)+" "+std::to_string(anti));
  production.push_back(hash(command("checkpoint_export")));majiro::pixels::install({});
 }
 std::cout<<"{\"status\":\"passed\",\"production_hashes\":[";
 for(size_t at=0;at<production.size();++at){if(at)std::cout<<',';std::cout<<'"'<<production[at]<<'"';}
 std::cout<<"]";
 if(argc>1&&std::string(argv[1])=="baseline"){std::cout<<"}\n";return 0;}
 for(int test=0;test<5000;++test){
  const size_t bytes=(1+random()%257)*4;Buffer source(bytes),initial(bytes),mask(bytes),expected,actual,second(bytes);
  for(auto* row:{&source,&initial,&mask,&second})for(auto& byte:*row)byte=uint8_t(random());
  const uint32_t color=test%8==0?0:test%8==1?0xffffffffu:random();
  for(bool external:{false,true}){expected=initial;actual=initial;scalar_blit(expected,source,external?&mask:nullptr,color);
   if(external)majiro::raster::modulated_blit<true>(actual.data(),source.data(),mask.data(),bytes/4,color);
   else majiro::raster::modulated_blit<false>(actual.data(),source.data(),nullptr,bytes/4,color);
   check(expected==actual,"modulated blit byte mismatch");}
  const unsigned anti=random()%256;scalar_smooth(expected,source,second,anti);majiro::raster::interpolate_frames(actual.data(),source.data(),second.data(),bytes,anti);
  check(expected==actual,"smooth frame byte mismatch");
 }
 std::cout<<",\"functional_checks\":"<<checks<<",\"rows\":[";bool first=true;
 for(auto dimensions:std::vector<std::pair<int,int>>{{1280,720},{1920,1080}}){
  const size_t bytes=size_t(dimensions.first)*dimensions.second*4;Buffer source(bytes),initial(bytes),mask(bytes),second(bytes),before,after;
  for(auto* row:{&source,&initial,&mask,&second})for(auto& byte:*row)byte=uint8_t(random());
  for(int effect=0;effect<3;++effect){std::vector<double> times[2];
   for(int trial=0;trial<11;++trial)for(int mode=0;mode<2;++mode){
    auto& out=mode?after:before;out=initial;
    auto began=std::chrono::steady_clock::now();
    if(effect==2){if(mode)majiro::raster::interpolate_frames(out.data(),source.data(),second.data(),bytes,127);else scalar_smooth(out,source,second,127);}
    else if(mode){if(effect)majiro::raster::modulated_blit<true>(out.data(),source.data(),mask.data(),bytes/4,0xc17f55c0u);else majiro::raster::modulated_blit<false>(out.data(),source.data(),nullptr,bytes/4,0xc17f55c0u);}
    else scalar_blit(out,source,effect?&mask:nullptr,0xc17f55c0u);
    const auto elapsed=std::chrono::duration<double,std::micro>(std::chrono::steady_clock::now()-began).count();if(trial>1)times[mode].push_back(elapsed);
    if(mode)check(before==after,"timed effect mismatch");
   }
   for(auto& row:times)std::sort(row.begin(),row.end());
   if(!first)std::cout<<',';first=false;
   std::cout<<"{\"width\":"<<dimensions.first<<",\"height\":"<<dimensions.second<<",\"effect\":\""<<(effect==0?"blitmod":effect==1?"blitmod_mask":"smoothframe")<<"\",\"before_us\":"<<times[0][4]<<",\"after_us\":"<<times[1][4]<<'}';
  }
 }
 std::cout<<"]}\n";
}catch(const std::exception& error){std::cerr<<error.what()<<'\n';return 1;}}
