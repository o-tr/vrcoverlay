#include "anchor.h"
#include "url-policy.h"
#include <cstdio>
#include <iostream>
#ifdef _WIN32
#include <windows.h>
#include <io.h>
#include <fcntl.h>
#else
#include <unistd.h>
#endif

namespace fs=std::filesystem;
#ifdef _WIN32
int wmain(int argc,wchar_t** argv) try {
    wchar_t pathBuffer[32768]{};
    if(!GetModuleFileNameW(nullptr,pathBuffer,32768)) return 1;
    fs::path patterns=fs::path(pathBuffer).parent_path()/"url-patterns.txt";
#else
int main(int argc,char** argv) try {
    fs::path patterns=fs::absolute(argv[0]).parent_path()/"url-patterns.txt";
#endif
    int seconds=0;
    bool check=false,list=false,webm=false;
    std::string url;
    for(int i=1;i<argc;++i) {
        auto a=fs::path(argv[i]).string();
        if(a=="--qr-patterns" && i+1<argc) patterns=argv[++i];
        else if(a=="--list-patterns") list=true;
        else if(a=="--check-url") check=true;
        else if(a=="--url" && i+1<argc) {
            url.clear();
            auto value=fs::path(argv[++i]).native();
            for(auto c:value) {
                if(c<33 || c>126) return 2;
                url.push_back(char(c));
            }
            if(url.empty()) return 2;
        }
        else if((a=="--gray" || a=="--webm") && i+1<argc) {
            if(seconds) return 2;
            webm=a=="--webm";
            auto number=fs::path(argv[++i]).string();
            if(number.empty() || number.size()>6 || number.find_first_not_of("0123456789")!=number.npos) return 2;
            seconds=std::stoi(number);
        } else {
            std::cerr<<"anchor-board --url HTTPS_URL [--qr-patterns FILE] [--check-url | --gray SECONDS | --webm SECONDS]\n"
                        "             --list-patterns [--qr-patterns FILE]\n";
            return 2;
        }
    }
    auto policy=anchor::UrlPolicy::load(patterns);
    if(list) {
        for(auto& rule:policy.patterns()) std::cout<<rule<<'\n';
        return 0;
    }
    if(!policy.allows(url)) {
        std::cerr<<"Playback URL not allowed by URL patterns\n";
        return 2;
    }
    if(check) return 0;
    if(!seconds || seconds>86400) return 2;
#ifdef _WIN32
    if(_isatty(_fileno(stdout))) return 2;
    _setmode(_fileno(stdout),_O_BINARY);
#else
    if(isatty(fileno(stdout))) return 2;
#endif
    if(webm) {
        anchor::writeWebM(url,seconds);
        return std::fflush(stdout)==0?0:1;
    }
    const anchor::DirectMovie movie(url);
    std::vector<uint8_t> frame;
    for(int t=0;t<seconds;++t) {
        movie.render(frame,t);
        if(fwrite(frame.data(),1,frame.size(),stdout)!=frame.size()) return 1;
    }
    return std::fflush(stdout)==0?0:1;
} catch(const std::exception& e) {std::cerr<<e.what()<<'\n'; return 1;}
