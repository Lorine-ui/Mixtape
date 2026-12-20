// Mixtape для Windows: окно Win32, DirectX 11, Dear ImGui. Весь остальной код платформонезависим.
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <commdlg.h>
#include <d3d11.h>
#include <dwmapi.h>
#include <dxgi.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <wininet.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <ctime>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <vector>

#include <filesystem>

#include "app.hpp"
#include "version.hpp"
#include "i18n.hpp"
#include "discord_config.hpp"
#include "discord_win32.hpp"
#include "ui/imgui_inc.hpp"  // до backends: включает операторы ImVec2
#include "backends/imgui_impl_dx11.h"
#include "backends/imgui_impl_win32.h"
#include "imgui.h"
#include "imgui_internal.h"  // очередь событий ввода — для масштаба интерфейса
#include "ui/fontset.hpp"
#include "ui/ui.hpp"

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

namespace {

constexpr int kResTeto = 101;
constexpr int kHotkeyBase = 0x4D58;  // «MX»

std::string toUtf8(const wchar_t* w, int n = -1) {
    if (!w) return {};
    int len = WideCharToMultiByte(CP_UTF8, 0, w, n, nullptr, 0, nullptr, nullptr);
    if (len <= 0) return {};
    std::string s(static_cast<size_t>(len), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w, n, s.data(), len, nullptr, nullptr);
    if (n == -1 && !s.empty() && s.back() == '\0') s.pop_back();
    return s;
}
std::wstring toWide(const std::string& s) {
    int len = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
    if (len <= 0) return {};
    std::wstring w(static_cast<size_t>(len), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, w.data(), len);
    w.pop_back();
    return w;
}

// ---------- DirectX 11 ----------
struct Dx {
    ID3D11Device* dev = nullptr;
    ID3D11DeviceContext* ctx = nullptr;
    IDXGISwapChain* sc = nullptr;
    ID3D11RenderTargetView* rtv = nullptr;

    bool init(HWND hwnd) {
        DXGI_SWAP_CHAIN_DESC d{};
        d.BufferCount = 2;
        d.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        d.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        d.OutputWindow = hwnd;
        d.SampleDesc.Count = 1;
        d.Windowed = TRUE;
        d.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
        D3D_FEATURE_LEVEL lv;
        const D3D_FEATURE_LEVEL want[] = {D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_0};
        HRESULT hr = D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, want, 2, D3D11_SDK_VERSION, &d, &sc, &dev, &lv, &ctx);
        if (FAILED(hr)) hr = D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, want, 2, D3D11_SDK_VERSION, &d, &sc, &dev, &lv, &ctx);
        if (FAILED(hr)) return false;
        makeTarget();
        return true;
    }
    void makeTarget() {
        ID3D11Texture2D* back = nullptr;
        sc->GetBuffer(0, IID_PPV_ARGS(&back));
        if (back) { dev->CreateRenderTargetView(back, nullptr, &rtv); back->Release(); }
    }
    void dropTarget() { if (rtv) { rtv->Release(); rtv = nullptr; } }
    void resize(UINT w, UINT h) {
        if (!sc || w == 0 || h == 0) return;
        dropTarget();
        sc->ResizeBuffers(0, w, h, DXGI_FORMAT_UNKNOWN, 0);
        makeTarget();
    }
};

class DxGfx : public mx::ui::Gfx {
public:
    explicit DxGfx(Dx& dx) : dx_(dx) {}
    ImTextureID create(const unsigned char* rgba, int w, int h) override {
        D3D11_TEXTURE2D_DESC td{};
        td.Width = static_cast<UINT>(w);
        td.Height = static_cast<UINT>(h);
        td.MipLevels = 1;
        td.ArraySize = 1;
        td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        D3D11_SUBRESOURCE_DATA sd{};
        sd.pSysMem = rgba;
        sd.SysMemPitch = static_cast<UINT>(w) * 4;
        ID3D11Texture2D* tex = nullptr;
        if (FAILED(dx_.dev->CreateTexture2D(&td, &sd, &tex)) || !tex) return 0;
        ID3D11ShaderResourceView* srv = nullptr;
        D3D11_SHADER_RESOURCE_VIEW_DESC vd{};
        vd.Format = td.Format;
        vd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
        vd.Texture2D.MipLevels = 1;
        dx_.dev->CreateShaderResourceView(tex, &vd, &srv);
        tex->Release();
        return reinterpret_cast<ImTextureID>(srv);
    }
    void destroy(ImTextureID id) override {
        if (id) reinterpret_cast<ID3D11ShaderResourceView*>(id)->Release();
    }

private:
    Dx& dx_;
};

// ---------- глобальное состояние окна ----------
Dx g_dx;
mx::App* g_app = nullptr;
mx::ui::Ui* g_ui = nullptr;
bool g_minimized = false;
bool g_mini = false, g_hidden = false;  // мини-окно; спрятано к часам
bool g_sizing = false;                  // окно сейчас тянут или двигают мышью
std::function<void()> g_render;         // нарисовать кадр, пока Windows держит основной цикл

// ---------- заголовок окна в цвет приложения (вместо белой полосы Windows) ----------
// Windows 10 20H1+: тёмный режим заголовка; Windows 11: ещё и точный цвет фона, текста и рамки.
// Значения атрибутов заданы числами: в старых SDK этих констант нет. На старых системах вызовы просто не срабатывают.
bool g_glass = false;  // прозрачный фон окна

// «Матовое стекло»: рамка растягивается на всё окно, и Windows показывает позади него размытый рабочий стол.
void setGlass(HWND hwnd, bool on) {
    g_glass = on;
    const MARGINS m = on ? MARGINS{-1, -1, -1, -1} : MARGINS{0, 0, 0, 0};
    DwmExtendFrameIntoClientArea(hwnd, &m);
    const int backdrop = on ? 3 : 1;  // DWMSBT_TRANSIENTWINDOW (акрил) или DWMSBT_NONE
    if (FAILED(DwmSetWindowAttribute(hwnd, 38 /*DWMWA_SYSTEMBACKDROP_TYPE*/, &backdrop, sizeof backdrop))) {
        // Windows 10: размытия нет, но окно всё равно становится прозрачным
        HRGN none = CreateRectRgn(0, 0, -1, -1);
        DWM_BLURBEHIND bb{DWM_BB_ENABLE | DWM_BB_BLURREGION, on ? TRUE : FALSE, none, FALSE};
        DwmEnableBlurBehindWindow(hwnd, &bb);
        DeleteObject(none);
    }
}

