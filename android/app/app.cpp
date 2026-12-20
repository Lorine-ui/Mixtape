#include <cctype>
#include "app.hpp"
#include "dupes.hpp"
#include "sha256.hpp"
#include "version.hpp"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <random>
#include <set>

#include "text.hpp"

namespace fs = std::filesystem;

namespace mx {

namespace {

std::mt19937& rng() {
    static std::mt19937 g{std::random_device{}()};
    return g;
}
int randInt(int n) { return n <= 0 ? 0 : static_cast<int>(rng()() % static_cast<unsigned>(n)); }

fs::path P(const std::string& s) { return fs::u8path(s); }

// Стабильный хеш для имён файлов офлайн-копий (std::hash от сборки к сборке может отличаться).
std::string fnv(const std::string& s) {
    unsigned long long h = 1469598103934665603ULL;
    for (unsigned char c : s) { h ^= c; h *= 1099511628211ULL; }
    char buf[20];
    std::snprintf(buf, sizeof(buf), "%016llx", h);
    return buf;
}

// Формат определяем по первым байтам: надёжнее, чем доверять заголовку ответа.
std::string sniffExt(const std::string& b, const std::string& fallback) {
    if (b.size() > 12) {
        if (b.compare(0, 4, "fLaC") == 0) return "flac";
        if (b.compare(0, 4, "OggS") == 0) return "ogg";
        if (b.compare(0, 4, "RIFF") == 0) return "wav";
        if (b.compare(4, 4, "ftyp") == 0) return "m4a";
        if (b.compare(0, 3, "ID3") == 0) return "mp3";
        if (static_cast<unsigned char>(b[0]) == 0xFF && (static_cast<unsigned char>(b[1]) & 0xE0) == 0xE0)
            return (static_cast<unsigned char>(b[1]) & 0x06) == 0 ? "aac" : "mp3";
    }
    return fallback.empty() ? "mp3" : fallback;
}

const char* kGenres[] = {"lofi", "synthwave", "ambient", "indie rock", "jazz", "house", "techno", "hip hop", "drum and bass",
                         "chillout", "trap", "metal", "folk", "classical piano", "dubstep", "electro swing", "vaporwave",
                         "funk", "reggae", "shoegaze", "post rock", "acoustic", "orchestral", "city pop", "phonk",
                         "jungle", "trance", "disco", "blues", "k-pop", "j-pop", "русский рок", "русский рэп", "bossa nova"};

}  // namespace

App::App(std::string dir, Platform pf) : dataDir(std::move(dir)), platform(std::move(pf)) {}

App::~App() { stop_ = true; wcv_.notify_all(); for (auto& w : workers_) w.detach(); }

double App::now() const { return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0_).count(); }

std::string App::audioFilePath(const std::string& name) const { return (P(dataDir) / "files" / P(name)).u8string(); }
std::string App::offlinePath(const Track& t, const std::string&) const {
    return (P(dataDir) / "offline" / (fnv(t.baseId()) + ".bin")).u8string();
}

// ---------- запуск ----------

std::shared_ptr<Library> App::snapshot(bool full) const {
    auto s = std::make_shared<Library>();
    s->settings = lib.settings;
    if (full) s->tracks = lib.tracks;
    return s;
}

bool App::init(std::string* err) {
    std::error_code ec;
    fs::create_directories(P(dataDir) / "offline", ec);
    fs::create_directories(P(dataDir) / "files", ec);

    std::string lp = (P(dataDir) / "library.json").u8string(), e;
    const bool freshInstall = !fs::exists(P(lp), ec);
    if (fs::exists(P(lp), ec) && !lib.load(lp, &e)) {
        fs::copy_file(P(lp), P(lp + ".broken"), fs::copy_options::overwrite_existing, ec);
        toast("Библиотека повреждена, копия сохранена как library.json.broken");
    }
    if (freshInstall && lib.getStr("lang", "").empty()) {
        lib.set("lang", Json(std::string("en")));  // первый запуск — по-английски, язык выбирают в приветствии
        lib.set("welcomed", Json(false));
    }
    std::string cache;
    Json cj;
    if (readFile((P(dataDir) / "lyrics_cache.json").u8string(), cache) && Json::tryParse(cache, cj))
        for (std::size_t i = 0; i < cj.keys().size(); ++i) lyCache_[cj.keys()[i]] = lyricsFromJson(cj.items()[i]);

    volume = static_cast<float>(lib.getNum("vol", 0.8));
    player.setVolume(volume);
    std::string aerr;
    audioOk = player.start(&aerr);
    if (!audioOk) toast(aerr);

    try {
        http_ = makeHttp();
        net_ = std::make_unique<Net>(*http_);
        if (platform.ytDlpFetch) net_->ytExternal = platform.ytDlpFetch;
    } catch (const std::exception& ex) {
        if (err) *err = ex.what();
        return false;
    }
    if (platform.isOnline) online = platform.isOnline();
    std::string st;
    Json sj;
    if (readFile((P(dataDir) / "stats.json").u8string(), st) && Json::tryParse(st, sj)) stats.fromJson(sj);
    socialLoad();
    cloudLoadState();
    scanLegacy();
    if (!legacy.empty() && !lib.getBool("legacyAsked", false) && lib.playlists.empty() &&
        lib.list([](const Track&) { return true; }).empty()) {
        lib.set("legacyAsked", Json(true));
        toast("Найдена музыка из старой версии. Настройки \u2192 Данные \u2192 «Перенести»", 9.0);
    }
    for (int i = 0; i < 6; ++i) workers_.emplace_back([this] { workerLoop(); });
    return true;
}

void App::saveNow() {
    lib.set("vol", Json(static_cast<double>(volume)));
    std::string e;
    if (lib.save((P(dataDir) / "library.json").u8string(), &e)) dirty_ = false;
    writeFileAtomic((P(dataDir) / "stats.json").u8string(), stats.toJson().dump());
    statsDirty_ = false;
    if (lyCacheDirty_) saveLyricsCache();
}

void App::shutdown() {
    socialSave();
    if (acct.loggedIn()) cloudSaveState();
    writeFileAtomic((P(dataDir) / "stats.json").u8string(), stats.toJson().dump());
    std::string e;
    lib.set("vol", Json(static_cast<double>(volume)));
    lib.save((P(dataDir) / "library.json").u8string(), &e);
    saveLyricsCache();
    purgeUndo();
    stop_ = true;
    cancelFolderSave();
    cancelLoad_->store(true);
    player.pause();
}

void App::saveLyricsCache() {
    while (lyCache_.size() > 400) lyCache_.erase(lyCache_.begin());
    Json j = Json::object();
    for (auto& kv : lyCache_) j.set(kv.first, toJson(kv.second));
    writeFileAtomic((P(dataDir) / "lyrics_cache.json").u8string(), j.dump());
    lyCacheDirty_ = false;
}

// ---------- потоки ----------

void App::workerLoop() {
    for (;;) {
        std::function<void()> job;
        {
            std::unique_lock<std::mutex> lk(wmu_);
            wcv_.wait(lk, [this] { return stop_.load() || !work_.empty(); });
            if (stop_.load()) return;
            job = std::move(work_.front());
            work_.pop_front();
        }
        try { job(); } catch (...) {}
    }
}

void App::async(std::function<void()> fn) {
    { std::lock_guard<std::mutex> lk(wmu_); work_.push_back(std::move(fn)); }
    wcv_.notify_one();
}

void App::post(std::function<void()> fn, double delaySec) {
    std::lock_guard<std::mutex> lk(qmu_);
    uiQueue_.push_back({now() + delaySec, std::move(fn)});
}

void App::fetchUrl(const std::string& url, std::function<void(std::string)> cb) {
    async([this, url, cb] {
        std::string body;
        try {
            HttpOptions o;
            o.headers = {{"User-Agent", "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 Chrome/130.0 Safari/537.36"}};
            o.timeoutMs = 12000;
            o.maxBytes = 20u << 20;
            HttpResponse r = http_->request(url, o);
            if (r.ok()) body = std::move(r.body);
        } catch (const std::exception&) {}
        post([cb, body] { cb(body); });
    });
}

void App::loadTrending() {
    if (trendingLoading || !online || !trending.empty()) return;
    trendingLoading = true;
    async([this] {
        std::vector<Track> t;
        try { t = net_->audiusTrending(); } catch (const std::exception&) {}
        post([this, t] {
            trendingLoading = false;
            trending = t;
            for (auto& x : trending) if (!lib.has(x.id)) cache_[x.id] = x;
        });
    });
}

void App::toast(const std::string& msg, double seconds) {
    toastText = msg;
    toastLen = seconds;
    toastUntil = now() + seconds;
}

void App::frame() {
    // задачи из рабочих потоков
    std::vector<std::function<void()>> due;
    {
        std::lock_guard<std::mutex> lk(qmu_);
        double t = now();
        for (auto it = uiQueue_.begin(); it != uiQueue_.end();) {
            if (it->at <= t) { due.push_back(std::move(it->fn)); it = uiQueue_.erase(it); }
            else ++it;
        }
    }
    for (auto& f : due) f();

    double t = now();
    if (t - lastOnlineCheck_ > 3) {
        lastOnlineCheck_ = t;
        if (platform.isOnline) online = platform.isOnline();
    }
    if (player.ended() && cur && !loading) {
        if (!ended_handled_) { ended_handled_ = true; onEnded(); }
    } else if (!player.ended()) {
        ended_handled_ = false;
    }
    if (sleepAt > 0 && t >= sleepAt) {
        sleepAt = 0;
        player.pause();
        toast("Таймер сна: музыка остановлена");
    }
    if (dirty_ && t - lastChange_ > 1.2) {
        dirty_ = false;
        std::string e;
        if (!lib.save((P(dataDir) / "library.json").u8string(), &e)) toast("Не удалось сохранить данные: " + e);
    }
    if (lyCacheDirty_) saveLyricsCache();
    applySound();
    maybePrefetch();
    maybeCrossfade();
    if (t >= updateAt_) { updateAt_ = t + 24 * 3600; checkUpdates(); }
    if (platform.takeShared && t >= shareAt_) {
        shareAt_ = t + 0.5;
        const std::string s = platform.takeShared();
        if (!s.empty()) addShared(s);
    }
    // уведомление «что играет» (телефон): только при изменении
    if (platform.nowPlaying) {
        bool playing = cur && (isPlaying() || loading);
        const std::string cover = !cur ? std::string() : cur->ownCover.empty() ? cur->cover : "file:" + cur->ownCover;
        std::string id = cur ? cur->id + "\n" + cur->title + "\n" + cur->artist + "\n" + cover : std::string();
        if (playing != npPlaying_ || id != npId_) {
            npPlaying_ = playing;
            npId_ = id;
            if (cur) platform.nowPlaying(playing, cur->title, cur->artist, cover);
        }
    }

    // статистика: пока песня звучит, копим время (с выключенным экраном тоже — frame() вызывается и там)
    double dtl = lastTick_ > 0 ? t - lastTick_ : 0;
    lastTick_ = t;
    if (cur && !loading && isPlaying() && !previewing_ && dtl > 0) {
        stats.add(*cur, dtl, localDay(), sessionSec_);
        statsDirty_ = true;
    }
    if (statsDirty_ && t - statsSavedAt_ > 30) saveStats();
    cloudTick();
}

void App::saveStats() {
    statsSavedAt_ = now();
    statsDirty_ = false;
    std::string data = stats.toJson().dump(), path = (P(dataDir) / "stats.json").u8string();
    async([path, data] { writeFileAtomic(path, data); });
}

