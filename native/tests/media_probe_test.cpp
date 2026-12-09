// SPDX-License-Identifier: GPL-3.0-or-later
#include "../src/media_probe.h"
#include "../src/library.h"
#include <iostream>
#include <fstream>
#include <future>
using namespace media;
int wmain(int argc,wchar_t** argv){
    if(argc!=3)return 2;std::filesystem::path root=argv[1],output=argv[2];std::filesystem::create_directories(output);
    int failures=0,checks=0;auto check=[&](bool ok,const char* name){++checks;std::cout<<(ok?"PASS ":"FAIL ")<<name<<'\n';if(!ok)++failures;};
    MediaProbe probe(root/L"runtimes"/L"mpc-hc-x64");
    auto first=std::async(std::launch::async,[&]{return probe.inspect(root/L"tests"/L"media"/L"sdr-test.mp4");});
    auto second=std::async(std::launch::async,[&]{return probe.inspect(root/L"tests"/L"media"/L"audio-test.wav");});
    const auto videoResult=first.get(),audioResult=second.get();
    check(videoResult.videoStreams==1 && audioResult.videoStreams==0 && audioResult.audioStreams==1,
          "concurrent first inspections isolate handles and share completed API initialization");
    auto sdr=probe.inspect(root/L"tests"/L"media"/L"sdr-test.mp4");
    check(sdr.available&&sdr.videoStreams==1&&sdr.audioStreams==1&&sdr.videoCodec==L"AVC"&&!sdr.pq&&!sdr.hlg&&!sdr.dolbyVision,"ordinary SDR video is identified from actual streams");
    auto audio=probe.inspect(root/L"tests"/L"media"/L"audio-test.wav");check(audio.available&&audio.videoStreams==0&&audio.audioStreams==1&&audio.audioCodec==L"PCM","audio-only stream detection");
    auto hdr=probe.inspect(root/L"tests"/L"media"/L"hdr10-test.mkv");
    std::cout<<"HDR codec="<<utf8(hdr.videoCodec)<<" transfer="<<utf8(hdr.transfer)<<" primaries="<<utf8(hdr.primaries)<<" depth="<<utf8(hdr.bitDepth)<<'\n';
    check(hdr.available&&hdr.videoCodec==L"HEVC"&&hdr.pq&&hdr.bitDepth==L"10"&&!hdr.dolbyVision,"PQ Main10 metadata identified without a Dolby Vision output claim");
    auto multi=probe.inspect(root/L"tests"/L"media"/L"multitrack-test.mkv");check(multi.available&&multi.audioStreams==2&&multi.subtitleStreams==1,"multiple audio and subtitle streams counted");
    auto mixed=probe.inspect(root/L"tests"/L"media"/L"metadata"/L"sdr-hdr-video-tracks.mkv");
    check(mixed.available&&mixed.videoStreams==2&&mixed.videoDetails.size()==2&&!mixed.videoDetailsTruncated&&
          mixed.videoDetails[0].index==0&&mixed.videoDetails[0].codec==L"AVC"&&!mixed.videoDetails[0].pq&&
          mixed.videoDetails[1].index==1&&mixed.videoDetails[1].codec==L"HEVC"&&mixed.videoDetails[1].pq&&
          mixed.videoDetails[1].bitDepth==L"10"&&!mixed.pq&&mixed.videoCodec==L"AVC",
          "different SDR and HDR video streams keep separate source metadata");
    auto reversed=probe.inspect(root/L"tests"/L"media"/L"metadata"/L"hdr-sdr-video-tracks.mkv");
    check(reversed.available&&reversed.videoDetails.size()==2&&reversed.pq&&reversed.videoCodec==L"HEVC"&&
          reversed.videoDetails[0].pq&&!reversed.videoDetails[1].pq&&reversed.videoDetails[1].codec==L"AVC",
          "first-stream compatibility fields follow actual stream order");
    ProbeBudget budget;
    auto bounded=probe.inspect(root/L"tests"/L"media"/L"metadata"/L"hdr-sdr-video-tracks.mkv",false,&budget);
    check(bounded.available&&!budget.limited&&budget.reads>0&&budget.reads<=ProbeBudget::maxReads&&
          budget.bytesRead<=ProbeBudget::maxBytes&&bounded.videoDetails.size()==2&&
          !bounded.videoDetails[0].defaultTrack&&bounded.videoDetails[0].hdrCompatibility==L"HDR10"&&
          bounded.videoDetails[1].defaultTrack&&!bounded.videoDetails[1].pq,
          "bounded routing inspection keeps the marked default separate from the HDR stream");
    auto renamed=output/L"misleading-hdr-name.txt";std::filesystem::copy_file(root/L"tests"/L"media"/L"sdr-test.mp4",renamed,std::filesystem::copy_options::overwrite_existing);auto misleading=probe.inspect(renamed);
    check(misleading.available&&misleading.videoCodec==L"AVC"&&!misleading.pq&&!misleading.dolbyVision,"content identification ignores filename and extension");
    check(!probe.inspect(output/L"missing.mkv").available,"missing source fails cleanly");
    check(!probe.inspect(L"https://example.invalid/video.mkv").available,"probe does not fetch network URLs");
    MediaProbe missing(output/L"absent-runtime");check(!missing.inspect(renamed).available&&!missing.inspect(renamed).available,"missing library can be retried safely");
    auto again=probe.inspect(root/L"tests"/L"media"/L"sdr-test.mp4");check(again.available&&again.videoCodec==sdr.videoCodec,"repeat inspection preserves a valid reader");
    std::cout<<checks<<" checks, "<<failures<<" failures\n";return failures?1:0;
}