void setTitleBarColor(HWND hwnd, int r, int g, int b) {
    const bool light = r + g + b > 384;
    const BOOL dark = light ? FALSE : TRUE;
    DwmSetWindowAttribute(hwnd, 20 /*DWMWA_USE_IMMERSIVE_DARK_MODE*/, &dark, sizeof dark);
    // на стекле заголовок не красим — он такой же прозрачный, как и окно
    const COLORREF caption = g_glass ? 0xFFFFFFFFu /*DWMWA_COLOR_DEFAULT*/ : RGB(r, g, b);
    const COLORREF text = light ? RGB(24, 22, 30) : RGB(235, 232, 245);
    const COLORREF border = RGB(r + (255 - r) / 8, g + (255 - g) / 8, b + (255 - b) / 8);
    DwmSetWindowAttribute(hwnd, 35 /*DWMWA_CAPTION_COLOR*/, &caption, sizeof caption);
    DwmSetWindowAttribute(hwnd, 36 /*DWMWA_TEXT_COLOR*/, &text, sizeof text);
    DwmSetWindowAttribute(hwnd, 34 /*DWMWA_BORDER_COLOR*/, &border, sizeof border);
}

// Кусок готового кадра (в пикселях) — для картинки «Итоги месяца».
void grab(ImVec4 r) {
    ID3D11Texture2D* back = nullptr;
    if (FAILED(g_dx.sc->GetBuffer(0, __uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&back)))) return;
    D3D11_TEXTURE2D_DESC d{};
    back->GetDesc(&d);
    const UINT x0 = static_cast<UINT>(std::max(0.f, r.x)), y0 = static_cast<UINT>(std::max(0.f, r.y));
    const UINT x1 = std::min(d.Width, static_cast<UINT>(std::max(0.f, r.z))), y1 = std::min(d.Height, static_cast<UINT>(std::max(0.f, r.w)));
    d.Usage = D3D11_USAGE_STAGING;
    d.BindFlags = 0;
    d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    d.MiscFlags = 0;
    ID3D11Texture2D* st = nullptr;
    if (x1 > x0 && y1 > y0 && SUCCEEDED(g_dx.dev->CreateTexture2D(&d, nullptr, &st))) {
        g_dx.ctx->CopyResource(st, back);
        D3D11_MAPPED_SUBRESOURCE m{};
        if (SUCCEEDED(g_dx.ctx->Map(st, 0, D3D11_MAP_READ, 0, &m))) {
            const int w = static_cast<int>(x1 - x0), h = static_cast<int>(y1 - y0);
            std::vector<unsigned char> px(static_cast<std::size_t>(w) * h * 4);
            for (int y = 0; y < h; ++y)
                std::memcpy(&px[static_cast<std::size_t>(y) * w * 4], static_cast<const unsigned char*>(m.pData) + (y0 + y) * m.RowPitch + x0 * 4, static_cast<std::size_t>(w) * 4);
            g_dx.ctx->Unmap(st, 0);
            g_ui->captured(std::move(px), w, h);
        }
        st->Release();
    }
    back->Release();
}

// Картинку — в «Изображения\\Mixtape».
std::string saveImage(const std::string& path) {
    PWSTR dir = nullptr;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_Pictures, 0, nullptr, &dir))) return {};
    const std::filesystem::path out = std::filesystem::path(dir) / L"Mixtape";
    CoTaskMemFree(dir);
    std::error_code ec;
    std::filesystem::create_directories(out, ec);
    const std::filesystem::path src = std::filesystem::u8path(path);
    const std::filesystem::path dst = out / src.filename();
    std::filesystem::copy_file(src, dst, std::filesystem::copy_options::overwrite_existing, ec);
    return ec ? std::string() : dst.u8string();
}

// ---------- полноэкранный режим: окно без рамки поверх всего монитора ----------
bool g_fullscreen = false;
WINDOWPLACEMENT g_prevPlacement{sizeof(WINDOWPLACEMENT)};

void setFullscreen(HWND hwnd, bool on) {
    if (on && g_mini) return;  // мини-окно на весь экран не разворачиваем
    if (on == g_fullscreen) return;
    DWORD style = static_cast<DWORD>(GetWindowLongPtrW(hwnd, GWL_STYLE));
    if (on) {
        MONITORINFO mi{sizeof(mi)};
        if (!GetWindowPlacement(hwnd, &g_prevPlacement) || !GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &mi)) return;
        SetWindowLongPtrW(hwnd, GWL_STYLE, (style & ~WS_OVERLAPPEDWINDOW) | WS_POPUP);
        SetWindowPos(hwnd, HWND_TOP, mi.rcMonitor.left, mi.rcMonitor.top, mi.rcMonitor.right - mi.rcMonitor.left,
                     mi.rcMonitor.bottom - mi.rcMonitor.top, SWP_NOOWNERZORDER | SWP_FRAMECHANGED | SWP_SHOWWINDOW);
    } else {
        SetWindowLongPtrW(hwnd, GWL_STYLE, (style & ~WS_POPUP) | WS_OVERLAPPEDWINDOW);
        SetWindowPlacement(hwnd, &g_prevPlacement);
        SetWindowPos(hwnd, nullptr, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
    }
    g_fullscreen = on;
}

std::vector<std::string> pickFiles(HWND owner, bool multi, const wchar_t* filter, bool save, const std::wstring& defName) {
    std::vector<wchar_t> buf(32768, L'\0');
    if (save) wcsncpy_s(buf.data(), buf.size(), defName.c_str(), _TRUNCATE);
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof ofn;
    ofn.hwndOwner = owner;
    ofn.lpstrFilter = filter;
    ofn.lpstrFile = buf.data();
    ofn.nMaxFile = static_cast<DWORD>(buf.size());
    ofn.Flags = OFN_EXPLORER | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR | (save ? OFN_OVERWRITEPROMPT : OFN_FILEMUSTEXIST) | (multi ? OFN_ALLOWMULTISELECT : 0);
    bool ok = save ? GetSaveFileNameW(&ofn) : GetOpenFileNameW(&ofn);
    std::vector<std::string> out;
    if (!ok) return out;
    std::wstring first = buf.data();
    const wchar_t* p = buf.data() + first.size() + 1;
    if (*p == L'\0') { out.push_back(toUtf8(first.c_str())); return out; }  // выбран один файл
    while (*p) {  // каталог, затем имена
        std::wstring name = p;
        out.push_back(toUtf8((first + L"\\" + name).c_str()));
        p += name.size() + 1;
    }
    return out;
}

// ---------- yt-dlp (необязательно): YouTube Music играет напрямую ----------
// YouTube не отдаёт песню целиком обычным способом. Если рядом с Mixtape.exe (или в папке данных, или в PATH)
// лежит yt-dlp.exe, звук песен YouTube Music берём у него; нет файла или не вышло — работает прежний путь.
std::wstring exeDir() {
    wchar_t buf[MAX_PATH * 2];
    DWORD n = GetModuleFileNameW(nullptr, buf, MAX_PATH * 2);
    std::wstring p(buf, n);
    size_t k = p.find_last_of(L"\\/");
    return k == std::wstring::npos ? std::wstring() : p.substr(0, k);
}

