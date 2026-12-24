#include "url-policy.h"
#include <iostream>
#include <stdexcept>

void require(bool valid,const char* message) {
    if(!valid) throw std::runtime_error(message);
}

int main() try {
    const auto policy=anchor::UrlPolicy::parse(
        "# Test rules\r\n https://example.org/watch/{digits} \r\n"
        "https://example.org/watch?v={slug}\nhttps://movie.example.org/one");
    require(policy.allows("https://example.org/watch/1234"),"URL missing");
    require(policy.allows("https://example.org/watch?v=x2-Y_3"),"Slug");
    require(policy.allows("https://movie.example.org/one"),"Exact URL missing");
    require(!anchor::UrlPolicy{}.allows("https://example.org/watch/1"),"Empty list");
    for(auto s:{"https://example.org.invalid/watch/1","https://example.org@other.host/watch/1",
                "https://example.org/watch/1?x=2","https://example.org/watch/1#x","https://example.org/watch/",
                "https://example.org/watch/12a","https://example.org/watch/12/","https://example.org/watch/%31",
                "https://example.org/watch/../admin","https://example.org/watch/52\n","https://example.org/watch?v=x&y",
                "https://example.org/watch?v=abc/def","https://example.org:443/watch/1",
                "https://movie.example.org/one2","http://example.org/watch/1"})
        require(!policy.allows(s),"Pattern mismatch");
    std::string large="https://example.org/watch/";
    large.resize(110,'8');
    require(policy.allows(large) && !policy.allows(large+"0"),"QR URL size");
    require(!policy.allows("https://example.org/watch/\xef\xbc\x91"),"Non-ASCII digit");
    for(auto bad:{"http://example.org/watch/{digits}","https://*.example.org/watch/{digits}",
                  "https://example.org/watch/*","https://example.org/{slug}/more",
                  "https://example.org@other.net/","https://example.org/watch/{slug}{slug}",
                  "https://example.org/..","https://example.org/..?q={digits}","https://example.org/#fragment"}){
        bool rejected=false;
        try {anchor::UrlPolicy::parse(bad);} catch(const std::invalid_argument&){rejected=true;}
        require(rejected,"Invalid rule");
    }
    std::cout<<"URL allowlist verified\n";
    return 0;
} catch(const std::exception& e) {std::cerr<<e.what()<<'\n'; return 1;}
