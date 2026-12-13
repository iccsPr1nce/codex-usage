#pragma once
#include "CliProxy.h"
#include <sddl.h>
#include <objbase.h>
#include <fstream>
#include <sstream>
#pragma comment(lib, "advapi32.lib")
#pragma comment(lib, "ole32.lib")

namespace agy {

struct Profile { std::wstring id; std::wstring name; };

namespace profile_detail {
namespace fs=std::filesystem;

inline std::wstring EnvironmentValue(const wchar_t* key){
    wchar_t value[32768];
    const DWORD count=GetEnvironmentVariableW(key,value,static_cast<DWORD>(std::size(value)));
    return count && count<std::size(value)?std::wstring(value,count):std::wstring{};
}

inline bool ValidId(const std::wstring& id){
    if(id.empty() || id.size()>255 || id.find_first_not_of(
        L"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-")!=id.npos)return false;
    // Reserved DOS device names can resolve outside the filesystem namespace.
    if(EqualProxyName(id,L"CON") || EqualProxyName(id,L"PRN") ||
        EqualProxyName(id,L"AUX") || EqualProxyName(id,L"NUL"))return false;
    const auto prefix=std::wstring_view(id).substr(0,3);
    return !(id.size()==4 && id[3]>=L'0' && id[3]<=L'9' &&
        (EqualProxyName(prefix,L"COM") || EqualProxyName(prefix,L"LPT")));
}

inline std::wstring TrimName(const std::wstring& name){
    auto whitespace=[](wchar_t c){
        WORD type=0;
        return GetStringTypeW(CT_CTYPE1,&c,1,&type) && (type&C1_SPACE);
    };
    auto first=std::find_if_not(name.begin(),name.end(),whitespace);
    auto last=std::find_if_not(name.rbegin(),name.rend(),whitespace).base();
    return first<last?std::wstring(first,last):std::wstring{};
}

inline bool ValidName(const std::wstring& name){
    return !name.empty() && name.size()<=64 && name.find(L'\0')==name.npos;
}

inline bool PlainDirectory(const fs::path& path){
    auto flags=GetFileAttributesW(path.c_str());
    return flags!=INVALID_FILE_ATTRIBUTES && (flags&FILE_ATTRIBUTE_DIRECTORY) && !(flags&FILE_ATTRIBUTE_REPARSE_POINT);
}

inline std::wstring UniqueId(){
    GUID guid{};
    wchar_t text[39]{};
    if(FAILED(CoCreateGuid(&guid)) || !StringFromGUID2(guid,text,39))return {};
    return L"p-"+std::wstring(text+1,36);
}

struct LocalMemory {
    HLOCAL value=nullptr;
    ~LocalMemory(){LocalFree(value);}
};

inline bool CreatePrivateDirectory(const fs::path& path){
    HANDLE token=nullptr;
    if(!OpenProcessToken(GetCurrentProcess(),TOKEN_QUERY,&token))return false;
    DWORD bytes=0;
    GetTokenInformation(token,TokenUser,nullptr,0,&bytes);
    std::vector<BYTE> buffer(bytes);
    const BOOL read=GetTokenInformation(token,TokenUser,buffer.data(),bytes,&bytes);
    CloseHandle(token);
    if(!read)return false;

    LocalMemory sid,descriptor;
    LPWSTR sidText=nullptr;
    if(!ConvertSidToStringSidW(reinterpret_cast<TOKEN_USER*>(buffer.data())->User.Sid,&sidText))return false;
    sid.value=sidText;
    // Protected DACL. Both ACEs propagate to new files and subdirectories.
    const std::wstring dacl=L"D:P(A;OICI;FA;;;SY)(A;OICI;FA;;;"+std::wstring(sidText)+L")";
    if(!ConvertStringSecurityDescriptorToSecurityDescriptorW(dacl.c_str(),SDDL_REVISION_1,&descriptor.value,nullptr))return false;
    SECURITY_ATTRIBUTES attributes{sizeof(attributes),descriptor.value,FALSE};
    return CreateDirectoryW(path.c_str(),&attributes)!=FALSE;
}

// Serialize read-modify-write operations across TrafficMonitor instances.
// Closing the file releases its byte-range lock, including after process exit.
class CatalogLock {
    HANDLE file=INVALID_HANDLE_VALUE;
public:
    explicit CatalogLock(const fs::path& root){
        file=CreateFileW((root/L".profiles.lock").c_str(),GENERIC_READ|GENERIC_WRITE,
            FILE_SHARE_READ|FILE_SHARE_WRITE,nullptr,OPEN_ALWAYS,FILE_ATTRIBUTE_NORMAL,nullptr);
        OVERLAPPED range{};
        if(file!=INVALID_HANDLE_VALUE && !LockFileEx(file,LOCKFILE_EXCLUSIVE_LOCK,0,1,0,&range)){
            CloseHandle(file);
            file=INVALID_HANDLE_VALUE;
        }
    }
    CatalogLock(const CatalogLock&)=delete;
    CatalogLock& operator=(const CatalogLock&)=delete;
    ~CatalogLock(){if(file!=INVALID_HANDLE_VALUE)CloseHandle(file);}
    explicit operator bool() const{return file!=INVALID_HANDLE_VALUE;}
};

inline std::wstring FromUtf8(const std::string& value){
    if(value.empty() || value.size()>1024)return {};
    const auto length=static_cast<int>(value.size());
    int count=MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,value.data(),length,nullptr,0);
    std::wstring wide(count,L'\0');
    if(count)MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,value.data(),length,wide.data(),count);
    return wide;
}