void App::resetStats() {
    stats = ListenStats();
    statsDirty_ = true;
    saveStats();
}

std::vector<const Track*> App::topTracks(std::size_t n) {
    std::vector<const Track*> out;
    for (const TrackStat* s : stats.topTracks(n)) {
        if (const Track* t = lib.find(s->track.id)) { out.push_back(t); continue; }
        auto it = cache_.find(s->track.id);
        if (it == cache_.end()) it = cache_.emplace(s->track.id, s->track).first;
        out.push_back(&it->second);
    }
    return out;
}

// ---------- навигация и поиск ----------

void App::openView(ViewKind v, const std::string& playlistId) {
    if (v != view || playlistId != viewPlaylist) listFilter.clear();
    view = v;
    viewPlaylist = playlistId;
    if (v == ViewKind::History)
        for (const TrackStat* r : stats.recent(100))
            if (!lib.has(r->track.id)) cache_[r->track.id] = r->track;
}

std::vector<App::Follow> App::follows() const {
    std::vector<Follow> out;
    for (const Json& j : lib.settings["follows"].items()) out.push_back({j["n"].asStr(), j["c"].asStr()});
    return out;
}

bool App::isFollowing(const std::string& name) const {
    const std::string k = lower(trim(name));
    for (const Follow& f : follows()) if (lower(trim(f.name)) == k) return true;
    return false;
}

void App::setFollow(const std::string& name, const std::string& cover, bool on, bool quiet) {
    const std::string k = lower(trim(name));
    if (k.empty()) return;
    Json arr = Json::array();
    for (const Follow& f : follows()) {
        if (lower(trim(f.name)) == k) continue;
        Json o = Json::object();
        o.set("n", Json(f.name));
        o.set("c", Json(f.cover));
        arr.push(o);
    }
    if (on) {
        Json o = Json::object();
        o.set("n", Json(name));
        o.set("c", Json(cover));
        arr.push(o);
    }
    lib.set("follows", arr);
    touch();
    if (!quiet) toast((on ? "Вы подписались на " : "Вы отписались от ") + name);
}

void App::openArtist(const std::string& names, bool strict) {
    const std::string name = firstArtist(names);
    if (name.empty()) return;
    view = ViewKind::Artist;
    viewPlaylist = "artist:" + lower(name);  // ключ страницы: при смене исполнителя интерфейс начинает с начала
    // тот же исполнитель, что уже открыт (или грузится): ничего не перезагружаем
    if (lower(artist.name) == lower(name) && (artist.loading || artist.error.empty())) return;
    artist = ArtistView();
    artist.name = name;
    artist.loading = true;
    const int token = ++artistToken_;
    async([this, name, token, strict] {
        YtmArtistPage pg;
        std::string err;
        try { pg = net_->ytArtist(name, strict); } catch (const std::exception& e) { err = e.what(); }
        post([this, pg, err, token, strict, name] {
            if (token != artistToken_) return;
            artist.loading = false;
            if (!err.empty()) {
                artist.error = err;
                if (strict && view == ViewKind::Artist) {  // на YouTube Music такого нет: показываем обычный поиск по имени
                    toast("Это не исполнитель YouTube Music, показываю поиск");
                    search(name);
                }
                return;
            }
            artist.name = pg.name;
            artist.cover = pg.cover;
            if (!pg.cover.empty() && isFollowing(pg.name)) {  // у подписки обложка всегда свежая
                for (const Follow& f : follows())
                    if (lower(trim(f.name)) == lower(trim(pg.name)) && f.cover != pg.cover) setFollow(pg.name, pg.cover, true, true);
            }
            artist.songs = pg.songs;
            artist.albums = pg.albums;
            artist.singles = pg.singles;
            for (auto& t : artist.songs) if (!lib.has(t.id)) cache_[t.id] = t;
        });
    });
}

void App::openAlbum(const YtmAlbum& a) {
    view = ViewKind::Album;
    viewPlaylist = "album:" + a.id;
    if (album.id == a.id && (album.loading || album.error.empty())) return;
    album = AlbumView();
    album.id = a.id;
    album.title = a.title;
    album.cover = a.cover;
    album.loading = true;
    const int token = ++albumToken_;
    async([this, id = a.id, token] {
        YtmAlbumPage pg;
        std::string err;
        try { pg = net_->ytAlbum(id); } catch (const std::exception& e) { err = e.what(); }
        post([this, pg, err, token] {
            if (token != albumToken_) return;
            album.loading = false;
            if (!err.empty()) { album.error = err; return; }
            if (!pg.title.empty()) album.title = pg.title;
            if (!pg.cover.empty()) album.cover = pg.cover;
            album.artist = pg.artist;
            album.year = pg.year;
            album.tracks = pg.tracks;
            for (auto& t : album.tracks) if (!lib.has(t.id)) cache_[t.id] = t;
        });
    });
}

