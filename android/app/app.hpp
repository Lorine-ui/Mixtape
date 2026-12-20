// Логика приложения без рисования: библиотека, очередь, воспроизведение, поиск, тексты, офлайн, перенос.
// Интерфейс (app/ui) только читает это состояние и вызывает методы. Всё состояние трогается из потока интерфейса;
// рабочие потоки возвращают результат через post().
#pragma once
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "audio/player.hpp"
#include "library.hpp"
#include "net/net.hpp"
#include "queue.hpp"
#include "cloudsync.hpp"
#include "stats.hpp"

namespace mx {

// То, что умеет только операционная система.
struct Platform {
    std::function<std::vector<std::string>()> pickAudioFiles;                       // пути в UTF-8
    std::function<std::string(const std::string& defName)> pickSavePath;           // пусто — отмена
    std::function<std::string()> pickOpenPath;                                      // файл копии/картинки
    std::function<std::vector<std::string>()> legacyDirs;                          // папки, где может лежать библиотека старой версии
    std::function<bool()> isOnline;
    std::function<void(const std::string&)> copyText;
    std::function<std::string(const std::string& name)> resource;  // встроенные в .exe файлы (teto.png)
    std::function<void(bool)> setFullscreen;                         // окно без рамки на весь монитор
    std::function<bool()> isFullscreen;
    std::function<void(bool on)> setGlass;                          // прозрачный фон окна («матовое стекло»)
    std::function<std::string(const std::string& pngPath)> saveImage;  // картинку в «Изображения»; вернуть, куда; пусто — ошибка
    std::function<void(bool on)> setMiniWindow;  // компьютер: маленькое окно поверх всех
    bool hasTray = false;                        // компьютер: можно прятаться к часам
    std::function<void(int r, int g, int b)> setTitleBarColor;     // заголовок окна в цвет темы
    std::function<std::string(const std::string& defName)> pickSaveAudio;  // куда сохранить песню; пусто — отмена
    std::function<void(const std::string&)> openUrl;                 // открыть ссылку в браузере
    std::string updateAsset;  // имя файла обновления в релизе на GitHub (Mixtape.exe / Mixtape.apk); пусто — само не обновляется
    // поставить скачанный и проверенный файл обновления; пусто — всё хорошо, иначе — что сказать пользователю
    std::function<std::string(const std::string& path)> installUpdate;
    // выбор папки или диска для песен; done может прийти из любого потока, отмена — done("") или ничего
    std::function<void(std::function<void(std::string)> done)> pickFolder;
    std::function<std::vector<std::string>(const std::string& dir)> listFolder;  // только телефон: имена файлов в папке
    // yt-dlp (только ПК): песни YouTube Music целиком. Не заданы — используется встроенный способ.
    std::function<AudioBlob(const std::string& videoId, const ProgressFn&, const std::atomic<bool>*)> ytDlpFetch;
    std::function<bool()> hasYtDlp;
    std::function<std::string()> pickFont;                           // свой шрифт ttf/otf; пусто — отмена (на телефоне берётся pickAsync)
    std::function<std::string()> pickImage;                          // png/jpg/gif/bmp; пусто — отмена

