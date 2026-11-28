#include "../src/playback_time.h"
#include <iostream>
#include <utility>

int main() {
    unsigned checked=0;
    for (const auto& [text,expected]: {
        std::pair<std::wstring_view,double>{L"0",0.}, {L" 65.125 ",65.125}, {L"0:00.001",.001},
        {L"00:12.3456",12.3456}, {L"2.0015",2.0015}, {L"0.123456789",.123456789}, {L"2:03.4",123.4}, {L"00:01:00.50",60.5}, {L"1:02:03.456",3723.456},
        {L"200:02",12002.}, {L"000:09:9",549.}, {L"3599999999.999",3599999999.999}}) {
        const auto parsed=media::parsePlaybackTime(text);
        if (!parsed || *parsed!=expected) { std::wcerr<<L"Invalid result for "<<text<<L'\n'; return 1; }
        ++checked;
    }
    for (std::wstring_view text:{L"",L" ",L"-2",L"+3",L"NaN",L"inf",L"1e2",L"1:",L":12",L"1::22",L"1:60",
        L"1:00:60",L"0:061",L"1:02:03:04",L"1.1234567890",L".5",L"1.",L"1:1 .5",L"23x",L"999999999999999999999999"}) {
        if (media::parsePlaybackTime(text)) { std::wcerr<<L"Unexpected acceptance of "<<text<<L'\n'; return 2; }
        ++checked;
    }
    if (!media::playbackTimeInRange(0.,2.) || !media::playbackTimeInRange(2.,2.) || media::playbackTimeInRange(2.001,2.) ||
        media::playbackTimeInRange(-1.,2.) || media::playbackTimeInRange(0.,0.) || media::playbackTimeInRange(NAN,2.) ||
        media::playbackTimeInRange(1.,INFINITY)) return 3;
    std::cout<<checked+7<<" playback time cases passed\n";
}
