#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include "AgyProfiles.h"
#include <aclapi.h>
#include <iostream>
#include <shellapi.h>
#include <thread>
#pragma comment(lib,"shell32.lib")

namespace fs=std::filesystem;

static void Check(bool passed,const char* message){
    if(!passed)throw std::runtime_error(message);
}

static std::wstring Value(const std::vector<wchar_t>& block,const std::wstring& key){
    for(auto p=block.data();*p;p+=wcslen(p)+1){
        std::wstring_view entry(p);
        auto split=entry.find(L'=',1);
        if(agy::EqualProxyName(entry.substr(0,split),key))return std::wstring(entry.substr(split+1));
    }
    return {};
}

static void CheckBlock(const std::vector<wchar_t>& block){
    Check(block.size()>=2 && !block.back() && !block[block.size()-2],"environment terminator");
    std::wstring last;
    for(auto p=block.data();*p;p+=wcslen(p)+1){
        std::wstring name(p);
        name.resize(name.find(L'=',1));
        Check(last.empty() || CompareStringOrdinal(last.c_str(),-1,name.c_str(),-1,TRUE)==CSTR_LESS_THAN,
              "environment ordering or duplicate key");
        last=name;
    }
}

static void CheckAcl(const fs::path& path,bool directory){
    PACL acl=nullptr;
    PSECURITY_DESCRIPTOR descriptor=nullptr;
    Check(GetNamedSecurityInfoW(path.c_str(),SE_FILE_OBJECT,DACL_SECURITY_INFORMATION,nullptr,nullptr,&acl,nullptr,
                                &descriptor)==ERROR_SUCCESS,"read DACL");
    agy::profile_detail::LocalMemory memory{descriptor};
    SECURITY_DESCRIPTOR_CONTROL control{};
    DWORD revision=0;
    Check(GetSecurityDescriptorControl(descriptor,&control,&revision) && acl && acl->AceCount==2,"two ACEs");
    if(directory)Check((control&SE_DACL_PROTECTED)!=0,"protected directory DACL");
    HANDLE token=nullptr;
    Check(OpenProcessToken(GetCurrentProcess(),TOKEN_QUERY,&token)!=FALSE,"current user");
    DWORD size=0;
    GetTokenInformation(token,TokenUser,nullptr,0,&size);
    std::vector<BYTE> data(size);
    BOOL ok=GetTokenInformation(token,TokenUser,data.data(),size,&size);
    CloseHandle(token);
    Check(ok!=FALSE,"read current SID");
    PSID user=reinterpret_cast<TOKEN_USER*>(data.data())->User.Sid;
    bool userFound=false,systemFound=false;
    for(DWORD i=0;i<acl->AceCount;++i){
        void* raw=nullptr;
        Check(GetAce(acl,i,&raw)!=FALSE,"read ACE");
        auto ace=static_cast<ACCESS_ALLOWED_ACE*>(raw);
        Check(ace->Header.AceType==ACCESS_ALLOWED_ACE_TYPE && ace->Mask==FILE_ALL_ACCESS,"full control ACE");
        if(directory)Check((ace->Header.AceFlags&(OBJECT_INHERIT_ACE|CONTAINER_INHERIT_ACE))==
                           (OBJECT_INHERIT_ACE|CONTAINER_INHERIT_ACE),"inheritance flags");
        else Check((ace->Header.AceFlags&INHERITED_ACE)!=0,"inherited file ACE");
        bool isUser=EqualSid(&ace->SidStart,user)!=FALSE;
        bool isSystem=IsWellKnownSid(&ace->SidStart,WinLocalSystemSid)!=FALSE;
        Check(isUser || isSystem,"unexpected trustee");
        userFound|=isUser;
        systemFound|=isSystem;
    }
    Check(userFound && systemFound,"expected trustees");
}

