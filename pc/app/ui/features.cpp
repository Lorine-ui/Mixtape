// Очередь «Что дальше», караоке и карточка «Итоги месяца».
#include "parsers.hpp"
#include <algorithm>
#include <functional>
#include <cmath>
#include <string>
#include <vector>

#include "i18n.hpp"
#include "png.hpp"
#include "stats.hpp"
#include "text.hpp"
#include "ui.hpp"
#include "imgui_internal.h"

namespace mx::ui {

// ---------- очередь ----------

void Ui::modalQueue(ImVec2 o, ImVec2 sz) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    float x = o.x + 28, w = sz.x - 56, y = o.y + 24;
    drawText(dl, F_.bold, 24.f, ImVec2(x, y), white(0.98f), "Что дальше");
    drawText(dl, F_.regular, 13.f, ImVec2(x, y + 36), white(0.55f), "Сейчас играет и то, что будет после", w);
    y += 70;
    const Queue& q = app_.queue;
    const int n = static_cast<int>(q.ids.size()), from = std::max(0, q.index);
    ImGui::SetCursorScreenPos(ImVec2(x, y));
    ImGui::BeginChild("##qList", ImVec2(w, sz.y - (y - o.y) - 20), ImGuiChildFlags_None, ImGuiWindowFlags_NoBackground);
    touchScroll();
    ImDrawList* cd = ImGui::GetWindowDrawList();
    float cy = y - ImGui::GetScrollY();
    const float rowH = 56.f;
    int play = -1, drop = -1, mv = 0, mvAt = -1;
    if (n == 0 || q.index < 0) {
        drawText(cd, F_.regular, 14.f, ImVec2(x, cy + 8), white(0.6f), "Очередь пуста: включите любую песню.", w);
    } else {
        for (int i = from; i < n && i < from + 100; ++i) {
            const Track* t = app_.getTrack(q.ids[static_cast<std::size_t>(i)]);
            if (!t) continue;
            const bool now = i == q.index;
            ImGui::PushID(i);
            const float btnW = now ? 0.f : 102.f;
            Hit h = hit("##qRow", ImVec2(x, cy), ImVec2(w - btnW - 8, rowH - 6));
            const float k = hv(h.id, h.hovered);
            cd->AddRectFilled(ImVec2(x, cy), ImVec2(x + w - 8, cy + rowH - 6), now ? alpha(pal_.acc, 0.14f) : white(0.035f + 0.05f * k), radius(12.f));
            drawCover(cd, *t, ImVec2(x + 8, cy + 5), 40.f, radius(8.f));
            twoLines(cd, x + 58, cy + 25, w - 58 - btnW - 18, t->title, 14.f, now ? pal_.acc : white(0.95f), t->artist, 12.f, white(0.5f));
            if (h.clicked) play = i;
            if (!now) {
                const float bx = x + w - 8 - btnW + 16;
                // стрелки порядка
                auto arrow = [&](const char* id, float cx, int dir) {
                    const bool can = dir < 0 ? i > q.index + 1 : i + 1 < n;
                    Hit a = hit(id, ImVec2(cx - 15, cy + 10), ImVec2(30, 30));
                    const ImU32 col = white(!can ? 0.18f : a.hovered ? 1.f : 0.6f);
                    const float ay = cy + 25, s = dir < 0 ? -1.f : 1.f;
                    cd->AddLine(ImVec2(cx - 6, ay - 3 * s), ImVec2(cx, ay + 3 * s), col, 2.f);
                    cd->AddLine(ImVec2(cx, ay + 3 * s), ImVec2(cx + 6, ay - 3 * s), col, 2.f);
                    if (a.clicked && can) { mv = dir; mvAt = i; }
                };
                arrow("##qUp", bx, -1);
                arrow("##qDn", bx + 32, 1);
                if (iconButton("##qDel", cd, ImVec2(bx + 66, cy + 25), 30.f, Icon::Close, false, "Убрать из очереди")) drop = i;
            }
            ImGui::PopID();
            cy += rowH;
        }
        if (q.index + 1 >= n) drawText(cd, F_.regular, 13.f, ImVec2(x, cy + 6), white(0.5f), "Дальше ничего нет. Добавьте песни кнопкой «+» в списке.", w);
    }
    ImGui::SetCursorScreenPos(ImVec2(x, cy + 30));
    ImGui::Dummy(ImVec2(1, 1));
    ImGui::EndChild();
    // меняем очередь после обхода списка
    if (mvAt >= 0) app_.queueMove(mvAt, mv);
    else if (drop >= 0) app_.queueRemove(drop);
    else if (play >= 0) app_.queuePlay(play);
}

// ---------- караоке ----------

