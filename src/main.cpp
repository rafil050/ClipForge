#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include "clipforge_core.hpp"
#include "history.hpp"
#include "publish_browser.hpp"

#include <windows.h>
#include <commctrl.h>
#include <commdlg.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <shobjidl.h>
#include <uxtheme.h>

#include <algorithm>
#include <atomic>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <queue>
#include <string>
#include <thread>
#include <vector>

#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "comctl32.lib")
#pragma comment(lib, "comdlg32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "uxtheme.lib")
#pragma comment(lib, "dwmapi.lib")

namespace fs = std::filesystem;

namespace {

constexpr UINT WM_APP_EVENT = WM_APP + 1;
constexpr int IDI_APP_ICON = 101;

constexpr COLORREF kBgMain = RGB(11, 16, 32);
constexpr COLORREF kBgCard = RGB(21, 27, 43);
constexpr COLORREF kBgTable = RGB(17, 23, 41);
constexpr COLORREF kBgTableAlt = RGB(21, 29, 50);
constexpr COLORREF kBgInput = RGB(32, 41, 60);
constexpr COLORREF kBorderCard = RGB(40, 50, 74);
constexpr COLORREF kBorderBtn = RGB(56, 69, 99);
constexpr COLORREF kAccent = RGB(112, 92, 246);
constexpr COLORREF kAccentHover = RGB(132, 114, 255);
constexpr COLORREF kAccentSelected = RGB(81, 64, 189);
constexpr COLORREF kAccentDisabled = RGB(57, 64, 82);
constexpr COLORREF kSecBtn = RGB(32, 41, 60);
constexpr COLORREF kSecBtnHover = RGB(45, 57, 82);
constexpr COLORREF kDangerBtnHover = RGB(145, 52, 68);
constexpr COLORREF kTextPrimary = RGB(237, 242, 255);
constexpr COLORREF kTextWhite = RGB(255, 255, 255);
constexpr COLORREF kTextHint = RGB(146, 157, 178);
constexpr COLORREF kTextSubtle = RGB(188, 200, 222);

enum ControlId {
    ID_TITLE = 100,
    ID_SUBTITLE,
    ID_SUPPORT_BTN,
    ID_CARD1_TITLE,
    ID_PATH_LABEL,
    ID_HISTORY_BTN,
    ID_CHOOSE_FILE_BTN,
    ID_URL_EDIT,
    ID_QUALITY_BTN,
    ID_URL_BTN,
    ID_URL_HINT,
    ID_ANALYZE_BTN,
    ID_MODE_BTN,
    ID_LEN_BTN,
    ID_SENS_BTN,
    ID_SOURCE_INFO,
    ID_STATUS_LABEL,
    ID_CANCEL_BTN,
    ID_LISTVIEW,
    ID_CARD2_TITLE,
    ID_START_LABEL,
    ID_START_EDIT,
    ID_END_LABEL,
    ID_END_EDIT,
    ID_APPLY_BTN,
    ID_ADD_BTN,
    ID_DELETE_BTN,
    ID_SELECT_ALL_BTN,
    ID_PREVIEW_BTN,
    ID_CARD3_TITLE,
    ID_RADIO_SHORTS,
    ID_RADIO_YOUTUBE,
    ID_BLUR_BTN,
    ID_FAST_BTN,
    ID_FOLDER_BTN,
    ID_PUBLISH_BTN,
    ID_EXPORT_BTN,
    ID_SUB_TITLE,
    ID_SUB_FILE_BTN,
    ID_SUB_CLEAR_BTN,
    ID_SUB_POS_BTN,
    ID_SUB_SIZE_BTN,
    ID_SUB_HINT,
};

struct AppEvent {
    enum class Kind {
        Error,
        Progress,
        Downloaded,
        Analyzed,
        Exported,
    } kind;

    std::wstring message;
    std::wstring path;
    clipforge::VideoInfo video_info;
    std::vector<clipforge::Clip> clips;
    size_t scene_count = 0;
    std::vector<std::wstring> exported_paths;
};

struct HoverState {
    bool hovered = false;
    bool tracking = false;
};

LRESULT CALLBACK hover_button_subclass(
    HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam, UINT_PTR uIdSubclass, DWORD_PTR dwRefData) {
    auto* state = reinterpret_cast<HoverState*>(dwRefData);
    if (msg == WM_MOUSEMOVE) {
        if (!state->tracking) {
            TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, hwnd, 0};
            TrackMouseEvent(&tme);
            state->tracking = true;
        }
        if (!state->hovered) {
            state->hovered = true;
            InvalidateRect(hwnd, nullptr, FALSE);
        }
    } else if (msg == WM_MOUSELEAVE) {
        state->tracking = false;
        if (state->hovered) {
            state->hovered = false;
            InvalidateRect(hwnd, nullptr, FALSE);
        }
    } else if (msg == WM_NCDESTROY) {
        delete state;
        RemoveWindowSubclass(hwnd, hover_button_subclass, uIdSubclass);
    }
    return DefSubclassProc(hwnd, msg, wparam, lparam);
}

LRESULT CALLBACK url_edit_subclass(
    HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam, UINT_PTR uIdSubclass, DWORD_PTR dwRefData) {
    if (msg == WM_KEYDOWN && wparam == VK_RETURN) {
        HWND parent = reinterpret_cast<HWND>(dwRefData);
        PostMessageW(parent, WM_COMMAND, MAKEWPARAM(ID_URL_BTN, BN_CLICKED), 0);
        return 0;
    } else if (msg == WM_NCDESTROY) {
        RemoveWindowSubclass(hwnd, url_edit_subclass, uIdSubclass);
    }
    return DefSubclassProc(hwnd, msg, wparam, lparam);
}

class ClipForgeWindow {
public:
    explicit ClipForgeWindow(HINSTANCE hinst) : hinst_(hinst) {
        wchar_t tmp_base[MAX_PATH]{};
        GetTempPathW(MAX_PATH, tmp_base);
        wchar_t unique_dir[MAX_PATH]{};
        GetTempFileNameW(tmp_base, L"cf_", 0, unique_dir);
        DeleteFileW(unique_dir);
        CreateDirectoryW(unique_dir, nullptr);
        temp_dir_ = unique_dir;
    }

    ~ClipForgeWindow() {
        cleanup_resources();
    }

