#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <optional>
#include <stdexcept>
#include <vector>

namespace majiro::psp {
inline std::optional<std::array<float,2>> projected_uv(const std::array<float,12>& p,float x,float y,int a,int b,int c){
    const float ax=p[a*3],ay=p[a*3+1],bx=p[b*3],by=p[b*3+1],cx=p[c*3],cy=p[c*3+1];
    const float denominator=(bx-ax)*(cy-ay)-(by-ay)*(cx-ax);
    if(denominator==0)return {};
    const float lb=((x-ax)*(cy-ay)-(y-ay)*(cx-ax))/denominator;
    const float lc=((bx-ax)*(y-ay)-(by-ay)*(x-ax))/denominator;
    if(lb<0||lc<0||lb+lc>1)return {};
    const float wa=((1.0f-lb)-lc)*p[a*3+2],wb=lb*p[b*3+2],wc=lc*p[c*3+2];
    const float total=(wa+wb)+wc;
    if(total==0)return {};
    return std::array<float,2>{((float(a&1)*wa+float(b&1)*wb)+float(c&1)*wc)/total,
        ((float((a&2)>>1)*wa+float((b&2)>>1)*wb)+float((c&2)>>1)*wc)/total};
}
inline int32_t projected_integer(float value){
    if(!std::isfinite(value)||double(value)>=2147483648.0||double(value)<-2147483648.0)return INT32_MIN;
    return int32_t(value);
}
inline uint32_t projected_sample(const std::vector<uint32_t>& texture,int width,int height,float u,float v,uint32_t color){
    const int32_t px=int32_t(uint32_t(projected_integer((u*float(width))*256.0f))-128u);
    const int32_t py=int32_t(uint32_t(projected_integer((v*float(height))*256.0f))-128u);
    const int fx=(px>>4)&15,fy=(py>>4)&15,x=px>>8,y=py>>8;
    auto sample=[&](int xx,int yy){return texture[size_t(std::clamp(yy,0,height-1))*width+std::clamp(xx,0,width-1)];};
    const uint32_t texels[]={sample(x,y),sample(x+1,y),sample(x,y+1),sample(x+1,y+1)};
    uint32_t result=0;
    for(unsigned channel=0;channel<4;++channel){
        int value[4];for(int n=0;n<4;++n)value[n]=(texels[n]>>(channel*8))&255;
        const int bilinear=(((value[0]*(16-fx)+value[1]*fx)*(16-fy))+
                            ((value[2]*(16-fx)+value[3]*fx)*fy))>>8;
        const unsigned shift=channel==3?0:(channel+1)*8;
        const unsigned modulated=unsigned(bilinear)*(((color>>shift)&255)+1)>>8;
        result|=modulated<<(channel*8);
    }
    return result;
}
inline std::optional<std::array<float,2>> projected_quad(std::vector<uint8_t>& destination,int dw,int dh,
    const std::vector<uint32_t>& texture,int tw,int th,const std::array<float,12>& points,uint32_t color,
    int left,int top,int right,int bottom,int scale){
    if(tw<=0||th<=0||scale<1||scale>4||texture.size()!=size_t(tw)*th||destination.size()!=size_t(dw)*dh*4)
        throw std::runtime_error("invalid native projected quad dimensions");
    for(float value:points)if(!std::isfinite(value))throw std::runtime_error("nonfinite native projected vertex");
    if((color&255)==0)return {};
    float minx=points[0],maxx=minx,miny=points[1],maxy=miny;
    for(int n=1;n<4;++n){minx=std::min(minx,points[n*3]);maxx=std::max(maxx,points[n*3]);
        miny=std::min(miny,points[n*3+1]);maxy=std::max(maxy,points[n*3+1]);}
    const auto clip=[](int64_t value,int limit){return int(std::clamp(value,int64_t(0),int64_t(limit)));};
    left=clip(std::max(int64_t(left)*scale,(int64_t(projected_integer(minx))-1)*scale),dw);
    right=clip(std::min(int64_t(right)*scale,(int64_t(projected_integer(maxx))+2)*scale),dw);
    top=clip(std::max(int64_t(top)*scale,(int64_t(projected_integer(miny))-1)*scale),dh);
    bottom=clip(std::min(int64_t(bottom)*scale,(int64_t(projected_integer(maxy))+2)*scale),dh);
    std::optional<std::array<float,2>> last;
    for(int y=top;y<bottom;++y)for(int x=left;x<right;++x){
        const float px=(float(x)+0.5f)/float(scale),py=(float(y)+0.5f)/float(scale);
        auto uv=projected_uv(points,px,py,0,1,2);
        if(!uv)uv=projected_uv(points,px,py,1,3,2);
        if(!uv)continue;
        last=uv;
        const auto color_pixel=projected_sample(texture,tw,th,(*uv)[0],(*uv)[1],color);
        const unsigned alpha=color_pixel>>24;
        if(!alpha)continue;
        const size_t at=(size_t(y)*dw+x)*4;
        for(unsigned c=0;c<3;++c){
            const unsigned s=(color_pixel>>(c*8))&255,d=destination[at+c];
            destination[at+c]=uint8_t(((2*s+1)*(2*alpha+1)>>10)+((2*d+1)*(2*(255-alpha)+1)>>10));
        }
        destination[at+3]=255;
    }
    return last;
}
}
