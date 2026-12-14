// Очередь «Что дальше», караоке и карточка «Итоги месяца».
#include <algorithm>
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

// Отметки времени есть только у строк, поэтому слова внутри строки закрашиваются по длине — примерно.
void Ui::drawKaraoke(ImVec2 pos, ImVec2 size) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const LyricsState& L = app_.ly;
    const auto& lines = L.data.lines;
    const double base = app_.segment.hasLimit && !app_.segment.preview ? app_.segment.limS : 0.0;
    const double t = app_.position() + base;
    const int cur = app_.lyricLineAt(t);
    const double tt = t + L.offset;
    const float fs = std::clamp(size.x / 12.f, 22.f, 40.f), lh = fs * 1.35f, wrap = size.x - 50;

    auto width = [&](const char* a, const char* b) { return F_.bold->CalcTextSizeA(fs, FLT_MAX, 0.f, a, b).x; };
    auto side = [&](int i, float y, float al) {
        if (i < 0 || i >= static_cast<int>(lines.size()) || lines[static_cast<std::size_t>(i)].text.empty()) return;
        const std::string s = ellipsize(F_.regular, fs * 0.6f, lines[static_cast<std::size_t>(i)].text, wrap);
        const ImVec2 ts = F_.regular->CalcTextSizeA(fs * 0.6f, FLT_MAX, 0.f, s.c_str());
        dl->AddText(F_.regular, fs * 0.6f, ImVec2(pos.x + (size.x - ts.x) / 2, y), white(al), s.c_str());
    };

    const std::string text = cur >= 0 && !lines[static_cast<std::size_t>(cur)].text.empty() ? lines[static_cast<std::size_t>(cur)].text : std::string("♪");
    // слова и разбиение на ряды
    struct Word { const char *a, *b; float w; int row; int n; };
    std::vector<Word> words;
    std::vector<float> rows{0.f};
    const float space = width(" ", nullptr);
    int total = 0;
    for (const char* p = text.c_str(); *p;) {
        while (*p == ' ') ++p;
        if (!*p) break;
        const char* e = p;
        while (*e && *e != ' ') ++e;
        const float w = width(p, e);
        if (rows.back() > 0 && rows.back() + space + w > wrap) rows.push_back(0.f);
        rows.back() += (rows.back() > 0 ? space : 0.f) + w;
        words.push_back({p, e, w, static_cast<int>(rows.size()) - 1, letters(p, e)});
        total += words.back().n;
        p = e;
    }
    // сколько уже спето
    double done = 0;
    if (cur >= 0 && total > 0) {
        const double start = lines[static_cast<std::size_t>(cur)].t;
        const double next = cur + 1 < static_cast<int>(lines.size()) ? lines[static_cast<std::size_t>(cur + 1)].t : start + 6.0;
        const double len = std::max(0.4, std::min(next - start, 0.6 + total * 0.085));
        done = std::clamp((tt - start) / len, 0.0, 1.0) * total;
    }
    const float blockH = static_cast<float>(rows.size()) * lh;
    float y = pos.y + (size.y - blockH) / 2;
    side(cur - 1, y - fs * 1.2f, 0.28f);
    glow(dl, ImVec2(pos.x + size.x / 2, y + blockH / 2), std::min(size.x * 0.5f, 260.f), pal_.acc, 0.05f, 6);
    float x = 0;
    int row = -1;
    for (const Word& w : words) {
        if (w.row != row) { row = w.row; x = pos.x + (size.x - rows[static_cast<std::size_t>(row)]) / 2; }
        const ImVec2 p(x, y + static_cast<float>(row) * lh);
        dl->AddText(F_.bold, fs, p, white(0.38f), w.a, w.b);
        const float part = static_cast<float>(std::clamp(done / std::max(1, w.n), 0.0, 1.0));
        if (part > 0.f) {
            dl->PushClipRect(p, ImVec2(p.x + w.w * part, p.y + lh), true);
            dl->AddText(F_.bold, fs, p, lightTheme() ? white(1.f) : pal_.acc, w.a, w.b);
            dl->PopClipRect();
        }
        done -= w.n;
        x += w.w + space;
    }
    side(cur + 1, y + blockH + fs * 0.6f, 0.5f);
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
