#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <cassert>
#include <iostream>
#include <fstream>
#include <thread>
#include "Quota.h"
#include "PollInterval.h"
#include "AgyUsage.h"
#include "AgyProfiles.h"
#include "Rendering.h"
#include "Diagnostics.h"
#include "PluginInterface.h"

static void Print(const std::wstring& s){int n=WideCharToMultiByte(CP_UTF8,0,s.c_str(),-1,nullptr,0,nullptr,nullptr);std::string b(n,0);WideCharToMultiByte(CP_UTF8,0,s.c_str(),-1,b.data(),n,nullptr,nullptr);std::cout<<b.c_str()<<std::endl;}
static void Render(ITMPlugin* p,const wchar_t* file){
    const int w=600,h=210;BITMAPINFO info{};info.bmiHeader.biSize=sizeof(BITMAPINFOHEADER);info.bmiHeader.biWidth=w;info.bmiHeader.biHeight=-h;info.bmiHeader.biPlanes=1;info.bmiHeader.biBitCount=32;info.bmiHeader.biCompression=BI_RGB;
    HDC dc=CreateCompatibleDC(nullptr);void* bits=nullptr;HBITMAP bmp=CreateDIBSection(dc,&info,DIB_RGB_COLORS,&bits,nullptr,0);auto old=SelectObject(dc,bmp);
    RECT all{0,0,w,h};FillRect(dc,&all,static_cast<HBRUSH>(GetStockObject(WHITE_BRUSH)));
    LOGFONTW lf{};lf.lfHeight=-17;wcscpy_s(lf.lfFaceName,L"Segoe UI");auto font=CreateFontIndirectW(&lf);auto prev=SelectObject(dc,font);SetBkMode(dc,TRANSPARENT);
    for(int n=0;n<4;++n){auto item=p->GetItem(n);auto value=std::wstring(item->GetItemLableText())+item->GetItemValueText();int x=n%2?300:18,y=12+(n/2)*32;TextOutW(dc,x,y,value.c_str(),static_cast<int>(value.size()));}
    p->GetItem(4)->DrawItem(dc,18,100,240,54,false);p->GetItem(5)->DrawItem(dc,300,100,240,54,false);
    // Ensure every block paints ink on both rows and stays inside its assigned rectangle.
    for(int n:{4,5,10,11,16,17,22,23})for(int height:{18,28,40,60}){
        if(!p->GetItem(n))continue;
        FillRect(dc,&all,static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)));
        p->GetItem(n)->DrawItem(dc,10,10,200,height,true);GdiFlush();auto pixels=static_cast<unsigned*>(bits);bool top=false,bottom=false;
        for(int yy=0;yy<h;++yy)for(int xx=0;xx<w;++xx)if((pixels[yy*w+xx]&0xffffff)!=0){assert(xx>=10 && xx<210 && yy>=10 && yy<10+height);if(yy<10+height/2)top=true;else bottom=true;}
        assert(top && bottom);
    }
    FillRect(dc,&all,static_cast<HBRUSH>(GetStockObject(WHITE_BRUSH)));
    for(int n=0;n<4;++n){auto item=p->GetItem(n);auto value=std::wstring(item->GetItemLableText())+item->GetItemValueText();int x=n%2?300:18,y=12+(n/2)*32;TextOutW(dc,x,y,value.c_str(),static_cast<int>(value.size()));}
    p->GetItem(4)->DrawItem(dc,18,100,240,54,false);p->GetItem(5)->DrawItem(dc,300,100,240,54,false);GdiFlush();
    if(file){BITMAPFILEHEADER head{};head.bfType=0x4d42;head.bfOffBits=sizeof(head)+sizeof(BITMAPINFOHEADER);head.bfSize=head.bfOffBits+w*h*4;std::ofstream out(file,std::ios::binary);out.write(reinterpret_cast<const char*>(&head),sizeof(head));out.write(reinterpret_cast<const char*>(&info.bmiHeader),sizeof(BITMAPINFOHEADER));out.write(static_cast<const char*>(bits),w*h*4);}
    SelectObject(dc,prev);DeleteObject(font);SelectObject(dc,old);DeleteObject(bmp);DeleteDC(dc);
}
static HWND OwnWindow(const wchar_t* title){struct S{const wchar_t* t;HWND h;}s{title,nullptr};EnumWindows([](HWND h,LPARAM data)->BOOL{auto& s=*reinterpret_cast<S*>(data);DWORD pid=0;GetWindowThreadProcessId(h,&pid);wchar_t b[128]{};GetWindowTextW(h,b,128);if(pid==GetCurrentProcessId() && std::wstring(b)==s.t){s.h=h;return FALSE;}return TRUE;},reinterpret_cast<LPARAM>(&s));return s.h;}
static void Settings(ITMPlugin* p){
    auto registeredAgy=p->GetItem(6);
    for(int test=0;test<4;++test){
        std::thread driver([&]{HWND dialog=nullptr;for(int i=0;i<200 && !dialog;++i){dialog=OwnWindow(L"Codex Quota 设置");Sleep(25);}if(!dialog)ExitProcess(20);ShowWindow(dialog,SW_HIDE);
            RECT area{};GetClientRect(dialog,&area);for(int id:{100,101,102,104,105,106,107,108,109,110,111,112,113,114,115,116,IDOK,IDCANCEL}){auto child=GetDlgItem(dialog,id);RECT r{};GetWindowRect(child,&r);MapWindowPoints(nullptr,dialog,reinterpret_cast<POINT*>(&r),2);assert(child && r.right<=area.right && r.bottom<=area.bottom);}
            assert(SendDlgItemMessageW(dialog,109,CB_GETCURSEL,0,0)==0);
            assert(SendDlgItemMessageW(dialog,114,CB_GETCURSEL,0,0)==0);
            assert(!IsWindowEnabled(GetDlgItem(dialog,110)) && !IsWindowEnabled(GetDlgItem(dialog,111)));
            assert(!IsWindowEnabled(GetDlgItem(dialog,115)) && !IsWindowEnabled(GetDlgItem(dialog,116)));
            bool mins=test%2;SendDlgItemMessageW(dialog,104,CB_SETCURSEL,mins?1:0,0);SendDlgItemMessageW(dialog,101,CB_SETCURSEL,mins?1:0,0);
            if(test==0)assert((IsDlgButtonChecked(dialog,105)==BST_CHECKED)==(registeredAgy!=nullptr));
            CheckDlgButton(dialog,105,mins?BST_CHECKED:BST_UNCHECKED);
            if(test){
                assert(GetDlgItemInt(dialog,106,nullptr,FALSE)==(mins?9u:17u));
                assert(SendDlgItemMessageW(dialog,107,CB_GETCURSEL,0,0)==(mins?1:0));
                assert(IsDlgButtonChecked(dialog,108)==(mins?BST_CHECKED:BST_UNCHECKED));
            }
            SendDlgItemMessageW(dialog,107,CB_SETCURSEL,mins?0:1,0);
            SetDlgItemInt(dialog,106,mins?17:9,FALSE);
            CheckDlgButton(dialog,108,mins?BST_UNCHECKED:BST_CHECKED);
            SetDlgItemInt(dialog,100,mins?30:5,FALSE);
            if(test>=2){SetDlgItemTextW(dialog,100,mins?L"31":L"4");}else{SetDlgItemTextW(dialog,106,mins?L"4":L"31");}
            {PostMessageW(dialog,WM_COMMAND,IDOK,0);HWND warning=nullptr;for(int i=0;i<200 && !warning;++i){warning=OwnWindow(L"查询间隔");Sleep(25);}if(!warning)ExitProcess(21);PostMessageW(warning,WM_CLOSE,0,0);for(int i=0;i<200 && IsWindow(warning);++i)Sleep(25);if(IsWindow(warning))ExitProcess(22);}
            SetDlgItemInt(dialog,106,mins?17:9,FALSE);
            SetDlgItemTextW(dialog,100,mins?L"30":L"5");PostMessageW(dialog,WM_COMMAND,IDOK,0);
        });
        auto result=p->ShowOptionsDialog(nullptr);driver.join();assert(result==ITMPlugin::OR_OPTION_CHANGED);
        wchar_t env[32768]{};GetEnvironmentVariableW(L"APPDATA",env,32768);auto ini=std::wstring(env)+L"/TrafficMonitor/CodexQuota.ini";assert(GetPrivateProfileIntW(L"CodexQuota",L"RefreshSeconds",0,ini.c_str())==(test%2?1800u:5u));assert(GetPrivateProfileIntW(L"CodexQuota",L"ShowUsed",99,ini.c_str())==(test%2?1u:0u));
        assert(GetPrivateProfileIntW(L"CodexQuota",L"AgyEnabled",99,ini.c_str())==(test%2?1u:0u));
        assert(GetPrivateProfileIntW(L"CodexQuota",L"AgyRefreshSeconds",0,ini.c_str())==(test%2?17u:540u));
        assert(GetPrivateProfileIntW(L"CodexQuota",L"AgyJitter",99,ini.c_str())==(test%2?0u:1u));
        std::wstring tooltip=p->GetTooltipInfo();
        assert(std::count(tooltip.begin(),tooltip.end(),L'\n')==(test%2?5:1));
        if(test%2)assert(tooltip.substr(tooltip.find(L"\nagy Gemini 5h:"))==
            L"\nagy Gemini 5h: ...\nagy Gemini week: ...\nagy Claude/GPT 5h: ...\nagy Claude/GPT week: ...");
        assert(p->GetItem(6)==registeredAgy);
        if(test%2==0 && registeredAgy)assert(std::wstring(registeredAgy->GetItemValueText())==L"N/A");
    }
    std::cout<<"PASS settings: seconds/minutes, range, layout, agy checkbox and persistence\n";
}

