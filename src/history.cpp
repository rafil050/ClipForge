#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include "history.hpp"

#include <windows.h>

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace fs = std::filesystem;

namespace clipforge {
namespace {

std::wstring get_app_data_dir() {
    wchar_t local_app[MAX_PATH]{};
    DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", local_app, MAX_PATH);
    fs::path dir = (n > 0 && n < MAX_PATH) ? (fs::path(local_app) / L"ClipForge") : fs::temp_directory_path();
    std::error_code ec;
    fs::create_directories(dir, ec);
    return dir.wstring();
}

std::wstring get_history_file() {
    return (fs::path(get_app_data_dir()) / L"history.tsv").wstring();
}

std::wstring current_timestamp_str() {
    SYSTEMTIME st{};
    GetLocalTime(&st);
    wchar_t buf[64];
    std::swprintf(buf, 64, L"%02d.%02d.%04d %02d:%02d",
                  st.wDay, st.wMonth, st.wYear, st.wHour, st.wMinute);
    return buf;
}

std::string sanitize_field(const std::wstring& w) {
    std::string s = wide_to_utf8(w);
    for (char& c : s) {
        if (c == '\t' || c == '\r' || c == '\n') c = ' ';
    }
    return s;
}

std::vector<std::string> split_tabs(const std::string& line) {
    std::vector<std::string> parts;
    size_t start = 0;
    while (true) {
        size_t pos = line.find('\t', start);
        if (pos == std::string::npos) {
            parts.push_back(line.substr(start));
            break;
        }
        parts.push_back(line.substr(start, pos - start));
        start = pos + 1;
    }
    return parts;
}

std::wstring make_id() {
    SYSTEMTIME st{};
    GetLocalTime(&st);
    wchar_t buf[64];
    std::swprintf(buf, 64, L"%04d%02d%02d_%02d%02d%02d_%03d",
                  st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
    return buf;
}

}  // namespace

std::wstring get_cache_dir() {
    fs::path dir = fs::path(get_app_data_dir()) / L"Cache";
    std::error_code ec;
    fs::create_directories(dir, ec);
    return dir.wstring();
}

std::vector<HistoryEntry> load_history() {
    std::vector<HistoryEntry> entries;
    std::ifstream in(fs::path(get_history_file()), std::ios::binary);
    if (!in) return entries;

    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty()) continue;
        auto cols = split_tabs(line);
        if (cols.size() < 7) continue;
        HistoryEntry e{};
        e.id = utf8_to_wide(cols[0]);
        e.title = utf8_to_wide(cols[1]);
        e.source_path = utf8_to_wide(cols[2]);
        e.original_url = utf8_to_wide(cols[3]);
        e.info_text = utf8_to_wide(cols[4]);
        e.last_used = utf8_to_wide(cols[5]);
        try {
            e.duration = std::stod(cols[6]);
        } catch (...) {
            e.duration = 0.0;
        }
        entries.push_back(std::move(e));
    }
    return entries;
}

void save_history(const std::vector<HistoryEntry>& entries) {
    std::ofstream out(fs::path(get_history_file()), std::ios::binary | std::ios::trunc);
    if (!out) return;
    for (const auto& e : entries) {
        out << sanitize_field(e.id) << '\t'
            << sanitize_field(e.title) << '\t'
            << sanitize_field(e.source_path) << '\t'
            << sanitize_field(e.original_url) << '\t'
            << sanitize_field(e.info_text) << '\t'
            << sanitize_field(e.last_used) << '\t'
            << e.duration << "\r\n";
    }
}

std::wstring upsert_history_entry(
    const std::wstring& title,
    const std::wstring& source_path,
    const std::wstring& original_url,
    const std::wstring& info_text,
    double duration) {
    auto entries = load_history();
    std::wstring existing_id;

    auto it = std::find_if(entries.begin(), entries.end(), [&](const HistoryEntry& e) {
        if (!original_url.empty() && e.original_url == original_url) return true;
        return e.source_path == source_path;
    });
    if (it != entries.end()) {
        existing_id = it->id;
        entries.erase(it);
    }

    HistoryEntry entry{};
    entry.id = existing_id.empty() ? make_id() : existing_id;
    entry.title = title;
    entry.source_path = source_path;
    entry.original_url = original_url;
    entry.info_text = info_text;
    entry.last_used = current_timestamp_str();
    entry.duration = duration;

    entries.insert(entries.begin(), entry);
    if (entries.size() > 30) {
        entries.resize(30);
    }
    save_history(entries);
    return entry.id;
}

void save_history_clips(const std::wstring& id, const std::vector<Clip>& clips) {
    if (id.empty()) return;
    fs::path p = fs::path(get_cache_dir()) / (L"clips_" + id + L".tsv");
    std::ofstream out(p, std::ios::binary | std::ios::trunc);
    if (!out) return;
    for (const auto& c : clips) {
        out << c.start << '\t'
            << c.end << '\t'
            << sanitize_field(c.title) << '\t'
            << c.score << '\t'
            << sanitize_field(c.thumb_path) << "\r\n";
    }
}

std::vector<Clip> load_history_clips(const std::wstring& id) {
    std::vector<Clip> clips;
    if (id.empty()) return clips;
    fs::path p = fs::path(get_cache_dir()) / (L"clips_" + id + L".tsv");
    std::ifstream in(p, std::ios::binary);
    if (!in) return clips;

    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty()) continue;
        auto cols = split_tabs(line);
        if (cols.size() < 4) continue;
        Clip c{};
        try {
            c.start = std::stod(cols[0]);
            c.end = std::stod(cols[1]);
            c.title = utf8_to_wide(cols[2]);
            c.score = std::stoi(cols[3]);
            if (cols.size() >= 5) c.thumb_path = utf8_to_wide(cols[4]);
            if (c.end > c.start) clips.push_back(std::move(c));
        } catch (...) {
        }
    }
    return clips;
}

void remove_history_entry(const std::wstring& id) {
    auto entries = load_history();
    std::wstring cache_dir = get_cache_dir();
    for (auto it = entries.begin(); it != entries.end(); ++it) {
        if (it->id == id) {
            std::error_code ec;
            fs::remove(fs::path(cache_dir) / (L"clips_" + id + L".tsv"), ec);
            if (!it->source_path.empty() && it->source_path.find(cache_dir) == 0) {
                fs::remove(fs::path(it->source_path), ec);
            }
            entries.erase(it);
            break;
        }
    }
    save_history(entries);
}

void clear_history() {
    auto entries = load_history();
    std::wstring cache_dir = get_cache_dir();
    std::error_code ec;
    for (const auto& e : entries) {
        fs::remove(fs::path(cache_dir) / (L"clips_" + e.id + L".tsv"), ec);
        if (!e.source_path.empty() && e.source_path.find(cache_dir) == 0) {
            fs::remove(fs::path(e.source_path), ec);
        }
    }
    fs::remove(fs::path(get_history_file()), ec);
}

std::wstring move_to_persistent_cache(const std::wstring& temp_file_path) {
    fs::path src(temp_file_path);
    if (!fs::exists(src)) return temp_file_path;
    fs::path dest = fs::path(get_cache_dir()) / (L"vid_" + make_id() + src.extension().wstring());
    std::error_code ec;
    fs::rename(src, dest, ec);
    if (ec) {
        ec.clear();
        fs::copy_file(src, dest, fs::copy_options::overwrite_existing, ec);
        if (!ec) {
            fs::remove(src, ec);
        } else {
            return temp_file_path;
        }
    }
    return dest.wstring();
}

}  // namespace clipforge
