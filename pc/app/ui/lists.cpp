// Работа со списками (поиск, порядок, выделение, повторы, переименование) и мини-окно на компьютере.
#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

#include "i18n.hpp"
#include "text.hpp"
#include "ui.hpp"
#include "imgui_internal.h"

namespace mx::ui {

namespace {
const char* const kSortNames[] = {"Сначала новые", "По названию", "По исполнителю", "Сначала старые"};
}

// Строка над списком: поиск, порядок, «Выбрать», «Убрать повторы».
void Ui::listTools(float w, float& y, const std::vector<const Track*>& shown) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 o = ImGui::GetWindowPos();
    const float x = o.x + listPad_, inner = w - listPad_ * 2;
    const float sw = std::min(340.f, inner);
    float by = o.y + y - ImGui::GetScrollY(), bx = x;
    textField("##listFind", ImVec2(bx, by), sw, app_.listFilter, "Поиск в этом списке");
    bx += sw + 10.f;
    float used = 40.f;
    auto next = [&](float bw) {  // не влезло в строку — переносим
        if (bx + bw > x + inner) { bx = x; by += 46.f; used += 46.f; }
        const ImVec2 p(bx, by + 1);
        bx += bw + 8.f;
        return p;
    };
    ImGui::PushID("tools");
    const int sort = std::clamp(static_cast<int>(app_.lib.getNum("listSort", 0)), 0, 3);
    const bool inPl = app_.view == ViewKind::Playlist;
    const char* sortName = inPl && sort == 0 ? "По порядку" : inPl && sort == 3 ? "С конца" : kSortNames[sort];
    float bw = pillWidth(sortName, false) + 8.f;
    if (pill("##sort", dl, next(bw), ImVec2(bw, 38), sortName, false, sort != 0)) {
        app_.lib.set("listSort", Json(static_cast<double>((sort + 1) % 4)));
        app_.touch();
    }
    bw = pillWidth("Выбрать", false) + 8.f;
    if (pill("##sel", dl, next(bw), ImVec2(bw, 38), "Выбрать", false, selecting_)) {
        selecting_ = !selecting_;
        sel_.clear();
        reorder_ = false;
    }
    // переставлять можно только полный список в его собственном порядке
    const bool canMove = inPl && sort == 0 && app_.listFilter.empty();
    if (!canMove) { reorder_ = false; dragId_.clear(); }
    else {
        bw = pillWidth("Порядок", false) + 8.f;
        if (pill("##ord", dl, next(bw), ImVec2(bw, 38), "Порядок", false, reorder_)) {
            reorder_ = !reorder_;
            selecting_ = false;
            sel_.clear();
            dragId_.clear();
        }
    }
    if (app_.view == ViewKind::Library || app_.view == ViewKind::Playlist) {
        bw = pillWidth("Убрать повторы", false) + 8.f;
        if (pill("##dup", dl, next(bw), ImVec2(bw, 38), "Убрать повторы")) {
            const int n = app_.countDuplicates();
            if (n == 0) app_.toast("Повторов не найдено");
            else confirm("Убрать повторы? Лишних копий: " + std::to_string(n), [this] { app_.removeDuplicates(); });
        }
    }
    ImGui::PopID();
    y += used + 14.f;
    if (shown.empty() && !app_.listFilter.empty()) {
        drawText(dl, F_.regular, 15.f, ImVec2(x, o.y + y - ImGui::GetScrollY() + 10), white(0.5f), "Ничего не нашлось.", inner);
        y += 40.f;
    }
}

// Строка списка в режиме выделения: обложка, название и кружок-галочка.
void Ui::selectRow(const Track& t, ImVec2 p, float w) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float ih = rowH_ - 4.f, mid = p.y + ih / 2;
    const bool on = sel_.count(t.id) > 0;
    Hit h = hit("##pick", p, ImVec2(w, ih));
    const float k = hv(h.id, h.hovered);
    dl->AddRectFilled(p, p + ImVec2(w, ih), on ? alpha(pal_.acc, 0.14f) : white(0.05f * k), radius(14.f));
    const ImVec2 c(p.x + 26, mid);
    if (on) {
        dl->AddCircleFilled(c, 11.f, pal_.acc, 24);
        icon(dl, Icon::Check, c, 15.f, onAcc());
    } else {
        dl->AddCircle(c, 11.f, white(0.4f), 24, 1.6f);
    }
    const float cs = ih - 12.f;
    drawCover(dl, t, ImVec2(p.x + 50, mid - cs / 2), cs, radius(10.f));
    twoLines(dl, p.x + 62 + cs, mid, w - cs - 74, t.title, 15.f, white(0.96f), t.artist, 13.f, white(0.52f));
    if (h.clicked) {
        if (on) sel_.erase(t.id);
        else sel_.insert(t.id);
    }
}