static Json AgyFixture(){
    auto bucket=[](const char* id,const char* window,double remaining,const char* reset){
        return Json{{"id",id},{"window",window},{"remaining_fraction",remaining},{"reset_time",reset}};
    };
    Json gemini={{"buckets",{bucket("gemini-weekly","weekly",0.719,"2099-01-01T00:00:00.123Z"),
                             bucket("gemini-5h","5h",0.5,"2099-01-01T00:00:00Z")}}};
    Json claude={{"buckets",{bucket("3p-5h","5h",1,"1970-01-01T00:00:00Z"),
                             bucket("3p-weekly","weekly",0.04,"2099-01-01T00:00:00Z")}}};
    return Json{{"status","SUCCESS"},{"command",{{"name","usage"},{"data",{{"groups",{claude,gemini}}}}}}};
}

static void AgyParsing(){
    auto sample=AgyFixture();
    auto parsed=ParseAgyUsage(sample.dump());
    assert(parsed.state==QueryState::Ready && parsed.agy.claudeGpt.windows[0].reset==0);
    assert(parsed.agy.gemini.windows[1].reset==4070908800LL);
    auto& groups=sample["command"]["data"]["groups"];
    groups.erase(0);
    auto partial=ParseAgyUsage(sample.dump());
    assert(partial.agy.gemini.windows[0].available && !partial.agy.claudeGpt.windows[0].available);
    groups[0]["buckets"][0]["remaining_fraction"]=1.01;
    assert(ParseAgyUsage(sample.dump()).state==QueryState::Unavailable);
    assert(ParseAgyUsage(R"({"status":"SUCCESS","response":"100%"})").state==QueryState::Unavailable);
    AgyQuotas quotas{};
    quotas.claudeGpt.windows[0]={true,0,0};
    quotas.claudeGpt.windows[1]={true,72,0};
    quotas.gemini.windows[1]={true,31,0};
    for(int kind=0;kind<6;++kind){
        const int window=kind%2;
        assert(GroupForView(ViewForItem(6+kind),quotas,window)==(window?AgyGroup::Gemini:AgyGroup::ClaudeGpt));
        assert(GroupForView(ViewForItem(12+kind),quotas,window)==AgyGroup::Gemini);
        assert(GroupForView(ViewForItem(18+kind),quotas,window)==AgyGroup::ClaudeGpt);
    }
    quotas={};
    assert(!quotas.For(SelectAgyGroup(quotas,0)).windows[0].available);


}

