#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <filesystem>
#include <mutex>
#include <ctime>
#include <sstream>
#include <vector>
#include "PluginInterface.h"
#include "Quota.h"
#include "Rendering.h"
#include "Diagnostics.h"
#include <memory>
#include <shellapi.h>
#include <tuple>
#include <cwchar>
namespace fs=std::filesystem;
static HMODULE moduleHandle;
struct Handle {
    HANDLE h=nullptr;
    Handle()=default; Handle(const Handle&)=delete;
    ~Handle(){ close(); }
    void close(){ if(h && h!=INVALID_HANDLE_VALUE) CloseHandle(h); h=nullptr; }
};
static std::wstring Env(const wchar_t* key){ wchar_t b[32768]{}; DWORD n=GetEnvironmentVariableW(key,b,32768);return n && n<32768?std::wstring(b,n):L""; }
static fs::path ModuleDir(){ wchar_t b[32768]{};GetModuleFileNameW(moduleHandle,b,32768);return fs::path(b).parent_path(); }
static bool Cancelled(HANDLE cancel){return WaitForSingleObject(cancel,0)==WAIT_OBJECT_0;}
#include "AgyUsage.h"
#include "CliProxy.h"
#include "AgyProfiles.h"
#include "OpenCodexQuota.h"
#include "PollInterval.h"
static fs::path UserConfig(){ return fs::path(Env(L"APPDATA"))/L"TrafficMonitor/CodexQuota.ini"; }
static fs::path ActiveConfig(){ std::error_code ec;auto p=UserConfig();return fs::is_regular_file(p,ec)?p:ModuleDir()/L"CodexQuota.ini"; }
static unsigned Refresh(){ return std::clamp(GetPrivateProfileIntW(L"CodexQuota",L"RefreshSeconds",60,ActiveConfig().c_str()),MinPollSeconds,MaxPollSeconds); }
static unsigned AgyRefresh(){
    const auto seconds=static_cast<int>(GetPrivateProfileIntW(L"CodexQuota",L"AgyRefreshSeconds",300,ActiveConfig().c_str()));
    return std::clamp(seconds,int(MinPollSeconds),int(MaxPollSeconds));
}
static std::wstring ConfigPath(){ wchar_t p[32768]{};GetPrivateProfileStringW(L"CodexQuota",L"CodexPath",L"",p,32768,ActiveConfig().c_str());return p; }
static bool ShowUsed(){return GetPrivateProfileIntW(L"CodexQuota",L"ShowUsed",0,ActiveConfig().c_str())!=0;}
static bool AgyEnabled(){return GetPrivateProfileIntW(L"CodexQuota",L"AgyEnabled",0,ActiveConfig().c_str())!=0;}
static bool AgyJitter(){return GetPrivateProfileIntW(L"CodexQuota",L"AgyJitter",0,ActiveConfig().c_str())!=0;}
static std::wstring ActiveAgyProfileId(){
    const auto id=agy::LoadActiveProfileId(ActiveConfig());
    return !id.empty() && agy::FindProfile(id)?id:std::wstring{};
}
static std::wstring ProfileDisplayName(const std::wstring& id){
    if(id.empty())return {};
    if(auto found=agy::FindProfile(id))return found->name;
    return {};
}
struct Options {
    unsigned seconds=Refresh(),agySeconds=AgyRefresh();
    std::wstring path=ConfigPath(),agyProfile=ActiveAgyProfileId();
    std::vector<agy::Profile> profiles=agy::ListProfiles();
    bool useOpenCodex=ocx::UseOpenCodex(ActiveConfig());
    std::wstring ocxUrl=ocx::LoadOpenCodexUrl(ActiveConfig());
    std::wstring ocxAccount=ocx::LoadSelectedAccountId(ActiveConfig());
    std::vector<ocx::AccountQuota> ocxAccounts;
    bool saved=false,showUsed=ShowUsed(),agyEnabled=AgyEnabled(),agyJitter=AgyJitter(),profileDeleted=false;
};
static void UpdateCodexSourceControls(HWND dialog,bool useOcx){
    EnableWindow(GetDlgItem(dialog,102),!useOcx);
    EnableWindow(GetDlgItem(dialog,115),useOcx);
    EnableWindow(GetDlgItem(dialog,116),useOcx);
}
static void PopulateOcxAccountCombo(HWND dialog,const Options& o){
    HWND combo=GetDlgItem(dialog,116);
    SendMessageW(combo,CB_RESETCONTENT,0,0);
    SendMessageW(combo,CB_ADDSTRING,0,reinterpret_cast<LPARAM>(L"自动选择（优先付费/5h周额度）"));
    SendMessageW(combo,CB_ADDSTRING,0,reinterpret_cast<LPARAM>(L"账号池平均（所有可用账号）"));
    int selected=ocx::IsPoolMode(o.ocxAccount)?1:0;
    for(size_t i=0;i<o.ocxAccounts.size();++i){
        SendMessageW(combo,CB_ADDSTRING,0,reinterpret_cast<LPARAM>(o.ocxAccounts[i].label.c_str()));
        if(!o.ocxAccount.empty() && !ocx::IsPoolMode(o.ocxAccount) && o.ocxAccounts[i].id==o.ocxAccount)
            selected=static_cast<int>(i+2);
    }
    if(selected==0 && !o.ocxAccount.empty() && !ocx::IsPoolMode(o.ocxAccount)){
        SendMessageW(combo,CB_ADDSTRING,0,reinterpret_cast<LPARAM>(o.ocxAccount.c_str()));
        selected=static_cast<int>(o.ocxAccounts.size()+2);
    }
    SendMessageW(combo,CB_SETCURSEL,selected,0);
}
static std::wstring SelectedOcxAccountId(HWND dialog,const Options& o){
    const LRESULT sel=SendDlgItemMessageW(dialog,116,CB_GETCURSEL,0,0);
    if(sel<=0)return {};
    if(sel==1)return ocx::PoolAccountId;
    const size_t idx=static_cast<size_t>(sel-2);
    if(idx<o.ocxAccounts.size())return o.ocxAccounts[idx].id;
    return o.ocxAccount;
}
static void PopulateProfileCombo(HWND dialog,Options& o,const std::wstring& selectId){
    o.profiles=agy::ListProfiles();
    HWND combo=GetDlgItem(dialog,109);
    SendMessageW(combo,CB_RESETCONTENT,0,0);
    SendMessageW(combo,CB_ADDSTRING,0,reinterpret_cast<LPARAM>(L"默认 agy CLI 账号"));
    int selected=0;
    for(size_t i=0;i<o.profiles.size();++i){
        SendMessageW(combo,CB_ADDSTRING,0,reinterpret_cast<LPARAM>(o.profiles[i].name.c_str()));
        if(agy::EqualProxyName(o.profiles[i].id,selectId))selected=static_cast<int>(i+1);
    }
    SendMessageW(combo,CB_SETCURSEL,selected,0);
    EnableWindow(GetDlgItem(dialog,110),selected>0);
    EnableWindow(GetDlgItem(dialog,111),selected>0);
}
static std::wstring SelectedProfileId(HWND dialog,const Options& o){
    const LRESULT sel=SendDlgItemMessageW(dialog,109,CB_GETCURSEL,0,0);
    if(sel<=0 || static_cast<size_t>(sel-1)>=o.profiles.size())return {};
    return o.profiles[static_cast<size_t>(sel-1)].id;
}
static bool ReadInterval(HWND dialog,int editId,int unitId,const wchar_t* error,unsigned& seconds){
    BOOL valid=FALSE;
    const UINT amount=GetDlgItemInt(dialog,editId,&valid,FALSE);
    const bool minutes=SendDlgItemMessageW(dialog,unitId,CB_GETCURSEL,0,0)==1;
    const auto value=static_cast<unsigned long long>(amount)*(minutes?60:1);
    if(!valid || value<MinPollSeconds || value>MaxPollSeconds){
        MessageBoxW(dialog,error,L"查询间隔",MB_OK|MB_ICONWARNING);
        SetFocus(GetDlgItem(dialog,editId));
        return false;
    }
    seconds=static_cast<unsigned>(value);
    return true;
}
static INT_PTR CALLBACK OptionsProc(HWND dialog,UINT message,WPARAM wp,LPARAM lp){
    auto o=reinterpret_cast<Options*>(GetWindowLongPtrW(dialog,DWLP_USER));
    if(message==WM_INITDIALOG){
        o=reinterpret_cast<Options*>(lp);SetWindowLongPtrW(dialog,DWLP_USER,lp);
        int dpi=static_cast<int>(GetDpiForWindow(dialog));
        SetWindowPos(dialog,nullptr,0,0,MulDiv(490,dpi,96),MulDiv(655,dpi,96),SWP_NOMOVE|SWP_NOZORDER);
        auto add=[&](const wchar_t* cls,const wchar_t* text,DWORD style,int x,int y,int w,int h,int id){
            auto c=CreateWindowExW(0,cls,text,WS_CHILD|WS_VISIBLE|style,MulDiv(x,dpi,96),MulDiv(y,dpi,96),MulDiv(w,dpi,96),MulDiv(h,dpi,96),dialog,reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)),moduleHandle,nullptr);
            SendMessageW(c,WM_SETFONT,reinterpret_cast<WPARAM>(GetStockObject(DEFAULT_GUI_FONT)),TRUE);return c;
        };
        auto addInterval=[&](const wchar_t* label,unsigned seconds,int y,int editId,int unitId){
            add(L"STATIC",label,0,16,y,440,23,0);
            const bool mins=seconds%60==0;
            const auto value=std::to_wstring(mins?seconds/60:seconds);
            add(L"EDIT",value.c_str(),WS_BORDER|WS_TABSTOP|ES_NUMBER,16,y+27,145,27,editId);
            auto unit=add(L"COMBOBOX",L"",WS_TABSTOP|CBS_DROPDOWNLIST,176,y+27,170,100,unitId);
            SendMessageW(unit,CB_ADDSTRING,0,reinterpret_cast<LPARAM>(L"秒"));
            SendMessageW(unit,CB_ADDSTRING,0,reinterpret_cast<LPARAM>(L"分钟"));
            SendMessageW(unit,CB_SETCURSEL,mins?1:0,0);
        };
        addInterval(L"Codex 查询间隔（5 秒至 30 分钟）",o->seconds,14,100,101);
        add(L"STATIC",L"Codex 来源",0,16,82,110,24,0);
        auto src=add(L"COMBOBOX",L"",WS_TABSTOP|CBS_DROPDOWNLIST,136,79,260,100,114);
        SendMessageW(src,CB_ADDSTRING,0,reinterpret_cast<LPARAM>(L"原生 codex CLI"));
        SendMessageW(src,CB_ADDSTRING,0,reinterpret_cast<LPARAM>(L"OpenCodex (本地 API)"));
        SendMessageW(src,CB_SETCURSEL,o->useOpenCodex?1:0,0);
        add(L"STATIC",L"Codex 程序路径（原生 CLI 模式，留空自动检测）",0,16,114,440,22,0);
        add(L"EDIT",o->path.c_str(),WS_BORDER|WS_TABSTOP|ES_AUTOHSCROLL,16,138,440,27,102);
        add(L"STATIC",L"OpenCodex 地址（自动读取 ~/.opencodex/admin-api-token）",0,16,172,440,22,0);
        add(L"EDIT",o->ocxUrl.c_str(),WS_BORDER|WS_TABSTOP|ES_AUTOHSCROLL,16,196,440,27,115);
        add(L"STATIC",L"OpenCodex 账号",0,16,232,115,24,0);
        add(L"COMBOBOX",L"",WS_TABSTOP|CBS_DROPDOWNLIST|WS_VSCROLL,136,229,320,180,116);
        PopulateOcxAccountCombo(dialog,*o);
        UpdateCodexSourceControls(dialog,o->useOpenCodex);
        add(L"STATIC",L"显示内容",0,16,270,110,24,0);
        auto mode=add(L"COMBOBOX",L"",WS_TABSTOP|CBS_DROPDOWNLIST,136,267,260,100,104);
        SendMessageW(mode,CB_ADDSTRING,0,reinterpret_cast<LPARAM>(L"剩余量"));
        SendMessageW(mode,CB_ADDSTRING,0,reinterpret_cast<LPARAM>(L"使用量"));
        SendMessageW(mode,CB_SETCURSEL,o->showUsed?1:0,0);
        add(L"BUTTON",L"启用 agy CLI 额度查询",WS_TABSTOP|BS_AUTOCHECKBOX,16,306,440,25,105);
        CheckDlgButton(dialog,105,o->agyEnabled?BST_CHECKED:BST_UNCHECKED);
        addInterval(L"agy 查询间隔（5 秒至 30 分钟）",o->agySeconds,336,106,107);
        add(L"BUTTON",L"agy 查询间隔随机波动（±10%）",WS_TABSTOP|BS_AUTOCHECKBOX,16,396,440,24,108);
        CheckDlgButton(dialog,108,o->agyJitter?BST_CHECKED:BST_UNCHECKED);
        add(L"STATIC",L"agy 账号（独立账号由官方 agy CLI 隔离保存，不影响默认登录）",0,16,426,445,22,0);
        add(L"COMBOBOX",L"",WS_TABSTOP|CBS_DROPDOWNLIST|WS_VSCROLL,16,450,250,180,109);
        add(L"BUTTON",L"重新登录",WS_TABSTOP,274,450,96,27,110);
        add(L"BUTTON",L"删除",WS_TABSTOP,378,450,78,27,111);
        auto nameEdit=add(L"EDIT",L"",WS_BORDER|WS_TABSTOP|ES_AUTOHSCROLL,16,486,322,27,112);
        SendMessageW(nameEdit,0x1501/*EM_SETCUEBANNER*/,TRUE,reinterpret_cast<LPARAM>(L"输入新账号名称（如：工作号）"));
        add(L"BUTTON",L"添加并登录",WS_TABSTOP,346,486,110,27,113);
        PopulateProfileCombo(dialog,*o,o->agyProfile);
        add(L"STATIC",L"保存后查询与账号切换立即生效；重启 TrafficMonitor 后更新显示列表。",0,16,522,445,22,0);
        add(L"STATIC",L"独立账号将在默认浏览器中打开官方登录，完成后点「立即刷新额度」。",0,16,544,445,22,0);
        add(L"BUTTON",L"保存",WS_TABSTOP|BS_DEFPUSHBUTTON,256,574,90,30,IDOK);
        add(L"BUTTON",L"取消",WS_TABSTOP,360,574,90,30,IDCANCEL);
        SetFocus(GetDlgItem(dialog,100));return FALSE;
    }
    if(message==WM_COMMAND && o){
        const WORD id=LOWORD(wp),notify=HIWORD(wp);
        if(id==114 && notify==CBN_SELCHANGE){
            UpdateCodexSourceControls(dialog,SendDlgItemMessageW(dialog,114,CB_GETCURSEL,0,0)==1);
            return TRUE;
        }
        if(id==109 && notify==CBN_SELCHANGE){
            const bool custom=!SelectedProfileId(dialog,*o).empty();
            EnableWindow(GetDlgItem(dialog,110),custom);
            EnableWindow(GetDlgItem(dialog,111),custom);
            return TRUE;
        }
        if(id==110){
            const auto profileId=SelectedProfileId(dialog,*o);
            if(profileId.empty())return TRUE;
            std::wstring error;
            if(!agy::LaunchProfileLogin(profileId,error))
                MessageBoxW(dialog,error.c_str(),L"agy 账号登录",MB_OK|MB_ICONERROR);
            return TRUE;
        }
        if(id==111){
            const LRESULT sel=SendDlgItemMessageW(dialog,109,CB_GETCURSEL,0,0);
            if(sel<=0 || static_cast<size_t>(sel-1)>=o->profiles.size())return TRUE;
            const auto target=o->profiles[static_cast<size_t>(sel-1)];
            const std::wstring prompt=L"确定删除独立账号「"+target.name+L"」及其隔离目录吗？\n\n这不会影响默认 agy CLI 账号。";
            if(MessageBoxW(dialog,prompt.c_str(),L"删除 agy 账号",MB_YESNO|MB_ICONQUESTION|MB_DEFBUTTON2)!=IDYES)return TRUE;
            std::wstring error;
            if(!agy::DeleteProfile(target.id,error)){
                MessageBoxW(dialog,error.c_str(),L"删除 agy 账号",MB_OK|MB_ICONERROR);
                return TRUE;
            }
            if(agy::EqualProxyName(o->agyProfile,target.id)){
                o->agyProfile.clear();
                o->profileDeleted=true;
                auto config=UserConfig();std::error_code ec;fs::create_directories(config.parent_path(),ec);
                if(!ec)agy::SaveActiveProfileId(config,L"");
            }
            PopulateProfileCombo(dialog,*o,L"");
            return TRUE;
        }
        if(id==113){
            wchar_t name[256]{};GetDlgItemTextW(dialog,112,name,256);
            std::wstring error;
            auto created=agy::CreateProfile(name,error);
            if(!created){
                MessageBoxW(dialog,error.c_str(),L"添加 agy 账号",MB_OK|MB_ICONWARNING);
                SetFocus(GetDlgItem(dialog,112));
                return TRUE;
            }
            SetDlgItemTextW(dialog,112,L"");
            PopulateProfileCombo(dialog,*o,created->id);
            CheckDlgButton(dialog,105,BST_CHECKED);
            if(!agy::LaunchProfileLogin(created->id,error))
                MessageBoxW(dialog,error.c_str(),L"agy 账号登录",MB_OK|MB_ICONERROR);
            return TRUE;
        }
        if(id==IDOK){
            unsigned seconds,agySeconds;
            if(!ReadInterval(dialog,100,101,L"Codex 请输入 5–1800 秒，或 1–30 分钟。",seconds) ||
               !ReadInterval(dialog,106,107,L"agy 请输入 5–1800 秒，或 1–30 分钟。",agySeconds))return TRUE;
            const bool useOcx=SendDlgItemMessageW(dialog,114,CB_GETCURSEL,0,0)==1;
            wchar_t path[32768]{};GetDlgItemTextW(dialog,102,path,32768);
            if(!useOcx && *path){std::error_code ec;fs::path p(path);if(!p.is_absolute() || p.extension()!=L".exe" || !fs::is_regular_file(p,ec)){MessageBoxW(dialog,L"请输入实际 codex.exe 的绝对路径，或留空。",L"程序路径",MB_OK|MB_ICONWARNING);return TRUE;}}
            wchar_t ocxUrlBuf[1024]{};GetDlgItemTextW(dialog,115,ocxUrlBuf,1024);
            std::wstring ocxUrl=ocx::detail::Trim(ocxUrlBuf);
            if(ocxUrl.empty())ocxUrl=L"http://127.0.0.1:10100";
            if(useOcx && !ocx::ParseBaseUrl(ocxUrl)){
                MessageBoxW(dialog,L"请输入有效的 OpenCodex 地址，例如 http://127.0.0.1:10100。",L"OpenCodex 地址",MB_OK|MB_ICONWARNING);
                SetFocus(GetDlgItem(dialog,115));
                return TRUE;
            }
            const auto ocxAccount=SelectedOcxAccountId(dialog,*o);
            bool showUsed=SendDlgItemMessageW(dialog,104,CB_GETCURSEL,0,0)==1;
            bool agyEnabled=IsDlgButtonChecked(dialog,105)==BST_CHECKED;
            const bool jitter=IsDlgButtonChecked(dialog,108)==BST_CHECKED;
            const auto selectedProfile=SelectedProfileId(dialog,*o);
            const auto agyValue=std::to_wstring(agySeconds);
            auto config=UserConfig();std::error_code ec;fs::create_directories(config.parent_path(),ec);
            auto value=std::to_wstring(seconds);
            if(ec || !WritePrivateProfileStringW(L"CodexQuota",L"CodexPath",path,config.c_str()) ||
               !WritePrivateProfileStringW(L"CodexQuota",L"RefreshSeconds",value.c_str(),config.c_str()) ||
               !WritePrivateProfileStringW(L"CodexQuota",L"AgyRefreshSeconds",agyValue.c_str(),config.c_str()) ||
               !WritePrivateProfileStringW(L"CodexQuota",L"AgyJitter",jitter?L"1":L"0",config.c_str()) ||
               !WritePrivateProfileStringW(L"CodexQuota",L"ShowUsed",showUsed?L"1":L"0",config.c_str()) ||
               !WritePrivateProfileStringW(L"CodexQuota",L"AgyEnabled",agyEnabled?L"1":L"0",config.c_str()) ||
               !ocx::SaveUseOpenCodex(config,useOcx) ||
               !ocx::SaveOpenCodexUrl(config,ocxUrl) ||
               !ocx::SaveSelectedAccountId(config,ocxAccount) ||
               !agy::SaveActiveProfileId(config,selectedProfile)){
                MessageBoxW(dialog,L"配置保存失败，请检查配置目录权限。",L"Codex Quota",MB_OK|MB_ICONERROR);return TRUE;
            }
            o->seconds=seconds;o->agySeconds=agySeconds;o->agyJitter=jitter;o->showUsed=showUsed;o->agyEnabled=agyEnabled;
            o->agyProfile=selectedProfile;o->useOpenCodex=useOcx;o->ocxUrl=ocxUrl;o->ocxAccount=ocxAccount;
            o->saved=true;EndDialog(dialog,IDOK);return TRUE;
        }
        if(id==IDCANCEL){EndDialog(dialog,IDCANCEL);return TRUE;}
    }
    if(message==WM_CLOSE){EndDialog(dialog,IDCANCEL);return TRUE;}
    return FALSE;
}
class Plugin;
class Item:public IPluginItem {
    Plugin& owner;int index;
    int Kind()const{return index%ItemsPerView;}
public:
    Item(Plugin& p,int n):owner(p),index(n){}
    const wchar_t* GetItemName()const override{return ItemName(index);}
    const wchar_t* GetItemId()const override{return ItemId(index);}
    const wchar_t* GetItemLableText()const override{
        static const wchar_t* labels[]={L"5h: ",L"week: ",L"",L"",L"",L""};
        return labels[Kind()];
    }
    const wchar_t* GetItemValueText()const override;
    const wchar_t* GetItemValueSampleText()const override{
        static const wchar_t* samples[]={L"100%",L"100%",L"4h 59m",L"99d 23h",L"week: 100%",L"week: 100%"};
        return samples[Kind()];
    }
    bool IsCustomDraw()const override{return true;}
    int IsDoubleLineExclusive()const override{return Kind()>=4?1:0;}
    int GetItemWidth()const override{return Kind()==2?74:Kind()==3?78:106;}
    int GetItemWidthEx(void* dc)const override;
    void DrawItem(void* dc,int x,int y,int w,int h,bool dark)override;
};
// Both CLIs run in a kill-on-close job with an explicit handle allowlist.
static const wchar_t* StartCli(const fs::path& exe,const wchar_t* args,wchar_t* environment,
    Handle* input,Handle& output,Handle& process,Handle& job){
    SECURITY_ATTRIBUTES sa{sizeof(sa),nullptr,TRUE};Handle childInput,childOutput,childError;
    if(input){
        if(!CreatePipe(&childInput.h,&input->h,&sa,0))return L"stdin pipe";
    }else{
        childInput.h=CreateFileW(L"NUL",GENERIC_READ,FILE_SHARE_READ|FILE_SHARE_WRITE,&sa,OPEN_EXISTING,0,nullptr);
        if(childInput.h==INVALID_HANDLE_VALUE)return L"stdin";
    }
    if(!CreatePipe(&output.h,&childOutput.h,&sa,0))return L"无法创建通信管道";
    if((input && !SetHandleInformation(input->h,HANDLE_FLAG_INHERIT,0)) || !SetHandleInformation(output.h,HANDLE_FLAG_INHERIT,0))return L"pipe inheritance";
    childError.h=CreateFileW(L"NUL",GENERIC_WRITE,FILE_SHARE_READ|FILE_SHARE_WRITE,&sa,OPEN_EXISTING,0,nullptr);
    if(childError.h==INVALID_HANDLE_VALUE)return L"无法初始化进程输出";
    STARTUPINFOEXW si{};si.StartupInfo.cb=sizeof(si);si.StartupInfo.dwFlags=STARTF_USESTDHANDLES|STARTF_USESHOWWINDOW;si.StartupInfo.wShowWindow=SW_HIDE;
    si.StartupInfo.hStdInput=childInput.h;si.StartupInfo.hStdOutput=childOutput.h;si.StartupInfo.hStdError=childError.h;
    SIZE_T bytes=0;InitializeProcThreadAttributeList(nullptr,1,0,&bytes);std::vector<unsigned char> storage(bytes);si.lpAttributeList=reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.data());
    if(!InitializeProcThreadAttributeList(si.lpAttributeList,1,0,&bytes))return L"无法初始化进程属性";
    HANDLE inherited[]={childInput.h,childOutput.h,childError.h};
    if(!UpdateProcThreadAttribute(si.lpAttributeList,0,PROC_THREAD_ATTRIBUTE_HANDLE_LIST,inherited,sizeof(inherited),nullptr,nullptr)){
        DeleteProcThreadAttributeList(si.lpAttributeList);return L"无法设置通信句柄";
    }
    job.h=CreateJobObjectW(nullptr,nullptr);JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};limits.BasicLimitInformation.LimitFlags=JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if(!job.h || !SetInformationJobObject(job.h,JobObjectExtendedLimitInformation,&limits,sizeof(limits))){
        DeleteProcThreadAttributeList(si.lpAttributeList);return L"无法管理查询进程";
    }
    std::wstring command=L"\""+exe.wstring()+L"\" "+args;PROCESS_INFORMATION pi{};
    BOOL ok=CreateProcessW(exe.c_str(),command.data(),nullptr,nullptr,TRUE,CREATE_NO_WINDOW|CREATE_SUSPENDED|EXTENDED_STARTUPINFO_PRESENT|CREATE_UNICODE_ENVIRONMENT,environment,exe.parent_path().c_str(),&si.StartupInfo,&pi);
    DeleteProcThreadAttributeList(si.lpAttributeList);
    if(!ok)return L"无法启动 CLI";
    process.h=pi.hProcess;Handle thread;thread.h=pi.hThread;
    if(!AssignProcessToJobObject(job.h,process.h) || ResumeThread(thread.h)==static_cast<DWORD>(-1)){
        TerminateProcess(process.h,1);
        return L"无法运行查询进程";
    }
    return nullptr;
}