    // ---- телефон (Android). На Windows не заданы, и приложение ведёт себя по-старому ----
    bool mobile = false;  // сенсорный экран: крупные кнопки, вкладки снизу, без наведения
    // Выбор файлов без ожидания: kind = "audio" (несколько), "image", "backup". done — в потоке интерфейса.
    std::function<void(const std::string& kind, std::function<void(std::vector<std::string>)> done)> pickAsync;
    // Ввод текста системной клавиатурой (в окне поверх приложения). done(текст) — только если нажали «ОК».
    std::function<void(const std::string& title, const std::string& initial, bool multiline, std::function<void(std::string)> done)> promptText;
    // То же для пароля: символы скрыты, подсказки клавиатуры и автозаполнение текста выключены.
    std::function<void(const std::string& title, std::function<void(std::string)> done)> promptPassword;
    // Отдать готовый файл системе: kind = "audio" — в «Музыка/Mixtape», "backup" — в «Загрузки».
    // Возвращает понятное место для сообщения или пусто при ошибке.
    std::function<std::string(const std::string& path, const std::string& kind)> publishFile;
    // Что играет — для уведомления в шторке и работы в фоне.
    std::function<void(bool playing, const std::string& title, const std::string& artist, const std::string& cover)> nowPlaying;
    std::function<std::string()> takeShared;  // ссылка, присланная через «Поделиться»; пусто — нет
};

// Профиль (хранится на устройстве) и необязательный аккаунт: с ним музыка и профиль синхронизируются между устройствами
struct AccountState {
    std::string email, uid, refresh;  // refresh — долгоживущий ключ входа; пароль нигде не хранится
    long long syncedAt = 0;           // время версии в облаке, с которой мы последний раз совпадали (мс)
    bool dirty = false;               // здесь есть изменения, ещё не отправленные в облако
    bool busy = false, syncing = false;
    std::string status, error;
    double lastTry = -1000, lastOk = -1;  // время приложения (App::now())
    Profile prof;                     // никнейм, аватарка, оформление
    bool profDirty = false, profSyncing = false;
    double profEditAt = -1000;
    int avatarVer = 0;                // растёт при каждой смене аватарки (интерфейс перезагружает картинку)
    bool loggedIn() const { return !uid.empty(); }
    std::string name() const {
        std::string n = displayName(prof, email);
        return n.empty() ? "Гость" : n;
    }
};

enum class ViewKind { Home, Search, Library, Playlist, Clips, Offline, Stats, ForYou, Artist, Album, History, Artists };

struct ImportState {
    bool running = false, done = false;
    int total = 0, finished = 0, found = 0;
    std::string name, message;
    std::vector<std::string> missing;
};

struct LyricsState {
    bool open = false, loading = false;
    std::string key, message;  // message: «Текст не найден» и подобное
    Lyrics data;
    double offset = 0;
    bool transBusy = false;
    std::string transTried;    // песня|язык, для которых перевод уже запрашивали
};

class App {
public:
    App(std::string dataDir, Platform platform);
    ~App();
    bool init(std::string* err);
    void frame();      // раз в кадр
    void shutdown();   // сохранить всё; вызывать перед выходом
    void saveNow();    // сохранить библиотеку сразу (телефон: приложение уходит в фон и может быть закрыто системой)

    // ---- потоки ----
    void post(std::function<void()> fn, double delaySec = 0);   // выполнится в потоке интерфейса
    void async(std::function<void()> fn);  // выполнится в рабочем потоке

    // Скачивает небольшой файл (обложку, картинку) и вызывает cb в потоке интерфейса; при ошибке строка пустая.
    void fetchUrl(const std::string& url, std::function<void(std::string)> cb);

    // Популярное на Audius для главной.
    std::vector<Track> trending;

    // ---- статистика прослушивания ----
    ListenStats stats;
    // самые слушаемые песни, готовые к игре (кладутся в кэш, если их нет в библиотеке)
    std::vector<const Track*> topTracks(std::size_t n);
    void resetStats();

    // ---- подбор «Для вас»: похожее на то, что слушаете ----
    std::vector<Track> recs;
    bool recsLoading = false;
    std::string recsBasis;   // «Похоже на: исполнитель, исполнитель»
    void loadRecs(bool force);

    // ---- профиль и аккаунт (social.cpp, cloud.cpp) ----
    AccountState acct;
    bool cloudConfigured() const;
    void cloudSignIn(const std::string& email, const std::string& password, bool create);
    void cloudSignOut();
    void cloudResetPassword(const std::string& email);
    void cloudSync(bool userAsked);
    // профиль: правка сразу сохраняется на устройстве, а если вы вошли в аккаунт, через пару секунд уходит и в облако
    void profileChanged();
    void setAvatar(const std::string& base64Rgb);  // пусто — убрать
    bool trendingLoading = false;
    void loadTrending();

    // ---- сообщения ----
    void toast(const std::string& msg, double seconds = 3.8);
    std::string toastText;
    double toastLen = 3.8;  // сколько секунд показывается текущая надпись
    double toastUntil = 0;  // время приложения (App::now())
    double now() const;

