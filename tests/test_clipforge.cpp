#include "clipforge_core.hpp"

#include <cassert>
#include <cmath>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <vector>

namespace fs = std::filesystem;

static void test_parse_and_format_time() {
    assert(std::abs(clipforge::parse_time(L"75.5") - 75.5) < 1e-6);
    assert(std::abs(clipforge::parse_time(L"75,5") - 75.5) < 1e-6);
    assert(std::abs(clipforge::parse_time(L"02:05") - 125.0) < 1e-6);
    assert(std::abs(clipforge::parse_time(L"01:02:03") - 3723.0) < 1e-6);
    assert(clipforge::format_time(3723) == L"01:02:03");
    assert(clipforge::format_time(125) == L"02:05");

    const std::vector<std::wstring> invalid = {L"", L"-1", L"nan", L"1:2:3:4", L"nope", L"12abc"};
    for (const auto& v : invalid) {
        bool threw = false;
        try {
            (void)clipforge::parse_time(v);
        } catch (const std::invalid_argument&) {
            threw = true;
        }
        assert(threw);
    }
}

static void test_validate_url() {
    assert(clipforge::validate_direct_video_url(L"https://cdn.example/video.MP4?token=abc") == L".mp4");
    assert(clipforge::validate_direct_video_url(L"http://cdn.example/clip.mkv") == L".mkv");

    clipforge::validate_video_url(L"https://www.youtube.com/watch?v=bb1bJ0WHrho");
    clipforge::validate_video_url(L"https://www.twitch.tv/videos/123456789");

    const std::vector<std::wstring> invalid = {
        L"https://youtube.com/watch?v=abc",
        L"file:///C:/video.mp4",
        L"ftp://cdn/video.mp4",
        L"https://user:pass@cdn.example/video.mp4",
    };
    for (const auto& v : invalid) {
        bool threw = false;
        try {
            (void)clipforge::validate_direct_video_url(v);
        } catch (const std::invalid_argument&) {
            threw = true;
        }
        assert(threw);
    }
}

static void test_scene_candidates() {
    auto clips = clipforge::make_scene_candidates({5.0, 8.0, 12.0, 65.0, 70.0}, 80.0, 20.0);
    assert(clips.size() == 2);
    assert(clips[0].score == 3);
    assert(clips[1].score == 2);
    assert(clips[0].end <= 80.0 && clips[1].end <= 80.0);

    auto empty_clips = clipforge::make_scene_candidates({}, 40.0);
    assert(empty_clips.empty());
}

static void test_audio_candidates() {
    std::vector<clipforge::AudioSample> samples = {
        {1.0, -25.0}, {2.0, -24.0}, {10.0, -8.0}, {11.0, -9.0},
        {20.0, -25.0}, {30.0, -26.0}, {50.0, -10.0}, {60.0, -25.0}
    };
    auto clips = clipforge::make_audio_candidates(samples, 70.0, 20.0, 4.0);
    assert(clips.size() == 2);
    assert(clips[0].score == -8);
    assert(clips[1].score == -10);
    assert(clips[0].end <= 70.0 && clips[1].end <= 70.0);

    assert(clipforge::make_audio_candidates({}, 40.0).empty());
}

static void test_executable_lookup() {
    auto ffmpeg = clipforge::executable(L"ffmpeg");
    auto ffprobe = clipforge::executable(L"ffprobe");
    // In ClipForge directory, bin/ffmpeg.exe or PATH should exist; just ensure it doesn't crash
    (void)ffmpeg;
    (void)ffprobe;
}

int main() {
    test_parse_and_format_time();
    test_validate_url();
    test_scene_candidates();
    test_audio_candidates();
    test_executable_lookup();
    std::cout << "All ClipForge C++ tests passed!" << std::endl;
    return 0;
}