bool plainFile(const std::wstring& p) {
    DWORD a = GetFileAttributesW(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

std::wstring onPath(const wchar_t* name) {
    wchar_t buf[MAX_PATH * 2];
    DWORD n = SearchPathW(nullptr, name, nullptr, MAX_PATH * 2, buf, nullptr);
    return n > 0 && n < MAX_PATH * 2 ? std::wstring(buf, n) : std::wstring();
}

constexpr int kResYtDlp = 102;

// Копия yt-dlp, вшитая в Mixtape.exe (если exe собран с ней).
bool embeddedYtDlp(const void*& data, size_t& size) {
    HMODULE mod = GetModuleHandleW(nullptr);
    HRSRC r = FindResourceW(mod, MAKEINTRESOURCEW(kResYtDlp), RT_RCDATA);
    if (!r) return false;
    HGLOBAL g = LoadResource(mod, r);
    if (!g) return false;
    data = LockResource(g);
    size = SizeofResource(mod, r);
    return data != nullptr && size > (1u << 20);
}

std::string readSmallFile(const std::wstring& path) {
    std::string s;
    FILE* f = nullptr;
    if (_wfopen_s(&f, path.c_str(), L"rb") == 0 && f) {
        char buf[64];
        size_t got = fread(buf, 1, sizeof(buf), f);
        s.assign(buf, got);
        fclose(f);
    }
    return s;
}

bool writeWholeFile(const std::wstring& path, const void* data, size_t size) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    const char* p = static_cast<const char*>(data);
    size_t left = size;
    bool ok = true;
    while (left > 0 && ok) {
        DWORD chunk = static_cast<DWORD>(std::min<size_t>(left, 1u << 20)), wrote = 0;
        ok = WriteFile(h, p, chunk, &wrote, nullptr) && wrote == chunk;
        p += wrote;
        left -= wrote;
    }
    CloseHandle(h);
    return ok;
}

// Кладёт вшитый yt-dlp в папку данных. Своим файлам не вредит: если там уже лежит чужой yt-dlp.exe
// (рядом нет записки yt-dlp.embedded), он остаётся как есть. Нашу же копию заменяем, только когда в новом
// Mixtape.exe вшита другая версия (размер отличается от записанного в записке).
void ensureEmbeddedYtDlp(const std::wstring& dest, const std::wstring& stamp) {
    const void* data = nullptr;
    size_t size = 0;
    if (!embeddedYtDlp(data, size)) return;
    const std::string want = std::to_string(size);
    const bool exists = plainFile(dest);
    const std::string have = readSmallFile(stamp);
    if (exists && (have.empty() || have == want)) return;  // чужой файл или наша актуальная копия
    std::wstring tmp = dest + L".tmp";
    if (!writeWholeFile(tmp, data, size)) {
        DeleteFileW(tmp.c_str());
        return;
    }
    if (!MoveFileExW(tmp.c_str(), dest.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        DeleteFileW(tmp.c_str());
        return;
    }
    writeWholeFile(stamp, want.data(), want.size());
}

// Порядок поиска: рядом с Mixtape.exe, затем в PATH, затем в папке данных (там же распаковывается вшитая копия).
std::wstring findYtDlp(const std::string& dataDir, bool extract = false) {
    std::wstring c = exeDir() + L"\\yt-dlp.exe";
    if (plainFile(c)) return c;
    c = onPath(L"yt-dlp.exe");
    if (!c.empty()) return c;
    const std::wstring dest = toWide(dataDir) + L"\\yt-dlp.exe";
    if (extract) ensureEmbeddedYtDlp(dest, toWide(dataDir) + L"\\yt-dlp.embedded");
    return plainFile(dest) ? dest : std::wstring();
}

bool haveYtDlp(const std::string& dataDir) {
    const void* data = nullptr;
    size_t size = 0;
    return !findYtDlp(dataDir).empty() || embeddedYtDlp(data, size);
}

// Запускает yt-dlp без окна и по ходу читает проценты из его вывода. true — завершился с кодом 0.
bool runYtDlp(const std::wstring& exe, const std::wstring& args, const std::atomic<bool>* cancel, const mx::ProgressFn& progress,
              std::string& tail) {
    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;
    HANDLE rd = nullptr, wr = nullptr;
    if (!CreatePipe(&rd, &wr, &sa, 0)) return false;
    SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
    HANDLE nul = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, nullptr);
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    si.hStdInput = nul;
    si.hStdOutput = wr;
    si.hStdError = wr;
    std::wstring cmd = L"\"" + exe + L"\" " + args;
    PROCESS_INFORMATION pi{};
    BOOL started = CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
    CloseHandle(wr);
    if (nul != INVALID_HANDLE_VALUE) CloseHandle(nul);
    if (!started) {
        CloseHandle(rd);
        tail = "не удалось запустить yt-dlp";
        return false;
    }
    std::string pending;
    auto onLine = [&](const std::string& line) {
        if (line.rfind("MXP", 0) == 0) {
            double p = std::atof(line.c_str() + 3);
            if (progress && p > 0) progress(std::min(1.0, p / 100.0));
        } else if (!line.empty()) {
            tail += line + "\n";
            if (tail.size() > 600) tail.erase(0, tail.size() - 600);
        }
    };
    auto drain = [&] {
        DWORD avail = 0;
        while (PeekNamedPipe(rd, nullptr, 0, nullptr, &avail, nullptr) && avail > 0) {
            char buf[2048];
            DWORD got = 0;
            if (!ReadFile(rd, buf, std::min<DWORD>(avail, sizeof(buf)), &got, nullptr) || got == 0) break;
            pending.append(buf, got);
            size_t k;
            while ((k = pending.find_first_of("\r\n")) != std::string::npos) {
                onLine(pending.substr(0, k));
                pending.erase(0, k + 1);
            }
        }
    };
    const auto t0 = std::chrono::steady_clock::now();
    bool aborted = false;
    for (;;) {
        drain();
        if (WaitForSingleObject(pi.hProcess, 80) == WAIT_OBJECT_0) {
            drain();
            break;
        }
        if ((cancel && cancel->load()) || std::chrono::steady_clock::now() - t0 > std::chrono::minutes(8)) {
            TerminateProcess(pi.hProcess, 1);
            WaitForSingleObject(pi.hProcess, 2000);
            aborted = true;
            break;
        }
    }
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    CloseHandle(rd);
    return !aborted && code == 0;
}

mx::AudioBlob ytDlpFetch(const std::string& dataDir, const std::string& videoId, const mx::ProgressFn& progress,
                         const std::atomic<bool>* cancel) {
    bool idOk = !videoId.empty() && videoId.size() <= 24;
    for (char ch : videoId)
        if (!(std::isalnum(static_cast<unsigned char>(ch)) || ch == '_' || ch == '-')) idOk = false;
    if (!idOk) throw std::runtime_error("Некорректный id видео");
    std::wstring exe = findYtDlp(dataDir, true);
    if (exe.empty()) throw std::runtime_error("yt-dlp не найден");

    wchar_t tmpDir[MAX_PATH];
    GetTempPathW(MAX_PATH, tmpDir);
    std::wstring dir = std::wstring(tmpDir) + L"MixtapeYtDlp";
    CreateDirectoryW(dir.c_str(), nullptr);
    std::wstring base = dir + L"\\yt_" + toWide(videoId) + L"_" + std::to_wstring(GetTickCount64());

    auto firstOutput = [&]() -> std::wstring {
        WIN32_FIND_DATAW fd;
        HANDLE h = FindFirstFileW((base + L".*").c_str(), &fd);
        if (h == INVALID_HANDLE_VALUE) return {};
        std::wstring r;
        do {
            std::wstring nm = fd.cFileName;
            bool partial = nm.size() > 5 && (nm.substr(nm.size() - 5) == L".part" || nm.substr(nm.size() - 5) == L".ytdl");
            if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && !partial) {
                r = dir + L"\\" + nm;
                break;
            }
        } while (FindNextFileW(h, &fd));
        FindClose(h);
        return r;
    };
    auto cleanup = [&] {
        WIN32_FIND_DATAW fd;
        HANDLE h = FindFirstFileW((base + L".*").c_str(), &fd);
        if (h == INVALID_HANDLE_VALUE) return;
        do {
            DeleteFileW((dir + L"\\" + fd.cFileName).c_str());
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    };

    const std::wstring common =
        L"-f \"bestaudio[ext=m4a]/bestaudio[acodec^=mp4a]/bestaudio\" --no-playlist --no-warnings --no-part --no-mtime --newline "
        L"--progress-template \"download:MXP %(progress._percent_str)s\" -o \"" +
        base + L".%(ext)s\" \"https://www.youtube.com/watch?v=" + toWide(videoId) + L"\"";
    // Свежему yt-dlp нужен JavaScript-движок для YouTube: если есть Node, а Deno нет, подсказываем ему Node.
    // Если эта настройка не подошла (старая версия yt-dlp), второй попыткой запускаем без неё.
    std::vector<std::wstring> attempts;
    if (!onPath(L"node.exe").empty() && onPath(L"deno.exe").empty()) attempts.push_back(L"--js-runtimes node " + common);
    attempts.push_back(common);

    std::string tail;
    for (const auto& a : attempts) {
        tail.clear();
        bool ok = runYtDlp(exe, a, cancel, progress, tail);
        if (cancel && cancel->load()) {
            cleanup();
            throw std::runtime_error("Загрузка отменена");
        }
        std::wstring out = ok ? firstOutput() : std::wstring();
        if (out.empty()) {
            cleanup();
            continue;
        }
        mx::AudioBlob b;
        FILE* f = nullptr;
        if (_wfopen_s(&f, out.c_str(), L"rb") == 0 && f) {
            char buf[1 << 16];
            size_t got;
            while ((got = fread(buf, 1, sizeof(buf), f)) > 0) b.bytes.append(buf, got);
            fclose(f);
        }
        size_t dot = out.find_last_of(L'.');
        std::string ext = dot == std::wstring::npos ? "m4a" : toUtf8(out.substr(dot + 1).c_str());
        for (auto& ch : ext) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        cleanup();
        if (b.bytes.size() < 2000) {
            tail = "yt-dlp вернул пустой файл";
            continue;
        }
        b.ext = ext;
        b.mime = ext == "m4a" || ext == "mp4" ? "audio/mp4" : ext == "webm" ? "audio/webm" : ext == "opus" || ext == "ogg" ? "audio/ogg" : ext == "wav" ? "audio/wav" : "audio/mpeg";
        return b;
    }
    throw std::runtime_error("yt-dlp: " + (tail.empty() ? std::string("не получилось") : tail));
}

// ---------- Discord: «Слушает Mixtape», название и минута ----------
// Показываем статус, только пока песня играет; на паузе и когда ничего не играет он убирается. Время начала считается
// от текущей позиции, поэтому Discord сам рисует полосу и бежит минута. Перемотка (начало сдвинулось больше, чем на 2 секунды)
// и новая песня отправляются заново, но не чаще раза в полторы секунды: у Discord есть лимит на частоту обновлений.
struct PresenceTracker {
    std::string id;
    long long start = 0;
    double lastSend = -100;
    bool active = false;
};

void updateDiscord(mx::DiscordPresence* d, mx::App& app, PresenceTracker& st) {
    if (!d) return;
    if (!(app.lib.getBool("discord", true) && app.cur && app.isPlaying())) {
        if (st.active) {
            d->clear();
            st.active = false;
            st.id.clear();
        }
        return;
    }
    const mx::Track& t = *app.cur;
    const long long start = static_cast<long long>(std::time(nullptr)) - static_cast<long long>(app.position());
    const double now = app.now();
    if (st.active && st.id == t.id && (std::llabs(start - st.start) <= 2 || now - st.lastSend < 1.5)) return;
    mx::DiscordActivity a;
    a.title = t.title;
    a.artist = t.artist.empty() ? std::string(mx::sourceLabel(t.source)) : t.artist;
    a.coverUrl = t.cover;
    a.startSec = start;
    const double len = app.visibleLength();
    a.endSec = len > 0 ? start + static_cast<long long>(len) : 0;
    a.buttonLabel = mx::kDiscordButtonLabel;
    a.buttonUrl = mx::kDiscordButtonUrl;
    d->set(a);
    st.active = true;
    st.id = t.id;
    st.start = start;
    st.lastSend = now;
}

// ---------- мини-окно поверх всех ----------
WINDOWPLACEMENT g_beforeMini{sizeof(WINDOWPLACEMENT)};

void setMiniWindow(HWND hwnd, bool on) {
    if (on == g_mini) return;
    if (on) {
        setFullscreen(hwnd, false);
        GetWindowPlacement(hwnd, &g_beforeMini);
        if (IsZoomed(hwnd)) ShowWindow(hwnd, SW_RESTORE);
        g_mini = true;
        const float s = g_app ? std::clamp(static_cast<float>(g_app->lib.getNum("uiScale", 1.0)), 0.75f, 2.f) : 1.f;
        const DWORD style = static_cast<DWORD>(GetWindowLongPtrW(hwnd, GWL_STYLE)) & ~WS_MAXIMIZEBOX;
        SetWindowLongPtrW(hwnd, GWL_STYLE, style);
        const double mw = g_app ? std::clamp(g_app->lib.getNum("miniW", 380), 300.0, 1200.0) : 380.0;
        const double mh = g_app ? std::clamp(g_app->lib.getNum("miniH", 330), 150.0, 1200.0) : 330.0;
        RECT r{0, 0, static_cast<LONG>(mw * s), static_cast<LONG>(mh * s)}, work{};
        AdjustWindowRect(&r, style, FALSE);
        SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
        const int w = r.right - r.left, h = r.bottom - r.top;
        SetWindowPos(hwnd, HWND_TOPMOST, work.right - w - 16, work.bottom - h - 16, w, h, SWP_FRAMECHANGED);
    } else {
        g_mini = false;
        SetWindowLongPtrW(hwnd, GWL_STYLE, GetWindowLongPtrW(hwnd, GWL_STYLE) | WS_MAXIMIZEBOX);
        SetWindowPos(hwnd, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_FRAMECHANGED);
        SetWindowPlacement(hwnd, &g_beforeMini);
    }
}

float miniScale() { return g_app ? std::clamp(static_cast<float>(g_app->lib.getNum("uiScale", 1.0)), 0.75f, 2.f) : 1.f; }

// сделать мини-окно не ниже высоты (в точках), оставив на месте нижний край
void growMini(HWND hwnd, int height) {
    if (!g_mini || IsIconic(hwnd)) return;
    RECT win{}, client{};
    GetWindowRect(hwnd, &win);
    GetClientRect(hwnd, &client);
    const int add = static_cast<int>(height * miniScale()) - client.bottom;
    if (add <= 0) return;
    const int top = std::max(0L, win.top - add);
    SetWindowPos(hwnd, nullptr, win.left, top, win.right - win.left, win.bottom - win.top + add, SWP_NOZORDER | SWP_NOACTIVATE);
}

// ---------- значок возле часов ----------
constexpr UINT kTrayMsg = WM_APP + 1, kShowMsg = WM_APP + 2;

NOTIFYICONDATAW trayData(HWND hwnd) {
    NOTIFYICONDATAW n{};
    n.cbSize = sizeof n;
    n.hWnd = hwnd;
    n.uID = 1;
    return n;
}

bool addTray(HWND hwnd, bool hint) {
    NOTIFYICONDATAW n = trayData(hwnd);
    n.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    n.uCallbackMessage = kTrayMsg;
    n.hIcon = LoadIconW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(1));
    lstrcpynW(n.szTip, L"Mixtape", 128);
    if (!Shell_NotifyIconW(NIM_ADD, &n)) return false;
    static bool told = false;
    if (hint && !told) {
        told = true;
        n.uFlags = NIF_INFO;
        lstrcpynW(n.szInfoTitle, L"Mixtape", 64);
        lstrcpynW(n.szInfo, toWide(mx::ui::tr("Музыка играет здесь. Выход — правой кнопкой по значку.")).c_str(), 256);
        Shell_NotifyIconW(NIM_MODIFY, &n);
    }
    return true;
}