    // ---- общее состояние ----
    std::string dataDir;
    Platform platform;
    Library lib;
    Queue queue;
    Player player;
    bool audioOk = false;
    bool online = true;
    std::string importPrefill;     // ссылка, найденная в строке поиска
    bool openImportModal = false;  // интерфейс покажет окно переноса и сбросит флаг

    // ---- навигация и поиск ----
    ViewKind view = ViewKind::Home;
    std::string viewPlaylist;
    bool searching = false;
    std::string searchQuery;
    std::vector<Track> results;
    std::vector<SourceStatus> sourceStatus;
    std::vector<Track> linkTracks;  // найденный по ссылке плейлист SoundCloud
    std::string linkName;

    // ---- страница исполнителя и альбома (YouTube Music) ----
    struct ArtistView {
        std::string name, cover, error;  // name: как просили, после загрузки — как назвал YouTube Music
        std::vector<Track> songs;
        std::vector<YtmAlbum> albums, singles;
        bool loading = false;
    } artist;
    struct AlbumView {
        std::string id, title, artist, year, cover, error;
        std::vector<Track> tracks;
        bool loading = false;
    } album;
    // Имя из подписи песни; из «A & B» берётся первый. strict — имя из чужого источника: открываем, только если
    // на YouTube Music есть исполнитель с точно таким именем, иначе показываем обычный поиск.
    void openArtist(const std::string& names, bool strict = false);
    // подписки на исполнителей (лежат в настройках, вместе с ними уходят в аккаунт)
    struct Follow { std::string name, cover; };
    std::vector<Follow> follows() const;
    bool isFollowing(const std::string& name) const;
    void setFollow(const std::string& name, const std::string& cover, bool on, bool quiet = false);
    void openAlbum(const YtmAlbum& a);

    void openView(ViewKind v, const std::string& playlistId = "");
    void search(const std::string& text);  // текст или ссылка
    std::vector<const Track*> baseList() const;     // то же без поиска и сортировки
    std::vector<const Track*> currentList() const;  // что показывается в списке

    // ---- воспроизведение ----
    std::optional<Track> cur;
    bool loading = false;
    std::atomic<double> loadProgress{0};
    std::string playError;
    double rate = 1;
    float volume = 0.8f;
    double sleepAt = 0;        // время приложения, 0 — выкл
    bool sleepAtEnd = false;

    const Track* getTrack(const std::string& id) const;
    void playFrom(const std::vector<std::string>& ids, const std::string& id);
    void play(const Track& t);
    void togglePause();
    void next(bool automatic = false);
    void prev();
    void seek(double sec);
    void setVolume(float v);
    void setRate(double r);
    void toggleShuffle();
    void cycleLoop();
    // очередь «Что дальше»
    void playNext(const Track& t);
    void addToQueue(const Track& t);
    void queueRemove(int i);
    void queueMove(int i, int delta);
    void queuePlay(int i);
    void saveRecapImage(const std::string& png);
    // списки
    std::string listFilter;            // поиск внутри «Моей музыки», плейлиста, офлайна, фрагментов
    mutable std::size_t listTotal = 0;  // сколько песен в открытом списке без поиска
    void removeMany(const std::vector<Track>& tracks);  // из плейлиста, а в остальных списках — удалить
    int countDuplicates() const;
    void removeDuplicates();
    void renamePlaylist(const std::string& id, const std::string& name);
    void deletePlaylist(const std::string& id);
    void deleteClip(const std::string& id);
    std::string undoText() const;  // пусто — отменять нечего или поздно
    void undoRemove();
    void movePlaylistTrack(const std::string& playlistId, const std::string& trackId, const std::string& beforeId);
    void sharePlaylist(const std::string& id);
    void undoable(const std::function<void()>& op);
    void discard(const std::string& path);
    void purgeUndo();
    struct Removal {
        struct List { Playlist before; std::vector<std::string> after; std::size_t index = 0; };
        std::map<std::string, Track> tracks;
        std::vector<List> lists;
        std::vector<std::pair<std::string, std::string>> files;  // где лежал и куда отложен
        double until = 0;
        int count = 0;
        bool playlistGone = false;
    };
    Removal undo_;
    bool capturing_ = false;
    void editTrack(const Track& t, const std::string& title, const std::string& artist);
    void setTrackCover(const Track& t, const std::string& imagePath);  // пусто — вернуть обычную
    void addShared(const std::string& text);  // ссылка из «Поделиться»
    void checkUpdates();
    void syncCopies(const Track& a);
    std::string newVersion;                   // номер вышедшей версии; пусто — новых нет
    void installUpdate();                     // скачать новую версию, проверить и поставить; не вышло — открыть страницу загрузки
    std::string updateLabel() const;          // надпись на кнопке: «Скачать новую версию 1.4» или ход скачивания
    bool updating = false;                    // идёт скачивание обновления
    std::atomic<float> updateProg{0};         // 0..1
    std::string updateUrl_, updateSha_, updateFile_;  // откуда качать, какая должна быть сумма, где лежит готовый файл
    double updateAt_ = 8;
    double shareAt_ = 0;
    void setPlaylistCover(const std::string& id, const std::string& imagePath);
    void randomSong();
    bool isPlaying() const { return player.playing(); }
    double position() const;  // в шкале фрагмента: от начала «оставленного» отрезка
    double visibleLength() const;
    Segment segment;           // текущие вырезы и ограничение
    void refreshSegment();