namespace {
int letters(const char* a, const char* b) {
    int n = 0;
    for (; a < b; ++a) if ((static_cast<unsigned char>(*a) & 0xC0) != 0x80) ++n;
    return n;
}
}  // namespace


// ---------- эффекты появления слов и строк в тексте песни ----------

// Строка, разбитая по словам на ряды не шире wrap (для эффектов, которые рисуют по буквам, и для выравнивания по центру).
std::vector<std::string> wrapRows(ImFont* f, float fs, const std::string& s, float wrap) {
    std::vector<std::string> rows;
    if (wrap <= 0.f || s.empty()) { rows.push_back(s); return rows; }
    std::string cur;
    std::size_t i = 0;
    while (i < s.size()) {
        std::size_t e = s.find(' ', i);
        if (e == std::string::npos) e = s.size();
        const std::string word = s.substr(i, e - i);
        const std::string tryRow = cur.empty() ? word : cur + " " + word;
        if (!cur.empty() && measureLit(f, fs, tryRow).x > wrap) { rows.push_back(cur); cur = word; }
        else cur = tryRow;
        i = e + 1;
    }
    rows.push_back(cur);
    return rows;
}

namespace {
float hash01(int n) {
    unsigned h = static_cast<unsigned>(n) * 2654435761u;
    h ^= h >> 15; h *= 2246822519u; h ^= h >> 13;
    return static_cast<float>(h & 0xFFFFu) / 65535.f;
}
float backOut(float t) {  // с небольшим перелётом
    const float c = 1.70158f, u = t - 1.f;
    return 1.f + (c + 1.f) * u * u * u + c * u * u;
}
}  // namespace