void removeTray(HWND hwnd) {
    NOTIFYICONDATAW n = trayData(hwnd);
    Shell_NotifyIconW(NIM_DELETE, &n);
}

void showAgain(HWND hwnd) {
    if (g_hidden) { g_hidden = false; removeTray(hwnd); ShowWindow(hwnd, SW_SHOW); }
    if (IsIconic(hwnd)) ShowWindow(hwnd, SW_RESTORE);
    SetForegroundWindow(hwnd);
}

[[noreturn]] void quitApp(HWND hwnd) {
    removeTray(hwnd);
    ShowWindow(hwnd, SW_HIDE);  // окно исчезает сразу, пока сохраняется библиотека
    if (g_app) g_app->shutdown();
    std::_Exit(0);  // фоновые потоки закрываются вместе с процессом
}

void trayMenu(HWND hwnd) {
    HMENU m = CreatePopupMenu();
    auto item = [&](UINT id, const char* text) { AppendMenuW(m, MF_STRING, id, toWide(mx::ui::tr(text)).c_str()); };
    item(1, "Открыть Mixtape");
    item(2, "Пауза / пуск");
    item(3, "Следующая");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    item(4, "Выход");
    POINT p;
    GetCursorPos(&p);
    SetForegroundWindow(hwnd);
    const int cmd = TrackPopupMenu(m, TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON, p.x, p.y, 0, hwnd, nullptr);
    DestroyMenu(m);
    if (cmd == 1) showAgain(hwnd);
    else if (cmd == 2 && g_app) g_app->media(mx::App::Media::PlayPause);
    else if (cmd == 3 && g_app) g_app->media(mx::App::Media::Next);
    else if (cmd == 4) quitApp(hwnd);
}