// Поиск и порядок — только в своих списках; у поиска, альбомов и подборок порядок задан источником.
std::vector<const Track*> App::currentList() const {
    std::vector<const Track*> out = baseList();
    listTotal = out.size();
    if (view != ViewKind::Library && view != ViewKind::Playlist && view != ViewKind::Offline && view != ViewKind::Clips) return out;
    const std::string q = lower(trim(listFilter));
    if (!q.empty())
        out.erase(std::remove_if(out.begin(), out.end(), [&](const Track* t) {
            return lower(t->title).find(q) == std::string::npos && lower(t->artist).find(q) == std::string::npos &&
                   !(q.size() >= 4 && lyricsHas(*t, q));
        }), out.end());
    const int sort = static_cast<int>(lib.getNum("listSort", 0));
    if (sort == 1 || sort == 2) {
        std::vector<std::pair<std::string, const Track*>> keyed;
        for (const Track* t : out) keyed.push_back({sort == 1 ? lower(t->title) : lower(t->artist) + "\n" + lower(t->title), t});
        std::stable_sort(keyed.begin(), keyed.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
        for (std::size_t i = 0; i < out.size(); ++i) out[i] = keyed[i].second;
    } else if (sort == 3) {
        std::reverse(out.begin(), out.end());
    }
    return out;
}

// ---------- своё название и обложка ----------

void App::editTrack(const Track& src, const std::string& title, const std::string& artist) {
    const std::string name = trim(title);
    if (name.empty()) return;
    Track& a = lib.add(src);
    a.title = name;
    a.artist = trim(artist);
    syncCopies(a);
    touch();
    toast("Изменения сохранены");
}

void App::setTrackCover(const Track& src, const std::string& imagePath) {
    std::string out;
    std::error_code ec;
    if (!imagePath.empty()) {
        std::string bytes, err;
        if (!readFile(imagePath, bytes) || bytes.empty() || bytes.size() > (20u << 20)) { toast("Не получилось прочитать картинку"); return; }
        fs::create_directories(P(dataDir) / "covers", ec);
        out = (P(dataDir) / "covers" / (newId() + ".img")).u8string();
        if (!writeFileAtomic(out, bytes, &err)) { toast("Не получилось прочитать картинку"); return; }
    }
    Track& a = lib.add(src);
    if (!a.ownCover.empty()) fs::remove(P(a.ownCover), ec);
    a.ownCover = out;
    syncCopies(a);
    touch();
}

// копии песни в поиске и в проигрывателе показывают то же, что библиотека
void App::syncCopies(const Track& a) {
    auto apply = [&](Track& t) {
        if (t.id != a.id) return;
        t.title = a.title;
        t.artist = a.artist;
        t.ownCover = a.ownCover;
    };
    for (auto& kv : cache_) apply(kv.second);
    for (auto& t : results) apply(t);
    if (cur) apply(*cur);
}

// ---------- «Поделиться» ----------

void App::addShared(const std::string& text) {
    // приложения присылают и текст вокруг ссылки: берём только саму ссылку
    std::string link = trim(text);
    const std::size_t at = link.find("http");
    if (at != std::string::npos) {
        const std::size_t end = link.find_first_of(" \r\n\t", at);
        link = link.substr(at, end == std::string::npos ? std::string::npos : end - at);
    }
    if (link.empty()) return;
    if (at == std::string::npos) { search(link); return; }  // просто название — ищем
    if (!online) { toast("Нет интернета: ссылку не открыть"); return; }
    const bool video = link.find("youtu") != std::string::npos && !ytVideoId(link).empty() && ytListId(link).empty();
    if (video) {
        toast("Получаю песню по ссылке…");
        const std::string id = ytVideoId(link);
        async([this, id] {
            Track t = net_->ytFromLink(id);
            post([this, t] {
                if (!lib.has(t.id)) toggleFavorite(t);
                openView(ViewKind::Library);
                toast("Добавлено в «Мою музыку»: " + t.title);
            });
        });
    } else if (parseSpotifyLink(link).ok() || !ytListId(link).empty() || (isScLink(link) && link.find("/sets/") != std::string::npos)) {
        importPrefill = link;
        openImportModal = true;
        startImportLink(link);
    } else {
        search(link);
    }
}

// ---------- новые версии ----------

void App::checkUpdates() {
    if (!online || !lib.getBool("updates", true)) return;
    if (!updating && updateFile_.empty()) { std::error_code ec; fs::remove_all(P(dataDir + "/update"), ec); }  // остатки прошлого обновления
    const std::string asset = platform.updateAsset;
    async([this, asset] {
        std::string tag, url, sha;
        try {
            HttpOptions o;
            o.headers = {{"User-Agent", "Mixtape"}, {"Accept", "application/vnd.github+json"}};
            o.timeoutMs = 12000;
            o.maxBytes = 2u << 20;
            const HttpResponse r = http_->request(kReleaseApi, o);
            if (r.ok()) {
                const Json j = Json::parse(r.body);
                tag = j["tag_name"].asStr();
                for (const Json& a : j["assets"].items()) {
                    if (asset.empty() || a["name"].asStr() != asset) continue;
                    url = a["browser_download_url"].asStr();
                    sha = lower(a["digest"].asStr());
                }
            }
        } catch (const std::exception&) {}
        // ставим только то, что лежит в релизах этого проекта на GitHub и имеет контрольную сумму
        if (url.rfind("https://github.com/Lorine-ui/Mixtape/releases/download/", 0) != 0) url.clear();
        if (sha.rfind("sha256:", 0) == 0) sha = sha.substr(7); else sha.clear();
        post([this, tag, url, sha] {
            if (tag.empty() || !newerVersion(tag, kVersion) || tag == newVersion) return;
            newVersion = tag;
            updateUrl_ = url;
            updateSha_ = sha;
            updateFile_.clear();
            toast("Вышла новая версия Mixtape: " + tag);
        });
    });
}

std::string App::updateLabel() const {
    if (updating) return "Скачиваю обновление… " + std::to_string(static_cast<int>(updateProg.load() * 100.f)) + "%";
    return "Скачать новую версию " + newVersion;
}

// Одно нажатие: скачать файл новой версии, сверить сумму с указанной на GitHub и дать системе поставить.
// Не получилось (нет суммы, нельзя писать в папку программы…) — просто открывается страница загрузки.
void App::installUpdate() {
    if (updating) return;
    auto fallback = [this] { if (platform.openUrl) platform.openUrl(kReleasePage); };
    if (!platform.installUpdate || updateUrl_.empty() || updateSha_.size() != 64) { fallback(); return; }
    std::error_code ec;
    if (!updateFile_.empty() && fs::exists(P(updateFile_), ec)) {  // уже скачано (например, ждали разрешения на установку)
        const std::string msg = platform.installUpdate(updateFile_);
        if (!msg.empty()) toast(msg, 7);
        return;
    }
    updating = true;
    updateProg = 0;
    const std::string url = updateUrl_, sha = updateSha_;
    const std::string dir = dataDir + "/update";
    const std::string path = dir + "/" + platform.updateAsset;
    async([this, url, sha, dir, path] {
        std::string fail;
        try {
            HttpOptions o;
            o.headers = {{"User-Agent", "Mixtape"}};
            o.timeoutMs = 60000;
            o.maxBytes = 160u << 20;
            o.progress = [this](std::size_t got, std::size_t total) {
                if (total) updateProg = static_cast<float>(got) / static_cast<float>(total);
            };
            const HttpResponse r = http_->request(url, o);
            if (!r.ok() || r.body.size() < (1u << 20)) {
                fail = "Не получилось скачать обновление";
            } else if (sha256Hex(r.body) != sha) {
                fail = "Файл обновления не прошёл проверку, поэтому я его не ставлю";
            } else {
                std::error_code e2;
                fs::remove_all(P(dir), e2);
                fs::create_directories(P(dir), e2);
                std::ofstream out(P(path), std::ios::binary);
                out.write(r.body.data(), static_cast<std::streamsize>(r.body.size()));
                out.close();
                if (!out) fail = "Не получилось скачать обновление";
            }
        } catch (const std::exception&) {
            fail = "Не получилось скачать обновление";
        }
        post([this, fail, path] {
            updating = false;
            if (!fail.empty()) { toast(fail, 6); return; }
            updateFile_ = path;
            const std::string msg = platform.installUpdate(path);
            if (!msg.empty()) toast(msg, 7);
        });
    });
}

// ---------- «Вернуть» после удаления ----------

namespace {
constexpr double kUndoSec = 10.0;
}

// Файл офлайн-копии: пока удаление можно отменить, не стираем, а откладываем в сторону.
void App::discard(const std::string& path) {
    std::error_code ec;
    if (!capturing_) { fs::remove(P(path), ec); return; }
    if (!fs::exists(P(path), ec)) return;
    const std::string aside = path + ".trash";
    fs::remove(P(aside), ec);
    fs::rename(P(path), P(aside), ec);
    if (!ec) undo_.files.push_back({path, aside});
}

void App::purgeUndo() {
    std::error_code ec;
    for (const auto& f : undo_.files) fs::remove(P(f.second), ec);
    undo_ = Removal();
}

void App::undoable(const std::function<void()>& op) {
    if (capturing_) { op(); return; }  // удаление внутри удаления: запоминается одним разом
    purgeUndo();                       // прошлое удаление отменить уже нельзя
    const std::map<std::string, Track> tracks = lib.tracks;
    const std::vector<Playlist> lists = lib.playlists;
    capturing_ = true;
    op();
    capturing_ = false;
    for (const auto& [id, t] : tracks) {
        const Track* now_ = lib.find(id);
        if (!now_) { undo_.tracks[id] = t; ++undo_.count; }
        else if (t.off && !now_->off) { undo_.tracks[id] = t; ++undo_.count; }  // удалена только офлайн-копия
    }
    for (std::size_t i = 0; i < lists.size(); ++i) {
        const Playlist* p = lib.playlist(lists[i].id);
        if (!p) { undo_.lists.push_back({lists[i], {}, i}); undo_.playlistGone = true; continue; }
        if (p->ids == lists[i].ids) continue;
        undo_.lists.push_back({lists[i], p->ids, i});
        if (undo_.tracks.empty() && lists[i].ids.size() > p->ids.size()) undo_.count += static_cast<int>(lists[i].ids.size() - p->ids.size());
    }
    if (!undo_.tracks.empty() || !undo_.lists.empty()) undo_.until = now() + kUndoSec;
}

std::string App::undoText() const {
    if (undo_.until <= now()) return std::string();
    if (undo_.playlistGone) return "Плейлист удалён";
    return "Удалено: " + std::to_string(std::max(1, undo_.count));
}

void App::undoRemove() {
    if (undo_.until <= 0) return;
    for (const auto& [id, t] : undo_.tracks) lib.tracks[id] = t;
    std::error_code ec;
    for (const auto& f : undo_.files) {
        if (fs::exists(P(f.first), ec)) fs::remove(P(f.second), ec);  // уже скачали заново
        else fs::rename(P(f.second), P(f.first), ec);
    }
    for (const auto& l : undo_.lists) {
        Playlist* p = lib.playlist(l.before.id);
        if (!p) {
            lib.playlists.insert(lib.playlists.begin() + static_cast<std::ptrdiff_t>(std::min(l.index, lib.playlists.size())), l.before);
            continue;
        }
        // то, что добавили уже после удаления, остаётся в конце
        std::vector<std::string> ids = l.before.ids;
        for (const auto& id : p->ids)
            if (std::find(l.after.begin(), l.after.end(), id) == l.after.end() && std::find(ids.begin(), ids.end(), id) == ids.end()) ids.push_back(id);
        p->ids = ids;
    }
    undo_ = Removal();
    touch();
    toast("Вернули");
}

void App::deletePlaylist(const std::string& id) {
    undoable([this, id] { lib.removePlaylist(id); });
    touch();
}

void App::deleteClip(const std::string& id) {
    undoable([this, id] { lib.remove(id); });
    touch();
}

// ---------- порядок песен в плейлисте ----------

void App::movePlaylistTrack(const std::string& playlistId, const std::string& trackId, const std::string& beforeId) {
    Playlist* p = lib.playlist(playlistId);
    if (!p || trackId == beforeId) return;
    auto from = std::find(p->ids.begin(), p->ids.end(), trackId);
    if (from == p->ids.end()) return;
    p->ids.erase(from);
    p->ids.insert(beforeId.empty() ? p->ids.end() : std::find(p->ids.begin(), p->ids.end(), beforeId), trackId);
    touch();
}

// ---------- плейлист для друга ----------

void App::sharePlaylist(const std::string& id) {
    const Playlist* p = lib.playlist(id);
    if (!p) return;
    Library out;
    Playlist copy = *p;
    copy.cover.clear();
    copy.ids.clear();
    int skipped = 0;
    for (const auto& tid : p->ids) {
        const Track* t = lib.find(tid);
        if (!t || t->source == "local" || (t->clip && t->parent.rfind("local:", 0) == 0)) { ++skipped; continue; }  // чужому устройству такой файл недоступен
        Track c = *t;
        c.off = false;
        c.offSize = 0;
        c.ownCover.clear();
        out.tracks[tid] = c;
        copy.ids.push_back(tid);
    }
    if (copy.ids.empty()) { toast("В плейлисте только свои файлы — их так не передать"); return; }
    out.playlists.push_back(copy);
    const std::string note = skipped ? " (без своих файлов: " + std::to_string(skipped) + ")" : std::string();
    std::string name;
    for (char c : p->name)
        if (static_cast<unsigned char>(c) >= 32 && std::string("\\/:*?\"<>|").find(c) == std::string::npos) name += c;
    name = trim(clipChars(name, 40));
    if (name.empty()) name = "playlist";
    name += ".mixtape.json";
    const std::string data = out.toJson().dump(2);
    std::string err;
    if (platform.publishFile) {  // телефон: файл в «Загрузки» и сразу окно «Поделиться»
        const std::string tmp = (P(dataDir) / P(name)).u8string();
        std::string where;
        if (writeFileAtomic(tmp, data, &err)) where = platform.publishFile(tmp, "share");
        toast(where.empty() ? std::string("Не удалось сохранить плейлист") : "Плейлист сохранён: " + where + note, 5.0);
        return;
    }
    if (!platform.pickSavePath) return;
    const std::string path = platform.pickSavePath(name);
    if (path.empty()) return;
    if (writeFileAtomic(path, data, &err)) toast("Плейлист сохранён — отправьте этот файл другу" + note, 5.0);
    else toast("Не удалось сохранить плейлист");
}

std::vector<const Track*> App::baseList() const {
    std::vector<const Track*> out;
    switch (view) {
        case ViewKind::Search:
            for (auto& t : results) out.push_back(&t);
            break;
        case ViewKind::Library: return lib.list([](const Track& t) { return !t.clip; });
        case ViewKind::Clips: return lib.list([](const Track& t) { return t.clip; });
        case ViewKind::Offline: return lib.list([](const Track& t) { return t.off && !t.clip; });
        case ViewKind::History: {
            std::vector<const Track*> out;
            for (const TrackStat* r : stats.recent(100)) {
                const Track* t = getTrack(r->track.id);
                out.push_back(t ? t : &r->track);
            }
            return out;
        }
        case ViewKind::ForYou:
            for (auto& t : recs) out.push_back(&t);
            break;
        case ViewKind::Artist:
            for (auto& t : artist.songs) out.push_back(&t);
            break;
        case ViewKind::Album:
            for (auto& t : album.tracks) out.push_back(&t);
            break;
        case ViewKind::Playlist:
            for (auto& p : lib.playlists)
                if (p.id == viewPlaylist)
                    for (auto& id : p.ids) if (const Track* t = lib.find(id)) out.push_back(t);
            break;
        default: break;
    }
    return out;
}

const Track* App::getTrack(const std::string& id) const {
    if (const Track* t = lib.find(id)) return t;
    auto it = cache_.find(id);
    return it == cache_.end() ? nullptr : &it->second;
}

void App::search(const std::string& textIn) {
    std::string q = trim(textIn);
    view = ViewKind::Search;
    searchQuery = q;
    results.clear();
    linkTracks.clear();
    sourceStatus.clear();
    int token = ++searchToken_;
    if (q.empty()) { searching = false; return; }

    bool isYtVideo = !ytVideoId(q).empty() && q.find("youtu") != std::string::npos && ytListId(q).empty();
    if (isYtVideo) {
        searching = true;
        std::string id = ytVideoId(q);
        async([this, id, token] {
            Track t = net_->ytFromLink(id);
            post([this, t, token] {
                if (token != searchToken_) return;
                searching = false;
                cache_[t.id] = t;
                results = {t};
            });
        });
        return;
    }
    if (isScLink(q)) {
        searching = true;
        async([this, q, token] {
            try {
                LinkResult r = net_->scFromLink(q);
                post([this, r, token] {
                    if (token != searchToken_) return;
                    searching = false;
                    for (auto& t : r.tracks) cache_[t.id] = t;
                    results = r.tracks;
                    if (r.isPlaylist) { linkTracks = r.tracks; linkName = r.name; }
                });
            } catch (const std::exception& e) {
                std::string m = e.what();
                post([this, m, token] {
                    if (token != searchToken_) return;
                    searching = false;
                    toast(m);
                });
            }
        });
        return;
    }
    if (parseSpotifyLink(q).ok() || !ytListId(q).empty()) {
        searching = false;
        importPrefill = q;
        openImportModal = true;
        return;
    }
    searching = true;
    auto snap = snapshot(true);
    async([this, q, token, snap] {
        SearchOutcome out;
        try { out = net_->searchAll(q, *snap); } catch (const std::exception& e) { out.status.push_back({"Поиск", "", 0, true, e.what()}); }
        post([this, out, token] {
            if (token != searchToken_) return;
            searching = false;
            sourceStatus = out.status;
            results = out.tracks;
            for (auto& t : results) if (!lib.has(t.id)) cache_[t.id] = t;
        });
    });
}

// ---------- воспроизведение ----------

bool App::offlineAvailable(const Track& t) const {
    if (t.source == "local") return true;
    const Track* b = lib.find(t.baseId());
    std::error_code ec;
    return b && b->off && fs::exists(P(offlinePath(*b, "")), ec);
}

bool App::playableNow(const std::string& id) const {
    const Track* t = getTrack(id);
    return t && (online || offlineAvailable(*t));
}

void App::playFrom(const std::vector<std::string>& ids, const std::string& id) {
    queue.set(ids, id);
    if (queue.shuffle) {
        queueOrder_ = queue.ids;
        shuffleUpcoming(queue, [](int n) { return randInt(n); }, true);
    }
    if (const Track* t = getTrack(id)) play(*t);
}

void App::refreshSegment() {
    segment = cur ? lib.segmentFor(*cur) : Segment{};
    player.setSegment(segment);
}

void App::play(const Track& t) {
    if (!online && !offlineAvailable(t)) {
        toast("Нет интернета: «" + t.title + "» не скачана для офлайн");
        int i = nextPlayable(queue, 1, [this](const std::string& id) { return playableNow(id); });
        if (i >= 0) {
            queue.index = i;
            if (const Track* n = getTrack(queue.ids[static_cast<std::size_t>(i)])) { if (n->id != t.id) play(*n); }
        }
        return;
    }
    if (!lib.has(t.id)) cache_[t.id] = t;
    cur = t;
    sessionSec_ = 0;
    previewing_ = false;
    loading = true;
    loadProgress = 0;
    playError.clear();
    const double fade = fadeNext_;
    fadeNext_ = 0;
    ly.data = Lyrics();
    ly.message.clear();
    peaks.clear();
    peaksFor_.clear();
    if (fade <= 0) player.pause();  // при плавном переходе прежняя доигрывает
    segment = lib.segmentFor(t);
    int token = ++loadToken_;
    cancelLoad_->store(true);
    cancelLoad_ = std::make_shared<std::atomic<bool>>(false);
    startPlayback(t, token, fade);
    if (ly.open) loadLyrics(false);
}

void App::startPlayback(const Track& t, int token, double fadeSec) {
    // всё, что читает библиотеку, решаем здесь, в потоке интерфейса
    enum Kind { Offline, Local, Ready, Net } kind = Net;
    std::string path;
    std::optional<AudioBlob> ready;
    if (t.source == "local") { kind = Local; path = audioFilePath(t.ref); }
    else if (offlineAvailable(t)) { kind = Offline; path = offlinePath(*lib.find(t.baseId()), ""); }
    else if (prefetched_ && prefetched_->id == t.baseId()) { kind = Ready; ready = std::move(prefetched_->blob); prefetched_.reset(); }
    Segment seg = segment;
    auto cancel = cancelLoad_;
    auto snap = snapshot(false);
    std::string base = t.baseId();

    async([this, t, token, kind, path, ready, seg, cancel, snap, base, fadeSec]() mutable {
        std::string err;
        try {
            AudioBlob b;
            if (kind == Offline || kind == Local) {
                if (!readFile(path, b.bytes)) throw std::runtime_error("Файл не найден: добавьте его заново");
                b.ext = path.substr(path.rfind('.') + 1);
            } else if (kind == Ready) {
                b = std::move(*ready);
            } else {
                try {
                    b = net_->fetchAudio(t, [this, token](double p) { if (token == loadToken_) loadProgress = p; }, cancel.get());
                } catch (const std::exception&) {
                    if (cancel->load()) return;
                    if (t.source != "youtube") throw;
                    // YouTube не отдал звук: ищем ту же песню в других источниках
                    auto alt = net_->findAlternative(t, *snap);
                    const std::string why = net_->lastYtError();  // настоящая причина отказа yt-dlp (если он был)
                    if (!alt) {
                        if (why.empty()) throw;
                        throw std::runtime_error("YouTube не отдал звук: " + why.substr(0, 200));
                    }
                    Track a = *alt;
                    post([this, a, token, t, why] {
                        if (token != loadToken_) return;
                        toast("YouTube не отдал звук, играю версию из «" + std::string(sourceLabel(a.source)) + "»" +
                                  (why.empty() ? std::string() : "\n" + why.substr(0, 200)),
                              why.empty() ? 3.8 : 9.0);
                        cache_[a.id] = a;
                        if (queue.index >= 0 && queue.index < static_cast<int>(queue.ids.size()) && queue.ids[static_cast<std::size_t>(queue.index)] == t.id)
                            queue.ids[static_cast<std::size_t>(queue.index)] = a.id;
                        Track merged = a;
                        merged.ptitle = t.lyricTitle();
                        merged.partist = t.lyricArtist();
                        play(merged);
                    });
                    return;
                }
            }
            b.ext = sniffExt(b.bytes, b.ext);
            std::string lerr;
            bool ok;
            {
                std::lock_guard<std::mutex> lk(loadMu_);
                if (token != loadToken_) return;  // пока качали, выбрали другую песню
                ok = player.load(std::move(b.bytes), b.ext, seg, seg.startPos(), &lerr, fadeSec);
            }
            if (!ok) err = lerr;
        } catch (const std::exception& e) {
            err = e.what();
        }
        if (cancel->load() && err.empty()) return;
        post([this, t, token, err] { finishLoad(t, token, err); });
    });
}

void App::finishLoad(const Track& t, int token, const std::string& err) {
    if (token != loadToken_) return;
    loading = false;
    if (!err.empty()) {
        playError = err;
        toast(err);
        if (++fails_ < 4 && queue.ids.size() > 1) post([this, token] { if (token == loadToken_) next(true); }, 0.9);
        return;
    }
    fails_ = 0;
    loadedBase_ = t.baseId();
    double d = player.duration();
    if (Track* lt = lib.find(t.id)) { if (lt->dur < 1 && d > 1) { lt->dur = d; touch(); } }
    if (cur && cur->dur < 1) cur->dur = d;
    player.setRate(rate);
    player.setVolume(volume);
    player.play();
}

void App::togglePause() {
    if (!cur || loading) return;
    if (player.playing()) player.pause();
    else {
        if (player.ended()) player.seek(segment.startPos());
        player.play();
    }
}

void App::onEnded() {
    if (previewing_) { endPreview(); player.pause(); player.seek(segment.startPos()); return; }
    if (sleepAtEnd) { sleepAtEnd = false; player.pause(); toast("Таймер сна: музыка остановлена"); return; }
    if (queue.loop == Loop::One) { player.seek(segment.startPos()); player.play(); return; }
    next(true);
}

void App::next(bool automatic) {
    auto playable = [this](const std::string& id) { return playableNow(id); };
    const bool sh = queue.shuffle;
    queue.shuffle = false;  // порядок уже перемешан в самой очереди — его видно в «Что дальше»
    StepResult r = step(queue, 1, automatic, playable, [](int n) { return randInt(n); });
    queue.shuffle = sh;
    switch (r.kind) {
        case StepResult::Play:
            if (const Track* t = getTrack(queue.ids[static_cast<std::size_t>(r.index)])) play(*t);
            break;
        case StepResult::Stop: player.pause(); break;
        case StepResult::NeedRandom: randomSong(); break;
        case StepResult::NoPlayable: toast("Нет интернета, а скачанных песен в очереди нет"); player.pause(); break;
        default: break;
    }
}

void App::prev() {
    if (!cur) return;
    if (position() > 3) { seek(0); return; }
    auto playable = [this](const std::string& id) { return playableNow(id); };
    StepResult r = step(queue, -1, false, playable, [](int n) { return randInt(n); });
    if (r.kind == StepResult::Play)
        if (const Track* t = getTrack(queue.ids[static_cast<std::size_t>(r.index)])) play(*t);
}

double App::position() const {
    double p = player.position() - segment.visibleBase();
    return p < 0 ? 0 : p;
}
double App::visibleLength() const { return segment.visibleLength(player.duration()); }

void App::seek(double sec) {
    if (!cur || loading) return;
    double len = visibleLength();
    sec = std::max(0.0, std::min(sec, len > 0.1 ? len - 0.05 : sec));
    player.seek(segment.visibleBase() + sec);
}

void App::setVolume(float v) {
    volume = std::max(0.0f, std::min(1.0f, v));
    player.setVolume(volume);
    touch();
}
void App::setRate(double r) {
    rate = std::max(0.5, std::min(2.0, r));
    player.setRate(rate);
}
void App::toggleShuffle() {
    queue.shuffle = !queue.shuffle;
    if (queue.shuffle) {
        queueOrder_ = queue.ids;
        shuffleUpcoming(queue, [](int n) { return randInt(n); }, false);
    } else {
        restoreOrder(queue, queueOrder_);
    }
}

void App::playNext(const Track& t) {
    if (!cur) { playFrom({t.id}, t.id); if (!lib.has(t.id)) cache_[t.id] = t; play(t); return; }
    if (!lib.has(t.id)) cache_[t.id] = t;
    insertNext(queue, t.id);
    toast("Будет следующей");
}

void App::addToQueue(const Track& t) {
    if (!cur) { if (!lib.has(t.id)) cache_[t.id] = t; queue.set({t.id}, t.id); play(t); return; }
    if (!lib.has(t.id)) cache_[t.id] = t;
    appendQueue(queue, t.id);
    toast("Добавлено в очередь");
}

void App::queueRemove(int i) { removeAt(queue, i); }
void App::queueMove(int i, int delta) { moveUpcoming(queue, i, delta); }
void App::queuePlay(int i) {
    if (i < 0 || i >= static_cast<int>(queue.ids.size())) return;
    if (i == queue.index) { togglePause(); return; }
    queue.index = i;
    if (const Track* t = getTrack(queue.ids[static_cast<std::size_t>(i)])) play(*t);
}

void App::applySound() {
    const int preset = static_cast<int>(lib.getNum("eqPreset", 0));
    EqGains g = eqPreset(preset);
    if (preset == 4)
        for (int i = 0; i < kEqBands; ++i) g[static_cast<std::size_t>(i)] = static_cast<float>(lib.getNum(("eq" + std::to_string(i)).c_str(), 0));
    const bool norm = lib.getBool("normalize", true);
    std::string key = norm ? "1" : "0";
    for (float v : g) key += ":" + std::to_string(v);
    if (key == soundKey_) return;
    soundKey_ = key;
    player.setEqualizer(g);
    player.setNormalize(norm);
}

void App::maybeCrossfade() {
    const double xf = lib.getBool("xfadeOn", false) ? lib.getNum("xfade", 4) : 0.0;
    if (xf <= 0 || !cur || loading || previewing_ || sleepAtEnd || queue.loop == Loop::One || !player.playing() || player.ended()) return;
    const double d = player.duration();
    const double end = segment.hasLimit && !segment.preview ? std::min(segment.limE, d) : d;
    const double left = (end - player.position()) / std::max(0.5, rate);
    if (d < xf * 3 || left > xf || left < 0.3) return;
    const int n = static_cast<int>(queue.ids.size());
    int i = queue.index + 1;
    if (i >= n && queue.loop == Loop::All) i = 0;
    if (n < 2 || i < 0 || i >= n) return;
    const Track* nx = getTrack(queue.ids[static_cast<std::size_t>(i)]);
    // накладываем только если следующая уже под рукой, иначе переход обычный
    if (!nx || !(offlineAvailable(*nx) || (prefetched_ && prefetched_->id == nx->baseId()))) return;
    fadeNext_ = left;
    next(true);
    fadeNext_ = 0;
}

void App::saveRecapImage(const std::string& png) {
    const std::string f = (P(dataDir) / ("Mixtape-" + localDay().substr(0, 7) + ".png")).u8string();
    std::string err, where;
    if (writeFileAtomic(f, png, &err) && platform.saveImage) where = platform.saveImage(f);
    toast(where.empty() ? std::string("Не получилось сохранить картинку") : "Картинка сохранена: " + where, 6.0);
}
void App::cycleLoop() { queue.loop = mx::cycleLoop(queue.loop); }

void App::media(Media m) {
    switch (m) {
        case Media::PlayPause: togglePause(); break;
        case Media::Next: next(false); break;
        case Media::Prev: prev(); break;
        case Media::Stop: player.pause(); break;
    }
}

// Следующая песня качается заранее, чтобы переход был без паузы.
void App::maybePrefetch() {
    if (!cur || loading || !online || !player.playing() || !prefetching_.empty() || queue.loop == Loop::One) return;
    double d = player.duration(), p = player.position();
    if (d < 40 || d - p > 40 || queue.randomChain) return;
    int i = queue.index + 1;
    if (i >= static_cast<int>(queue.ids.size()) && queue.loop == Loop::All) i = 0;
    if (i < 0 || i >= static_cast<int>(queue.ids.size())) return;
    const Track* n = getTrack(queue.ids[static_cast<std::size_t>(i)]);
    if (!n || n->source == "local" || offlineAvailable(*n)) return;
    if (n->source == "youtube" && !lib.getBool("xfadeOn", false)) return;  // YouTube заранее берём только ради плавного перехода
    if (prefetched_ && prefetched_->id == n->baseId()) return;
    Track nt = *n;
    prefetching_ = nt.baseId();
    int token = loadToken_;
    async([this, nt, token] {
        try {
            AudioBlob b = net_->fetchAudio(nt);
            post([this, nt, token, b] {
                prefetching_.clear();
                if (token == loadToken_) prefetched_ = Prefetch{nt.baseId(), b};
            });
        } catch (const std::exception&) {
            post([this] { prefetching_ = "-"; });  // не получилось: больше не пробуем для этой песни
        }
    });
}

// «Случайная песня»: если есть своя музыка — из подборки похожего, иначе из случайного жанра.
void App::randomSong() {
    if (!online) { toast("Для случайной песни нужен интернет"); return; }
    if (tasteRandom()) return;
    randomGenre();
}

bool App::tasteRandom() {
    if (!lib.getBool("tasteRandom", true)) return false;
    if (lib.list([](const Track& t) { return !t.clip; }).size() < 3 && stats.trackCount() < 3) return false;
    std::vector<const Track*> fresh;
    for (auto& t : recs) if (!seenRandom_.count(t.id) && !lib.has(t.id)) fresh.push_back(&t);
    if (fresh.empty()) {  // подборки ещё нет или вся прослушана — подбираем заново и потом играем
        if (recsLoading) { pendingTaste_ = true; return true; }
        pendingTaste_ = true;
        loadRecs(true);
        return recsLoading;  // не удалось даже начать (нет семян) — пусть играет случайный жанр
    }
    Track t = *fresh[static_cast<std::size_t>(randInt(static_cast<int>(fresh.size())))];
    seenRandom_.insert(t.id);
    cache_[t.id] = t;
    queue.ids = {t.id};
    queue.index = 0;
    queue.randomChain = true;
    toast("Похоже на вашу музыку: " + t.title + (t.artist.empty() ? "" : " — " + t.artist));
    play(t);
    return true;
}

// Подбор похожего: берём песни, которые слушаете чаще всего, и случайные из «Моей музыки».
// Для песен SoundCloud — «похожие треки», которые показывает сам SoundCloud; для остальных — поиск по исполнителю.
void App::loadRecs(bool force) {
    if (recsLoading || (!force && !recs.empty()) || !online) return;
    std::vector<Track> seeds;
    std::set<std::string> used;
    std::set<std::string> seedArtists;
    bool strict = true;  // сначала берём исполнителей, по которым не подбирали в прошлый раз, и каждого не больше одного раза
    auto take = [&](const Track& t) {
        if (seeds.size() >= 6 || used.count(t.id) || t.source == "local") return;
        const std::string ak = lower(trim(t.artist));
        if (strict && !ak.empty() && (lastSeedArtists_.count(ak) || seedArtists.count(ak))) return;
        used.insert(t.id);
        seedArtists.insert(ak);
        seeds.push_back(t);
    };
    std::vector<Track> top;
    for (const TrackStat* s : stats.topTracks(10)) top.push_back(s->track);
    std::vector<Track> mine;
    for (const Track* t : lib.list([](const Track& x) { return !x.clip; })) mine.push_back(*t);
    std::mt19937 rng(std::random_device{}());
    std::shuffle(top.begin(), top.end(), rng);
    std::shuffle(mine.begin(), mine.end(), rng);
    for (std::size_t i = 0; i < top.size() && seeds.size() < 3; ++i) take(top[i]);
    for (auto& t : mine) take(t);
    if (seeds.size() < 4) {  // исполнителей мало — берём и тех, по кому уже подбирали
        strict = false;
        for (std::size_t i = 0; i < top.size() && seeds.size() < 3; ++i) take(top[i]);
        for (auto& t : mine) take(t);
    }
    lastSeedArtists_.clear();
    for (auto& t : seeds) lastSeedArtists_.insert(lower(trim(t.artist)));
    if (seeds.empty()) {
        if (pendingTaste_) { pendingTaste_ = false; }
        return;
    }
    std::set<std::string> known = seenRandom_;
    for (auto& kv : lib.tracks) known.insert(kv.first);
    const std::set<std::string> shown = shownRecs_;
    bool sc = lib.srcOn("soundcloud"), au = lib.srcOn("audius");
    recsLoading = true;
    async([this, seeds, known, shown, sc, au] {
        std::vector<Track> got;
        std::vector<std::string> basis;
        for (const Track& s : seeds) {
            std::vector<Track> part;
            if (s.source == "soundcloud" && sc) {
                try { part = net_->scRelated(s.ref, 30); } catch (const std::exception&) {}
            }
            if (part.size() < 5 && !trim(s.artist).empty()) {
                if (sc) { try { for (auto& x : net_->scSearch(s.artist, 20)) part.push_back(x); } catch (const std::exception&) {} }
                if (au) { try { for (auto& x : net_->audiusSearch(s.artist, 20)) part.push_back(x); } catch (const std::exception&) {} }
            }
            if (!part.empty() && !trim(s.artist).empty()) basis.push_back(trim(s.artist));
            got.insert(got.end(), part.begin(), part.end());
        }
        // уже знакомое, совсем короткое и повторы (та же песня с другого аккаунта) — убираем
        std::set<std::string> ids, names;
        std::vector<Track> fresh, again;  // ещё не показанные и показанные раньше
        for (auto& t : got) {
            if (known.count(t.id) || ids.count(t.id) || (t.dur > 0 && t.dur < 45)) continue;
            std::string nk = lower(trim(t.artist)) + "|" + lower(trim(t.title));
            if (names.count(nk)) continue;
            ids.insert(t.id);
            names.insert(nk);
            (shown.count(t.id) ? again : fresh).push_back(t);
        }
        std::mt19937 r2(std::random_device{}());
        std::shuffle(fresh.begin(), fresh.end(), r2);
        std::shuffle(again.begin(), again.end(), r2);
        // от одного исполнителя не больше пяти песен: подборка не должна состоять из одного артиста
        std::vector<Track> out;
        std::set<std::string> in;
        std::map<std::string, int> perArtist;
        auto fill = [&](const std::vector<Track>& src, int cap) {
            for (auto& t : src) {
                if (out.size() >= 60) break;
                if (in.count(t.id)) continue;
                const std::string ak = lower(trim(t.artist));
                int& n = perArtist[ak];
                if (!ak.empty() && n >= cap) continue;
                ++n;
                in.insert(t.id);
                out.push_back(t);
            }
        };
        fill(fresh, 5);
        if (out.size() < 20) fill(fresh, 100);   // новых мало — снимаем ограничение по исполнителю
        if (out.size() < 12) fill(again, 100);   // совсем мало — лучше повтор, чем пустая страница
        std::shuffle(out.begin(), out.end(), r2);
        post([this, out, basis] {
            recsLoading = false;
            bool wanted = pendingTaste_;
            pendingTaste_ = false;
            if (out.empty()) {
                if (wanted) randomGenre();
                else toast("Не получилось подобрать похожие песни. Попробуйте позже");
                return;
            }
            recs = out;
            for (auto& t : recs) { cache_[t.id] = t; shownRecs_.insert(t.id); }
            std::vector<std::string> uniq;
            for (auto& b : basis) {
                bool dup = false;
                for (auto& u : uniq) dup = dup || lower(u) == lower(b);
                if (!dup && uniq.size() < 3) uniq.push_back(b);
            }
            recsBasis = uniq.empty() ? std::string() : "Похоже на: " + join(uniq, ", ");
            if (wanted) randomSong();
        });
    });
}

void App::randomGenre() {
    static std::atomic<bool> busy{false};
    if (busy.exchange(true)) return;
    std::set<std::string> known;
    for (auto& kv : lib.tracks) known.insert(kv.first);
    std::set<std::string> seen = seenRandom_;
    bool sc = lib.srcOn("soundcloud");
    async([this, known, seen, sc] {
        auto fresh = [&](std::vector<Track> l) {
            std::vector<Track> out;
            for (auto& t : l) if (!known.count(t.id) && !seen.count(t.id) && (t.dur == 0 || t.dur > 45)) out.push_back(t);
            return out;
        };
        const int n = static_cast<int>(sizeof(kGenres) / sizeof(kGenres[0]));
        std::vector<Track> pick;
        for (int k = 0; k < 3 && pick.empty(); ++k) {
            try { pick = fresh(net_->audiusSearch(kGenres[randInt(n)], 50)); } catch (const std::exception&) {}
        }
        if (pick.empty()) { try { pick = fresh(net_->audiusTrending()); } catch (const std::exception&) {} }
        if (pick.empty() && sc) { try { pick = fresh(net_->scSearch(kGenres[randInt(n)], 15)); } catch (const std::exception&) {} }
        post([this, pick] {
            busy = false;
            if (pick.empty()) { toast("Не получилось найти новую песню. Попробуйте ещё раз"); return; }
            Track t = pick[static_cast<std::size_t>(randInt(static_cast<int>(pick.size())))];
            seenRandom_.insert(t.id);
            cache_[t.id] = t;
            queue.ids = {t.id};
            queue.index = 0;
            queue.randomChain = true;
            toast("Случайная песня: " + t.title + (t.artist.empty() ? "" : " — " + t.artist));
            play(t);
        });
    });
}

// ---------- библиотека ----------

void App::toggleFavorite(const Track& t) {
    if (lib.has(t.id)) {
        if (!t.clip) {
            std::string id = t.id;
            undoable([this, id] {
                std::vector<Track> copies;  // копии берём до удаления: потом искать уже нечего
                for (const auto& [k, x] : lib.tracks) if (k == id || x.parent == id) copies.push_back(x);
                lib.remove(id);
                for (const Track& x : copies) if (x.off && !x.clip) discard(offlinePath(x, ""));
            });
        }
    } else {
        Track& a = lib.add(t);
        if (lib.getBool("autoOff", false) && a.canOffline()) saveOffline(a, true);
    }
    touch();
}

void App::removeMany(const std::vector<Track>& tracks) {
    undoable([&] {
    for (const Track& t : tracks) {
        if (view == ViewKind::Playlist) removeFromPlaylist(viewPlaylist, t.id);
        else if (view == ViewKind::Offline) dropOffline(t);
        else if (t.clip) lib.remove(t.id);
        else if (lib.has(t.id)) toggleFavorite(t);
    }
    });
    touch();
}

int App::countDuplicates() const { return static_cast<int>(findDuplicates(baseList()).size()); }

void App::removeDuplicates() {
    const auto pairs = findDuplicates(baseList());
    undoable([&] {
    for (const auto& [extra, keep] : pairs) {
        if (view == ViewKind::Playlist) { removeFromPlaylist(viewPlaylist, extra); continue; }
        // из «Моей музыки»: в плейлистах на место лишней копии встаёт оставшаяся
        for (auto& p : lib.playlists) {
            auto it = std::find(p.ids.begin(), p.ids.end(), extra);
            if (it == p.ids.end()) continue;
            if (std::find(p.ids.begin(), p.ids.end(), keep) == p.ids.end()) *it = keep;
        }
        if (const Track* t = lib.find(extra)) { const Track copy = *t; toggleFavorite(copy); }
    }
    });
    touch();
    toast("Убрано повторов: " + std::to_string(pairs.size()));
}

void App::renamePlaylist(const std::string& id, const std::string& name) {
    if (Playlist* p = lib.playlist(id)) { p->name = name; touch(); }
}

void App::setPlaylistCover(const std::string& id, const std::string& imagePath) {
    Playlist* p = lib.playlist(id);
    std::string bytes, err;
    if (!p || !readFile(imagePath, bytes) || bytes.empty() || bytes.size() > (20u << 20)) { toast("Не получилось прочитать картинку"); return; }
    std::error_code ec;
    fs::create_directories(P(dataDir) / "covers", ec);
    // новое имя при каждой смене, чтобы не осталась старая картинка из памяти
    const std::string out = (P(dataDir) / "covers" / (newId() + ".img")).u8string();
    if (!writeFileAtomic(out, bytes, &err)) { toast("Не получилось прочитать картинку"); return; }
    if (p->cover.compare(0, 5, "file:") == 0) fs::remove(P(p->cover.substr(5)), ec);
    p->cover = "file:" + out;
    touch();
}

std::string App::newPlaylist(const std::string& name) {
    std::string n = trim(name);
    if (n.empty()) n = "Новый плейлист";
    Playlist& p = lib.createPlaylist(n);
    touch();
    return p.id;
}

void App::addToPlaylist(const std::string& playlistId, const Track& t) {
    Playlist* p = lib.playlist(playlistId);
    if (!p) return;
    Track& a = lib.add(t);
    if (std::find(p->ids.begin(), p->ids.end(), a.id) == p->ids.end()) p->ids.push_back(a.id);
    touch();
    toast("Добавлено в «" + p->name + "»");
}

void App::removeFromPlaylist(const std::string& playlistId, const std::string& trackId) {
    Playlist* p = lib.playlist(playlistId);
    if (!p) return;
    undoable([p, trackId] { p->ids.erase(std::remove(p->ids.begin(), p->ids.end(), trackId), p->ids.end()); });
    touch();
}

void App::addFiles() {
    if (platform.pickAsync) { platform.pickAsync("audio", [this](std::vector<std::string> p) { addPaths(p); }); return; }
    if (!platform.pickAudioFiles) return;
    addPaths(platform.pickAudioFiles());
}

void App::addPaths(const std::vector<std::string>& paths) {
    if (paths.empty()) return;
    std::string dir = (P(dataDir) / "files").u8string();
    async([this, paths, dir] {
        std::vector<Track> added;
        for (auto& src : paths) {
            try {
                fs::path sp = P(src);
                std::string name = newId() + sp.extension().u8string();
                std::error_code ec;
                fs::copy_file(sp, P(dir) / P(name), fs::copy_options::overwrite_existing, ec);
                if (ec) continue;
                Track t = Track::make("local", name);
                t.title = sp.stem().u8string();
                t.artist = "Файл на устройстве";
                added.push_back(t);
            } catch (const std::exception&) {}
        }
        post([this, added] {
            for (auto& t : added) lib.add(t);
            touch();
            toast(added.empty() ? "Не удалось добавить файлы" : "Добавлено файлов: " + std::to_string(added.size()));
        });
    });
}

// ---------- офлайн ----------

void App::saveOffline(const Track& t, bool quiet) {
    if (!t.canOffline() || downloading.count(t.id)) return;
    Track& lt = lib.add(t);
    if (lt.off) return;
    Track copy = lt;
    std::string path = offlinePath(copy, "");
    downloading[copy.id] = 0;
    async([this, copy, path, quiet] {
        std::string err;
        long long size = 0;
        try {
            AudioBlob b = net_->fetchAudio(copy, [this, id = copy.id](double p) {
                post([this, id, p] { if (downloading.count(id)) downloading[id] = p; });
            });
            if (b.bytes.size() < 20000) throw std::runtime_error("Получен пустой файл");
            if (!writeFileAtomic(path, b.bytes, &err)) throw std::runtime_error(err);
            size = static_cast<long long>(b.bytes.size());
        } catch (const std::exception& e) {
            err = e.what();
        }
        post([this, copy, err, size, quiet] {
            downloading.erase(copy.id);
            if (!err.empty()) { if (!quiet) toast("Не удалось скачать «" + copy.title + "»: " + err); return; }
            if (Track* lt = lib.find(copy.id)) { lt->off = true; lt->offSize = size; touch(); }
            if (!quiet) toast("Скачано: «" + copy.title + "». Играет без интернета");
        });
    });
}

void App::dropOffline(const Track& t) {
    Track* lt = lib.find(t.baseId());
    if (!lt) return;
    const std::string id = lt->id;
    undoable([this, id] {
        Track* x = lib.find(id);
        if (!x) return;
        discard(offlinePath(*x, ""));
        x->off = false;
        x->offSize = 0;
    });
    touch();
}

void App::dropAllOffline() {
    std::vector<Track> offs;
    for (const Track* t : lib.list([](const Track& x) { return x.off; })) offs.push_back(*t);
    undoable([&] { for (const Track& t : offs) dropOffline(t); });
    toast(offs.empty() ? "Скачанных песен нет" : "Офлайн-копии удалены: " + std::to_string(offs.size()));
}

long long App::offlineBytes() const {
    long long sum = 0;
    for (const Track* t : lib.list([](const Track& x) { return x.off; })) sum += t->offSize;
    return sum;
}

namespace {
// Имя файла из «Исполнитель - Название» без символов, запрещённых в Windows.
std::string safeFileName(const Track& t) {
    std::string n = t.artist.empty() ? t.title : t.artist + " - " + t.title;
    std::string out;
    for (char c : n) out += (std::string("<>:\"/\\|?*").find(c) != std::string::npos || static_cast<unsigned char>(c) < 32) ? '_' : c;
    while (!out.empty() && (out.back() == ' ' || out.back() == '.')) out.pop_back();
    if (out.size() > 150) out.resize(150);
    return out.empty() ? "song" : out;
}
}  // namespace

void App::exportTrack(const Track& tIn) {
    if ((!platform.pickSaveAudio && !platform.publishFile) || tIn.clip || exporting.count(tIn.id)) return;
    Track t = tIn;
    // откуда брать звук: свой файл, офлайн-копия или сеть
    std::string srcPath;
    if (t.source == "local") srcPath = audioFilePath(t.ref);
    else if (offlineAvailable(t)) srcPath = offlinePath(*lib.find(t.baseId()), "");
    // расширение угадываем заранее (для окна сохранения), а после загрузки уточняем по содержимому файла
    std::string guess = "mp3";
    if (t.source == "local") { auto d = t.ref.rfind('.'); if (d != std::string::npos) guess = t.ref.substr(d + 1); }
    else if (t.source == "youtube") guess = "m4a";
    std::string path;
    if (platform.publishFile) {  // телефон: пишем во временную папку, затем система кладёт файл в «Музыка/Mixtape»
        std::error_code ec;
        fs::create_directories(P(dataDir) / "export", ec);
        path = (P(dataDir) / "export" / P(safeFileName(t) + "." + guess)).u8string();
    } else {
        path = platform.pickSaveAudio(safeFileName(t) + "." + guess);
    }
    if (path.empty()) return;
    exporting.insert(t.id);
    toast("Сохраняю «" + t.title + "»…");
    async([this, t, srcPath, path] {
        std::string err, finalPath = path;
        try {
            std::string bytes;
            if (!srcPath.empty()) {
                if (!readFile(srcPath, bytes)) throw std::runtime_error("файл песни не найден");
            } else {
                bytes = net_->fetchAudio(t).bytes;
            }
            if (bytes.size() < 20000) throw std::runtime_error("получен пустой файл");
            std::string ext = sniffExt(bytes, "");
            auto dot = finalPath.rfind('.');
            auto slash = finalPath.find_last_of("\\/");
            if (dot != std::string::npos && (slash == std::string::npos || dot > slash)) finalPath = finalPath.substr(0, dot);
            finalPath += "." + ext;
            if (!writeFileAtomic(finalPath, bytes, &err)) throw std::runtime_error(err);
            if (platform.publishFile) {
                std::string where = platform.publishFile(finalPath, "audio");
                if (where.empty()) throw std::runtime_error("не удалось положить файл в «Музыку»");
                finalPath = where;
            }
        } catch (const std::exception& e) {
            err = e.what();
        }
        post([this, t, err, finalPath] {
            exporting.erase(t.id);
            if (!err.empty()) toast("Не удалось сохранить «" + t.title + "»: " + err);
            else toast("Сохранено: " + finalPath);
        });
    });
}

// ---------- песни в выбранную папку или на диск ----------

void App::saveToFolder(const std::vector<const Track*>& list) {
    if (!platform.pickFolder || folderSave.running) return;
    std::vector<std::pair<Track, std::string>> jobs;  // песня и файл, в котором уже есть её звук
    for (const Track* t : list) {
        if (t->clip) continue;
        std::string src;
        if (t->source == "local") src = audioFilePath(t->ref);
        else if (offlineAvailable(*t)) src = offlinePath(*lib.find(t->baseId()), "");
        jobs.emplace_back(*t, src);
    }
    if (jobs.empty()) { toast("Нет песен, которые можно сохранить"); return; }
    platform.pickFolder([this, jobs](std::string dir) {
        post([this, jobs, dir] { if (!dir.empty()) copyToFolder(jobs, dir); });
    });
}

void App::cancelFolderSave() {
    if (folderCancel_) folderCancel_->store(true);
}

void App::copyToFolder(std::vector<std::pair<Track, std::string>> jobs, const std::string& dir) {
    if (folderSave.running) return;
    folderSave = FolderSave{true, static_cast<int>(jobs.size()), 0, 0, 0, 0};
    auto cancel = folderCancel_ = std::make_shared<std::atomic<bool>>(false);
    toast("Сохраняю в папку: " + std::to_string(jobs.size()));
    async([this, jobs, dir, cancel] {
        // на телефоне папка — это не путь: список файлов и запись идут через систему
        std::set<std::string> have;
        if (platform.listFolder)
            for (auto& n : platform.listFolder(dir)) have.insert(n);
        const fs::path tmp = P(dataDir) / "export";
        std::error_code ec;
        if (platform.listFolder) fs::create_directories(tmp, ec);
        int writeFails = 0;
        for (const auto& [t, src] : jobs) {
            if (cancel->load() || stop_ || writeFails >= 3) break;
            const std::string base = safeFileName(t);
            bool there = false;
            for (const char* x : {"mp3", "m4a", "flac", "ogg", "wav", "aac", "opus", "webm", "wma"}) {
                const std::string n = base + "." + x;
                if (platform.listFolder ? have.count(n) != 0 : fs::exists(P(dir) / P(n), ec)) { there = true; break; }
            }
            bool ok = false;
            if (!there) {
                try {
                    std::string bytes, err;
                    if (!src.empty()) {
                        if (!readFile(src, bytes)) throw std::runtime_error("файл песни не найден");
                    } else {
                        bytes = net_->fetchAudio(t, {}, cancel.get()).bytes;
                    }
                    if (bytes.size() < 20000) throw std::runtime_error("получен пустой файл");
                    const std::string name = base + "." + sniffExt(bytes, "");
                    if (platform.listFolder) {
                        const std::string f = (tmp / P(name)).u8string();
                        ok = writeFileAtomic(f, bytes, &err) && platform.publishFile && !platform.publishFile(f, "dir:" + dir).empty();
                        if (ok) have.insert(name);
                    } else {
                        ok = writeFileAtomic((P(dir) / P(name)).u8string(), bytes, &err);
                    }
                    writeFails = ok ? 0 : writeFails + 1;  // диск полон или вынут — не мучаем все остальные песни
                } catch (const std::exception&) {
                }
            }
            post([this, ok, there] {
                ++folderSave.done;
                if (there) ++folderSave.skipped;
                else if (ok) ++folderSave.saved;
                else ++folderSave.failed;
            });
        }
        const bool broken = writeFails >= 3;
        post([this, broken, cancel] {
            folderSave.running = false;
            if (broken) { toast("Не получается записать в эту папку. Проверьте диск и свободное место", 7.0); return; }
            std::string msg = (cancel->load() ? "Остановлено. " : "Готово. ");
            msg += "Сохранено в папку: " + std::to_string(folderSave.saved);
            if (folderSave.skipped) msg += ", уже были там: " + std::to_string(folderSave.skipped);
            if (folderSave.failed) msg += ", не получилось: " + std::to_string(folderSave.failed);
            toast(msg, 7.0);
        });
    });
}

void App::offlineAll(const std::vector<const Track*>& list) {
    int n = 0;
    for (const Track* t : list)
        if (t->canOffline() && !(lib.find(t->id) && lib.find(t->id)->off)) { saveOffline(*t, true); ++n; }
    toast(n ? "Скачиваю песен: " + std::to_string(n) : "Всё уже скачано");
}

// ---------- фрагменты ----------

void App::loadPeaks() {
    if (!cur || loading || peaksLoading || peaksFor_ == cur->baseId()) return;
    std::string bytes, ext;
    if (!player.copyBytes(bytes, ext)) return;
    peaksLoading = true;
    peaksFor_ = cur->baseId();
    std::string forId = peaksFor_;
    async([this, bytes = std::move(bytes), ext, forId] {
        auto p = Player::peaks(bytes, ext, 600);
        post([this, p, forId] {
            peaksLoading = false;
            if (cur && cur->baseId() == forId) peaks = p;
        });
    });
}

void App::previewSegment(bool keepMode, double s, double e) {
    if (!cur) return;
    Segment p = lib.segmentFor(*cur);
    p.hasLimit = false;
    double from = s;
    if (keepMode) {
        p.hasLimit = true;
        p.preview = true;
        p.limS = s;
        p.limE = e;
    } else {
        p.cuts.push_back({s, e});
        p.cuts = mergeCuts(p.cuts);
        from = std::max(0.0, s - 2.5);
    }
    previewing_ = true;
    player.setSegment(p);
    player.seek(from);
    player.play();
}

void App::endPreview() {
    previewing_ = false;
    refreshSegment();
}

void App::saveClip(bool keepMode, double s, double e) {
    if (!cur) return;
    if (e - s < 0.5) { toast("Слишком короткий кусок"); return; }
    if (keepMode) {
        Track base = *cur;
        std::string pt = cur->lyricTitle(), pa = cur->lyricArtist();
        Track clip = base;
        clip.id = newId();
        clip.clip = true;
        clip.mode = "keep";
        clip.start = s;
        clip.end = e;
        clip.parent = cur->baseId();
        clip.ptitle = pt;
        clip.partist = pa;
        clip.cuts.clear();
        clip.off = false;
        clip.offSize = 0;
        if (!cur->clip) lib.add(base);
        lib.add(clip);
        toast("Фрагмент сохранён: «Фрагменты» в меню слева");
    } else {
        lib.addCut(*cur, {s, e});
        toast("Кусок вырезан навсегда. Вернуть можно в окне фрагмента");
    }
    touch();
    endPreview();
}

void App::removeCut(const CutRef& ref) {
    if (!cur) return;
    lib.removeCut(*cur, ref);
    touch();
    refreshSegment();
}

// ---------- тексты ----------

void App::openLyrics(bool open) {
    ly.open = open;
    if (open) loadLyrics(false);
}

void App::loadLyrics(bool force) {
    if (!cur) return;
    std::string key = lyricKey(*cur);
    ly.key = key;
    auto off = lib.lyOff.find(key);
    ly.offset = off == lib.lyOff.end() ? 0 : off->second;
    ly.message.clear();
    ly.transTried.clear();
    ly.transBusy = false;
    const int token = ++lyToken_;
    const std::string title = cur->lyricTitle(), artist = cur->lyricArtist();
    const double dur = cur->dur > 0 ? cur->dur : player.duration();
    auto own = lib.lyrics.find(key);
    if (own != lib.lyrics.end()) { ly.data = own->second; ly.loading = false; return; }
    auto c = lyCache_.find(key);
    if (!force && c != lyCache_.end()) {
        ly.data = c->second;
        ly.loading = false;
        if (ly.data.empty()) ly.message = "Текст не найден";
        if (!ly.data.wordsTried) upgradeWords(key, title, artist, dur, token);
        return;
    }
    ly.loading = true;
    ly.data = Lyrics();
    async([this, key, title, artist, dur, token] {
        Lyrics l;
        std::string err;
        try { l = net_->findLyrics(title, artist, dur); } catch (const std::exception& e) { err = e.what(); }
        post([this, key, title, artist, dur, l, err, token] {
            if (token != lyToken_ || ly.key != key) return;
            ly.loading = false;
            if (!err.empty()) { ly.message = "Не удалось загрузить: " + err; return; }
            ly.data = l;
            if (l.empty()) ly.message = "Текст не найден. Можно вставить свой";
            else { lyCache_[key] = l; lyCacheDirty_ = true; }
            upgradeWords(key, title, artist, dur, token);  // пословные метки подтянутся следом, показывать текст не ждём
        });
    });
}

// Ищет строки с точными метками по словам (Netease). Подменяет строки, только если они сходятся с найденными по числу.
void App::upgradeWords(const std::string& key, const std::string& title, const std::string& artist, double dur, int token) {
    if (!lib.getBool("lyWords", true)) return;
    async([this, key, title, artist, dur, token] {
        Lyrics n;
        bool ok = true;
        try { n = net_->findWordLyrics(title, artist, dur); } catch (const std::exception&) { ok = false; }
        post([this, key, n, ok, token] {
            if (!ok || token != lyToken_ || ly.key != key) return;  // сеть подвела: попробуем при следующем открытии
            Lyrics base = ly.data;
            base.wordsTried = true;
            bool changed = false;
            if (!n.lines.empty()) {
                const std::size_t a = base.lines.size(), b = n.lines.size(), diff = a > b ? a - b : b - a;
                if (a == 0 || diff <= std::max<std::size_t>(3, a / 4)) {
                    base.lines = n.lines;
                    base.src = n.src;
                    base.trans.clear();
                    base.transLang.clear();
                    changed = true;
                }
            }
            ly.data = base;
            if (changed) { ly.message.clear(); ly.transTried.clear(); }
            if (!base.empty() && !lib.lyrics.count(key)) { lyCache_[key] = base; lyCacheDirty_ = true; }
        });
    });
}

bool App::lyricsNeedTrans() const {
    if (ly.loading || ly.data.lines.empty()) return false;
    const std::string tl = lib.getStr("lang", "ru");
    return ly.data.trans.size() != ly.data.lines.size() || ly.data.transLang != tl;
}

// Перевод строк на язык приложения. Один раз на песню и язык; результат сохраняется вместе с текстом.
void App::translateLyrics() {
    if (ly.transBusy || ly.data.lines.empty()) return;
    std::string tl = lib.getStr("lang", "ru");
    if (tl.empty()) tl = "ru";
    const std::string tag = ly.key + "|" + tl;
    if (ly.transTried == tag) return;
    ly.transTried = tag;
    std::vector<std::string> lines;
    std::size_t cyr = 0, lat = 0;
    for (const auto& l : ly.data.lines) {
        lines.push_back(l.text);
        for (unsigned char ch : l.text) { if (ch == 0xD0 || ch == 0xD1) ++cyr; else if (std::isalpha(ch)) ++lat; }
    }
    if ((tl == "ru" || tl == "uk") && cyr > lat * 2) return;  // песня уже на этом языке
    ly.transBusy = true;
    const int token = lyToken_;
    const std::string key = ly.key;
    async([this, lines, tl, key, token] {
        std::vector<std::string> out;
        std::string err;
        try { out = net_->translateLines(lines, tl); } catch (const std::exception& e) { err = e.what(); }
        post([this, out, tl, key, err, token] {
            if (token != lyToken_ || ly.key != key) return;
            ly.transBusy = false;
            if (!err.empty()) { toast("Перевод недоступен: " + err); return; }
            if (out.size() != ly.data.lines.size()) return;
            ly.data.trans = out;
            ly.data.transLang = tl;
            auto own = lib.lyrics.find(key);
            if (own != lib.lyrics.end()) { own->second.trans = out; own->second.transLang = tl; touch(); }
            else if (!ly.data.empty()) { lyCache_[key] = ly.data; lyCacheDirty_ = true; }
        });
    });
}

// Слова из песни: ищем только в уже загруженных текстах (своих и тех, что открывались в плеере).
bool App::lyricsHas(const Track& t, const std::string& q) const {
    const std::string key = lyricKey(t);
    const Lyrics* l = nullptr;
    auto o = lib.lyrics.find(key);
    if (o != lib.lyrics.end()) l = &o->second;
    else { auto c = lyCache_.find(key); if (c != lyCache_.end()) l = &c->second; }
    if (!l) return false;
    const std::size_t sig = l->lines.size() * 7 + l->plain.size();
    auto& e = lyLower_[key];
    if (e.second.empty() || e.first != sig) {
        std::string all;
        for (const auto& ln : l->lines) all += ln.text + "\n";
        all += l->plain;
        e = {sig, lower(all)};
        if (e.second.empty()) e.second = "\n";
    }
    return e.second.find(q) != std::string::npos;
}

void App::setOwnLyrics(const std::string& text) {
    if (!cur) return;
    std::string key = lyricKey(*cur);
    if (trim(text).empty()) { lib.lyrics.erase(key); loadLyrics(true); touch(); return; }
    Lyrics l;
    l.src = "свой текст";
    l.name = cur->title;
    l.artist = cur->artist;
    l.lines = parseLrc(text);
    if (l.lines.empty()) l.plain = text;
    lib.lyrics[key] = l;
    ly.data = l;
    ly.message.clear();
    ly.loading = false;
    touch();
}

void App::shiftLyrics(double d) {
    if (ly.key.empty()) return;
    ly.offset = std::round((ly.offset + d) * 10) / 10;
    lib.lyOff[ly.key] = ly.offset;
    touch();
}

int App::lyricLineAt(double t) const {
    const auto& L = ly.data.lines;
    if (L.empty()) return -1;
    double tt = t + ly.offset;
    int lo = 0, hi = static_cast<int>(L.size()) - 1, ans = -1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        if (L[static_cast<std::size_t>(mid)].t <= tt) { ans = mid; lo = mid + 1; }
        else hi = mid - 1;
    }
    return ans;
}

