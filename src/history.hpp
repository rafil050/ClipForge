#pragma once

#include "clipforge_core.hpp"

#include <string>
#include <vector>

namespace clipforge {

struct HistoryEntry {
    std::wstring id;
    std::wstring title;
    std::wstring source_path;
    std::wstring original_url;
    std::wstring info_text;
    std::wstring last_used;
    double duration = 0.0;
};

std::wstring get_cache_dir();
std::vector<HistoryEntry> load_history();
void save_history(const std::vector<HistoryEntry>& entries);

// Adds or updates an entry at the top of history (max 30 entries) and returns its id.
std::wstring upsert_history_entry(
    const std::wstring& title,
    const std::wstring& source_path,
    const std::wstring& original_url,
    const std::wstring& info_text,
    double duration);

void save_history_clips(const std::wstring& id, const std::vector<Clip>& clips);
std::vector<Clip> load_history_clips(const std::wstring& id);
void remove_history_entry(const std::wstring& id);
void clear_history();

// Moves a downloaded temp file into persistent cache and returns the new path.
std::wstring move_to_persistent_cache(const std::wstring& temp_file_path);

}  // namespace clipforge