    // ---- библиотека ----
    bool inLibrary(const Track& t) const { return lib.has(t.id); }
    void toggleFavorite(const Track& t);
    void addToPlaylist(const std::string& playlistId, const Track& t);
    void removeFromPlaylist(const std::string& playlistId, const std::string& trackId);
    std::string newPlaylist(const std::string& name);
    void addFiles();                                   // диалог выбора файлов
    void addPaths(const std::vector<std::string>& paths);  // файлы, перетащенные в окно

    // ---- офлайн ----
    std::map<std::string, double> downloading;  // id -> доля
    bool offlineAvailable(const Track& t) const;
    bool playableNow(const std::string& id) const;
    void saveOffline(const Track& t, bool quiet = false);
    void dropOffline(const Track& t);
    void offlineAll(const std::vector<const Track*>& list);
    void dropAllOffline();                       // удалить все офлайн-копии (песни остаются в «Моей музыке»)
    long long offlineBytes() const;              // сколько места занимают копии
    // Сохранить песню обычным файлом (mp3/m4a/…) туда, куда выберет пользователь.
    void exportTrack(const Track& t);
    std::set<std::string> exporting;             // id песен, которые сейчас сохраняются
    struct FolderSave { bool running = false; int total = 0, done = 0, saved = 0, skipped = 0, failed = 0; };
    FolderSave folderSave;                        // ход сохранения песен в папку
    void saveToFolder(const std::vector<const Track*>& list);
    void cancelFolderSave();

    // ---- фрагменты ----
    std::vector<float> peaks;
    bool peaksLoading = false;
    void loadPeaks();
    void previewSegment(bool keepMode, double s, double e);   // предпросмотр в редакторе
    void endPreview();
    void saveClip(bool keepMode, double s, double e);
    void removeCut(const CutRef& ref);

    // ---- тексты ----
    LyricsState ly;
    void openLyrics(bool open);
    void loadLyrics(bool force);
    void upgradeWords(const std::string& key, const std::string& title, const std::string& artist, double dur, int token);
    bool lyricsNeedTrans() const;
    void translateLyrics();
    bool lyricsHas(const Track& t, const std::string& qLower) const;  // слова из песни
    void setOwnLyrics(const std::string& text);
    void shiftLyrics(double d);
    int lyricLineAt(double t) const;

    // ---- перенос плейлистов ----
    ImportState imp;
    void startImportLink(const std::string& link);
    void startImportList(const std::string& name, const std::string& text);

    // ---- данные ----
    void saveBackup();
    void loadBackup();
    // перенос из старой версии на этом же устройстве
    struct LegacySource { std::string dir; int tracks = 0, playlists = 0; };
    std::vector<LegacySource> legacy;      // найденные библиотеки старых версий
    void scanLegacy();
    void importLegacy(const std::string& dir);
    void importLegacyFile();
    void loadBackupJson(const Json& j);
    void touch() { dirty_ = true; lastChange_ = now(); if (acct.loggedIn()) acct.dirty = true; }
    std::string audioFilePath(const std::string& name) const;