// ---------- перенос плейлистов ----------

void App::startImportLink(const std::string& linkIn) {
    if (imp.running) return;
    std::string link = trim(linkIn);
    if (!online) { imp = ImportState(); imp.done = true; imp.message = "Нет интернета: перенос невозможен."; return; }
    imp = ImportState();
    imp.running = true;
    imp.message = "Читаю плейлист…";
    async([this, link] {
        try {
            PlaylistInfo info;
            SpotifyLink sl = parseSpotifyLink(link);
            std::string lid = ytListId(link);
            if (sl.ok()) info = net_->spPlaylist(sl.kind, sl.id);
            else if (!lid.empty()) {
                info = net_->ytPlaylist(lid);
                for (auto& it : info.items) {
                    auto p = splitDash(it.title);
                    if (p.size() > 1) {
                        it.artist = p[0];
                        std::vector<std::string> rest(p.begin() + 1, p.end());
                        it.title = join(rest, " - ");
                    }
                }
            } else if (isScLink(link)) {
                LinkResult r = net_->scFromLink(link);
                post([this, r] {
                    imp = ImportState();
                    Playlist& pl = lib.createPlaylist(r.name);
                    for (auto& t : r.tracks) { lib.add(t); pl.ids.push_back(t.id); }
                    touch();
                    imp.done = true;
                    imp.total = imp.found = static_cast<int>(r.tracks.size());
                    imp.message = "Готово: плейлист «" + r.name + "», песен: " + std::to_string(r.tracks.size());
                });
                return;
            } else {
                throw std::runtime_error("Не получилось распознать ссылку. Нужна ссылка на плейлист Spotify, YouTube или SoundCloud");
            }
            if (info.items.empty()) throw std::runtime_error("В плейлисте не нашлось песен (возможно, он закрыт)");
            const bool spCut = sl.ok() && sl.kind == "playlist" && info.items.size() >= 100;
            post([this, info, spCut] {
                importRun(info.name, info.items);
                if (spCut) toast("Spotify отдаёт по ссылке только первые 100 песен. Остальные перенесите на вкладке «Списком».", 15.0);
                else if (info.partial) toast("Прочитана только часть плейлиста, песен: " + std::to_string(info.items.size()), 10.0);
            });
        } catch (const std::exception& e) {
            std::string m = e.what();
            post([this, m] { imp = ImportState(); imp.done = true; imp.message = m; });
        }
    });
}