inline std::string ToUtf8(const std::wstring& value){
    const auto length=static_cast<int>(value.size());
    int count=WideCharToMultiByte(CP_UTF8,WC_ERR_INVALID_CHARS,value.data(),length,nullptr,0,nullptr,nullptr);
    std::string utf8(count,'\0');
    if(count)WideCharToMultiByte(CP_UTF8,WC_ERR_INVALID_CHARS,value.data(),length,utf8.data(),count,nullptr,nullptr);
    return utf8;
}

inline bool ReadCatalog(const fs::path& root,std::vector<Profile>& profiles){
    const auto path=root/L"profiles.json";
    if(GetFileAttributesW(path.c_str())==INVALID_FILE_ATTRIBUTES)return GetLastError()==ERROR_FILE_NOT_FOUND;
    std::ifstream file(path,std::ios::binary);
    if(!file)return false;
    auto json=Json::parse(file,nullptr,false);
    if(file.bad() || !json.is_array())return false;
    for(const auto& entry:json){
        auto id=entry.find("id"),name=entry.find("name");
        if(id==entry.end() || !id->is_string() || name==entry.end() || !name->is_string())continue;
        Profile profile{FromUtf8(id->get_ref<const std::string&>()),TrimName(FromUtf8(name->get_ref<const std::string&>()))};
        if(!ValidId(profile.id) || !ValidName(profile.name))continue;
        auto duplicate=std::find_if(profiles.begin(),profiles.end(),[&](const Profile& other){
            return EqualProxyName(other.id,profile.id) || EqualProxyName(other.name,profile.name);
        });
        if(duplicate==profiles.end())profiles.push_back(std::move(profile));
    }
    return true;
}

inline bool WriteCatalog(const fs::path& root,const std::vector<Profile>& profiles){
    Json entries=Json::array();
    for(const auto& profile:profiles){
        auto name=ToUtf8(profile.name);
        if(name.empty())return false;
        entries.push_back({{"id",ToUtf8(profile.id)},{"name",std::move(name)}});
    }
    const auto id=UniqueId();
    if(id.empty())return false;
    const auto temp=root/(id+L".tmp");
    std::ofstream file(temp,std::ios::binary);
    if(!file)return false;
    file<<entries.dump(2)<<'\n';
    file.close();
    if(file && MoveFileExW(temp.c_str(),(root/L"profiles.json").c_str(),
                            MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH))return true;
    DeleteFileW(temp.c_str());
    return false;
}

inline std::vector<wchar_t> LoginEnvironment(const Proxy* proxy=nullptr){
    // Windows known-folder lookup can expand USERPROFILE even with APPDATA set.
    // Keep the real home for the URL handler. Clear SSH hints for desktop OAuth.
    return CurrentCliEnvironment(proxy,{{L"AGY_CLI_FORCE_FILE_TOKEN_STORAGE",L"true"},
        {L"SSH_TTY",L""},{L"SSH_CLIENT",L""},{L"SSH_CONNECTION",L""}});
}

inline std::wstring LoginCommand(const fs::path& exe,const fs::path& dir){
    return L"\""+exe.wstring()+L"\" \"--gemini_dir="+(dir/L".gemini").wstring()+L"\"";
}
} // namespace profile_detail