// Строка или слово с эффектом. k: 0 — ещё «не пришло», 1 — на своём месте (у «размытия» у строк: 1 — в фокусе).
// Стили: 1 размытие, 2 проявление, 3 подъём, 4 печать, 5 рост, 6 волна, 7 сборка, 8 сдвиг, 9 свечение, 10 шторка, 11 мерцание.
// raw — рисовать как есть, без перевода и переноса (слова в караоке).
void Ui::animText(ImDrawList* dl, ImFont* f, float fs, ImVec2 p, ImU32 col, const std::string& s, int style, float k, float wrap,
                  bool raw, bool keepAlpha) {
    k = clamp01(k);
    const float e = k * k * k * (k * (k * 6.f - 15.f) + 10.f);  // плавное начало и плавный конец
    const float P = lyPower();
    auto put = [&](float size, ImVec2 q, ImU32 c, const std::string& t) {
        drawLit(dl, f, size, q, c, t, raw ? 0.f : wrap);
    };
    const float pitch = measureLit(f, fs, "Ag").y;
    // по буквам: each(номер, всего, позиция, буква)
    auto letters = [&](const std::function<void(int, int, ImVec2, const std::string&)>& each) {
        const auto rows = raw ? std::vector<std::string>{s} : wrapRows(f, fs, s, wrap);
        int n = 0;
        for (const auto& r : rows) for (unsigned char ch : r) if ((ch & 0xC0) != 0x80) ++n;
        int idx = 0;
        float y0 = p.y;
        for (const auto& r : rows) {
            for (std::size_t a = 0; a < r.size();) {
                std::size_t b = a + 1;
                while (b < r.size() && (static_cast<unsigned char>(r[b]) & 0xC0) == 0x80) ++b;
                const float cx = p.x + (a ? measureLit(f, fs, r.substr(0, a)).x : 0.f);
                each(idx, n, ImVec2(cx, y0), r.substr(a, b - a));
                ++idx;
                a = b;
            }
            y0 += pitch;
        }
    };
    switch (style) {
        case 1: {  // размытие: несколько копий вокруг, пока слово не «встанет в фокус»
            const float r = (1.f - e) * fs * 0.16f * P;
            const ImU32 c = keepAlpha ? col : alpha(col, 0.35f + 0.65f * e);
            const float sharp = clamp01(1.f - r / 2.2f);
            put(fs, p, alpha(c, 0.2f + 0.8f * sharp), s);
            if (sharp >= 1.f) break;
            static const ImVec2 dir[8] = {{1, 0}, {0.7071f, 0.7071f}, {0, 1}, {-0.7071f, 0.7071f},
                                          {-1, 0}, {-0.7071f, -0.7071f}, {0, -1}, {0.7071f, -0.7071f}};
            const ImU32 cb = alpha(c, 0.2f * (1.f - sharp));
            for (const ImVec2& d : dir) put(fs, ImVec2(p.x + d.x * r, p.y + d.y * r), cb, s);
            break;
        }
        case 2:
            put(fs, p, alpha(col, 0.1f + 0.9f * e), s);
            break;
        case 3:
            put(fs, ImVec2(p.x, p.y + (1.f - e) * fs * 0.5f * P), alpha(col, 0.1f + 0.9f * e), s);
            break;
        case 4: {  // по буквам; у слов без переноса остаток виден бледным
            int n = 0;
            for (unsigned char ch : s) if ((ch & 0xC0) != 0x80) ++n;
            const int shown = static_cast<int>(k * static_cast<float>(n) + (k > 0.f ? 0.999f : 0.f));
            std::size_t cut = 0;
            for (int seen = 0; cut < s.size();) {
                if ((static_cast<unsigned char>(s[cut]) & 0xC0) != 0x80) { if (seen == shown) break; ++seen; }
                ++cut;
            }
            const std::string head = s.substr(0, cut);
            if (!head.empty()) put(fs, p, col, head);
            if (raw && cut < s.size()) {
                const float hw = head.empty() ? 0.f : measureLit(f, fs, head).x;
                put(fs, ImVec2(p.x + hw, p.y), alpha(col, 0.14f), s.substr(cut));
            }
            break;
        }
        case 5: {  // рост: слово вырастает из меньшего размера
            const float size = fs * std::max(0.3f, 1.f - 0.45f * P * (1.f - e));
            float x = p.x;
            if (raw) {
                const float full = measureLit(f, fs, s).x;
                x += (full - full * (size / fs)) / 2.f;
            }
            put(size, ImVec2(x, p.y + (fs - size) * 0.8f), alpha(col, 0.12f + 0.88f * e), s);
            break;
        }
        case 6:    // волна: буквы по очереди всплывают снизу с небольшим перелётом
        case 7: {  // сборка: буквы слетаются на место из разных сторон
            const float span = 7.f;
            letters([&](int idx, int n, ImVec2 q, const std::string& ch) {
                const float kj = clamp01((k * (static_cast<float>(n) + span) - static_cast<float>(idx)) / span);
                const float ej = kj * kj * (3.f - 2.f * kj);
                float dx = 0.f, dy = 0.f;
                if (style == 6) {
                    dy = (1.f - backOut(kj)) * fs * 0.7f * P;
                } else {
                    dx = (hash01(idx * 2 + 1) - 0.5f) * fs * 3.2f * P * (1.f - ej);
                    dy = (hash01(idx * 2 + 2) - 0.5f) * fs * 2.4f * P * (1.f - ej);
                }
                drawLit(dl, f, fs, ImVec2(q.x + dx, q.y + dy), alpha(col, 0.06f + 0.94f * ej), ch);
            });
            break;
        }
        case 8:  // сдвиг: слово выезжает слева
            put(fs, ImVec2(p.x - (1.f - e) * fs * 1.6f * P, p.y), alpha(col, 0.1f + 0.9f * e), s);
            break;
        case 9: {  // свечение: сначала яркий ореол вокруг, потом он гаснет и остаётся чёткий текст
            const float h = 1.f - e;
            put(fs, p, alpha(col, 0.25f + 0.75f * e), s);
            if (h > 0.02f) {
                static const ImVec2 dir[8] = {{1, 0}, {0.7071f, 0.7071f}, {0, 1}, {-0.7071f, 0.7071f},
                                              {-1, 0}, {-0.7071f, -0.7071f}, {0, -1}, {0.7071f, -0.7071f}};
                for (float rr : {2.f, 4.5f})
                    for (const ImVec2& d : dir) put(fs, ImVec2(p.x + d.x * rr * P, p.y + d.y * rr * P), alpha(pal_.acc, 0.1f * h), s);
            }
            break;
        }
        case 10: {  // шторка: текст открывается слева направо с мягким краем
            const auto rows = raw ? std::vector<std::string>{s} : wrapRows(f, fs, s, wrap);
            std::vector<float> rw;
            float total = 0.f;
            for (const auto& r : rows) { rw.push_back(measureLit(f, fs, r).x); total += rw.back(); }
            const float reveal = e * total;
            float acc = 0.f, y0 = p.y;
            for (std::size_t i = 0; i < rows.size(); ++i) {
                drawLit(dl, f, fs, ImVec2(p.x, y0), alpha(col, 0.14f), rows[i]);
                const float vis = std::clamp(reveal - acc, 0.f, rw[i]);
                if (vis > 0.f) {
                    const bool whole = vis >= rw[i] - 0.5f;
                    const float solid = whole ? rw[i] + 4.f : std::max(0.f, vis - 12.f);
                    dl->PushClipRect(ImVec2(p.x - 2.f, y0 - 2.f), ImVec2(p.x + solid, y0 + pitch + 2.f), true);
                    drawLit(dl, f, fs, ImVec2(p.x, y0), col, rows[i]);
                    dl->PopClipRect();
                    if (!whole)
                        for (int j = 0; j < 3; ++j) {
                            const float x0 = p.x + solid + static_cast<float>(j) * 4.f;
                            dl->PushClipRect(ImVec2(x0, y0 - 2.f), ImVec2(std::min(x0 + 4.f, p.x + vis), y0 + pitch + 2.f), true);
                            drawLit(dl, f, fs, ImVec2(p.x, y0), alpha(col, 0.75f - 0.25f * static_cast<float>(j)), rows[i]);
                            dl->PopClipRect();
                        }
                }
                acc += rw[i];
                y0 += pitch;
            }
            break;
        }
        case 11: {  // мерцание: как неисправная вывеска, пока не загорится ровно
            const float fl = 0.5f + 0.5f * std::sin(time_ * 52.f + static_cast<float>(s.size()) * 1.7f);
            const float a0 = (0.25f + 0.75f * fl) * (0.2f + 0.8f * k);
            put(fs, p, alpha(col, a0 + (1.f - a0) * e * e), s);
            break;
        }
        default:
            put(fs, p, col, s);
    }
}