// Панель действий с выделенными: поверх строки поиска, пока идёт выделение.
void Ui::drawSelectionBar() {
    const std::string key = std::to_string(static_cast<int>(app_.view)) + app_.viewPlaylist;
    if (key != selKey_) {  // ушли на другую страницу — выделение сбрасывается
        selKey_ = key;
        selecting_ = false;
        sel_.clear();
        reorder_ = false;
        dragId_.clear();
    }
    if (!selecting_ || modal_ != Modal::None || fullA_.v > 0.01f) return;
    const auto list = app_.currentList();
    std::vector<Track> chosen;
    for (const Track* t : list) if (sel_.count(t->id)) chosen.push_back(*t);

    const float x = listMin_.x + 8.f, w = listSize_.x - 16.f;
    struct B { const char* id; const char* label; };
    const bool pl = app_.view == ViewKind::Playlist;
    const B buttons[] = {{"##sAll", "Все"}, {"##sPl", "В плейлист"}, {"##sQ", "В очередь"}, {"##sDel", pl ? "Убрать" : "Удалить"}, {"##sDone", "Готово"}};
    // сначала раскладываем, чтобы знать высоту панели
    std::vector<ImVec2> at;
    float cx = 130.f, cy = 9.f;
    for (const B& b : buttons) {
        const float bw = pillWidth(b.label, false) + 6.f;
        if (cx + bw > w - 8.f) { cx = 12.f; cy += 44.f; }
        at.push_back(ImVec2(cx, cy));
        cx += bw + 8.f;
    }
    const float h = cy + 47.f;
    ImGui::SetNextWindowPos(ImVec2(x, listMin_.y + 8.f));
    ImGui::SetNextWindowSize(ImVec2(w, h));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.f);
    ImGui::Begin("##selbar", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoMove |
                                          ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::BringWindowToDisplayFront(ImGui::GetCurrentWindow());
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p(x, listMin_.y + 8.f);
    dl->AddRectFilled(p, p + ImVec2(w, h), surface(IM_COL32(24, 22, 34, 255)), radius(22.f));
    dl->AddRect(p, p + ImVec2(w, h), alpha(pal_.acc, 0.6f), radius(22.f));
    drawText(dl, F_.bold, 15.f, p + ImVec2(16, 18), white(0.96f), "Выбрано: " + std::to_string(chosen.size()));
    for (int i = 0; i < 5; ++i) {
        const float bw = pillWidth(buttons[i].label, false) + 6.f;
        if (!pill(buttons[i].id, dl, p + at[static_cast<std::size_t>(i)], ImVec2(bw, 38), buttons[i].label, i == 4)) continue;
        if (i == 0) {
            const bool all = chosen.size() == list.size();
            sel_.clear();
            if (!all) for (const Track* t : list) sel_.insert(t->id);
        } else if (i == 4) {
            selecting_ = false;
            sel_.clear();
        } else if (chosen.empty()) {
            app_.toast("Сначала отметьте песни");
        } else if (i == 1) {
            pickMany_ = chosen;
            pickTrack_ = chosen.front();
            openModal(Modal::AddToPlaylist);
        } else if (i == 2) {
            for (const Track& t : chosen) app_.addToQueue(t);
            app_.toast("Добавлено в очередь");
            selecting_ = false;
            sel_.clear();
        } else {
            confirm((pl ? "Убрать из плейлиста песни: " : "Удалить песни: ") + std::to_string(chosen.size()), [this, chosen] {
                app_.removeMany(chosen);
                selecting_ = false;
                sel_.clear();
            });
        }
    }
    ImGui::End();
    ImGui::PopStyleVar(2);
}

void Ui::modalRename(ImVec2 o, ImVec2 sz) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float x = o.x + 28, w = sz.x - 56;
    drawText(dl, F_.bold, 24.f, ImVec2(x, o.y + 24), white(0.98f), "Переименовать плейлист");
    if (modalFirst_) ImGui::SetKeyboardFocusHere();
    const bool enter = textField("##rnName", ImVec2(x, o.y + 80), w, renameBuf_, "Название");
    const bool ok = pill("##rnOk", dl, ImVec2(x, o.y + 140), ImVec2(160, 42), "Сохранить", true);
    if ((ok || enter) && !trim(renameBuf_).empty()) {
        app_.renamePlaylist(app_.viewPlaylist, trim(renameBuf_));
        closeModal();
    }
}

