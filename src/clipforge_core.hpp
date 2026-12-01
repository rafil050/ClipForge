#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

namespace clipforge {

inline constexpr wchar_t kAppName[] = L"ClipForge";
inline constexpr uint64_t kMaxDownloadBytes = 2ULL * 1024ULL * 1024ULL * 1024ULL;
inline constexpr double kSceneThreshold = 0.30;

struct Clip {
    double start = 0.0;
    double end = 0.0;
    std::wstring title;
    int score = 0;
    std::wstring thumb_path;
};

struct VideoInfo {
    double duration = 0.0;
    int width = 0;
    int height = 0;
    bool has_audio = false;
};

enum class DetectMode {
    Scenes,
    AudioPeaks,
};

enum class ExportMode {
    ShortsCrop,
    ShortsBlur,
    YouTube16x9,
    FastCopy,
};

enum class SubtitlePosition {
    Bottom,
    Center,
    Top,
};

struct SubtitleOptions {
    std::wstring path;
    SubtitlePosition position = SubtitlePosition::Bottom;
    int font_size = 22;
};

struct AudioSample {
    double time = 0.0;
    double rms_db = -100.0;
};

struct CancelFlag {
    std::atomic<bool> cancelled{false};
    std::mutex proc_mutex;
    void* active_process = nullptr;

    void cancel();
    bool is_cancelled() const { return cancelled.load(); }
    void reset() { cancelled.store(false); }
};

using ProgressCallback = std::function<void(const std::wstring& status)>;

double parse_time(const std::wstring& value);
std::wstring format_time(double seconds);
std::wstring validate_direct_video_url(const std::wstring& value);
void validate_video_url(const std::wstring& value);

std::vector<Clip> make_scene_candidates(
    const std::vector<double>& scene_times,
    double duration,
    double clip_length = 22.0,
    std::size_t max_candidates = 12);

std::vector<Clip> make_audio_candidates(
    const std::vector<AudioSample>& samples,
    double duration,
    double clip_length = 22.0,
    double min_delta_db = 4.0,
    std::size_t max_candidates = 12);

std::wstring unique_output_path(const std::wstring& folder, const std::wstring& stem);
std::wstring executable(const std::wstring& name);

std::wstring utf8_to_wide(const std::string& utf8);
std::string wide_to_utf8(const std::wstring& wide);

VideoInfo probe_video(const std::wstring& path);
std::vector<double> detect_scenes(
    const std::wstring& path,
    double threshold = kSceneThreshold,
    CancelFlag* cancel = nullptr,
    const ProgressCallback& on_progress = nullptr);

std::vector<AudioSample> detect_audio_peaks(
    const std::wstring& path,
    CancelFlag* cancel = nullptr,
    const ProgressCallback& on_progress = nullptr);

void download_direct_video(
    const std::wstring& url,
    const std::wstring& destination,
    CancelFlag* cancel = nullptr,
    const ProgressCallback& on_progress = nullptr);

std::wstring download_video_from_url(
    const std::wstring& url,
    const std::wstring& temp_dir,
    int max_height = 1080,
    CancelFlag* cancel = nullptr,
    const ProgressCallback& on_progress = nullptr);

void export_clip(
    const std::wstring& source,
    const Clip& clip,
    const std::wstring& destination,
    ExportMode mode,
    CancelFlag* cancel = nullptr,
    const SubtitleOptions* subtitles = nullptr);

std::wstring shift_srt_for_clip(
    const std::wstring& srt_path,
    double clip_start,
    double clip_end,
    const std::wstring& out_srt_path);

bool extract_clip_thumbnail(
    const std::wstring& source,
    double timestamp,
    const std::wstring& out_bmp_path,
    int width = 96,
    int height = 54,
    CancelFlag* cancel = nullptr);

}  // namespace clipforge