// Шаг сглаживания строк: у каждой строки своё число 0..1, оно плавно догоняет цель по времени кадра,
// поэтому эффект идёт ровно, даже если позиция песни обновляется рывками, и доигрывается на паузе.
void Ui::stepLyricAnim(int cur, int n, int style) {
    const bool blurOthers = style == 1 && setting("lyBlurOthers", true);
    if (static_cast<int>(lyK_.size()) != n || lyStyle_ != style) {
        lyK_.assign(static_cast<std::size_t>(std::max(0, n)), blurOthers ? 0.f : 1.f);
        lyStyle_ = style;
        lyCur_ = -2;
    }
    if (cur != lyCur_) {
        if (cur >= 0 && cur < n && (style != 1 || !blurOthers)) lyK_[static_cast<std::size_t>(cur)] = 0.f;  // новая строка появляется заново
        lyCur_ = cur;
    }
    const float a = 1.f - std::exp(-9.f * lySpeed() * dt_);
    for (int i = 0; i < n; ++i) {
        const float target = blurOthers ? (i == cur ? 1.f : 0.f) : 1.f;
        float& v = lyK_[static_cast<std::size_t>(i)];
        v += (target - v) * a;
    }
}

float Ui::lineAnimK(int i, int cur, double tt, int style) const {
    const auto& ln = app_.ly.data.lines;
    if (cur < 0 || cur >= static_cast<int>(ln.size())) return style == 1 && setting("lyBlurOthers", true) ? 0.f : 1.f;
    if (style == 4) {
        if (i != cur) return 1.f;
        const double st = ln[static_cast<std::size_t>(cur)].t;
        const double next = cur + 1 < static_cast<int>(ln.size()) ? ln[static_cast<std::size_t>(cur + 1)].t : st + 6.0;
        int n = 0;
        for (unsigned char ch : ln[static_cast<std::size_t>(cur)].text) if ((ch & 0xC0) != 0x80) ++n;
        const double len = std::max(0.4, std::min(next - st, (0.6 + n * 0.085) / lySpeed()));
        return clamp01(static_cast<float>((tt - st) / len));
    }
    return i >= 0 && i < static_cast<int>(lyK_.size()) ? lyK_[static_cast<std::size_t>(i)] : 1.f;
}

ImU32 Ui::lyHi(bool karaoke) const {
    static const ImU32 cols[6] = {0, IM_COL32(255, 255, 255, 255), IM_COL32(255, 210, 106, 255), IM_COL32(120, 235, 190, 255),
                                  IM_COL32(255, 140, 190, 255), IM_COL32(120, 200, 255, 255)};
    const int i = std::max(0, std::min(5, static_cast<int>(app_.lib.getNum("lyColor", 0))));
    return i == 0 ? (karaoke && lightTheme() ? white(1.f) : pal_.acc) : cols[i];
}

// Доля строки, уже «спетая» по буквам: по меткам слов, если они есть, иначе равномерно по длине строки.
float Ui::lineFill(int cur, double tt) const {
    const auto& lines = app_.ly.data.lines;
    if (cur < 0 || cur >= static_cast<int>(lines.size())) return 0.f;
    const LyricLine& ln = lines[static_cast<std::size_t>(cur)];
    if (!ln.words.empty()) {
        int total = 0;
        for (const auto& w : ln.words) total += letters(w.text.c_str(), w.text.c_str() + w.text.size());
        if (total <= 0) return 1.f;
        double acc = 0;
        for (const auto& w : ln.words) {
            const int n = letters(w.text.c_str(), w.text.c_str() + w.text.size());
            if (tt < w.t) return static_cast<float>(acc / total);
            if (tt < w.t + w.d) return static_cast<float>((acc + n * (tt - w.t) / std::max(0.05, w.d)) / total);
            acc += n;
        }
        return 1.f;
    }
    const int n = letters(ln.text.c_str(), ln.text.c_str() + ln.text.size());
    if (n <= 0) return 0.f;
    const double next = cur + 1 < static_cast<int>(lines.size()) ? lines[static_cast<std::size_t>(cur) + 1].t : ln.t + 6.0;
    const double len = std::max(0.4, std::min(next - ln.t, 0.6 + n * 0.085));
    return clamp01(static_cast<float>((tt - ln.t) / len));
}

