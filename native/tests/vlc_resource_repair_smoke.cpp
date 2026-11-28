// Real generated-media regression; not an optical HDR/Dolby/Atmos test.
#include "vlc_backend.h"
#include <filesystem>
#include <fstream>
#include <iostream>
#include <chrono>
#include <thread>
#include <cmath>
#include <functional>
#include <vector>
#include <string_view>
#include <array>
#ifdef MEDIA_TEST_MMDEVICE_SEMAPHORE
#include <atomic>
static std::atomic<unsigned> closedSemaphores{}, invalidClosures{};
extern "C" __declspec(dllexport) void WINAPI MediaTestSemaphoreClosed(BOOL verified) {
    if (verified) ++closedSemaphores;
    else ++invalidClosures;
}
#endif
namespace fs=std::filesystem;
struct Check{std::string name;bool pass;};
std::vector<Check> checks;
void check(const std::string& name,bool value){checks.push_back({name,value});std::cout<<(value?"PASS ":"FAIL ")<<name<<std::endl;if(!value)throw std::runtime_error(name);}
void pump(){MSG m{};while(PeekMessageW(&m,nullptr,0,0,PM_REMOVE))if(m.message!=WM_QUIT){TranslateMessage(&m);DispatchMessageW(&m);}}
void wait(const char* name,const std::function<bool()>& pred,unsigned limit=15000){auto end=GetTickCount64()+limit;do{pump();if(pred())return;Sleep(10);}while(GetTickCount64()<end);throw std::runtime_error(name);}
std::string escaped(const std::string&s){std::string o="\"";for(char c:s){if(c=='"'||c=='\\')o+='\\';if(static_cast<unsigned char>(c)>=32)o+=c;}return o+'"';}
int wmain(int argc,wchar_t**argv){
 const bool audioOnly=argc==5 && std::wstring_view(argv[4])==L"--audio-only";
 if(argc!=4 && !audioOnly)return 2;auto runtime=fs::absolute(argv[1]);auto fixtures=fs::absolute(argv[2]);auto output=fs::absolute(argv[3]);fs::create_directories(output);std::string error;HWND host=nullptr;bool passed=false;
 try{
  host=CreateWindowExW(0,L"STATIC",L"Isolated generated-media resource repair regression",WS_OVERLAPPEDWINDOW,0,0,660,420,nullptr,nullptr,GetModuleHandleW(nullptr),nullptr);
  auto video=CreateWindowExW(0,L"STATIC",L"",WS_CHILD|WS_VISIBLE|WS_CLIPCHILDREN|WS_CLIPSIBLINGS,0,0,640,360,host,nullptr,GetModuleHandleW(nullptr),nullptr);check("own hidden native host",host&&video&&!IsWindowVisible(video)&&!IsWindowVisible(host));
  media::VlcBackend backend(runtime);check("lazy initialization",!backend.hasNativeInstance()&&!backend.hasNativePlayer());
  const std::array<const wchar_t*,3> files={L"audio-test.wav",L"sdr-test.mp4",L"hdr10-test.mkv"};
  for(unsigned pass=0;pass<files.size();++pass){const unsigned i=audioOnly?0:pass;const auto label=i==0?"audio":i==1?"SDR":"HDR10-readiness";std::wstring message;
#ifdef MEDIA_TEST_MMDEVICE_SEMAPHORE
   const unsigned closesBefore=closedSemaphores.load();
#endif
   check(std::string(label)+" fixture exists",fs::is_regular_file(fixtures/files[i]));backend.volume(43);backend.mute(true);backend.rate(1.25);
   check(std::string(label)+" open accepted",backend.open((fixtures/files[i]).wstring(),video,host,message));
   wait("media readiness",[&]{auto s=backend.poll();if(s.status==media::Status::error)throw std::runtime_error("decode/presentation error");return s.status==media::Status::playing&&s.position>.1;});
   auto state=backend.poll();check(std::string(label)+" clock/controls",state.duration>1&&state.volume==43&&state.muted&&std::abs(state.rate-1.25)<.01);
   if(i==0)check("audio track available",!backend.audioTracks().empty());
   if(i==1)check("external subtitle accepted",backend.addSubtitle((fixtures/L"external-subtitles.srt").wstring()));
   backend.pause();wait("pause",[&]{return backend.poll().status==media::Status::paused;});check(std::string(label)+" pause",true);
   backend.seek(std::min(1.0,state.duration*.25));backend.play();wait("seek/resume",[&]{auto s=backend.poll();return s.status==media::Status::playing&&s.position>=.8;});check(std::string(label)+" seek/resume",true);
   if(i){auto image=output/(i==1?L"sdr-frame.png":L"hdr10-frame.png");check(std::string(label)+" snapshot accepted",backend.snapshot(image.wstring()));wait("PNG written",[&]{std::error_code ec;return fs::is_regular_file(image,ec)&&fs::file_size(image,ec)>100;});check(std::string(label)+" PNG written",true);auto after=backend.poll().position;wait("clock after snapshot",[&]{auto current=backend.poll();return current.status==media::Status::playing&&current.position>after+.3;});check(std::string(label)+" clock after snapshot",true);}
   backend.stop();check(std::string(label)+" stop",backend.poll().status==media::Status::stopped);backend.shutdown();check(std::string(label)+" native objects released",!backend.hasNativeInstance()&&!backend.hasNativePlayer());
#ifdef MEDIA_TEST_MMDEVICE_SEMAPHORE
   if(audioOnly)check("audio cycle "+std::to_string(pass+1)+" closed its initialized semaphore",
                      closedSemaphores.load()>closesBefore && !invalidClosures.load());
#endif
  }
  if (!audioOnly) {
   std::wstring message;check("missing source rejected",!backend.open((output/L"missing.mp4").wstring(),video,host,message));check("missing source no native objects",!backend.hasNativeInstance()&&!backend.hasNativePlayer());
   auto bad=output/L"malformed.mp4";{std::ofstream f(bad,std::ios::binary);f<<"deliberately invalid generated media\n";}
   check("malformed accepted asynchronously",backend.open(bad.wstring(),video,host,message));wait("malformed failure",[&]{auto s=backend.poll();return s.status==media::Status::error||s.status==media::Status::ended||s.status==media::Status::stopped;});backend.shutdown();check("malformed native cleanup",!backend.hasNativeInstance()&&!backend.hasNativePlayer());
   check("open after malformed",backend.open((fixtures/L"audio-test.wav").wstring(),video,host,message));wait("recovery",[&]{return backend.poll().status==media::Status::playing;});backend.shutdown();check("recovery cleanup",!backend.hasNativeInstance()&&!backend.hasNativePlayer());
   check("cancel open accepted",backend.open((fixtures/L"sdr-test.mp4").wstring(),video,host,message));backend.stop();backend.shutdown();check("cancel native cleanup",!backend.hasNativeInstance()&&!backend.hasNativePlayer());
  }
#ifdef MEDIA_TEST_MMDEVICE_SEMAPHORE
  std::cout << "verified_semaphore_closes=" << closedSemaphores.load() << " invalid_closes=" << invalidClosures.load() << std::endl;
  check("forced pre-thread cleanup closed the actual semaphore",closedSemaphores.load()>=3 && !invalidClosures.load());
#endif
  passed=true;
 }catch(const std::exception&e){error=e.what();std::cerr<<"REPAIR_SMOKE_ERROR "<<error<<std::endl;}
 if(host)DestroyWindow(host);std::ofstream report(output/L"functional-results.json");report<<"{";
#ifdef MEDIA_TEST_MMDEVICE_SEMAPHORE
 report<<"\"verifiedSemaphoreCloses\":"<<closedSemaphores.load()<<",\"invalidSemaphoreCloses\":"<<invalidClosures.load()<<',';
#endif
 report<<"\"schemaVersion\":1,\"passed\":"<<(passed?"true":"false")<<",\"error\":"<<escaped(error)<<",\"ownProcessId\":"<<GetCurrentProcessId()<<",\"tests\":[";bool first=true;for(const auto&c:checks){if(!first)report<<',';first=false;report<<"{\"name\":"<<escaped(c.name)<<",\"passed\":"<<(c.pass?"true":"false")<<'}';}report<<"],\"limits\":[\"Generated media clock/control/PNG readiness only; no optical HDR accuracy, Dolby Vision, audio bitstream or Atmos result.\",\"Missing/malformed media and cancellation do not force every native allocation/COM failure path.\"]}\n";std::cout<<(passed?"RESOURCE_REPAIR_SMOKE_PASS":"RESOURCE_REPAIR_SMOKE_FAIL")<<std::endl;return passed?0:1;
}