    // ---- системные кнопки ----
    enum class Media { PlayPause, Next, Prev, Stop };
    void media(Media m);

    // ---- пасхалка ----
    bool tetoOn() const { return lib.getBool("tetoOn", false); }
    void tetoEgg(bool& firstTime);

private:
    struct Prefetch { std::string id; AudioBlob blob; };

    void workerLoop();
    void onEnded();
    void startPlayback(const Track& t, int token, double fadeSec = 0);
    void applySound();      // эквалайзер и громкость из настроек
    void maybeCrossfade();  // пора начинать следующую поверх конца этой
    double fadeNext_ = 0;
    std::vector<std::string> queueOrder_;  // порядок до перемешивания
    std::string soundKey_;
    void finishLoad(const Track& t, int token, const std::string& err);
    void maybePrefetch();
    std::string offlinePath(const Track& t, const std::string& ext) const;
    void importRun(std::string name, std::vector<ListItem> items);
    void saveLyricsCache();
    std::shared_ptr<Library> snapshot(bool full) const;

    std::unique_ptr<IHttp> http_;
    // аккаунт
    std::mutex acctMu_;
    std::string idToken_;          // ключ входа на час
    long long idTokenExp_ = 0;
    void cloudLoadState();
    void cloudSaveState();
    void cloudTick();
    Json cloudAuthPost(const std::string& url, const std::string& body, const std::string& contentType);
    std::string cloudToken(std::string refresh);
    void cloudPushProfile();
    // профиль (social.cpp)
    void socialLoad();
    void socialSave();
    std::unique_ptr<Net> net_;
    std::map<std::string, Track> cache_;   // треки из поиска (ещё не в библиотеке)
    std::set<std::string> seenRandom_;
    std::set<std::string> shownRecs_;       // что уже показывалось во вкладке «Для вас» — второй раз не предлагаем
    std::set<std::string> lastSeedArtists_;  // по ком подбирали в прошлый раз — теперь берём других
    std::map<std::string, Lyrics> lyCache_;
    std::optional<Prefetch> prefetched_;
    std::string prefetching_;

    struct Timed { double at; std::function<void()> fn; };
    std::mutex qmu_;
    std::deque<Timed> uiQueue_;
    std::mutex loadMu_;
    bool previewing_ = false;
    std::mutex wmu_;
    std::condition_variable wcv_;
    std::deque<std::function<void()>> work_;
    std::vector<std::thread> workers_;
    std::atomic<bool> stop_{false};
    std::shared_ptr<std::atomic<bool>> folderCancel_;
    void copyToFolder(std::vector<std::pair<Track, std::string>> jobs, const std::string& dir);

    std::atomic<int> loadToken_{0};
    std::atomic<int> searchToken_{0};
    std::atomic<int> artistToken_{0}, albumToken_{0};
    std::atomic<int> lyToken_{0};
    std::shared_ptr<std::atomic<bool>> cancelLoad_ = std::make_shared<std::atomic<bool>>(false);
    int fails_ = 0;
    bool dirty_ = false;
    double lastChange_ = 0, lastOnlineCheck_ = 0;
    std::string peaksFor_;
    std::string loadedBase_;  // id трека, чей звук сейчас в плеере
    bool lyCacheDirty_ = false;
    mutable std::map<std::string, std::pair<std::size_t, std::string>> lyLower_;  // для поиска по словам песен
    // статистика
    double lastTick_ = 0, sessionSec_ = 0, statsSavedAt_ = 0;
    bool statsDirty_ = false;
    void saveStats();
    bool tasteRandom();       // «случайная песня» из подборки по вкусу; false — подборки нет, берём жанры
    void randomGenre();       // «случайная песня» из случайного жанра (как раньше)
    bool pendingTaste_ = false;  // подборка грузится ради «случайной песни»
    bool npPlaying_ = false;   // что последним сообщили платформе (уведомление в шторке)
    std::string npId_;
    bool ended_handled_ = false;
    std::chrono::steady_clock::time_point t0_ = std::chrono::steady_clock::now();
};

}  // namespace mx
