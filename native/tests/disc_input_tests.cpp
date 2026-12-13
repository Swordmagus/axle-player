// Build with clang++ -std=c++20 -static tests/disc_input_tests.cpp -lshlwapi
// Run in a scratch directory. No multimedia driver, Java or capture input is opened.
#include "../src/backend.h"
#include "../src/disc_folder.h"
#include "../src/vlc_worker_protocol.h"
#include <cstdio>
#include <stdexcept>

namespace {
void check(bool passed, const char* message) {
    if (!passed) throw std::runtime_error(message);
    std::printf("PASS %s\n", message);
}
}

int main() try {
    namespace fs = std::filesystem;
    namespace disc = media::disc;
    namespace wire = media::vlc_worker;
    const auto fixture = fs::current_path() / (L"disc-test-" + std::to_wstring(GetCurrentProcessId()) +
                                              L"-" + std::to_wstring(GetTickCount64()));
    if (!fs::create_directory(fixture)) throw std::runtime_error("Use a fresh scratch directory");
    const auto bd = fixture / L"BD #4% \u00e9";
    const auto bdmv = bd / L"BDMV";
    const auto index = bdmv / L"index.bdmv";
    fs::create_directories(bdmv / L"STREAM");
    check(disc::blurayUrl(bd).empty(), "a streams folder alone is not a Blu-ray");
    std::ofstream(index, std::ios::binary) << "not a valid index";
    check(disc::blurayUrl(bd).empty(), "invalid Blu-ray signature is rejected");
    std::ofstream(index, std::ios::binary) << "INDX0300";
    const auto url = disc::blurayUrl(bd);
    check(url.starts_with(L"bluray:///") && url.ends_with(L"BD%20%234%25%20%C3%A9"),
          "UTF-8 and reserved characters survive the disc URI");
    check(url == disc::blurayUrl(bdmv) && url == disc::blurayUrl(index) && url == disc::blurayUrl(bdmv / L""),
          "disc root, BDMV, trailing separator and index resolve to the same disc");
    check(disc::blurayUrl(bdmv / L"STREAM" / L"00001.m2ts").empty() && media::dvdFolderUrl(bd).empty(),
          "stream and DVD routes do not alias a Blu-ray");
    const auto dvd = fixture / L"DVD video";
    fs::create_directories(dvd / L"VIDEO_TS");
    std::ofstream(dvd / L"VIDEO_TS" / L"VIDEO_TS.IFO") << "DVDVIDEO-VMG";
    const auto dvdUrl = media::dvdFolderUrl(dvd);
    check(dvdUrl.starts_with(L"dvd:///") && dvdUrl == media::dvdFolderUrl(dvd / L"VIDEO_TS" / L"") &&
          media::dvdFolderFromUrl(dvdUrl) == dvd / L"VIDEO_TS" && disc::blurayUrl(dvd).empty(),
          "native DVD root, VIDEO_TS and URL round trip");
    check(disc::opticalAddress(L"cdda:///D:/")->audioTrack == 1 &&
          disc::opticalAddress(L"cdda:///D:/?track=99")->audioTrack == 99 &&
          disc::opticalAddress(L"vcd:///F:/")->drive == L'F' &&
          disc::opticalAddress(L"svcd:///F:/")->audioTrack == 0, "exact CD drive and bounded track selectors");
    for (const auto path : {L"vcd:///C:/other", L"vcd:///C:/?track=1", L"cdda:///D:/?track=0",
            L"cdda:///D:/?track=100", L"cdda:///D:/?track=+1", L"cdda:///D:/?track=1#2",
            L"cdda:///D:/?track=:input", L"cdda:///D:/?track=", L"cdda://server/share", L"cdda:///0:/",
            L"svcd:///", L"screen://", L"dshow://"}) {
        if (disc::opticalAddress(path)) throw std::runtime_error("invalid optical selector accepted");
    }
    check(!disc::opticalDrive(fixture.native()[0]), "local fixed drive rejected as a CD drive");
    for (const auto path : {L"dshow://", L"screen://", L"DSHOW://", L" screen://", L"screen://:option",
            L"foo/dshow://", L"dshow:", L"bluray:///C:/", L"cdda:///D:/", L"axle-preview:desktop",
            L"axle-preview:camera", L"file:///D:/", L"cdda:///D:/?track=1"}) {
        if (disc::ordinarySource(path)) throw std::runtime_error("untrusted input accepted as a regular file");
    }
    check(disc::ordinarySource(LR"(C:\Media\film.mkv)") && disc::ordinarySource(LR"(\\server\share\file.mkv)") &&
          disc::ordinarySource(LR"(\\?\C:\Media\film.mkv)") && disc::ordinarySource(L"https://example.test/v") &&
          disc::ordinarySource(L"udp://@239.1.1.1:1234"), "ordinary files, shares and network sources remain available");
    check(!disc::previewLocation(0) && !disc::previewLocation(3) &&
          disc::requiresWorker(disc::previewLocation(1)) && disc::requiresWorker(disc::previewLocation(2)) &&
          disc::requiresWorker(url) && !disc::requiresWorker(dvdUrl), "only typed previews and supported new disc routes require isolated VLC");
    media::NavigationChoices choices;
    choices.title = 4;
    choices.interactiveMenu = 0;
    choices.titles = {{0, L"Top Menu", false}, {4, L"Movie", true}};
    const auto read = wire::readNavigation(wire::navigationPayload(choices, true, true));
    using media::navigation::discActionAllowed;
    check(discActionAllowed(5, 4, 0, false) && discActionAllowed(5, 4, 0, true) &&
          !discActionAllowed(6, 0, 0, false) && discActionAllowed(6, read.title, read.interactiveMenu, true),
          "Home is separate from the Blu-ray popup on a feature title");
    for (int action = 0; action <= 4; ++action) {
        if (discActionAllowed(action, 4, 0, false) || !discActionAllowed(action, 0, 0, false) ||
            !discActionAllowed(action, read.title, read.interactiveMenu, true) || discActionAllowed(action, 4, -1, true))
            throw std::runtime_error("menu direction or activation admitted on wrong title");
    }
    check(!discActionAllowed(-1, 0, 0, true) && !discActionAllowed(7, 0, 0, true) &&
          !discActionAllowed(5, 0, -1, true) && !discActionAllowed(6, -1, 0, true),
          "invalid actions, missing menus and unknown popup titles are rejected");
    return 0;
} catch (const std::exception& error) {
    std::fprintf(stderr, "FAIL %s\n", error.what());
    return 1;
}