LRESULT CALLBACK wndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    // проводник перезапустился — значок у часов пропал, ставим заново
    static const UINT taskbarBack = RegisterWindowMessageW(L"TaskbarCreated");
    if (msg == taskbarBack && g_hidden) addTray(hwnd, false);
    if (ImGui_ImplWin32_WndProcHandler(hwnd, msg, wp, lp)) return true;
    switch (msg) {
        case WM_SIZE:
            g_minimized = wp == SIZE_MINIMIZED;
            if (wp != SIZE_MINIMIZED) g_dx.resize(LOWORD(lp), HIWORD(lp));
            if (g_sizing && g_render) g_render();  // содержимое перестраивается прямо во время растягивания
            return 0;
        case WM_ENTERSIZEMOVE:
            g_sizing = true;
            SetTimer(hwnd, 1, 30, nullptr);
            return 0;
        case WM_EXITSIZEMOVE:
            g_sizing = false;
            KillTimer(hwnd, 1);
            if (g_mini && g_app) {  // запоминаем размер мини-окна
                RECT c{};
                GetClientRect(hwnd, &c);
                g_app->lib.set("miniW", mx::Json(static_cast<double>(c.right) / miniScale()));
                g_app->lib.set("miniH", mx::Json(static_cast<double>(c.bottom) / miniScale()));
                g_app->touch();
            }
            return 0;
        case WM_TIMER:
            if (wp == 1 && g_sizing && g_render) g_render();
            return 0;
        case WM_GETMINMAXINFO: {
            auto* mm = reinterpret_cast<MINMAXINFO*>(lp);
            if (g_mini) {
                RECT r{0, 0, static_cast<LONG>(300 * miniScale()), static_cast<LONG>(150 * miniScale())};
                AdjustWindowRect(&r, static_cast<DWORD>(GetWindowLongPtrW(hwnd, GWL_STYLE)), FALSE);
                mm->ptMinTrackSize.x = r.right - r.left;
                mm->ptMinTrackSize.y = r.bottom - r.top;
            } else {
                mm->ptMinTrackSize.x = 760;
                mm->ptMinTrackSize.y = 520;
            }
            return 0;
        }
        case WM_SYSCOMMAND:
            if ((wp & 0xfff0) == SC_KEYMENU) return 0;  // Alt не открывает системное меню
            break;
        case WM_SYSKEYDOWN:  // Alt+Enter — на весь экран и обратно
            if (wp == VK_RETURN && (lp & (1 << 29))) {
                setFullscreen(hwnd, !g_fullscreen);
                if (g_app) { g_app->lib.set("fullscreen", mx::Json(g_fullscreen)); g_app->touch(); }
                return 0;
            }
            break;
        case WM_HOTKEY:  // мультимедийные клавиши работают и в свёрнутом окне
            if (g_app) {
                switch (wp - kHotkeyBase) {
                    case 0: g_app->media(mx::App::Media::PlayPause); break;
                    case 1: g_app->media(mx::App::Media::Next); break;
                    case 2: g_app->media(mx::App::Media::Prev); break;
                    case 3: g_app->media(mx::App::Media::Stop); break;
                    default: break;
                }
            }
            return 0;
        case WM_DROPFILES: {
            HDROP h = reinterpret_cast<HDROP>(wp);
            UINT n = DragQueryFileW(h, 0xFFFFFFFF, nullptr, 0);
            std::vector<std::string> paths;
            for (UINT i = 0; i < n; ++i) {
                UINT len = DragQueryFileW(h, i, nullptr, 0);
                std::wstring w(len + 1, L'\0');
                DragQueryFileW(h, i, w.data(), len + 1);
                paths.push_back(toUtf8(w.c_str()));
            }
            DragFinish(h);
            if (g_ui) g_ui->onFilesDropped(paths);
            return 0;
        }
        case WM_CLOSE:
            if (g_app && g_app->lib.getBool("tray", true) && addTray(hwnd, true)) {
                g_hidden = true;
                ShowWindow(hwnd, SW_HIDE);
                return 0;
            }
            quitApp(hwnd);
        case WM_ENDSESSION:  // выключают компьютер: успеть сохраниться
            if (wp && g_app) g_app->shutdown();
            return 0;
        case kTrayMsg:
            if (LOWORD(lp) == WM_LBUTTONUP || LOWORD(lp) == WM_LBUTTONDBLCLK) showAgain(hwnd);
            else if (LOWORD(lp) == WM_RBUTTONUP) trayMenu(hwnd);
            return 0;
        case kShowMsg:  // Mixtape запустили ещё раз — показываем уже открытый
            showAgain(hwnd);
            return 0;
        default: break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

std::string appDataDir() {
    PWSTR p = nullptr;
    std::string base;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_RoamingAppData, 0, nullptr, &p)) && p) base = toUtf8(p);
    CoTaskMemFree(p);
    if (base.empty()) base = ".";
    std::string dir = base + "\\Mixtape";
    CreateDirectoryW(toWide(dir).c_str(), nullptr);
    return dir;
}

