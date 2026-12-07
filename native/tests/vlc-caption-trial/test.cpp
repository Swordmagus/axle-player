#include "caption.h"
#include <cstdio>
#include <cstdlib>
#include <filesystem>

namespace {
int checks{};
void check(bool ok, const char* test) {
    if (!ok) {
        std::fprintf(stderr, "FAILED %s\n", test);
        std::exit(1);
    }
    ++checks;
}
}

int wmain(int argc, wchar_t** argv) {
    using namespace media::caption_trial;
    if (argc != 2) return 2;
    const View floating{1386,892,96,1280,720,false};
    check(clearance(floating) == 45, "16:9 source under floating rail");
    check(clearance({2772,1784,192,1280,720,false}) == 45, "DPI invariance");
    check(clearance({1920,1080,96,1280,720,true}) == 84, "screen inset");
    check(clearance({960,1000,96,1280,720,false}) == 0, "natural letterbox");
    check(clearance({720,310,96,1280,720,false}) == 0, "small viewport");
    check(clearance({1386,892,96,0,0,false}) == 0, "missing extent");
    check(clearance({1600,320,96,1280,720,false}) == 0, "oversized lift");

    char encoding[] = "UTF-8";
    libvlc_subtitle_track_t subtitle{encoding};
    libvlc_video_track_t video{};
    video.i_width = 1280; video.i_height = 720;
    video.i_sar_num = 1; video.i_sar_den = 1;
    libvlc_media_track_t text{}, image{};
    image.video = &video;
    image.i_type = libvlc_track_video;
    image.i_id = 2;
    text.subtitle = &subtitle;
    text.i_type = libvlc_track_text;
    text.i_id = 7;
    text.i_codec = 0x74627573; // subt
    libvlc_media_track_t* tracks[] = {&image, &text, &text};
    const auto valid = [&] { return matches(tracks, 2, 2, 7, floating); };
    check(valid(), "single selected subtitle");
    check(!matches(tracks, 3, 2, 7, floating), "ambiguous subtitle tracks");
    check(!matches(tracks, 2, 2, -1, floating), "disabled subtitles");
    check(!matches(tracks, 2, 1, 7, floating), "different video");
    for (unsigned other : {0u,0x20617373u,0x67706462u}) { // unknown, ssa, bdpg
        text.i_codec = other;
        check(!valid(), "unsupported codec");
    }
    text.i_codec = 0x74627573;
    subtitle.psz_encoding = nullptr;
    check(!valid(), "missing text encoding");
    subtitle.psz_encoding = encoding;
    video.i_width = 720;
    check(!valid(), "mismatched source and composition");
    video.i_width = 1280;
    video.i_sar_num = 2;
    check(!valid(), "anamorphic");
    video.i_sar_num = 1;
    video.i_orientation = libvlc_video_orient_top_right;
    check(!valid(), "transformed video");

    const std::filesystem::path root(argv[1]);
    const auto lib = root / "libvlc.dll";
    check(pinned(lib.c_str(), "C0B1BEDBC8E11267B39111733920A6AF73D08791E333E4F8902EAFFE4DAF6DB9", 192448), "VLC DLL");
    check(pinned((root / "libvlccore.dll").c_str(), "7BD778B2556539953033B59833419A5C265DB4F5F00DF0D2DA036B3ABC4BD5AA", 2827152), "core DLL");
    check(pinned((root / "plugins/video_output/libdirect3d11_plugin.dll").c_str(),
                 "9627309EB34C34EED42C5CF4FC2F13A186970C6FC625A65D27685B40754E6AAB", 1111707), "composition plugin");
    check(!pinned(lib.c_str(), "C0B1BEDBC8E11267B39111733920A6AF73D08791E333E4F8902EAFFE4DAF6DB0", 192448), "unknown runtime");
    std::printf("%d policy and hash checks passed\n", checks);
    return 0;
}
