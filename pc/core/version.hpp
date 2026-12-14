// Номер этой версии и сравнение с выпущенной на GitHub.
#pragma once
#include <string>

namespace mx {

constexpr const char* kVersion = "1.3";
constexpr const char* kReleaseApi = "https://api.github.com/repos/Lorine-ui/Mixtape/releases/latest";
constexpr const char* kReleasePage = "https://github.com/Lorine-ui/Mixtape/releases/latest";

// «v1.10» новее «1.9»: сравниваются числа между точками, буква v впереди не в счёт.
inline bool newerVersion(const std::string& candidate, const std::string& current) {
    auto part = [](const std::string& s, std::size_t& i) {
        while (i < s.size() && (s[i] < '0' || s[i] > '9')) ++i;
        long n = 0;
        while (i < s.size() && s[i] >= '0' && s[i] <= '9') n = n * 10 + (s[i++] - '0');
        return n;
    };
    std::size_t a = 0, b = 0;
    while (a < candidate.size() || b < current.size()) {
        const long x = part(candidate, a), y = part(current, b);
        if (x != y) return x > y;
    }
    return false;
}

}  // namespace mx
