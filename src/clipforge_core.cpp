#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include "clipforge_core.hpp"

#include <windows.h>
#include <winhttp.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cwctype>
#include <filesystem>
#include <fstream>
#include <regex>
#include <sstream>
#include <stdexcept>
#include <thread>

#pragma comment(lib, "winhttp.lib")

namespace fs = std::filesystem;

namespace clipforge {

void CancelFlag::cancel() {
    cancelled.store(true);
    std::lock_guard<std::mutex> lock(proc_mutex);
    if (active_process) {
        TerminateProcess(static_cast<HANDLE>(active_process), 1);
    }
}

namespace {

const std::array<std::wstring, 6> kVideoExtensions = {
    L".mp4", L".mov", L".mkv", L".webm", L".avi", L".m4v"};

std::wstring trim_ws(const std::wstring& s) {
    size_t start = 0;
    while (start < s.size() && std::iswspace(s[start])) {
        ++start;
    }
    size_t end = s.size();
    while (end > start && std::iswspace(s[end - 1])) {
        --end;
    }
    return s.substr(start, end - start);
}

std::wstring to_lower_ascii(std::wstring s) {
    for (wchar_t& ch : s) {
        if (ch >= L'A' && ch <= L'Z') {
            ch = static_cast<wchar_t>(ch - L'A' + L'a');
        }
    }
    return s;
}

double parse_strict_double(const std::wstring& s) {
    if (s.empty()) {
        throw std::invalid_argument("Проверьте формат времени.");
    }
    std::string utf8 = wide_to_utf8(s);
    for (char c : utf8) {
        if (std::isspace(static_cast<unsigned char>(c))) {
            throw std::invalid_argument("Проверьте формат времени.");
        }
    }
    size_t idx = 0;
    double val = 0.0;
    try {
        val = std::stod(utf8, &idx);
    } catch (...) {
        throw std::invalid_argument("Проверьте формат времени.");
    }
    if (idx != utf8.size() || !std::isfinite(val)) {
        throw std::invalid_argument("Проверьте формат времени.");
    }
    return val;
}

std::wstring quote_arg(const std::wstring& arg) {
    if (arg.empty()) {
        return L"\"\"";
    }
    if (arg.find_first_of(L" \t\"") == std::wstring::npos) {
        return arg;
    }
    std::wstring out = L"\"";
    size_t backslashes = 0;
    for (wchar_t c : arg) {
        if (c == L'\\') {
            ++backslashes;
        } else if (c == L'"') {
            out.append(backslashes * 2 + 1, L'\\');
            out.push_back(L'"');
            backslashes = 0;
        } else {
            out.append(backslashes, L'\\');
            out.push_back(c);
            backslashes = 0;
        }
    }
    out.append(backslashes * 2, L'\\');
    out.push_back(L'"');
    return out;
}

struct ProcessResult {
    DWORD exit_code = 1;
    std::string stdout_data;
    std::string stderr_data;
};

using LineCallback = std::function<void(const std::string& line)>;

std::string read_pipe_stream(HANDLE hPipe, const LineCallback& on_line) {
    std::string result;
    std::string pending;
    char buf[4096];
    DWORD bytes_read = 0;
    while (ReadFile(hPipe, buf, sizeof(buf), &bytes_read, nullptr) && bytes_read > 0) {
        result.append(buf, bytes_read);
        if (on_line) {
            pending.append(buf, bytes_read);
            size_t pos = 0;
            while (true) {
                size_t nl = pending.find_first_of("\r\n", pos);
                if (nl == std::string::npos) {
                    pending.erase(0, pos);
                    break;
                }
                if (nl > pos) {
                    on_line(pending.substr(pos, nl - pos));
                }
                pos = nl + 1;
            }
        }
    }
    if (on_line && !pending.empty()) {
        on_line(pending);
    }
    return result;
}

ProcessResult run_process_capture(
    const std::vector<std::wstring>& args,
    CancelFlag* cancel = nullptr,
    const LineCallback& on_stdout_line = nullptr,
    const LineCallback& on_stderr_line = nullptr) {
    if (cancel && cancel->is_cancelled()) {
        throw std::runtime_error("Операция отменена.");
    }

    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;

    HANDLE stdout_read = nullptr, stdout_write = nullptr;
    HANDLE stderr_read = nullptr, stderr_write = nullptr;
    if (!CreatePipe(&stdout_read, &stdout_write, &sa, 0) ||
        !CreatePipe(&stderr_read, &stderr_write, &sa, 0)) {
        if (stdout_read) CloseHandle(stdout_read);
        if (stdout_write) CloseHandle(stdout_write);
        if (stderr_read) CloseHandle(stderr_read);
        if (stderr_write) CloseHandle(stderr_write);
        throw std::runtime_error("Не удалось создать каналы для запуска процесса.");
    }

    SetHandleInformation(stdout_read, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(stderr_read, HANDLE_FLAG_INHERIT, 0);

    std::wstring cmdline;
    for (size_t i = 0; i < args.size(); ++i) {
        if (i > 0) cmdline.push_back(L' ');
        cmdline += quote_arg(args[i]);
    }

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    si.hStdOutput = stdout_write;
    si.hStdError = stderr_write;

    PROCESS_INFORMATION pi{};
    BOOL ok = CreateProcessW(
        nullptr,
        cmdline.data(),
        nullptr,
        nullptr,
        TRUE,
        CREATE_NO_WINDOW,
        nullptr,
        nullptr,
        &si,
        &pi);

    CloseHandle(stdout_write);
    CloseHandle(stderr_write);

    if (!ok) {
        CloseHandle(stdout_read);
        CloseHandle(stderr_read);
        throw std::runtime_error("Не удалось запустить процесс: " + wide_to_utf8(args[0]));
    }

    if (cancel) {
        std::lock_guard<std::mutex> lock(cancel->proc_mutex);
        cancel->active_process = pi.hProcess;
        if (cancel->is_cancelled()) {
            TerminateProcess(pi.hProcess, 1);
        }
    }

    ProcessResult res;
    std::thread stderr_thread([&]() {
        res.stderr_data = read_pipe_stream(stderr_read, on_stderr_line);
    });
    res.stdout_data = read_pipe_stream(stdout_read, on_stdout_line);
    stderr_thread.join();

    WaitForSingleObject(pi.hProcess, INFINITE);
    GetExitCodeProcess(pi.hProcess, &res.exit_code);

    if (cancel) {
        std::lock_guard<std::mutex> lock(cancel->proc_mutex);
        cancel->active_process = nullptr;
    }

    CloseHandle(stdout_read);
    CloseHandle(stderr_read);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);

    if (cancel && cancel->is_cancelled()) {
        throw std::runtime_error("Операция отменена.");
    }
    return res;
}

std::string tail_str(const std::string& s, size_t max_len) {
    if (s.size() <= max_len) return s;
    return s.substr(s.size() - max_len);
}

std::wstring get_exe_dir() {
    wchar_t buf[MAX_PATH];
    DWORD len = GetModuleFileNameW(nullptr, buf, MAX_PATH);
    if (len == 0 || len >= MAX_PATH) return L"";
    return fs::path(buf).parent_path().wstring();
}

}  // namespace

std::wstring utf8_to_wide(const std::string& str) {
    if (str.empty()) return L"";
    int needed = MultiByteToWideChar(
        CP_UTF8, MB_ERR_INVALID_CHARS, str.data(), static_cast<int>(str.size()), nullptr, 0);
    UINT cp = CP_UTF8;
    DWORD flags = MB_ERR_INVALID_CHARS;
    if (needed <= 0) {
        cp = CP_ACP;
        flags = 0;
        needed = MultiByteToWideChar(
            cp, flags, str.data(), static_cast<int>(str.size()), nullptr, 0);
    }
    if (needed <= 0) return L"";
    std::wstring out(static_cast<size_t>(needed), L'\0');
    MultiByteToWideChar(cp, flags, str.data(), static_cast<int>(str.size()), out.data(), needed);
    return out;
}

std::string wide_to_utf8(const std::wstring& wide) {
    if (wide.empty()) return "";
    int needed = WideCharToMultiByte(
        CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), nullptr, 0, nullptr, nullptr);
    if (needed <= 0) return "";
    std::string out(static_cast<size_t>(needed), '\0');
    WideCharToMultiByte(
        CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), out.data(), needed, nullptr, nullptr);
    return out;
}