// ---------- своё название и обложка ----------

void Ui::openEditTrack(const Track& t) {
    const Track* mine = app_.lib.find(t.id);
    if (mine) pickTrack_ = *mine;
    else pickTrack_ = t;
    editTitle_ = pickTrack_.title;
    editArtist_ = pickTrack_.artist;
    openModal(Modal::EditTrack);
}

void Ui::modalEditTrack(ImVec2 o, ImVec2 sz) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float x = o.x + 28, w = sz.x - 56;
    float y = o.y + 24;
    drawText(dl, F_.bold, 24.f, ImVec2(x, y), white(0.98f), "Изменить песню");
    y += 46;
    const Track* mine = app_.lib.find(pickTrack_.id);
    const Track shown = mine ? *mine : pickTrack_;
    drawCover(dl, shown, ImVec2(x, y), 88.f, radius(12.f));
    const float bx = x + 102, bw = std::min(220.f, w - 102);
    if (pill("##edCover", dl, ImVec2(bx, y + 2), ImVec2(bw, 40), "Своя обложка")) {
        const Track t = shown;
        pickImageFile([this, t](std::string src) { app_.setTrackCover(t, src); });
    }
    if (!shown.ownCover.empty() && pill("##edNoCover", dl, ImVec2(bx, y + 48), ImVec2(bw, 40), "Вернуть обычную")) app_.setTrackCover(shown, std::string());
    y += 104;
    const bool e1 = textField("##edTitle", ImVec2(x, y), w, editTitle_, "Название");
    y += 52;
    const bool e2 = textField("##edArtist", ImVec2(x, y), w, editArtist_, "Исполнитель");
    y += 56;
    const bool ok = pill("##edOk", dl, ImVec2(x, y), ImVec2(160, 42), "Сохранить", true);
    if (!mine) drawText(dl, F_.regular, 12.f, ImVec2(x, y + 52), white(0.5f), "Песня добавится в «Мою музыку»", w);
    if ((ok || e1 || e2) && !trim(editTitle_).empty()) {
        app_.editTrack(shown, editTitle_, editArtist_);
        closeModal();
    }
}

// ---------- «Вернуть» после удаления ----------

void Ui::drawUndoBar() {
    const std::string text = app_.undoText();
    if (text.empty() || modal_ != Modal::None || fullA_.v > 0.01f || selecting_) return;
    const float bw = pillWidth("Вернуть", false) + 14.f;
    const float tw = measure(F_.bold, 14.f, text).x;
    const float w = tw + bw + 46.f, h = 54.f;
    const ImVec2 p(listMin_.x + (listSize_.x - w) / 2, listMin_.y + 8.f);
    ImGui::SetNextWindowPos(p);
    ImGui::SetNextWindowSize(ImVec2(w, h));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowMinSize, ImVec2(1, 1));
    ImGui::Begin("##undobar", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoMove |
                                           ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::BringWindowToDisplayFront(ImGui::GetCurrentWindow());
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(p, p + ImVec2(w, h), surface(IM_COL32(24, 22, 34, 255)), radius(20.f));
    dl->AddRect(p, p + ImVec2(w, h), alpha(pal_.acc, 0.6f), radius(20.f));
    drawText(dl, F_.bold, 14.f, p + ImVec2(18, 18), white(0.96f), text);
    if (pill("##undoGo", dl, p + ImVec2(tw + 36.f, 8.f), ImVec2(bw, 38), "Вернуть", true)) app_.undoRemove();
    ImGui::End();
    ImGui::PopStyleVar(3);
}

// ---------- порядок песен перетаскиванием ----------

