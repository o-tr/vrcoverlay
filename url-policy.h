#pragma once
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace anchor {

// Literal origin + literal path, optionally followed by one bounded alphabet.
// No regex engine or URL decoding on text supplied by a board.
class UrlPolicy {
public:
    static constexpr std::size_t maxUrl = 110;
    static UrlPolicy load(const std::filesystem::path& file);
    static UrlPolicy parse(std::string_view lines);
    bool allows(std::string_view url) const;
    const std::vector<std::string>& patterns() const { return rules; }
private:
    std::vector<std::string> rules;
};

} // namespace anchor