double parse_time(const std::wstring& raw_value) {
    std::wstring value = trim_ws(raw_value);
    for (wchar_t& ch : value) {
        if (ch == L',') ch = L'.';
    }
    if (value.empty()) {
        throw std::invalid_argument("Укажите время.");
    }

    double seconds = 0.0;
    if (value.find(L':') == std::wstring::npos) {
        seconds = parse_strict_double(value);
    } else {
        std::vector<std::wstring> parts;
        std::wstringstream ss(value);
        std::wstring item;
        while (std::getline(ss, item, L':')) {
            parts.push_back(item);
        }
        if (value.back() == L':') {
            parts.push_back(L"");
        }
        if (parts.size() != 2 && parts.size() != 3) {
            throw std::invalid_argument("Используйте формат секунд или ЧЧ:ММ:СС.");
        }
        std::vector<double> numbers;
        numbers.reserve(parts.size());
        for (const auto& part : parts) {
            double num = parse_strict_double(part);
            if (num < 0.0) {
                throw std::invalid_argument("Время не может быть отрицательным.");
            }
            numbers.push_back(num);
        }
        if (numbers.size() == 2) {
            seconds = numbers[0] * 60.0 + numbers[1];
        } else {
            seconds = numbers[0] * 3600.0 + numbers[1] * 60.0 + numbers[2];
        }
    }

    if (!std::isfinite(seconds) || seconds < 0.0) {
        throw std::invalid_argument("Время должно быть неотрицательным числом.");
    }
    return seconds;
}

std::wstring format_time(double seconds) {
    long long total = std::max(0LL, static_cast<long long>(seconds));
    long long hours = total / 3600;
    long long remainder = total % 3600;
    long long minutes = remainder / 60;
    long long secs = remainder % 60;
    wchar_t buf[64];
    if (hours > 0) {
        std::swprintf(buf, 64, L"%02lld:%02lld:%02lld", hours, minutes, secs);
    } else {
        std::swprintf(buf, 64, L"%02lld:%02lld", minutes, secs);
    }
    return buf;
}

static std::wstring crack_and_validate_http_url(const std::wstring& raw_value) {
    std::wstring value = trim_ws(raw_value);
    if (value.empty()) {
        throw std::invalid_argument("Введите полную ссылку, начинающуюся с http:// или https://.");
    }

    URL_COMPONENTSW uc{};
    uc.dwStructSize = sizeof(uc);
    wchar_t scheme[32]{};
    wchar_t host[256]{};
    wchar_t user[128]{};
    wchar_t pass[128]{};
    wchar_t url_path[2048]{};
    uc.lpszScheme = scheme;
    uc.dwSchemeLength = 32;
    uc.lpszHostName = host;
    uc.dwHostNameLength = 256;
    uc.lpszUserName = user;
    uc.dwUserNameLength = 128;
    uc.lpszPassword = pass;
    uc.dwPasswordLength = 128;
    uc.lpszUrlPath = url_path;
    uc.dwUrlPathLength = 2048;

    if (!WinHttpCrackUrl(value.c_str(), static_cast<DWORD>(value.size()), 0, &uc)) {
        throw std::invalid_argument("Введите полную ссылку, начинающуюся с http:// или https://.");
    }

    std::wstring scheme_str = to_lower_ascii(scheme);
    if ((scheme_str != L"http" && scheme_str != L"https") || uc.dwHostNameLength == 0) {
        throw std::invalid_argument("Введите полную ссылку, начинающуюся с http:// или https://.");
    }
    if (uc.dwUserNameLength > 0 || uc.dwPasswordLength > 0) {
        throw std::invalid_argument("Ссылки с логином или паролем не поддерживаются.");
    }
    return std::wstring(url_path);
}