    bool create() {
        HICON hIconBig = static_cast<HICON>(LoadImageW(
            hinst_, MAKEINTRESOURCEW(IDI_APP_ICON), IMAGE_ICON,
            GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON), LR_DEFAULTCOLOR));
        HICON hIconSmall = static_cast<HICON>(LoadImageW(
            hinst_, MAKEINTRESOURCEW(IDI_APP_ICON), IMAGE_ICON,
            GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), LR_DEFAULTCOLOR));

        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = wnd_proc;
        wc.hInstance = hinst_;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.hIcon = hIconBig ? hIconBig : LoadIconW(nullptr, IDI_APPLICATION);
        wc.hIconSm = hIconSmall ? hIconSmall : wc.hIcon;
        wc.lpszClassName = L"ClipForgeMainWindow";
        wc.hbrBackground = nullptr;
        RegisterClassExW(&wc);

        hwnd_ = CreateWindowExW(
            0,
            wc.lpszClassName,
            L"ClipForge — монтаж клипов",
            WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
            CW_USEDEFAULT, CW_USEDEFAULT, 1120, 770,
            nullptr, nullptr, hinst_, this);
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

    HBRUSH br_main_ = nullptr;
    HBRUSH br_card_ = nullptr;
    HBRUSH br_input_ = nullptr;
    HFONT font_title_ = nullptr;
    HFONT font_section_ = nullptr;
    HFONT font_body_ = nullptr;
    HFONT font_body_bold_ = nullptr;
    HFONT font_hint_ = nullptr;

    HWND lbl_title_ = nullptr;
    HWND lbl_subtitle_ = nullptr;
    HWND btn_support_ = nullptr;
    HWND lbl_card1_ = nullptr;
    HWND lbl_path_ = nullptr;
    HWND btn_history_ = nullptr;
    HWND btn_choose_ = nullptr;
    HWND edit_url_ = nullptr;
    HWND btn_quality_ = nullptr;
    HWND btn_url_ = nullptr;
    HWND lbl_url_hint_ = nullptr;
    HWND btn_analyze_ = nullptr;
    HWND btn_mode_ = nullptr;
    HWND btn_len_ = nullptr;
    HWND btn_sens_ = nullptr;
    HWND lbl_source_info_ = nullptr;
    HWND lbl_status_ = nullptr;
    HWND btn_cancel_ = nullptr;
    HWND list_clips_ = nullptr;
    HIMAGELIST himl_thumbs_ = nullptr;
    int thumb_counter_ = 0;
    HWND lbl_card2_ = nullptr;
    HWND lbl_start_ = nullptr;
    HWND edit_start_ = nullptr;
    HWND lbl_end_ = nullptr;
    HWND edit_end_ = nullptr;
    HWND btn_apply_ = nullptr;
    HWND btn_add_ = nullptr;
    HWND btn_delete_ = nullptr;
    HWND btn_select_all_ = nullptr;
    HWND btn_preview_ = nullptr;
    HWND lbl_card3_ = nullptr;
    HWND radio_shorts_ = nullptr;
    HWND radio_youtube_ = nullptr;
    HWND btn_blur_ = nullptr;
    HWND btn_fast_ = nullptr;
    HWND btn_folder_ = nullptr;
    HWND btn_publish_ = nullptr;
    HWND btn_export_ = nullptr;
    HWND lbl_sub_title_ = nullptr;
    HWND btn_sub_file_ = nullptr;
    HWND btn_sub_clear_ = nullptr;
    HWND btn_sub_pos_ = nullptr;
    HWND btn_sub_size_ = nullptr;
    HWND lbl_sub_hint_ = nullptr;

    RECT card1_rc_{};
    RECT card_table_rc_{};
    RECT card2_rc_{};
    RECT card3_rc_{};
    RECT badge_rc_{};

    std::wstring temp_dir_;
    std::vector<std::wstring> temp_downloads_;
    std::vector<std::wstring> last_exported_;
    std::wstring source_;
    std::wstring source_url_;
    std::wstring current_history_id_;
    std::wstring output_dir_;
    double duration_ = 0.0;
    std::vector<clipforge::Clip> clips_;
    bool busy_ = false;
    bool shorts_aspect_ = true;
    bool blur_shorts_ = false;
    bool fast_copy_ = false;
    clipforge::DetectMode detect_mode_ = clipforge::DetectMode::Scenes;
    int clip_len_idx_ = 1;  // 0:15s, 1:22s, 2:30s, 3:60s
    int sens_idx_ = 1;      // 0:High, 1:Medium, 2:Low
    int max_height_ = 720;
    std::wstring sub_path_;
    int sub_pos_idx_ = 0;   // 0:Bottom, 1:Center, 2:Top
    int sub_size_idx_ = 1;  // 0:16, 1:22, 2:30, 3:38

    std::shared_ptr<std::atomic<bool>> alive_ = std::make_shared<std::atomic<bool>>(true);
    std::shared_ptr<clipforge::CancelFlag> cancel_flag_ = std::make_shared<clipforge::CancelFlag>();
    std::thread worker_thread_;

    std::mutex event_mutex_;
    std::queue<AppEvent> event_queue_;

    int sx(int px) const {
        UINT dpi = hwnd_ ? GetDpiForWindow(hwnd_) : 96;
        return MulDiv(px, static_cast<int>(dpi), 96);
    }

    void create_fonts() {
        auto make_font = [&](int pt, int weight) -> HFONT {
            return CreateFontW(
                -sx(pt), 0, 0, 0, weight, FALSE, FALSE, FALSE,
                DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
        };
        font_title_ = make_font(22, FW_BOLD);
        font_section_ = make_font(12, FW_BOLD);
        font_body_ = make_font(11, FW_NORMAL);
        font_body_bold_ = make_font(11, FW_SEMIBOLD);
        font_hint_ = make_font(10, FW_NORMAL);
    }

    void cleanup_resources() {
        for (const auto& p : temp_downloads_) {
            std::error_code ec;
            fs::remove(fs::path(p), ec);
        }
        if (!temp_dir_.empty()) {
            std::error_code ec;
            fs::remove_all(fs::path(temp_dir_), ec);
        }
        if (br_main_) DeleteObject(br_main_);
        if (br_card_) DeleteObject(br_card_);
        if (br_input_) DeleteObject(br_input_);
        if (font_title_) DeleteObject(font_title_);
        if (font_section_) DeleteObject(font_section_);
        if (font_body_) DeleteObject(font_body_);
        if (font_body_bold_) DeleteObject(font_body_bold_);
        if (font_hint_) DeleteObject(font_hint_);
        if (himl_thumbs_) ImageList_Destroy(himl_thumbs_);
    }

    HWND make_label(int id, const wchar_t* text, HFONT font, DWORD extra = 0) {
        HWND h = CreateWindowExW(
            0, L"STATIC", text, WS_CHILD | WS_VISIBLE | SS_LEFT | extra,
            0, 0, 100, 20, hwnd_, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), hinst_, nullptr);
        SendMessageW(h, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
        return h;
    }

    HWND make_button(int id, const wchar_t* text) {
        HWND h = CreateWindowExW(
            0, L"BUTTON", text, WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW,
            0, 0, 100, 32, hwnd_, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), hinst_, nullptr);
        SendMessageW(h, WM_SETFONT, reinterpret_cast<WPARAM>(font_body_bold_), TRUE);
        SetWindowSubclass(h, hover_button_subclass, 1, reinterpret_cast<DWORD_PTR>(new HoverState{}));
        return h;
    }

    HWND make_edit(int id, const wchar_t* text = L"") {
        HWND h = CreateWindowExW(
            WS_EX_CLIENTEDGE, L"EDIT", text,
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL,
            0, 0, 100, 28, hwnd_, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), hinst_, nullptr);
        SendMessageW(h, WM_SETFONT, reinterpret_cast<WPARAM>(font_body_), TRUE);
        return h;
    }

    void on_create() {
        br_main_ = CreateSolidBrush(kBgMain);
        br_card_ = CreateSolidBrush(kBgCard);
        br_input_ = CreateSolidBrush(kBgInput);
        create_fonts();

        lbl_title_ = make_label(ID_TITLE, L"CLIPFORGE", font_title_);
        lbl_subtitle_ = make_label(ID_SUBTITLE, L"Поиск моментов и экспорт клипов для YouTube и Shorts", font_hint_);
        btn_support_ = make_button(ID_SUPPORT_BTN, L"♥ Поддержать разработчика");

        lbl_card1_ = make_label(ID_CARD1_TITLE, L"1  Источник видео", font_section_);
        lbl_path_ = make_label(ID_PATH_LABEL, L"Файл не выбран", font_body_, SS_PATHELLIPSIS);
        btn_history_ = make_button(ID_HISTORY_BTN, L"🕘 История");
        btn_choose_ = make_button(ID_CHOOSE_FILE_BTN, L"Выбрать видео");
        edit_url_ = make_edit(ID_URL_EDIT);
        SendMessageW(edit_url_, EM_SETCUEBANNER, TRUE,
                     reinterpret_cast<LPARAM>(L"Вставьте ссылку на YouTube, Twitch или прямой видеофайл (http/https)…"));
        SetWindowSubclass(edit_url_, url_edit_subclass, 1, reinterpret_cast<DWORD_PTR>(hwnd_));
        btn_quality_ = make_button(ID_QUALITY_BTN, L"720p");
        btn_url_ = make_button(ID_URL_BTN, L"Загрузить");
        lbl_url_hint_ = make_label(
            ID_URL_HINT,
            L"Поддерживаются YouTube, Twitch и прямые ссылки на MP4, MOV, MKV, WebM, AVI, M4V",
            font_hint_);

        btn_analyze_ = make_button(ID_ANALYZE_BTN, L"✦  Найти моменты");
        btn_mode_ = make_button(ID_MODE_BTN, L"Режим: Сцены");
        btn_len_ = make_button(ID_LEN_BTN, L"Длина: 22с");
        btn_sens_ = make_button(ID_SENS_BTN, L"Порог: Средн.");
        lbl_source_info_ = make_label(ID_SOURCE_INFO, L"Видео не выбрано", font_hint_);
        lbl_status_ = make_label(ID_STATUS_LABEL, L"Готово", font_hint_, SS_RIGHT);
        btn_cancel_ = make_button(ID_CANCEL_BTN, L"Отмена");
        EnableWindow(btn_cancel_, FALSE);

        list_clips_ = CreateWindowExW(
            0, WC_LISTVIEWW, L"",
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | LVS_REPORT | LVS_SHOWSELALWAYS,
            0, 0, 400, 200, hwnd_, reinterpret_cast<HMENU>(static_cast<INT_PTR>(ID_LISTVIEW)), hinst_, nullptr);
        SendMessageW(list_clips_, WM_SETFONT, reinterpret_cast<WPARAM>(font_body_), TRUE);
        ListView_SetExtendedListViewStyle(
            list_clips_, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
        ListView_SetBkColor(list_clips_, kBgTable);
        ListView_SetTextBkColor(list_clips_, kBgTable);
        ListView_SetTextColor(list_clips_, kTextPrimary);
        SetWindowTheme(list_clips_, L"DarkMode_Explorer", nullptr);
        himl_thumbs_ = ImageList_Create(sx(96), sx(54), ILC_COLOR24, 16, 16);
        if (himl_thumbs_) {
            ListView_SetImageList(list_clips_, himl_thumbs_, LVSIL_SMALL);
        }

        auto add_col = [&](int idx, const wchar_t* title, int width, int fmt) {
            LVCOLUMNW col{};
            col.mask = LVCF_TEXT | LVCF_WIDTH | LVCF_FMT;
            col.fmt = fmt;
            col.cx = sx(width);
            col.pszText = const_cast<wchar_t*>(title);
            ListView_InsertColumn(list_clips_, idx, &col);
        };
        add_col(0, L"Фрагмент", 460, LVCFMT_LEFT);
        add_col(1, L"Начало", 120, LVCFMT_CENTER);
        add_col(2, L"Конец", 120, LVCFMT_CENTER);
        add_col(3, L"Длительность", 130, LVCFMT_CENTER);

        lbl_card2_ = make_label(ID_CARD2_TITLE, L"Границы фрагмента", font_section_);
        lbl_start_ = make_label(ID_START_LABEL, L"Начало", font_body_);
        edit_start_ = make_edit(ID_START_EDIT);
        lbl_end_ = make_label(ID_END_LABEL, L"Конец", font_body_);
        edit_end_ = make_edit(ID_END_EDIT);
        btn_apply_ = make_button(ID_APPLY_BTN, L"Применить");
        btn_add_ = make_button(ID_ADD_BTN, L"+ Добавить");
        btn_delete_ = make_button(ID_DELETE_BTN, L"Удалить");
        btn_select_all_ = make_button(ID_SELECT_ALL_BTN, L"Выбрать все");
        btn_preview_ = make_button(ID_PREVIEW_BTN, L"▶ Предпросмотр");

        lbl_card3_ = make_label(ID_CARD3_TITLE, L"Формат", font_section_);
        radio_shorts_ = make_button(ID_RADIO_SHORTS, L"Shorts · 9:16");
        radio_youtube_ = make_button(ID_RADIO_YOUTUBE, L"YouTube · 16:9");
        btn_blur_ = make_button(ID_BLUR_BTN, L"Размытый фон");
        btn_fast_ = make_button(ID_FAST_BTN, L"Быстро (копия)");
        btn_folder_ = make_button(ID_FOLDER_BTN, L"Папка…");
        btn_publish_ = make_button(ID_PUBLISH_BTN, L"Опубликовать…");
        btn_export_ = make_button(ID_EXPORT_BTN, L"Экспортировать выбранные");

        lbl_sub_title_ = make_label(ID_SUB_TITLE, L"Субтитры", font_section_);
        btn_sub_file_ = make_button(ID_SUB_FILE_BTN, L"+ Файл (.srt / .ass)");
        btn_sub_clear_ = make_button(ID_SUB_CLEAR_BTN, L"✕");
        EnableWindow(btn_sub_clear_, FALSE);
        btn_sub_pos_ = make_button(ID_SUB_POS_BTN, L"Позиция: Низ");
        btn_sub_size_ = make_button(ID_SUB_SIZE_BTN, L"Размер: Средн.");
        lbl_sub_hint_ = make_label(ID_SUB_HINT, L"Не выбраны · можно добавить .srt или .ass", font_hint_, SS_PATHELLIPSIS);

        RECT rc{};
        GetClientRect(hwnd_, &rc);
        layout(rc.right - rc.left, rc.bottom - rc.top);
    }

    void layout(int w, int h) {
        int m = sx(22);
        int pad = sx(14);
        int y = m;
        int cw = w - 2 * m;

        MoveWindow(lbl_title_, m, y, sx(180), sx(32), TRUE);
        badge_rc_ = {m + sx(188), y + sx(6), m + sx(268), y + sx(28)};
        int sup_w = sx(210);
        MoveWindow(btn_support_, w - m - sup_w, y + sx(4), sup_w, sx(32), TRUE);
        y += sx(34);
        MoveWindow(lbl_subtitle_, m, y, cw - sup_w - sx(12), sx(18), TRUE);
        y += sx(28);

        // Card 1: Source
        int card1_h = sx(140);
        card1_rc_ = {m, y, w - m, y + card1_h};
        int cy = y + pad;
        int cx = m + pad;
        int inner_w = cw - 2 * pad;

        MoveWindow(lbl_card1_, cx, cy, inner_w, sx(20), TRUE);
        cy += sx(28);

        int btn_choose_w = sx(144);
        int btn_hist_w = sx(106);
        MoveWindow(lbl_path_, cx, cy + sx(6), inner_w - btn_choose_w - btn_hist_w - sx(18), sx(22), TRUE);
        MoveWindow(btn_history_, cx + inner_w - btn_choose_w - btn_hist_w - sx(8), cy, btn_hist_w, sx(32), TRUE);
        MoveWindow(btn_choose_, cx + inner_w - btn_choose_w, cy, btn_choose_w, sx(32), TRUE);
        cy += sx(40);

        int btn_url_w = sx(115);
        int btn_q_w = sx(68);
        MoveWindow(edit_url_, cx, cy, inner_w - btn_url_w - btn_q_w - sx(18), sx(30), TRUE);
        MoveWindow(btn_quality_, cx + inner_w - btn_url_w - btn_q_w - sx(8), cy, btn_q_w, sx(30), TRUE);
        MoveWindow(btn_url_, cx + inner_w - btn_url_w, cy, btn_url_w, sx(30), TRUE);
        cy += sx(36);

        MoveWindow(lbl_url_hint_, cx, cy, inner_w, sx(18), TRUE);
        y += card1_h + sx(12);

        // Analyze row
        int btn_an_w = sx(154);
        int ax = m;
        MoveWindow(btn_analyze_, ax, y, btn_an_w, sx(34), TRUE); ax += btn_an_w + sx(8);
        MoveWindow(btn_mode_, ax, y + sx(1), sx(116), sx(32), TRUE); ax += sx(122);
        MoveWindow(btn_len_, ax, y + sx(1), sx(90), sx(32), TRUE); ax += sx(96);
        MoveWindow(btn_sens_, ax, y + sx(1), sx(108), sx(32), TRUE); ax += sx(116);
        int cancel_w = sx(74);
        int status_w = sx(200);
        MoveWindow(btn_cancel_, w - m - cancel_w, y + sx(1), cancel_w, sx(32), TRUE);
        MoveWindow(lbl_status_, w - m - cancel_w - status_w - sx(8), y + sx(8), status_w, sx(20), TRUE);
        MoveWindow(lbl_source_info_, ax, y + sx(8),
                   std::max(sx(60), w - m - cancel_w - status_w - ax - sx(14)), sx(20), TRUE);
        y += sx(44);

        // Bottom cards heights
        int card2_h = sx(54);
        int card3_h = sx(96);
        int bottom_space = card2_h + card3_h + sx(20) + m;
        int table_card_h = std::max(sx(140), h - y - bottom_space);

        card_table_rc_ = {m, y, w - m, y + table_card_h};
        int lv_w = cw - sx(16);
        MoveWindow(list_clips_, m + sx(8), y + sx(8), lv_w, table_card_h - sx(16), TRUE);
        int col_s = sx(115);
        int col_e = sx(115);
        int col_l = sx(125);
        int col_t = std::max(sx(220), lv_w - col_s - col_e - col_l - sx(24));
        ListView_SetColumnWidth(list_clips_, 0, col_t);
        ListView_SetColumnWidth(list_clips_, 1, col_s);
        ListView_SetColumnWidth(list_clips_, 2, col_e);
        ListView_SetColumnWidth(list_clips_, 3, col_l);
        y += table_card_h + sx(10);

        // Card 2: Edit bounds
        card2_rc_ = {m, y, w - m, y + card2_h};
        int e_y = y + sx(11);
        int x = m + pad;
        MoveWindow(lbl_card2_, x, e_y + sx(5), sx(138), sx(22), TRUE);
        x += sx(144);
        MoveWindow(lbl_start_, x, e_y + sx(5), sx(50), sx(22), TRUE);
        x += sx(52);
        MoveWindow(edit_start_, x, e_y + sx(2), sx(76), sx(28), TRUE);
        x += sx(84);
        MoveWindow(lbl_end_, x, e_y + sx(5), sx(44), sx(22), TRUE);
        x += sx(46);
        MoveWindow(edit_end_, x, e_y + sx(2), sx(76), sx(28), TRUE);
        x += sx(84);
        MoveWindow(btn_apply_, x, e_y, sx(92), sx(32), TRUE);
        x += sx(98);
        MoveWindow(btn_add_, x, e_y, sx(92), sx(32), TRUE);
        x += sx(98);
        MoveWindow(btn_delete_, x, e_y, sx(78), sx(32), TRUE);
        x += sx(84);
        MoveWindow(btn_select_all_, x, e_y, sx(96), sx(32), TRUE);

        int prev_w = sx(132);
        MoveWindow(btn_preview_, w - m - pad - prev_w, e_y, prev_w, sx(32), TRUE);
        y += card2_h + sx(10);

        // Card 3: Export
        card3_rc_ = {m, y, w - m, y + card3_h};
        int x3 = m + pad;
        int y3 = y + sx(11);
        MoveWindow(lbl_card3_, x3, y3 + sx(5), sx(64), sx(22), TRUE);
        x3 += sx(68);
        MoveWindow(radio_shorts_, x3, y3, sx(114), sx(32), TRUE);
        x3 += sx(120);
        MoveWindow(radio_youtube_, x3, y3, sx(122), sx(32), TRUE);
        x3 += sx(128);
        MoveWindow(btn_blur_, x3, y3, sx(118), sx(32), TRUE);
        x3 += sx(124);
        MoveWindow(btn_fast_, x3, y3, sx(120), sx(32), TRUE);

        int exp_w = sx(195);
        int pub_w = sx(118);
        int fld_w = sx(80);
        int rx = w - m - pad;
        rx -= exp_w;
        MoveWindow(btn_export_, rx, y3, exp_w, sx(32), TRUE);
        rx -= sx(6) + pub_w;
        MoveWindow(btn_publish_, rx, y3, pub_w, sx(32), TRUE);
        rx -= sx(6) + fld_w;
        MoveWindow(btn_folder_, rx, y3, fld_w, sx(32), TRUE);

        // Card 3 Row 2: Subtitles
        int y4 = y + sx(52);
        int x4 = m + pad;
        MoveWindow(lbl_sub_title_, x4, y4 + sx(5), sx(76), sx(22), TRUE);
        x4 += sx(80);
        MoveWindow(btn_sub_file_, x4, y4, sx(160), sx(32), TRUE);
        x4 += sx(166);
        MoveWindow(btn_sub_clear_, x4, y4, sx(34), sx(32), TRUE);
        x4 += sx(42);
        MoveWindow(btn_sub_pos_, x4, y4, sx(132), sx(32), TRUE);
        x4 += sx(138);
        MoveWindow(btn_sub_size_, x4, y4, sx(138), sx(32), TRUE);
        x4 += sx(146);
        MoveWindow(lbl_sub_hint_, x4, y4 + sx(6), std::max(sx(80), w - m - pad - x4), sx(20), TRUE);

        InvalidateRect(hwnd_, nullptr, TRUE);
    }

    void post_event(AppEvent ev) {
        if (!alive_->load()) return;
        {
            std::lock_guard<std::mutex> lock(event_mutex_);
            event_queue_.push(std::move(ev));
        }
        PostMessageW(hwnd_, WM_APP_EVENT, 0, 0);
    }

    void start_worker(std::function<void()> fn) {
        if (worker_thread_.joinable()) {
            worker_thread_.join();
        }
        cancel_flag_->reset();
        worker_thread_ = std::thread(std::move(fn));
    }

    void set_busy(bool busy, const std::wstring& status_text) {
        busy_ = busy;
        SetWindowTextW(lbl_status_, status_text.c_str());
        EnableWindow(btn_analyze_, !busy);
        EnableWindow(btn_url_, !busy);
        EnableWindow(btn_quality_, !busy);
        EnableWindow(btn_export_, !busy);
        EnableWindow(btn_choose_, !busy);
        EnableWindow(btn_history_, !busy);
        EnableWindow(btn_folder_, !busy);
        EnableWindow(btn_cancel_, busy);
        InvalidateRect(btn_analyze_, nullptr, FALSE);
        InvalidateRect(btn_url_, nullptr, FALSE);
        InvalidateRect(btn_quality_, nullptr, FALSE);
        InvalidateRect(btn_export_, nullptr, FALSE);
        InvalidateRect(btn_choose_, nullptr, FALSE);
        InvalidateRect(btn_history_, nullptr, FALSE);
        InvalidateRect(btn_folder_, nullptr, FALSE);
        InvalidateRect(btn_cancel_, nullptr, FALSE);
    }

    std::wstring get_window_text(HWND h) const {
        int len = GetWindowTextLengthW(h);
        if (len <= 0) return L"";
        std::wstring s(static_cast<size_t>(len) + 1, L'\0');
        GetWindowTextW(h, s.data(), len + 1);
        s.resize(static_cast<size_t>(len));
        return s;
    }

    std::vector<int> selected_indices() const {
        std::vector<int> indices;
        int pos = -1;
        while ((pos = ListView_GetNextItem(list_clips_, pos, LVNI_SELECTED)) != -1) {
            indices.push_back(pos);
        }
        return indices;
    }

    void select_all_clips() {
        int count = ListView_GetItemCount(list_clips_);
        for (int i = 0; i < count; ++i) {
            ListView_SetItemState(list_clips_, i, LVIS_SELECTED, LVIS_SELECTED);
        }
    }

    void refresh_table(int selected = -1) {
        ListView_DeleteAllItems(list_clips_);
        if (himl_thumbs_) {
            ImageList_RemoveAll(himl_thumbs_);
        }
        int thumb_w = sx(96);
        int thumb_h = sx(54);
        for (int i = 0; i < static_cast<int>(clips_.size()); ++i) {
            const auto& clip = clips_[static_cast<size_t>(i)];
            std::wstring s_start = clipforge::format_time(clip.start);
            std::wstring s_end = clipforge::format_time(clip.end);
            std::wstring s_len = clipforge::format_time(clip.end - clip.start);

            int img_idx = -1;
            if (himl_thumbs_ && !clip.thumb_path.empty() && fs::exists(fs::path(clip.thumb_path))) {
                HBITMAP hBmp = static_cast<HBITMAP>(LoadImageW(
                    nullptr, clip.thumb_path.c_str(), IMAGE_BITMAP,
                    thumb_w, thumb_h, LR_LOADFROMFILE));
                if (hBmp) {
                    img_idx = ImageList_Add(himl_thumbs_, hBmp, nullptr);
                    DeleteObject(hBmp);
                }
            }

            LVITEMW item{};
            item.mask = (img_idx >= 0) ? (LVIF_TEXT | LVIF_IMAGE) : LVIF_TEXT;
            item.iItem = i;
            item.iImage = img_idx;
            item.pszText = const_cast<wchar_t*>(clip.title.c_str());
            ListView_InsertItem(list_clips_, &item);
            ListView_SetItemText(list_clips_, i, 1, const_cast<wchar_t*>(s_start.c_str()));
            ListView_SetItemText(list_clips_, i, 2, const_cast<wchar_t*>(s_end.c_str()));
            ListView_SetItemText(list_clips_, i, 3, const_cast<wchar_t*>(s_len.c_str()));
        }
        if (selected >= 0 && selected < static_cast<int>(clips_.size())) {
            ListView_SetItemState(list_clips_, selected, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
            ListView_EnsureVisible(list_clips_, selected, FALSE);
        }
    }

    void choose_file() {
        wchar_t file_buf[MAX_PATH * 4]{};
        OPENFILENAMEW ofn{};
        ofn.lStructSize = sizeof(ofn);
        ofn.hwndOwner = hwnd_;
        ofn.lpstrFilter = L"Видео (*.mp4;*.mov;*.mkv;*.webm;*.avi;*.m4v)\0*.mp4;*.mov;*.mkv;*.webm;*.avi;*.m4v\0Все файлы (*.*)\0*.*\0";
        ofn.lpstrFile = file_buf;
        ofn.nMaxFile = sizeof(file_buf) / sizeof(wchar_t);
        ofn.lpstrTitle = L"Выберите видео";
        ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;
        if (GetOpenFileNameW(&ofn)) {
            load_source(file_buf);
        }
    }

    void load_source(const std::wstring& path_str) {
        fs::path p(path_str);
        std::wstring ext = p.extension().wstring();
        for (wchar_t& ch : ext) {
            if (ch >= L'A' && ch <= L'Z') ch = static_cast<wchar_t>(ch - L'A' + L'a');
        }
        if (ext != L".mp4" && ext != L".mov" && ext != L".mkv" &&
            ext != L".webm" && ext != L".avi" && ext != L".m4v") {
            MessageBoxW(hwnd_, L"Выберите видео MP4, MOV, MKV, WebM, AVI или M4V.",
                        L"Неподдерживаемый формат", MB_ICONERROR | MB_OK);
            return;
        }
        if (!fs::is_regular_file(p)) {
            MessageBoxW(hwnd_, path_str.c_str(), L"Файл не найден", MB_ICONERROR | MB_OK);
            return;
        }
        source_ = path_str;
        source_url_.clear();
        current_history_id_.clear();
        SetWindowTextW(lbl_path_, p.filename().wstring().c_str());
        analyze();
    }

    void download_url() {
        if (busy_) return;
        std::wstring url = get_window_text(edit_url_);
        try {
            clipforge::validate_video_url(url);
        } catch (const std::exception& exc) {
            MessageBoxW(hwnd_, clipforge::utf8_to_wide(exc.what()).c_str(),
                        L"Ссылка не поддерживается", MB_ICONWARNING | MB_OK);
            return;
        }

        std::wstring tmp_dir = temp_dir_;
        int max_h = max_height_;
        auto alive = alive_;
        auto cancel = cancel_flag_;
        set_busy(true, L"Загружаю видео по ссылке…");

        start_worker([this, alive, cancel, url, tmp_dir, max_h]() {
            try {
                auto on_prog = [this, alive](const std::wstring& msg) {
                    if (!alive->load()) return;
                    AppEvent ev{};
                    ev.kind = AppEvent::Kind::Progress;
                    ev.message = msg;
                    post_event(std::move(ev));
                };
                std::wstring dest = clipforge::download_video_from_url(url, tmp_dir, max_h, cancel.get(), on_prog);
                dest = clipforge::move_to_persistent_cache(dest);
                if (!alive->load()) return;
                AppEvent ev{};
                ev.kind = AppEvent::Kind::Downloaded;
                ev.path = dest;
                ev.message = url;
                post_event(std::move(ev));
            } catch (const std::exception& exc) {
                if (!alive->load()) return;
                AppEvent ev{};
                ev.kind = AppEvent::Kind::Error;
                ev.message = clipforge::utf8_to_wide(exc.what());
                post_event(std::move(ev));
            }
        });
    }

    void analyze() {
        if (busy_) return;
        if (source_.empty() || !fs::exists(fs::path(source_))) {
            MessageBoxW(hwnd_, L"Сначала выберите видеофайл или загрузите ссылку.",
                        L"Нет видео", MB_ICONINFORMATION | MB_OK);
            return;
        }
        static constexpr double kLengths[] = {15.0, 22.0, 30.0, 60.0};
        static constexpr double kSceneThresholds[] = {0.20, 0.30, 0.42};
        static constexpr double kAudioDeltas[] = {2.5, 4.0, 6.5};

        double clip_len = kLengths[clip_len_idx_];
        double scene_thresh = kSceneThresholds[sens_idx_];
        double audio_delta = kAudioDeltas[sens_idx_];
        auto mode = detect_mode_;

        set_busy(true, mode == clipforge::DetectMode::Scenes
                           ? L"Проверяю видео и ищу смены сцен…"
                           : L"Анализирую громкость звука…");
        std::wstring path = source_;
        auto alive = alive_;
        auto cancel = cancel_flag_;

        start_worker([this, alive, cancel, path, mode, clip_len, scene_thresh, audio_delta]() {
            try {
                auto on_prog = [this, alive](const std::wstring& msg) {
                    if (!alive->load()) return;
                    AppEvent ev{};
                    ev.kind = AppEvent::Kind::Progress;
                    ev.message = msg;
                    post_event(std::move(ev));
                };
                auto info = clipforge::probe_video(path);
                std::vector<clipforge::Clip> clips;
                size_t count = 0;
                if (mode == clipforge::DetectMode::Scenes) {
                    auto times = clipforge::detect_scenes(path, scene_thresh, cancel.get(), on_prog);
                    count = times.size();
                    clips = clipforge::make_scene_candidates(times, info.duration, clip_len);
                } else {
                    if (!info.has_audio) {
                        throw std::runtime_error("В этом видео нет звуковой дорожки. Выберите режим «Сцены».");
                    }
                    auto samples = clipforge::detect_audio_peaks(path, cancel.get(), on_prog);
                    count = samples.size();
                    clips = clipforge::make_audio_candidates(samples, info.duration, clip_len, audio_delta);
                }
                int thumb_w = sx(96);
                int thumb_h = sx(54);
                std::wstring cache_dir = clipforge::get_cache_dir();
                for (size_t i = 0; i < clips.size(); ++i) {
                    if (cancel->is_cancelled() || !alive->load()) break;
                    on_prog(L"Создаю превью: " + std::to_wstring(i + 1) + L" / " + std::to_wstring(clips.size()));
                    double mid = (clips[i].start + clips[i].end) * 0.5;
                    std::wstring bmp = (fs::path(cache_dir) /
                                        (L"thumb_" + std::to_wstring(GetTickCount64()) + L"_" + std::to_wstring(i) + L".bmp")).wstring();
                    if (clipforge::extract_clip_thumbnail(path, mid, bmp, thumb_w, thumb_h, cancel.get())) {
                        clips[i].thumb_path = std::move(bmp);
                    }
                }
                if (!alive->load()) return;
                AppEvent ev{};
                ev.kind = AppEvent::Kind::Analyzed;
                ev.video_info = info;
                ev.clips = std::move(clips);
                ev.scene_count = count;
                post_event(std::move(ev));
            } catch (const std::exception& exc) {
                if (!alive->load()) return;
                AppEvent ev{};
                ev.kind = AppEvent::Kind::Error;
                ev.message = clipforge::utf8_to_wide(exc.what());
                post_event(std::move(ev));
            }
        });
    }

    void on_select_clip() {
        auto indices = selected_indices();
        if (indices.size() == 1) {
            const auto& clip = clips_[static_cast<size_t>(indices[0])];
            SetWindowTextW(edit_start_, clipforge::format_time(clip.start).c_str());
            SetWindowTextW(edit_end_, clipforge::format_time(clip.end).c_str());
        }
    }

    void update_clip() {
        auto indices = selected_indices();
        if (indices.size() != 1) {
            MessageBoxW(hwnd_, L"Для изменения выберите один фрагмент.",
                        L"Выберите фрагмент", MB_ICONINFORMATION | MB_OK);
            return;
        }
        try {
            double start = clipforge::parse_time(get_window_text(edit_start_));
            double end = clipforge::parse_time(get_window_text(edit_end_));
            if (end <= start || end > duration_) {
                throw std::invalid_argument("Конец должен быть позже начала и не выходить за длительность видео.");
            }
            int idx = indices[0];
            clips_[static_cast<size_t>(idx)].start = start;
            clips_[static_cast<size_t>(idx)].end = end;
            std::wstring bmp = (fs::path(temp_dir_) /
                                (L"thumb_" + std::to_wstring(++thumb_counter_) + L".bmp")).wstring();
            if (clipforge::extract_clip_thumbnail(source_, (start + end) * 0.5, bmp, sx(96), sx(54))) {
                clips_[static_cast<size_t>(idx)].thumb_path = std::move(bmp);
            }
            if (!current_history_id_.empty()) {
                clipforge::save_history_clips(current_history_id_, clips_);
            }
            refresh_table(idx);
        } catch (const std::exception& exc) {
            MessageBoxW(hwnd_, clipforge::utf8_to_wide(exc.what()).c_str(),
                        L"Проверьте границы", MB_ICONWARNING | MB_OK);
        }
    }

    void add_clip() {
        if (source_.empty() || duration_ <= 0.0) {
            MessageBoxW(hwnd_, L"Сначала загрузите и проанализируйте видео.",
                        L"Нет видео", MB_ICONINFORMATION | MB_OK);
            return;
        }
        try {
            double start = clipforge::parse_time(get_window_text(edit_start_));
            double end = clipforge::parse_time(get_window_text(edit_end_));
            if (end <= start || end > duration_) {
                throw std::invalid_argument("Конец должен быть позже начала и не выходить за длительность видео.");
            }
            clipforge::Clip c{start, end, L"Фрагмент вручную", 0, L""};
            std::wstring bmp = (fs::path(temp_dir_) /
                                (L"thumb_" + std::to_wstring(++thumb_counter_) + L".bmp")).wstring();
            if (clipforge::extract_clip_thumbnail(source_, (start + end) * 0.5, bmp, sx(96), sx(54))) {
                c.thumb_path = std::move(bmp);
            }
            clips_.push_back(std::move(c));
            if (!current_history_id_.empty()) {
                clipforge::save_history_clips(current_history_id_, clips_);
            }
            refresh_table(static_cast<int>(clips_.size()) - 1);
            SetWindowTextW(lbl_status_, L"Фрагмент добавлен.");
        } catch (const std::exception& exc) {
            MessageBoxW(hwnd_, clipforge::utf8_to_wide(exc.what()).c_str(),
                        L"Проверьте границы", MB_ICONWARNING | MB_OK);
        }
    }

    void delete_clips() {
        auto indices = selected_indices();
        if (indices.empty()) return;
        for (auto it = indices.rbegin(); it != indices.rend(); ++it) {
            clips_.erase(clips_.begin() + *it);
        }
        if (!current_history_id_.empty()) {
            clipforge::save_history_clips(current_history_id_, clips_);
        }
        refresh_table();
        SetWindowTextW(lbl_status_, L"Выбранные фрагменты удалены.");
    }

    void preview_clip() {
        auto indices = selected_indices();
        if (source_.empty() || indices.size() != 1) {
            MessageBoxW(hwnd_, L"Выберите один фрагмент.",
                        L"Предпросмотр", MB_ICONINFORMATION | MB_OK);
            return;
        }
        std::wstring player = clipforge::executable(L"ffplay");
        if (player.empty()) {
            MessageBoxW(hwnd_, L"Не найден ffplay (обычно входит в комплект FFmpeg).",
                        L"Предпросмотр недоступен", MB_ICONERROR | MB_OK);
            return;
        }

        const auto& clip = clips_[static_cast<size_t>(indices[0])];
        wchar_t start_buf[64], dur_buf[64];
        std::swprintf(start_buf, 64, L"%.3f", clip.start);
        std::swprintf(dur_buf, 64, L"%.3f", clip.end - clip.start);

        std::wstring cmd = L"\"" + player + L"\" -hide_banner -loglevel error -autoexit "
                           L"-window_title \"ClipForge — Предпросмотр\" -ss " +
                           start_buf + L" -t " + dur_buf + L" -i \"" + source_ + L"\"";
        STARTUPINFOW si{};
        si.cb = sizeof(si);
        PROCESS_INFORMATION pi{};
        if (CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE,
                           CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
            CloseHandle(pi.hProcess);
            CloseHandle(pi.hThread);
        } else {
            MessageBoxW(hwnd_, L"Не удалось запустить ffplay для предпросмотра.",
                        L"Ошибка предпросмотра", MB_ICONERROR | MB_OK);
        }
    }

    std::wstring pick_folder() {
        std::wstring chosen;
        IFileOpenDialog* pfd = nullptr;
        if (SUCCEEDED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&pfd)))) {
            DWORD options = 0;
            pfd->GetOptions(&options);
            pfd->SetOptions(options | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM);
            pfd->SetTitle(L"Куда сохранить клипы");
            if (SUCCEEDED(pfd->Show(hwnd_))) {
                IShellItem* item = nullptr;
                if (SUCCEEDED(pfd->GetResult(&item))) {
                    PWSTR pszPath = nullptr;
                    if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &pszPath)) && pszPath) {
                        chosen = pszPath;
                        CoTaskMemFree(pszPath);
                    }
                    item->Release();
                }
            }
            pfd->Release();
        }
        return chosen;
    }

    void choose_output_folder() {
        std::wstring chosen = pick_folder();
        if (!chosen.empty()) {
            output_dir_ = chosen;
            SetWindowTextW(lbl_status_, (L"Папка: " + fs::path(chosen).filename().wstring()).c_str());
        }
    }

    void copy_to_clipboard(const std::wstring& text) {
        if (!OpenClipboard(hwnd_)) return;
        EmptyClipboard();
        size_t bytes = (text.size() + 1) * sizeof(wchar_t);
        HGLOBAL hMem = GlobalAlloc(GMEM_MOVEABLE, bytes);
        if (hMem) {
            void* ptr = GlobalLock(hMem);
            if (ptr) {
                memcpy(ptr, text.c_str(), bytes);
                GlobalUnlock(hMem);
                SetClipboardData(CF_UNICODETEXT, hMem);
            }
        }
        CloseClipboard();
    }

    void open_support_dialog() {
        static const wchar_t* kSupportClass = L"ClipForgeSupportWnd";
        static bool registered = false;
        struct SupportState {
            ClipForgeWindow* owner;
            HBRUSH br_bg;
            HBRUSH br_card;
        };

        auto support_proc = [](HWND swnd, UINT msg, WPARAM wp, LPARAM lp) -> LRESULT {
            auto* st = reinterpret_cast<SupportState*>(GetWindowLongPtrW(swnd, GWLP_USERDATA));
            switch (msg) {
                case WM_NCCREATE: {
                    auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
                    st = static_cast<SupportState*>(cs->lpCreateParams);
                    SetWindowLongPtrW(swnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(st));
                    return TRUE;
                }
                case WM_ERASEBKGND: {
                    HDC hdc = reinterpret_cast<HDC>(wp);
                    RECT rc{};
                    GetClientRect(swnd, &rc);
                    FillRect(hdc, &rc, st->br_bg);
                    return 1;
                }
                case WM_CTLCOLORSTATIC: {
                    HDC hdc = reinterpret_cast<HDC>(wp);
                    SetBkMode(hdc, TRANSPARENT);
                    SetTextColor(hdc, kTextPrimary);
                    return reinterpret_cast<LRESULT>(st->br_bg);
                }
                case WM_DRAWITEM: {
                    auto* dis = reinterpret_cast<const DRAWITEMSTRUCT*>(lp);
                    HDC hdc = dis->hDC;
                    RECT rc = dis->rcItem;
                    bool accent = (dis->CtlID == 3001);
                    COLORREF bg = accent ? kAccent : kSecBtn;
                    if (dis->itemState & ODS_SELECTED) bg = accent ? kAccentHover : kSecBtnHover;
                    FillRect(hdc, &rc, st->br_bg);
                    HBRUSH br = CreateSolidBrush(bg);
                    HPEN pen = CreatePen(PS_SOLID, 1, accent ? bg : kBorderBtn);
                    HGDIOBJ ob = SelectObject(hdc, br);
                    HGDIOBJ op = SelectObject(hdc, pen);
                    RoundRect(hdc, rc.left, rc.top, rc.right - 1, rc.bottom - 1, 7, 7);
                    SelectObject(hdc, ob);
                    SelectObject(hdc, op);
                    DeleteObject(br);
                    DeleteObject(pen);
                    wchar_t buf[128]{};
                    GetWindowTextW(dis->hwndItem, buf, 128);
                    SetBkMode(hdc, TRANSPARENT);
                    SetTextColor(hdc, kTextWhite);
                    HGDIOBJ of = SelectObject(hdc, st->owner->font_body_bold_);
                    DrawTextW(hdc, buf, -1, &rc, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
                    SelectObject(hdc, of);
                    return TRUE;
                }
                case WM_COMMAND: {
                    int id = LOWORD(wp);
                    if (HIWORD(wp) == BN_CLICKED) {
                        if (id == 3001) {
                            ShellExecuteW(swnd, L"open", L"https://github.com/rafil050/ClipForge",
                                          nullptr, nullptr, SW_SHOWNORMAL);
                        } else if (id == 3002) {
                            st->owner->copy_to_clipboard(L"https://github.com/rafil050/ClipForge");
                            MessageBoxW(swnd, L"Ссылка на репозиторий скопирована в буфер обмена!",
                                        L"ClipForge", MB_ICONINFORMATION | MB_OK);
                        } else if (id == 3003) {
                            ShellExecuteW(swnd, L"open", L"https://github.com/rafil050",
                                          nullptr, nullptr, SW_SHOWNORMAL);
                        } else if (id == 3004) {
                            DestroyWindow(swnd);
                        }
                    }
                    return 0;
                }
                case WM_DESTROY:
                    if (st) {
                        DeleteObject(st->br_bg);
                        DeleteObject(st->br_card);
                        delete st;
                        SetWindowLongPtrW(swnd, GWLP_USERDATA, 0);
                    }
                    return 0;
            }
            return DefWindowProcW(swnd, msg, wp, lp);
        };

        if (!registered) {
            WNDCLASSEXW wc{};
            wc.cbSize = sizeof(wc);
            wc.lpfnWndProc = +support_proc;
            wc.hInstance = hinst_;
            wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
            wc.hIcon = static_cast<HICON>(LoadImageW(
                hinst_, MAKEINTRESOURCEW(IDI_APP_ICON), IMAGE_ICON,
                GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON), LR_DEFAULTCOLOR));
            wc.lpszClassName = kSupportClass;
            RegisterClassExW(&wc);
            registered = true;
        }

        auto* st = new SupportState{this, CreateSolidBrush(kBgMain), CreateSolidBrush(kBgCard)};
        int w = sx(460), h = sx(300);
        RECT prc{};
        GetWindowRect(hwnd_, &prc);
        int x = prc.left + (prc.right - prc.left - w) / 2;
        int y = prc.top + (prc.bottom - prc.top - h) / 2;

        HWND swnd = CreateWindowExW(
            0, kSupportClass, L"Поддержать разработчика — ClipForge",
            WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU,
            x, y, w, h, hwnd_, nullptr, hinst_, st);
        if (!swnd) {
            delete st;
            return;
        }

        BOOL dark = TRUE;
        if (FAILED(DwmSetWindowAttribute(swnd, 20, &dark, sizeof(dark)))) {
            DwmSetWindowAttribute(swnd, 19, &dark, sizeof(dark));
        }

        HWND t = CreateWindowExW(0, L"STATIC", L"♥ Поддержать разработчика",
                                 WS_CHILD | WS_VISIBLE | SS_LEFT,
                                 sx(22), sx(20), w - sx(44), sx(26), swnd, nullptr, hinst_, nullptr);
        SendMessageW(t, WM_SETFONT, reinterpret_cast<WPARAM>(font_section_), TRUE);

        HWND desc = CreateWindowExW(
            0, L"STATIC",
            L"ClipForge — бесплатный проект с открытым исходным кодом (@rafil050).\n\n"
            L"Если программа помогает вам делать нарезки быстрее, вы можете\n"
            L"поставить ★ звезду на GitHub или поделиться проектом с друзьями:",
            WS_CHILD | WS_VISIBLE | SS_LEFT,
            sx(22), sx(54), w - sx(44), sx(74), swnd, nullptr, hinst_, nullptr);
        SendMessageW(desc, WM_SETFONT, reinterpret_cast<WPARAM>(font_body_), TRUE);

        auto add_sbtn = [&](int id, const wchar_t* txt, int bx, int by, int bw, int bh) {
            HWND b = CreateWindowExW(0, L"BUTTON", txt,
                                     WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW,
                                     bx, by, bw, bh, swnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)),
                                     hinst_, nullptr);
            SendMessageW(b, WM_SETFONT, reinterpret_cast<WPARAM>(font_body_bold_), TRUE);
        };

        add_sbtn(3001, L"★ Поставить звезду на GitHub", sx(22), sx(138), w - sx(58), sx(34));
        add_sbtn(3002, L"Скопировать ссылку на проект", sx(22), sx(180), sx(215), sx(32));
        add_sbtn(3003, L"Профиль @rafil050", sx(245), sx(180), w - sx(281), sx(32));
        add_sbtn(3004, L"Закрыть", w - sx(130), sx(224), sx(94), sx(32));

        ShowWindow(swnd, SW_SHOW);
        UpdateWindow(swnd);
    }

    void load_from_history(const clipforge::HistoryEntry& entry) {
        if (busy_) return;
        if (!entry.source_path.empty() && fs::exists(fs::path(entry.source_path))) {
            source_ = entry.source_path;
            source_url_ = entry.original_url;
            current_history_id_ = entry.id;
            duration_ = entry.duration;

            std::wstring display = entry.original_url.empty()
                ? fs::path(entry.source_path).filename().wstring()
                : (L"Из истории: " + entry.title);
            SetWindowTextW(lbl_path_, display.c_str());
            if (!entry.original_url.empty()) {
                SetWindowTextW(edit_url_, entry.original_url.c_str());
            }
            SetWindowTextW(lbl_source_info_, entry.info_text.c_str());

            auto saved_clips = clipforge::load_history_clips(entry.id);
            if (!saved_clips.empty()) {
                clips_ = std::move(saved_clips);
                refresh_table();
                SetWindowTextW(lbl_status_, (L"Загружено из истории: фрагментов — " +
                                             std::to_wstring(clips_.size())).c_str());
                clipforge::upsert_history_entry(
                    entry.title, entry.source_path, entry.original_url,
                    entry.info_text, entry.duration);
            } else {
                analyze();
            }
        } else if (!entry.original_url.empty()) {
            SetWindowTextW(edit_url_, entry.original_url.c_str());
            if (MessageBoxW(hwnd_,
                            L"Кэш-файл этого видео был удалён.\nСкачать видео заново по сохранённой ссылке?",
                            L"ClipForge — История", MB_ICONQUESTION | MB_YESNO) == IDYES) {
                download_url();
            }
        } else {
            MessageBoxW(hwnd_, L"Локальный файл не найден на диске.",
                        L"ClipForge — История", MB_ICONWARNING | MB_OK);
        }
    }

    void open_history_dialog() {
        if (busy_) return;
        static const wchar_t* kHistClass = L"ClipForgeHistoryWnd";
        static bool registered = false;
        struct HistState {
            ClipForgeWindow* owner;
            HBRUSH br_bg;
            HWND lv;
            std::vector<clipforge::HistoryEntry> entries;
        };

        auto fill_lv = [](HistState* st) {
            ListView_DeleteAllItems(st->lv);
            st->entries = clipforge::load_history();
            for (int i = 0; i < static_cast<int>(st->entries.size()); ++i) {
                const auto& e = st->entries[static_cast<size_t>(i)];
                std::wstring kind = e.original_url.empty() ? L"Файл" : L"Ссылка";
                bool exists = !e.source_path.empty() && fs::exists(fs::path(e.source_path));
                std::wstring info = exists ? e.info_text : (e.info_text + L" (нет файла)");

                LVITEMW item{};
                item.mask = LVIF_TEXT;
                item.iItem = i;
                item.pszText = const_cast<wchar_t*>(e.title.c_str());
                ListView_InsertItem(st->lv, &item);
                ListView_SetItemText(st->lv, i, 1, const_cast<wchar_t*>(kind.c_str()));
                ListView_SetItemText(st->lv, i, 2, const_cast<wchar_t*>(info.c_str()));
                ListView_SetItemText(st->lv, i, 3, const_cast<wchar_t*>(e.last_used.c_str()));
            }
        };

        auto hist_proc = [](HWND hw, UINT msg, WPARAM wp, LPARAM lp) -> LRESULT {
            auto* st = reinterpret_cast<HistState*>(GetWindowLongPtrW(hw, GWLP_USERDATA));
            switch (msg) {
                case WM_NCCREATE: {
                    auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
                    st = static_cast<HistState*>(cs->lpCreateParams);
                    SetWindowLongPtrW(hw, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(st));
                    return TRUE;
                }
                case WM_ERASEBKGND: {
                    HDC hdc = reinterpret_cast<HDC>(wp);
                    RECT rc{};
                    GetClientRect(hw, &rc);
                    FillRect(hdc, &rc, st->br_bg);
                    return 1;
                }
                case WM_DRAWITEM: {
                    auto* dis = reinterpret_cast<const DRAWITEMSTRUCT*>(lp);
                    HDC hdc = dis->hDC;
                    RECT rc = dis->rcItem;
                    bool accent = (dis->CtlID == 4002);
                    bool danger = (dis->CtlID == 4003 || dis->CtlID == 4004);
                    COLORREF bg = accent ? kAccent : (danger ? RGB(60, 32, 42) : kSecBtn);
                    if (dis->itemState & ODS_SELECTED) {
                        bg = accent ? kAccentHover : (danger ? kDangerBtnHover : kSecBtnHover);
                    }
                    FillRect(hdc, &rc, st->br_bg);
                    HBRUSH br = CreateSolidBrush(bg);
                    HPEN pen = CreatePen(PS_SOLID, 1, accent ? bg : kBorderBtn);
                    HGDIOBJ ob = SelectObject(hdc, br);
                    HGDIOBJ op = SelectObject(hdc, pen);
                    RoundRect(hdc, rc.left, rc.top, rc.right - 1, rc.bottom - 1, 7, 7);
                    SelectObject(hdc, ob);
                    SelectObject(hdc, op);
                    DeleteObject(br);
                    DeleteObject(pen);
                    wchar_t buf[128]{};
                    GetWindowTextW(dis->hwndItem, buf, 128);
                    SetBkMode(hdc, TRANSPARENT);
                    SetTextColor(hdc, kTextWhite);
                    HGDIOBJ of = SelectObject(hdc, st->owner->font_body_bold_);
                    DrawTextW(hdc, buf, -1, &rc, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
                    SelectObject(hdc, of);
                    return TRUE;
                }
                case WM_NOTIFY: {
                    auto* nm = reinterpret_cast<NMHDR*>(lp);
                    if (nm->idFrom == 4001) {
                        if (nm->code == NM_CUSTOMDRAW) {
                            auto* cd = reinterpret_cast<NMLVCUSTOMDRAW*>(lp);
                            if (cd->nmcd.dwDrawStage == CDDS_PREPAINT) return CDRF_NOTIFYITEMDRAW;
                            if (cd->nmcd.dwDrawStage == CDDS_ITEMPREPAINT) {
                                int row = static_cast<int>(cd->nmcd.dwItemSpec);
                                bool sel = (ListView_GetItemState(st->lv, row, LVIS_SELECTED) & LVIS_SELECTED) != 0;
                                cd->clrText = sel ? kTextWhite : kTextPrimary;
                                cd->clrTextBk = sel ? kAccentSelected : ((row % 2 == 0) ? kBgTable : kBgTableAlt);
                                return CDRF_NEWFONT;
                            }
                        } else if (nm->code == NM_DBLCLK) {
                            PostMessageW(hw, WM_COMMAND, MAKEWPARAM(4002, BN_CLICKED), 0);
                        }
                    }
                    return 0;
                }
                case WM_COMMAND: {
                    int id = LOWORD(wp);
                    if (HIWORD(wp) == BN_CLICKED) {
                        int sel = ListView_GetNextItem(st->lv, -1, LVNI_SELECTED);
                        if (id == 4002) {
                            if (sel < 0 || sel >= static_cast<int>(st->entries.size())) {
                                MessageBoxW(hw, L"Выберите видео из списка.", L"История", MB_ICONINFORMATION | MB_OK);
                                return 0;
                            }
                            auto entry = st->entries[static_cast<size_t>(sel)];
                            auto* owner = st->owner;
                            DestroyWindow(hw);
                            owner->load_from_history(entry);
                        } else if (id == 4003) {
                            if (sel >= 0 && sel < static_cast<int>(st->entries.size())) {
                                clipforge::remove_history_entry(st->entries[static_cast<size_t>(sel)].id);
                                ListView_DeleteItem(st->lv, sel);
                                st->entries.erase(st->entries.begin() + sel);
                            }
                        } else if (id == 4004) {
                            if (MessageBoxW(hw, L"Очистить всю историю и удалить кэшированные видео?",
                                            L"Очистка истории", MB_ICONQUESTION | MB_YESNO) == IDYES) {
                                clipforge::clear_history();
                                ListView_DeleteAllItems(st->lv);
                                st->entries.clear();
                            }
                        } else if (id == 4005) {
                            DestroyWindow(hw);
                        }
                    }
                    return 0;
                }
                case WM_DESTROY:
                    if (st) {
                        DeleteObject(st->br_bg);
                        delete st;
                        SetWindowLongPtrW(hw, GWLP_USERDATA, 0);
                    }
                    return 0;
            }
            return DefWindowProcW(hw, msg, wp, lp);
        };

        if (!registered) {
            WNDCLASSEXW wc{};
            wc.cbSize = sizeof(wc);
            wc.lpfnWndProc = +hist_proc;
            wc.hInstance = hinst_;
            wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
            wc.hIcon = static_cast<HICON>(LoadImageW(
                hinst_, MAKEINTRESOURCEW(IDI_APP_ICON), IMAGE_ICON,
                GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON), LR_DEFAULTCOLOR));
            wc.lpszClassName = kHistClass;
            RegisterClassExW(&wc);
            registered = true;
        }

        auto* st = new HistState{this, CreateSolidBrush(kBgMain), nullptr, {}};
        int w = sx(820), h = sx(500);
        RECT prc{};
        GetWindowRect(hwnd_, &prc);
        int x = prc.left + (prc.right - prc.left - w) / 2;
        int y = prc.top + (prc.bottom - prc.top - h) / 2;

        HWND hw = CreateWindowExW(
            0, kHistClass, L"История видео — ClipForge",
            WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU,
            x, y, w, h, hwnd_, nullptr, hinst_, st);
        if (!hw) {
            delete st;
            return;
        }

        BOOL dark = TRUE;
        if (FAILED(DwmSetWindowAttribute(hw, 20, &dark, sizeof(dark)))) {
            DwmSetWindowAttribute(hw, 19, &dark, sizeof(dark));
        }

        st->lv = CreateWindowExW(
            0, WC_LISTVIEWW, L"",
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS,
            sx(16), sx(16), w - sx(48), h - sx(106),
            hw, reinterpret_cast<HMENU>(static_cast<INT_PTR>(4001)), hinst_, nullptr);
        SendMessageW(st->lv, WM_SETFONT, reinterpret_cast<WPARAM>(font_body_), TRUE);
        ListView_SetExtendedListViewStyle(st->lv, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
        ListView_SetBkColor(st->lv, kBgTable);
        ListView_SetTextBkColor(st->lv, kBgTable);
        ListView_SetTextColor(st->lv, kTextPrimary);
        SetWindowTheme(st->lv, L"DarkMode_Explorer", nullptr);

        auto add_hcol = [&](int idx, const wchar_t* title, int cw) {
            LVCOLUMNW col{};
            col.mask = LVCF_TEXT | LVCF_WIDTH | LVCF_FMT;
            col.fmt = LVCFMT_LEFT;
            col.cx = sx(cw);
            col.pszText = const_cast<wchar_t*>(title);
            ListView_InsertColumn(st->lv, idx, &col);
        };
        add_hcol(0, L"Видео / Ссылка", 270);
        add_hcol(1, L"Тип", 70);
        add_hcol(2, L"Параметры", 280);
        add_hcol(3, L"Дата", 125);

        fill_lv(st);

        auto add_hbtn = [&](int id, const wchar_t* txt, int bx, int bw) {
            HWND b = CreateWindowExW(0, L"BUTTON", txt,
                                     WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW,
                                     bx, h - sx(76), bw, sx(32),
                                     hw, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), hinst_, nullptr);
            SendMessageW(b, WM_SETFONT, reinterpret_cast<WPARAM>(font_body_bold_), TRUE);
        };
        add_hbtn(4002, L"Открыть и продолжить", sx(16), sx(190));
        add_hbtn(4003, L"Удалить", sx(214), sx(96));
        add_hbtn(4004, L"Очистить всё", sx(318), sx(124));
        add_hbtn(4005, L"Закрыть", w - sx(126), sx(94));

        ShowWindow(hw, SW_SHOW);
        UpdateWindow(hw);
    }

    void export_selected() {
        if (busy_) return;
        auto indices = selected_indices();
        if (indices.empty()) {
            MessageBoxW(hwnd_, L"Выберите один или несколько фрагментов для экспорта.",
                        L"Нет выбранных фрагментов", MB_ICONINFORMATION | MB_OK);
            return;
        }
        if (source_.empty()) return;

        if (output_dir_.empty() || !fs::exists(fs::path(output_dir_))) {
            std::wstring chosen = pick_folder();
            if (chosen.empty()) return;
            output_dir_ = chosen;
        }

        std::vector<clipforge::Clip> selected_clips;
        selected_clips.reserve(indices.size());
        for (int idx : indices) {
            selected_clips.push_back(clips_[static_cast<size_t>(idx)]);
        }
        clipforge::ExportMode exp_mode = clipforge::ExportMode::YouTube16x9;
        const wchar_t* tag = L"YouTube";
        if (fast_copy_) {
            exp_mode = clipforge::ExportMode::FastCopy;
            tag = L"Fast";
        } else if (shorts_aspect_) {
            exp_mode = blur_shorts_ ? clipforge::ExportMode::ShortsBlur : clipforge::ExportMode::ShortsCrop;
            tag = blur_shorts_ ? L"ShortsBlur" : L"Shorts";
        }
        std::wstring source = source_;
        std::wstring folder = output_dir_;
        clipforge::SubtitleOptions sub_opts{};
        if (!sub_path_.empty() && exp_mode != clipforge::ExportMode::FastCopy) {
            sub_opts.path = sub_path_;
            sub_opts.position = static_cast<clipforge::SubtitlePosition>(sub_pos_idx_);
            static constexpr int kFontSizes[] = {16, 22, 30, 38};
            sub_opts.font_size = kFontSizes[sub_size_idx_];
        }
        auto alive = alive_;
        auto cancel = cancel_flag_;

        set_busy(true, L"Экспортирую " + std::to_wstring(selected_clips.size()) + L" клип(ов)…");

        start_worker([this, alive, cancel, selected_clips, exp_mode, tag, source, folder, sub_opts]() {
            std::vector<std::wstring> outputs;
            try {
                for (size_t i = 0; i < selected_clips.size(); ++i) {
                    if (cancel->is_cancelled()) {
                        throw std::runtime_error("Операция отменена.");
                    }
                    if (alive->load()) {
                        AppEvent pev{};
                        pev.kind = AppEvent::Kind::Progress;
                        pev.message = L"Экспорт: " + std::to_wstring(i + 1) + L" / " +
                                      std::to_wstring(selected_clips.size());
                        post_event(std::move(pev));
                    }
                    const auto& clip = selected_clips[i];
                    std::wstring stamp = clipforge::format_time(clip.start);
                    for (wchar_t& ch : stamp) {
                        if (ch == L':') ch = L'-';
                    }
                    wchar_t stem_buf[128];
                    std::swprintf(stem_buf, 128, L"ClipForge_%02zu_%ls_%ls",
                                  i + 1, stamp.c_str(), tag);
                    std::wstring dest = clipforge::unique_output_path(folder, stem_buf);
                    const clipforge::SubtitleOptions* p_sub = sub_opts.path.empty() ? nullptr : &sub_opts;
                    clipforge::export_clip(source, clip, dest, exp_mode, cancel.get(), p_sub);
                    outputs.push_back(dest);
                }
                if (!alive->load()) return;
                AppEvent ev{};
                ev.kind = AppEvent::Kind::Exported;
                ev.exported_paths = std::move(outputs);
                post_event(std::move(ev));
            } catch (const std::exception& exc) {
                if (!alive->load()) return;
                AppEvent ev{};
                ev.kind = AppEvent::Kind::Error;
                ev.message = clipforge::utf8_to_wide(exc.what());
                post_event(std::move(ev));
            }
        });
    }

    void handle_events() {
        std::queue<AppEvent> local;
        {
            std::lock_guard<std::mutex> lock(event_mutex_);
            std::swap(local, event_queue_);
        }
        while (!local.empty()) {
            AppEvent ev = std::move(local.front());
            local.pop();

            switch (ev.kind) {
                case AppEvent::Kind::Progress:
                    if (busy_) {
                        SetWindowTextW(lbl_status_, ev.message.c_str());
                    }
                    break;

                case AppEvent::Kind::Error:
                    set_busy(false, L"Операция остановлена.");
                    if (ev.message.find(L"YouTube запросил авторизацию") != std::wstring::npos) {
                        if (MessageBoxW(
                                hwnd_,
                                L"YouTube запросил авторизацию.\n\n"
                                L"Открыть встроенный браузер, чтобы войти в ваш YouTube-аккаунт?\n"
                                L"После входа программа сама сохранит cookies и больше не придётся переносить их вручную.",
                                L"ClipForge — Вход в YouTube",
                                MB_ICONQUESTION | MB_YESNO) == IDYES) {
                            clipforge::open_publish_browser(hwnd_, hinst_, last_exported_, L"https://www.youtube.com");
                        }
                    } else {
                        MessageBoxW(hwnd_, ev.message.c_str(), L"ClipForge", MB_ICONERROR | MB_OK);
                    }
                    break;

                case AppEvent::Kind::Downloaded:
                    source_ = ev.path;
                    source_url_ = ev.message;
                    current_history_id_.clear();
                    SetWindowTextW(lbl_path_, (L"Загружено: " + fs::path(ev.path).filename().wstring()).c_str());
                    set_busy(false, L"Файл загружен, начинаю анализ…");
                    analyze();
                    break;

                case AppEvent::Kind::Analyzed: {
                    duration_ = ev.video_info.duration;
                    clips_ = std::move(ev.clips);
                    std::wstring info_str = std::to_wstring(ev.video_info.width) + L"×" +
                                            std::to_wstring(ev.video_info.height) + L" · " +
                                            clipforge::format_time(duration_) +
                                            L" · найдено моментов: " + std::to_wstring(clips_.size());
                    SetWindowTextW(lbl_source_info_, info_str.c_str());
                    std::wstring title = source_url_.empty()
                        ? fs::path(source_).filename().wstring()
                        : source_url_;
                    current_history_id_ = clipforge::upsert_history_entry(
                        title, source_, source_url_, info_str, duration_);
                    clipforge::save_history_clips(current_history_id_, clips_);
                    refresh_table();
                    if (clips_.empty()) {
                        SetWindowTextW(edit_start_, L"00:00");
                        SetWindowTextW(edit_end_, clipforge::format_time(std::min(30.0, duration_)).c_str());
                    }
                    set_busy(false, L"Готово: кандидатов — " + std::to_wstring(clips_.size()) +
                                        L". Можно добавить отрезок вручную.");
                    break;
                }

                case AppEvent::Kind::Exported: {
                    last_exported_ = ev.exported_paths;
                    std::wstring names;
                    for (const auto& p : ev.exported_paths) {
                        if (!names.empty()) names += L"\n";
                        names += p;
                    }
                    set_busy(false, L"Экспорт завершён: " + std::to_wstring(ev.exported_paths.size()) + L" клип(ов).");
                    std::wstring msg = L"Сохранено:\n" + names +
                                       L"\n\nОткрыть встроенный браузер для публикации?";
                    if (MessageBoxW(hwnd_, msg.c_str(), L"Экспорт завершён", MB_ICONINFORMATION | MB_YESNO) == IDYES) {
                        clipforge::open_publish_browser(hwnd_, hinst_, last_exported_, L"https://www.youtube.com/upload");
                    }
                    break;
                }
            }
        }
    }

    void draw_owner_button(const DRAWITEMSTRUCT* dis) {
        HDC hdc = dis->hDC;
        RECT rc = dis->rcItem;
        UINT id = dis->CtlID;
        bool is_accent = (id == ID_ANALYZE_BTN || id == ID_EXPORT_BTN);
        bool is_pill = (id == ID_RADIO_SHORTS || id == ID_RADIO_YOUTUBE ||
                        id == ID_BLUR_BTN || id == ID_FAST_BTN);
        bool pill_active = (id == ID_RADIO_SHORTS && shorts_aspect_ && !fast_copy_) ||
                           (id == ID_RADIO_YOUTUBE && !shorts_aspect_ && !fast_copy_) ||
                           (id == ID_BLUR_BTN && blur_shorts_ && shorts_aspect_ && !fast_copy_) ||
                           (id == ID_FAST_BTN && fast_copy_);
        bool disabled = (dis->itemState & ODS_DISABLED) != 0;
        bool pressed = (dis->itemState & ODS_SELECTED) != 0;

        HoverState* hover_state = nullptr;
        DWORD_PTR ref_data = 0;
        bool hovered = false;
        if (GetWindowSubclass(dis->hwndItem, hover_button_subclass, 1, &ref_data) && ref_data) {
            hover_state = reinterpret_cast<HoverState*>(ref_data);
            hovered = hover_state->hovered;
        }

        COLORREF bg = kSecBtn;
        COLORREF border = kBorderBtn;
        COLORREF fg = kTextPrimary;

        if (is_accent) {
            bg = disabled ? kAccentDisabled : (pressed || hovered ? kAccentHover : kAccent);
            border = bg;
            fg = disabled ? kTextHint : kTextWhite;
        } else if (is_pill) {
            if (pill_active) {
                bg = kAccentSelected;
                border = kAccent;
                fg = kTextWhite;
            } else {
                bg = hovered ? kSecBtnHover : kBgTable;
                border = kBorderBtn;
                fg = kTextSubtle;
            }
        } else if (id == ID_DELETE_BTN || id == ID_CANCEL_BTN) {
            bg = disabled ? kAccentDisabled : ((pressed || hovered) ? kDangerBtnHover : kSecBtn);
            border = (!disabled && hovered) ? kDangerBtnHover : kBorderBtn;
            fg = disabled ? kTextHint : kTextPrimary;
        } else {
            bg = disabled ? kAccentDisabled : (pressed || hovered ? kSecBtnHover : kSecBtn);
            border = kBorderBtn;
            fg = disabled ? kTextHint : kTextPrimary;
        }

        bool on_card = (id != ID_ANALYZE_BTN && id != ID_MODE_BTN && id != ID_LEN_BTN &&
                        id != ID_SENS_BTN && id != ID_SUPPORT_BTN && id != ID_CANCEL_BTN);
        FillRect(hdc, &rc, on_card ? br_card_ : br_main_);

        HBRUSH btn_br = CreateSolidBrush(bg);
        HPEN btn_pen = CreatePen(PS_SOLID, 1, border);
        HGDIOBJ old_br = SelectObject(hdc, btn_br);
        HGDIOBJ old_pen = SelectObject(hdc, btn_pen);
        RoundRect(hdc, rc.left, rc.top, rc.right - 1, rc.bottom - 1, sx(7), sx(7));
        SelectObject(hdc, old_br);
        SelectObject(hdc, old_pen);
        DeleteObject(btn_br);
        DeleteObject(btn_pen);

        wchar_t text[128]{};
        GetWindowTextW(dis->hwndItem, text, 128);
        SetBkMode(hdc, TRANSPARENT);
        SetTextColor(hdc, fg);
        HGDIOBJ old_font = SelectObject(hdc, font_body_bold_);
        DrawTextW(hdc, text, -1, &rc, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        SelectObject(hdc, old_font);
    }

    LRESULT handle_listview_custom_draw(NMLVCUSTOMDRAW* cd) {
        switch (cd->nmcd.dwDrawStage) {
            case CDDS_PREPAINT:
                return CDRF_NOTIFYITEMDRAW;
            case CDDS_ITEMPREPAINT: {
                int row = static_cast<int>(cd->nmcd.dwItemSpec);
                bool selected = (ListView_GetItemState(list_clips_, row, LVIS_SELECTED) & LVIS_SELECTED) != 0;
                if (selected) {
                    cd->clrText = kTextWhite;
                    cd->clrTextBk = kAccentSelected;
                } else {
                    cd->clrText = kTextPrimary;
                    cd->clrTextBk = (row % 2 == 0) ? kBgTable : kBgTableAlt;
                }
                return CDRF_NEWFONT;
            }
            default:
                return CDRF_DODEFAULT;
        }
    }

    LRESULT handle_message(UINT msg, WPARAM wparam, LPARAM lparam) {
        switch (msg) {
            case WM_CREATE:
                on_create();
                return 0;

            case WM_GETMINMAXINFO: {
                auto* mmi = reinterpret_cast<MINMAXINFO*>(lparam);
                int max_screen_w = std::max(640, GetSystemMetrics(SM_CXSCREEN) - 40);
                mmi->ptMinTrackSize.x = std::min(sx(980), max_screen_w);
                mmi->ptMinTrackSize.y = std::min(sx(640), std::max(480, GetSystemMetrics(SM_CYSCREEN) - 40));
                return 0;
            }

            case WM_SIZE:
                layout(LOWORD(lparam), HIWORD(lparam));
                return 0;

            case WM_ERASEBKGND: {
                HDC hdc = reinterpret_cast<HDC>(wparam);
                RECT rc{};
                GetClientRect(hwnd_, &rc);
                FillRect(hdc, &rc, br_main_);

                auto fill_card = [&](const RECT& crc) {
                    HPEN pen = CreatePen(PS_SOLID, 1, kBorderCard);
                    HGDIOBJ old_br = SelectObject(hdc, br_card_);
                    HGDIOBJ old_pen = SelectObject(hdc, pen);
                    RoundRect(hdc, crc.left, crc.top, crc.right, crc.bottom, sx(10), sx(10));
                    SelectObject(hdc, old_br);
                    SelectObject(hdc, old_pen);
                    DeleteObject(pen);
                };
                fill_card(card1_rc_);
                fill_card(card_table_rc_);
                fill_card(card2_rc_);
                fill_card(card3_rc_);

                // Draw "C++ NATIVE" badge next to title
                HBRUSH badge_br = CreateSolidBrush(kAccentSelected);
                HPEN badge_pen = CreatePen(PS_SOLID, 1, kAccent);
                HGDIOBJ old_br = SelectObject(hdc, badge_br);
                HGDIOBJ old_pen = SelectObject(hdc, badge_pen);
                RoundRect(hdc, badge_rc_.left, badge_rc_.top, badge_rc_.right, badge_rc_.bottom, sx(6), sx(6));
                SelectObject(hdc, old_br);
                SelectObject(hdc, old_pen);
                DeleteObject(badge_br);
                DeleteObject(badge_pen);

                SetBkMode(hdc, TRANSPARENT);
                SetTextColor(hdc, kTextWhite);
                HGDIOBJ old_f = SelectObject(hdc, font_hint_);
                DrawTextW(hdc, L"C++ NATIVE", -1, &badge_rc_, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
                SelectObject(hdc, old_f);
                return 1;
            }

            case WM_CTLCOLORSTATIC:
            case WM_CTLCOLORBTN: {
                HDC hdc = reinterpret_cast<HDC>(wparam);
                HWND ctrl = reinterpret_cast<HWND>(lparam);
                int id = GetDlgCtrlID(ctrl);
                SetBkMode(hdc, TRANSPARENT);
                if (id == ID_TITLE || id == ID_CARD1_TITLE || id == ID_CARD2_TITLE ||
                    id == ID_CARD3_TITLE || id == ID_SUB_TITLE) {
                    SetTextColor(hdc, kTextWhite);
                } else if (id == ID_SUBTITLE || id == ID_SOURCE_INFO || id == ID_STATUS_LABEL || id == ID_SUB_HINT) {
                    SetTextColor(hdc, kTextHint);
                } else if (id == ID_URL_HINT) {
                    SetTextColor(hdc, kTextSubtle);
                } else {
                    SetTextColor(hdc, kTextPrimary);
                }
                bool on_main = (id == ID_TITLE || id == ID_SUBTITLE || id == ID_SOURCE_INFO || id == ID_STATUS_LABEL);
                return reinterpret_cast<LRESULT>(on_main ? br_main_ : br_card_);
            }

            case WM_CTLCOLOREDIT: {
                HDC hdc = reinterpret_cast<HDC>(wparam);
                SetTextColor(hdc, kTextPrimary);
                SetBkColor(hdc, kBgInput);
                return reinterpret_cast<LRESULT>(br_input_);
            }

            case WM_DRAWITEM:
                draw_owner_button(reinterpret_cast<const DRAWITEMSTRUCT*>(lparam));
                return TRUE;

            case WM_NOTIFY: {
                auto* nm = reinterpret_cast<NMHDR*>(lparam);
                if (nm->idFrom == ID_LISTVIEW) {
                    if (nm->code == NM_CUSTOMDRAW) {
                        return handle_listview_custom_draw(reinterpret_cast<NMLVCUSTOMDRAW*>(lparam));
                    } else if (nm->code == LVN_ITEMCHANGED) {
                        on_select_clip();
                    } else if (nm->code == LVN_KEYDOWN) {
                        auto* kd = reinterpret_cast<NMLVKEYDOWN*>(lparam);
                        if (kd->wVKey == VK_DELETE) {
                            delete_clips();
                        } else if (kd->wVKey == 'A' && (GetKeyState(VK_CONTROL) & 0x8000)) {
                            select_all_clips();
                        }
                    }
                }
                return 0;
            }

            case WM_COMMAND: {
                int id = LOWORD(wparam);
                if (HIWORD(wparam) == BN_CLICKED) {
                    switch (id) {
                        case ID_HISTORY_BTN: open_history_dialog(); break;
                        case ID_CHOOSE_FILE_BTN: choose_file(); break;
                        case ID_QUALITY_BTN:
                            max_height_ = (max_height_ == 720) ? 1080 : 720;
                            SetWindowTextW(btn_quality_, max_height_ == 720 ? L"720p" : L"1080p");
                            break;
                        case ID_URL_BTN: download_url(); break;
                        case ID_CANCEL_BTN:
                            if (busy_) {
                                SetWindowTextW(lbl_status_, L"Отменяю…");
                                EnableWindow(btn_cancel_, FALSE);
                                cancel_flag_->cancel();
                            }
                            break;
                        case ID_ANALYZE_BTN: analyze(); break;
                        case ID_MODE_BTN:
                            detect_mode_ = (detect_mode_ == clipforge::DetectMode::Scenes)
                                               ? clipforge::DetectMode::AudioPeaks
                                               : clipforge::DetectMode::Scenes;
                            SetWindowTextW(btn_mode_, detect_mode_ == clipforge::DetectMode::Scenes
                                                          ? L"Режим: Сцены"
                                                          : L"Режим: Звук");
                            break;
                        case ID_LEN_BTN: {
                            clip_len_idx_ = (clip_len_idx_ + 1) % 4;
                            static const wchar_t* kLenLabels[] = {L"Длина: 15с", L"Длина: 22с", L"Длина: 30с", L"Длина: 60с"};
                            SetWindowTextW(btn_len_, kLenLabels[clip_len_idx_]);
                            break;
                        }
                        case ID_SENS_BTN: {
                            sens_idx_ = (sens_idx_ + 1) % 3;
                            static const wchar_t* kSensLabels[] = {L"Порог: Высок.", L"Порог: Средн.", L"Порог: Низк."};
                            SetWindowTextW(btn_sens_, kSensLabels[sens_idx_]);
                            break;
                        }
                        case ID_APPLY_BTN: update_clip(); break;
                        case ID_ADD_BTN: add_clip(); break;
                        case ID_DELETE_BTN: delete_clips(); break;
                        case ID_SELECT_ALL_BTN: select_all_clips(); break;
                        case ID_PREVIEW_BTN: preview_clip(); break;
                        case ID_RADIO_SHORTS:
                            shorts_aspect_ = true;
                            fast_copy_ = false;
                            InvalidateRect(radio_shorts_, nullptr, FALSE);
                            InvalidateRect(radio_youtube_, nullptr, FALSE);
                            InvalidateRect(btn_blur_, nullptr, FALSE);
                            InvalidateRect(btn_fast_, nullptr, FALSE);
                            break;
                        case ID_RADIO_YOUTUBE:
                            shorts_aspect_ = false;
                            fast_copy_ = false;
                            InvalidateRect(radio_shorts_, nullptr, FALSE);
                            InvalidateRect(radio_youtube_, nullptr, FALSE);
                            InvalidateRect(btn_blur_, nullptr, FALSE);
                            InvalidateRect(btn_fast_, nullptr, FALSE);
                            break;
                        case ID_BLUR_BTN:
                            blur_shorts_ = !blur_shorts_;
                            shorts_aspect_ = true;
                            fast_copy_ = false;
                            InvalidateRect(radio_shorts_, nullptr, FALSE);
                            InvalidateRect(radio_youtube_, nullptr, FALSE);
                            InvalidateRect(btn_blur_, nullptr, FALSE);
                            InvalidateRect(btn_fast_, nullptr, FALSE);
                            break;
                        case ID_FAST_BTN:
                            fast_copy_ = !fast_copy_;
                            InvalidateRect(radio_shorts_, nullptr, FALSE);
                            InvalidateRect(radio_youtube_, nullptr, FALSE);
                            InvalidateRect(btn_blur_, nullptr, FALSE);
                            InvalidateRect(btn_fast_, nullptr, FALSE);
                            break;
                        case ID_FOLDER_BTN: choose_output_folder(); break;
                        case ID_PUBLISH_BTN:
                            if (last_exported_.empty() && !selected_indices().empty()) {
                                if (MessageBoxW(hwnd_,
                                                L"Выбранные фрагменты ещё не экспортированы в MP4.\n"
                                                L"Сначала экспортировать их, чтобы они сразу появились в браузере?",
                                                L"Публикация", MB_ICONQUESTION | MB_YESNO) == IDYES) {
                                    export_selected();
                                    break;
                                }
                            }
                            clipforge::open_publish_browser(hwnd_, hinst_, last_exported_);
                            break;
                        case ID_SUPPORT_BTN:
                            open_support_dialog();
                            break;
                        case ID_SUB_FILE_BTN: {
                            wchar_t sub_buf[MAX_PATH * 4]{};
                            OPENFILENAMEW ofn{};
                            ofn.lStructSize = sizeof(ofn);
                            ofn.hwndOwner = hwnd_;
                            ofn.lpstrFilter = L"Субтитры (*.srt;*.ass;*.vtt)\0*.srt;*.ass;*.vtt\0Все файлы (*.*)\0*.*\0";
                            ofn.lpstrFile = sub_buf;
                            ofn.nMaxFile = sizeof(sub_buf) / sizeof(wchar_t);
                            ofn.lpstrTitle = L"Выберите файл субтитров";
                            ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;
                            if (GetOpenFileNameW(&ofn)) {
                                sub_path_ = sub_buf;
                                std::wstring fname = fs::path(sub_path_).filename().wstring();
                                SetWindowTextW(btn_sub_file_, fname.c_str());
                                EnableWindow(btn_sub_clear_, TRUE);
                                InvalidateRect(btn_sub_clear_, nullptr, FALSE);
                                SetWindowTextW(lbl_sub_hint_, (L"Выбраны: " + fname).c_str());
                                if (fast_copy_) {
                                    fast_copy_ = false;
                                    InvalidateRect(radio_shorts_, nullptr, FALSE);
                                    InvalidateRect(radio_youtube_, nullptr, FALSE);
                                    InvalidateRect(btn_blur_, nullptr, FALSE);
                                    InvalidateRect(btn_fast_, nullptr, FALSE);
                                }
                            }
                            break;
                        }
                        case ID_SUB_CLEAR_BTN:
                            sub_path_.clear();
                            SetWindowTextW(btn_sub_file_, L"+ Файл (.srt / .ass)");
                            EnableWindow(btn_sub_clear_, FALSE);
                            InvalidateRect(btn_sub_clear_, nullptr, FALSE);
                            SetWindowTextW(lbl_sub_hint_, L"Не выбраны · можно добавить .srt или .ass");
                            break;
                        case ID_SUB_POS_BTN: {
                            sub_pos_idx_ = (sub_pos_idx_ + 1) % 3;
                            static const wchar_t* kPosLabels[] = {
                                L"Позиция: Низ", L"Позиция: Центр", L"Позиция: Верх"
                            };
                            SetWindowTextW(btn_sub_pos_, kPosLabels[sub_pos_idx_]);
                            break;
                        }
                        case ID_SUB_SIZE_BTN: {
                            sub_size_idx_ = (sub_size_idx_ + 1) % 4;
                            static const wchar_t* kSizeLabels[] = {
                                L"Размер: Мелк.", L"Размер: Средн.", L"Размер: Крупн.", L"Размер: Огромн."
                            };
                            SetWindowTextW(btn_sub_size_, kSizeLabels[sub_size_idx_]);
                            break;
                        }
                        case ID_EXPORT_BTN: export_selected(); break;
                        default: break;
                    }
                }
                return 0;
            }

            case WM_APP_EVENT:
                handle_events();
                return 0;

            case WM_DESTROY:
                alive_->store(false);
                cancel_flag_->cancel();
                if (worker_thread_.joinable()) {
                    worker_thread_.join();
                }
                PostQuitMessage(0);
                return 0;
        }
        return DefWindowProcW(hwnd_, msg, wparam, lparam);
    }

    static LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
        ClipForgeWindow* self = nullptr;
        if (msg == WM_NCCREATE) {
            auto* cs = reinterpret_cast<CREATESTRUCTW*>(lparam);
            self = static_cast<ClipForgeWindow*>(cs->lpCreateParams);
            self->hwnd_ = hwnd;
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        } else {
            self = reinterpret_cast<ClipForgeWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        }
        if (self) {
            return self->handle_message(msg, wparam, lparam);
        }
        return DefWindowProcW(hwnd, msg, wparam, lparam);
    }
};

}  // namespace

int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE, PWSTR, int) {
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    INITCOMMONCONTROLSEX icc{sizeof(icc), ICC_LISTVIEW_CLASSES | ICC_STANDARD_CLASSES};
    InitCommonControlsEx(&icc);

    ClipForgeWindow window(hInstance);
    if (!window.create()) {
        CoUninitialize();
        return 1;
    }

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (!IsDialogMessageW(window.hwnd(), &msg)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }

    CoUninitialize();
    return static_cast<int>(msg.wParam);
}
