#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include "publish_browser.hpp"
#include "clipforge_core.hpp"

#include <unknwn.h>
#include <oleauto.h>
#include <WebView2.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <shlobj.h>

#include <atomic>
#include <filesystem>
#include <functional>
#include <memory>
#include <regex>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace clipforge {
namespace {

constexpr COLORREF kBgMain = RGB(11, 16, 32);
constexpr COLORREF kBgToolbar = RGB(21, 27, 43);
constexpr COLORREF kBorder = RGB(48, 59, 84);
constexpr COLORREF kAccent = RGB(112, 92, 246);
constexpr COLORREF kSecBtn = RGB(32, 41, 60);
constexpr COLORREF kTextWhite = RGB(255, 255, 255);
constexpr COLORREF kTextPrimary = RGB(237, 242, 255);
constexpr COLORREF kTextHint = RGB(165, 178, 200);

enum BrowserCmd {
    ID_BTN_YOUTUBE = 2001,
    ID_BTN_TIKTOK,
    ID_BTN_VK,
    ID_BTN_BACK,
    ID_BTN_RELOAD,
    ID_BTN_UPLOAD_CLIP,
    ID_BTN_NEXT_CLIP,
    ID_BTN_OPEN_FOLDER,
    ID_LBL_CLIP_INFO,
};

constexpr UINT_PTR kTimerRetryInject = 1;

template <typename Interface, typename... Args>
class ComCallback : public Interface {
public:
    using Fn = std::function<HRESULT(Args...)>;
    explicit ComCallback(Fn fn) : fn_(std::move(fn)) {}
    virtual ~ComCallback() = default;

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == __uuidof(Interface)) {
            *ppv = static_cast<Interface*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }

    ULONG STDMETHODCALLTYPE AddRef() override {
        return ++ref_count_;
    }

    ULONG STDMETHODCALLTYPE Release() override {
        ULONG c = --ref_count_;
        if (c == 0) delete this;
        return c;
    }

    HRESULT STDMETHODCALLTYPE Invoke(Args... args) override {
        return fn_(args...);
    }

private:
    std::atomic<ULONG> ref_count_{1};
    Fn fn_;
};

std::string json_escape_utf8(const std::string& s) {
    std::string out = "\"";
    for (unsigned char c : s) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default: out.push_back(static_cast<char>(c)); break;
        }
    }
    out.push_back('"');
    return out;
}

class PublishBrowserWindow;
static PublishBrowserWindow* g_browser_window = nullptr;

class PublishBrowserWindow {
public:
    PublishBrowserWindow(HINSTANCE hinst, std::vector<std::wstring> clips, std::wstring initial_url)
        : hinst_(hinst), clips_(std::move(clips)), initial_url_(std::move(initial_url)) {}

    ~PublishBrowserWindow() {
        if (controller_) controller_->Close();
        if (controller_) controller_->Release();
        if (webview_) webview_->Release();
        if (br_toolbar_) DeleteObject(br_toolbar_);
        if (font_ui_) DeleteObject(font_ui_);
        if (font_bold_) DeleteObject(font_bold_);
    }

    void set_clips(const std::vector<std::wstring>& clips, const std::wstring& url) {
        clips_ = clips;
        clip_index_ = 0;
        update_clip_label();
        if (webview_ && !url.empty()) {
            webview_->Navigate(url.c_str());
        }
        ShowWindow(hwnd_, SW_RESTORE);
        SetForegroundWindow(hwnd_);
    }

    bool create(HWND parent) {
        static bool class_registered = false;
        const wchar_t* kClassName = L"ClipForgePublishBrowser";
        if (!class_registered) {
            WNDCLASSEXW wc{};
            wc.cbSize = sizeof(wc);
            wc.lpfnWndProc = wnd_proc;
            wc.hInstance = hinst_;
            wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
            wc.hIcon = static_cast<HICON>(LoadImageW(
                hinst_, MAKEINTRESOURCEW(101), IMAGE_ICON,
                GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON), LR_DEFAULTCOLOR));
            wc.lpszClassName = kClassName;
            RegisterClassExW(&wc);
            class_registered = true;
        }

        hwnd_ = CreateWindowExW(
            0,
            kClassName,
            L"ClipForge — Встроенный браузер публикации",
            WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
            CW_USEDEFAULT, CW_USEDEFAULT, 1220, 820,
            parent, nullptr, hinst_, this);
        if (!hwnd_) return false;

        BOOL dark = TRUE;
        if (FAILED(DwmSetWindowAttribute(hwnd_, 20, &dark, sizeof(dark)))) {
            DwmSetWindowAttribute(hwnd_, 19, &dark, sizeof(dark));
        }