void validate_video_url(const std::wstring& raw_value) {
    (void)crack_and_validate_http_url(raw_value);
}

std::wstring validate_direct_video_url(const std::wstring& raw_value) {
    std::wstring path_only = crack_and_validate_http_url(raw_value);
    size_t qpos = path_only.find_first_of(L"?#");
    if (qpos != std::wstring::npos) {
        path_only = path_only.substr(0, qpos);
    }
    std::wstring ext = to_lower_ascii(fs::path(path_only).extension().wstring());
    if (std::find(kVideoExtensions.begin(), kVideoExtensions.end(), ext) == kVideoExtensions.end()) {
        throw std::invalid_argument(
            "Это не прямая ссылка на видеофайл. Поддерживаются прямые ссылки "
            "на MP4, MOV, MKV, WebM, AVI и M4V.");
    }
    return ext;
}

std::vector<Clip> make_scene_candidates(
    const std::vector<double>& scene_times,
    double duration,
    double clip_length,
    std::size_t max_candidates) {
    if (scene_times.empty() || duration <= 0.0) {
        return {};
    }

    std::vector<double> sorted_times = scene_times;
    std::sort(sorted_times.begin(), sorted_times.end());

    std::vector<std::vector<double>> clusters;
    for (double ts : sorted_times) {
        if (ts <= 0.0 || ts >= duration) {
            continue;
        }
        if (clusters.empty() || ts - clusters.back().back() > clip_length) {
            clusters.push_back({ts});
        } else {
            clusters.back().push_back(ts);
        }
    }

    struct Ranked {
        int score;
        double start;
        double end;
    };

    std::vector<Ranked> ranked;
    for (const auto& cluster : clusters) {
        double center = cluster[cluster.size() / 2];
        double start = std::max(0.0, std::min(center - clip_length / 2.0, duration - clip_length));
        double end = std::min(duration, start + clip_length);
        if (end - start < 3.0) {
            continue;
        }
        ranked.push_back({static_cast<int>(cluster.size()), start, end});
    }

    std::sort(ranked.begin(), ranked.end(), [](const Ranked& a, const Ranked& b) {
        if (a.score != b.score) return a.score > b.score;
        return a.start < b.start;
    });

    std::vector<Ranked> selected;
    for (const auto& item : ranked) {
        bool overlaps = false;
        for (const auto& existing : selected) {
            if (std::abs(item.start - existing.start) < clip_length * 0.75) {
                overlaps = true;
                break;
            }
        }
        if (overlaps) continue;
        selected.push_back(item);
        if (selected.size() == max_candidates) break;
    }

    std::sort(selected.begin(), selected.end(), [](const Ranked& a, const Ranked& b) {
        return a.start < b.start;
    });

    std::vector<Clip> result;
    result.reserve(selected.size());
    for (size_t i = 0; i < selected.size(); ++i) {
        const auto& s = selected[i];
        std::wstring title = L"Кандидат " + std::to_wstring(i + 1) +
                             L" · смен сцен: " + std::to_wstring(s.score);
        result.push_back(Clip{s.start, s.end, title, s.score});
    }
    return result;
}

std::vector<Clip> make_audio_candidates(
    const std::vector<AudioSample>& samples,
    double duration,
    double clip_length,
    double min_delta_db,
    std::size_t max_candidates) {
    if (samples.empty() || duration <= 0.0) {
        return {};
    }

    size_t num_bins = static_cast<size_t>(std::ceil(duration)) + 1;
    std::vector<double> bins(num_bins, -100.0);
    std::vector<bool> has_bin(num_bins, false);
    for (const auto& s : samples) {
        if (s.time < 0.0 || s.time >= duration || !std::isfinite(s.rms_db)) continue;
        size_t idx = static_cast<size_t>(s.time);
        if (idx < num_bins) {
            if (!has_bin[idx] || s.rms_db > bins[idx]) {
                bins[idx] = s.rms_db;
                has_bin[idx] = true;
            }
        }
    }

    std::vector<double> valid_vals;
    for (size_t i = 0; i < num_bins; ++i) {
        if (has_bin[i] && bins[i] > -90.0) valid_vals.push_back(bins[i]);
    }
    if (valid_vals.empty()) {
        return {};
    }

    std::sort(valid_vals.begin(), valid_vals.end());
    double median_db = valid_vals[valid_vals.size() / 2];
    double threshold_db = median_db + min_delta_db;

    struct Ranked {
        double peak_db;
        double start;
        double end;
    };
    std::vector<Ranked> ranked;
    for (size_t i = 0; i < num_bins; ++i) {
        if (!has_bin[i] || bins[i] < threshold_db) continue;
        double center = static_cast<double>(i) + 0.5;
        double start = std::max(0.0, std::min(center - clip_length / 2.0, duration - clip_length));
        double end = std::min(duration, start + clip_length);
        if (end - start < 3.0) continue;
        ranked.push_back({bins[i], start, end});
    }

    std::sort(ranked.begin(), ranked.end(), [](const Ranked& a, const Ranked& b) {
        if (a.peak_db != b.peak_db) return a.peak_db > b.peak_db;
        return a.start < b.start;
    });

    std::vector<Ranked> selected;
    for (const auto& item : ranked) {
        bool overlaps = false;
        for (const auto& existing : selected) {
            if (std::abs(item.start - existing.start) < clip_length * 0.75) {
                overlaps = true;
                break;
            }
        }
        if (overlaps) continue;
        selected.push_back(item);
        if (selected.size() == max_candidates) break;
    }

    std::sort(selected.begin(), selected.end(), [](const Ranked& a, const Ranked& b) {
        return a.start < b.start;
    });

    std::vector<Clip> result;
    result.reserve(selected.size());
    for (size_t i = 0; i < selected.size(); ++i) {
        const auto& s = selected[i];
        int db_int = static_cast<int>(std::lround(s.peak_db));
        std::wstring title = L"Кандидат " + std::to_wstring(i + 1) +
                             L" · пик звука: " + std::to_wstring(db_int) + L" дБ";
        result.push_back(Clip{s.start, s.end, title, db_int});
    }
    return result;
}