// Файлы шрифтов для интерфейса: системные — из C:\Windows\Fonts, присланные — вшитые в .exe
// (или из <папка данных>\fonts, если при сборке их не было), свой — из <папка данных>\fonts.
std::string readFontFile(HINSTANCE inst, const std::string& dataDir, mx::ui::FontSource src, const std::string& file) {
    std::string path;
    if (src == mx::ui::FontSource::System) {
        wchar_t winDir[MAX_PATH] = L"C:\\Windows";
        GetWindowsDirectoryW(winDir, MAX_PATH);
        path = toUtf8(winDir) + "\\Fonts\\" + file;
    } else {
        if (src == mx::ui::FontSource::Bundled) {
            static const std::pair<const char*, int> kBundled[] = {
                {"Chaos16.ttf", 201}, {"Quantum.ttf", 202}, {"Vasek.ttf", 203}, {"Excalifont.ttf", 204}};  // номера — см. CMakeLists.txt
            for (const auto& b : kBundled) {
                if (file != b.first) continue;
                HRSRC r = FindResourceW(inst, MAKEINTRESOURCEW(b.second), RT_RCDATA);
                HGLOBAL g = r ? LoadResource(inst, r) : nullptr;
                if (g) return std::string(static_cast<const char*>(LockResource(g)), SizeofResource(inst, r));
            }
        }
        path = dataDir + "\\fonts\\" + file;
    }
    std::ifstream in(toWide(path).c_str(), std::ios::binary);
    if (!in) return {};
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

}  // namespace