static void Run(const fs::path& root){
    using namespace agy;
    std::wstring error;
    Check(ProfilesRoot()==root,"profile root override");
    Check(ListProfiles().empty(),"new catalog");
    for(auto id:{L"",L".",L"..",L"..\\escape",L"/escape",L"C:\\escape",L"CON",L"Nul",L"COM1",L"a:b",L"name.json"})
        Check(ProfileDir(id).empty(),"unsafe directory name");
    Check(ProfileDir(L"a-B_90")==root/L"a-B_90","valid directory name");
    Check(!CreateProfile(L" \t ",error) && !error.empty(),"empty name");
    Check(!CreateProfile(std::wstring(65,L'a'),error),"overlong name");
    auto first=CreateProfile(L"  账号 Alpha\t",error);
    Check(first && first->name==L"账号 Alpha" && error.empty(),"trim and create");
    Check(!CreateProfile(L"账号 ALPHA",error) && !error.empty(),"duplicate name");
    auto second=CreateProfile(std::wstring(64,L'B'),error);
    Check(second && second->id!=first->id,"second profile");
    auto list=ListProfiles();
    Check(list.size()==2 && list[0].id==first->id && list[1].id==second->id,"saved order");
    auto found=FindProfile(first->id);
    Check(found && found->name==first->name && !FindProfile(L"missing"),"find profile");
    auto dir=ProfileDir(first->id);
    CheckAcl(dir,true);
    auto child=dir/L"subdir";
    fs::create_directory(child);
    auto dummy=child/L"test.txt";
    std::ofstream(dummy)<<"test";
    CheckAcl(dummy,false);

    auto config=root/L"settings.ini";
    Check(LoadActiveProfileId(config).empty(),"missing setting");
    Check(SaveActiveProfileId(config,first->id) && LoadActiveProfileId(config)==first->id,"active setting");
    Check(!SaveActiveProfileId(config,L"../bad") && LoadActiveProfileId(config)==first->id,"invalid setting");
    Check(WritePrivateProfileStringW(L"CodexQuota",L"AgyProfile",L"..\\bad",config.c_str()) &&
          LoadActiveProfileId(config).empty(),"invalid saved id");
    Check(SaveActiveProfileId(config,L"") && LoadActiveProfileId(config).empty(),"default setting");

    Proxy proxy{"test",L"localhost:8080",L"localhost"};
    auto host=BackgroundCliEnvironment(&proxy), isolated=ProfileCliEnvironment(first->id,&proxy);
    CheckBlock(host);
    CheckBlock(isolated);
    Check(host==ProfileCliEnvironment(L"",&proxy),"default background environment");
    for(auto key:{L"APPDATA",L"LOCALAPPDATA",L"HOME"}){
        Check(Value(host,key)==profile_detail::EnvironmentValue(key) && Value(isolated,key)==Value(host,key),
              "preserve browser paths");
    }
    Check(Value(host,L"USERPROFILE")==profile_detail::EnvironmentValue(L"USERPROFILE"),"default home");
    Check(Value(isolated,L"USERPROFILE")==dir.wstring() &&
          Value(isolated,L"AGY_CLI_FORCE_FILE_TOKEN_STORAGE")==L"true","isolated file store");
    Check(Value(host,L"SSH_TTY")==L"noninteractive" && Value(isolated,L"SSH_TTY")==L"noninteractive",
          "suppress background URL launcher");
    auto login=profile_detail::LoginEnvironment(&proxy);
    CheckBlock(login);
    for(auto key:{L"USERPROFILE",L"APPDATA",L"LOCALAPPDATA",L"HOME"})
        Check(Value(login,key)==profile_detail::EnvironmentValue(key),"preserve interactive browser home");
    Check(Value(login,L"AGY_CLI_FORCE_FILE_TOKEN_STORAGE")==L"true" && Value(login,L"SSH_TTY").empty() &&
          Value(login,L"SSH_CLIENT").empty() && Value(login,L"SSH_CONNECTION").empty() &&
          Value(login,L"HTTPS_PROXY")==L"http://localhost:8080" && Value(login,L"NO_PROXY")==L"localhost","local browser login");
    auto exe=root/L"path with spaces"/L"agy.exe";
    auto pathWithSpaces=dir/L"test folder";
    auto command=profile_detail::LoginCommand(exe,pathWithSpaces);
    int argc=0;
    auto argv=CommandLineToArgvW(command.c_str(),&argc);
    bool parsed=argv && argc==2 && argv[0]==exe.wstring() && argv[1]==L"--gemini_dir="+(pathWithSpaces/L".gemini").wstring();
    LocalFree(argv);
    Check(parsed,"interactive store and quoting");
    Check(Value(isolated,L"HTTPS_PROXY")==L"http://localhost:8080" && Value(isolated,L"NO_PROXY")==L"localhost" &&
          Value(isolated,L"AGY_CLI_DISABLE_AUTO_UPDATE")==L"true","inherited CLI controls");
    Check(ProfileCliEnvironment(L"..",nullptr).empty() && ProfileCliEnvironment(L"missing",nullptr).empty(),"invalid polling");
    Check(!LaunchProfileLogin(L"../bad",error) && !error.empty() && !LaunchProfileLogin(L"missing",error),
          "invalid login must fail before launch");
    Check(!DeleteProfile(L"..",error) && fs::is_directory(dir),"invalid deletion");

    auto catalog=root/L"profiles.json";
    auto before=ListProfiles();
    HANDLE busy=CreateFileW(catalog.c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,0,nullptr);
    Check(busy!=INVALID_HANDLE_VALUE,"lock catalog");
    auto failed=CreateProfile(L"cannot publish",error);
    bool rejectedDelete=!DeleteProfile(first->id,error);
    CloseHandle(busy);
    Check(!failed && ListProfiles().size()==before.size(),"atomic replacement failure");
    Check(rejectedDelete && fs::exists(dummy) && FindProfile(first->id).has_value(),"rollback failed removal");
    Check(DeleteProfile(first->id,error) && error.empty() && !fs::exists(dir) && !FindProfile(first->id),
          "recursive deletion");
    Check(!ProfileCliEnvironment(second->id,nullptr).empty(),"other account preserved");

    std::optional<Profile> concurrent[2];
    std::thread writers[2];
    for(int i=0;i<2;++i)writers[i]=std::thread([&,i]{
        std::wstring message;
        concurrent[i]=CreateProfile(i?L"SHARED":L"shared",message);
    });
    for(auto& writer:writers)writer.join();
    Check(concurrent[0].has_value()!=concurrent[1].has_value() && ListProfiles().size()==2,"concurrent duplicate");
    Check(DeleteProfile((concurrent[0]?concurrent[0]:concurrent[1])->id,error) && DeleteProfile(second->id,error),
          "remove remaining accounts");

    std::ofstream(catalog)<<R"([{"id":"good","name":"ok"},{"id":"../bad","name":"bad"},42,{"id":"other","name":null}])";
    auto filtered=ListProfiles();
    Check(filtered.size()==1 && filtered[0].id==L"good","filter malformed entries");
    std::ofstream(catalog)<<"{broken";
    Check(ListProfiles().empty() && !CreateProfile(L"keep damaged index",error) && fs::file_size(catalog)==7,
          "preserve unreadable catalog");
}

int wmain(){
    try{
        const auto suffix=agy::profile_detail::UniqueId();
        Check(!suffix.empty(),"unique temporary directory");
        const auto root=fs::temp_directory_path()/(L"agy-profile-tests-"+suffix);
        Check(fs::create_directory(root),"create temporary directory");
        struct Cleanup {
            fs::path root;
            ~Cleanup(){std::error_code ec;fs::remove_all(root,ec);}
        } cleanup{root};
        Check(SetEnvironmentVariableW(L"CODEXQUOTA_AGY_PROFILES_ROOT",root.c_str())!=FALSE,"set temporary root");
        Run(root);
        std::cout<<"All profile tests passed.\n";
        return 0;
    }catch(const std::exception& ex){
        std::cerr<<"Profile test failed: "<<ex.what()<<'\n';
        return 1;
    }
}