std::wstring unique_output_path(const std::wstring& folder, const std::wstring& stem) {
    fs::path dir(folder);
    fs::path candidate = dir / (stem + L".mp4");
    int counter = 2;
    while (fs::exists(candidate)) {
        candidate = dir / (stem + L"_" + std::to_wstring(counter) + L".mp4");
        ++counter;
    }
    return candidate.wstring();
}

std::wstring executable(const std::wstring& name) {
    std::wstring exe_name = name + L".exe";

    std::wstring exe_dir = get_exe_dir();
    if (!exe_dir.empty()) {
        fs::path bundled = fs::path(exe_dir) / L"bin" / exe_name;
        if (fs::exists(bundled)) {
            return bundled.wstring();
        }
        fs::path sibling = fs::path(exe_dir) / exe_name;
        if (fs::exists(sibling)) {
            return sibling.wstring();
        }
    }

    wchar_t found[MAX_PATH];
    if (SearchPathW(nullptr, exe_name.c_str(), nullptr, MAX_PATH, found, nullptr) > 0) {
        return found;
    }

    wchar_t local_app[MAX_PATH];
    DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", local_app, MAX_PATH);
    if (n > 0 && n < MAX_PATH) {
        fs::path winget = fs::path(local_app) / L"Microsoft" / L"WinGet" / L"Links" / exe_name;
        if (fs::exists(winget)) {
            return winget.wstring();
        }
    }
    return L"";
}

VideoInfo probe_video(const std::wstring& path) {
    std::wstring ffprobe = executable(L"ffprobe");
    if (ffprobe.empty()) {
        throw std::runtime_error("Не найден ffprobe. Установите FFmpeg и добавьте его в PATH.");
    }

    ProcessResult res = run_process_capture({
        ffprobe,
        L"-v", L"error",
        L"-show_entries", L"format=duration:stream=codec_type,width,height",
        L"-of", L"json",
        path,
    });
    if (res.exit_code != 0) {
        throw std::runtime_error("Не удалось прочитать видео: " + tail_str(res.stderr_data, 1200));
    }

    VideoInfo info{};
    std::smatch m;

    // Parse duration specifically from the "format" object if present
    size_t fmt_pos = res.stdout_data.find("\"format\"");
    std::string dur_scope = (fmt_pos != std::string::npos)
        ? res.stdout_data.substr(fmt_pos)
        : res.stdout_data;
    static const std::regex dur_re(R"xxx("duration"\s*:\s*"?([0-9]+(?:\.[0-9]+)?)"?)xxx");
    if (std::regex_search(dur_scope, m, dur_re)) {
        info.duration = std::stod(m[1].str());
    } else if (std::regex_search(res.stdout_data, m, dur_re)) {
        info.duration = std::stod(m[1].str());
    }

    info.has_audio = (res.stdout_data.find("\"codec_type\": \"audio\"") != std::string::npos ||
                      res.stdout_data.find("\"codec_type\":\"audio\"") != std::string::npos);

    size_t pos = res.stdout_data.find("\"codec_type\": \"video\"");
    if (pos == std::string::npos) {
        pos = res.stdout_data.find("\"codec_type\":\"video\"");
    }
    if (pos != std::string::npos) {
        size_t block_start = res.stdout_data.rfind('{', pos);
        size_t block_end = res.stdout_data.find('}', pos);
        if (block_start != std::string::npos && block_end != std::string::npos && block_end > block_start) {
            std::string block = res.stdout_data.substr(block_start, block_end - block_start + 1);
            static const std::regex w_re(R"xxx("width"\s*:\s*([0-9]+))xxx");
            static const std::regex h_re(R"xxx("height"\s*:\s*([0-9]+))xxx");
            if (std::regex_search(block, m, w_re)) info.width = std::stoi(m[1].str());
            if (std::regex_search(block, m, h_re)) info.height = std::stoi(m[1].str());
        }
    }

    if (info.duration <= 0.0 || pos == std::string::npos) {
        throw std::runtime_error("В файле не найден видеопоток или его длительность.");
    }
    return info;
}

std::vector<double> detect_scenes(
    const std::wstring& path,
    double threshold,
    CancelFlag* cancel,
    const ProgressCallback& on_progress) {
    std::wstring ffmpeg = executable(L"ffmpeg");
    if (ffmpeg.empty()) {
        throw std::runtime_error("Не найден ffmpeg. Установите FFmpeg и добавьте его в PATH.");
    }

    wchar_t filter_buf[160];
    std::swprintf(filter_buf, 160, L"fps=4,scale=320:-2,select='gt(scene,%.2f)',showinfo", threshold);

    double last_reported = -10.0;
    auto on_err_line = [&](const std::string& line) {
        if (!on_progress) return;
        size_t p = line.find("pts_time:");
        if (p != std::string::npos) {
            try {
                double t = std::stod(line.substr(p + 9));
                if (t - last_reported >= 5.0) {
                    last_reported = t;
                    on_progress(L"Поиск сцен: " + format_time(t));
                }
            } catch (...) {
            }
        }
    };

    ProcessResult res = run_process_capture({
        ffmpeg,
        L"-hide_banner",
        L"-loglevel", L"info",
        L"-i", path,
        L"-an",
        L"-vf", filter_buf,
        L"-f", L"null",
        L"-",
    }, cancel, nullptr, on_err_line);
    if (res.exit_code != 0) {
        throw std::runtime_error("Анализ видео не удался: " + tail_str(res.stderr_data, 1600));
    }

    std::vector<double> times;
    static const std::regex pts_re(R"(pts_time:\s*([0-9]+(?:\.[0-9]+)?))");
    auto begin = std::sregex_iterator(res.stderr_data.begin(), res.stderr_data.end(), pts_re);
    auto end = std::sregex_iterator();
    for (auto it = begin; it != end; ++it) {
        times.push_back(std::stod((*it)[1].str()));
    }
    return times;
}