// Плавная заливка слева направо: draw(a) рисует подсвеченный вариант с прозрачностью a, мы лишь обрезаем его мягким краем.
void Ui::sweep(ImDrawList* dl, ImVec2 p, float w, float h, float frac, const std::function<void(float)>& draw) {
    if (frac <= 0.f) return;
    if (frac >= 1.f) { draw(1.f); return; }
    const float soft = std::min(w + 1.f, h * 1.1f);
    const float s0 = p.x + frac * (w + soft) - soft;
    const float xl = p.x - h * 2.f, xr = p.x + w + h * 2.f, yt = p.y - h, yb = p.y + h * 2.f;
    if (s0 > xl) {
        dl->PushClipRect(ImVec2(xl, yt), ImVec2(std::min(s0, xr), yb), true);
        draw(1.f);
        dl->PopClipRect();
    }
    for (int j = 0; j < 5; ++j) {
        const float x0 = std::max(xl, s0 + soft * static_cast<float>(j) / 5.f), x1 = std::min(xr, s0 + soft * static_cast<float>(j + 1) / 5.f);
        if (x1 <= x0) continue;
        dl->PushClipRect(ImVec2(x0, yt), ImVec2(x1, yb), true);
        draw(1.f - (static_cast<float>(j) + 0.5f) / 5.f);
        dl->PopClipRect();
    }
}

// Текущая строка в обычном режиме: ряды по одному, подсветка заливает буквы по мере пения.
void Ui::drawSweptLine(ImDrawList* dl, ImFont* f, float fs, float areaX, float areaW, float y, bool center, const std::string& s, float colW,
                       float lineH, int anim, float k, float frac, float al, ImU32 hi) {
    const auto rows = wrapRows(f, fs, s, colW);
    std::vector<int> n(rows.size());
    int total = 0;
    for (std::size_t i = 0; i < rows.size(); ++i) { n[i] = letters(rows[i].c_str(), rows[i].c_str() + rows[i].size()); total += n[i]; }
    const float pitch = lineH / static_cast<float>(rows.size());
    int before = 0;
    for (std::size_t i = 0; i < rows.size(); ++i) {
        const float rw = measureLit(f, fs, rows[i]).x;
        const ImVec2 rp(center ? areaX + (areaW - rw) / 2 : areaX + 30, y + static_cast<float>(i) * pitch);
        auto put = [&](ImU32 col) {
            if (anim == 0) drawLit(dl, f, fs, rp, col, rows[i]);
            else animText(dl, f, fs, rp, col, rows[i], anim, k, 0.f, false, anim == 1);
        };
        put(white(al));
        const float fr = n[i] > 0 ? clamp01((frac * static_cast<float>(std::max(1, total)) - static_cast<float>(before)) / static_cast<float>(n[i])) : 0.f;
        sweep(dl, rp, rw, pitch, fr, [&](float a) { put(alpha(hi, al * a)); });
        before += n[i];
    }
}

const std::string& Ui::romOf(const std::string& s) {
    if (romCache_.size() > 3000) romCache_.clear();
    auto it = romCache_.find(s);
    if (it == romCache_.end()) it = romCache_.emplace(s, romanize(s)).first;
    return it->second;
}

