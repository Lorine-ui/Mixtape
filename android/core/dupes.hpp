// Повторы в списке песен: одно и то же название и исполнитель при близкой длительности.
#pragma once
#include <cmath>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include "model.hpp"
#include "text.hpp"

namespace mx {

// Возвращает пары «лишняя песня → та, что остаётся». Остаётся первая по списку, но скачанную не выбрасываем
// ради нескачанной. Фрагменты повторами не считаются.
inline std::vector<std::pair<std::string, std::string>> findDuplicates(const std::vector<const Track*>& list) {
    std::map<std::string, std::vector<const Track*>> groups;
    std::vector<std::string> order;
    for (const Track* t : list) {
        if (t->clip || nrm(t->title).empty()) continue;
        const std::string key = nrm(t->title) + "|" + nrm(t->artist);
        if (!groups.count(key)) order.push_back(key);
        groups[key].push_back(t);
    }
    std::vector<std::pair<std::string, std::string>> out;
    for (const auto& key : order) {
        std::vector<const Track*> kept;
        for (const Track* t : groups[key]) {
            const Track* same = nullptr;
            std::size_t at = 0;
            for (std::size_t i = 0; i < kept.size(); ++i)
                if (kept[i]->dur <= 0 || t->dur <= 0 || std::fabs(kept[i]->dur - t->dur) <= 8) { same = kept[i]; at = i; break; }
            if (!same) { kept.push_back(t); continue; }
            if (t->off && !same->off) {  // оставляем скачанную, а прежнюю считаем лишней
                for (auto& pr : out) if (pr.second == same->id) pr.second = t->id;
                out.push_back({same->id, t->id});
                kept[at] = t;
            } else if (t->id != same->id) {
                out.push_back({t->id, same->id});
            }
        }
    }
    return out;
}

}  // namespace mx
