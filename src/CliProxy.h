#pragma once
#include <windows.h>
#include <winhttp.h>
#include <atomic>
#pragma comment(lib, "winhttp.lib")
#include <filesystem>
#include <memory>
#include <type_traits>
#include <utility>
#include <vector>
#include "Quota.h"

namespace agy {

struct InternetHandle {
    HINTERNET value=nullptr;
    InternetHandle()=default;
    InternetHandle(const InternetHandle&)=delete;
    InternetHandle& operator=(const InternetHandle&)=delete;
    ~InternetHandle(){ if(value)WinHttpCloseHandle(value); }
};
struct Event {
    HANDLE value=CreateEventW(nullptr,FALSE,FALSE,nullptr);
    Event()=default;
    Event(const Event&)=delete;
    Event& operator=(const Event&)=delete;
    ~Event(){ if(value)CloseHandle(value); }
};
inline bool Cancelled(HANDLE cancel){ return WaitForSingleObject(cancel,0)==WAIT_OBJECT_0; }

struct HttpCompletion {
    Event ready;
    std::atomic<DWORD> result{0};

    DWORD Wait(HANDLE cancel,ULONGLONG deadline) {
        const auto now=GetTickCount64();
        const HANDLE events[]={cancel,ready.value};
        auto wait=WaitForMultipleObjects(2,events,FALSE,now<deadline?static_cast<DWORD>(deadline-now):0);
        if(wait==WAIT_OBJECT_0)return ERROR_WINHTTP_OPERATION_CANCELLED;
        if(wait==WAIT_OBJECT_0+1)return result.load();
        return wait==WAIT_TIMEOUT?ERROR_WINHTTP_TIMEOUT:GetLastError();
    }
};

inline void CALLBACK HttpCallback(HINTERNET,DWORD_PTR context,DWORD status,void* info,DWORD length){
    if(!context)return;
    auto& completion=*reinterpret_cast<HttpCompletion*>(context);
    const DWORD result=status==WINHTTP_CALLBACK_STATUS_REQUEST_ERROR
        ? static_cast<WINHTTP_ASYNC_RESULT*>(info)->dwError : 0;
    completion.result.store(result);
    SetEvent(completion.ready.value);
}

// Close child handles first, then drain callbacks before releasing their buffers or DLL code.
struct HttpSession {
    Event drained;
    HINTERNET value=nullptr;
    bool notify=false;

    bool Open(const wchar_t* agent){
        if(!drained.value)return false;
        value=WinHttpOpen(agent,WINHTTP_ACCESS_TYPE_NO_PROXY,WINHTTP_NO_PROXY_NAME,
            WINHTTP_NO_PROXY_BYPASS,WINHTTP_FLAG_ASYNC);
        if(!value)return false;
        notify=WinHttpSetOption(value,WINHTTP_OPTION_UNLOAD_NOTIFY_EVENT,&drained.value,sizeof(drained.value))!=FALSE;
        return notify && WinHttpSetStatusCallback(value,HttpCallback,WINHTTP_CALLBACK_FLAG_ALL_COMPLETIONS,0)!=WINHTTP_INVALID_STATUS_CALLBACK;
    }