static fs::path FindOnPath(const wchar_t* file){
    std::wistringstream paths(Env(L"PATH"));
    std::wstring part;
    std::error_code ec;
    while(std::getline(paths,part,L';')){
        if(part.size()>1 && part.front()==L'"' && part.back()==L'"')part=part.substr(1,part.size()-2);
        fs::path candidate=fs::path(part)/file;
        if(candidate.is_absolute() && fs::is_regular_file(candidate,ec))return candidate;
    }
    return {};
}

static QueryResult ReadAgyCli(HANDLE cancel,const std::wstring& profileId){
    auto failure=[](const wchar_t* reason){return QueryResult{{},QueryState::Unavailable,reason};};
    fs::path exe=agy::FindAgyExe();
    if(exe.empty())return failure(L"CLI");
    std::optional<agy::Proxy> proxy;
    if(!agy::ResolveCliProxy(cancel,proxy))return failure(L"PROXY");
    if(Cancelled(cancel))return {};
    auto environment=agy::ProfileCliEnvironment(profileId,proxy?&*proxy:nullptr);
    if(environment.empty())return failure(profileId.empty()?L"EXEC":L"ACCT");
    Handle output,process,job;
    if(StartCli(exe,L"-p /usage --output-format json",environment.data(),nullptr,output,process,job))
        return failure(L"EXEC");
    const auto deadline=GetTickCount64()+45000;
    std::string response;
    bool exited=false;
    HANDLE events[]={cancel,process.h};
    while(!Cancelled(cancel)){
        if(GetTickCount64()>=deadline)return failure(L"TIME");
        DWORD available=0;
        if(!PeekNamedPipe(output.h,nullptr,0,nullptr,&available,nullptr) && GetLastError()!=ERROR_BROKEN_PIPE)
            return failure(L"PIPE");
        if(available){
            char buffer[8192];DWORD count=0;
            if(!ReadFile(output.h,buffer,std::min<DWORD>(available,sizeof(buffer)),&count,nullptr) || !count)
                return failure(L"PIPE");
            if(response.size()+count>256*1024)return failure(L"DATA");
            response.append(buffer,count);
            continue;
        }
        if(exited){
            DWORD code=0;
            if(!GetExitCodeProcess(process.h,&code) || code!=0)return failure(L"ERR");
            return ParseAgyUsage(response);
        }
        auto wait=WaitForMultipleObjects(2,events,FALSE,25);
        if(wait==WAIT_FAILED)return failure(L"EXEC");
        exited=wait==WAIT_OBJECT_0+1;
    }
    return {};
}

