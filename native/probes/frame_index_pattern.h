#pragma once
#include <algorithm>
#include <cstdint>
#include <stdexcept>
#include <vector>

namespace media::frame_index {
// Version1 is fixed, deliberately font/OCR-free and lossless-fixture friendly.
// Two complementary 16-bit rows plus four fixed guard cells reject ambiguity.
inline constexpr unsigned version=1,width=320,height=180,bits=16,cell=16,x=16,bitY=16,complementY=48,guardY=80;
inline constexpr unsigned fps=24,maxFrames=480,black=16,white=235,blackMax=80,whiteMin=175;
struct Image{unsigned width{},height{},stride{};std::vector<std::uint8_t> pixels;};
enum class DecodeError{none,dimensions,buffer,ambiguous,guard,complement};
struct Decoded{bool valid{};std::uint16_t index{};DecodeError error{DecodeError::none};};
inline char const* errorName(DecodeError e){switch(e){case DecodeError::none:return "none";case DecodeError::dimensions:return "dimensions";
    case DecodeError::buffer:return "buffer";case DecodeError::ambiguous:return "ambiguous-cell";case DecodeError::guard:return "guard";
    case DecodeError::complement:return "complement";}return "unknown";}
inline bool containsCell(Image const& image,unsigned left,unsigned top) {
    return image.width>=cell && image.height>=cell && left<=image.width-cell && top<=image.height-cell &&
        image.width<=image.stride/4 && image.stride && image.height<=image.pixels.size()/image.stride;
}
inline void rectangle(Image& image,unsigned left,unsigned top,unsigned value){
    if (!containsCell(image,left,top)) throw std::out_of_range("frame marker rectangle");
    for(unsigned row=top;row<top+cell;++row)for(unsigned col=left;col<left+cell;++col){auto at=std::size_t(row)*image.stride+col*4;
        image.pixels[at]=image.pixels[at+1]=image.pixels[at+2]=std::uint8_t(value);image.pixels[at+3]=255;}}
inline Image make(unsigned index){if(index>65535)throw std::out_of_range("16-bit frame index");
    Image image{width,height,width*4,std::vector<std::uint8_t>(std::size_t(width)*height*4)};
    for(std::size_t i=0;i<image.pixels.size();i+=4){image.pixels[i]=image.pixels[i+1]=image.pixels[i+2]=std::uint8_t(32+(index*7)%96);image.pixels[i+3]=255;}
    for(unsigned bit=0;bit<bits;++bit){bool on=((index>>bit)&1)!=0;rectangle(image,x+bit*cell,bitY,on?white:black);rectangle(image,x+bit*cell,complementY,on?black:white);}
    for(unsigned guard=0;guard<4;++guard)rectangle(image,x+guard*cell,guardY,(guard%2)?white:black);
    return image;}
inline int value(Image const& image,unsigned left,unsigned top){
    if (!containsCell(image,left,top)) return -1;
    unsigned sum[3]{};
    for(unsigned row=top+4;row<top+12;++row)for(unsigned col=left+4;col<left+12;++col){auto at=std::size_t(row)*image.stride+col*4;
        for(unsigned c=0;c<3;++c)sum[c]+=image.pixels[at+c];}
    bool low=true,high=true;for(unsigned c=0;c<3;++c){low=low&&sum[c]<=blackMax*64;high=high&&sum[c]>=whiteMin*64;}return low?0:high?1:-1;}
inline Decoded decode(Image const& image){
    if(image.width!=width||image.height!=height||image.stride!=width*4)return {false,0,DecodeError::dimensions};
    if(image.pixels.size()!=std::size_t(width)*height*4)return {false,0,DecodeError::buffer};
    for(unsigned g=0;g<4;++g){int v=value(image,x+g*cell,guardY);if(v<0)return {false,0,DecodeError::ambiguous};if(v!=int(g%2))return {false,0,DecodeError::guard};}
    unsigned index{};for(unsigned bit=0;bit<bits;++bit){int a=value(image,x+bit*cell,bitY),b=value(image,x+bit*cell,complementY);
        if(a<0||b<0)return {false,0,DecodeError::ambiguous};
        if(a==b)return {false,0,DecodeError::complement};
        index|=unsigned(a)<<bit;}
    return {true,std::uint16_t(index),DecodeError::none};}
struct Difference{bool comparable{};std::uint64_t changedRgbPixels{},alphaOnlyPixels{};unsigned left{},top{},right{},bottom{};};
inline Difference compare(Image const& a,Image const& b){Difference d;
    if(a.width!=width||a.height!=height||a.stride!=width*4||b.width!=width||b.height!=height||b.stride!=width*4||
        a.pixels.size()!=std::size_t(width)*height*4||b.pixels.size()!=a.pixels.size())return d;
    d.comparable=true;d.left=width;d.top=height;
    for(unsigned row=0;row<height;++row)for(unsigned col=0;col<width;++col){auto at=std::size_t(row)*a.stride+col*4;
        if(a.pixels[at]!=b.pixels[at]||a.pixels[at+1]!=b.pixels[at+1]||a.pixels[at+2]!=b.pixels[at+2]){
            ++d.changedRgbPixels;d.left=std::min(d.left,col);d.top=std::min(d.top,row);d.right=std::max(d.right,col+1);d.bottom=std::max(d.bottom,row+1);
        }else if(a.pixels[at+3]!=b.pixels[at+3])++d.alphaOnlyPixels;}
    if(!d.changedRgbPixels)d.left=d.top=d.right=d.bottom=0;
    return d;}
}