std::vector<AudioSample> detect_audio_peaks(
    const std::wstring& path,
    CancelFlag* cancel,
    const ProgressCallback& on_progress) {
    std::wstring ffmpeg = executable(L"ffmpeg");
    if (ffmpeg.empty()) {
        throw std::runtime_error("Не найден ffmpeg. Установите FFmpeg и добавьте его в PATH.");
    }

    double last_reported = -10.0;
    auto on_out_line = [&](const std::string& line) {
        if (!on_progress) return;
        size_t p = line.find("pts_time:");
        if (p != std::string::npos) {
            try {
                double t = std::stod(line.substr(p + 9));
                if (t - last_reported >= 15.0) {
                    last_reported = t;
                    on_progress(L"Анализ звука: " + format_time(t));
                }
            } catch (...) {
            }
        }
    };

    ProcessResult res = run_process_capture({
        ffmpeg,
        L"-hide_banner",
        L"-loglevel", L"error",
        L"-i", path,
        L"-vn",
        L"-af", L"asetnsamples=n=44100,astats=metadata=1:reset=1,ametadata=print:key=lavfi.astats.Overall.RMS_level:file=-",
        L"-f", L"null",
        L"-",
    }, cancel, on_out_line, nullptr);
    if (res.exit_code != 0) {
        throw std::runtime_error("Анализ аудио не удался: " + tail_str(res.stderr_data, 1600));
    }

    std::vector<AudioSample> samples;
    std::istringstream iss(res.stdout_data);
    std::string line;
    double cur_time = -1.0;
    while (std::getline(iss, line)) {
        size_t pts_pos = line.find("pts_time:");
        if (pts_pos != std::string::npos) {
            try {
                cur_time = std::stod(line.substr(pts_pos + 9));
            } catch (...) {
                cur_time = -1.0;
            }
            continue;
        }
        size_t rms_pos = line.find("lavfi.astats.Overall.RMS_level=");
        if (rms_pos != std::string::npos && cur_time >= 0.0) {
            std::string val_str = line.substr(rms_pos + 31);
            if (val_str.find("inf") == std::string::npos && val_str.find("nan") == std::string::npos) {
                try {
                    double db = std::stod(val_str);
                    samples.push_back(AudioSample{cur_time, db});
                } catch (...) {
                }
            }
            cur_time = -1.0;
        }
    }
    return samples;
}