static void TooltipFormatting(){
    const long long now=100;
    const Window five{true,75,now+3*3600+25*60};
    const Window week{true,90,now+44*3600};
    const Window noReset{true,100,0};
    std::wstring text;
    AppendQuotaTooltip(text,L"codex ",0,Percent(five,false),five,now,true);
    AppendQuotaTooltip(text,L"codex ",1,Percent(week,false),week,now,true);
    AppendQuotaTooltip(text,L"agy Gemini ",0,Percent(five,true),five,now,true);
    AppendQuotaTooltip(text,L"agy Gemini ",1,L"N/A",{},now,true);
    AppendQuotaTooltip(text,L"agy Claude/GPT ",0,Percent(noReset,true),noReset,now,true);
    AppendQuotaTooltip(text,L"agy Claude/GPT ",1,Percent(week,true),week,now,true);
    assert(text==L"codex 5h: 75% (resets in 3h 25m)\ncodex week: 90% (resets in 1d 20h)"
        L"\nagy Gemini 5h: 25% (resets in 3h 25m)\nagy Gemini week: N/A"
        L"\nagy Claude/GPT 5h: 0%\nagy Claude/GPT week: 10% (resets in 1d 20h)");
    std::cout<<"PASS: six tooltip lines, used and remaining values, omitted reset suffixes\n";
}

