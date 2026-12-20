// Mixtape для Android: окно (OpenGL ES 3 через EGL), сенсорный ввод, кнопка «Назад» и всё, что идёт через Java.
// Логика приложения и интерфейс — тот же общий код, что у версии для Windows (app/, core/).
#include <fstream>
#include <iterator>
#include <thread>
#include <cctype>
#include <cstdio>
#include <EGL/egl.h>
#include <GLES3/gl3.h>
#include <android/asset_manager.h>
#include <android/configuration.h>
#include <android/log.h>
#include <android_native_app_glue.h>

#include <algorithm>
#include <cfloat>
#include <chrono>
#include <atomic>
#include <deque>
#include <map>
#include <mutex>
#include <string>
#include <vector>

#include "app.hpp"
#include "imgui_impl_opengl3.h"
#include "imgui_inc.hpp"
#include "jni_env.hpp"
#include "ui.hpp"
#include "fontset.hpp"

#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, "Mixtape", __VA_ARGS__)

namespace {

// ---------- состояние ----------
android_app* g_and = nullptr;
mx::App* g_mx = nullptr;
mx::ui::Ui* g_ui = nullptr;
float g_density = 2.f;  // пикселей на «точку» интерфейса (dpi / 160)
// Видимая часть окна без строки состояния и кнопок навигации. Окно NativeActivity занимает весь экран,
// системные полосы лежат поверх него — интерфейс рисуем только внутри этого прямоугольника.
ARect g_rect{0, 0, 0, 0};
std::atomic<float> g_offX{0.f}, g_offY{0.f};  // смещение видимой части, в пикселях (для касаний)
std::atomic<bool> g_glass{false};              // прозрачный фон
std::atomic<unsigned> g_bg{0xFF0E0A14u};       // цвет фона темы: им закрашены полосы под системными кнопками

EGLDisplay g_dpy = EGL_NO_DISPLAY;
EGLContext g_ctx = EGL_NO_CONTEXT;
EGLConfig g_cfg = nullptr;
EGLSurface g_win = EGL_NO_SURFACE, g_pbuf = EGL_NO_SURFACE;  // pbuffer — чтобы контекст жил и без окна

// ответы из Java приходят в других потоках: ждущие функции храним здесь
std::mutex g_cbMu;
int g_nextId = 1;
std::map<int, std::function<void(std::string)>> g_textCb;
std::map<int, std::function<void(std::vector<std::string>)>> g_pickCb;

// ---------- EGL ----------
bool eglInit() {
    g_dpy = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    if (g_dpy == EGL_NO_DISPLAY || !eglInitialize(g_dpy, nullptr, nullptr)) return false;
    const EGLint attrs[] = {EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT, EGL_SURFACE_TYPE, EGL_WINDOW_BIT | EGL_PBUFFER_BIT,
                            EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8, EGL_NONE};
    EGLint n = 0;
    if (!eglChooseConfig(g_dpy, attrs, &g_cfg, 1, &n) || n < 1) return false;
    const EGLint ctxAttrs[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
    g_ctx = eglCreateContext(g_dpy, g_cfg, EGL_NO_CONTEXT, ctxAttrs);
    const EGLint pb[] = {EGL_WIDTH, 1, EGL_HEIGHT, 1, EGL_NONE};
    g_pbuf = eglCreatePbufferSurface(g_dpy, g_cfg, pb);
    return g_ctx != EGL_NO_CONTEXT && eglMakeCurrent(g_dpy, g_pbuf, g_pbuf, g_ctx);
}

void attachWindow(ANativeWindow* w) {
    if (g_win != EGL_NO_SURFACE) return;
    EGLint fmt = 0;  // буфер с прозрачностью: сквозь фон видны обои
    eglGetConfigAttrib(g_dpy, g_cfg, EGL_NATIVE_VISUAL_ID, &fmt);
    ANativeWindow_setBuffersGeometry(w, 0, 0, fmt);
    g_win = eglCreateWindowSurface(g_dpy, g_cfg, w, nullptr);
    eglMakeCurrent(g_dpy, g_win, g_win, g_ctx);
}

void detachWindow() {
    if (g_win == EGL_NO_SURFACE) return;
    eglMakeCurrent(g_dpy, g_pbuf, g_pbuf, g_ctx);  // контекст и все картинки остаются живы
    eglDestroySurface(g_dpy, g_win);
    g_win = EGL_NO_SURFACE;
}

// ---------- картинки ----------
class GlGfx : public mx::ui::Gfx {
public:
    ImTextureID create(const unsigned char* rgba, int w, int h) override {
        GLuint t = 0;
        glGenTextures(1, &t);
        glBindTexture(GL_TEXTURE_2D, t);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
        return static_cast<ImTextureID>(t);
    }
    void destroy(ImTextureID id) override {
        GLuint t = static_cast<GLuint>(id);
        if (t) glDeleteTextures(1, &t);
    }
};

// ---------- сенсорный ввод ----------
// Кнопки ImGui срабатывают, только если палец «навёлся» на них кадром раньше нажатия. У мыши так и есть,
// а палец появляется и нажимает сразу. Поэтому касание раскладываем по кадрам: сначала положение,
// в следующем кадре нажатие; после отпускания уводим «курсор» прочь, чтобы не залипала подсветка.
struct TouchEv { enum Kind { Move, Down, Press, Up, Leave } kind; float x, y; };
std::deque<TouchEv> g_touch;
std::mutex g_touchMu;

// Раз в кадр. Движения отдаём все сразу; на касании, нажатии, отпускании и уходе кадр заканчивается.
void feedTouch(ImGuiIO& io) {
    std::lock_guard<std::mutex> lk(g_touchMu);
    while (!g_touch.empty()) {
        TouchEv e = g_touch.front();
        g_touch.pop_front();
        io.AddMouseSourceEvent(ImGuiMouseSource_TouchScreen);
        switch (e.kind) {
            case TouchEv::Move: io.AddMousePosEvent(e.x, e.y); continue;
            case TouchEv::Down:  // этот кадр — только положение, нажатие — в следующем
                io.AddMousePosEvent(e.x, e.y);
                g_touch.push_front({TouchEv::Press, e.x, e.y});
                return;
            case TouchEv::Press:
                io.AddMousePosEvent(e.x, e.y);
                io.AddMouseButtonEvent(0, true);
                return;
            case TouchEv::Up:  // отпускание, а в следующем кадре палец «уходит» с экрана
                io.AddMousePosEvent(e.x, e.y);
                io.AddMouseButtonEvent(0, false);
                g_touch.push_front({TouchEv::Leave, 0, 0});
                return;
            case TouchEv::Leave:
                io.AddMousePosEvent(-FLT_MAX, -FLT_MAX);
                return;
        }
    }
}

int32_t onInput(android_app*, AInputEvent* ev) {
    if (AInputEvent_getType(ev) == AINPUT_EVENT_TYPE_KEY) {
        if (AKeyEvent_getKeyCode(ev) != AKEYCODE_BACK) return 0;
        if (AKeyEvent_getAction(ev) == AKEY_EVENT_ACTION_UP) {
            bool handled = g_ui && g_ui->onBack();
            if (!handled) {  // закрывать нечего — сворачиваемся, музыка играет дальше
                JNIEnv* e = mxa::env();
                static jmethodID m = e->GetStaticMethodID(mxa::activityClass(), "goBackground", "()V");
                e->CallStaticVoidMethod(mxa::activityClass(), m);
                mxa::takeException(e);
            }
        }
        return 1;
    }
    if (AInputEvent_getType(ev) != AINPUT_EVENT_TYPE_MOTION) return 0;
    float s = g_density * (g_mx ? static_cast<float>(std::clamp(g_mx->lib.getNum("uiScale", 1.0), 0.75, 2.0)) : 1.f);
    int32_t act = AMotionEvent_getAction(ev) & AMOTION_EVENT_ACTION_MASK;
    float x = (AMotionEvent_getX(ev, 0) - g_offX.load()) / s, y = (AMotionEvent_getY(ev, 0) - g_offY.load()) / s;
    std::lock_guard<std::mutex> lk(g_touchMu);
    switch (act) {
        case AMOTION_EVENT_ACTION_DOWN: g_touch.push_back({TouchEv::Down, x, y}); break;
        case AMOTION_EVENT_ACTION_MOVE: g_touch.push_back({TouchEv::Move, x, y}); break;
        case AMOTION_EVENT_ACTION_UP:
        case AMOTION_EVENT_ACTION_CANCEL: g_touch.push_back({TouchEv::Up, x, y}); break;
        default: break;
    }
    return 1;
}

// ---------- события окна ----------
bool g_focused = true;

void onCmd(android_app* app, int32_t cmd) {
    switch (cmd) {
        case APP_CMD_INIT_WINDOW:
            if (app->window) attachWindow(app->window);
            break;
        case APP_CMD_TERM_WINDOW: detachWindow(); break;
        case APP_CMD_CONTENT_RECT_CHANGED: g_rect = app->contentRect; break;
        case APP_CMD_GAINED_FOCUS: g_focused = true; break;
        case APP_CMD_LOST_FOCUS: g_focused = false; break;
        case APP_CMD_PAUSE:
        case APP_CMD_STOP:
        case APP_CMD_SAVE_STATE:
            if (g_mx) g_mx->saveNow();  // в фоне систему может закрыть приложение без предупреждения
            break;
        case APP_CMD_CONFIG_CHANGED:
            if (app->config) g_density = std::max(1.f, static_cast<float>(AConfiguration_getDensity(app->config)) / 160.f);
            break;
        default: break;
    }
}

// ---------- Java ----------
std::string assetBytes(const char* name) {
    AAsset* a = AAssetManager_open(g_and->activity->assetManager, name, AASSET_MODE_BUFFER);
    if (!a) return {};
    std::string out(static_cast<const char*>(AAsset_getBuffer(a)), static_cast<std::size_t>(AAsset_getLength(a)));
    AAsset_close(a);
    return out;
}

// ---------- шрифты ----------
// buildFonts просит файлы по именам из Windows (segoeui.ttf …): здесь они превращаются в шрифты Android. Присланные
// образцы лежат в assets/fonts, свой файл пользователя — в <папка данных>/fonts.
std::string readWholeFile(const std::string& path) {
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return {};
    std::string out;
    char buf[1 << 15];
    std::size_t n;
    while ((n = std::fread(buf, 1, sizeof buf, f)) > 0) out.append(buf, n);
    std::fclose(f);
    return out;
}

std::string androidFontFile(const std::string& dataDir, mx::ui::FontSource src, const std::string& file) {
    if (src == mx::ui::FontSource::Bundled) {
        std::string b = assetBytes(("fonts/" + file).c_str());
        return b.empty() ? readWholeFile(dataDir + "/fonts/" + file) : b;
    }
    if (src == mx::ui::FontSource::User) return readWholeFile(dataDir + "/fonts/" + file);
    static const std::map<std::string, std::vector<const char*>> kSystem = {
        {"segoeui.ttf", {"Roboto-Regular.ttf", "RobotoStatic-Regular.ttf", "DroidSans.ttf"}},
        {"seguisb.ttf", {"Roboto-Medium.ttf", "Roboto-Bold.ttf", "DroidSans-Bold.ttf"}},
        {"segoeuib.ttf", {"Roboto-Bold.ttf", "Roboto-Medium.ttf", "DroidSans-Bold.ttf"}},
        {"YuGothR.ttc", {"NotoSansCJK-Regular.ttc", "DroidSansFallback.ttf"}},  // японские и китайские названия
    };
    auto it = kSystem.find(file);
    if (it == kSystem.end()) return {};  // остальных шрифтов Windows на телефоне нет: в настройках они не показываются
    for (const char* n : it->second) {
        std::string b = readWholeFile(std::string("/system/fonts/") + n);
        if (!b.empty()) return b;
    }
    return {};
}

jmethodID staticMethod(JNIEnv* e, const char* name, const char* sig) {
    return e->GetStaticMethodID(mxa::activityClass(), name, sig);
}

void JNICALL jOnText(JNIEnv* e, jclass, jint id, jstring text) {
    std::function<void(std::string)> fn;
    {
        std::lock_guard<std::mutex> lk(g_cbMu);
        auto it = g_textCb.find(id);
        if (it == g_textCb.end()) return;
        fn = std::move(it->second);
        g_textCb.erase(it);
    }
    if (!text || !g_mx) return;  // отмена
    std::string s = mxa::str(e, text);
    g_mx->post([fn, s] { fn(s); });
}

void JNICALL jOnPicked(JNIEnv* e, jclass, jint id, jobjectArray arr) {
    std::function<void(std::vector<std::string>)> fn;
    {
        std::lock_guard<std::mutex> lk(g_cbMu);
        auto it = g_pickCb.find(id);
        if (it == g_pickCb.end()) return;
        fn = std::move(it->second);
        g_pickCb.erase(it);
    }
    std::vector<std::string> paths;
    for (jsize i = 0; arr && i < e->GetArrayLength(arr); ++i) {
        auto s = static_cast<jstring>(e->GetObjectArrayElement(arr, i));
        paths.push_back(mxa::str(e, s));
        e->DeleteLocalRef(s);
    }
    if (paths.empty() || !g_mx) return;
    g_mx->post([fn, paths] { fn(paths); });
}

void JNICALL jOnMedia(JNIEnv*, jclass, jint action) {
    if (!g_mx) return;
    g_mx->post([action] {
        if (action == 3) g_mx->media(mx::App::Media::Stop);  // пауза: звонок, выдернули наушники
        else if (action == 4) { if (!g_mx->isPlaying()) g_mx->togglePause(); }
        else g_mx->media(action == 1 ? mx::App::Media::Next : action == 2 ? mx::App::Media::Prev : mx::App::Media::PlayPause);
    });
}

void registerNatives(JNIEnv* e) {
    static const JNINativeMethod m[] = {
        {const_cast<char*>("nativeOnText"), const_cast<char*>("(ILjava/lang/String;)V"), reinterpret_cast<void*>(jOnText)},
        {const_cast<char*>("nativeOnPicked"), const_cast<char*>("(I[Ljava/lang/String;)V"), reinterpret_cast<void*>(jOnPicked)},
        {const_cast<char*>("nativeOnMedia"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(jOnMedia)},
    };
    e->RegisterNatives(mxa::activityClass(), m, 3);
    mxa::takeException(e);
}

mx::Platform makePlatform() {
    mx::Platform pf;
    pf.mobile = true;
    pf.isOnline = [] {
        JNIEnv* e = mxa::env();
        static jmethodID m = staticMethod(e, "isOnline", "()Z");
        bool r = e->CallStaticBooleanMethod(mxa::activityClass(), m);
        mxa::takeException(e);
        return r;
    };
    pf.copyText = [](const std::string& s) {
        JNIEnv* e = mxa::env();
        static jmethodID m = staticMethod(e, "copyText", "(Ljava/lang/String;)V");
        jstring js = mxa::jstr(e, s);
        e->CallStaticVoidMethod(mxa::activityClass(), m, js);
        e->DeleteLocalRef(js);
        mxa::takeException(e);
    };
    pf.resource = [](const std::string& name) { return assetBytes(name.c_str()); };
    pf.setTitleBarColor = [](int r, int g, int b) {
        JNIEnv* e = mxa::env();
        static jmethodID m = staticMethod(e, "setBarsColor", "(I)V");
        jint argb = static_cast<jint>((g_glass.load() ? 0x66000000u : 0xFF000000u) | (static_cast<unsigned>(r) << 16) | (static_cast<unsigned>(g) << 8) | static_cast<unsigned>(b));
        g_bg = static_cast<unsigned>(argb);
        e->CallStaticVoidMethod(mxa::activityClass(), m, argb);
        mxa::takeException(e);
    };
    pf.promptText = [](const std::string& title, const std::string& initial, bool multiline, std::function<void(std::string)> done) {
        int id;
        {
            std::lock_guard<std::mutex> lk(g_cbMu);
            id = g_nextId++;
            g_textCb[id] = std::move(done);
        }
        JNIEnv* e = mxa::env();
        static jmethodID m = staticMethod(e, "promptText", "(ILjava/lang/String;Ljava/lang/String;Z)V");
        jstring t = mxa::jstr(e, title), i = mxa::jstr(e, initial);
        e->CallStaticVoidMethod(mxa::activityClass(), m, id, t, i, static_cast<jboolean>(multiline));
        e->DeleteLocalRef(t);
        e->DeleteLocalRef(i);
        mxa::takeException(e);
    };
    pf.promptPassword = [](const std::string& title, std::function<void(std::string)> done) {
        int id;
        {
            std::lock_guard<std::mutex> lk(g_cbMu);
            id = g_nextId++;
            g_textCb[id] = std::move(done);
        }
        JNIEnv* e = mxa::env();
        static jmethodID m = staticMethod(e, "promptPassword", "(ILjava/lang/String;)V");
        jstring t = mxa::jstr(e, title);
        e->CallStaticVoidMethod(mxa::activityClass(), m, id, t);
        e->DeleteLocalRef(t);
        mxa::takeException(e);
    };
    pf.pickAsync = [](const std::string& kind, std::function<void(std::vector<std::string>)> done) {
        int id;
        {
            std::lock_guard<std::mutex> lk(g_cbMu);
            id = g_nextId++;
            g_pickCb[id] = std::move(done);
        }
        JNIEnv* e = mxa::env();
        static jmethodID m = staticMethod(e, "pick", "(ILjava/lang/String;)V");
        jstring k = mxa::jstr(e, kind);
        e->CallStaticVoidMethod(mxa::activityClass(), m, id, k);
        e->DeleteLocalRef(k);
        mxa::takeException(e);
    };
    pf.pickFolder = [](std::function<void(std::string)> done) {
        int id;
        {
            std::lock_guard<std::mutex> lk(g_cbMu);
            id = g_nextId++;
            g_pickCb[id] = [done](std::vector<std::string> p) { done(p.empty() ? std::string() : p[0]); };
        }
        JNIEnv* e = mxa::env();
        static jmethodID m = staticMethod(e, "pickFolder", "(I)V");
        e->CallStaticVoidMethod(mxa::activityClass(), m, id);
        mxa::takeException(e);
    };
    pf.listFolder = [](const std::string& dir) {
        std::vector<std::string> out;
        JNIEnv* e = mxa::env();
        static jmethodID m = staticMethod(e, "listFolder", "(Ljava/lang/String;)[Ljava/lang/String;");
        jstring d = mxa::jstr(e, dir);
        auto arr = static_cast<jobjectArray>(e->CallStaticObjectMethod(mxa::activityClass(), m, d));
        mxa::takeException(e);
        for (jsize i = 0; arr && i < e->GetArrayLength(arr); ++i) {
            auto s = static_cast<jstring>(e->GetObjectArrayElement(arr, i));
            out.push_back(mxa::str(e, s));
            e->DeleteLocalRef(s);
        }
        if (arr) e->DeleteLocalRef(arr);
        e->DeleteLocalRef(d);
        return out;
    };
    pf.setGlass = [](bool on) { g_glass = on; };
    pf.saveImage = [publish = &pf.publishFile](const std::string& path) { return (*publish)(path, "image"); };
    pf.openUrl = [](const std::string& url) {
        JNIEnv* e = mxa::env();
        static jmethodID m = staticMethod(e, "openUrl", "(Ljava/lang/String;)V");
        jstring u = mxa::jstr(e, url);
        e->CallStaticVoidMethod(mxa::activityClass(), m, u);
        e->DeleteLocalRef(u);
        mxa::takeException(e);
    };
    pf.updateAsset = "Mixtape.apk";
    pf.installUpdate = [](const std::string& path) -> std::string {
        JNIEnv* e = mxa::env();
        static jmethodID m = staticMethod(e, "installApk", "(Ljava/lang/String;)Ljava/lang/String;");
        jstring p = mxa::jstr(e, path);
        auto r = static_cast<jstring>(e->CallStaticObjectMethod(mxa::activityClass(), m, p));
        const std::string ex = mxa::takeException(e);
        std::string out = ex.empty() ? mxa::str(e, r) : std::string("Не удалось запустить обновление");
        e->DeleteLocalRef(p);
        if (r) e->DeleteLocalRef(r);
        return out;
    };
    // Песни YouTube Music целиком через yt-dlp, вшитый в приложение (YtDlp.java). Блокирует рабочий поток, пока
    // идёт загрузка; отмену передаёт во второй поток-наблюдатель. Любая неудача — исключение, и тогда Net::fetchAudio
    // использует прежний путь.
    pf.ytDlpFetch = [](const std::string& id, const mx::ProgressFn&, const std::atomic<bool>* cancel) -> mx::AudioBlob {
        static std::atomic<int> seq{0};
        const std::string proc = "mx" + std::to_string(++seq);
        std::atomic<bool> done{false};
        std::thread watcher([&] {
            while (!done.load()) {
                if (cancel && cancel->load()) {
                    JNIEnv* ce = mxa::env();
                    static jmethodID mc = staticMethod(ce, "ytCancel", "(Ljava/lang/String;)V");
                    jstring jp = mxa::jstr(ce, proc);
                    ce->CallStaticVoidMethod(mxa::activityClass(), mc, jp);
                    ce->DeleteLocalRef(jp);
                    mxa::takeException(ce);
                    break;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(120));
            }
        });
        std::string res;
        {
            JNIEnv* e = mxa::env();
            static jmethodID m = staticMethod(e, "ytFetch", "(Ljava/lang/String;Ljava/lang/String;)Ljava/lang/String;");
            jstring ji = mxa::jstr(e, id), jp = mxa::jstr(e, proc);
            auto r = static_cast<jstring>(e->CallStaticObjectMethod(mxa::activityClass(), m, ji, jp));
            std::string ex = mxa::takeException(e);
            res = ex.empty() ? mxa::str(e, r) : "ERR:" + ex;
            e->DeleteLocalRef(ji);
            e->DeleteLocalRef(jp);
            if (r) e->DeleteLocalRef(r);
        }
        done = true;
        watcher.join();
        if (res.empty() || res.rfind("ERR:", 0) == 0) throw std::runtime_error("yt-dlp: " + (res.size() > 4 ? res.substr(4, 300) : std::string("нет ответа")));
        mx::AudioBlob b;
        {
            std::ifstream f(res, std::ios::binary);
            b.bytes.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
        }
        std::remove(res.c_str());
        if (b.bytes.size() < 2000) throw std::runtime_error("yt-dlp вернул пустой файл");
        size_t dot = res.find_last_of('.');
        b.ext = dot == std::string::npos ? "m4a" : res.substr(dot + 1);
        for (auto& ch : b.ext) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        b.mime = b.ext == "m4a" || b.ext == "mp4" ? "audio/mp4" : b.ext == "webm" ? "audio/webm" : b.ext == "opus" || b.ext == "ogg" ? "audio/ogg" : "audio/mpeg";
        return b;
    };
    pf.publishFile = [](const std::string& path, const std::string& kind) {
        JNIEnv* e = mxa::env();
        static jmethodID m = staticMethod(e, "publish", "(Ljava/lang/String;Ljava/lang/String;)Ljava/lang/String;");
        jstring p = mxa::jstr(e, path), k = mxa::jstr(e, kind);
        auto r = static_cast<jstring>(e->CallStaticObjectMethod(mxa::activityClass(), m, p, k));
        std::string out = mxa::takeException(e).empty() ? mxa::str(e, r) : std::string();
        e->DeleteLocalRef(p);
        e->DeleteLocalRef(k);
        if (r) e->DeleteLocalRef(r);
        return out;
    };
    pf.takeShared = [] {
        JNIEnv* e = mxa::env();
        static jmethodID m = staticMethod(e, "takeShared", "()Ljava/lang/String;");
        jstring s = static_cast<jstring>(e->CallStaticObjectMethod(mxa::activityClass(), m));
        mxa::takeException(e);
        std::string out;
        if (s) {
            const char* c = e->GetStringUTFChars(s, nullptr);
            if (c) { out = c; e->ReleaseStringUTFChars(s, c); }
            e->DeleteLocalRef(s);
        }
        return out;
    };
    pf.nowPlaying = [](bool playing, const std::string& title, const std::string& artist, const std::string& cover) {
        JNIEnv* e = mxa::env();
        static jmethodID m = staticMethod(e, "nowPlaying", "(ZLjava/lang/String;Ljava/lang/String;Ljava/lang/String;)V");
        jstring t = mxa::jstr(e, title), a = mxa::jstr(e, artist), c = mxa::jstr(e, cover);
        e->CallStaticVoidMethod(mxa::activityClass(), m, static_cast<jboolean>(playing), t, a, c);
        e->DeleteLocalRef(t);
        e->DeleteLocalRef(a);
        e->DeleteLocalRef(c);
        mxa::takeException(e);
    };
    return pf;
}

}  // namespace

void android_main(android_app* app) {
    g_and = app;
    app->onAppCmd = onCmd;
    app->onInputEvent = onInput;
    if (app->config) g_density = std::max(1.f, static_cast<float>(AConfiguration_getDensity(app->config)) / 160.f);

    mxa::jniInit(app->activity->vm, app->activity->clazz);
    registerNatives(mxa::env());

    if (!eglInit()) { LOGI("EGL не запустился"); return; }

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.ConfigInputTrickleEventQueue = true;
    ImGui::StyleColorsDark();
    // Шрифты пекутся под плотность экрана: обычный текст ~14 точек, крупный ~30, образцы в настройках ~22.
    const std::string dataDir = app->activity->internalDataPath ? app->activity->internalDataPath : ".";
    const mx::ui::FontRead readFont = [dataDir](mx::ui::FontSource src, const std::string& file) { return androidFontFile(dataDir, src, file); };
    const mx::ui::FontSizes fontSizes{std::min(14.f * g_density, 40.f), std::min(30.f * g_density, 90.f), std::min(22.f * g_density, 66.f)};
    mx::ui::FontChoice fontNow;  // сохранённый выбор подхватится в первом кадре, когда будет готова библиотека
    mx::ui::Fonts fonts = mx::ui::buildFonts(io, fontNow, readFont, fontSizes);
    ImGui_ImplOpenGL3_Init("#version 300 es");

    mx::App mxApp(app->activity->internalDataPath ? app->activity->internalDataPath : ".", makePlatform());
    g_mx = &mxApp;
    std::string err;
    if (!mxApp.init(&err)) LOGI("init: %s", err.c_str());
    GlGfx gfx;
    mx::ui::Ui ui(mxApp, gfx, fonts);
    auto fontChoice = [&mxApp] {
        mx::ui::FontChoice c;
        c.id = mxApp.lib.getStr("font", "default");
        c.titlesOnly = mxApp.lib.getBool("fontTitles", false);
        c.rev = static_cast<int>(mxApp.lib.getNum("fontRev", 0));
        return c;
    };
    g_ui = &ui;
    ui.init();

    auto last = std::chrono::steady_clock::now();
    while (true) {
        int events = 0;
        android_poll_source* src = nullptr;
        // без окна (экран выключен, приложение свёрнуто) рисовать нечего: просыпаемся редко, музыка играет сама
        int timeout = g_win != EGL_NO_SURFACE ? 0 : 100;
        while (ALooper_pollOnce(timeout, nullptr, &events, reinterpret_cast<void**>(&src)) >= 0) {
            if (src) src->process(app, src);
            if (app->destroyRequested) {
                g_ui = nullptr;
                mxApp.shutdown();
                g_mx = nullptr;
                ImGui_ImplOpenGL3_Shutdown();
                ImGui::DestroyContext();
                return;
            }
            timeout = 0;
        }

        auto now = std::chrono::steady_clock::now();
        float dt = std::chrono::duration<float>(now - last).count();
        last = now;

        if (g_win == EGL_NO_SURFACE || !app->window) {
            mxApp.frame();
            continue;
        }

        const float s = g_density * static_cast<float>(std::clamp(mxApp.lib.getNum("uiScale", 1.0), 0.75, 2.0));
        int pw = ANativeWindow_getWidth(app->window), ph = ANativeWindow_getHeight(app->window);
        // видимая часть (без системных полос); пока система её не сообщила — всё окно
        ARect r = g_rect;
        if (r.right <= r.left || r.bottom <= r.top || r.right > pw || r.bottom > ph) r = ARect{0, 0, pw, ph};
        const float ox = static_cast<float>(r.left), oy = static_cast<float>(r.top);
        g_offX = ox;
        g_offY = oy;
        io.DisplaySize = ImVec2(static_cast<float>(r.right - r.left) / s, static_cast<float>(r.bottom - r.top) / s);
        io.DeltaTime = std::max(dt, 1.f / 1000.f);
        feedTouch(io);

        // сменили шрифт: пересобираем атлас между кадрами, OpenGL заново создаст его текстуру
        const mx::ui::FontChoice fontWant = fontChoice();
        if (fontWant != fontNow) {
            fontNow = fontWant;
            ImGui_ImplOpenGL3_DestroyDeviceObjects();
            fonts = mx::ui::buildFonts(io, fontNow, readFont, fontSizes);
            ui.setFonts(fonts);
        }
        ImGui_ImplOpenGL3_NewFrame();
        ImGui::NewFrame();
        mxApp.frame();
        ui.frame(dt, io.DisplaySize);
        ImGui::Render();

        // интерфейс считается в «точках», а рисуется в пикселях экрана
        ImDrawData* dd = ImGui::GetDrawData();
        for (ImDrawList* l : dd->CmdLists) {
            for (ImDrawVert& v : l->VtxBuffer) { v.pos.x = v.pos.x * s + ox; v.pos.y = v.pos.y * s + oy; }
            for (ImDrawCmd& c : l->CmdBuffer) {
                c.ClipRect.x = c.ClipRect.x * s + ox; c.ClipRect.y = c.ClipRect.y * s + oy;
                c.ClipRect.z = c.ClipRect.z * s + ox; c.ClipRect.w = c.ClipRect.w * s + oy;
            }
        }
        dd->DisplaySize = ImVec2(static_cast<float>(pw), static_cast<float>(ph));

        glViewport(0, 0, pw, ph);
        unsigned bg = g_bg.load();  // под системными полосами — цвет фона темы
        if (g_glass.load()) glClearColor(0.f, 0.f, 0.f, 0.f);
        else glClearColor(static_cast<float>((bg >> 16) & 0xFF) / 255.f, static_cast<float>((bg >> 8) & 0xFF) / 255.f,
                          static_cast<float>(bg & 0xFF) / 255.f, 1.f);
        glClear(GL_COLOR_BUFFER_BIT);
        ImGui_ImplOpenGL3_RenderDrawData(dd);
        ImVec4 shot;
        if (ui.takeCapture(shot)) {  // картинка «Итоги месяца»: читаем кусок готового кадра (строки снизу вверх)
            const int x0 = std::max(0, static_cast<int>(shot.x * s + ox)), y0 = std::max(0, static_cast<int>(shot.y * s + oy));
            const int cw = std::min(pw, static_cast<int>(shot.z * s + ox)) - x0, ch = std::min(ph, static_cast<int>(shot.w * s + oy)) - y0;
            if (cw > 0 && ch > 0) {
                std::vector<unsigned char> px(static_cast<std::size_t>(cw) * ch * 4), flip(px.size());
                glReadPixels(x0, ph - y0 - ch, cw, ch, GL_RGBA, GL_UNSIGNED_BYTE, px.data());
                for (int row = 0; row < ch; ++row)
                    std::memcpy(&flip[static_cast<std::size_t>(row) * cw * 4], &px[static_cast<std::size_t>(ch - 1 - row) * cw * 4], static_cast<std::size_t>(cw) * 4);
                ui.captured(std::move(flip), cw, ch);
            }
        }
        eglSwapBuffers(g_dpy, g_win);
    }
}