void App::startImportList(const std::string& name, const std::string& text) {
    if (imp.running) return;
    auto items = parseList(text);
    if (items.empty()) { imp = ImportState(); imp.done = true; imp.message = "Список пуст"; return; }
    importRun(trim(name).empty() ? "Импортированный список" : trim(name), items);
}

void App::importRun(std::string name, std::vector<ListItem> items) {
    if (!online) { imp = ImportState(); imp.done = true; imp.message = "Нет интернета: перенос невозможен."; return; }
    imp = ImportState();
    imp.running = true;
    imp.total = static_cast<int>(items.size());
    imp.name = name;
    imp.message = "Ищу песни…";
    auto snap = snapshot(false);
    async([this, name, items, snap] {
        std::vector<std::optional<Track>> found(items.size());
        std::atomic<std::size_t> idx{0};
        std::atomic<int> done{0}, ok{0};
        auto worker = [&] {
            for (;;) {
                std::size_t k = idx++;
                if (k >= items.size()) return;
                try { found[k] = net_->matchTrack(items[k], *snap); } catch (const std::exception&) {}
                if (found[k]) ++ok;
                int d = ++done, o = ok.load();
                post([this, d, o] { imp.finished = d; imp.found = o; imp.message = "Ищу: " + std::to_string(d) + " из " + std::to_string(imp.total) + ", найдено " + std::to_string(o); });
            }
        };
        std::vector<std::thread> th;
        for (int i = 0; i < 3; ++i) th.emplace_back(worker);
        for (auto& t : th) t.join();
        post([this, name, items, found] {
            std::vector<Track> okT;
            std::vector<std::string> miss;
            std::map<std::string, int> by;
            for (std::size_t i = 0; i < items.size(); ++i) {
                if (found[i]) { okT.push_back(*found[i]); ++by[sourceLabel(found[i]->source)]; }
                else miss.push_back((items[i].artist.empty() ? "" : items[i].artist + " — ") + items[i].title);
            }
            imp.running = false;
            imp.done = true;
            imp.missing = miss;
            if (!okT.empty()) {
                Playlist& pl = lib.createPlaylist(name);
                for (auto& t : okT) { Track& a = lib.add(t); if (std::find(pl.ids.begin(), pl.ids.end(), a.id) == pl.ids.end()) pl.ids.push_back(a.id); }
                touch();
            }
            std::string m = "Готово: найдено " + std::to_string(okT.size()) + " из " + std::to_string(items.size());
            if (!okT.empty()) {
                m += ". Плейлист «" + name + "» создан.\nОткуда: ";
                bool first = true;
                for (auto& kv : by) { m += (first ? "" : ", ") + kv.first + " " + std::to_string(kv.second); first = false; }
            }
            imp.message = m;
        });
    });
}