inline std::filesystem::path ProfilesRoot(){
    using namespace profile_detail;
    fs::path root=EnvironmentValue(L"CODEXQUOTA_AGY_PROFILES_ROOT");
    if(root.empty()){
        root=EnvironmentValue(L"LOCALAPPDATA");
        if(root.empty())return {};
        root/=L"TrafficMonitor/AgyProfiles";
    }
    return root.is_absolute()?root.lexically_normal():fs::path{};
}

inline std::filesystem::path ProfileDir(const std::wstring& id){
    auto root=ProfilesRoot();
    if(root.empty() || !profile_detail::ValidId(id))return {};
    return root/id;
}

inline std::wstring LoadActiveProfileId(const std::filesystem::path& configPath){
    wchar_t id[257]{};
    std::error_code ec;
    auto path=std::filesystem::absolute(configPath,ec);
    if(ec)return {};
    GetPrivateProfileStringW(L"CodexQuota",L"AgyProfile",L"",id,static_cast<DWORD>(std::size(id)),path.c_str());
    return profile_detail::ValidId(id)?id:L"";
}

inline bool SaveActiveProfileId(const std::filesystem::path& configPath,const std::wstring& id){
    if(!id.empty() && !profile_detail::ValidId(id))return false;
    std::error_code ec;
    auto path=std::filesystem::absolute(configPath,ec);
    return !ec && WritePrivateProfileStringW(L"CodexQuota",L"AgyProfile",id.c_str(),path.c_str());
}

inline std::vector<Profile> ListProfiles(){
    using namespace profile_detail;
    auto root=ProfilesRoot();
    std::vector<Profile> profiles;
    if(PlainDirectory(root)){
        CatalogLock lock(root);
        if(lock)ReadCatalog(root,profiles);
    }
    return profiles;
}

inline std::optional<Profile> FindProfile(const std::wstring& id){
    if(profile_detail::ValidId(id)){
        for(auto& profile:ListProfiles())if(EqualProxyName(profile.id,id))return profile;
    }
    return {};
}

inline std::optional<Profile> CreateProfile(const std::wstring& name,std::wstring& errorOut){
    using namespace profile_detail;
    errorOut.clear();
    const auto trimmed=TrimName(name);
    if(!ValidName(trimmed) || ToUtf8(trimmed).empty()){errorOut=L"请输入有效的账号名称（1 至 64 个字符）。";return {};}
    const auto root=ProfilesRoot();
    std::error_code ec;
    if(!root.empty())fs::create_directories(root,ec);
    if(ec || !PlainDirectory(root)){errorOut=L"无法创建账号配置目录。";return {};}
    CatalogLock lock(root);
    std::vector<Profile> profiles;
    if(!lock || !ReadCatalog(root,profiles)){errorOut=L"无法读取账号列表。";return {};}
    for(const auto& p:profiles){
        if(EqualProxyName(p.name,trimmed)){errorOut=L"账号名称已存在。";return {};}
    }
    Profile profile{UniqueId(),trimmed};
    const auto dir=root/profile.id;
    if(profile.id.empty() || !CreatePrivateDirectory(dir)){errorOut=L"无法创建受保护的账号目录。";return {};}
    profiles.push_back(profile);
    if(!WriteCatalog(root,profiles)){
        RemoveDirectoryW(dir.c_str());
        errorOut=L"无法保存账号列表。";
        return {};
    }
    return profile;
}