// Если у строки есть метки по словам, подсветка идёт точно по звуку; иначе слова закрашиваются по длине строки — примерно.
void Ui::drawKaraoke(ImVec2 pos, ImVec2 size) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const LyricsState& L = app_.ly;
    const auto& lines = L.data.lines;
    const double base = app_.segment.hasLimit && !app_.segment.preview ? app_.segment.limS : 0.0;
    const double t = app_.position() + base;
    const int cur = app_.lyricLineAt(t);
    const double tt = t + L.offset;
    const float fs = std::clamp(size.x / 12.f, 22.f, 40.f) * lySize(), lh = fs * 1.35f, wrap = size.x - 50, fsS = fs * 0.5f;
    const int anim = lyricAnim();
    const bool left = lyAlign() == 1;
    ImFont* mf = lyBoldOn() ? F_.bold : F_.regular;
    const ImU32 hi = lyHi(true);

    auto width = [&](const std::string& s) { return measureLit(mf, fs, s).x; };
    auto side = [&](int i, float y, float al) {
        if (i < 0 || i >= static_cast<int>(lines.size()) || lines[static_cast<std::size_t>(i)].text.empty()) return;
        const std::string s = ellipsize(F_.regular, fs * 0.6f, lines[static_cast<std::size_t>(i)].text, wrap);
        const ImVec2 ts = measureLit(F_.regular, fs * 0.6f, s);
        drawLit(dl, F_.regular, fs * 0.6f, ImVec2(left ? pos.x + 25 : pos.x + (size.x - ts.x) / 2, y), white(al), s);
    };

    const LyricLine* ln = cur >= 0 ? &lines[static_cast<std::size_t>(cur)] : nullptr;
    const std::string text = ln && !ln->text.empty() ? ln->text : std::string("♪");
    // слова (или слоги с метками) и разбиение на ряды
    struct Unit { std::string s; float w, gap; int row, n; double t0, t1; };
    std::vector<Unit> units;
    const float space = width(" ");
    auto wide = [](unsigned char b) { return b >= 0xE3 && b <= 0xE9; };  // иероглифы и кана: пробелов между «словами» нет
    if (ln && !ln->words.empty()) {
        std::string cs;
        double t0 = 0, t1 = 0;
        float gapB = 0;
        bool prevTrail = true, curWide = false;
        auto flush = [&] {
            if (!cs.empty()) units.push_back({cs, 0.f, gapB, 0, letters(cs.c_str(), cs.c_str() + cs.size()), t0, t1});
            cs.clear();
        };
        for (const LyricWord& w : ln->words) {
            const bool lead = !w.text.empty() && w.text.front() == ' ', trail = !w.text.empty() && w.text.back() == ' ';
            const std::string s = trim(w.text);
            if (s.empty()) { prevTrail = true; continue; }
            const bool wd = wide(static_cast<unsigned char>(s[0]));
            if (cs.empty() || prevTrail || lead || wd || curWide) {
                flush();
                gapB = (prevTrail || lead) ? space : 0.f;
                cs = s;
                t0 = w.t;
            } else cs += s;
            t1 = w.t + w.d;
            prevTrail = trail;
            curWide = wd;
        }
        flush();
    } else {
        int total = 0;
        std::vector<std::pair<std::string, int>> ws;
        for (const char* p = text.c_str(); *p;) {
            while (*p == ' ') ++p;
            if (!*p) break;
            const char* e = p;
            while (*e && *e != ' ') ++e;
            ws.push_back({std::string(p, e), letters(p, e)});
            total += ws.back().second;
            p = e;
        }
        double start = 1e9, len = 1.0;
        if (ln && total > 0) {
            start = ln->t;
            const double next = cur + 1 < static_cast<int>(lines.size()) ? lines[static_cast<std::size_t>(cur) + 1].t : start + 6.0;
            len = std::max(0.4, std::min(next - start, 0.6 + total * 0.085));
        }
        int acc = 0;
        for (const auto& w : ws) {
            units.push_back({w.first, 0.f, space, 0, w.second, start + len * acc / std::max(1, total), start + len * (acc + w.second) / std::max(1, total)});
            acc += w.second;
        }
    }
    std::vector<float> rows{0.f};
    for (Unit& u : units) {
        u.w = width(u.s);
        float g = rows.back() > 0 ? u.gap : 0.f;
        if (rows.back() > 0 && rows.back() + g + u.w > wrap) { rows.push_back(0.f); g = 0.f; }
        rows.back() += g + u.w;
        u.row = static_cast<int>(rows.size()) - 1;
        u.gap = g;
    }
    // подписи под строкой: транслитерация и перевод
    const std::string* romS = nullptr;
    const std::string* trS = nullptr;
    if (ln && !ln->text.empty()) {
        if (setting("lyRom", false)) { const std::string& r = romOf(ln->text); if (!r.empty()) romS = &r; }
        const std::size_t ci = static_cast<std::size_t>(cur);
        if (setting("lyTrans", false) && ci < L.data.trans.size() && !L.data.trans[ci].empty() && L.data.trans[ci] != ln->text) trS = &L.data.trans[ci];
    }
    auto subSize = [&](const std::string* s) { return s ? measureLit(F_.regular, fsS, *s, wrap) : ImVec2(0, 0); };
    const float subH = (romS ? subSize(romS).y + 4.f : 0.f) + (trS ? subSize(trS).y + 4.f : 0.f);
    const float blockH = static_cast<float>(rows.size()) * lh;
    float y = pos.y + (size.y - blockH - subH) / 2;
    side(cur - 1, y - fs * 1.2f, 0.28f);
    glow(dl, ImVec2(pos.x + size.x / 2, y + blockH / 2), std::min(size.x * 0.5f, 260.f), hi, 0.05f, 6);
    if (karCur_ != cur || karStyle_ != anim || karW_.size() != units.size()) { karW_.assign(units.size(), 0.f); karCur_ = cur; karStyle_ = anim; }
    const float sm = 1.f - std::exp(-11.f * lySpeed() * dt_);
    std::size_t wi = 0;
    float x = 0;
    int row = -1;
    for (const Unit& u : units) {
        if (u.row != row) { row = u.row; x = left ? pos.x + 25 : pos.x + (size.x - rows[static_cast<std::size_t>(row)]) / 2; }
        x += u.gap;
        const ImVec2 p(x, y + static_cast<float>(row) * lh);
        const double span = std::max(0.05, u.t1 - u.t0);
        const float part = static_cast<float>(std::clamp((tt - u.t0) / span, 0.0, 1.0));
        if (anim == 0) {
            drawLit(dl, mf, fs, p, white(0.38f), u.s);
            sweep(dl, p, u.w, lh, part, [&](float a) { drawLit(dl, mf, fs, p, alpha(hi, a), u.s); });  // мягкая заливка по буквам
        } else if (anim != 4) {
            float kk = static_cast<float>(std::clamp((tt - u.t0 + 0.2) / (span + 0.2), 0.0, 1.0));
            { float& sv = karW_[wi]; sv += (kk - sv) * sm; kk = sv; }
            animText(dl, mf, fs, p, white(0.9f), u.s, anim, kk, 0.f, true);
            sweep(dl, p, u.w, lh, part, [&](float a) { animText(dl, mf, fs, p, alpha(hi, a), u.s, anim, kk, 0.f, true); });
        } else {
            // слово начинает появляться чуть раньше, чем его запоют, и к концу слова становится на место
            float kk = anim == 4 ? part : static_cast<float>(std::clamp((tt - u.t0 + 0.2) / (span + 0.2), 0.0, 1.0));
            if (anim != 4) { float& sv = karW_[wi]; sv += (kk - sv) * sm; kk = sv; }  // плавно догоняем, а не прыгаем
            animText(dl, mf, fs, p, mix(white(0.9f), hi, kk), u.s, anim, kk, 0.f, true);
        }
        x += u.w;
        ++wi;
    }
    float sy = y + blockH + 2.f;
    auto sub = [&](const std::string* s, float al) {
        if (!s) return;
        const ImVec2 ss = subSize(s);
        drawLit(dl, F_.regular, fsS, ImVec2(left ? pos.x + 25 : pos.x + (size.x - ss.x) / 2, sy), white(al), *s, wrap);
        sy += ss.y + 4.f;
    };
    sub(romS, 0.5f);
    sub(trS, 0.72f);
    side(cur + 1, y + blockH + subH + fs * 0.6f, 0.5f);
}