static int MockAppServer(){
    std::string line;
    if(!std::getline(std::cin,line) || Json::parse(line).value("method","")!="initialize")return 1;
    std::cout<<R"({"id":1,"result":{}})"<<std::endl;
    if(!std::getline(std::cin,line) || Json::parse(line).value("method","")!="initialized")return 2;
    if(!std::getline(std::cin,line) || Json::parse(line).value("method","")!="account/rateLimits/read")return 3;
    Sleep(200);
    const auto now=_time64(nullptr);
    std::cout<<Json{{"id",2},{"result",{{"rateLimits",{
        {"primary",{{"windowDurationMins",300},{"usedPercent",12},{"resetsAt",now+4*3600+1830}}},
        {"secondary",{{"windowDurationMins",10080},{"usedPercent",24},{"resetsAt",now+45*3600+1800}}}
    }}}}}.dump()<<std::endl;
    return 0;
}

struct TestProfile {
    std::filesystem::path directory;
    ~TestProfile(){
        if(directory.empty())return;
        std::error_code ignored;
        std::filesystem::remove_all(directory,ignored);
    }
    void Create(){
        wchar_t temp[MAX_PATH]{},page[MAX_PATH]{},exe[MAX_PATH]{};
        const DWORD length=GetTempPathW(MAX_PATH,temp);
        assert(length>0 && length<MAX_PATH && GetTempFileNameW(temp,L"CQ",0,page));
        assert(DeleteFileW(page));
        directory=page;
        const auto config=directory/L"TrafficMonitor/CodexQuota.ini";
        std::filesystem::create_directories(config.parent_path());
        const auto exeLength=GetModuleFileNameW(nullptr,exe,MAX_PATH);
        assert(exeLength>0 && exeLength<MAX_PATH);
        assert(WritePrivateProfileStringW(L"CodexQuota",L"CodexPath",exe,config.c_str()));
        assert(WritePrivateProfileStringW(L"CodexQuota",L"AgyEnabled",L"0",config.c_str()));
        assert(SetEnvironmentVariableW(L"APPDATA",directory.c_str()));
        assert(SetEnvironmentVariableW(L"LOCALAPPDATA",directory.c_str()));
    }
};

static void TestPoll(ITMPlugin* plugin){
    plugin->DataRequired();
    bool ready=false;
    for(int i=0;i<200;++i){
        if(std::wstring(plugin->GetItem(0)->GetItemValueText())==L"88%"){ready=true;break;}
        Sleep(25);
    }
    assert(ready && std::wstring(plugin->GetItem(1)->GetItemValueText())==L"76%");
    assert(!plugin->GetItem(6));
    assert(std::wstring(plugin->GetItem(2)->GetItemValueText())==L"4h 30m");
    assert(std::wstring(plugin->GetItem(3)->GetItemValueText())==L"1d 21h");
    assert(std::wstring(plugin->GetItem(4)->GetItemValueText())==L"5h: 88%\n4h 30m");
    assert(std::wstring(plugin->GetItem(5)->GetItemValueText())==L"week: 76%\n1d 21h");
    const std::wstring tooltip=plugin->GetTooltipInfo();
    assert(tooltip==L"codex 5h: 88% (resets in 4h 30m)\ncodex week: 76% (resets in 1d 21h)");
    plugin->OnPluginCommand(0,nullptr,nullptr);
}

