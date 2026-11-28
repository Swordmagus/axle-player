// Diagnostic only: process-local native HandleTracing ABI, verified against PHNT.
// This interface is not a stable public Win32 contract; check every returned status.
#pragma once
#include <windows.h>
#include <psapi.h>
#include <array>
#include <cstdint>
#include <cstddef>
#include <string>
#include <vector>
#include <algorithm>
#include <ostream>
namespace owntrace {
struct ClientId{HANDLE process;HANDLE thread;};
struct Entry{HANDLE handle;ClientId client;ULONG type;void* stacks[16];};
struct Query{HANDLE handle;ULONG total;Entry entries[1];};
struct Enable{ULONG flags;ULONG totalSlots;};
static_assert(sizeof(void*)==8 && sizeof(Entry)==160 && offsetof(Query,entries)==16);
class History{
 using Set=LONG(NTAPI*)(HANDLE,ULONG,void*,ULONG);
 using Get=LONG(NTAPI*)(HANDLE,ULONG,void*,ULONG,ULONG*);
 Set set_{};Get get_{};bool enabled_{};
public:
 LONG enableStatus=static_cast<LONG>(0xc0000002u),disableStatus=static_cast<LONG>(0xc0000002u);
 explicit History(ULONG slots=65536){
  auto module=GetModuleHandleW(L"ntdll.dll");
  if (!module) return;
  set_=reinterpret_cast<Set>(GetProcAddress(module,"NtSetInformationProcess"));get_=reinterpret_cast<Get>(GetProcAddress(module,"NtQueryInformationProcess"));
  if(set_&&get_){Enable value{0,slots};enableStatus=set_(GetCurrentProcess(),32,&value,sizeof(value));enabled_=enableStatus>=0;}
 }
 History(const History&)=delete;History&operator=(const History&)=delete;
 ~History(){disable();}
 bool enabled()const{return enabled_;}
 LONG disable(){if(enabled_){disableStatus=set_(GetCurrentProcess(),32,nullptr,0);if(disableStatus>=0)enabled_=false;}return disableStatus;}
 struct Result{LONG status{};ULONG reported{};std::vector<Entry> records;};
 Result query(HANDLE handle)const{
  Result result;result.status=static_cast<LONG>(0xc0000002u);if(!enabled_)return result;
  constexpr size_t capacity=1024;constexpr size_t bytes=offsetof(Query,entries)+sizeof(Entry)*capacity;
  std::vector<uint64_t> storage((bytes+7)/8);auto value=reinterpret_cast<Query*>(storage.data());value->handle=handle;ULONG returned{};
  result.status=get_(GetCurrentProcess(),32,value,static_cast<ULONG>(bytes),&returned);result.reported=value->total;
  if(result.status>=0&&value->total<=capacity){result.records.assign(value->entries,value->entries+value->total);}
  else if(result.status>=0){result.status=static_cast<LONG>(0xc0000004u);}
  return result;
 }
};
struct Module{uintptr_t base{};DWORD size{};std::string name;std::wstring path;};
inline std::string utf8(const std::wstring& value){int size=WideCharToMultiByte(CP_UTF8,0,value.data(),static_cast<int>(value.size()),nullptr,0,nullptr,nullptr);std::string out(size,'\0');WideCharToMultiByte(CP_UTF8,0,value.data(),static_cast<int>(value.size()),out.data(),size,nullptr,nullptr);return out;}
inline std::vector<Module> modules(){
 std::vector<HMODULE> list(1024);DWORD bytes{};std::vector<Module> result;
 for (;;) {
  const DWORD allocated=static_cast<DWORD>(list.size()*sizeof(HMODULE));
  if(!EnumProcessModulesEx(GetCurrentProcess(),list.data(),allocated,&bytes,LIST_MODULES_ALL))return result;
  if(bytes<=allocated)break;
  if(bytes%sizeof(HMODULE))return result;
  list.resize(bytes/sizeof(HMODULE));
 }
 for(size_t i=0;i<bytes/sizeof(HMODULE);++i){MODULEINFO info{};std::array<wchar_t,32768> path{};if(!GetModuleInformation(GetCurrentProcess(),list[i],&info,sizeof(info)))continue;DWORD n=GetModuleFileNameW(list[i],path.data(),static_cast<DWORD>(path.size()));if(!n||n>=path.size())continue;std::wstring file(path.data(),n);auto pos=file.find_last_of(L"\\/");result.push_back({reinterpret_cast<uintptr_t>(info.lpBaseOfDll),info.SizeOfImage,utf8(pos==file.npos?file:file.substr(pos+1)),file});}
 return result;
}
inline std::string hex(uintptr_t number){constexpr char digits[]="0123456789abcdef";std::string out;do{out+=digits[number&15];number>>=4;}while(number);std::reverse(out.begin(),out.end());return "0x"+out;}
inline std::string escape(const std::string& text){std::string out="\"";for(char c:text){if(c=='"'||c=='\\')out+='\\';const auto n=static_cast<unsigned char>(c);if(n>=32)out+=c;else{constexpr char d[]="0123456789abcdef";out+="\\u00";out+=d[n>>4];out+=d[n&15];}}return out+'"';}
inline void writeRecords(std::ostream& out,const History::Result& result,const std::vector<Module>& catalog){
 out<<"{\"status\":"<<escape(hex(static_cast<uint32_t>(result.status)))<<",\"reported\":"<<result.reported<<",\"records\":[";
 bool first=true;for(const auto&entry:result.records){if(!first)out<<',';first=false;out<<"{\"handle\":"<<reinterpret_cast<uintptr_t>(entry.handle)<<",\"type\":"<<entry.type<<",\"threadId\":"<<reinterpret_cast<uintptr_t>(entry.client.thread)<<",\"stack\":[";bool firstFrame=true;
  for(auto frame:entry.stacks){auto address=reinterpret_cast<uintptr_t>(frame);if(!address)continue;if(!firstFrame)out<<',';firstFrame=false;auto module=std::find_if(catalog.begin(),catalog.end(),[&](const auto&m){return address>=m.base&&address-m.base<m.size;});out<<"{\"module\":"<<(module!=catalog.end()?escape(module->name):"null")<<",\"rva\":"<<(module!=catalog.end()?escape(hex(address-module->base)):"null")<<",\"address\":"<<escape(hex(address))<<'}';}out<<"]}";}
 out<<"]}";
}
} // namespace owntrace