inline bool DeleteProfile(const std::wstring& id,std::wstring& errorOut){
    using namespace profile_detail;
    errorOut.clear();
    const auto dir=ProfileDir(id);
    if(dir.empty() || !PlainDirectory(dir.parent_path())){errorOut=L"账号标识或目录无效。";return false;}
    const auto root=dir.parent_path();
    CatalogLock lock(root);
    std::vector<Profile> profiles;
    if(!lock || !ReadCatalog(root,profiles)){errorOut=L"无法读取账号列表。";return false;}
    auto entry=std::find_if(profiles.begin(),profiles.end(),[&](const Profile& p){return EqualProxyName(p.id,id);});
    const auto pending=root/L".deleting";
    const auto staged=pending/(entry==profiles.end()?id:entry->id);
    if(entry==profiles.end() && !(PlainDirectory(pending) && PlainDirectory(staged))){
        errorOut=L"找不到指定的账号。";return false;
    }
    if(!CreateDirectoryW(pending.c_str(),nullptr) && GetLastError()!=ERROR_ALREADY_EXISTS){
        errorOut=L"无法准备删除账号目录。";return false;
    }
    if(!PlainDirectory(pending)){errorOut=L"待删除目录无效。";return false;}
    if(entry!=profiles.end()){
        const auto live=root/entry->id;
        // Rename first so a sharing violation or failed catalog replacement preserves the files.
        bool moved=false;
        if(PlainDirectory(live)){
            moved=MoveFileExW(live.c_str(),staged.c_str(),MOVEFILE_WRITE_THROUGH)!=FALSE;
            if(!moved){errorOut=L"无法移动账号目录，请关闭该账号的登录窗口后重试。";return false;}
        }else if(GetFileAttributesW(live.c_str())!=INVALID_FILE_ATTRIBUTES || GetLastError()!=ERROR_FILE_NOT_FOUND){
            errorOut=L"无法访问账号目录。";return false;
        }
        profiles.erase(entry);
        if(!WriteCatalog(root,profiles)){
            if(moved && !MoveFileExW(staged.c_str(),live.c_str(),MOVEFILE_WRITE_THROUGH))
                errorOut=L"请重试删除账号以完成目录清理。";
            else errorOut=L"无法更新账号列表。";
            return false;
        }
    }
    // A retry can finish cleaning up an already unpublished profile.
    std::error_code ec;
    fs::remove_all(staged,ec);
    if(ec){errorOut=L"账号已从列表移除，请关闭登录窗口后重试以清理账号目录。";return false;}
    RemoveDirectoryW(pending.c_str());
    return true;
}

inline std::filesystem::path FindAgyExe(){
    using namespace profile_detail;
    std::error_code ec;
    auto executable=[&](const fs::path& p){return p.is_absolute() && fs::is_regular_file(p,ec);};
    auto local=fs::path(EnvironmentValue(L"LOCALAPPDATA"))/L"agy/bin/agy.exe";
    if(executable(local))return local;
    std::wistringstream paths(EnvironmentValue(L"PATH"));
    std::wstring part;
    while(std::getline(paths,part,L';')){
        if(part.size()>1 && part.front()==L'"' && part.back()==L'"')part=part.substr(1,part.size()-2);
        auto candidate=fs::path(part)/L"agy.exe";
        if(executable(candidate))return candidate;
    }
    return {};
}

inline std::vector<wchar_t> ProfileCliEnvironment(const std::wstring& profileId,const Proxy* proxy){
    if(profileId.empty())return BackgroundCliEnvironment(proxy);
    auto dir=ProfileDir(profileId);
    if(!profile_detail::PlainDirectory(dir.parent_path()) || !profile_detail::PlainDirectory(dir))return {};
    // Without --gemini_dir the Windows CLI derives .gemini from os.UserHomeDir.
    return BackgroundCliEnvironment(proxy,{{L"USERPROFILE",dir.wstring()},{L"AGY_CLI_FORCE_FILE_TOKEN_STORAGE",L"true"}});
}

inline bool LaunchProfileLogin(const std::wstring& profileId,std::wstring& errorOut){
    using namespace profile_detail;
    errorOut.clear();
    auto dir=ProfileDir(profileId);
    if(!PlainDirectory(dir.parent_path()) || !PlainDirectory(dir) || !FindProfile(profileId)){
        errorOut=L"找不到指定的账号目录。";return false;
    }
    auto exe=FindAgyExe();
    if(exe.empty()){errorOut=L"找不到 agy.exe，请先安装 Antigravity CLI。";return false;}
    Event neverCancel;
    std::optional<Proxy> proxy;
    if(neverCancel.value)ResolveCliProxy(neverCancel.value,proxy);
    auto environment=LoginEnvironment(proxy?&*proxy:nullptr);
    if(environment.empty()){errorOut=L"无法准备账号登录环境。";return false;}
    STARTUPINFOW startup{};
    startup.cb=sizeof(startup);
    PROCESS_INFORMATION process{};
    auto command=LoginCommand(exe,dir);
    if(!CreateProcessW(exe.c_str(),command.data(),nullptr,nullptr,FALSE,CREATE_NEW_CONSOLE|CREATE_UNICODE_ENVIRONMENT,
                       environment.data(),dir.c_str(),&startup,&process)){
        errorOut=L"无法启动 agy 登录窗口（错误 "+std::to_wstring(GetLastError())+L"）。";
        return false;
    }
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    return true;
}

} // namespace agy