class CodexQuery {
    Handle input,output,process,job;
    int stage=0;
    ULONGLONG deadline=0,queryStarted=0;
    QueryResult Fail(const wchar_t* why){
        Diagnostic("query_failed",{{"phase",stage},{"reason",Utf8(why)},{"last_win32",GetLastError()},{"elapsed_ms",GetTickCount64()-queryStarted}});
        return {{},QueryState::Error,why};
    }
    static std::tuple<unsigned long long,unsigned long long,unsigned long long,std::wstring> ReleaseOrder(const std::wstring& name){
        unsigned long long parts[3]{};
        size_t pos=0;
        for(int i=0;i<3 && pos<name.size();++i){
            size_t start=pos;
            while(pos<name.size() && name[pos]>=L'0' && name[pos]<=L'9')++pos;
            if(pos==start)break;
            parts[i]=std::wcstoull(name.c_str()+start,nullptr,10);
            if(pos<name.size() && name[pos]==L'.')++pos; else break;
        }
        return {parts[0],parts[1],parts[2],name};
    }
    static fs::path FindStandaloneCodex(const fs::path& codexHome){
        std::error_code ec;
        if(!codexHome.is_absolute())return {};
        fs::path current=codexHome/L"packages/standalone/current/bin/codex.exe";
        if(fs::is_regular_file(current,ec))return current;
        fs::path releases=codexHome/L"packages/standalone/releases";
        if(!fs::is_directory(releases,ec))return {};
        fs::path best;
        std::tuple<unsigned long long,unsigned long long,unsigned long long,std::wstring> bestOrder{};
        size_t visited=0;
        for(fs::directory_iterator it(releases,fs::directory_options::skip_permission_denied,ec),end;it!=end && !ec && visited++<200;it.increment(ec)){
            if(!it->is_directory(ec))continue;
            fs::path candidate=it->path()/L"bin/codex.exe";
            if(!fs::is_regular_file(candidate,ec))continue;
            auto order=ReleaseOrder(it->path().filename().wstring());
            if(best.empty() || order>bestOrder){best=candidate;bestOrder=std::move(order);}
        }
        return best;
    }
    static fs::path FindCodex(){
        auto configured=ConfigPath();std::error_code ec;
        if(!configured.empty()){fs::path p(configured);return p.is_absolute() && p.extension()==L".exe" && fs::is_regular_file(p,ec)?p:fs::path{};}
        fs::path desktop=fs::path(Env(L"LOCALAPPDATA"))/L"Programs/OpenAI/Codex/bin/codex.exe";
        if(desktop.is_absolute() && fs::is_regular_file(desktop,ec))return desktop;
        auto fromPath=FindOnPath(L"codex.exe");if(!fromPath.empty())return fromPath;
        auto customHome=Env(L"CODEX_HOME");
        if(!customHome.empty()){auto standalone=FindStandaloneCodex(fs::path(customHome));if(!standalone.empty())return standalone;}
        auto userProfile=Env(L"USERPROFILE");
        if(!userProfile.empty()){auto standalone=FindStandaloneCodex(fs::path(userProfile)/L".codex");if(!standalone.empty())return standalone;}
        auto npm=fs::path(Env(L"APPDATA"))/L"npm/node_modules/@openai";
        if(fs::is_directory(npm,ec)){size_t visited=0;for(fs::recursive_directory_iterator it(npm,fs::directory_options::skip_permission_denied,ec),end;it!=end && !ec && visited++<3000;it.increment(ec)){if(it.depth()>8){it.disable_recursion_pending();continue;}if(it->path().filename()==L"codex.exe" && it->is_regular_file(ec))return it->path();}}
        return {};
    }
    bool Send(const std::string& line){DWORD count=0;return WriteFile(input.h,line.data(),static_cast<DWORD>(line.size()),&count,nullptr) && count==line.size();}
    const wchar_t* Start(HANDLE cancel){
        queryStarted=GetTickCount64();
        Diagnostic("query_start",{{"http_proxy_present",!Env(L"HTTP_PROXY").empty()},{"https_proxy_present",!Env(L"HTTPS_PROXY").empty()},{"all_proxy_present",!Env(L"ALL_PROXY").empty()},{"custom_codex_home",!Env(L"CODEX_HOME").empty()}});
        auto exe=FindCodex();if(exe.empty())return L"找不到 codex.exe；请在插件选项中设置程序路径";
        if(Cancelled(cancel))return L"查询已取消";
        if(auto error=StartCli(exe,L"app-server",nullptr,&input,output,process,job))return error;
        stage=1;deadline=GetTickCount64()+45000;
        if(!Send("{\"id\":1,\"method\":\"initialize\",\"params\":{\"clientInfo\":{\"name\":\"trafficmonitor_codex_quota\",\"version\":\"1.9.0\"}}}\n"))return L"初始化通信失败";
        return nullptr;
    }
    std::optional<QueryResult> Receive(const Json& message){
        auto id=message.find("id");
        if(id==message.end() || !id->is_number_integer() || *id!=stage)return {};
        if(message.contains("error")){
            auto details=RpcErrorSummary(message["error"]);details["phase"]=stage;Diagnostic("rpc_error",details);
            return Fail(L"查询失败；请检查 ChatGPT 登录、网络及账号权限（API Key 不支持）");
        }
        auto result=message.find("result");
        if(result==message.end())return Fail(L"账号接口响应无效");
        if(stage==1){
            Diagnostic("initialized",{{"elapsed_ms",GetTickCount64()-queryStarted}});stage=2;
            if(!Send("{\"method\":\"initialized\",\"params\":{}}\n{\"id\":2,\"method\":\"account/rateLimits/read\"}\n"))
                return Fail(L"查询通信失败");
            return {};
        }
        auto quota=ParseQuota(*result);
        Diagnostic("query_success",{{"elapsed_ms",GetTickCount64()-queryStarted},
            {"five_hour_available",quota.windows[0].available},{"weekly_available",quota.windows[1].available}});
        return QueryResult{quota,QueryState::Ready};
    }
public:
    ~CodexQuery(){job.close();if(process.h)TerminateProcess(process.h,0);}
    QueryResult Run(HANDLE cancel){
        try{
            if(Cancelled(cancel))return {};
            if(auto error=Start(cancel))return Fail(error);
            std::string pending;
            while(!Cancelled(cancel)){
                if(GetTickCount64()>=deadline)return Fail(L"查询超时；请检查网络或 Codex 登录");
                DWORD available=0;
                if(!PeekNamedPipe(output.h,nullptr,0,nullptr,&available,nullptr))return Fail(L"Codex 查询进程断开");
                if(!available){
                    if(WaitForSingleObject(process.h,0)==WAIT_OBJECT_0)return Fail(L"Codex 查询进程退出");
                    WaitForSingleObject(cancel,25);
                    continue;
                }
                char buffer[8192];DWORD count=0;
                if(!ReadFile(output.h,buffer,std::min<DWORD>(available,sizeof(buffer)),&count,nullptr) || !count)
                    return Fail(L"读取响应失败");
                pending.append(buffer,count);
                if(pending.size()>1024*1024)return Fail(L"响应超出大小限制");
                size_t end;
                while((end=pending.find('\n'))!=std::string::npos){
                    auto line=pending.substr(0,end);pending.erase(0,end+1);
                    if(line.empty())continue;
                    if(auto received=Receive(Json::parse(line)))return *received;
                }
            }
            return {};
        }catch(...){return Fail(L"额度响应格式不受支持，请检查或更新 Codex");}
    }
};
class Plugin:public ITMPlugin {
    struct Poll {
        Handle cancel;
        QueryResult result;
        ULONGLONG next=0,fetched=0;
        unsigned interval,delayMs;