// Строка в режиме «Порядок»: за полоски слева тянут, кнопка справа отправляет песню в начало.
void Ui::reorderRow(const Track& t, ImVec2 p, float w, const std::string& firstId) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float ih = rowH_ - 4.f, mid = p.y + ih / 2;
    const bool moving = dragId_ == t.id;
    dl->AddRectFilled(p, p + ImVec2(w, ih), moving ? alpha(pal_.acc, 0.2f) : white(0.04f), radius(14.f));
    Hit g = hit("##grip", p, ImVec2(52.f, ih));
    if (g.held && dragId_.empty()) {
        dragId_ = t.id;
        dragTitle_ = t.title;
    }
    const ImU32 line = g.hovered || moving ? pal_.acc : white(0.45f);
    for (int i = -1; i <= 1; ++i) dl->AddRectFilled(ImVec2(p.x + 16, mid + i * 6.f - 1), ImVec2(p.x + 36, mid + i * 6.f + 1), line, 1.f);
    const float cs = ih - 12.f;
    drawCover(dl, t, ImVec2(p.x + 56, mid - cs / 2), cs, radius(10.f));
    const float bw = pillWidth("В начало", false) + 6.f;
    twoLines(dl, p.x + 68 + cs, mid, std::max(40.f, w - cs - bw - 90), t.title, 15.f, white(0.96f), t.artist, 13.f, white(0.52f));
    if (t.id != firstId && pill("##top", dl, ImVec2(p.x + w - bw - 8, mid - 17), ImVec2(bw, 34), "В начало"))
        app_.movePlaylistTrack(app_.viewPlaylist, t.id, firstId);
}

// Вызывается после строк, внутри прокручиваемой области. origin — верх первой строки на экране.
void Ui::reorderDrag(const std::vector<const Track*>& list, ImVec2 origin, float w) {
    if (dragId_.empty()) return;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 m = ImGui::GetIO().MousePos;
    const int n = static_cast<int>(list.size());
    const int at = std::clamp(static_cast<int>(std::floor((m.y - origin.y) / rowH_ + 0.5f)), 0, n);
    const float y = origin.y + static_cast<float>(at) * rowH_ - 2.f;
    dl->AddRectFilled(ImVec2(origin.x, y - 2), ImVec2(origin.x + w, y + 2), pal_.acc, 2.f);
    ImDrawList* fg = ImGui::GetForegroundDrawList();
    const std::string label = ellipsize(F_.bold, 14.f, dragTitle_, 260.f);
    const ImVec2 ts = measure(F_.bold, 14.f, label), lp(m.x + 18, m.y - 16);
    fg->AddRectFilled(lp, lp + ts + ImVec2(24, 16), surface(IM_COL32(24, 22, 34, 245)), 10.f);
    fg->AddRect(lp, lp + ts + ImVec2(24, 16), alpha(pal_.acc, 0.8f), 10.f);
    drawText(fg, F_.bold, 14.f, lp + ImVec2(12, 8), white(0.96f), label);
    // у краёв список сам едет дальше — песню можно донести куда угодно
    const float top = ImGui::GetWindowPos().y, bottom = top + ImGui::GetWindowSize().y;
    const float edge = 70.f;
    float speed = 0;
    if (m.y < top + edge) speed = -(top + edge - m.y);
    else if (m.y > bottom - edge) speed = m.y - (bottom - edge);
    if (speed != 0) ImGui::SetScrollY(std::clamp(ImGui::GetScrollY() + speed * dt_ * 12.f, 0.f, ImGui::GetScrollMaxY()));
    if (!ImGui::GetIO().MouseDown[0]) {
        app_.movePlaylistTrack(app_.viewPlaylist, dragId_, at < n ? list[static_cast<std::size_t>(at)]->id : std::string());
        dragId_.clear();
    }
}

// ---------- мини-окно (компьютер) ----------

void Ui::setMiniWindow(bool on) {
    if (!app_.platform.setMiniWindow) return;
    miniWin_ = on;
    app_.platform.setMiniWindow(on);
}

