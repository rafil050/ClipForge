#pragma once

#include <windows.h>

#include <string>
#include <vector>

namespace clipforge {

// Opens (or focuses) the built-in WebView2 browser window for logging in
// and uploading exported clips to YouTube Studio / TikTok / VK.
void open_publish_browser(
    HWND parent_hwnd,
    HINSTANCE hinst,
    const std::vector<std::wstring>& clip_paths,
    const std::wstring& initial_url = L"https://www.youtube.com/upload");

}  // namespace clipforge