        explicit Poll(unsigned seconds):interval(seconds),delayMs(seconds*1000){}
    };
    std::mutex lock;
    Item items[ItemCount]={
        {*this,0},{*this,1},{*this,2},{*this,3},{*this,4},{*this,5},
        {*this,6},{*this,7},{*this,8},{*this,9},{*this,10},{*this,11},
        {*this,12},{*this,13},{*this,14},{*this,15},{*this,16},{*this,17},
        {*this,18},{*this,19},{*this,20},{*this,21},{*this,22},{*this,23}
    };
    Poll codexPoll{Refresh()},agyPoll{AgyRefresh()};
    bool agyJitter=AgyJitter();
    std::mt19937 random{GetTickCount()^GetCurrentProcessId()};
    bool showUsed=ShowUsed(),agyEnabled=AgyEnabled();
    bool useOpenCodex=ocx::UseOpenCodex(ActiveConfig());
    std::wstring ocxUrl=ocx::LoadOpenCodexUrl(ActiveConfig());
    std::wstring ocxAccount=ocx::LoadSelectedAccountId(ActiveConfig());
    std::vector<ocx::AccountQuota> ocxAccounts;
    std::wstring agyProfile=ActiveAgyProfileId();
    std::wstring agyProfileName=ProfileDisplayName(agyProfile);
    // TrafficMonitor caches the item pointers once per plugin load.
    const int registeredItemCount=agyEnabled?ItemCount:ItemsPerView;
    COLORREF textColor=RGB(0,0,0);bool hasColor=false;