// ---------- итоги месяца ----------

namespace {
const char* const kMonths[] = {"Январь", "Февраль", "Март", "Апрель", "Май", "Июнь",
                               "Июль", "Август", "Сентябрь", "Октябрь", "Ноябрь", "Декабрь"};
}

void Ui::modalRecap(ImVec2 o, ImVec2 sz) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ListenStats& st = app_.stats;
    drawText(dl, F_.bold, 24.f, o + ImVec2(28, 22), white(0.98f), "Итоги месяца");

    std::vector<std::string> months = st.months();
    const std::string nowM = localDay().substr(0, 7);
    if (std::find(months.begin(), months.end(), nowM) == months.end()) months.push_back(nowM);
    recapBack_ = std::clamp(recapBack_, 0, static_cast<int>(months.size()) - 1);
    const std::string month = months[months.size() - 1 - static_cast<std::size_t>(recapBack_)];
    const int mi = std::clamp(std::atoi(month.c_str() + 5) - 1, 0, 11);

    // карточка: всегда тёмная, чтобы картинка выглядела одинаково при любой теме
    const float cw = std::min(360.f, sz.x - 56.f), ch = std::max(300.f, std::min(500.f, sz.y - 70.f - 68.f));
    const ImVec2 c0(std::floor(o.x + (sz.x - cw) / 2), std::floor(o.y + 66)), c1 = c0 + ImVec2(cw, ch);
    const ImU32 top = IM_COL32(46, 26, 78, 255), bottom = IM_COL32(14, 12, 24, 255);
    dl->PushClipRect(c0, c1, true);
    dl->AddRectFilledMultiColor(c0, c1, top, top, bottom, bottom);
    glow(dl, ImVec2(c1.x - 40, c0.y + 40), 190.f, pal_.acc, 0.09f, 10);
    const float x = c0.x + 24, iw = cw - 48;
    float y = c0.y + 20;
    drawText(dl, F_.bold, 12.f, ImVec2(x, y), snow(0.6f), "MIXTAPE");
    y += 22;
    drawText(dl, F_.bold, 30.f, ImVec2(x, y), snow(1.f), std::string(kMonths[mi]) + " " + month.substr(0, 4));
    y += 46;
    const auto songs = st.monthTop(month, ch >= 440.f ? 5 : 3);
    const std::string mins = std::to_string(static_cast<int>(st.monthSec(month) / 60.0 + 0.5));
    drawText(dl, F_.bold, 40.f, ImVec2(x, y), snow(1.f), mins);
    const float mw = measure(F_.bold, 40.f, mins).x;
    drawText(dl, F_.regular, 14.f, ImVec2(x + mw + 10, y + 20), snow(0.65f), "минут музыки");
    y += 62;
    if (songs.empty()) {
        drawText(dl, F_.regular, 13.f, ImVec2(x, y), snow(0.6f), "Любимые песни появятся, когда вы что-нибудь послушаете в этом месяце.", iw);
    } else {
        drawText(dl, F_.bold, 12.f, ImVec2(x, y), snow(0.55f), "ЛЮБИМЫЕ ПЕСНИ");
        y += 24;
        for (std::size_t i = 0; i < songs.size(); ++i) {
            const Track& t = songs[i].track;
            drawText(dl, F_.bold, 16.f, ImVec2(x, y + 9), snow(0.5f), std::to_string(i + 1));
            drawCover(dl, t, ImVec2(x + 20, y), 40.f, 8.f);
            drawText(dl, F_.bold, 14.f, ImVec2(x + 70, y + 2), snow(0.97f), ellipsize(F_.bold, 14.f, t.title, iw - 70));
            drawText(dl, F_.regular, 12.f, ImVec2(x + 70, y + 22), snow(0.55f), ellipsize(F_.regular, 12.f, t.artist, iw - 70));
            y += 48;
        }
        const auto artists = st.monthArtists(month, 1);
        if (!artists.empty() && y + 46 < c1.y) {
            y = std::max(y + 6, c1.y - 56);
            drawText(dl, F_.bold, 12.f, ImVec2(x, y), snow(0.55f), "ЛЮБИМЫЙ ИСПОЛНИТЕЛЬ");
            drawText(dl, F_.bold, 18.f, ImVec2(x, y + 19), snow(0.97f), ellipsize(F_.bold, 18.f, artists[0].name, iw));
        }
    }
    dl->PopClipRect();

    // под карточкой: месяцы и сохранение
    const float by = c1.y + 14;
    auto step = [&](const char* id, float bx, int dir, bool can) {
        Hit h = hit(id, ImVec2(bx, by), ImVec2(40, 38));
        const ImU32 col = white(!can ? 0.2f : h.hovered ? 1.f : 0.65f);
        const float cx = bx + 20, cy = by + 19, s = static_cast<float>(dir);
        dl->AddRectFilled(ImVec2(bx, by), ImVec2(bx + 40, by + 38), white(0.06f), 12.f);
        dl->AddLine(ImVec2(cx - 3 * s, cy - 7), ImVec2(cx + 4 * s, cy), col, 2.2f);
        dl->AddLine(ImVec2(cx + 4 * s, cy), ImVec2(cx - 3 * s, cy + 7), col, 2.2f);
        return h.clicked && can;
    };
    if (step("##rcPrev", c0.x, -1, recapBack_ + 1 < static_cast<int>(months.size()))) ++recapBack_;
    if (step("##rcNext", c1.x - 40, 1, recapBack_ > 0)) --recapBack_;
    if (app_.platform.saveImage &&
        pill("##rcSave", dl, ImVec2(c0.x + 50, by), ImVec2(cw - 100, 38), "Сохранить картинкой", true)) {
        wantCapture_ = true;
        capture_ = ImVec4(c0.x, c0.y, c1.x, c1.y);
    }
}

bool Ui::takeCapture(ImVec4& rect) {
    if (!wantCapture_) return false;
    wantCapture_ = false;
    rect = capture_;
    return true;
}

void Ui::captured(std::vector<unsigned char> rgba, int w, int h) {
    if (w <= 0 || h <= 0 || rgba.size() < static_cast<std::size_t>(w) * h * 4) return;
    for (std::size_t i = 3; i < rgba.size(); i += 4) rgba[i] = 255;  // без прозрачности
    app_.saveRecapImage(encodePng(rgba.data(), w, h));
}

}  // namespace mx::ui