// Три раскладки по размеру окна, чтобы ничего не налезало друг на друга:
//  низкое — обложка слева, справа название, кнопки и полоса;
//  высокое с текстом — сверху обложка с названием, под ними кнопки и полоса, ниже текст песни;
//  высокое без текста — крупная обложка по центру, всё остальное под ней.
void Ui::drawMiniWindow() {
    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(W_);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.f);
    ImGui::Begin("##miniWin", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoMove |
                                            ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoScrollbar);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float pad = 12.f;
    const bool wantText = app_.lib.getBool("miniLyrics", true);
    const bool tall = W_.y >= 250.f;
    const ImVec2 back(W_.x - pad - 14, pad + 12);
    if (iconButton("##mwBack", dl, back, 28.f, Icon::Expand, false, "Вернуть обычное окно")) setMiniWindow(false);
    if (!app_.cur) {
        drawText(dl, F_.regular, 14.f, ImVec2(pad + 8, W_.y / 2 - 10), white(0.6f), "Ничего не играет", W_.x - pad * 2 - 16);
        ImGui::End();
        ImGui::PopStyleVar(2);
        return;
    }
    const Track t = *app_.cur;

    // колесо мыши — громкость; над текстом без отметок времени оно листает текст
    const float wheel = ImGui::GetIO().MouseWheel;
    const bool overPlain = tall && wantText && app_.ly.data.lines.empty() && !app_.ly.data.plain.empty() && ImGui::GetIO().MousePos.y > pad + 156.f;
    if (wheel != 0.f && !overPlain) {
        app_.setVolume(std::clamp(app_.volume + (wheel > 0 ? 0.05f : -0.05f), 0.f, 1.f));
        app_.toast("Громкость: " + std::to_string(static_cast<int>(std::lround(app_.volume * 100))) + "%", 1.2);
    }

    // название и исполнитель; справа оставляется место, если рядом кнопка возврата
    auto names = [&](float x, float y, float w, bool centered) {
        const std::string a = ellipsize(F_.bold, 16.f, t.title, w), b = ellipsize(F_.regular, 13.f, t.artist, w);
        const float ax = centered ? x + (w - measure(F_.bold, 16.f, a).x) / 2 : x;
        const float bx = centered ? x + (w - measure(F_.regular, 13.f, b).x) / 2 : x;
        drawText(dl, F_.bold, 16.f, ImVec2(ax, y), white(0.97f), a);
        drawText(dl, F_.regular, 13.f, ImVec2(bx, y + 24), white(0.6f), b);
    };
    // в мою музыку, назад, пауза, вперёд, текст — поровну по ширине
    auto controls = [&](float x, float w, float cy) {
        const float step = std::min(54.f, w / 5.f);
        const float cx = x + w / 2;
        const float sz = std::min(34.f, step - 4.f);
        const bool fav = app_.inLibrary(t);
        if (iconButton("##mwFav", dl, ImVec2(cx - 2 * step, cy), sz, fav ? Icon::HeartFilled : Icon::Heart, fav, "В мою музыку")) {
            if (fav) app_.toast("Уже в «Моей музыке»");  // убрать отсюда нельзя: случайный щелчок стоил бы песни
            else app_.toggleFavorite(t);
        }
        if (iconButton("##mwPrev", dl, ImVec2(cx - step, cy), sz, Icon::Prev, false, "Предыдущая")) app_.prev();
        if (iconButton("##mwPlay", dl, ImVec2(cx, cy), std::min(42.f, step), app_.isPlaying() ? Icon::Pause : Icon::Play, true, "Пауза / пуск")) app_.togglePause();
        if (iconButton("##mwNext", dl, ImVec2(cx + step, cy), sz, Icon::Next, false, "Следующая")) app_.next();
        if (iconButton("##mwText", dl, ImVec2(cx + 2 * step, cy), sz, Icon::Note, wantText, "Текст песни")) {
            app_.lib.set("miniLyrics", Json(!(wantText && tall)));
            app_.touch();
            if (!(wantText && tall) && !tall && app_.platform.growMini) app_.platform.growMini(330);
        }
    };

    if (!tall) {
        const float cs = std::clamp(std::min(W_.y - pad * 2, W_.x - 238.f), 56.f, 200.f);
        const float tx = pad + cs + 14.f, tw = W_.x - tx - pad;
        drawCover(dl, t, ImVec2(pad, (W_.y - cs) / 2), cs, radius(12.f));
        names(tx, pad + 2, tw - 34, false);
        controls(tx, tw, W_.y - pad - 50);
        drawProgress(ImVec2(tx, W_.y - pad - 12), tw, false);
    } else if (wantText) {
        const float cs = 72.f;
        drawCover(dl, t, ImVec2(pad, pad), cs, radius(12.f));
        names(pad + cs + 14, pad + 14, W_.x - cs - pad * 2 - 14 - 34, false);
        controls(pad, W_.x - pad * 2, pad + cs + 28);
        drawProgress(ImVec2(pad, pad + cs + 62), W_.x - pad * 2, false);
        const float top = pad + cs + 84;
        miniLyrics(t, ImVec2(pad + 4, top), ImVec2(W_.x - pad * 2 - 8, W_.y - top - pad));
    } else {
        const float top = pad + 30.f, room = W_.y - 150.f - top;  // место под кнопкой возврата и над названием
        const float cs = std::max(48.f, std::min(W_.x - pad * 2, room));
        drawCover(dl, t, ImVec2((W_.x - cs) / 2, top + (room - cs) / 2), cs, radius(16.f));
        const float y = W_.y - 140.f;
        names(pad, y, W_.x - pad * 2, true);
        controls(pad, W_.x - pad * 2, y + 74);
        drawProgress(ImVec2(pad, W_.y - pad - 12), W_.x - pad * 2, false);
    }
    ImGui::End();
    ImGui::PopStyleVar(2);
}