    static void CALLBACK QueryCodex(PTP_CALLBACK_INSTANCE instance,void* context){
        static_cast<Plugin*>(context)->RunQuery(instance,false);
    }
    static void CALLBACK QueryAgy(PTP_CALLBACK_INSTANCE instance,void* context){
        static_cast<Plugin*>(context)->RunQuery(instance,true);
    }
    void ScheduleNext(Poll& poll){
        poll.delayMs=PollDelayMs(poll.interval,&poll==&agyPoll && agyJitter,random);
        poll.next=poll.fetched+poll.delayMs;
    }
    void StartPoll(Poll& poll,PTP_SIMPLE_CALLBACK query,ULONGLONG now){
        if(poll.cancel.h || now<poll.next)return;
        poll.next=now+static_cast<ULONGLONG>(poll.interval)*1000;
        poll.cancel.h=CreateEventW(nullptr,TRUE,FALSE,nullptr);
        HMODULE reference=nullptr;
        if(poll.cancel.h && GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
           reinterpret_cast<LPCWSTR>(&moduleHandle),&reference) && TrySubmitThreadpoolCallback(query,this,nullptr))return;
        if(reference)FreeLibrary(reference);
        poll.cancel.close();
        poll.result={{},QueryState::Error};
    }
    void RunQuery(PTP_CALLBACK_INSTANCE instance,bool isAgy){
        // TrafficMonitor has no shutdown hook. The pool releases this poll's
        // DLL reference after the callback returns, outside the loader lock.
        FreeLibraryWhenCallbackReturns(instance,moduleHandle);
        CallbackMayRunLong(instance);
        auto& poll=isAgy?agyPoll:codexPoll;
        const HANDLE cancel=poll.cancel.h;
        const auto started=GetTickCount64();
        QueryResult result{{},QueryState::Error};
        try{
            if(isAgy){
                unsigned seconds;
                std::wstring profileId;
                {
                    std::lock_guard<std::mutex> g(lock);
                    seconds=AgyRefresh();
                    profileId=agyProfile;
                    if(!Cancelled(cancel)){poll.interval=seconds;agyJitter=AgyJitter();}
                }
                result=ReadAgyCli(cancel,profileId);
                if(!Cancelled(cancel))Diagnostic("agy_usage",{{"status",result.state==QueryState::Ready?"ready":Utf8(result.message)},{"isolated_profile",!profileId.empty()},{"elapsed_ms",GetTickCount64()-started}});
            }
            else {
                auto seconds=Refresh();
                bool used=ShowUsed();
                bool useOcx=false;
                std::wstring url,selectedId;
                {
                    std::lock_guard<std::mutex> g(lock);
                    useOcx=useOpenCodex;
                    url=ocxUrl;
                    selectedId=ocxAccount;
                    if(!Cancelled(cancel)){poll.interval=seconds;showUsed=used;}
                }
                if(useOcx){
                    auto ocxRes=ocx::FetchAccounts(url,true,cancel);
                    if(!Cancelled(cancel)){
                        const wchar_t* statusCode=ocxRes.message==L"AUTH"?L"AUTH":ocxRes.message==L"TIME"?L"TIME":
                            ocxRes.message==L"URL"?L"URL":ocxRes.message==L"DATA"?L"DATA":
                            ocxRes.message==L"ERR"?L"ERR":L"OCX";
                        Diagnostic("ocx_usage",{{"status",ocxRes.state==QueryState::Ready?"ready":Utf8(statusCode)},
                            {"account_count",ocxRes.accounts.size()},{"elapsed_ms",GetTickCount64()-started}});
                        if(ocxRes.state==QueryState::Ready){
                            std::lock_guard<std::mutex> g(lock);
                            if(!Cancelled(cancel))ocxAccounts=ocxRes.accounts;
                            if(ocx::IsPoolMode(selectedId)){
                                auto pool=ocx::SummarizePool(ocxRes.accounts,_time64(nullptr));
                                if(pool.shortCount>0 || pool.weeklyCount>0)result={pool.quota,QueryState::Ready};
                                else result={{},QueryState::Unavailable,L"N/A"};
                            }else if(auto* selected=ocx::SelectAccount(ocxRes.accounts,selectedId)){
                                result={selected->quota,QueryState::Ready};
                            }else{
                                result={{},QueryState::Unavailable,L"N/A"};
                            }
                        }else{
                            result={{},ocxRes.state,statusCode};
                        }
                    }
                }else{
                    result=CodexQuery().Run(cancel);
                }
            }
        }catch(...){
            Diagnostic(isAgy?"agy_query_failed":"query_failed",
                {{"reason","internal"},
                    {"elapsed_ms",GetTickCount64()-started}});
        }
        std::lock_guard<std::mutex> g(lock);
        if(!Cancelled(cancel)){
            poll.result=result;
            poll.fetched=GetTickCount64();
            if(poll.next)ScheduleNext(poll);
        }
        poll.cancel.close();
    }
    bool Fresh(const Poll& poll)const{
        return poll.result.state==QueryState::Ready &&
            GetTickCount64()-poll.fetched<=poll.delayMs+45000;
    }
    const Window& SelectedWindow(const Poll& poll,QuotaView view,int window,AgyGroup& group)const{
        if(view==QuotaView::Codex)return poll.result.quota.windows[window];
        group=GroupForView(view,poll.result.agy,window);
        return poll.result.agy.For(group).windows[window];
    }
    std::wstring ValueLocked(const Poll& poll,const Window& w,int index,bool reset,long long now)const{
        if(&poll==&agyPoll && !agyEnabled)return L"N/A";
        switch(poll.result.state){
        case QueryState::Pending:return L"...";
        case QueryState::Unavailable:return &poll==&agyPoll && *poll.result.message?poll.result.message:L"N/A";
        case QueryState::Error:return poll.cancel.h || !poll.next?L"...":
            (&poll==&codexPoll && useOpenCodex && *poll.result.message?poll.result.message:L"ERR");
        case QueryState::Ready:break;
        }
        if(!Fresh(poll))return L"STALE";
        if(!w.available)return L"N/A";
        if(reset && &poll==&agyPoll && !w.reset)return L"—";
        if(reset)return Countdown(w.reset,now,index==1);
        if(w.reset>0 && now>=w.reset)return L"...";
        if(&poll==&agyPoll)return std::to_wstring(std::lround(showUsed?100-w.remaining:w.remaining))+L"%";
        return Percent(w,showUsed);
    }
