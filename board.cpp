#ifdef _WIN32
#include <windows.h>
#endif
#include "anchor.h"
#include <filesystem>
#include <fstream>
#include <stdexcept>

namespace anchor {
// Test scenes use the same sample grid as the WebM output.
std::vector<uint32_t> board(int second,const std::string& url) {
    std::vector<uint8_t> gray;
    directFrame(gray,url,second);
    std::vector<uint32_t> image(W*H);
    for(int y=0;y<H;++y) for(int x=0;x<W;++x)
        image[y*W+x]=0xff000000u | gray[y*frameH/H*frameW+x*frameW/W]*0x010101u;
    return image;
}

#ifdef _WIN32
void writeBitmap(const std::wstring& path,int width,int height,const uint32_t* bgra) {
    std::ofstream stream(std::filesystem::path(path),std::ios::binary);
    BITMAPINFOHEADER info{};
    info.biSize=sizeof info;
    info.biWidth=width; info.biHeight=-height;
    info.biPlanes=1; info.biBitCount=32;
    BITMAPFILEHEADER file{};
    file.bfType=0x4d42;
    file.bfOffBits=sizeof file+sizeof info;
    file.bfSize=file.bfOffBits+width*height*4;
    stream.write(reinterpret_cast<char*>(&file),sizeof file);
    stream.write(reinterpret_cast<char*>(&info),sizeof info);
    stream.write(reinterpret_cast<const char*>(bgra),width*height*4);
    if(!stream) throw std::runtime_error("Failed to save test image");
}
#endif
} // namespace anchor