// Текст песни в мини-окне: текущая строка крупная и подсвечена, список сам прокручивается к ней.
void Ui::miniLyrics(const Track& t, ImVec2 pos, ImVec2 size) {
    if (size.y < 30.f) return;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    if (app_.ly.key.empty() || app_.ly.key != lyricKey(t)) {
        miniScroll_ = 0.f;
        app_.loadLyrics(false);
    }
    const LyricsState& L = app_.ly;
    const float fs = std::clamp(size.x / 20.f, 15.f, 26.f);
    auto note = [&](const std::string& s) { drawText(dl, F_.regular, 14.f, ImVec2(pos.x, pos.y + 8), white(0.5f), s, size.x); };
    if (L.loading) { note("Ищу текст…"); return; }
    const auto& lines = L.data.lines;
    if (!lines.empty()) {
        const double base = app_.segment.hasLimit && !app_.segment.preview ? app_.segment.limS : 0.0;
        const int cur = app_.lyricLineAt(app_.position() + base);
        const int anim = lyricAnim();
        stepLyricAnim(cur, static_cast<int>(lines.size()), anim);
        std::vector<float> ys(lines.size()), hs(lines.size());
        float total = 0;
        for (std::size_t i = 0; i < lines.size(); ++i) {
            const bool a = static_cast<int>(i) == cur;
            hs[i] = measure(a ? F_.bold : F_.regular, a ? fs : fs * 0.82f, lines[i].text.empty() ? "♪" : lines[i].text, size.x).y + 8.f;
            ys[i] = total;
            total += hs[i];
        }
        const float target = cur >= 0 ? ys[static_cast<std::size_t>(cur)] + hs[static_cast<std::size_t>(cur)] / 2 : 0.f;
        miniScroll_ += (target - miniScroll_) * (1.f - std::exp(-8.f * dt_));
        const float top = pos.y + size.y * 0.4f - miniScroll_;
        dl->PushClipRect(pos, pos + size, true);
        for (std::size_t i = 0; i < lines.size(); ++i) {
            const float y = top + ys[i];
            // половинки строк у краёв не рисуем (текущую — всегда)
            if (static_cast<int>(i) != cur && (y < pos.y - 2.f || y + hs[i] - 8.f > pos.y + size.y)) continue;
            const bool a = static_cast<int>(i) == cur;
            const ImU32 lc = a ? (lightTheme() ? white(1.f) : pal_.acc) : white(0.42f);
            const std::string ls = lines[i].text.empty() ? "♪" : lines[i].text;
            if (anim == 0) drawText(dl, a ? F_.bold : F_.regular, a ? fs : fs * 0.82f, ImVec2(pos.x, y), lc, ls, size.x);
            else animText(dl, a ? F_.bold : F_.regular, a ? fs : fs * 0.82f, ImVec2(pos.x, y), lc, ls, anim,
                          lineAnimK(static_cast<int>(i), cur, app_.position() + base + L.offset, anim), size.x, false, anim == 1);
        }
        dl->PopClipRect();
    } else if (!L.data.plain.empty()) {  // без отметок времени: листается колёсиком
        ImGui::SetCursorScreenPos(pos);
        ImGui::PushStyleColor(ImGuiCol_ScrollbarBg, ImVec4(0, 0, 0, 0));
        ImGui::BeginChild("##mwPlain", size, ImGuiChildFlags_None, ImGuiWindowFlags_NoBackground);
        ImGui::PushTextWrapPos(size.x - 12);
        ImGui::PushStyleColor(ImGuiCol_Text, white(0.82f));
        ImGui::TextUnformatted(L.data.plain.c_str());
        ImGui::PopStyleColor();
        ImGui::PopTextWrapPos();
        ImGui::EndChild();
        ImGui::PopStyleColor();
    } else {
        note(L.data.instrumental ? "Инструментальная песня — без слов" : "Текст не найден");
    }
}

}  // namespace mx::ui
