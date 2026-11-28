#include "../ui_winui/resource_checkpoint_io.h"
#include <algorithm>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>
namespace io=media::resource_checkpoint_io;
namespace fs=std::filesystem;
static_assert(offsetof(FILE_RENAME_INFO,FileName)==20&&sizeof(void*)==8);
void write(fs::path const&file,char const* text){std::ofstream out(file,std::ios::binary|std::ios::trunc);out<<text;out.close();if(!out)throw std::runtime_error("fixture write failed");}
std::string read(fs::path const&file){std::ifstream in(file,std::ios::binary);return {std::istreambuf_iterator<char>(in),{}};}
int wmain(int argc,wchar_t**argv){
    if(argc!=2)return 2;const fs::path root=argv[1];fs::create_directories(root);
    struct Check{char const*name;bool pass;};std::vector<Check>checks;auto check=[&](char const*n,bool p){checks.push_back({n,p});};
    auto source=root/L"checkpoint.tmp",target=root/L"checkpoint.json";
    write(source,"new-1");auto result=io::replace(source,target);
    check("new-target-rename",result.success&&read(target)=="new-1"&&!fs::exists(source));
    HANDLE reader=CreateFileW(target.c_str(),GENERIC_READ,FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,nullptr,OPEN_EXISTING,0,nullptr);
    if(reader==INVALID_HANDLE_VALUE)return 3;
    write(source,"new-2");result=io::replace(source,target);
    char old[32]{};DWORD count{};const bool oldReadable=ReadFile(reader,old,31,&count,nullptr)!=FALSE;
    check("delete-sharing-reader-allows-single-atomic-replace",result.success&&read(target)=="new-2");
    check("existing-reader-retains-complete-old-snapshot",oldReadable&&std::string(old,count)=="new-1");
    CloseHandle(reader);
    reader=CreateFileW(target.c_str(),GENERIC_READ,FILE_SHARE_READ|FILE_SHARE_WRITE,nullptr,OPEN_EXISTING,0,nullptr);
    if(reader==INVALID_HANDLE_VALUE)return 4;
    write(source,"new-3");result=io::replace(source,target);
    check("incompatible-reader-is-a-visible-sharing-fault",!result.success&&result.stage==io::Stage::rename&&result.win32Error==ERROR_SHARING_VIOLATION);
    check("failed-replace-preserves-old-target-and-new-temp-evidence",read(target)=="new-2"&&read(source)=="new-3");
    CloseHandle(reader);
    result=io::replace(source,target);check("later-explicit-operation-succeeds-after-reader-release",result.success&&read(target)=="new-3");
    result=io::replace(root/L"absent.tmp",target);
    check("missing-source-reports-open-stage-and-native-code",!result.success&&result.stage==io::Stage::openSource&&result.win32Error==ERROR_FILE_NOT_FOUND);
    write(source,"must-not-cross-directory");fs::create_directories(root/L"other");result=io::replace(source,root/L"other"/L"checkpoint.json");
    check("cross-directory-use-is-rejected-without-mutation",!result.success&&result.stage==io::Stage::validate&&fs::exists(source)&&!fs::exists(root/L"other"/L"checkpoint.json"));
    const bool passed=std::all_of(checks.begin(),checks.end(),[](auto const&c){return c.pass;});
    std::cout<<"{\"pass\":"<<(passed?"true":"false")<<",\"checks\":[";
    for(std::size_t i=0;i<checks.size();++i){if(i)std::cout<<',';std::cout<<"{\"name\":\""<<checks[i].name<<"\",\"pass\":"<<(checks[i].pass?"true":"false")<<'}';}
    std::cout<<"]}\n";return passed?0:1;
}
