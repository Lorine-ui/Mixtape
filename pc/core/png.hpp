// Простой PNG без сжатия (RGBA 8 бит): для сохранения карточки «Итоги месяца».
#pragma once
#include <algorithm>
#include <cstdint>
#include <string>

namespace mx {

inline std::string encodePng(const unsigned char* rgba, int w, int h) {
    auto be = [](std::string& s, uint32_t v) { for (int i = 3; i >= 0; --i) s.push_back(static_cast<char>((v >> (8 * i)) & 0xff)); };
    auto chunk = [&](std::string& out, const char* type, const std::string& data) {
        be(out, static_cast<uint32_t>(data.size()));
        const std::string body = type + data;
        uint32_t c = 0xffffffffu;
        for (unsigned char ch : body) {
            c ^= ch;
            for (int k = 0; k < 8; ++k) c = (c >> 1) ^ (0xedb88320u & (0u - (c & 1u)));
        }
        out += body;
        be(out, c ^ 0xffffffffu);
    };
    std::string raw;
    for (int y = 0; y < h; ++y) {
        raw.push_back(0);  // строка без фильтра
        raw.append(reinterpret_cast<const char*>(rgba) + static_cast<std::size_t>(y) * w * 4, static_cast<std::size_t>(w) * 4);
    }
    std::string z = "\x78\x01";
    for (std::size_t pos = 0; pos < raw.size(); pos += 65535) {
        const std::size_t n = std::min<std::size_t>(65535, raw.size() - pos);
        z.push_back(pos + n >= raw.size() ? 1 : 0);
        z.push_back(static_cast<char>(n & 0xff)); z.push_back(static_cast<char>(n >> 8));
        z.push_back(static_cast<char>(~n & 0xff)); z.push_back(static_cast<char>((~n >> 8) & 0xff));
        z.append(raw, pos, n);
    }
    uint32_t a = 1, b = 0;
    for (unsigned char ch : raw) { a = (a + ch) % 65521; b = (b + a) % 65521; }
    be(z, (b << 16) | a);

    std::string ihdr;
    be(ihdr, static_cast<uint32_t>(w));
    be(ihdr, static_cast<uint32_t>(h));
    ihdr += std::string("\x08\x06\x00\x00\x00", 5);
    std::string out("\x89PNG\r\n\x1a\n", 8);
    chunk(out, "IHDR", ihdr);
    chunk(out, "IDAT", z);
    chunk(out, "IEND", std::string());
    return out;
}

}  // namespace mx