// ---------- данные ----------

// ---------- перенос из старой версии ----------

namespace {
Json readLibraryJson(const fs::path& dir, std::string* usedName) {
    for (const char* name : {"library.json", "library.json.bak"}) {
        std::string text;
        Json j;
        if (readFile((dir / name).u8string(), text) && Json::tryParse(text, j) && j.isObject() && j["app"].asStr() == "mixtape") {
            if (usedName) *usedName = name;
            return j;
        }
    }
    return Json();
}
}  // namespace

void App::scanLegacy() {
    legacy.clear();
    if (!platform.legacyDirs) return;
    std::error_code ec;
    const fs::path here = fs::weakly_canonical(P(dataDir), ec);
    std::set<std::string> seen;
    for (const std::string& d : platform.legacyDirs()) {
        fs::path dir = P(d);
        std::error_code e2;
        fs::path canon = fs::weakly_canonical(dir, e2);
        if (e2 || canon == here || !fs::is_directory(canon, e2) || !seen.insert(canon.u8string()).second) continue;
        Json j = readLibraryJson(canon, nullptr);
        if (!j.isObject()) continue;
        LegacySource s;
        s.dir = canon.u8string();
        s.tracks = static_cast<int>(j["tracks"].size());
        s.playlists = static_cast<int>(j["playlists"].size());
        if (s.tracks + s.playlists > 0) legacy.push_back(std::move(s));
    }
}