public:
    Plugin(){Diagnostic("plugin_loaded");}
    IPluginItem* GetItem(int n)override{return n>=0 && n<registeredItemCount?&items[n]:nullptr;}
    void DataRequired()override{
        std::lock_guard<std::mutex> g(lock);
        const auto now=GetTickCount64();
        StartPoll(codexPoll,QueryCodex,now);
        if(agyEnabled)StartPoll(agyPoll,QueryAgy,now);
    }
    std::wstring Value(int n){
        std::lock_guard<std::mutex> g(lock);
        const auto& poll=n>=ItemsPerView?agyPoll:codexPoll;
        int kind=n%ItemsPerView,window=kind%2;
        AgyGroup group{};
        const auto& selected=SelectedWindow(poll,ViewForItem(n),window,group);
        const auto now=_time64(nullptr);
        if(kind<4)return ValueLocked(poll,selected,window,kind>=2,now);
        return std::wstring(WindowLabel(window))+ValueLocked(poll,selected,window,false,now)+
            L"\n"+ValueLocked(poll,selected,window,true,now);
    }
    void OnExtenedInfo(ExtendedInfoIndex index,const wchar_t* data)override{if(index==EI_VALUE_TEXT_COLOR && data){std::lock_guard<std::mutex> g(lock);textColor=wcstoul(data,nullptr,10);hasColor=true;}}
    const wchar_t* GetInfo(PluginInfoIndex n)override{switch(n){case TMI_NAME:return L"Codex Quota";case TMI_DESCRIPTION:return L"Codex 和 Antigravity 账号额度与重置倒计时";case TMI_AUTHOR:return L"CodexQuota contributors";case TMI_COPYRIGHT:return L"MIT (original code)";case TMI_VERSION:return L"1.9.0";case TMI_URL:return L"https://learn.chatgpt.com/docs/app-server";default:return L"";}}
    const wchar_t* GetTooltipInfo()override{
        thread_local std::wstring text;std::lock_guard<std::mutex> g(lock);text.clear();
        const auto now=_time64(nullptr);
        auto append=[&](const Poll& poll,const Quota& quota,const wchar_t* label){
            for(int i=0;i<2;++i){
                const auto& window=quota.windows[i];
                AppendQuotaTooltip(text,label,i,ValueLocked(poll,window,i,false,now),window,now,Fresh(poll));
            }
        };
        if(useOpenCodex && Fresh(codexPoll) && !ocxAccounts.empty()){
            const bool poolMode=ocx::IsPoolMode(ocxAccount);
            auto shortLabel=[](const std::wstring& raw){
                auto s=raw;
                if(auto at=s.find(L'@');at!=std::wstring::npos && at>0)s=s.substr(0,at);
                if(s.size()>14)s=s.substr(0,13)+L"…";
                return s;
            };
            auto formatCompact=[&](const ocx::AccountQuota& acc,bool mark){
                std::wstring line=(mark?L"▶ ":L"  ")+shortLabel(acc.label)+L": ";
                if(acc.quota.windows[0].available || !acc.secondaryIsMonthly){
                    line+=L"5h "+ValueLocked(codexPoll,acc.quota.windows[0],0,false,now)
                        +L" | week "+ValueLocked(codexPoll,acc.quota.windows[1],1,false,now);
                }else{
                    line+=L"month "+ValueLocked(codexPoll,acc.quota.windows[1],1,false,now);
                }
                return line;
            };
            if(poolMode){
                const auto pool=ocx::SummarizePool(ocxAccounts,now);
                const int n=std::max(pool.shortCount,pool.weeklyCount);
                const std::wstring poolPrefix=L"▶ codex [池平均·"+std::to_wstring(n)+L"号] ";
                if(pool.shortCount>0 || !pool.secondaryIsMonthly){
                    append(codexPoll,pool.quota,poolPrefix.c_str());
                }else if(pool.weeklyCount>0){
                    const auto& m=pool.quota.windows[1];
                    if(!text.empty())text+=L'\n';
                    text+=poolPrefix+L"month: "+ValueLocked(codexPoll,m,1,false,now);
                    if(m.available && m.reset>now)text+=L" (resets in "+Countdown(m.reset,now,true)+L")";
                }
            }
            const auto* active=poolMode?nullptr:ocx::SelectAccount(ocxAccounts,ocxAccount);
            if(active){
                const std::wstring activePrefix=L"▶ codex ["+shortLabel(active->label)+L"] ";
                if(active->quota.windows[0].available || !active->secondaryIsMonthly){
                    append(codexPoll,active->quota,activePrefix.c_str());
                }else{
                    const auto& m=active->quota.windows[1];
                    if(!text.empty())text+=L'\n';
                    text+=activePrefix+L"month: "+ValueLocked(codexPoll,m,1,false,now);
                    if(m.available && m.reset>now)text+=L" (resets in "+Countdown(m.reset,now,true)+L")";
                }
            }
            // Keep tooltip compact so TrafficMonitor's MFC CToolTipCtrl never hits its text-length limit.
            constexpr size_t maxCodexChars=300;
            size_t shown=0;
            for(size_t i=0;i<ocxAccounts.size();++i){
                const auto& acc=ocxAccounts[i];
                if(active && active->id==acc.id){++shown;continue;}
                const auto line=formatCompact(acc,false);
                const size_t remaining=ocxAccounts.size()-shown-1;
                const size_t reserve=remaining>0?20:0;
                if(!text.empty() && text.size()+1+line.size()+reserve>maxCodexChars){
                    text+=L"\n  … 及另外 "+std::to_wstring(ocxAccounts.size()-shown)+L" 个账号";
                    break;
                }
                if(!text.empty())text+=L'\n';
                text+=line;
                ++shown;
            }
        }else{
            append(codexPoll,codexPoll.result.quota,L"codex ");
        }
        if(agyEnabled){
            if(!agyProfile.empty() && !agyProfileName.empty()){
                if(!text.empty())text+=L'\n';
                text+=L"agy 账号: "+agyProfileName;
            }
            append(agyPoll,agyPoll.result.agy.gemini,L"agy Gemini ");
            append(agyPoll,agyPoll.result.agy.claudeGpt,L"agy Claude/GPT ");
        }
        constexpr size_t maxTotalChars=500;
        if(text.size()>maxTotalChars){
            auto cut=text.rfind(L'\n',maxTotalChars-2);
            text=(cut!=std::wstring::npos?text.substr(0,cut):text.substr(0,maxTotalChars-2))+L"\n…";
        }
        return text.c_str();
    }
    DisplayFrame Frame(int n,bool dark){
        std::lock_guard<std::mutex> g(lock);DisplayFrame frame;
        const int kind=n%ItemsPerView,window=kind%2;
        frame.agy=n>=ItemsPerView;frame.doubleLine=kind>=4;
        const auto& poll=frame.agy?agyPoll:codexPoll;
        frame.label=frame.doubleLine?WindowLabel(window):items[n].GetItemLableText();
        const auto& w=SelectedWindow(poll,ViewForItem(n),window,frame.agyGroup);
        const auto now=_time64(nullptr);
        frame.lines[0]=ValueLocked(poll,w,window,kind==2 || kind==3,now);
        if(frame.doubleLine)frame.lines[1]=ValueLocked(poll,w,window,true,now);
        const bool fresh=Fresh(poll) && (!frame.agy || agyEnabled) && (w.reset<=0 || now<w.reset);
        frame.alert=QuotaAlert(w,fresh);
        frame.normalText=hasColor?textColor:dark?RGB(240,240,240):RGB(20,20,20);
        return frame;
    }
    UINT PopupMenuChoice(HWND,HMENU menu){
        // Always use a private hidden window so TrackPopupMenu never sends WM_INITMENU
        // into TrafficMonitor's MFC CTaskBarDlg (which can throw CInvalidArgException).
        HWND temp=CreateWindowExW(WS_EX_TOOLWINDOW,L"STATIC",L"",WS_POPUP,0,0,0,0,nullptr,nullptr,moduleHandle,nullptr);
        if(!temp)return 0;
        POINT pt{};GetCursorPos(&pt);
        SetForegroundWindow(temp);
        const UINT chosen=static_cast<UINT>(TrackPopupMenu(menu,TPM_RETURNCMD|TPM_RIGHTBUTTON|TPM_NONOTIFY,pt.x,pt.y,0,temp,nullptr));
        PostMessageW(temp,WM_NULL,0,0);
        DestroyWindow(temp);
        return chosen;
    }
    void SwitchOcxAccount(const std::wstring& accountId){
        auto config=UserConfig();std::error_code ec;fs::create_directories(config.parent_path(),ec);
        if(!ec)ocx::SaveSelectedAccountId(config,accountId);
        {
            std::lock_guard<std::mutex> g(lock);
            ocxAccount=accountId;
            if(useOpenCodex){
                if(ocx::IsPoolMode(ocxAccount)){
                    auto pool=ocx::SummarizePool(ocxAccounts,_time64(nullptr));
                    if(pool.shortCount>0 || pool.weeklyCount>0)codexPoll.result={pool.quota,QueryState::Ready};
                }else if(auto* selected=ocx::SelectAccount(ocxAccounts,ocxAccount)){
                    codexPoll.result={selected->quota,QueryState::Ready};
                }
                codexPoll.next=0;
            }
        }
        DataRequired();
    }
    void ShowCodexAccountMenu(HWND parent){
        bool useOcx=false;
        std::wstring current;
        std::vector<ocx::AccountQuota> accounts;
        {
            std::lock_guard<std::mutex> g(lock);
            useOcx=useOpenCodex;
            current=ocxAccount;
            accounts=ocxAccounts;
        }
        HMENU menu=CreatePopupMenu();
        if(!menu)return;
        if(!useOcx){
            AppendMenuW(menu,MF_STRING|MF_GRAYED,0,L"请先在插件选项中将 Codex 来源切换为 OpenCodex");
            PopupMenuChoice(parent,menu);
            DestroyMenu(menu);
            return;
        }
        AppendMenuW(menu,MF_STRING|(current.empty()?MF_CHECKED:MF_UNCHECKED),1,L"自动选择（优先付费/5h周额度）");
        AppendMenuW(menu,MF_STRING|(ocx::IsPoolMode(current)?MF_CHECKED:MF_UNCHECKED),2,L"账号池平均（所有可用账号）");
        if(!accounts.empty()){
            AppendMenuW(menu,MF_SEPARATOR,0,nullptr);
            for(size_t i=0;i<accounts.size();++i){
                const UINT flags=MF_STRING|(!ocx::IsPoolMode(current) && accounts[i].id==current?MF_CHECKED:MF_UNCHECKED);
                AppendMenuW(menu,flags,static_cast<UINT_PTR>(i+3),accounts[i].label.c_str());
            }
        }
        const UINT chosen=PopupMenuChoice(parent,menu);
        DestroyMenu(menu);
        if(chosen==1){
            SwitchOcxAccount(L"");
        }else if(chosen==2){
            SwitchOcxAccount(ocx::PoolAccountId);
        }else if(chosen>=3 && static_cast<size_t>(chosen-3)<accounts.size()){
            SwitchOcxAccount(accounts[static_cast<size_t>(chosen-3)].id);
        }
    }
    void SwitchAgyProfile(const std::wstring& profileId,const std::wstring& profileName){
        auto config=UserConfig();std::error_code ec;fs::create_directories(config.parent_path(),ec);
        if(!ec)agy::SaveActiveProfileId(config,profileId);
        {
            std::lock_guard<std::mutex> g(lock);
            agyProfile=profileId;
            agyProfileName=profileName;
            agyPoll.result={};
            agyPoll.next=0;
            if(agyPoll.cancel.h)SetEvent(agyPoll.cancel.h);
        }
        DataRequired();
    }
    void ShowProfileMenu(HWND parent){
        auto profiles=agy::ListProfiles();
        std::wstring current;
        {
            std::lock_guard<std::mutex> g(lock);
            current=agyProfile;
        }
        HMENU menu=CreatePopupMenu();
        if(!menu)return;
        AppendMenuW(menu,MF_STRING|(current.empty()?MF_CHECKED:MF_UNCHECKED),1,L"默认 agy CLI 账号");
        if(!profiles.empty()){
            AppendMenuW(menu,MF_SEPARATOR,0,nullptr);
            for(size_t i=0;i<profiles.size();++i){
                const UINT flags=MF_STRING|(agy::EqualProxyName(profiles[i].id,current)?MF_CHECKED:MF_UNCHECKED);
                AppendMenuW(menu,flags,static_cast<UINT_PTR>(i+2),profiles[i].name.c_str());
            }
        }
        const UINT chosen=PopupMenuChoice(parent,menu);
        DestroyMenu(menu);
        if(chosen==1){
            SwitchAgyProfile(L"",L"");
        }else if(chosen>=2 && static_cast<size_t>(chosen-2)<profiles.size()){
            const auto& selected=profiles[static_cast<size_t>(chosen-2)];
            SwitchAgyProfile(selected.id,selected.name);
        }
    }
    int GetCommandCount()override{return 4;}
    const wchar_t* GetCommandName(int n)override{
        switch(n){
        case 0:return L"立即刷新额度";
        case 1:return L"打开诊断日志";
        case 2:return L"切换 Codex 账号...";
        case 3:return L"切换 agy 账号...";
        default:return nullptr;
        }
    }
    void OnPluginCommand(int n,void* parent,void*)override{
        if(n==0){
            {
                std::lock_guard<std::mutex> g(lock);
                codexPoll.next=agyPoll.next=0;

            }
            DataRequired();
        }else if(n==1){Diagnostic("log_opened");auto path=DiagnosticPath();if(!path.empty())ShellExecuteW(nullptr,L"open",path.c_str(),nullptr,nullptr,SW_SHOWNORMAL);}
        else if(n==2){ShowCodexAccountMenu(static_cast<HWND>(parent));}
        else if(n==3){ShowProfileMenu(static_cast<HWND>(parent));}
    }
    OptionReturn ShowOptionsDialog(void* parent)override{
        Options options;
        {
            std::lock_guard<std::mutex> g(lock);
            options.ocxAccounts=ocxAccounts;
        }
        alignas(DWORD) unsigned char memory[512]{};auto dialog=reinterpret_cast<DLGTEMPLATE*>(memory);
        dialog->style=WS_POPUP|WS_CAPTION|WS_SYSMENU|DS_MODALFRAME|DS_CENTER;dialog->cx=260;dialog->cy=170;
        auto tail=reinterpret_cast<WORD*>(memory+sizeof(DLGTEMPLATE));*tail++=0;*tail++=0;const wchar_t title[]=L"Codex Quota 设置";memcpy(tail,title,sizeof(title));
        DialogBoxIndirectParamW(moduleHandle,dialog,static_cast<HWND>(parent),OptionsProc,reinterpret_cast<LPARAM>(&options));
        if(!options.saved){
            if(options.profileDeleted){
                std::lock_guard<std::mutex> g(lock);
                agyProfile.clear();
                agyProfileName.clear();
                agyPoll.result={};
                agyPoll.next=0;
                if(agyPoll.cancel.h)SetEvent(agyPoll.cancel.h);
                return OR_OPTION_CHANGED;
            }
            return OR_OPTION_UNCHANGED;
        }
        std::lock_guard<std::mutex> g(lock);
        const bool profileChanged=!agy::EqualProxyName(agyProfile,options.agyProfile);
        const bool codexSourceChanged=useOpenCodex!=options.useOpenCodex || ocxUrl!=options.ocxUrl || ocxAccount!=options.ocxAccount;
        const bool agyTimingChanged=agyPoll.interval!=options.agySeconds || agyJitter!=options.agyJitter;
        codexPoll.interval=options.seconds;showUsed=options.showUsed;
        useOpenCodex=options.useOpenCodex;ocxUrl=options.ocxUrl;ocxAccount=options.ocxAccount;
        if(!useOpenCodex)ocxAccounts.clear();
        agyPoll.interval=options.agySeconds;agyJitter=options.agyJitter;
        agyProfile=options.agyProfile;
        agyProfileName=ProfileDisplayName(agyProfile);
        if(!agyEnabled || !options.agyEnabled || profileChanged)agyPoll.next=0;
        else if(agyTimingChanged && agyPoll.fetched && agyPoll.next && !agyPoll.cancel.h)ScheduleNext(agyPoll);
        agyEnabled=options.agyEnabled;
        codexPoll.next=0;
        if(codexSourceChanged)codexPoll.result={};
        if(codexPoll.cancel.h)SetEvent(codexPoll.cancel.h);
        if(!agyEnabled || profileChanged){
            agyPoll.result={};
            if(agyPoll.cancel.h)SetEvent(agyPoll.cancel.h);
        }
        return OR_OPTION_CHANGED;
    }
};
const wchar_t* Item::GetItemValueText()const{
    thread_local std::wstring values[ItemCount];
    values[index]=owner.Value(index);
    return values[index].c_str();
}
int Item::GetItemWidthEx(void* context)const{
    if(!context)return 0;auto dc=static_cast<HDC>(context);SIZE size{};
    std::wstring sample=std::wstring(GetItemLableText())+GetItemValueSampleText();
    GetTextExtentPoint32W(dc,sample.c_str(),static_cast<int>(sample.size()),&size);
    if(Kind()==2 || Kind()==3){
        SIZE status{};
        GetTextExtentPoint32W(dc,L"STALE",5,&status);
        size.cx=std::max(size.cx,status.cx);
    }
    return size.cx+MulDiv(14,GetDeviceCaps(dc,LOGPIXELSX),96);
}
void Item::DrawItem(void* context,int x,int y,int w,int h,bool dark){
    PaintFrame(static_cast<HDC>(context),x,y,w,h,owner.Frame(index,dark));
}
extern "C" __declspec(dllexport) ITMPlugin* TMPluginGetInstance(){static Plugin instance;return &instance;}
BOOL APIENTRY DllMain(HMODULE h,DWORD reason,LPVOID){if(reason==DLL_PROCESS_ATTACH)moduleHandle=h;return TRUE;}
