// Рамки аватарки: всё рисуется линиями и многоугольниками, поэтому чётко при любом размере и без картинок.
#include <algorithm>
#include <cmath>
#include <vector>

#include "ui.hpp"
#include "imgui_internal.h"  // операторы ImVec2; после ui.hpp

namespace mx::ui {

namespace {

constexpr float kTau = 6.2831853f;
constexpr float kDown = kTau / 4.f;  // угол «вниз» на экране

ImVec2 polar(ImVec2 c, float a, float r) { return ImVec2(c.x + std::cos(a) * r, c.y + std::sin(a) * r); }
// Постоянное «случайное» число 0..1: неровности рисунка не должны дрожать от кадра к кадру.
float noise(int i, int salt) {
    const float v = std::sin(static_cast<float>(i) * 12.9898f + static_cast<float>(salt) * 78.233f) * 43758.547f;
    return v - std::floor(v);
}

// Четырёхконечная звёздочка (для «Звёзд»).
void sparkle(ImDrawList* dl, ImVec2 p, float s, ImU32 col) {
    const ImVec2 pts[8] = {{p.x, p.y - s},          {p.x + s * 0.3f, p.y - s * 0.3f}, {p.x + s, p.y},          {p.x + s * 0.3f, p.y + s * 0.3f},
                           {p.x, p.y + s},          {p.x - s * 0.3f, p.y + s * 0.3f}, {p.x - s, p.y},          {p.x - s * 0.3f, p.y - s * 0.3f}};
    dl->AddConcavePolyFilled(pts, 8, col);
}
// Сердечко: два круга и треугольник.
void heart(ImDrawList* dl, ImVec2 p, float s, ImU32 col) {
    dl->AddCircleFilled(ImVec2(p.x - s * 0.5f, p.y - s * 0.25f), s * 0.55f, col, 12);
    dl->AddCircleFilled(ImVec2(p.x + s * 0.5f, p.y - s * 0.25f), s * 0.55f, col, 12);
    dl->AddTriangleFilled(ImVec2(p.x - s * 1.03f, p.y - s * 0.05f), ImVec2(p.x + s * 1.03f, p.y - s * 0.05f), ImVec2(p.x, p.y + s * 1.05f), col);
}

// Шип: острый треугольник от окружности base наружу (len > 0) или внутрь (len < 0), lean — наклон кончика.
void spike(ImDrawList* dl, ImVec2 c, float a, float base, float len, float half, ImU32 col, float lean = 0.f) {
    const float da = half / std::max(1.f, base);
    dl->AddTriangleFilled(polar(c, a - da, base), polar(c, a + lean, base + len), polar(c, a + da, base), col);
}

// Мазок кистью по дуге: толстый в середине, к концам сходит на нет.
void brush(ImDrawList* dl, ImVec2 c, float rad, float a0, float a1, float width, ImU32 col, int salt) {
    constexpr int n = 48;
    ImVec2 pts[(n + 1) * 2];
    for (int i = 0; i <= n; ++i) {
        const float u = static_cast<float>(i) / n, a = a0 + (a1 - a0) * u;
        const float w = std::max(0.25f, width * std::pow(std::sin(u * kTau * 0.5f), 0.6f) * (0.75f + 0.5f * noise(i / 3, salt)));
        pts[i] = polar(c, a, rad + w * 0.5f);
        pts[n * 2 + 1 - i] = polar(c, a, rad - w * 0.5f);
    }
    dl->AddConcavePolyFilled(pts, (n + 1) * 2, col);
}

// «Корона»: колючий венец дугой, открытой снизу, с лучами-шипами разной длины.
void thornCrown(ImDrawList* dl, ImVec2 c, float r, float th, float t, ImU32 acc) {
    const ImU32 ink = IM_COL32(246, 242, 232, 255);
    const float gap = 0.62f, a0 = kDown + gap, span = kTau - gap * 2.f, R = r + th * 1.1f;
    constexpr int n = 23;
    for (int pass = 0; pass < 2; ++pass)  // сначала цветная тень, поверх — светлые шипы
        for (int i = 0; i < n; ++i) {
            const float u = (static_cast<float>(i) + 0.5f) / n;
            const float a = a0 + span * u + (noise(i, 1) - 0.5f) * 0.07f;
            const float top = std::sin(u * kTau * 0.5f);  // у макушки лучи длиннее
            float len = i % 4 == 3 ? 0.27f + 0.16f * top : i % 2 ? 0.20f + 0.07f * noise(i, 2) : 0.10f + 0.06f * noise(i, 3);
            len *= r * (1.f + 0.07f * std::sin(t * 2.1f + static_cast<float>(i) * 1.9f));
            const float half = std::max(0.8f, th * (i % 4 == 3 ? 1.0f : 0.7f));
            const float lean = (u - 0.5f) * 0.09f;
            if (pass == 0)
                spike(dl, c, a, R, len + th * 0.9f, half * 1.9f, alpha(acc, 0.55f), lean);
            else {
                spike(dl, c, a, R, len, half, ink, lean);
                if (i % 3 == 1) spike(dl, c, a + 0.06f, R, -r * (0.10f + 0.07f * noise(i, 4)), half * 0.7f, ink);
            }
        }
    brush(dl, c, R + th * 0.1f, a0 - 0.08f, a0 + span + 0.08f, th * 1.7f, ink, 5);
    brush(dl, c, R - th * 1.25f, a0 + 0.35f, a0 + span - 0.9f, th * 0.7f, alpha(ink, 0.85f), 6);
    brush(dl, c, R + th * 1.35f, a0 + span * 0.55f, a0 + span - 0.15f, th * 0.55f, alpha(acc, 0.95f), 7);
    for (int i = 0; i < 5; ++i)  // брызги
        dl->AddCircleFilled(polar(c, a0 + span * noise(i, 8), R + r * (0.16f + 0.2f * noise(i, 9))), std::max(0.7f, th * 0.35f * noise(i, 10) + 0.4f), ink, 8);
}

// Ромб-глаз: length вдоль окружности, open 0..1 — насколько открыт.
void eye(ImDrawList* dl, ImVec2 p, float a, float length, float open, float line, ImU32 pupil) {
    const ImVec2 rad(std::cos(a), std::sin(a)), tan(-rad.y, rad.x);
    const float h = length * 0.34f * std::max(0.08f, open);
    const ImVec2 q[4] = {p - tan * length * 0.5f, p + rad * h, p + tan * length * 0.5f, p - rad * h};
    dl->AddConvexPolyFilled(q, 4, IM_COL32(8, 6, 12, 255));
    dl->AddPolyline(q, 4, IM_COL32(238, 236, 244, 255), ImDrawFlags_Closed, line);
    if (open > 0.35f) {
        const float ph = h * 0.62f, pw = std::max(0.7f, length * 0.075f);
        const ImVec2 s[4] = {p - rad * ph, p + tan * pw, p + rad * ph, p - tan * pw};
        dl->AddConvexPolyFilled(s, 4, pupil);
    }
}

// «Глаза»: тёмное колючее облако, из которого смотрят (и моргают) ромбики.
void watchers(ImDrawList* dl, ImVec2 c, float r, float th, float t, ImU32 acc) {
    const ImU32 dark = mix(IM_COL32(16, 12, 24, 255), acc, 0.24f), edge = mix(IM_COL32(120, 112, 140, 255), acc, 0.5f);
    const ImU32 back = alpha(mix(dark, acc, 0.22f), 0.8f);
    for (int i = 0; i < 17; ++i)  // дальний слой: мелкие клочья, крутятся в другую сторону
        spike(dl, c, static_cast<float>(i) * kTau / 17.f - t * 0.08f, r * 1.02f, r * (0.18f + 0.22f * noise(i, 15)), r * 0.11f, back,
              (noise(i, 16) - 0.5f) * 0.3f);
    constexpr int n = 11;
    for (int i = 0; i < n; ++i) {
        const float a = static_cast<float>(i) * kTau / n + t * 0.12f + (noise(i, 11) - 0.5f) * 0.2f;
        const float len = r * (0.28f + 0.2f * noise(i, 12)) * (1.f + 0.08f * std::sin(t * 1.7f + static_cast<float>(i)));
        const float half = r * 0.2f, base = r * 1.04f, lean = (noise(i, 13) - 0.3f) * 0.22f, da = half / base;
        spike(dl, c, a, base, len, half, dark, lean);
        const ImVec2 tip = polar(c, a + lean, base + len);
        dl->AddLine(polar(c, a - da, base), tip, edge, std::max(1.f, th * 0.45f));
        dl->AddLine(tip, polar(c, a + da, base), edge, std::max(1.f, th * 0.45f));
    }
    dl->AddCircle(c, r + th * 0.9f, dark, 64, th * 2.2f);
    static const float kAt[] = {-2.55f, -1.15f, -0.15f, 0.95f, 2.0f, 3.05f};
    static const float kLen[] = {0.70f, 0.52f, 0.40f, 0.64f, 0.46f, 0.38f};
    for (int i = 0; i < 6; ++i) {
        const float phase = std::fmod(t * 0.23f + noise(i, 14), 1.f);  // редкое моргание, у каждого своё
        const float open = phase > 0.93f ? std::fabs(phase - 0.965f) / 0.035f : 1.f;
        const float a = kAt[i] + 0.05f * std::sin(t * 0.8f + static_cast<float>(i) * 2.f);
        eye(dl, polar(c, a, r + th * 1.5f), a, r * kLen[i], open, std::max(1.f, th * 0.55f), acc);
    }
}

// Колючий стебель: волнистое кольцо с шипами наружу и внутрь.
void vine(ImDrawList* dl, ImVec2 c, float rad, float wave, int waves, float phase, float width, float thorn, ImU32 col, int salt) {
    constexpr int n = 96;
    ImVec2 pts[n];
    for (int i = 0; i < n; ++i) {
        const float a = static_cast<float>(i) * kTau / n;
        pts[i] = polar(c, a, rad + wave * std::sin(a * static_cast<float>(waves) + phase));
    }
    dl->AddPolyline(pts, n, col, ImDrawFlags_Closed, width);
    constexpr int m = 17;
    for (int i = 0; i < m; ++i) {
        const float a = (static_cast<float>(i) + noise(i, salt) * 0.6f) * kTau / m;
        const float at = rad + wave * std::sin(a * static_cast<float>(waves) + phase);
        const float dir = noise(i, salt + 1) > 0.35f ? 1.f : -1.f;
        spike(dl, c, a, at, dir * thorn * (0.7f + 0.6f * noise(i, salt + 2)), width * 0.9f, col, 0.09f);
    }
}

void leaf(ImDrawList* dl, ImVec2 p, float a, float len, ImU32 col) {
    const ImVec2 d(std::cos(a), std::sin(a)), s(-d.y, d.x);
    const ImVec2 q[6] = {p, p + d * len * 0.35f + s * len * 0.28f, p + d * len * 0.75f + s * len * 0.18f,
                         p + d * len, p + d * len * 0.7f - s * len * 0.22f, p + d * len * 0.3f - s * len * 0.24f};
    dl->AddConvexPolyFilled(q, 6, col);
    dl->AddLine(p, p + d * len * 0.8f, alpha(IM_COL32(0, 0, 0, 255), 0.35f), 1.f);
}

// Роза сверху: лепестки по кругу и закрученная серединка.
void rose(ImDrawList* dl, ImVec2 p, float s, ImU32 col, float spin) {
    const ImU32 deep = mix(col, IM_COL32(20, 0, 10, 255), 0.55f), light = mix(col, IM_COL32(255, 220, 225, 255), 0.3f);
    for (int i = 0; i < 5; ++i) {
        const ImVec2 q = polar(p, spin + static_cast<float>(i) * kTau / 5.f, s * 0.5f);
        dl->AddCircleFilled(q, s * 0.62f, deep, 20);
        dl->AddCircleFilled(q, s * 0.53f, mix(col, deep, 0.22f), 20);
    }
    dl->AddCircleFilled(p, s * 0.68f, col, 24);
    for (int i = 0; i < 4; ++i) {
        const float k = static_cast<float>(i), a = spin + k * 2.2f;
        dl->PathArcTo(p, s * (0.56f - 0.13f * k), a, a + 3.7f, 16);
        dl->PathStroke(i % 2 ? light : deep, ImDrawFlags_None, std::max(1.f, s * 0.11f));
    }
    dl->AddCircleFilled(p, std::max(0.7f, s * 0.1f), deep, 8);
}

// «Розы»: два переплетённых стебля и два букета по диагонали.
void roseWreath(ImDrawList* dl, ImVec2 c, float r, float th, float t, ImU32 bloom) {
    const float R = r + th * 1.5f, w = std::max(1.3f, th * 0.85f);
    vine(dl, c, R, th * 0.95f, 6, 0.4f, w, r * 0.15f, IM_COL32(108, 64, 74, 255), 20);
    vine(dl, c, R, th * 0.95f, 6, 3.5f, w * 0.85f, r * 0.13f, IM_COL32(146, 96, 92, 255), 30);
    const ImU32 green = IM_COL32(66, 112, 78, 255), green2 = IM_COL32(92, 138, 90, 255);
    const float sway = 0.05f * std::sin(t * 1.4f);
    struct L { float at, turn, len; };
    static const L kLeaves[] = {{3.30f, 0.9f, 0.34f}, {3.55f, -1.2f, 0.30f}, {4.55f, 0.7f, 0.36f}, {4.30f, -1.1f, 0.24f},
                                {0.25f, -0.8f, 0.32f}, {1.25f, 0.9f, 0.34f},  {1.00f, -1.3f, 0.24f}, {2.30f, 1.2f, 0.22f}};
    int i = 0;
    for (const L& l : kLeaves) leaf(dl, polar(c, l.at, R), l.at + l.turn + sway, r * l.len, i++ % 2 ? green : green2);
    struct B { float at, off, s; };
    static const B kBlooms[] = {{3.65f, 0.02f, 0.15f}, {4.25f, 0.03f, 0.18f}, {3.95f, 0.06f, 0.27f},
                                {1.05f, 0.04f, 0.17f}, {0.65f, 0.05f, 0.25f}, {5.65f, 0.0f, 0.12f}};
    int j = 0;
    for (const B& b : kBlooms) rose(dl, polar(c, b.at, R + r * b.off), r * b.s, bloom, noise(j++, 40) * kTau);
}

// «Вихрь»: пучок небрежных штрихов, кружащих с разной скоростью.
void scribble(ImDrawList* dl, ImVec2 c, float r, float th, float t, ImU32 acc) {
    const ImU32 cols[5] = {white(0.95f), white(0.4f), acc, alpha(acc, 0.55f), IM_COL32(196, 190, 214, 170)};
    for (int i = 0; i < 30; ++i) {
        const float dir = i % 5 == 0 ? -1.f : 1.f;
        const float a0 = noise(i, 50) * kTau + t * dir * (0.25f + 0.55f * noise(i, 51));
        const float rad = r + th * (0.4f + 3.3f * noise(i, 52));
        const ImVec2 off = polar(c, noise(i, 53) * kTau, th * 1.7f * noise(i, 54));
        dl->PathArcTo(off, rad, a0, a0 + 1.4f + 2.2f * noise(i, 55), 32);
        dl->PathStroke(cols[i % 5], ImDrawFlags_None, std::max(1.f, th * (0.3f + 0.55f * noise(i, 56))));
    }
}

// Картинка из квадратиков: '#' — закрашенный.
void pixels(ImDrawList* dl, ImVec2 center, float cell, const char* const* rows, int n, ImU32 col) {
    int w = 0;
    while (rows[0][w]) ++w;
    const ImVec2 o(center.x - cell * static_cast<float>(w) * 0.5f, center.y - cell * static_cast<float>(n) * 0.5f);
    for (int pass = 0; pass < 2; ++pass)  // сначала тёмная обводка
        for (int y = 0; y < n; ++y)
            for (int x = 0; x < w; ++x) {
                if (rows[y][x] != '#') continue;
                const float g = pass == 0 ? cell * 0.6f : 0.f;
                const ImVec2 p(o.x + cell * static_cast<float>(x), o.y + cell * static_cast<float>(y));
                dl->AddRectFilled(p - ImVec2(g, g), p + ImVec2(cell + 0.3f + g, cell + 0.3f + g), pass == 0 ? IM_COL32(14, 10, 22, 255) : col);
            }
}

// «Аркада»: клетчатое кольцо, пиксельные нота и искры.
void arcade(ImDrawList* dl, ImVec2 c, float r, float th, float t, ImU32 acc) {
    const ImU32 cream = IM_COL32(255, 244, 214, 255), a2 = mix(acc, IM_COL32(40, 10, 60, 255), 0.2f);
    const float in = r + th * 0.2f, band = th * 1.35f;
    for (int i = 3; i >= 1; --i)  // мягкое свечение
        dl->AddCircle(c, in + band * 1.7f, alpha(acc, 0.13f), 64, th * 0.9f * static_cast<float>(i));
    constexpr int n = 30;
    for (int ring = 0; ring < 2; ++ring)
        for (int i = 0; i < n; ++i) {
            const float a0 = static_cast<float>(i) * kTau / n + t * 0.25f, a1 = a0 + kTau / n;
            const float rr = in + band * (static_cast<float>(ring) + 0.5f);
            dl->PathArcTo(c, rr, a0 - 0.004f, a1 + 0.004f, 4);
            dl->PathStroke((i + ring) % 2 ? a2 : cream, ImDrawFlags_None, band + 0.4f);
        }
    static const char* const kNote[] = {"...##.", "...###", "...#.#", "...#..", ".###..", "####..", ".##..."};
    static const char* const kSpark[] = {"..#..", "..#..", "#####", "..#..", "..#.."};
    const float cell = std::max(1.f, r * 0.075f), bob = std::sin(t * 2.4f) * cell * 0.6f;
    pixels(dl, polar(c, 2.35f, r + th * 1.9f) + ImVec2(0, bob), cell, kNote, 7, cream);
    const float tw = 0.8f + 0.2f * std::sin(t * 4.f);
    pixels(dl, polar(c, -0.72f, r + th * 2.3f), cell * 1.15f * tw, kSpark, 5, cream);
    pixels(dl, polar(c, -0.18f, r + th * 2.9f), cell * 0.65f * (1.8f - tw), kSpark, 5, acc);
}

// «Лучи»: золотой нимб с длинными и короткими лучами.
void rays(ImDrawList* dl, ImVec2 c, float r, float th, float t) {
    const ImU32 gold = IM_COL32(255, 206, 96, 255), pale = IM_COL32(255, 240, 190, 255);
    const float R = r + th * 1.1f;
    constexpr int n = 28;
    for (int i = 0; i < n; ++i) {
        const float a = static_cast<float>(i) * kTau / n + t * 0.15f;
        const float pulse = 1.f + 0.14f * std::sin(t * 2.6f + static_cast<float>(i % 4) * 1.6f);
        const float len = r * (i % 4 == 0 ? 0.46f : i % 2 == 0 ? 0.30f : 0.15f) * pulse;
        spike(dl, c, a, R, len, std::max(0.8f, th * 0.75f), i % 4 == 0 ? pale : gold);
    }
    dl->AddCircle(c, R, gold, 64, th * 1.1f);
    dl->AddCircle(c, R - th * 1.2f, alpha(pale, 0.7f), 64, std::max(1.f, th * 0.35f));
}

}  // namespace

const char* const Ui::kFrameNames[Profile::kFrameCount] = {
    "Без рамки", "Кольцо",   "Неон",   "Двойная", "Пунктир",     "Радуга", "Пульс", "Звёзды", "Орбита", "Корона",
    "Сердечки",  "Золото",   "Глаза",  "Розы",    "Букет",       "Вихрь",  "Аркада", "Лучи",  "Терновник"};

// Рамка вокруг аватарки (кроме «Неона» всё рисуется поверх картинки; свечение «Неона» — под ней, см. drawAvatarOf).
void Ui::drawFrame(ImDrawList* dl, ImVec2 c, float r, int fr, ImU32 col) {
    if (fr <= 0) return;
    const float t = calm() ? 0.f : time_;
    const float th = std::max(1.6f, r * 0.07f);
    const float R = r + th * 1.4f;
    const ImU32 gold = IM_COL32(255, 200, 70, 255);
    switch (fr) {
        case 1: dl->AddCircle(c, R, col, 48, th); break;
        case 2: dl->AddCircle(c, R, white(0.9f), 48, th); break;
        case 3:
            dl->AddCircle(c, R, col, 48, th);
            dl->AddCircle(c, R + th * 2.6f, alpha(col, 0.55f), 56, th * 0.8f);
            break;
        case 4: {
            const int n = 14;
            for (int i = 0; i < n; ++i) {
                const float a0 = t * 0.6f + static_cast<float>(i) * kTau / n;
                dl->PathArcTo(c, R + th * 0.4f, a0, a0 + kTau / n * 0.55f, 6);
                dl->PathStroke(col, ImDrawFlags_None, th * 1.1f);
            }
            break;
        }
        case 5: {
            const int n = 36;
            for (int i = 0; i < n; ++i) {
                const float a0 = static_cast<float>(i) * kTau / n;
                const float hue = std::fmod(static_cast<float>(i) * 10.f + t * 60.f, 360.f);
                dl->PathArcTo(c, R, a0 - 0.02f, a0 + kTau / n + 0.02f, 4);
                dl->PathStroke(u32(hsl(hue, 0.85f, 0.62f)), ImDrawFlags_None, th * 1.2f);
            }
            break;
        }
        case 6:
            dl->AddCircle(c, R, col, 48, th);
            for (int k = 0; k < 2; ++k) {
                const float ph = std::fmod(t * 0.7f + static_cast<float>(k) * 0.5f, 1.f);
                dl->AddCircle(c, R + ph * r * 0.55f, alpha(col, (1.f - ph) * 0.7f), 56, th * 0.8f);
            }
            break;
        case 7:
            dl->AddCircle(c, R, alpha(col, 0.5f), 48, th * 0.8f);
            for (int i = 0; i < 4; ++i) {
                const float a = t * 0.8f + static_cast<float>(i) * kTau / 4.f;
                const float tw = calm() ? 1.f : 0.75f + 0.25f * std::sin(t * 3.f + static_cast<float>(i) * 1.7f);
                sparkle(dl, ImVec2(c.x + std::cos(a) * (R + th), c.y + std::sin(a) * (R + th)), r * 0.2f * tw, white(0.95f));
            }
            break;
        case 8: {
            dl->AddCircle(c, R, alpha(col, 0.4f), 48, th * 0.8f);
            for (int i = 6; i >= 0; --i) {
                const float a = t * 1.6f - static_cast<float>(i) * 0.16f;
                dl->AddCircleFilled(ImVec2(c.x + std::cos(a) * R, c.y + std::sin(a) * R), th * (1.9f - 0.2f * static_cast<float>(i)),
                                    i == 0 ? white(0.97f) : alpha(col, 0.75f - 0.1f * static_cast<float>(i)), 12);
            }
            break;
        }
        case 9: thornCrown(dl, c, r, th, t, col); break;
        case 10:
            dl->AddCircle(c, R, alpha(col, 0.8f), 48, th);
            for (int i = 0; i < 6; ++i) {
                const float a = -1.5708f + static_cast<float>(i) * kTau / 6.f;
                const float bob = calm() ? 0.f : std::sin(t * 2.f + static_cast<float>(i)) * th * 0.5f;
                heart(dl, ImVec2(c.x + std::cos(a) * (R + th * 1.6f + bob), c.y + std::sin(a) * (R + th * 1.6f + bob)), r * 0.1f, i % 2 ? col : IM_COL32(255, 120, 150, 255));
            }
            break;
        case 11:
            dl->AddCircle(c, R, gold, 48, th * 1.9f);
            dl->AddCircle(c, R - th * 0.5f, IM_COL32(255, 245, 200, 200), 48, th * 0.5f);
            break;
        case 12: watchers(dl, c, r, th, t, col); break;
        case 13: roseWreath(dl, c, r, th, t, IM_COL32(206, 30, 52, 255)); break;
        case 14: roseWreath(dl, c, r, th, t, col); break;
        case 15: scribble(dl, c, r, th, t, col); break;
        case 16: arcade(dl, c, r, th, t, col); break;
        case 17: rays(dl, c, r, th, t); break;
        case 18:
            vine(dl, c, r + th * 1.3f, th * 1.1f, 7, t * 0.5f, std::max(1.3f, th * 0.9f), r * 0.24f, col, 60);
            vine(dl, c, r + th * 1.3f, th * 1.1f, 5, 2.f - t * 0.35f, std::max(1.f, th * 0.65f), r * 0.19f, white(0.82f), 70);
            break;
        default: break;
    }
}

}  // namespace mx::ui
