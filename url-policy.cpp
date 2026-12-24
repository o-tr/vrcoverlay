#include "url-policy.h"
#include <fstream>
#include <stdexcept>

namespace anchor {
namespace {
constexpr std::string_view digits="{digits}", slug="{slug}";
constexpr std::string_view numbers="0123456789";
constexpr std::string_view token="abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-";
constexpr std::size_t maxFile=16384;

bool validRule(std::string_view rule) {
    const bool suffix=rule.ends_with(digits) || rule.ends_with(slug);
    if(rule.ends_with(digits)) rule.remove_suffix(digits.size());
    else if(rule.ends_with(slug)) rule.remove_suffix(slug.size());
    if(!rule.starts_with("https://") || rule.size()+size_t(suffix)>UrlPolicy::maxUrl) return false;
    auto slash=rule.find('/',8);
    if(slash==rule.npos) return false;
    auto host=rule.substr(8,slash-8);
    if(host.find('.')==host.npos || host.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789.-")!=host.npos ||
       host.ends_with('.') || host.find_last_not_of(numbers)==host.rfind('.')) return false;
    while(!host.empty()) {
        auto end=host.find('.');
        auto label=host.substr(0,end);
        if(label.empty() || label.front()=='-' || label.back()=='-') return false;
        if(end==host.npos) break;
        host.remove_prefix(end+1);
    }
    const auto resource=rule.substr(slash);
    const auto path=resource.substr(0,resource.find('?'));
    if(resource.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-.~/=?&")!=resource.npos ||
       path.find("//")!=path.npos || path.find("/../")!=path.npos || path.ends_with("/..") ||
       path.find("/./")!=path.npos || path.ends_with("/.")) return false;
    return true;
}
}

UrlPolicy UrlPolicy::load(const std::filesystem::path& file) {
    std::ifstream in(file,std::ios::binary);
    if(!in) throw std::runtime_error("Cannot open URL patterns file");
    std::string data(maxFile+1,'\0');
    in.read(data.data(),data.size());
    if(in.bad()) throw std::runtime_error("Cannot read URL patterns file");
    data.resize(static_cast<std::size_t>(in.gcount()));
    return parse(data);
}

UrlPolicy UrlPolicy::parse(std::string_view lines) {
    if(lines.size()>maxFile) throw std::invalid_argument("URL patterns file too large");
    if(lines.starts_with("\xef\xbb\xbf")) lines.remove_prefix(3);
    UrlPolicy policy;
    while(!lines.empty()) {
        auto end=lines.find('\n');
        auto rule=lines.substr(0,end);
        lines.remove_prefix(end==lines.npos?lines.size():end+1);
        auto first=rule.find_first_not_of(" \t\r");
        if(first==rule.npos || rule[first]=='#') continue;
        rule=rule.substr(first,rule.find_last_not_of(" \t\r")-first+1);
        if(!validRule(rule)) throw std::invalid_argument("Invalid URL pattern");
        policy.rules.emplace_back(rule);
    }
    return policy; // an empty list denies every external URL
}

bool UrlPolicy::allows(std::string_view url) const {
    if(url.empty() || url.size()>maxUrl) return false;
    for(std::string_view rule:rules) {
        auto part=rule.ends_with(digits)?digits:rule.ends_with(slug)?slug:std::string_view{};
        if(part.empty()) {
            if(url==rule) return true;
            continue;
        }
        rule.remove_suffix(part.size());
        if(url.starts_with(rule) && url.size()>rule.size() &&
           url.find_first_not_of(part==digits?numbers:token,rule.size())==url.npos) return true;
    }
    return false;
}

} // namespace anchor