void download_direct_video(
    const std::wstring& url,
    const std::wstring& destination,
    CancelFlag* cancel,
    const ProgressCallback& on_progress) {
    validate_direct_video_url(url);

    URL_COMPONENTSW uc{};
    uc.dwStructSize = sizeof(uc);
    wchar_t scheme[32]{};
    wchar_t host[256]{};
    wchar_t url_path[2048]{};
    uc.lpszScheme = scheme;
    uc.dwSchemeLength = 32;
    uc.lpszHostName = host;
    uc.dwHostNameLength = 256;
    uc.lpszUrlPath = url_path;
    uc.dwUrlPathLength = 2048;

    std::wstring trimmed = trim_ws(url);
    if (!WinHttpCrackUrl(trimmed.c_str(), static_cast<DWORD>(trimmed.size()), 0, &uc)) {
        throw std::runtime_error("Некорректная ссылка.");
    }

    bool is_https = (to_lower_ascii(scheme) == L"https");
    HINTERNET hSession = WinHttpOpen(
        L"ClipForge/2.0 (direct media file fetch)",
        WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
        WINHTTP_NO_PROXY_NAME,
        WINHTTP_NO_PROXY_BYPASS,
        0);
    if (!hSession) {
        throw std::runtime_error("Не удалось инициализировать HTTP-клиент.");
    }

    WinHttpSetTimeouts(hSession, 30000, 30000, 30000, 30000);

    HINTERNET hConnect = WinHttpConnect(hSession, host, uc.nPort, 0);
    if (!hConnect) {
        WinHttpCloseHandle(hSession);
        throw std::runtime_error("Не удалось подключиться к серверу.");
    }

    HINTERNET hRequest = WinHttpOpenRequest(
        hConnect,
        L"GET",
        url_path,
        nullptr,
        WINHTTP_NO_REFERER,
        WINHTTP_DEFAULT_ACCEPT_TYPES,
        is_https ? WINHTTP_FLAG_SECURE : 0);
    if (!hRequest) {
        WinHttpCloseHandle(hConnect);
        WinHttpCloseHandle(hSession);
        throw std::runtime_error("Не удалось создать HTTP-запрос.");
    }

    auto cleanup_http = [&]() {
        WinHttpCloseHandle(hRequest);
        WinHttpCloseHandle(hConnect);
        WinHttpCloseHandle(hSession);
    };

    if (!WinHttpSendRequest(hRequest, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
        !WinHttpReceiveResponse(hRequest, nullptr)) {
        cleanup_http();
        throw std::runtime_error("Не удалось скачать видео: ошибка сети или таймаут.");
    }

    DWORD status_code = 0;
    DWORD status_size = sizeof(status_code);
    WinHttpQueryHeaders(
        hRequest,
        WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
        WINHTTP_HEADER_NAME_BY_INDEX,
        &status_code,
        &status_size,
        WINHTTP_NO_HEADER_INDEX);
    if (status_code >= 400) {
        cleanup_http();
        throw std::runtime_error("Не удалось скачать видео: HTTP " + std::to_string(status_code));
    }

    uint64_t total_len = 0;
    wchar_t len_buf[64]{};
    DWORD len_size = sizeof(len_buf);
    if (WinHttpQueryHeaders(
            hRequest,
            WINHTTP_QUERY_CONTENT_LENGTH,
            WINHTTP_HEADER_NAME_BY_INDEX,
            len_buf,
            &len_size,
            WINHTTP_NO_HEADER_INDEX)) {
        total_len = std::wcstoull(len_buf, nullptr, 10);
        if (total_len > kMaxDownloadBytes) {
            cleanup_http();
            throw std::runtime_error("Файл больше допустимого лимита загрузки (2 ГБ).");
        }
    }

    std::ofstream out(fs::path(destination), std::ios::binary);
    if (!out) {
        cleanup_http();
        throw std::runtime_error("Не удалось создать временный файл для загрузки.");
    }

    uint64_t downloaded = 0;
    uint64_t last_report = 0;
    std::vector<char> buffer(1024 * 1024);
    try {
        while (true) {
            if (cancel && cancel->is_cancelled()) {
                throw std::runtime_error("Операция отменена.");
            }
            DWORD available = 0;
            if (!WinHttpQueryDataAvailable(hRequest, &available)) {
                throw std::runtime_error("Ошибка при чтении данных.");
            }
            if (available == 0) break;

            DWORD to_read = std::min<DWORD>(available, static_cast<DWORD>(buffer.size()));
            DWORD read_bytes = 0;
            if (!WinHttpReadData(hRequest, buffer.data(), to_read, &read_bytes)) {
                throw std::runtime_error("Ошибка при скачивании файла.");
            }
            if (read_bytes == 0) break;

            downloaded += read_bytes;
            if (downloaded > kMaxDownloadBytes) {
                throw std::runtime_error("Файл больше допустимого лимита загрузки (2 ГБ).");
            }
            out.write(buffer.data(), static_cast<std::streamsize>(read_bytes));
            if (!out) {
                throw std::runtime_error("Ошибка записи во временный файл.");
            }
            if (on_progress && downloaded - last_report >= 2 * 1024 * 1024) {
                last_report = downloaded;
                double mb = static_cast<double>(downloaded) / (1024.0 * 1024.0);
                wchar_t msg[64];
                if (total_len > 0) {
                    int pct = static_cast<int>((downloaded * 100ULL) / total_len);
                    std::swprintf(msg, 64, L"Скачивание: %d%% (%.1f МБ)", pct, mb);
                } else {
                    std::swprintf(msg, 64, L"Скачивание: %.1f МБ", mb);
                }
                on_progress(msg);
            }
        }
    } catch (...) {
        out.close();
        std::error_code ec;
        fs::remove(fs::path(destination), ec);
        cleanup_http();
        throw;
    }

    out.close();
    cleanup_http();

    if (downloaded == 0) {
        std::error_code ec;
        fs::remove(fs::path(destination), ec);
        throw std::runtime_error("По ссылке пришёл пустой файл.");
    }
}

std::wstring download_video_from_url(
    const std::wstring& url,
    const std::wstring& temp_dir,
    int max_height,
    CancelFlag* cancel,
    const ProgressCallback& on_progress) {
    std::wstring trimmed = trim_ws(url);
    validate_video_url(trimmed);

    static std::atomic<int> dl_counter{0};
    int dl_id = ++dl_counter;

    try {
        std::wstring ext = validate_direct_video_url(trimmed);
        std::wstring dest = (fs::path(temp_dir) / (L"download_" + std::to_wstring(dl_id) + ext)).wstring();
        download_direct_video(trimmed, dest, cancel, on_progress);
        return dest;
    } catch (const std::invalid_argument&) {
    }

    std::wstring ytdlp = executable(L"yt-dlp");
    if (ytdlp.empty()) {
        throw std::runtime_error(
            "Не найден yt-dlp.exe для загрузки с YouTube/Twitch. "
            "Поместите yt-dlp.exe в папку bin рядом с программой.");
    }

    fs::path dir(temp_dir);
    std::wstring stem = L"download_yt_" + std::to_wstring(dl_id);
    std::wstring fmt = L"bv*[height<=" + std::to_wstring(max_height) +
                       L"][ext=mp4]+ba[ext=m4a]/b[height<=" + std::to_wstring(max_height) +
                       L"][ext=mp4]/bv*[height<=" + std::to_wstring(max_height) + L"]+ba/b";

    std::vector<std::wstring> args = {
        ytdlp,
        L"--no-playlist",
        L"--no-part",
        L"--newline",
        L"--no-colors",
        L"--encoding", L"utf-8",
        L"--force-overwrites",
        L"--concurrent-fragments", L"8",
        L"--max-filesize", L"2G",
        L"-f", fmt,
        L"--merge-output-format", L"mp4",
    };

    std::wstring ffmpeg = executable(L"ffmpeg");
    if (!ffmpeg.empty()) {
        args.push_back(L"--ffmpeg-location");
        args.push_back(fs::path(ffmpeg).parent_path().wstring());
    }

    std::wstring deno = executable(L"deno");
    if (!deno.empty()) {
        args.push_back(L"--js-runtimes");
        args.push_back(L"deno:" + deno);
    }

    fs::path cookies_path;
    std::wstring exe_dir = get_exe_dir();
    if (!exe_dir.empty() && fs::exists(fs::path(exe_dir) / L"cookies.txt")) {
        cookies_path = fs::path(exe_dir) / L"cookies.txt";
    } else {
        wchar_t local_app[MAX_PATH]{};
        DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", local_app, MAX_PATH);
        if (n > 0 && n < MAX_PATH) {
            fs::path app_cookies = fs::path(local_app) / L"ClipForge" / L"cookies.txt";
            if (fs::exists(app_cookies)) {
                cookies_path = app_cookies;
            }
        }
    }
    if (!cookies_path.empty()) {
        args.push_back(L"--cookies");
        args.push_back(cookies_path.wstring());
    }

    args.push_back(L"-o");
    args.push_back((dir / (stem + L".%(ext)s")).wstring());
    args.push_back(trimmed);

    auto on_out_line = [&](const std::string& line) {
        if (!on_progress) return;
        if (line.find("[download]") != std::string::npos) {
            std::smatch m;
            static const std::regex pct_re(R"(([0-9]+(?:\.[0-9]+)?)%)");
            if (std::regex_search(line, m, pct_re)) {
                std::wstring status = L"Загрузка: " + utf8_to_wide(m[1].str()) + L"%";
                static const std::regex spd_re(R"(at\s+([^\s]+/s))");
                if (std::regex_search(line, m, spd_re)) {
                    status += L" (" + utf8_to_wide(m[1].str()) + L")";
                }
                on_progress(status);
            }
        } else if (line.find("[Merger]") != std::string::npos) {
            on_progress(L"Объединяю видео и звук…");
        }
    };

    ProcessResult res = run_process_capture(args, cancel, on_out_line, nullptr);
    if (res.exit_code != 0) {
        std::string err = tail_str(res.stderr_data, 1200);
        if (err.empty()) err = tail_str(res.stdout_data, 1200);
        if (err.find("Sign in to confirm") != std::string::npos) {
            throw std::runtime_error(
                "YouTube запросил авторизацию (защита от ботов).\n\n"
                "Чтобы скачивать такие ролики с YouTube:\n"
                "1. Экспортируйте cookies вашего браузера (например, расширением «Get cookies.txt LOCALLY») в файл cookies.txt.\n"
                "2. Положите файл cookies.txt рядом с ClipForge.exe.\n\n"
                "Для Twitch и прямых ссылок cookies обычно не требуются.");
        }
        throw std::runtime_error("Не удалось скачать видео по ссылке:\n" + err);
    }

    fs::path mp4_out = dir / (stem + L".mp4");
    if (fs::exists(mp4_out) && fs::file_size(mp4_out) > 0) {
        return mp4_out.wstring();
    }

    for (const auto& entry : fs::directory_iterator(dir)) {
        if (entry.is_regular_file() && entry.path().stem().wstring() == stem) {
            return entry.path().wstring();
        }
    }

    throw std::runtime_error("Видео не было сохранено (возможно, превышен лимит 2 ГБ или поток недоступен).");
}

namespace {

double parse_srt_ts(const std::string& s) {
    int h = 0, m = 0, sec = 0, ms = 0;
    if (std::sscanf(s.c_str(), "%d:%d:%d,%d", &h, &m, &sec, &ms) != 4 &&
        std::sscanf(s.c_str(), "%d:%d:%d.%d", &h, &m, &sec, &ms) != 4) {
        return -1.0;
    }
    return h * 3600.0 + m * 60.0 + sec + ms / 1000.0;
}

std::string format_srt_ts(double t) {
    if (t < 0.0) t = 0.0;
    long long total_ms = static_cast<long long>(std::llround(t * 1000.0));
    long long ms = total_ms % 1000;
    long long total_sec = total_ms / 1000;
    long long sec = total_sec % 60;
    long long min = (total_sec / 60) % 60;
    long long hr = total_sec / 3600;
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%02lld:%02lld:%02lld,%03lld", hr, min, sec, ms);
    return buf;
}

std::wstring escape_ffmpeg_filter_path(const std::wstring& path) {
    std::wstring out;
    out.reserve(path.size() + 8);
    for (wchar_t ch : path) {
        if (ch == L'\\') {
            out.push_back(L'/');
        } else if (ch == L':' || ch == L'\'') {
            out.push_back(L'\\');
            out.push_back(ch);
        } else {
            out.push_back(ch);
        }
    }
    return out;
}

std::wstring build_subtitle_filter(
    const SubtitleOptions& sub,
    bool is_shorts,
    const std::wstring& effective_path) {
    int align = 2;
    int margin_v = is_shorts ? 90 : 38;
    if (sub.position == SubtitlePosition::Center) {
        align = 5;
        margin_v = 0;
    } else if (sub.position == SubtitlePosition::Top) {
        align = 8;
        margin_v = is_shorts ? 90 : 38;
    }
    wchar_t style_buf[256];
    std::swprintf(
        style_buf, 256,
        L"FontName=Arial,FontSize=%d,PrimaryColour=&H00FFFFFF,OutlineColour=&H00000000,"
        L"BorderStyle=1,Outline=2,Shadow=1,Alignment=%d,MarginV=%d",
        sub.font_size, align, margin_v);
    return L"subtitles='" + escape_ffmpeg_filter_path(effective_path) +
           L"':force_style='" + style_buf + L"'";
}

}  // namespace

std::wstring shift_srt_for_clip(
    const std::wstring& srt_path,
    double clip_start,
    double clip_end,
    const std::wstring& out_srt_path) {
    std::ifstream in(fs::path(srt_path), std::ios::binary);
    if (!in) return srt_path;
    std::string content((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    in.close();

    static const std::regex ts_line_re(
        R"((\d{2}:\d{2}:\d{2}[,\.]\d{3})\s*-->\s*(\d{2}:\d{2}:\d{2}[,\.]\d{3})(.*))");

    std::istringstream iss(content);
    std::string line;
    struct Cue {
        double start;
        double end;
        std::string tail;
        std::vector<std::string> text_lines;
    };
    std::vector<Cue> all_cues;
    while (std::getline(iss, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        std::smatch m;
        if (std::regex_match(line, m, ts_line_re)) {
            double s = parse_srt_ts(m[1].str());
            double e = parse_srt_ts(m[2].str());
            Cue cue{s, e, m[3].str(), {}};
            while (std::getline(iss, line)) {
                if (!line.empty() && line.back() == '\r') line.pop_back();
                if (line.empty()) break;
                cue.text_lines.push_back(line);
            }
            if (s >= 0.0 && e > s && !cue.text_lines.empty()) {
                all_cues.push_back(std::move(cue));
            }
        }
    }

    std::vector<Cue> shifted;
    for (const auto& c : all_cues) {
        if (c.end > clip_start && c.start < clip_end) {
            Cue nc = c;
            nc.start = std::max(0.0, c.start - clip_start);
            nc.end = std::min(clip_end - clip_start, c.end - clip_start);
            if (nc.end > nc.start) {
                shifted.push_back(std::move(nc));
            }
        }
    }

    if (shifted.empty()) {
        // Likely a clip-relative SRT (00:00..00:22)
        return srt_path;
    }

    std::ofstream out(fs::path(out_srt_path), std::ios::binary);
    if (!out) return srt_path;
    for (size_t i = 0; i < shifted.size(); ++i) {
        out << (i + 1) << "\r\n"
            << format_srt_ts(shifted[i].start) << " --> " << format_srt_ts(shifted[i].end)
            << shifted[i].tail << "\r\n";
        for (const auto& tl : shifted[i].text_lines) {
            out << tl << "\r\n";
        }
        out << "\r\n";
    }
    out.close();
    return out_srt_path;
}

void export_clip(
    const std::wstring& source,
    const Clip& clip,
    const std::wstring& destination,
    ExportMode mode,
    CancelFlag* cancel,
    const SubtitleOptions* subtitles) {
    std::wstring ffmpeg = executable(L"ffmpeg");
    if (ffmpeg.empty()) {
        throw std::runtime_error("Не найден ffmpeg. Установите FFmpeg и добавьте его в PATH.");
    }

    wchar_t start_buf[64];
    wchar_t dur_buf[64];
    std::swprintf(start_buf, 64, L"%.3f", clip.start);
    std::swprintf(dur_buf, 64, L"%.3f", clip.end - clip.start);

    std::wstring temp_srt_to_clean;
    std::wstring sub_filter;
    if (subtitles && !subtitles->path.empty() && mode != ExportMode::FastCopy) {
        std::wstring eff_sub = subtitles->path;
        std::wstring ext = to_lower_ascii(fs::path(eff_sub).extension().wstring());
        if (ext == L".srt") {
            std::wstring cand = destination + L".tmp.srt";
            eff_sub = shift_srt_for_clip(eff_sub, clip.start, clip.end, cand);
            if (eff_sub == cand) {
                temp_srt_to_clean = cand;
            }
        }
        bool is_shorts = (mode == ExportMode::ShortsCrop || mode == ExportMode::ShortsBlur);
        sub_filter = build_subtitle_filter(*subtitles, is_shorts, eff_sub);
    }

    std::vector<std::wstring> args = {
        ffmpeg,
        L"-hide_banner",
        L"-loglevel", L"error",
        L"-y",
        L"-ss", start_buf,
        L"-i", source,
        L"-t", dur_buf,
    };

    if (mode == ExportMode::FastCopy) {
        args.insert(args.end(), {
            L"-map", L"0:v:0",
            L"-map", L"0:a?",
            L"-c", L"copy",
            L"-avoid_negative_ts", L"make_zero",
            L"-movflags", L"+faststart",
            destination,
        });
    } else if (mode == ExportMode::ShortsBlur) {
        std::wstring fc =
            L"[0:v]split=2[bg][fg];"
            L"[bg]scale=1080:1920:force_original_aspect_ratio=increase,crop=1080:1920,boxblur=16:2,setsar=1[bg_blur];"
            L"[fg]scale=1080:1920:force_original_aspect_ratio=decrease,setsar=1[fg_s];"
            L"[bg_blur][fg_s]overlay=(W-w)/2:(H-h)/2";
        if (!sub_filter.empty()) {
            fc += L"," + sub_filter;
        }
        fc += L"[v]";
        args.insert(args.end(), {
            L"-filter_complex", fc,
            L"-map", L"[v]",
            L"-map", L"0:a?",
            L"-c:v", L"libx264",
            L"-preset", L"veryfast",
            L"-crf", L"20",
            L"-c:a", L"aac",
            L"-b:a", L"192k",
            L"-movflags", L"+faststart",
            destination,
        });
    } else {
        std::wstring video_filter = (mode == ExportMode::ShortsCrop)
            ? L"scale=1080:1920:force_original_aspect_ratio=increase,crop=1080:1920,setsar=1"
            : L"scale=1920:1080:force_original_aspect_ratio=increase,crop=1920:1080,setsar=1";
        if (!sub_filter.empty()) {
            video_filter += L"," + sub_filter;
        }
        args.insert(args.end(), {
            L"-map", L"0:v:0",
            L"-map", L"0:a?",
            L"-vf", video_filter,
            L"-c:v", L"libx264",
            L"-preset", L"veryfast",
            L"-crf", L"20",
            L"-c:a", L"aac",
            L"-b:a", L"192k",
            L"-movflags", L"+faststart",
            destination,
        });
    }

    ProcessResult res = run_process_capture(args, cancel);
    if (!temp_srt_to_clean.empty()) {
        std::error_code ec;
        fs::remove(fs::path(temp_srt_to_clean), ec);
    }
    if (res.exit_code != 0) {
        std::error_code ec;
        fs::remove(fs::path(destination), ec);
        throw std::runtime_error(
            "Ошибка экспорта " + wide_to_utf8(fs::path(destination).filename().wstring()) +
            ": " + tail_str(res.stderr_data, 1200));
    }
}

bool extract_clip_thumbnail(
    const std::wstring& source,
    double timestamp,
    const std::wstring& out_bmp_path,
    int width,
    int height,
    CancelFlag* cancel) {
    std::wstring ffmpeg = executable(L"ffmpeg");
    if (ffmpeg.empty()) return false;

    wchar_t ts_buf[64];
    std::swprintf(ts_buf, 64, L"%.3f", std::max(0.0, timestamp));
    wchar_t vf_buf[160];
    std::swprintf(vf_buf, 160,
                  L"scale=%d:%d:force_original_aspect_ratio=increase,crop=%d:%d",
                  width, height, width, height);

    try {
        ProcessResult res = run_process_capture({
            ffmpeg,
            L"-hide_banner",
            L"-loglevel", L"error",
            L"-y",
            L"-ss", ts_buf,
            L"-i", source,
            L"-frames:v", L"1",
            L"-vf", vf_buf,
            L"-pix_fmt", L"bgr24",
            out_bmp_path,
        }, cancel);
        return res.exit_code == 0 && fs::exists(fs::path(out_bmp_path));
    } catch (...) {
        return false;
    }
}

}  // namespace clipforge