// Переносит «Мою музыку» и плейлисты из папки старой версии; скачанные копии и свои файлы копируются, существующее не трогается.
void App::importLegacy(const std::string& dirIn) {
    fs::path dir = P(dirIn);
    std::string used;
    Json j = readLibraryJson(dir, &used);
    if (!j.isObject()) { toast("В этой папке нет библиотеки Mixtape"); return; }
    std::error_code ec;
    int copied = 0;
    if (fs::weakly_canonical(dir, ec) != fs::weakly_canonical(P(dataDir), ec)) {
        for (const char* sub : {"files", "offline"}) {
            fs::create_directories(P(dataDir) / sub, ec);
            for (const auto& en : fs::directory_iterator(dir / sub, ec)) {
                std::error_code e2;
                if (!en.is_regular_file(e2)) continue;
                if (fs::copy_file(en.path(), P(dataDir) / sub / en.path().filename(), fs::copy_options::skip_existing, e2)) ++copied;
            }
        }
    }
    auto ms = lib.mergeBackup(j, true);
    if (!ms.ok) { toast("Это не библиотека Mixtape"); return; }
    touch();
    scanLegacy();
    toast("Перенесено: песен " + std::to_string(ms.tracks) + ", плейлистов " + std::to_string(ms.playlists) +
          (copied ? ", файлов " + std::to_string(copied) : std::string()), 6.0);
}

