// Exercise the launcher against a disposable cache without launching a player.
#define wmain reviewLauncherEntry
#include "Run.cpp"
#undef wmain
#if __has_include("native/probes/smoke_receipt.h")
#include "native/probes/smoke_receipt.h"
#else
#include "../../native/probes/smoke_receipt.h"
#endif
#include <shellapi.h>
#include <future>
#include <thread>

int wmain(int argc,wchar_t** argv) try {
    if(argc==2 && std::wstring_view(argv[1])==L"--wait-test"){Sleep(30000);return 0;}
    if(argc==3 && std::wstring_view(argv[1])==L"--check-junction"){
        const auto path=fs::absolute(argv[2]).lexically_normal();
        const auto attributes=GetFileAttributesW(path.c_str());
        if(attributes==INVALID_FILE_ATTRIBUTES || !(attributes&FILE_ATTRIBUTE_REPARSE_POINT))return 2;
        PlaybackFiles checked;
        try {checked.open(path,true);} catch(const std::runtime_error&){return 0;}
        return 1;
    }
    if(argc!=2) {std::cerr<<"Usage: RunTests.exe NEW_FIXTURE_DIRECTORY\n";return 2;}
    const auto fixture=fs::absolute(argv[1]).lexically_normal();
    if(!fs::create_directory(fixture)) throw std::runtime_error("Supply a new fixture directory.");
    auto require=[](bool ok,const char* reason){if(!ok)throw std::runtime_error(reason);};
    auto rejects=[&](auto action,const char* reason){
        try {action();}catch(const std::exception&){return;}
        throw std::runtime_error(reason);
    };
    {
        const auto sample=fixture/"receipt-media";
        std::ofstream(sample,std::ios::binary)<<"abc";
        const auto small=media::smoke_receipt::measure(sample,3);
        const auto oversized=media::smoke_receipt::measure(sample,2);
        require(small && small->sha256=="ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad",
                "media within the hash limit lost its complete SHA-256");
        require(oversized && oversized->sha256.empty() && oversized->size==3 &&
                oversized->fileId==small->fileId && oversized->volume==small->volume && oversized->lastWrite==small->lastWrite,
                "oversized media lost its file identity or received a partial hash");
    }
    {
        const auto root=fixture/"compiler",bin=root/"bin",header=root/"include"/"sample.h";
        fs::create_directories(bin);fs::create_directories(header.parent_path());
        for(const auto* exe:{"clang++.exe","llvm-windres.exe","ld.lld.exe"})std::ofstream(bin/exe)<<"fixture";
        std::ofstream(header)<<"first";
        auto key=[&](){Sha256 k;compilerInputs(k,bin);return k.finish();};
        const auto original=key();
        std::ofstream(header)<<"second";
        const auto changed=key();
        require(original!=changed,"toolchain header did not affect build identity");
        std::ofstream(bin/"ld.lld.exe")<<"second";
        require(key()!=changed,"linker did not affect build identity");
    }
    for(const char* invalid:{".","..","../parent","a/../b","a\tb","C:/absolute","CON","media/Nul.txt","x/aux .txt","LPT9.txt","sound/track.","trailing ","bad?name","a|b","q*record"})
        rejects([&]{relativeFile(invalid);},"invalid relative path accepted");
    rejects([&]{relativeFile(std::string("runtimes/a\0b",12));},"embedded nul accepted");
    const Args expected{L"test.exe",L"",L"ordinary",L"two words",L"quote\"in",L"ends in slash\\"};
    std::wstring command;
    for(const auto& value:expected){if(!command.empty())command+=L' ';command+=quote(value);}
    int count=0;
    auto parsed=std::unique_ptr<LPWSTR,decltype(&LocalFree)>(CommandLineToArgvW(command.c_str(),&count),&LocalFree);
    require(parsed!=nullptr,"command-line parsing failed");
    Args actual(parsed.get(),parsed.get()+count);
    require(actual==expected,"Windows argv round trip failed");
    {
        const auto caller = fs::current_path();
        struct RestoreDirectory {
            Path path;
            ~RestoreDirectory() { std::error_code error; fs::current_path(path, error); }
        } restore{caller};
        fs::current_path(fixture);
        fs::create_directory(L"VIDEO_TS");
        std::ofstream("5") << "A positional file whose name is also a numeric argument.";
        Args mediaArgs{L"--resource-cycles", L"5", L"VIDEO_TS", L"--smoke-report", L"--result.json",
                       L"https://example.com/clip?start=5", L"--open", L"--clip.mkv", L"--profile", L"--test-profile"};
        resolvePlayerPaths(mediaArgs);
        require(mediaArgs[1] == L"5", "numeric literal resolved as a file");
        require(Path(mediaArgs[2]) == fixture / L"VIDEO_TS", "relative disc folder was not resolved");
        require(Path(mediaArgs[4]) == fixture / L"--result.json", "dash-prefixed output path was not resolved");
        require(mediaArgs[5] == L"https://example.com/clip?start=5", "media URL was rewritten");
        require(Path(mediaArgs[7]) == fixture / L"--clip.mkv", "dash-prefixed media path was not resolved");
        require(mediaArgs[9] == L"--test-profile", "profile identifier resolved as a path");
    }
    const Path cache=fixture/"cache";
    prepareCacheDirectory(cache);
    {
        // An installer-like first run writes its publication lock only after the
        // cache root exists with the ACL applied to later build directories.
        DWORD required{};
        const auto directory=media::extendedFilePath(cache);
        GetFileSecurityW(directory.c_str(),DACL_SECURITY_INFORMATION,nullptr,0,&required);
        require(required>0,"could not size the cache security descriptor");
        std::vector<BYTE> descriptor(required);
        require(GetFileSecurityW(directory.c_str(),DACL_SECURITY_INFORMATION,descriptor.data(),required,&required),
                "could not read the cache ACL");
        SECURITY_DESCRIPTOR_CONTROL control{};
        DWORD revision{};
        require(GetSecurityDescriptorControl(descriptor.data(),&control,&revision) && (control&SE_DACL_PROTECTED),
                "new cache root did not receive a protected DACL");
        prepareCacheDirectory(cache);
    }
    fs::create_directories(cache/output);
    const auto module=output/"fixture.dll";
    std::ofstream(cache/module)<<"approved test input";
    const auto hash=digest(cache/module);
    for(const auto& name:{shellName,workerName}) std::ofstream(cache/output/name)<<"test output";
    std::ofstream(cache/"Built.sha256")<<digest(cache/output/shellName)<<'\n'<<digest(cache/output/workerName)<<'\n';
    const auto expectedOutputsForTest=readOutputs(cache/"Built.sha256");
    recordLocalOutputs(cache,expectedOutputsForTest);
    require(inside(cache/"child",fixture) && inside(fixture,fixture) && !inside(fixture.parent_path(),fixture) &&
            !inside(fixture.parent_path()/(fixture.filename().native()+L"-sibling"),fixture),"component containment");
    {
        CacheLease first(cache,false),second(cache,false);
        rejects([&]{CacheLease writer(cache,true);},"concurrent exclusive lease");
    }
    {
        CacheLease writer(cache,true);
        rejects([&]{CacheLease reader(cache,false);},"exclusive lease admitted reader");
    }
    {
        auto first=std::make_unique<PublicationLock>(cache);
        Path name=cache;name+=L".publication";
        OwnedHandle other{CreateFileW(name.c_str(),GENERIC_READ|GENERIC_WRITE,FILE_SHARE_READ|FILE_SHARE_WRITE,
                                      nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr)};
        require(other.value!=INVALID_HANDLE_VALUE,"open second publication handle");
        OVERLAPPED region{};
        require(!LockFileEx(other.value,LOCKFILE_EXCLUSIVE_LOCK|LOCKFILE_FAIL_IMMEDIATELY,0,1,0,&region)
                && GetLastError()==ERROR_LOCK_VIOLATION,"second publication lock not excluded");
        first.reset();
        require(LockFileEx(other.value,LOCKFILE_EXCLUSIVE_LOCK|LOCKFILE_FAIL_IMMEDIATELY,0,1,0,&region),
                "publication lock was not released");
    }
    {
        std::array<wchar_t,32768> self{};
        require(GetModuleFileNameW(nullptr,self.data(),DWORD(self.size()))>0,"get test executable");
        rejects([&]{run(self.data(),{L"--wait-test"},fixture,70);},"unbounded compiler child");
        wchar_t opt[]=L"--help";wchar_t* args[]{self.data(),opt};
        require(reviewLauncherEntry(2,args)==0,"launcher --help");
    }
    {
        const auto input=fixture/"dependency";
        const auto overlay=fixture/"overlay";
        const Path ordinary=L"runtimes/sample.txt", settings=L"runtimes/mpc-hc-x64/mpc-hc64.ini";
        fs::create_directories(input/"releases/base/runtimes");
        fs::create_directories(input/"releases/selected"/settings.parent_path());
        fs::create_directories(overlay/settings.parent_path());
        fs::create_directories(input/settings.parent_path());
        std::ofstream(input/"releases/base"/ordinary)<<"base data";
        std::ofstream(input/"releases/selected"/settings)<<"selected settings";
        std::ofstream(overlay/settings)<<"overlay settings";
        fs::copy_file(input/"releases/selected"/settings,input/settings);
        std::vector<Dependency> deps{{ordinary,"base",digest(input/"releases/base"/ordinary),false},
                                     {settings,"selected",digest(overlay/settings),true}};
        materialize(fixture/"from-overlay",fixture,input,overlay,{},deps);
        require(digest(fixture/"from-overlay"/settings)==deps[1].hash,"overlay materialization");
        deps[1].hash=digest(input/"releases/selected"/settings);
        materialize(fixture/"from-release",fixture,input,{}, {},deps);
        require(digest(fixture/"from-release"/settings)==deps[1].hash,"alternate release materialization");
        rejects([&]{materialize(fixture/"invalid-overlay",fixture,input,overlay,{},deps);},"mismatched selected overlay accepted");
        auto modelBundle=fixture/"custom-source";fs::create_directory(modelBundle);
        std::ofstream(modelBundle/"Dependencies.lock")<<"base\n"<<deps[0].hash<<'\t'<<utf8(ordinary)<<'\n'
           <<deps[1].hash<<'\t'<<utf8(settings)<<"\tselected\n";
        const auto target=fixture/"simulation"/std::string(64,'b');
        fs::create_directories((target/settings).parent_path());
        std::ofstream(target/settings)<<"user settings retained on completion";
        const auto customized=digest(target/settings);
        auto fakeCompile=[](const Path&,const Path& stage,bool){
            fs::create_directories(stage/output);
            for(const auto& file:{shellName,workerName}) std::ofstream(stage/output/file)<<"test fixture output";
        };
        {
            PlaybackFiles lease;
            build(target,modelBundle,input,{}, {},{},false,lease,false,fakeCompile);
            require(digest(target/settings)==customized && fs::is_regular_file(media::extendedFilePath(target/output/shellName)),"incomplete entry recovery lost data");
        }
        auto otherCompile=[](const Path&,const Path& stage,bool){
            fs::create_directories(stage/output);
            for(const auto& file:{shellName,workerName})std::ofstream(stage/output/file)<<"updated custom output";
        };
        const auto initialHashes=readOutputs(localOutputRecord(target));
        {PlaybackFiles lease;build(target,modelBundle,input,{}, {},{},false,lease,true,otherCompile);}
        const auto hashes=readOutputs(localOutputRecord(target));
        require(hashes!=initialHashes && hashes==readOutputs(target/"Built.sha256"),"custom rebuild did not refresh its own receipt");
        std::ofstream(modelBundle/"ReleasedBuilds.sha256")<<utf8(target.filename())<<' '<<hashes[0]<<' '<<hashes[1]<<'\n';
        fs::remove(localOutputRecord(target));
        {PlaybackFiles lease;build(target,modelBundle,input,{}, {},{},false,lease,false,fakeCompile);}
        {PlaybackFiles lease;rejects([&]{build(target,modelBundle,input,{}, {},{},false,lease,true,fakeCompile);},"release output pin changed on explicit rebuild");}
        require(!fs::exists(localOutputRecord(target)),"official release pin required an entry-local receipt");
        {
            const auto prebuiltDir = modelBundle / "prebuilt";
            fs::create_directory(prebuiltDir);
            for (const auto& file : {shellName, workerName})
                fs::copy_file(target / output / file, prebuiltDir / file);
            std::ofstream(prebuiltDir / "CacheId.sha256") << utf8(target.filename()) << '\n';
            std::ofstream(modelBundle / "Dependencies.lock", std::ios::app)
                << deps[0].hash << "\ttools/source-only.h\n";
            const auto cold = releasedTarget(modelBundle, fixture / "playback-only");
            auto unexpectedCompile = [](const Path&, const Path&, bool) {
                throw std::runtime_error("packaged playback tried to compile");
            };
            { PlaybackFiles lease; build(cold, modelBundle, input, {}, {}, {}, false,
                                         lease, false, unexpectedCompile, true); }
            require(readOutputs(cold / "Built.sha256") == hashes &&
                    !fs::exists(cold / "tools") && !fs::exists(cold / "native"),
                    "prebuilt cache loaded compile-only dependencies or selected the wrong payload");
            { PlaybackFiles lease; build(cold, modelBundle, fixture / "absent", {}, {}, {}, false,
                                         lease, false, unexpectedCompile, true); }
            std::ofstream(prebuiltDir / shellName, std::ios::app) << "changed";
            const auto damaged = releasedTarget(modelBundle, fixture / "damaged-playback");
            PlaybackFiles lease;
            rejects([&]{build(damaged, modelBundle, input, {}, {}, {}, false, lease, false,
                              unexpectedCompile, true);}, "modified bundled shell was accepted");
            require(!fs::exists(damaged), "invalid prebuilt payload was published");
        }
        Path old=target;old+=L".previous-10-10";Path recent=target;recent+=L".previous-20-20";
        fs::create_directories(old);fs::create_directories(recent);
        fs::copy_file(target/"Built.sha256",old/"Built.sha256");fs::copy_file(target/"Built.sha256",recent/"Built.sha256");
        fs::last_write_time(old,fs::last_write_time(recent)-std::chrono::hours(1));
        prunePrevious(target);
        require(!fs::exists(old) && fs::is_regular_file(recent/"Built.sha256") && fs::is_regular_file(media::extendedFilePath(target/output/shellName)),"backup pruning");
    }
    std::ofstream(fixture/"Dependencies.lock")<<"base\n"<<hash<<'\t'<<utf8(module)<<'\n';
    const Path pluginIndex=L"runtimes/vlc-x64/plugins/plugins.dat";
    fs::create_directories((cache/pluginIndex).parent_path());
    std::ofstream(cache/pluginIndex)<<"test module index";
    std::ofstream(fixture/"Dependencies.lock",std::ios::app)<<digest(cache/pluginIndex)<<'\t'<<utf8(pluginIndex)<<'\n';
    const std::array<Path,3> loadableInputs{"runtimes/demo/playlist.lua","runtimes/demo/playback.jar","runtimes/demo/filter.manifest"};
    const Path settings="runtimes/mpc-hc-x64/mpc-hc64.ini";
    for(const auto& path:loadableInputs){
        fs::create_directories((cache/path).parent_path());std::ofstream(cache/path)<<"fixture data";
        std::ofstream(fixture/"Dependencies.lock",std::ios::app)<<digest(cache/path)<<'\t'<<utf8(path)<<'\n';
    }
    fs::create_directories((cache/settings).parent_path());std::ofstream(cache/settings)<<"new";
    std::ofstream(fixture/"Dependencies.lock",std::ios::app)<<digest(cache/settings)<<'\t'<<utf8(settings)<<'\n';
    const Path generatedPlaylist="runtimes/mpc-hc-x64/default.mpcpl";
    std::ofstream(cache/generatedPlaylist)<<"fixture-generated playlist";
    std::ofstream(cache/output/"startup.log")<<"fixture startup record";
    std::ofstream(cache/output/"ui-res.o")<<"compiler output";
    std::ofstream(cache/output/"worker-res.o")<<"compiler output";
    {
        PlaybackFiles files;
        require(build(cache,fixture,{}, {}, {}, {},false,files)==cache/output/shellName,"valid cache rejected");
        std::ofstream conflicting(cache/module,std::ios::trunc);
        require(!conflicting,"verified dependency lost its read lease");
        std::ofstream changedIndex(cache/pluginIndex,std::ios::trunc);
        require(!changedIndex,"verified VLC module index lost its read lease");
        for(const auto& path:loadableInputs) require(!std::ofstream(cache/path,std::ios::app),"runtime data lease missing");
        require(bool(std::ofstream(cache/settings,std::ios::app)),"user settings are locked");
        require(bool(std::ofstream(cache/generatedPlaylist,std::ios::app)) &&
                bool(std::ofstream(cache/output/"startup.log",std::ios::app)),
                "generated history or startup logging is locked");
    }
    for(const Path& name:{Path(L"runtimes/demo/unexpected.dll"),Path(L"runtimes/demo/unlisted.dat"),
                         Path(L"runtimes/demo/unlisted.ini"),Path(L"runtimes/demo/default.mpcpl"),
                         output/L"unlisted.txt",Path(L"artifacts/unlisted")}) {
        const auto file=cache/name;
        std::ofstream(file)<<"fixture";
        PlaybackFiles checked;
        rejects([&]{verifyPlaybackFiles(cache,readDependencies(fixture),expectedOutputsForTest,checked);},
                "unlisted cached data file accepted");
        fs::remove(file);
    }
    {
        const auto pin=fixture/"ReleasedBuilds.sha256";
        std::ofstream(pin)<<utf8(cache.filename())<<' '<<expectedOutputsForTest[0]<<' '<<expectedOutputsForTest[1]<<"\ninvalid trailing row\n";
        rejects([&]{expectedOutputs(fixture,cache);},"malformed trailing release pin accepted");
        fs::remove(pin);
    }
    {
        const auto candidate=fixture/"candidate";
        const auto occupied=backupName(cache,100);
        fs::create_directories(occupied);
        std::ofstream(occupied/"retained-backup")<<"old";
        const auto backup=backupName(cache,101);
        const auto missing=fixture/"missing";
        const auto validShell=digest(cache/output/shellName);
        const auto validModule=digest(cache/module);
        PlaybackFiles lease;
        rejects([&]{build(cache,fixture,missing,{},missing,{},false,lease,true);},
                "failed rebuild unexpectedly completed");
        require(digest(cache/output/shellName)==validShell && digest(cache/module)==validModule,
                "failed rebuild displaced the prior cache");
        rejects([&]{replaceCache(missing,cache,[]{},100);},
                "absent prepared candidate unexpectedly published");
        require(!fs::exists(backup) && digest(cache/output/shellName)==validShell,
                "failed directory publication displaced the prior cache");
        fs::create_directory(candidate);
        std::ofstream(candidate/"candidate-marker")<<"replacement";
        fs::create_directories(candidate/output);
        for (auto const& name:{shellName,workerName}) fs::copy_file(cache/output/name,candidate/output/name);
        fs::copy_file(cache/"Built.sha256",candidate/"Built.sha256");
        rejects([&]{replaceCache(candidate,cache,[&]{verifyPlaybackFiles(cache,readDependencies(fixture),expectedOutputsForTest,lease);},100);},
                "invalid published candidate accepted");
        require(!fs::exists(backup) && fs::exists(candidate/"candidate-marker") && digest(cache/module)==validModule,
                "post-publication failure did not restore the old cache and release all candidate file handles");
        const auto preserved=replaceCache(candidate,cache,[&]{require(fs::exists(cache/"candidate-marker"),"candidate is not active");},100);
        require(preserved==backup && fs::is_regular_file(occupied/"retained-backup"),"backup name collision overwrote a prior build");
        require(digest(backup/output/shellName)==validShell && !fs::exists(candidate),
                "successful replacement did not preserve the old cache");
        fs::rename(cache,candidate);
        fs::rename(backup,cache);
    }
    std::ofstream(cache/pluginIndex)<<"changed index";
    { PlaybackFiles lease; rejects([&]{build(cache,fixture,{}, {}, {}, {},false,lease);},"changed VLC index accepted"); }
    std::ofstream(cache/pluginIndex)<<"test module index";
    std::ofstream(cache/module)<<"changed fixture";
    PlaybackFiles files;
    rejects([&]{build(cache,fixture,{}, {}, {}, {},false,files);},"changed cached DLL accepted");
    std::ofstream(cache/module)<<"approved test input";
    std::ofstream(cache/"Built.sha256")<<std::string(64,'0')<<'\n'<<std::string(64,'0')<<'\n';
    rejects([&]{build(cache,fixture,{}, {}, {}, {},false,files);},"entry receipt displaced the independent build pin");
    for(auto row:{std::string(64,'g')+"\truntimes/test.dll",hash+"\truntimes/test.dll\tbase\textra"}){
        std::ofstream(fixture/"Dependencies.lock")<<"base\n"<<row<<'\n';
        rejects([&]{readDependencies(fixture);},"malformed lock row accepted");
    }
    std::ofstream(fixture/"Dependencies.lock")<<"base\n"<<hash<<"\truntimes/Mixed/One.dll\n"
        <<hash<<"\truntimes\\mixed\\ONE.DLL\n";
    rejects([&]{readDependencies(fixture);},"case or separator alias accepted as two files");
    std::cout<<"PASS path, Windows argv, private cache, module verification, read leases, rebuild rollback and manifest validation\n";
    return 0;
} catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