        ShowWindow(hwnd_, SW_SHOW);
        UpdateWindow(hwnd_);
        return true;
    }

    HWND hwnd() const { return hwnd_; }

private:
    HINSTANCE hinst_ = nullptr;
    HWND hwnd_ = nullptr;
    HBRUSH br_toolbar_ = nullptr;
    HFONT font_ui_ = nullptr;
    HFONT font_bold_ = nullptr;

    HWND btn_yt_ = nullptr;
    HWND btn_tt_ = nullptr;
    HWND btn_vk_ = nullptr;
    HWND btn_back_ = nullptr;
    HWND btn_reload_ = nullptr;
    HWND lbl_clip_ = nullptr;
    HWND btn_upload_ = nullptr;
    HWND btn_next_ = nullptr;
    HWND btn_folder_ = nullptr;

    ICoreWebView2Controller* controller_ = nullptr;
    ICoreWebView2* webview_ = nullptr;

    std::vector<std::wstring> clips_;
    size_t clip_index_ = 0;
    std::wstring initial_url_;
    int inject_retries_ = 0;
    std::shared_ptr<std::atomic<bool>> alive_ = std::make_shared<std::atomic<bool>>(true);

    int sx(int px) const {
        UINT dpi = hwnd_ ? GetDpiForWindow(hwnd_) : 96;
        return MulDiv(px, static_cast<int>(dpi), 96);
    }

    HWND make_btn(int id, const wchar_t* text) {
        HWND h = CreateWindowExW(
            0, L"BUTTON", text, WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW,
            0, 0, 100, 30, hwnd_, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), hinst_, nullptr);
        SendMessageW(h, WM_SETFONT, reinterpret_cast<WPARAM>(font_bold_), TRUE);
        return h;
    }

    void update_clip_label() {
        if (!lbl_clip_) return;
        if (clips_.empty()) {
            SetWindowTextW(lbl_clip_, L"Войдите в аккаунт на нужной площадке");
            EnableWindow(btn_upload_, FALSE);
            EnableWindow(btn_next_, FALSE);
        } else {
            fs::path p(clips_[clip_index_]);
            std::wstring text = L"Клип [" + std::to_wstring(clip_index_ + 1) + L"/" +
                                std::to_wstring(clips_.size()) + L"]: " + p.filename().wstring();
            SetWindowTextW(lbl_clip_, text.c_str());
            EnableWindow(btn_upload_, TRUE);
            EnableWindow(btn_next_, clips_.size() > 1);
        }
        InvalidateRect(btn_upload_, nullptr, FALSE);
        InvalidateRect(btn_next_, nullptr, FALSE);
    }

    void on_create() {
        br_toolbar_ = CreateSolidBrush(kBgToolbar);
        font_ui_ = CreateFontW(-sx(11), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                               DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                               CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
        font_bold_ = CreateFontW(-sx(11), 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
                                 DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                 CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");

        btn_yt_ = make_btn(ID_BTN_YOUTUBE, L"YouTube Studio");
        btn_tt_ = make_btn(ID_BTN_TIKTOK, L"TikTok");
        btn_vk_ = make_btn(ID_BTN_VK, L"VK Клипы");
        btn_back_ = make_btn(ID_BTN_BACK, L"←");
        btn_reload_ = make_btn(ID_BTN_RELOAD, L"↻");

        lbl_clip_ = CreateWindowExW(
            0, L"STATIC", L"", WS_CHILD | WS_VISIBLE | SS_LEFT | SS_PATHELLIPSIS,
            0, 0, 200, 20, hwnd_, reinterpret_cast<HMENU>(static_cast<INT_PTR>(ID_LBL_CLIP_INFO)), hinst_, nullptr);
        SendMessageW(lbl_clip_, WM_SETFONT, reinterpret_cast<WPARAM>(font_ui_), TRUE);

        btn_upload_ = make_btn(ID_BTN_UPLOAD_CLIP, L"Загрузить клип на страницу");
        btn_next_ = make_btn(ID_BTN_NEXT_CLIP, L"След. →");
        btn_folder_ = make_btn(ID_BTN_OPEN_FOLDER, L"Папка");

        update_clip_label();
        layout();
        init_webview2();
    }

    void layout() {
        RECT rc{};
        GetClientRect(hwnd_, &rc);
        int w = rc.right - rc.left;
        int h = rc.bottom - rc.top;

        int bar_h = sx(48);
        int y = sx(8);
        int bh = sx(32);
        int x = sx(10);

        MoveWindow(btn_yt_, x, y, sx(124), bh, TRUE); x += sx(130);
        MoveWindow(btn_tt_, x, y, sx(78), bh, TRUE); x += sx(84);
        MoveWindow(btn_vk_, x, y, sx(92), bh, TRUE); x += sx(102);
        MoveWindow(btn_back_, x, y, sx(36), bh, TRUE); x += sx(42);
        MoveWindow(btn_reload_, x, y, sx(36), bh, TRUE); x += sx(48);

        int right_x = w - sx(10);
        int folder_w = sx(74);
        right_x -= folder_w;
        MoveWindow(btn_folder_, right_x, y, folder_w, bh, TRUE);
        right_x -= sx(6);

        int next_w = sx(76);
        right_x -= next_w;
        MoveWindow(btn_next_, right_x, y, next_w, bh, TRUE);
        right_x -= sx(6);

        int up_w = sx(205);
        right_x -= up_w;
        MoveWindow(btn_upload_, right_x, y, up_w, bh, TRUE);
        right_x -= sx(12);

        int lbl_w = std::max(sx(80), right_x - x);
        MoveWindow(lbl_clip_, x, y + sx(6), lbl_w, sx(22), TRUE);

        if (controller_) {
            RECT wv_rc{0, bar_h, w, h};
            controller_->put_Bounds(wv_rc);
        }
    }

    void init_webview2() {
        wchar_t local_app[MAX_PATH]{};
        GetEnvironmentVariableW(L"LOCALAPPDATA", local_app, MAX_PATH);
        fs::path profile_dir = fs::path(local_app) / L"ClipForge" / L"WebView2Profile";
        std::error_code ec;
        fs::create_directories(profile_dir, ec);

        auto alive = alive_;
        auto* env_cb = new ComCallback<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler, HRESULT, ICoreWebView2Environment*>(
            [this, alive](HRESULT result, ICoreWebView2Environment* env) -> HRESULT {
                if (!alive->load()) return S_OK;
                if (FAILED(result) || !env) {
                    MessageBoxW(hwnd_,
                                L"Не удалось запустить встроенный браузер WebView2. Убедитесь, что установлен Microsoft Edge WebView2 Runtime.",
                                L"ClipForge", MB_ICONERROR | MB_OK);
                    return S_OK;
                }
                auto* ctrl_cb = new ComCallback<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler, HRESULT, ICoreWebView2Controller*>(
                    [this, alive](HRESULT res2, ICoreWebView2Controller* controller) -> HRESULT {
                        if (!alive->load()) return S_OK;
                        if (FAILED(res2) || !controller) return S_OK;
                        controller_ = controller;
                        controller_->AddRef();
                        controller_->get_CoreWebView2(&webview_);
                        if (webview_) {
                            ICoreWebView2Settings* settings = nullptr;
                            if (SUCCEEDED(webview_->get_Settings(&settings)) && settings) {
                                settings->put_IsStatusBarEnabled(FALSE);
                                settings->put_AreDefaultContextMenusEnabled(TRUE);
                                settings->Release();
                            }
                            webview_->Navigate(initial_url_.c_str());
                        }
                        layout();
                        return S_OK;
                    });
                env->CreateCoreWebView2Controller(hwnd_, ctrl_cb);
                ctrl_cb->Release();
                return S_OK;
            });

        HRESULT hr = CreateCoreWebView2EnvironmentWithOptions(
            nullptr, profile_dir.wstring().c_str(), nullptr, env_cb);
        env_cb->Release();
        if (FAILED(hr)) {
            MessageBoxW(hwnd_,
                        L"Не удалось инициализировать WebView2.",
                        L"ClipForge", MB_ICONERROR | MB_OK);
        }
    }

    void try_inject_clip_file(bool allow_open_dialog) {
        if (!webview_ || clips_.empty()) return;
        std::wstring file_path = clips_[clip_index_];

        auto* doc_cb = new ComCallback<ICoreWebView2CallDevToolsProtocolMethodCompletedHandler, HRESULT, LPCWSTR>(
            [this, file_path, allow_open_dialog](HRESULT hr, LPCWSTR json_result) -> HRESULT {
                if (FAILED(hr) || !json_result) return S_OK;
                std::string res = wide_to_utf8(json_result);
                std::smatch m;
                static const std::regex root_re(R"xxx("nodeId"\s*:\s*([0-9]+))xxx");
                if (!std::regex_search(res, m, root_re)) return S_OK;
                std::string root_id = m[1].str();

                std::wstring query_params = utf8_to_wide(
                    "{\"nodeId\":" + root_id + ",\"selector\":\"input[type='file']\"}");

                auto* q_cb = new ComCallback<ICoreWebView2CallDevToolsProtocolMethodCompletedHandler, HRESULT, LPCWSTR>(
                    [this, file_path, allow_open_dialog](HRESULT hr2, LPCWSTR q_json) -> HRESULT {
                        if (FAILED(hr2) || !q_json) return S_OK;
                        std::string q_str = wide_to_utf8(q_json);
                        std::smatch qm;
                        static const std::regex node_re(R"xxx("nodeId"\s*:\s*([0-9]+))xxx");
                        int node_id = 0;
                        if (std::regex_search(q_str, qm, node_re)) {
                            node_id = std::stoi(qm[1].str());
                        }

                        if (node_id == 0) {
                            if (allow_open_dialog && inject_retries_ < 4) {
                                ++inject_retries_;
                                // Try opening upload dialog on YouTube Studio / TikTok
                                webview_->ExecuteScript(
                                    LR"js(
                                    (() => {
                                      const ytUpload = document.querySelector('#upload-icon, ytcp-button#create-icon, button[aria-label*="Создать"], button[aria-label*="Create"]');
                                      if (ytUpload) ytUpload.click();
                                      setTimeout(() => {
                                        const menuItem = document.querySelector('tp-yt-paper-item#text-item-0, ytcp-text-menu tp-yt-paper-item');
                                        if (menuItem) menuItem.click();
                                      }, 200);
                                    })();
                                    )js",
                                    nullptr);
                                SetTimer(hwnd_, kTimerRetryInject, 700, nullptr);
                            } else {
                                MessageBoxW(hwnd_,
                                            L"На текущей странице не найдено поле загрузки файла.\n"
                                            L"Откройте форму загрузки (например, нажмите «Создать → Добавить видео» на сайте) и снова нажмите «Загрузить клип на страницу».",
                                            L"ClipForge", MB_ICONINFORMATION | MB_OK);
                            }
                            return S_OK;
                        }

                        std::string files_json = "{\"nodeId\":" + std::to_string(node_id) +
                                                 ",\"files\":[" + json_escape_utf8(wide_to_utf8(file_path)) + "]}";
                        std::wstring wparams = utf8_to_wide(files_json);
                        auto* set_cb = new ComCallback<ICoreWebView2CallDevToolsProtocolMethodCompletedHandler, HRESULT, LPCWSTR>(
                            [this](HRESULT hr3, LPCWSTR) -> HRESULT {
                                if (FAILED(hr3)) {
                                    MessageBoxW(hwnd_, L"Не удалось передать файл на страницу.",
                                                L"ClipForge", MB_ICONWARNING | MB_OK);
                                }
                                return S_OK;
                            });
                        webview_->CallDevToolsProtocolMethod(L"DOM.setFileInputFiles", wparams.c_str(), set_cb);
                        set_cb->Release();
                        return S_OK;
                    });
                webview_->CallDevToolsProtocolMethod(L"DOM.querySelector", query_params.c_str(), q_cb);
                q_cb->Release();
                return S_OK;
            });

        webview_->CallDevToolsProtocolMethod(L"DOM.getDocument", L"{\"depth\":-1,\"pierce\":true}", doc_cb);
        doc_cb->Release();
    }

    void draw_btn(const DRAWITEMSTRUCT* dis) {
        HDC hdc = dis->hDC;
        RECT rc = dis->rcItem;
        UINT id = dis->CtlID;
        bool disabled = (dis->itemState & ODS_DISABLED) != 0;
        bool pressed = (dis->itemState & ODS_SELECTED) != 0;
        bool is_accent = (id == ID_BTN_UPLOAD_CLIP);

        COLORREF bg = is_accent ? kAccent : kSecBtn;
        if (disabled) {
            bg = RGB(45, 52, 68);
        } else if (pressed) {
            bg = is_accent ? RGB(132, 114, 255) : RGB(45, 57, 82);
        }

        FillRect(hdc, &rc, br_toolbar_);
        HBRUSH br = CreateSolidBrush(bg);
        HPEN pen = CreatePen(PS_SOLID, 1, is_accent ? bg : kBorder);
        HGDIOBJ ob = SelectObject(hdc, br);
        HGDIOBJ op = SelectObject(hdc, pen);
        RoundRect(hdc, rc.left, rc.top, rc.right - 1, rc.bottom - 1, sx(6), sx(6));
        SelectObject(hdc, ob);
        SelectObject(hdc, op);
        DeleteObject(br);
        DeleteObject(pen);

        wchar_t text[128]{};
        GetWindowTextW(dis->hwndItem, text, 128);
        SetBkMode(hdc, TRANSPARENT);
        SetTextColor(hdc, disabled ? kTextHint : (is_accent ? kTextWhite : kTextPrimary));
        HGDIOBJ of = SelectObject(hdc, font_bold_);
        DrawTextW(hdc, text, -1, &rc, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        SelectObject(hdc, of);
    }

    LRESULT handle_message(UINT msg, WPARAM wparam, LPARAM lparam) {
        switch (msg) {
            case WM_CREATE:
                on_create();
                return 0;

            case WM_SIZE:
                layout();
                return 0;

            case WM_ERASEBKGND: {
                HDC hdc = reinterpret_cast<HDC>(wparam);
                RECT rc{};
                GetClientRect(hwnd_, &rc);
                RECT top_rc{0, 0, rc.right, sx(48)};
                FillRect(hdc, &top_rc, br_toolbar_);
                RECT rest_rc{0, sx(48), rc.right, rc.bottom};
                HBRUSH br_bg = CreateSolidBrush(kBgMain);
                FillRect(hdc, &rest_rc, br_bg);
                DeleteObject(br_bg);
                return 1;
            }

            case WM_CTLCOLORSTATIC: {
                HDC hdc = reinterpret_cast<HDC>(wparam);
                SetBkMode(hdc, TRANSPARENT);
                SetTextColor(hdc, kTextHint);
                return reinterpret_cast<LRESULT>(br_toolbar_);
            }

            case WM_DRAWITEM:
                draw_btn(reinterpret_cast<const DRAWITEMSTRUCT*>(lparam));
                return TRUE;

            case WM_TIMER:
                if (wparam == kTimerRetryInject) {
                    KillTimer(hwnd_, kTimerRetryInject);
                    try_inject_clip_file(true);
                }
                return 0;

            case WM_COMMAND: {
                int id = LOWORD(wparam);
                if (HIWORD(wparam) == BN_CLICKED) {
                    switch (id) {
                        case ID_BTN_YOUTUBE:
                            if (webview_) webview_->Navigate(L"https://studio.youtube.com");
                            break;
                        case ID_BTN_TIKTOK:
                            if (webview_) webview_->Navigate(L"https://www.tiktok.com/tiktokstudio/upload");
                            break;
                        case ID_BTN_VK:
                            if (webview_) webview_->Navigate(L"https://vk.com/clips");
                            break;
                        case ID_BTN_BACK:
                            if (webview_) webview_->GoBack();
                            break;
                        case ID_BTN_RELOAD:
                            if (webview_) webview_->Reload();
                            break;
                        case ID_BTN_UPLOAD_CLIP:
                            inject_retries_ = 0;
                            try_inject_clip_file(true);
                            break;
                        case ID_BTN_NEXT_CLIP:
                            if (!clips_.empty()) {
                                clip_index_ = (clip_index_ + 1) % clips_.size();
                                update_clip_label();
                            }
                            break;
                        case ID_BTN_OPEN_FOLDER:
                            if (!clips_.empty()) {
                                fs::path folder = fs::path(clips_[clip_index_]).parent_path();
                                ShellExecuteW(hwnd_, L"open", folder.wstring().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
                            }
                            break;
                        default:
                            break;
                    }
                }
                return 0;
            }

            case WM_DESTROY:
                alive_->store(false);
                SetWindowLongPtrW(hwnd_, GWLP_USERDATA, 0);
                if (g_browser_window == this) {
                    g_browser_window = nullptr;
                }
                delete this;
                return 0;
        }
        return DefWindowProcW(hwnd_, msg, wparam, lparam);
    }

    static LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
        PublishBrowserWindow* self = nullptr;
        if (msg == WM_NCCREATE) {
            auto* cs = reinterpret_cast<CREATESTRUCTW*>(lparam);
            self = static_cast<PublishBrowserWindow*>(cs->lpCreateParams);
            self->hwnd_ = hwnd;
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        } else {
            self = reinterpret_cast<PublishBrowserWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        }
        if (self) {
            return self->handle_message(msg, wparam, lparam);
        }
        return DefWindowProcW(hwnd, msg, wparam, lparam);
    }
};

}  // namespace

void open_publish_browser(
    HWND parent_hwnd,
    HINSTANCE hinst,
    const std::vector<std::wstring>& clip_paths,
    const std::wstring& initial_url) {
    if (g_browser_window && IsWindow(g_browser_window->hwnd())) {
        g_browser_window->set_clips(clip_paths, initial_url);
        return;
    }
    delete g_browser_window;
    g_browser_window = new PublishBrowserWindow(hinst, clip_paths, initial_url);
    g_browser_window->create(parent_hwnd);
}

}  // namespace clipforge