// Выбрать library.json (или копию) из старой версии: рядом лежащие «files» и «offline» подтянутся сами.
void App::importLegacyFile() {
    if (!platform.pickOpenPath) return;
    std::string path = platform.pickOpenPath();
    if (path.empty()) return;
    fs::path p = P(path);
    std::string text;
    Json j;
    if (!readFile(path, text) || !Json::tryParse(text, j)) { toast("Не удалось прочитать файл"); return; }
    if (p.filename() == "library.json" || p.filename() == "library.json.bak") { importLegacy(p.parent_path().u8string()); return; }
    loadBackupJson(j);
}

void App::loadBackupJson(const Json& j) {
    auto ms = lib.mergeBackup(j, false);
    if (!ms.ok) { toast("Это не резервная копия Mixtape"); return; }
    touch();
    if (ms.playlists == 1) openView(ViewKind::Playlist, lib.playlists.back().id);
    toast("Добавлено: песен " + std::to_string(ms.tracks) + ", плейлистов " + std::to_string(ms.playlists) + ", текстов " + std::to_string(ms.lyrics));
}

void App::saveBackup() {
    if (platform.publishFile) {  // телефон: в «Загрузки/Mixtape»
        std::string tmp = (P(dataDir) / "mixtape-backup.json").u8string(), data = lib.toJson().dump(2);
        async([this, tmp, data] {
            std::string err, where;
            if (writeFileAtomic(tmp, data, &err)) where = platform.publishFile(tmp, "backup");
            post([this, where, err] { toast(where.empty() ? "Не удалось сохранить копию " + err : "Копия сохранена: " + where); });
        });
        return;
    }
    if (!platform.pickSavePath) return;
    std::string path = platform.pickSavePath("mixtape-backup.json");
    if (path.empty()) return;
    std::string err;
    if (writeFileAtomic(path, lib.toJson().dump(2), &err)) toast("Копия сохранена");
    else toast("Не удалось сохранить копию: " + err);
}

void App::loadBackup() {
    auto open = [this](const std::string& path) {
        if (path.empty()) return;
        std::string text, err;
        Json j;
        if (!readFile(path, text) || !Json::tryParse(text, j, &err)) { toast("Не удалось прочитать файл копии"); return; }
        loadBackupJson(j);
    };
    if (platform.pickAsync) { platform.pickAsync("backup", [open](std::vector<std::string> p) { if (!p.empty()) open(p[0]); }); return; }
    if (platform.pickOpenPath) open(platform.pickOpenPath());
}

void App::tetoEgg(bool& firstTime) {
    firstTime = !tetoOn();
    lib.set("tetoOn", Json(true));
    lib.set("theme", Json("teto"));
    touch();
}

}  // namespace mx