static void CheckRegisteredItems(ITMPlugin* p,int count){
    const wchar_t* names[]={L"5h额度",L"周额度",L"5h刷新时间",L"周额度刷新时间",L"5h两行块",L"周额度两行块"};
    const wchar_t* ids[]={L"quota_5h_remaining",L"quota_week_remaining",L"quota_5h_reset",L"quota_week_reset",L"quota_5h_block",L"quota_week_block"};
    const wchar_t* labels[]={L"5h: ",L"week: ",L"",L"",L"",L""};
    const wchar_t* samples[]={L"100%",L"100%",L"4h 59m",L"99d 23h",L"week: 100%",L"week: 100%"};
    const wchar_t* prefixes[]={L"",L"agy 使用较多 ",L"agy Gemini ",L"agy Claude/GPT "};
    const wchar_t* idPrefixes[]={L"codex_",L"agy_",L"agy_gemini_",L"agy_claude_gpt_"};
    for(int n=0;n<count;++n){
        auto item=p->GetItem(n);const int kind=n%6;const int view=n/6;
        assert(item && item->GetItemName()==std::wstring(prefixes[view])+names[kind]);
        assert(item->GetItemId()==std::wstring(idPrefixes[view])+ids[kind]);
        assert(item->GetItemLableText()==std::wstring(labels[kind]));
        assert(item->GetItemValueSampleText()==std::wstring(samples[kind]));
        if(kind==2 || kind==3)assert(item->GetItemWidth()<p->GetItem(0)->GetItemWidth());
        assert(item->IsCustomDraw() && item->IsDoubleLineExclusive()==(kind>=4));
    }
    assert(!p->GetItem(count));
}