// Второй запуск после скачивания обновления: ждём, пока закроется прежняя копия, кладём себя на её место и открываем её.
static int finishUpdate(const wchar_t* pidText, const std::wstring& target) {
    if (HANDLE h = OpenProcess(SYNCHRONIZE, FALSE, static_cast<DWORD>(wcstoul(pidText, nullptr, 10)))) {
        WaitForSingleObject(h, 30000);
        CloseHandle(h);
    }
    wchar_t self[MAX_PATH * 2];
    GetModuleFileNameW(nullptr, self, MAX_PATH * 2);
    for (int i = 0; i < 60; ++i) {  // прежний файл ещё может быть занят, пока система его отпускает
        if (CopyFileW(self, target.c_str(), FALSE)) break;
        Sleep(500);
    }
    const std::size_t cut = target.find_last_of(L"\\/");
    const std::wstring dir = cut == std::wstring::npos ? L"" : target.substr(0, cut);
    ShellExecuteW(nullptr, L"open", target.c_str(), nullptr, dir.empty() ? nullptr : dir.c_str(), SW_SHOWNORMAL);
    return 0;
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int show) {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    {
        int argc = 0;
        LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
        if (argv && argc >= 4 && std::wstring(argv[1]) == L"--finish-update") return finishUpdate(argv[2], argv[3]);
    }

    // одна копия на одну папку данных: спрятанный к часам Mixtape при новом запуске просто показывается
    const std::wstring once = L"Local\\Mixtape-" + std::to_wstring(std::hash<std::string>{}(appDataDir()));
    CreateMutexW(nullptr, FALSE, once.c_str());
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        if (HWND other = FindWindowW(L"MixtapeWindow", nullptr)) {
            AllowSetForegroundWindow(ASFW_ANY);
            PostMessageW(other, kShowMsg, 0, 0);
            return 0;
        }
    }

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof wc;
    wc.style = CS_CLASSDC;
    wc.lpfnWndProc = wndProc;
    wc.hInstance = inst;
    wc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(1));
    wc.hIconSm = wc.hIcon;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = L"MixtapeWindow";
    RegisterClassExW(&wc);
    HWND hwnd = CreateWindowExW(0, wc.lpszClassName, L"Mixtape", WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT, 1280, 800, nullptr, nullptr, inst, nullptr);
    if (!hwnd) return 1;

    if (!g_dx.init(hwnd)) {
        MessageBoxW(hwnd, L"Не удалось запустить DirectX 11.", L"Mixtape", MB_ICONERROR);
        return 1;
    }
    DragAcceptFiles(hwnd, TRUE);
    RegisterHotKey(hwnd, kHotkeyBase + 0, 0, VK_MEDIA_PLAY_PAUSE);
    RegisterHotKey(hwnd, kHotkeyBase + 1, 0, VK_MEDIA_NEXT_TRACK);
    RegisterHotKey(hwnd, kHotkeyBase + 2, 0, VK_MEDIA_PREV_TRACK);
    RegisterHotKey(hwnd, kHotkeyBase + 3, 0, VK_MEDIA_STOP);

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    // Клавиатурная навигация ImGui выключена: интерфейс рисуется вручную, а с ней пробел «нажимал»
    // последнюю кликнутую кнопку (например, «Следующая») вместе с паузой, стрелки двигали невидимый фокус.
    ImGui::StyleColorsDark();
    ImGui::GetStyle().AntiAliasedLines = true;
    ImGui::GetStyle().AntiAliasedFill = true;
    ImGui_ImplWin32_Init(hwnd);
    ImGui_ImplDX11_Init(g_dx.dev, g_dx.ctx);

    // возможности системы для приложения
    mx::Platform pf;
    pf.pickAudioFiles = [hwnd] {
        return pickFiles(hwnd, true, L"Музыка\0*.mp3;*.wav;*.flac;*.ogg;*.m4a;*.aac;*.wma;*.opus\0Все файлы\0*.*\0", false, L"");
    };
    pf.pickSavePath = [hwnd](const std::string& def) {
        auto r = pickFiles(hwnd, false, L"Копия Mixtape (*.json)\0*.json\0", true, toWide(def));
        return r.empty() ? std::string() : r[0];
    };
    pf.pickOpenPath = [hwnd] {
        auto r = pickFiles(hwnd, false, L"Копия Mixtape (*.json)\0*.json\0Все файлы\0*.*\0", false, L"");
        return r.empty() ? std::string() : r[0];
    };
    pf.legacyDirs = [] {
        // рядом с .exe, в LocalAppData и в любых папках «Mixtape…» среди данных программ (старые версии могли называться иначе)
        std::vector<std::string> out;
        wchar_t exe[MAX_PATH]{};
        GetModuleFileNameW(nullptr, exe, MAX_PATH);
        std::wstring dir = exe;
        dir = dir.substr(0, dir.find_last_of(L"\\/"));
        out.push_back(toUtf8(dir.c_str()));
        out.push_back(toUtf8(dir.c_str()) + "\\data");
        for (const KNOWNFOLDERID* id : {&FOLDERID_RoamingAppData, &FOLDERID_LocalAppData, &FOLDERID_Documents}) {
            PWSTR p = nullptr;
            if (FAILED(SHGetKnownFolderPath(*id, 0, nullptr, &p)) || !p) continue;
            std::wstring base = p;
            CoTaskMemFree(p);
            WIN32_FIND_DATAW fd;
            HANDLE h = FindFirstFileW((base + L"\\*").c_str(), &fd);
            if (h == INVALID_HANDLE_VALUE) continue;
            do {
                std::wstring n = fd.cFileName;
                if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || n.size() < 7) continue;
                std::wstring low = n;
                for (auto& c : low) c = static_cast<wchar_t>(towlower(c));
                if (low.compare(0, 7, L"mixtape") == 0) out.push_back(toUtf8((base + L"\\" + n).c_str()));
            } while (FindNextFileW(h, &fd));
            FindClose(h);
        }
        return out;
    };
    pf.pickSaveAudio = [hwnd](const std::string& def) {
        auto r = pickFiles(hwnd, false, L"Песня\0*.mp3;*.m4a;*.flac;*.ogg;*.wav;*.aac\0Все файлы\0*.*\0", true, toWide(def));
        return r.empty() ? std::string() : r[0];
    };
    pf.pickFolder = [hwnd](std::function<void(std::string)> done) {
        static std::atomic<bool> open{false};
        if (open.exchange(true)) return;
        std::thread([hwnd, done] {
            std::string out;
            if (SUCCEEDED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED))) {
                IFileOpenDialog* dlg = nullptr;
                if (SUCCEEDED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg)))) {
                    DWORD o = 0;
                    dlg->GetOptions(&o);
                    dlg->SetOptions(o | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM);
                    IShellItem* item = nullptr;
                    if (SUCCEEDED(dlg->Show(hwnd)) && SUCCEEDED(dlg->GetResult(&item))) {
                        PWSTR path = nullptr;
                        if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path))) out = toUtf8(path);
                        CoTaskMemFree(path);
                        item->Release();
                    }
                    dlg->Release();
                }
                CoUninitialize();
            }
            open = false;
            done(out);
        }).detach();
    };
    pf.openUrl = [](const std::string& url) {
        ShellExecuteW(nullptr, L"open", toWide(url).c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    };
    pf.updateAsset = "Mixtape.exe";
    pf.installUpdate = [hwnd](const std::string& path) -> std::string {
        wchar_t self[MAX_PATH * 2];
        GetModuleFileNameW(nullptr, self, MAX_PATH * 2);
        const std::wstring exe = self;
        const std::wstring dir = exe.substr(0, exe.find_last_of(L"\\/"));
        // рядом с программой должно быть можно писать (в «Program Files» без прав — нельзя)
        HANDLE probe = CreateFileW((dir + L"\\.mixtape-write-test").c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                                   FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
        if (probe == INVALID_HANDLE_VALUE) {
            ShellExecuteW(nullptr, L"open", toWide(mx::kReleasePage).c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            return "Здесь нельзя заменить программу. Скачайте новую версию вручную";
        }
        CloseHandle(probe);
        const std::wstring np = toWide(path);
        std::wstring cmd = L"\"" + np + L"\" --finish-update " + std::to_wstring(GetCurrentProcessId()) + L" \"" + exe + L"\"";
        const std::wstring wd = np.substr(0, np.find_last_of(L"\\/"));
        STARTUPINFOW si{};
        si.cb = sizeof si;
        PROCESS_INFORMATION pi{};
        if (!CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, wd.c_str(), &si, &pi))
            return "Не удалось запустить обновление";
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        quitApp(hwnd);  // сохраняет библиотеку и закрывается; новая копия сама встанет на место и откроется
    };
    pf.pickImage = [hwnd] {
        auto r = pickFiles(hwnd, false, L"Картинка или GIF\0*.gif;*.png;*.jpg;*.jpeg;*.bmp\0Все файлы\0*.*\0", false, L"");
        return r.empty() ? std::string() : r[0];
    };
    pf.pickFont = [hwnd] {
        auto r = pickFiles(hwnd, false, L"Шрифт (TTF, OTF)\0*.ttf;*.otf\0Все файлы\0*.*\0", false, L"");
        return r.empty() ? std::string() : r[0];
    };
    pf.isOnline = [] {
        DWORD flags = 0;
        return InternetGetConnectedState(&flags, 0) != FALSE;
    };
    pf.copyText = [hwnd](const std::string& s) {
        std::wstring w = toWide(s);
        if (!OpenClipboard(hwnd)) return;
        EmptyClipboard();
        HGLOBAL g = GlobalAlloc(GMEM_MOVEABLE, (w.size() + 1) * sizeof(wchar_t));
        if (g) {
            memcpy(GlobalLock(g), w.c_str(), (w.size() + 1) * sizeof(wchar_t));
            GlobalUnlock(g);
            SetClipboardData(CF_UNICODETEXT, g);
        }
        CloseClipboard();
    };
    pf.resource = [inst](const std::string& name) -> std::string {
        if (name != "teto.png") return {};
        HRSRC r = FindResourceW(inst, MAKEINTRESOURCEW(kResTeto), RT_RCDATA);
        if (!r) return {};
        HGLOBAL g = LoadResource(inst, r);
        if (!g) return {};
        return std::string(static_cast<const char*>(LockResource(g)), SizeofResource(inst, r));
    };

    const std::string ytDataDir = appDataDir();
    pf.ytDlpFetch = [ytDataDir](const std::string& id, const mx::ProgressFn& pr, const std::atomic<bool>* cancel) {
        return ytDlpFetch(ytDataDir, id, pr, cancel);
    };
    pf.hasYtDlp = [ytDataDir] { return haveYtDlp(ytDataDir); };
    pf.setFullscreen = [hwnd](bool on) { setFullscreen(hwnd, on); };
    pf.isFullscreen = [] { return g_fullscreen; };
    pf.setTitleBarColor = [hwnd](int r, int g, int b) { setTitleBarColor(hwnd, r, g, b); };
    pf.setGlass = [hwnd](bool on) { setGlass(hwnd, on); };
    pf.saveImage = [](const std::string& p) { return saveImage(p); };
    pf.setMiniWindow = [hwnd](bool on) { setMiniWindow(hwnd, on); };
    pf.growMini = [hwnd](int h) { growMini(hwnd, h); };
    pf.hasTray = true;
    setTitleBarColor(hwnd, 9, 8, 14);  // сразу тёмный, ещё до первого кадра — без белой вспышки

    pf.hasDiscord = mx::kDiscordAppId[0] != '\0';
    mx::App app(appDataDir(), pf);
    g_app = &app;
    std::string err;
    if (!app.init(&err)) {
        MessageBoxW(hwnd, toWide("Не удалось запустить приложение:\n" + err).c_str(), L"Mixtape", MB_ICONERROR);
        return 1;
    }
    const std::string dataDir = app.dataDir;
    const mx::ui::FontRead readFont = [inst, dataDir](mx::ui::FontSource src, const std::string& file) {
        return readFontFile(inst, dataDir, src, file);
    };
    auto fontChoice = [&app] {
        mx::ui::FontChoice c;
        c.id = app.lib.getStr("font", "default");
        c.titlesOnly = app.lib.getBool("fontTitles", false);
        c.rev = static_cast<int>(app.lib.getNum("fontRev", 0));
        return c;
    };
    mx::ui::FontChoice fontNow = fontChoice();
    mx::ui::Fonts fonts = mx::ui::buildFonts(io, fontNow, readFont);
    io.FontGlobalScale = 15.f / 18.f;  // поля ввода ImGui (ui.cpp поправляет под размер текста)
    DxGfx gfx(g_dx);
    mx::ui::Ui ui(app, gfx, fonts);
    g_ui = &ui;
    ui.init();

    std::unique_ptr<mx::DiscordPresence> discord;
    if (pf.hasDiscord) discord = std::make_unique<mx::DiscordPresence>(mx::kDiscordAppId);
    PresenceTracker presence;

    ShowWindow(hwnd, show);
    if (app.lib.getBool("fullscreen", false)) setFullscreen(hwnd, true);  // как закрыли, так и открываем  // как закрыли, так и открываем
    UpdateWindow(hwnd);

    auto last = std::chrono::steady_clock::now();
    std::wstring lastTitle;
    // один кадр интерфейса; вызывается из основного цикла и во время растягивания окна
    bool drawing = false;
    auto renderFrame = [&] {
        if (drawing) return;
        drawing = true;
        auto now = std::chrono::steady_clock::now();
        float dt = std::chrono::duration<float>(now - last).count();
        last = now;

        // Масштаб интерфейса: интерфейс видит экран в s раз меньше (и мышь в тех же единицах),
        // а готовые вершины растягиваются обратно. Так крупнее/мельче становится всё сразу.
        const float s = std::clamp(static_cast<float>(app.lib.getNum("uiScale", 1.0)), 0.75f, 2.f);
        // сменили шрифт: пересобираем атлас между кадрами, DirectX заново создаст его текстуру
        const mx::ui::FontChoice fontWant = fontChoice();
        if (fontWant != fontNow) {
            fontNow = fontWant;
            ImGui_ImplDX11_InvalidateDeviceObjects();
            fonts = mx::ui::buildFonts(io, fontNow, readFont);
            ui.setFonts(fonts);
        }
        ImGui_ImplDX11_NewFrame();
        ImGui_ImplWin32_NewFrame();
        if (s != 1.f) {
            io.DisplaySize = ImVec2(io.DisplaySize.x / s, io.DisplaySize.y / s);
            for (ImGuiInputEvent& e : ImGui::GetCurrentContext()->InputEventsQueue)
                if (e.Type == ImGuiInputEventType_MousePos) { e.MousePos.PosX /= s; e.MousePos.PosY /= s; }
        }
        ImGui::NewFrame();
        app.frame();
        updateDiscord(discord.get(), app, presence);
        ui.frame(dt, io.DisplaySize);
        ImGui::Render();
        if (s != 1.f) {
            ImDrawData* dd = ImGui::GetDrawData();
            for (ImDrawList* l : dd->CmdLists) {
                for (ImDrawVert& v : l->VtxBuffer) { v.pos.x *= s; v.pos.y *= s; }
                for (ImDrawCmd& c : l->CmdBuffer) { c.ClipRect.x *= s; c.ClipRect.y *= s; c.ClipRect.z *= s; c.ClipRect.w *= s; }
            }
            dd->DisplaySize = ImVec2(dd->DisplaySize.x * s, dd->DisplaySize.y * s);
        }
        const float clear[4] = {g_glass ? 0.f : 0.03f, g_glass ? 0.f : 0.03f, g_glass ? 0.f : 0.05f, g_glass ? 0.f : 1.f};
        g_dx.ctx->OMSetRenderTargets(1, &g_dx.rtv, nullptr);
        g_dx.ctx->ClearRenderTargetView(g_dx.rtv, clear);
        ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
        ImVec4 shot;
        if (g_ui && g_ui->takeCapture(shot)) grab(ImVec4(shot.x * s, shot.y * s, shot.z * s, shot.w * s));
        g_dx.sc->Present(1, 0);
        drawing = false;
    };
    g_render = renderFrame;

    bool running = true;
    while (running) {
        MSG m;
        while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&m);
            DispatchMessageW(&m);
            if (m.message == WM_QUIT) running = false;
        }
        if (!running) break;

        // название окна = что играет (видно и на панели задач)
        std::wstring title = app.cur ? toWide(app.cur->artist.empty() ? app.cur->title : app.cur->artist + " — " + app.cur->title) : L"Mixtape";
        if (title != lastTitle) { SetWindowTextW(hwnd, title.c_str()); lastTitle = title; }

        if (g_minimized || g_hidden) {
            // свёрнуто: рисовать нечего, но музыка, очередь и таймеры продолжают работать
            last = std::chrono::steady_clock::now();
            app.frame();
            updateDiscord(discord.get(), app, presence);
            Sleep(40);
            continue;
        }
        renderFrame();
    }
    g_render = nullptr;
    discord.reset();
    app.shutdown();
    std::_Exit(0);
}
