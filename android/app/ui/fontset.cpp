#include "fontset.hpp"

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstring>
#include <list>

#define STBTT_STATIC
#define STB_TRUETYPE_IMPLEMENTATION
#include "imstb_truetype.h"

namespace mx::ui {

namespace {

const FontDef kFonts[] = {
    {"default", "Обычный", FontSource::System, "segoeui.ttf", "seguisb.ttf"},
    // присланные образцы
    {"chaos16", "CHAOS16", FontSource::Bundled, "Chaos16.ttf", nullptr},
    {"quantum", "Quantum", FontSource::Bundled, "Quantum.ttf", nullptr},
    {"vasek", "Vasek", FontSource::Bundled, "Vasek.ttf", nullptr, 1.8f},
    {"excalifont", "Excalifont", FontSource::Bundled, "Excalifont.ttf", nullptr},
    // шрифты Windows с кириллицей; те, которых на компьютере нет, в настройках не показываются
    {"segoeprint", "Segoe Print", FontSource::System, "segoepr.ttf", "segoeprb.ttf"},
    {"segoescript", "Segoe Script", FontSource::System, "segoesc.ttf", "segoescb.ttf"},
    {"gabriola", "Gabriola", FontSource::System, "Gabriola.ttf", nullptr},
    {"comic", "Comic Sans", FontSource::System, "comic.ttf", "comicbd.ttf"},
    {"consolas", "Consolas", FontSource::System, "consola.ttf", "consolab.ttf"},
    {"courier", "Courier New", FontSource::System, "cour.ttf", "courbd.ttf"},
    {"georgia", "Georgia", FontSource::System, "georgia.ttf", "georgiab.ttf"},
    {"palatino", "Palatino", FontSource::System, "pala.ttf", "palab.ttf"},
    {"constantia", "Constantia", FontSource::System, "constan.ttf", "constanb.ttf"},
    {"candara", "Candara", FontSource::System, "Candara.ttf", "Candarab.ttf"},
    {"corbel", "Corbel", FontSource::System, "corbel.ttf", "corbelb.ttf"},
    {"trebuchet", "Trebuchet", FontSource::System, "trebuc.ttf", "trebucbd.ttf"},
    {"bahnschrift", "Bahnschrift", FontSource::System, "bahnschrift.ttf", nullptr},
    {"franklin", "Franklin", FontSource::System, "framd.ttf", nullptr},
    {"impact", "Impact", FontSource::System, "impact.ttf", nullptr},
    // свой файл (кнопка «Свой шрифт»)
    {"custom", "Свой", FontSource::User, "custom.ttf", nullptr},
};

// Файлы нужны до конца сборки, диапазоны — пока жив атлас; переезжать в памяти им нельзя (std::list адреса не меняет).
std::list<std::string> g_blobs;
std::list<ImVector<ImWchar>> g_ranges;

const std::string* keep(std::string bytes) {
    if (!validFont(bytes)) return nullptr;
    g_blobs.push_back(std::move(bytes));
    return &g_blobs.back();
}

ImFont* add(ImFontAtlas& atlas, const std::string* data, float px, const ImWchar* ranges, bool merge, bool sharp = true, float ink = 1.f) {
    if (!data) return nullptr;
    ImFontConfig cfg;
    cfg.FontDataOwnedByAtlas = false;
    cfg.MergeMode = merge;
    cfg.OversampleH = sharp && px < 24.f ? 3 : 1;
    cfg.OversampleV = 1;
    cfg.RasterizerMultiply = ink;
    return atlas.AddFontFromMemoryTTF(const_cast<char*>(data->data()), static_cast<int>(data->size()), px, &cfg, ranges);
}

// Подгоняет шрифт под обычный: близкая высота заглавных и строчных и та же середина строки, слишком широкий — чуть мельче.
FontFit fitTo(const ImFont* f, const ImFont* ref) {
    FontFit r;
    if (!f || !ref || f == ref) return r;
    auto glyph = [](const ImFont* cx, ImWchar cyr, ImWchar lat) {
        ImFont* x = const_cast<ImFont*>(cx);  // поиск глифа в ImGui 1.91 не помечен const
        const ImFontGlyph* g = x->FindGlyphNoFallback(cyr);
        return g ? g : x->FindGlyphNoFallback(lat);
    };
    const ImFontGlyph* a = glyph(f, 0x041D, 'H');  // «Н»
    const ImFontGlyph* b = glyph(ref, 0x041D, 'H');
    if (!a || !b || a->Y1 - a->Y0 < 1.f) return r;
    r.k = (b->Y1 - b->Y0) / ref->FontSize / ((a->Y1 - a->Y0) / f->FontSize);
    // у рукописных и пиксельных шрифтов строчные намного ниже заглавных: учитываем и их, иначе текст выходит мелким
    const ImFontGlyph* c = glyph(f, 0x043E, 'o');  // «о»
    const ImFontGlyph* d = glyph(ref, 0x043E, 'o');
    if (c && d && c->Y1 - c->Y0 >= 1.f) r.k = std::sqrt(r.k * (d->Y1 - d->Y0) / ref->FontSize / ((c->Y1 - c->Y0) / f->FontSize));
    r.k = std::clamp(r.k, 0.8f, 1.55f);
    const char* sample = "Моя музыка Shuffle 123";
    const float wa = const_cast<ImFont*>(f)->CalcTextSizeA(f->FontSize, FLT_MAX, 0.f, sample).x / f->FontSize;
    const float wb = const_cast<ImFont*>(ref)->CalcTextSizeA(ref->FontSize, FLT_MAX, 0.f, sample).x / ref->FontSize;
    if (wb > 0 && wa * r.k > wb * 1.2f) r.k = std::max(0.82f, wb * 1.2f / wa);
    const float ca = (a->Y0 + a->Y1) * 0.5f / f->FontSize, cb = (b->Y0 + b->Y1) * 0.5f / ref->FontSize;
    r.dy = cb - ca * r.k;
    return r;
}

}  // namespace

int fontCount() { return static_cast<int>(sizeof(kFonts) / sizeof(kFonts[0])); }
const FontDef& fontDef(int i) { return kFonts[std::clamp(i, 0, fontCount() - 1)]; }

bool validFont(const std::string& s) {
    if (s.size() < 512) return false;
    const char* p = s.data();
    const bool magic = std::memcmp(p, "\0\1\0\0", 4) == 0 || std::memcmp(p, "OTTO", 4) == 0 ||
                       std::memcmp(p, "true", 4) == 0 || std::memcmp(p, "ttcf", 4) == 0;
    if (!magic) return false;
    const unsigned char* d = reinterpret_cast<const unsigned char*>(p);
    const int off = stbtt_GetFontOffsetForIndex(d, 0);
    if (off < 0 || static_cast<std::size_t>(off) >= s.size()) return false;
    stbtt_fontinfo info;
    if (!stbtt_InitFont(&info, d, off)) return false;
    return stbtt_FindGlyphIndex(&info, 'A') != 0 || stbtt_FindGlyphIndex(&info, 0x0410) != 0;
}

Fonts buildFonts(ImGuiIO& io, const FontChoice& choice, const FontRead& read, const FontSizes& sizes) {
    ImFontAtlas& atlas = *io.Fonts;
    atlas.Clear();
    g_blobs.clear();
    g_ranges.clear();

    auto build = [&](ImFontGlyphRangesBuilder& b) {
        ImVector<ImWchar> r;
        b.BuildRanges(&r);
        g_ranges.push_back(r);
        return static_cast<const ImWchar*>(g_ranges.back().Data);
    };
    ImFontGlyphRangesBuilder full;
    full.AddRanges(atlas.GetGlyphRangesDefault());
    full.AddRanges(atlas.GetGlyphRangesCyrillic());
    static const ImWchar latinExt[] = {0x0100, 0x017F, 0x0218, 0x021B, 0};  // польские, турецкие и др. буквы (ł ś ğ ş ı İ …)
    full.AddRanges(latinExt);
    static const ImWchar extra[] = {0x2010, 0x2027, 0x2190, 0x21FF, 0x2212, 0x2212, 0x00D7, 0x00D7, 0x2026, 0x2026, 0x00B0, 0x00B0, 0};
    full.AddRanges(extra);
    const ImWchar* ranges = build(full);
    ImFontGlyphRangesBuilder few;  // только для образцов и замеров
    few.AddText("Аа Bb Моя музыка Shuffle 123 НHo ...");
    const ImWchar* sampleRanges = build(few);

    auto system = [&](std::initializer_list<const char*> names) -> const std::string* {
        for (const char* n : names)
            if (const std::string* d = keep(read(FontSource::System, n))) return d;
        return nullptr;
    };
    const std::string* uiReg = system({"segoeui.ttf"});
    const std::string* uiSemi = system({"seguisb.ttf", "segoeuib.ttf"});  // полужирный читается мягче жирного
    const std::string* uiBold = system({"segoeuib.ttf", "seguisb.ttf"});
    const std::string* cjk = system({"YuGothR.ttc", "meiryo.ttc", "msyh.ttc", "malgun.ttf"});

    auto load = [&](const FontDef& d, bool bold) -> const std::string* {
        if (bold && !d.bold) return nullptr;
        const std::string file = bold ? d.bold : d.regular;
        std::string bytes = read(d.source, file);
        if (bytes.empty() && d.source != FontSource::System && file.size() > 4)  // тот же шрифт в формате OTF
            bytes = read(d.source, file.substr(0, file.size() - 4) + ".otf");
        return keep(std::move(bytes));
    };

    // выбранный вариант (если его файла нет — обычный)
    Fonts out;
    const std::string *chReg = nullptr, *chBold = nullptr;
    float chInk = 1.f;
    for (const FontDef& d : kFonts) {
        if (choice.id != d.id || choice.id == "default") continue;
        chReg = load(d, false);
        chBold = load(d, true);
        if (!chBold) chBold = chReg;
        if (chReg) { out.current = d.id; chInk = d.ink; }
    }

    // ImGui 1.91 рисует текст из заранее «запечённого» атласа: если печь крупно, а рисовать мелко, буквы
    // мутнеют. Поэтому два размера: 18 px для обычного текста и 34 px для заголовков; drawText выбирает сам.
    auto face = [&](const std::string* custom, const std::string* base, float px, bool withCjk) -> ImFont* {
        ImFont* f = add(atlas, custom ? custom : base, px, ranges, false, true, custom ? chInk : 1.f);
        if (!f) return nullptr;
        if (custom && base) add(atlas, base, px, ranges, true);  // чего нет в выбранном шрифте — из обычного
        // японские и китайские названия — только в мелком размере, иначе атлас раздувается до сотни мегабайт
        if (withCjk && cjk) add(atlas, cjk, px, atlas.GetGlyphRangesJapanese(), true, false);
        return f;
    };
    const bool small = chReg && !choice.titlesOnly;
    out.regular = face(small ? chReg : nullptr, uiReg, sizes.small, true);
    if (!out.regular) out.regular = atlas.AddFontDefault();  // первый шрифт атласа — для полей ввода
    out.bold = face(small ? chBold : nullptr, uiSemi, sizes.small, true);
    out.regularL = face(small ? chReg : nullptr, uiReg, sizes.big, false);
    out.boldL = face(chReg ? chBold : nullptr, uiBold, sizes.big, false);
    if (!out.bold) out.bold = out.regular;

    ImFont* refReg = add(atlas, uiReg, sizes.preview, sampleRanges, false);
    ImFont* refBold = add(atlas, uiBold, sizes.preview, sampleRanges, false);
    for (const FontDef& d : kFonts) {
        const bool isDefault = std::string(d.id) == "default";
        const std::string* data = isDefault ? uiReg : load(d, false);
        if (!data) continue;
        ImFont* f = add(atlas, data, sizes.preview, sampleRanges, false, true, d.ink);
        if (f && !isDefault && uiReg) add(atlas, uiReg, sizes.preview, sampleRanges, true);
        if (f) out.previews.push_back({d.id, f, {}});
    }
    atlas.Build();
    g_blobs.clear();  // ImGui сделал свои копии файлов, наши больше не нужны

    if (chReg) {
        if (small) {
            out.fits[0] = fitTo(out.regular, refReg);
            out.fits[1] = fitTo(out.bold, refBold ? refBold : refReg);
            out.fits[2] = fitTo(out.regularL, refReg);
        }
        out.fits[3] = fitTo(out.boldL, refBold ? refBold : refReg);
    }
    for (FontPreview& p : out.previews)
        if (p.id != "default") p.fit = fitTo(p.font, refReg);
    return out;
}

}  // namespace mx::ui