    ~HttpSession(){
        if(value)WinHttpCloseHandle(value);
        if(notify)WaitForSingleObject(drained.value,INFINITE);
    }
};

struct SystemProxy {
    WINHTTP_CURRENT_USER_IE_PROXY_CONFIG config{};
    SystemProxy(){ WinHttpGetIEProxyConfigForCurrentUser(&config); }
    ~SystemProxy(){
        GlobalFree(config.lpszAutoConfigUrl);
        GlobalFree(config.lpszProxy);
        GlobalFree(config.lpszProxyBypass);
    }
};

struct Proxy {
    const char* source="direct";
    std::wstring address;
    std::wstring bypass;

};

inline std::wstring_view NextProxyEntry(std::wstring_view& list){
    constexpr auto delimiters=L"; \t\r\n";
    const auto start=list.find_first_not_of(delimiters);
    if(start==std::wstring_view::npos){list={};return {};}
    list.remove_prefix(start);
    const auto end=list.find_first_of(delimiters);
    auto entry=list.substr(0,end);
    list.remove_prefix(entry.size());
    return entry;
}

inline bool EqualProxyName(std::wstring_view a,std::wstring_view b){
    return a.size()==b.size() && (a.empty() ||
        CompareStringOrdinal(a.data(),static_cast<int>(a.size()),b.data(),static_cast<int>(b.size()),TRUE)==CSTR_EQUAL);
}

inline bool MatchesBypass(std::wstring_view host,std::wstring_view pattern){
    if(EqualProxyName(pattern,L"<local>"))return host.find(L'.')==std::wstring_view::npos;
    size_t h=0,p=0,star=std::wstring_view::npos,retry=0;
    while(h<host.size()){
        if(p<pattern.size() && pattern[p]==L'*'){star=p++;retry=h;}
        else if(p<pattern.size() && EqualProxyName(host.substr(h,1),pattern.substr(p,1))){++h;++p;}
        else if(star!=std::wstring_view::npos){p=star+1;h=++retry;}
        else return false;
    }
    return pattern.find_first_not_of(L'*',p)==std::wstring_view::npos;
}

inline Proxy ManualProxy(std::wstring_view host,std::wstring_view servers,std::wstring_view bypass){
    const auto originalBypass=bypass;
    while(!bypass.empty()){
        if(MatchesBypass(host,NextProxyEntry(bypass)))return {"system-manual",{},{}};
    }
    std::wstring_view server;
    while(!servers.empty()){
        auto entry=NextProxyEntry(servers);
        const auto equals=entry.find(L'=');
        if(equals==std::wstring_view::npos){
            if(server.empty())server=entry;
        }else if(EqualProxyName(entry.substr(0,equals),L"https")){
            server=entry.substr(equals+1);
            break;
        }
    }
    return {"system-manual",std::wstring(server),std::wstring(originalBypass)};
}

inline std::optional<Proxy> ResolvePac(HINTERNET session,const wchar_t* url,
    WINHTTP_AUTOPROXY_OPTIONS& options,HttpCompletion& completion,HANDLE cancel) {
    InternetHandle resolver;
    if(WinHttpCreateProxyResolver(session,&resolver.value)!=ERROR_SUCCESS)return {};
    DWORD error=WinHttpGetProxyForUrlEx(resolver.value,url,&options,reinterpret_cast<DWORD_PTR>(&completion));
    if(error!=ERROR_IO_PENDING || completion.Wait(cancel,GetTickCount64()+10000)!=ERROR_SUCCESS)return {};
    struct Result {
        WINHTTP_PROXY_RESULT value{};
        ~Result(){ if(value.pEntries)WinHttpFreeProxyResult(&value); }
    } result;
    if(WinHttpGetProxyResult(resolver.value,&result.value)!=ERROR_SUCCESS || !result.value.cEntries)return {};
    for(DWORD i=0;i<result.value.cEntries;++i){
        const auto& entry=result.value.pEntries[i];
        if(!entry.fProxy)return Proxy{"system-pac",{},{}};
        if(!entry.pwszProxy || !*entry.pwszProxy ||
           (entry.ProxyScheme!=INTERNET_SCHEME_HTTP && entry.ProxyScheme!=INTERNET_SCHEME_HTTPS))continue;
        std::wstring address=entry.pwszProxy;
        if(entry.ProxyPort){
            if(address.find(L':')!=std::wstring::npos && address.front()!=L'[')address=L"["+address+L"]";
            address+=L":"+std::to_wstring(entry.ProxyPort);
        }
        if(entry.ProxyScheme==INTERNET_SCHEME_HTTPS)address=L"https://"+address;
        return Proxy{"system-pac",std::move(address),{}};
    }
    return {};
}

inline Proxy ResolveProxy(HINTERNET session,const wchar_t* url,const wchar_t* host,WINHTTP_AUTOPROXY_OPTIONS& options,
    const WINHTTP_CURRENT_USER_IE_PROXY_CONFIG& config,HttpCompletion& completion,HANDLE cancel) {
    if(config.fAutoDetect){
        options.dwFlags|=WINHTTP_AUTOPROXY_AUTO_DETECT;
        options.dwAutoDetectFlags=WINHTTP_AUTO_DETECT_TYPE_DHCP|WINHTTP_AUTO_DETECT_TYPE_DNS_A;
    }
    if(config.lpszAutoConfigUrl && *config.lpszAutoConfigUrl){
        options.dwFlags|=WINHTTP_AUTOPROXY_CONFIG_URL;
        options.lpszAutoConfigUrl=config.lpszAutoConfigUrl;
    }
    if(options.dwFlags){
        auto pac=ResolvePac(session,url,options,completion,cancel);
        if(pac)return std::move(*pac);
    }
    if(config.lpszProxy && *config.lpszProxy)
        return ManualProxy(host,config.lpszProxy,config.lpszProxyBypass?config.lpszProxyBypass:L"");
    return {};
}

// CreateProcess needs a sorted, double-NUL-terminated Unicode environment.
// Copy from a snapshot so simultaneous Codex queries keep the host environment.
using CliOverrides=std::vector<std::pair<std::wstring,std::wstring>>;
inline std::vector<wchar_t> CliEnvironment(const wchar_t* inherited,const Proxy* proxy,
    const CliOverrides& overrides={}){
    std::vector<std::wstring> entries{L"AGY_CLI_DISABLE_AUTO_UPDATE=true"};
    for(auto p=inherited;*p;p+=wcslen(p)+1){
        std::wstring_view entry(p);
        auto name=entry.substr(0,entry.find(L'=',1));
        if(EqualProxyName(name,L"AGY_CLI_DISABLE_AUTO_UPDATE"))continue;
        if(proxy && (EqualProxyName(name,L"HTTPS_PROXY") || EqualProxyName(name,L"HTTP_PROXY") ||
                     EqualProxyName(name,L"ALL_PROXY") || EqualProxyName(name,L"NO_PROXY")))continue;
        entries.emplace_back(entry);
    }
    if(proxy && !proxy->address.empty()){
        auto address=proxy->address;
        if(address.find(L"://")==address.npos)address.insert(0,L"http://");
        entries.push_back(L"HTTPS_PROXY="+address);
    }
    if(proxy && !proxy->bypass.empty())entries.push_back(L"NO_PROXY="+proxy->bypass);
    for(const auto& overrideEntry:overrides){
        const auto& key=overrideEntry.first;
        const auto& value=overrideEntry.second;
        if(key.empty() || key.find(L'=')!=key.npos || key.find(L'\0')!=key.npos || value.find(L'\0')!=value.npos)return {};
        entries.erase(std::remove_if(entries.begin(),entries.end(),[&](const std::wstring& entry){
            return EqualProxyName(std::wstring_view(entry).substr(0,entry.find(L'=',1)),key);
        }),entries.end());
        entries.push_back(key+L"="+value);
    }
    std::sort(entries.begin(),entries.end(),[](const auto& a,const auto& b){
        const auto nameLength=[](const std::wstring& entry){return static_cast<int>(entry.find(L'=',1));};
        return CompareStringOrdinal(a.data(),nameLength(a),b.data(),nameLength(b),TRUE)==CSTR_LESS_THAN;
    });
    std::vector<wchar_t> block;
    for(const auto& entry:entries)block.insert(block.end(),entry.c_str(),entry.c_str()+entry.size()+1);
    block.push_back(0);
    return block;
}

inline std::vector<wchar_t> CurrentCliEnvironment(const Proxy* proxy,const CliOverrides& overrides){
    const std::unique_ptr<wchar_t,decltype(&FreeEnvironmentStringsW)> inherited(GetEnvironmentStringsW(),FreeEnvironmentStringsW);
    if(!inherited)return {};
    return CliEnvironment(inherited.get(),proxy,overrides);
}

inline std::vector<wchar_t> BackgroundCliEnvironment(const Proxy* proxy,CliOverrides overrides={}){
    // Even print mode can start OAuth. agy uses manual URL entry for SSH sessions,
    // bypassing its Windows browser launcher. The caller bounds the wait for sign-in.
    overrides.emplace_back(L"SSH_TTY",L"noninteractive");
    return CurrentCliEnvironment(proxy,overrides);
}

inline bool ResolveCliProxy(HANDLE cancel,std::optional<Proxy>& selected){
    SystemProxy proxy;
    const auto& config=proxy.config;
    if(!config.fAutoDetect && !config.lpszAutoConfigUrl && !config.lpszProxy)return true;
    constexpr const wchar_t* hosts[]={L"oauth2.googleapis.com",L"daily-cloudcode-pa.googleapis.com"};
    constexpr const wchar_t* urls[]={L"https://oauth2.googleapis.com/",
        L"https://daily-cloudcode-pa.googleapis.com/"};
    HttpCompletion completions[2];
    HttpSession session;
    if(!session.Open(L"CodexQuota"))return false;
    std::wstring address,bypass;
    bool systemRoute=false;
    for(size_t i=0;i<std::size(hosts);++i){
        if(!completions[i].ready.value || Cancelled(cancel))return false;
        WINHTTP_AUTOPROXY_OPTIONS options{};
        auto route=ResolveProxy(session.value,urls[i],hosts[i],options,config,completions[i],cancel);
        if(std::string_view(route.source)!="system-manual" && std::string_view(route.source)!="system-pac")continue;
        systemRoute=true;
        if(route.address.empty()){
            if(!bypass.empty())bypass+=L",";
            bypass+=hosts[i];
        }else if(address.empty())address=std::move(route.address);
    }
    if(systemRoute)selected=Proxy{"system",std::move(address),std::move(bypass)};
    return true;
}

} // namespace agy
