// Шрифты интерфейса: список вариантов и сборка атласа ImGui. Файлы читает платформа (FontRead),
// поэтому здесь нет ничего, что зависит от Windows.
#pragma once
#include <functional>
#include <string>

#include "draw.hpp"

namespace mx::ui {

enum class FontSource {
    System,   // системная папка шрифтов (C:\Windows\Fonts)
    Bundled,  // вшит в .exe; если не вшит — лежит в <папка данных>/fonts
    User      // свой файл пользователя в <папка данных>/fonts
};

struct FontDef {
    const char* id;       // хранится в настройках
    const char* name;     // подпись в настройках
    FontSource source;
    const char* regular;  // имя файла
    const char* bold;     // полужирный; nullptr — тот же файл
    float ink = 1.f;      // больше 1 — рисовать плотнее (очень тонкие шрифты)
};

int fontCount();
const FontDef& fontDef(int i);

// Что выбрано в настройках. rev растёт, когда пользователь заменил свой файл.
struct FontChoice {
    std::string id = "default";
    bool titlesOnly = false;  // выбранный шрифт только в крупных заголовках, мелкий текст — обычный
    int rev = 0;
    bool operator!=(const FontChoice& o) const { return id != o.id || titlesOnly != o.titlesOnly || rev != o.rev; }
};

// Содержимое файла шрифта или пустая строка, если файла нет.
using FontRead = std::function<std::string(FontSource, const std::string& file)>;

// Похоже ли содержимое на годный TTF/OTF (битый файл уронил бы сборку атласа).
bool validFont(const std::string& bytes);

// Во сколько пикселей печь шрифты: обычный текст, крупный (заголовки) и образцы в настройках.
// На ПК это 18/34/30; на телефоне размеры умножаются на плотность экрана.
struct FontSizes {
    float small = 18.f, big = 34.f, preview = 30.f;
};

// Заново наполняет атлас выбранным шрифтом и образцами всех доступных. Вызывать между кадрами;
// после этого рендер должен пересоздать текстуру атласа.
Fonts buildFonts(ImGuiIO& io, const FontChoice& choice, const FontRead& read, const FontSizes& sizes = FontSizes());

}  // namespace mx::ui
