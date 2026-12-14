#include "stats.hpp"

#include <algorithm>
#include <cstdio>
#include <ctime>

#include "text.hpp"

namespace mx {

bool ListenStats::add(const Track& t, double dt, const std::string& day, double& sessionSec) {
    if (dt <= 0 || dt > 5) return false;  // большой скачок времени (сон компьютера) не считаем
    std::string key = t.clip ? t.source + ":" + t.ref : t.id;
    TrackStat& s = tracks_[key];
    if (s.track.id.empty() || !t.clip) {
        s.track = t;
        s.track.off = false;
        s.track.cuts.clear();
        if (t.clip) {  // фрагмент засчитываем исходной песне
            s.track = Track::make(t.source, t.ref);
            s.track.title = t.lyricTitle();
            s.track.artist = t.lyricArtist();
            s.track.cover = t.cover;
            s.track.url = t.url;
        }
    }
    s.sec += dt;
    if (sessionSec + dt >= 10.0) s.last = static_cast<long long>(std::time(nullptr));
    total_ += dt;
    days_[day] += dt;
    Part& part = months_[day.substr(0, 7)][key];
    part.sec += dt;
    double before = sessionSec;
    sessionSec += dt;
    if (before < kPlaySec && sessionSec >= kPlaySec) {
        ++s.plays;
        ++part.plays;
        return true;
    }
    return false;
}

double ListenStats::daySec(const std::string& day) const {
    auto it = days_.find(day);
    return it == days_.end() ? 0.0 : it->second;
}

int ListenStats::playCount() const {
    int n = 0;
    for (auto& kv : tracks_) n += kv.second.plays;
    return n;
}

std::vector<const TrackStat*> ListenStats::topTracks(std::size_t n) const {
    std::vector<const TrackStat*> v;
    for (auto& kv : tracks_)
        if (kv.second.plays > 0 || kv.second.sec >= 10) v.push_back(&kv.second);
    std::sort(v.begin(), v.end(), [](const TrackStat* a, const TrackStat* b) {
        if (a->plays != b->plays) return a->plays > b->plays;
        return a->sec > b->sec;
    });
    if (v.size() > n) v.resize(n);
    return v;
}

std::vector<ArtistStat> ListenStats::topArtists(std::size_t n) const {
    std::map<std::string, ArtistStat> by;  // ключ — имя без регистра и лишних пробелов
    for (auto& kv : tracks_) {
        const Track& t = kv.second.track;
        std::string name = trim(t.artist);
        if (name.empty()) continue;
        ArtistStat& a = by[lower(name)];
        if (a.name.empty()) a.name = name;
        a.sec += kv.second.sec;
        a.plays += kv.second.plays;
    }
    std::vector<ArtistStat> v;
    for (auto& kv : by) v.push_back(kv.second);
    std::sort(v.begin(), v.end(), [](const ArtistStat& a, const ArtistStat& b) { return a.sec > b.sec; });
    if (v.size() > n) v.resize(n);
    return v;
}

std::vector<std::string> ListenStats::months() const {
    std::vector<std::string> v;
    for (auto& kv : days_) {
        const std::string m = kv.first.substr(0, 7);
        if (v.empty() || v.back() != m) v.push_back(m);
    }
    return v;
}

double ListenStats::monthSec(const std::string& month) const {
    double s = 0;
    for (auto& kv : days_) if (kv.first.compare(0, 7, month) == 0) s += kv.second;
    return s;
}

std::vector<TrackStat> ListenStats::monthTop(const std::string& month, std::size_t n) const {
    std::vector<TrackStat> v;
    auto m = months_.find(month);
    if (m == months_.end()) return v;
    for (auto& kv : m->second) {
        auto t = tracks_.find(kv.first);
        if (t == tracks_.end() || (kv.second.plays == 0 && kv.second.sec < 10)) continue;
        v.push_back({kv.second.sec, kv.second.plays, t->second.track});
    }
    std::sort(v.begin(), v.end(), [](const TrackStat& a, const TrackStat& b) {
        if (a.plays != b.plays) return a.plays > b.plays;
        return a.sec > b.sec;
    });
    if (v.size() > n) v.resize(n);
    return v;
}

std::vector<ArtistStat> ListenStats::monthArtists(const std::string& month, std::size_t n) const {
    std::map<std::string, ArtistStat> by;
    for (const TrackStat& s : monthTop(month, 100000)) {
        const std::string name = trim(s.track.artist);
        if (name.empty()) continue;
        ArtistStat& a = by[lower(name)];
        if (a.name.empty()) a.name = name;
        a.sec += s.sec;
        a.plays += s.plays;
    }
    std::vector<ArtistStat> v;
    for (auto& kv : by) v.push_back(kv.second);
    std::sort(v.begin(), v.end(), [](const ArtistStat& a, const ArtistStat& b) { return a.sec > b.sec; });
    if (v.size() > n) v.resize(n);
    return v;
}

std::vector<const TrackStat*> ListenStats::recent(std::size_t n) const {
    std::vector<const TrackStat*> out;
    for (const auto& kv : tracks_) if (kv.second.last > 0) out.push_back(&kv.second);
    std::sort(out.begin(), out.end(), [](const TrackStat* a, const TrackStat* b) { return a->last != b->last ? a->last > b->last : a->track.id < b->track.id; });
    if (out.size() > n) out.resize(n);
    return out;
}

Json ListenStats::toJson() const {
    Json j = Json::object();
    j.set("total", Json(total_));
    Json days = Json::object();
    for (auto& kv : days_) days.set(kv.first, Json(kv.second));
    j.set("days", days);
    Json tr = Json::object();
    for (auto& kv : tracks_) {
        Json o = Json::object();
        o.set("sec", Json(kv.second.sec));
        o.set("plays", Json(kv.second.plays));
        o.set("t", mx::toJson(kv.second.track));
        if (kv.second.last) o.set("last", Json(static_cast<double>(kv.second.last)));
        tr.set(kv.first, o);
    }
    j.set("tracks", tr);
    Json ms = Json::object();
    for (auto& m : months_) {
        Json mo = Json::object();
        for (auto& kv : m.second) {
            Json o = Json::object();
            o.set("sec", Json(kv.second.sec));
            o.set("plays", Json(kv.second.plays));
            mo.set(kv.first, o);
        }
        ms.set(m.first, mo);
    }
    j.set("months", ms);
    return j;
}

void ListenStats::fromJson(const Json& j) {
    *this = ListenStats();
    total_ = j["total"].asNum();
    const Json& days = j["days"];
    for (std::size_t i = 0; i < days.keys().size(); ++i) days_[days.keys()[i]] = days.items()[i].asNum();
    const Json& ms = j["months"];
    for (std::size_t i = 0; i < ms.keys().size(); ++i) {
        const Json& mo = ms.items()[i];
        for (std::size_t k = 0; k < mo.keys().size(); ++k)
            months_[ms.keys()[i]][mo.keys()[k]] = {mo.items()[k]["sec"].asNum(), static_cast<int>(mo.items()[k]["plays"].asNum())};
    }
    const Json& tr = j["tracks"];
    for (std::size_t i = 0; i < tr.keys().size(); ++i) {
        const Json& o = tr.items()[i];
        TrackStat s;
        s.sec = o["sec"].asNum();
        s.plays = static_cast<int>(o["plays"].asNum());
        s.track = trackFromJson(o["t"]);
        s.last = static_cast<long long>(o["last"].asNum());
        if (s.track.id.empty()) continue;
        tracks_[tr.keys()[i]] = s;
    }
}

std::string localDay(int back) {
    std::time_t now = std::time(nullptr) - static_cast<std::time_t>(back) * 24 * 3600;
    std::tm lt{};
#ifdef _WIN32
    localtime_s(&lt, &now);
#else
    localtime_r(&now, &lt);
#endif
    char buf[16];
    std::snprintf(buf, sizeof buf, "%04d-%02d-%02d", lt.tm_year + 1900, lt.tm_mon + 1, lt.tm_mday);
    return buf;
}

}  // namespace mx