int wmain(int argc,wchar_t** argv){
    if(argc<2)return 2;
    if(std::wstring_view(argv[1])==L"-p"){
        if(argc!=5 || std::wstring_view(argv[2])!=L"/usage" || std::wstring_view(argv[3])!=L"--output-format" ||
            std::wstring_view(argv[4])!=L"json")return 2;
        std::cerr<<"mock-private-stderr";
        auto sample=AgyFixture();sample["response"]="mock-private-stdout";
        std::cout<<sample.dump();
        return 0;
    }
    if(std::wstring_view(argv[1])==L"app-server")return MockAppServer();
    std::mt19937 random(42);
    for(unsigned seconds:{5u,17u,300u,1800u}){
        const auto base=seconds*1000;
        assert(PollDelayMs(seconds,false,random)==base);
        bool varied=false;
        for(int i=0;i<200;++i){
            const auto delay=PollDelayMs(seconds,true,random);
            assert(delay>=5000 && delay<=1800000 && delay>=base-base/10 && delay<=base+base/10);
            if(delay!=base)varied=true;
        }
        assert(varied);
    }
    auto errorSummary=RpcErrorSummary(Json{{"code",-32000},{"message","401 auth token secret-test-value"}});
    assert(errorSummary["rpc_code"]==-32000 && errorSummary.dump().find("secret-test-value")==std::string::npos);
    assert(errorSummary["error_tags"].size()==3);
    AgyParsing();
    TooltipFormatting();

    Window w{true,76,1900000000};assert(Percent(w,false)==L"76%" && Percent(w,true)==L"24%");
    w.remaining=76.8;assert(Percent(w,false)==L"76%");
    w.remaining=20;assert(QuotaAlert(w,true)==Alert::Normal);
    w.remaining=19.9;assert(QuotaAlert(w,true)==Alert::Warning);
    w.remaining=10;assert(QuotaAlert(w,true)==Alert::Warning);
    w.remaining=9.9;assert(QuotaAlert(w,true)==Alert::Critical);
    w.remaining=0.1;assert(QuotaAlert(w,true)==Alert::Critical);
    w.remaining=0;assert(QuotaAlert(w,true)==Alert::Critical);
    assert(QuotaAlert(w,false)==Alert::Normal);w.available=false;assert(QuotaAlert(w,true)==Alert::Normal);
    auto warning=DisplayFrame{};warning.alert=Alert::Warning;assert(FrameText(warning)==RGB(255,255,255));
    warning.alert=Alert::Critical;assert(FrameText(warning)==RGB(255,255,255));

    for(bool weekly:{false,true}){
        assert(Countdown(0,100,weekly)==L"N/A");
        assert(Countdown(100,100,weekly)==(weekly?L"0d 0h":L"0h 00m"));
        assert(Countdown(99,100,weekly)==(weekly?L"0d 0h":L"0h 00m"));
        assert(Countdown(3699,100,weekly)==(weekly?L"0d 0h":L"0h 59m"));
        assert(Countdown(3700,100,weekly)==(weekly?L"0d 1h":L"1h 00m"));
    }
    assert(Countdown(100+7*60,100,false)==L"0h 07m");
    assert(Countdown(100+86400+23*3600,100,true)==L"1d 23h");
    assert(Countdown(100+7*86400,100,true)==L"7d 0h");
    auto window=[](double used,int mins){return Json{{"usedPercent",used},{"windowDurationMins",mins},{"resetsAt",1900000000}};};
    Json j={{"rateLimits",{{"primary",window(20,300)},{"secondary",window(73,10080)}}}};auto q=ParseQuota(j);assert(q.windows[0].remaining==80 && q.windows[1].remaining==27);
    j["rateLimitsByLimitId"]={{"codex",{{"primary",window(21,10080)},{"secondary",nullptr}}}};q=ParseQuota(j);assert(!q.windows[0].available && q.windows[1].remaining==79);
    j["rateLimitsByLimitId"]={{"other",{{"primary",window(10,300)}}}};bool rejected=false;try{ParseQuota(j);}catch(...){rejected=true;}assert(rejected);
    TestProfile profile;
    if(argc==2){
        profile.Create();
    }
    if(argc>2 && std::wstring(argv[2])==L"--settings"){
        assert(argc==4);SetEnvironmentVariableW(L"APPDATA",argv[3]);SetEnvironmentVariableW(L"LOCALAPPDATA",argv[3]);
    }
    auto dll=LoadLibraryW(argv[1]);if(!dll){std::cerr<<"LoadLibrary failed "<<GetLastError()<<std::endl;return 3;}auto entry=reinterpret_cast<ITMPlugin*(*)()>(GetProcAddress(dll,"TMPluginGetInstance"));assert(entry);auto p=entry();assert(p==entry() && !p->GetItem(-1) && !p->GetItem(24));
    if(argc==3 && std::wstring_view(argv[2])==L"--live-agy"){
        assert(p->GetItem(19));
        p->DataRequired();
        for(int i=0;i<330 && std::wstring(p->GetItem(12)->GetItemValueText())==L"...";++i)Sleep(200);
        for(int n:{12,13,18,19}){
            std::wstring value=p->GetItem(n)->GetItemValueText();
            if(value.empty() || value.back()!=L'%'){Print(value);return 7;}
        }
        std::cout<<"PASS: live CLI returned four quota percentages through the DLL\n";
        FreeLibrary(dll);return 0;
    }
    int registeredCount=p->GetItem(6)?ItemCount:ItemsPerView;
    if(argc==2)assert(registeredCount==ItemsPerView);
    CheckRegisteredItems(p,registeredCount);
    assert(std::wstring(p->GetInfo(ITMPlugin::TMI_VERSION))==L"1.9.0");
    assert(p->GetCommandCount()==4);
    assert(std::wstring(p->GetCommandName(0))==L"立即刷新额度");
    assert(std::wstring(p->GetCommandName(1))==L"打开诊断日志");
    assert(std::wstring(p->GetCommandName(2))==L"切换 Codex 账号...");
    assert(std::wstring(p->GetCommandName(3))==L"切换 agy 账号...");
    if(argc>2 && std::wstring(argv[2])==L"--settings")Settings(p);
    else if(argc>2 && (std::wstring(argv[2])==L"--live" || std::wstring(argv[2])==L"--live-switch")){
        bool ready=false;for(int i=0;i<200;++i){p->DataRequired();if(std::wstring(p->GetItem(0)->GetItemValueText())!=L"..." && std::wstring(p->GetItem(1)->GetItemValueText())!=L"..."){ready=true;break;}Sleep(250);}assert(ready);
        std::wstring tooltip=p->GetTooltipInfo();assert(tooltip.find(L"codex 5h: ")==0 || tooltip.find(L"▶ codex [")!=std::wstring::npos || tooltip.find(L"codex [")==0);assert(tooltip.find(L"week: ")!=std::wstring::npos || tooltip.find(L"month: ")!=std::wstring::npos);assert(tooltip.find(L"account/")==std::wstring::npos);
        for(int n=0;n<6;++n)Print(std::wstring(p->GetItem(n)->GetItemName())+L" = "+p->GetItem(n)->GetItemValueText());
        assert(std::wstring(p->GetItem(0)->GetItemValueText())!=L"ERR");for(int n=0;n<2;++n)assert(std::wstring(p->GetItem(n)->GetItemValueText()).find(L'.')==std::wstring::npos);Print(p->GetTooltipInfo());
        if(std::wstring(argv[2])==L"--live-switch"){
            int remaining=std::stoi(p->GetItem(1)->GetItemValueText());Settings(p);
            int used=std::stoi(p->GetItem(1)->GetItemValueText());assert(remaining+used==100);
            Print(L"After switch: "+std::wstring(p->GetItem(5)->GetItemValueText()));
            Print(p->GetTooltipInfo());
        }
        auto weekBlock=std::wstring(p->GetItem(5)->GetItemValueText());assert(weekBlock==L"week: "+std::wstring(p->GetItem(1)->GetItemValueText())+L"\n"+p->GetItem(3)->GetItemValueText());
    }
    Render(p,argc>3 && std::wstring(argv[2])==L"--live"?argv[3]:nullptr);
    if(argc==2)TestPoll(p);
    assert(FreeLibrary(dll));std::cout<<"PASS: 24 ABI items, names and IDs, version, load/unload, Codex mapping, countdown, block clipping at 18/28/40/60px\n";
    if(argc==2){
        for(int i=0;i<200 && GetModuleHandleW(L"CodexQuota.dll");++i)Sleep(25);
        assert(!GetModuleHandleW(L"CodexQuota.dll"));
        std::ifstream log(profile.directory/L"TrafficMonitor/CodexQuota.log");
        std::string line;
        bool queried=false;
        while(std::getline(log,line)){
            assert(line.find("agy_query_start")==std::string::npos);
            if(line.find("query_success")!=std::string::npos)queried=true;
        }
        assert(queried);
        // Re-enumerate after a fresh load, as the host does on restart.
        auto config=profile.directory/L"TrafficMonitor/CodexQuota.ini";
        for(const wchar_t* setting:{L"1",static_cast<const wchar_t*>(nullptr)}){
            assert(WritePrivateProfileStringW(L"CodexQuota",L"AgyEnabled",setting,config.c_str()));
            dll=LoadLibraryW(argv[1]);assert(dll);
            entry=reinterpret_cast<ITMPlugin*(*)()>(GetProcAddress(dll,"TMPluginGetInstance"));assert(entry);
            p=entry();
            CheckRegisteredItems(p,setting?ItemCount:ItemsPerView);
            if(setting){
                Render(p,nullptr);
                auto mock=profile.directory/L"agy/bin/agy.exe";
                std::filesystem::create_directories(mock.parent_path());
                std::filesystem::copy_file(std::filesystem::absolute(argv[0]),mock);
                p->DataRequired();
                for(int i=0;i<1200 && std::wstring(p->GetItem(12)->GetItemValueText())==L"...";++i)Sleep(25);
                for(auto [id,value]:{std::pair{12,L"50%"},{13,L"72%"},{18,L"100%"},{19,L"4%"},{20,L"—"},{6,L"50%"},{7,L"4%"}})
                    assert(std::wstring(p->GetItem(id)->GetItemValueText())==value);
                std::ifstream diagnostics(profile.directory/L"TrafficMonitor/CodexQuota.log");
                std::string contents((std::istreambuf_iterator<char>(diagnostics)),{});
                assert(contents.find("mock-private")==contents.npos);

                // Verify isolated agy profile selection, tooltip header, and privacy in logs.
                auto profilesRoot=profile.directory/L"AgyProfilesTest";
                assert(SetEnvironmentVariableW(L"CODEXQUOTA_AGY_PROFILES_ROOT",profilesRoot.c_str()));
                std::wstring err;
                auto created=agy::CreateProfile(L"WorkSecretName",err);
                assert(created && err.empty());
                assert(agy::SaveActiveProfileId(config,created->id));
                assert(FreeLibrary(dll));
                for(int i=0;i<200 && GetModuleHandleW(L"CodexQuota.dll");++i)Sleep(25);
                assert(!GetModuleHandleW(L"CodexQuota.dll"));
                dll=LoadLibraryW(argv[1]);assert(dll);
                entry=reinterpret_cast<ITMPlugin*(*)()>(GetProcAddress(dll,"TMPluginGetInstance"));assert(entry);
                p=entry();
                p->DataRequired();
                for(int i=0;i<1200 && std::wstring(p->GetItem(12)->GetItemValueText())==L"...";++i)Sleep(25);
                assert(std::wstring(p->GetItem(12)->GetItemValueText())==L"50%");
                std::wstring tip=p->GetTooltipInfo();
                assert(tip.find(L"\nagy 账号: WorkSecretName\nagy Gemini 5h: ")!=std::wstring::npos);
                std::ifstream diagnostics2(profile.directory/L"TrafficMonitor/CodexQuota.log");
                std::string contents2((std::istreambuf_iterator<char>(diagnostics2)),{});
                assert(contents2.find("WorkSecretName")==contents2.npos);
                assert(agy::SaveActiveProfileId(config,L""));
                assert(SetEnvironmentVariableW(L"CODEXQUOTA_AGY_PROFILES_ROOT",nullptr));
            }
            assert(FreeLibrary(dll));
            for(int i=0;i<200 && GetModuleHandleW(L"CodexQuota.dll");++i)Sleep(25);
            assert(!GetModuleHandleW(L"CodexQuota.dll"));
        }
        std::cout<<"PASS: registered 6 items when disabled or unset, 24 when enabled\n";
        std::cout<<"PASS: offline Codex RPC worker, agy disabled, unload during a poll\n";

        // Verify standalone .codex/packages/standalone/{releases,current} fallback when CodexPath is blank.
        assert(WritePrivateProfileStringW(L"CodexQuota",L"CodexPath",L"",config.c_str()));
        assert(SetEnvironmentVariableW(L"PATH",L""));
        assert(SetEnvironmentVariableW(L"CODEX_HOME",nullptr));
        assert(SetEnvironmentVariableW(L"USERPROFILE",profile.directory.c_str()));
        auto oldRel=profile.directory/L".codex/packages/standalone/releases/0.99.0-x86_64-pc-windows-msvc/bin/codex.exe";
        auto newRel=profile.directory/L".codex/packages/standalone/releases/0.172.0-x86_64-pc-windows-msvc/bin/codex.exe";
        std::filesystem::create_directories(oldRel.parent_path());
        std::filesystem::create_directories(newRel.parent_path());
        {std::ofstream bad(oldRel);bad<<"not-an-exe";}
        std::filesystem::copy_file(std::filesystem::absolute(argv[0]),newRel);
        dll=LoadLibraryW(argv[1]);assert(dll);
        entry=reinterpret_cast<ITMPlugin*(*)()>(GetProcAddress(dll,"TMPluginGetInstance"));assert(entry);
        TestPoll(entry());
        assert(FreeLibrary(dll));
        for(int i=0;i<200 && GetModuleHandleW(L"CodexQuota.dll");++i)Sleep(25);
        assert(!GetModuleHandleW(L"CodexQuota.dll"));

        auto curExe=profile.directory/L".codex/packages/standalone/current/bin/codex.exe";
        std::filesystem::create_directories(curExe.parent_path());
        std::filesystem::copy_file(std::filesystem::absolute(argv[0]),curExe);
        std::filesystem::remove(newRel);
        dll=LoadLibraryW(argv[1]);assert(dll);
        entry=reinterpret_cast<ITMPlugin*(*)()>(GetProcAddress(dll,"TMPluginGetInstance"));assert(entry);
        TestPoll(entry());
        assert(FreeLibrary(dll));
        for(int i=0;i<200 && GetModuleHandleW(L"CodexQuota.dll");++i)Sleep(25);
        assert(!GetModuleHandleW(L"CodexQuota.dll"));
        std::cout<<"PASS: standalone .codex/packages/standalone releases and current auto-discovery\n";
    }
    return 0;
}
