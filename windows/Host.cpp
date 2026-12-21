// TriLink native host. The only external process launched for a phone session is adb.
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <wincrypt.h>
#include <bcrypt.h>
#include <shellapi.h>
#include <shlobj.h>
#include <psapi.h>
#include <roapi.h>
#include <winrt/Windows.Data.Json.h>
#include <winrt/Windows.Foundation.Collections.h>
#include "Host.h"
#include "NativeAudio.h"
#include "NativeVideo.h"
#include <mutex>
#include <condition_variable>
#include <deque>
#include <map>
#include <array>
#include <set>
#include <atomic>
#include <fstream>
#include <functional>
#include <thread>
#include <algorithm>
#include <filesystem>
#include <chrono>
#include <charconv>
#include <sstream>
#include <optional>
#include <cmath>
#include <utility>
#include <string_view>
#pragma comment(lib,"WindowsApp.lib")
#pragma comment(lib,"ws2_32.lib")
#pragma comment(lib,"Crypt32.lib")
#pragma comment(lib,"Bcrypt.lib")
#pragma comment(lib,"Shell32.lib")
#pragma comment(lib,"Ole32.lib")
#pragma comment(lib,"Psapi.lib")
using namespace std;
namespace fs=std::filesystem;
namespace {
using namespace winrt::Windows::Data::Json;
using Obj=JsonObject;
using Val=JsonValue;
using Str=std::string;
using Bytes=std::vector<uint8_t>;
constexpr int port=18765;
const Str address="127.0.0.1:18765", origin="http://"+address;
constexpr char version[]="0.14.1";
using Lock=std::lock_guard<std::mutex>;
struct Error { wstring text; Str issue; };
struct Interrupt {};
[[noreturn]] void fail(const wchar_t* msg,Str issue={}){throw Error{msg,move(issue)};}
uint64_t now(){return GetTickCount64();}
wstring wide(const Str& v){return wstring(winrt::to_hstring(v));}
Str str(const wstring& v){return winrt::to_string(v);}
Str json(const Obj& o){return winrt::to_string(o.Stringify());}
Obj parse(const Str& v){
    if(v.find('\0')!=Str::npos) throw Interrupt{};
    return Obj::Parse(winrt::to_hstring(v));
}
void put(Obj& o,const wchar_t* k,const Str& x){o.SetNamedValue(k,Val::CreateStringValue(winrt::to_hstring(x)));}
void put(Obj& o,const wchar_t* k,const char* x){put(o,k,Str(x));}
void put(Obj& o,const wchar_t* k,const wstring& x){o.SetNamedValue(k,Val::CreateStringValue(x));}
void put(Obj& o,const wchar_t* k,const wchar_t* x){put(o,k,wstring(x));}
void put(Obj& o,const wchar_t* k,const Obj& x){o.SetNamedValue(k,x);}
void put(Obj& o,const wchar_t* k,bool x){o.SetNamedValue(k,Val::CreateBooleanValue(x));}
template<typename T,enable_if_t<is_arithmetic_v<T>,int> =0>
void put(Obj& o,const wchar_t* k,T x){o.SetNamedValue(k,Val::CreateNumberValue(double(x)));}
Str field(const Obj& o,const wchar_t* k){return winrt::to_string(o.GetNamedString(k,L""));}
bool flag(const Obj& o,const wchar_t* k,bool fallback=false){return o.GetNamedBoolean(k,fallback);}
int number(const Obj& o,const wchar_t* k,int def=0,int hi=INT_MAX){
    double n=o.GetNamedNumber(k,-1);return n>=0&&n<=hi&&floor(n)==n?int(n):def;
}
// Accessed under the session lock. A phone heartbeat may already be in flight
// when a newer keyboard or slider request is submitted.
struct PlaybackVolume {
    bool precise=false,waiting=false,refused=false;
    int serial=0,pending=0;
    uint64_t deadline=0;
    void reset(View& view){
        view.systemVolume=-1;view.speakerMuted=view.volumeLinked=precise=false;
        pending=0;waiting=refused=false;
    }
    bool report(View& view,const Obj& message,uint64_t tick){
        int n=number(message,L"systemVolume",-1,100);
        if(n<0)return false;
        int ack=number(message,L"volumeAck",-1);
        bool supported=ack>=0&&message.HasKey(L"speakerMuted")&&
            message.GetNamedValue(L"speakerMuted").ValueType()==JsonValueType::Boolean;
        if(precise&&!supported)return false;
        if(pending&&ack!=pending&&tick<deadline)return false;
        bool mute=supported&&flag(message,L"speakerMuted");
        if(waiting){
            if(!pending)return false;
            refused=ack!=pending||(!mute&&(view.speakerMuted||n>view.systemVolume));
            if(refused){pending=0;return false;}
            waiting=false;
        }
        pending=0;
        if(supported==precise&&n==view.systemVolume&&mute==view.speakerMuted)return false;
        precise=supported;view.systemVolume=n;view.speakerMuted=mute;
        return true;
    }
    int submit(View& view,int n,bool mute,uint64_t tick,bool opening=false){
        waiting=precise&&(waiting||opening||mute||view.speakerMuted);
        refused=false;
        view.systemVolume=n;view.speakerMuted=mute;
        if(!precise)return 0;
        serial=serial==INT_MAX?1:serial+1;
        deadline=tick+3000;
        return pending=serial;
    }
    static bool keys(const View& s){
        return s.phase=="active"&&s.native&&s.live&&s.volumeLinked&&s.opt.speaker&&
               !s.blocked&&s.opt.route=="phone"&&s.route=="phone"&&s.systemVolume>=0;
    }
    static bool key(UINT code,int& n,bool& mute){
        if(code==VK_VOLUME_MUTE){mute=!mute;return true;}
        if(code!=VK_VOLUME_UP&&code!=VK_VOLUME_DOWN)return false;
        n=clamp(n+(code==VK_VOLUME_UP?2:-2),0,100);mute=false;return true;
    }
};
Str b64(const uint8_t* bytes,size_t n,bool url=false){
    DWORD len=0,flags=CRYPT_STRING_BASE64|CRYPT_STRING_NOCRLF;
    if(!n||n>8*1024*1024)return {};
    if(!CryptBinaryToStringA(bytes,DWORD(n),flags,nullptr,&len)) throw Interrupt{};
    Str result(len,0);
    if(!CryptBinaryToStringA(bytes,DWORD(n),flags,result.data(),&len)) throw Interrupt{};
    result.resize(len);
    if(url){
        replace(result.begin(),result.end(),'+','-');replace(result.begin(),result.end(),'/','_');
        while(!result.empty()&&result.back()=='=')result.pop_back();
    }
    return result;
}
Str encode(const Str& v){return b64((const uint8_t*)v.data(),v.size(),true);}
Str decode(Str v){
    if(v.empty()||v.size()>8192)return {};
    replace(v.begin(),v.end(),'-','+');replace(v.begin(),v.end(),'_','/');
    while(v.size()%4)v+='=';
    DWORD len=DWORD(v.size());Str out(len,0);
    if(!CryptStringToBinaryA(v.c_str(),len,CRYPT_STRING_BASE64,(BYTE*)out.data(),&len,nullptr,nullptr))return {};
    out.resize(len);return out;
}
void randomBytes(void* p,ULONG n){if(BCryptGenRandom(nullptr,(PUCHAR)p,n,BCRYPT_USE_SYSTEM_PREFERRED_RNG)<0)throw Interrupt{};}
Str token(){uint8_t data[24];randomBytes(data,sizeof data);return b64(data,sizeof data,true);}
wstring pin(){
    ULONG n; do {randomBytes(&n,sizeof n);}while(n>=4294000000UL);
    return to_wstring(1000000+n%1000000).substr(1);
}
bool match(const Str& a,const Str& b){
    if(a.empty()||a.size()!=b.size())return false;
    volatile int diff=0;for(size_t i=0;i<a.size();++i)diff|=a[i]^b[i];return !diff;
}
Bytes hash(BCRYPT_ALG_HANDLE algo,const void* data,size_t n,ULONG length){
    Bytes out(length);if(BCryptHash(algo,nullptr,0,(PUCHAR)data,ULONG(n),out.data(),length)<0)throw Interrupt{};
    return out;
}
fs::path root(){
    wchar_t buf[32768];DWORD n=GetModuleFileNameW(nullptr,buf,32768);
    if(!n||n>=32768)throw Interrupt{};
    return fs::path(buf).parent_path();
}
Str readfile(const fs::path& f,size_t limit){
    ifstream in(f,ios::binary|ios::ate);auto bytes=in.tellg();
    if(!in||bytes<0||uint64_t(bytes)>limit) return {};
    Str s(size_t(bytes),0);in.seekg(0);if(!in.read(s.data(),bytes))return {};return s;
}
struct Handle {
    HANDLE h=nullptr;
    ~Handle(){if(h&&h!=INVALID_HANDLE_VALUE)CloseHandle(h);}
    void close(){if(h)CloseHandle(exchange(h,nullptr));}
    Handle()=default;explicit Handle(HANDLE v):h(v){}
    Handle(const Handle&)=delete;
};
fs::path locateAdb(){
    auto installed=[](const fs::path& dir){
        if(!dir.is_absolute()||dir.native().rfind(L"\\\\",0)==0)return false;
        auto root=dir.root_path();
        if(GetDriveTypeW(root.c_str())!=DRIVE_FIXED)return false;
        error_code ec;
        // Do not follow directory junctions or file links during automatic discovery.
        auto part=root;
        for(const auto& name:dir.relative_path()){
            part/=name;
            const DWORD flags=GetFileAttributesW(part.c_str());
            if(flags==INVALID_FILE_ATTRIBUTES||flags&FILE_ATTRIBUTE_REPARSE_POINT)return false;
        }
        for(auto f:{L"adb.exe",L"AdbWinApi.dll",L"AdbWinUsbApi.dll"}){
            const auto file=dir/f;
            if((GetFileAttributesW(file.c_str())&FILE_ATTRIBUTE_REPARSE_POINT)||
               !fs::is_regular_file(file,ec)||ec||!fs::file_size(file,ec)||ec)return false;
        }
        DWORD kind=0;
        return GetBinaryTypeW((dir/L"adb.exe").c_str(),&kind)&&(kind==SCS_32BIT_BINARY||kind==SCS_64BIT_BINARY);
    };
    auto variable=[](const wchar_t* name)->wstring{
        wchar_t buf[32768];DWORD n=GetEnvironmentVariableW(name,buf,size(buf));
        return n&&n<size(buf)?wstring(buf,n):wstring();
    };
    // Only use explicit local SDK roots, the standard Android SDK path, or a
    // platform-tools installation on PATH. Never launch adb from the current directory.
    vector<fs::path> paths;
    for(auto key:{L"ANDROID_HOME",L"ANDROID_SDK_ROOT"}){
        auto value=variable(key);
        if(!value.empty())paths.push_back(fs::path(value)/L"platform-tools");
    }
    PWSTR localData=nullptr;
    if(SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData,0,nullptr,&localData))){
        paths.push_back(fs::path(localData)/L"Android"/L"Sdk"/L"platform-tools");
        CoTaskMemFree(localData);
    }
    wistringstream path(variable(L"PATH"));wstring entry;
    while(getline(path,entry,L';')){
        if(entry.size()>2&&entry.front()==L'"'&&entry.back()==L'"')entry=entry.substr(1,entry.size()-2);
        auto dir=fs::path(entry).lexically_normal();if(!dir.has_filename())dir=dir.parent_path();
        if(_wcsicmp(dir.filename().c_str(),L"platform-tools")==0)paths.push_back(dir);
    }
    paths.push_back(root()/L"app"/L"tools");
    for(const auto& dir:paths)if(installed(dir))return dir/L"adb.exe";
    return {};
}
struct Usb {
    fs::path exe;
    Str serial;
    bool owned=false;
    atomic<bool> cancel{false};
    Str run(const Str& args,bool useDevice=true,bool cleanup=false){
        if(exe.empty())exe=locateAdb();
        if(exe.empty())fail(L"未找到可用的 ADB，请按配置指引放入官方平台工具。","adb");
        if(!cleanup&&cancel)throw Interrupt{};
        wstring cmd=L"\""+exe.wstring()+L"\" "+wide((useDevice?"-s "+serial+" ":"")+args);
        SECURITY_ATTRIBUTES sa{sizeof(sa),nullptr,TRUE};Handle rd,wr;
        if(!CreatePipe(&rd.h,&wr.h,&sa,0)||!SetHandleInformation(rd.h,HANDLE_FLAG_INHERIT,0))throw Interrupt{};
        Handle nullfile(CreateFileW(L"NUL",GENERIC_READ|GENERIC_WRITE,FILE_SHARE_READ|FILE_SHARE_WRITE,&sa,OPEN_EXISTING,0,nullptr));
        STARTUPINFOW si{sizeof(si)};si.dwFlags=STARTF_USESTDHANDLES;
        si.hStdOutput=wr.h;si.hStdError=nullfile.h;si.hStdInput=nullfile.h;
        PROCESS_INFORMATION pi{};
        if(!CreateProcessW(exe.c_str(),cmd.data(),nullptr,nullptr,TRUE,CREATE_NO_WINDOW,nullptr,exe.parent_path().c_str(),&si,&pi))
            fail(L"无法启动 ADB，请检查平台工具是否齐全。","adb");
        Handle proc(pi.hProcess),thread(pi.hThread);wr.close();
        const auto deadline=now()+(cleanup?2500:12000);
        Str s;DWORD status=1;
        for(;;){
            DWORD count=0;char buf[4096];
            if(PeekNamedPipe(rd.h,nullptr,0,nullptr,&count,nullptr)&&count){
                DWORD n=0;if(ReadFile(rd.h,buf,min(count,DWORD(sizeof(buf))),&n,nullptr))s.append(buf,n);
            } else if(WaitForSingleObject(proc.h,25)==WAIT_OBJECT_0){
                if(PeekNamedPipe(rd.h,nullptr,0,nullptr,&count,nullptr)&&count)continue;
                GetExitCodeProcess(proc.h,&status);break;
            }
            if(now()>deadline||s.size()>65536||(!cleanup&&cancel&&args.rfind("reverse",0)!=0)){
                TerminateProcess(proc.h,1);WaitForSingleObject(proc.h,500);break;
            }
        }
        if(status)fail(L"USB 操作未完成，请解锁手机并检查调试授权。","usb");
        return s;
    }
    static Str selectUsb(const Str& listing,const Str& pinned){
        istringstream list(listing);Str line,one;int count=0;
        bool unauthorized=false,offline=false;
        while(getline(list,line)){
            istringstream row(line);Str id,status;
            if(!(row>>id>>status)||id.size()>128||id.starts_with("emulator-")||
               id.find("_adb-tls-")!=Str::npos||id.starts_with("-")||
               id.find_first_not_of("0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ._-")!=Str::npos||
               (!pinned.empty()&&pinned!=id))continue;
            if(status=="unauthorized")unauthorized=true;
            else if(status=="offline")offline=true;
            else if(status=="device"){one=id;++count;}
        }
        if(count>1)fail(L"检测到多台已授权的手机。只保留要使用的那一台，再重新检测。","multiple");
        if(count==1)return one;
        if(unauthorized)fail(L"手机还未授权。请解锁并核对 USB 调试提示，确认是你的电脑后再允许。","unauthorized");
        if(offline)fail(L"手机处于离线状态。请解锁，重新插拔 USB 数据线再试。","offline");
        fail(L"未检测到 USB 手机。请用数据线连接，解锁后在开发者选项中开启 USB 调试。","usb");
    }
    void selectDevice(bool newRequest=false,bool pathChecked=false){
        if(newRequest&&!pathChecked){
            auto path=locateAdb();
            if(path.empty())fail(L"未找到 ADB，请检查官方平台工具。","adb");
            if(owned&&path!=exe)fail(L"平台工具已变更。请退出后重新打开 TriLink。","adb");
            exe=path;
        }
        auto one=selectUsb(run("devices",false),newRequest?Str{}:serial);
        if(one!=serial)release();
        serial=one;
    }
    static bool installedApk(const Str& listing){
        istringstream lines(listing);Str row;
        while(lines>>row)if(row=="package:io.trilink.usb")return true;
        return false;
    }
    void checkApk(){
        // Query only this package, under the current Android user. Disabled apps
        // and packages installed in a different profile cannot handle the intent.
        auto result=run("shell pm list packages --user current -e io.trilink.usb");
        if(result.find("Error:")!=Str::npos||result.find("Exception")!=Str::npos)
            fail(L"无法查询手机应用，请解锁并确认 USB 调试授权。","usb");
        if(!installedApk(result))
            fail(L"未检测到可用的手机端。请安装或启用随附的 TriLink.apk，也可使用手机网页版。","apk");
    }
    bool mapped(){
        istringstream list(run("reverse --list",true,true));Str line;
        while(getline(list,line)){
            Str id,a,b;istringstream in(line);
            if(in>>id>>a>>b&&a=="tcp:18765"&&b==a)return true;
        }
        return false;
    }
    void mapPort(){
        if(owned&&mapped())return;
        run("reverse --no-rebind tcp:18765 tcp:18765");owned=true;
    }
    void release() noexcept{
        if(!owned)return;
        try{if(mapped())run("reverse --remove tcp:18765",true,true);}catch(...){}
        owned=false;
    }
    Obj inspect(bool wake){
        try{
            auto query=[&](){
                Str r=run("shell am broadcast --user current --receiver-foreground -a io.trilink.usb.CAPABILITIES -n io.trilink.usb/.ConnectActivity\\$Capabilities");
                auto k=r.find("data=\"TL7");
                if(k==Str::npos)return Str{};
                k+=9;auto end=r.find('"',k);return end!=Str::npos?decode(r.substr(k,end-k)):Str{};
            };
            auto text=query();
            if(text.empty()&&wake){run("shell am start -W -n io.trilink.usb/.MainActivity");text=query();}
            if(!text.empty())return parse(text);
        }catch(...){}
        return Obj{};
    }
    void launch(bool native,const Str& config){
        mapPort();
        Str out=run(native?"shell am start -W --activity-clear-top -n io.trilink.usb/.ConnectActivity --es config "+config:
            "shell am start -a android.intent.action.VIEW -d "+config);
        if(out.find("Error:")!=Str::npos||out.find("timeout")!=Str::npos)
            fail(L"无法打开手机端，请检查手机锁屏和应用状态。");
    }
};
struct Mode { const char* key;int w,h,fps,bps; };
const Mode options[]={{"720",1280,720,30,6000000},{"1080",1920,1080,30,12000000},
    {"ultra",1920,1080,30,20000000},{"hd60",1280,720,60,12000000},
    {"fhd60",1920,1080,60,24000000},{"uhd30",3840,2160,30,40000000}};
struct Caps {
    struct Row{int w,h,fps,bps;};
    vector<Row> lens[2];
    bool extra=false,known=false,out48=true,in48=true;
    wstring description;
    explicit Caps(const Obj& c){
        try{
            if(!c.HasKey(L"out48")||!c.HasKey(L"in48"))return;
            extra=number(c,L"modesV")==1;
            for(int f=0;f<2;f++){
                auto rows=c.GetNamedArray(f?L"user":L"environment");
                if(rows.Size()>32)throw Interrupt{};
                description+=f?L"\n前置镜头 · H.264\n":L"后置镜头 · H.264\n";
                for(auto v:rows){
                    auto a=v.GetArray();if(a.Size()!=4)throw Interrupt{};
                    auto num=[&](int i,int hi){double n=a.GetNumberAt(i);if(n<1||n>hi||floor(n)!=n)throw Interrupt{};return int(n);};
                    Row r{num(0,8192),num(1,8192),num(2,480),num(3,INT_MAX)};
                    lens[f].push_back(r);
                    if(r.w==3840||r.w==1920||r.w==1280&&r.h==720)
                        description+=to_wstring(r.w)+L" × "+to_wstring(r.h)+L"  ·  "+to_wstring(r.fps)+L" fps\n";
                }
                if(lens[f].empty())description+=L"没有可用的规格报告\n";
            }
            auto nums=[&](wstring key,wstring suffix){
                if(!c.HasKey(key))return wstring{};
                auto a=c.GetNamedArray(key);if(a.Size()>32)throw Interrupt{};
                wstring s;for(auto item:a){auto n=item.GetNumber();if(n>0&&n<=768000&&floor(n)==n)
                    s+=(s.empty()?L"":L" / ")+to_wstring(int(n));}
                return s.empty()?s:s+suffix+L"\n";
            };
            out48=c.GetNamedBoolean(L"out48");in48=c.GetNamedBoolean(L"in48");
            for(auto k:{wstring(L"out"),wstring(L"in")}){
                bool input=k==L"in";description+=input?L"\n内置麦克风\n":L"\n内置扬声器\n";
                auto s=nums(k,L" Hz")+nums(k+L"Channels",L" 声道")+nums(k+L"Bits",L" 位");
                description+=s.empty()?L"系统未列出完整规格\n":s;
                if(input?in48:out48)description+=input?L"可用 48 kHz · 16 位 · 单声道\n":L"可用 48 kHz · 16 位 · 双声道\n";
            }
            description+=L"\n实际帧率和音频输出以使用时为准。";
            known=true;
        }catch(...){description.clear();lens[0].clear();lens[1].clear();extra=false;in48=out48=true;}
    }
    bool ok(int side,const Mode& m,int fps) const {
        bool special=m.h>1080||m.fps>30;
        if(special&&(!extra||fps!=m.fps))return false;
        if(lens[side].empty())return !special;
        for(auto& r:lens[side])if(r.w==m.w&&r.h==m.h&&r.fps>=fps&&(!special||r.bps>=m.bps))return true;
        return false;
    }
    vector<Str> choices(int side)const{
        vector<Str> out{"auto"};for(auto& m:options)if(ok(side,m,m.fps))out.emplace_back(m.key);return out;
    }
    Mode choose(const Settings& opt)const{
        if(!opt.camera)return options[0];
        int side=opt.lens=="user";
        if(opt.quality=="auto"){
            if(!opt.eco&&!lens[side].empty()&&ok(side,options[1],30))return options[1];
            if(!opt.eco&&ok(side,options[0],30))return options[0];
            for(int i:{0,1})if(ok(side,options[i],15)){Mode m=options[i];m.fps=15;return m;}
        }
        for(auto m:options)if(opt.quality==m.key&&ok(side,m,opt.eco?15:m.fps)){
            if(opt.eco)m.fps=15;return m;
        }
        fail(L"镜头不支持所选档位，请重新检测规格或选择自动档。");
    }
};


Str lower(Str s){for(char& ch:s)if(ch>='A'&&ch<='Z')ch+=32;return s;}
struct Request {
    Str method,path,body;map<Str,Str> headers;
    Str get(const Str& k)const{auto it=headers.find(k);return it==headers.end()?"":it->second;}
};
struct Wire {
    SOCKET s;
    mutex sending;
    atomic<bool> closed{false};
    atomic<bool> holdSpeaker{false};
    atomic<unsigned> generation{0};
    array<uint8_t,8192> in{};
    size_t pos=0,end=0;
    explicit Wire(SOCKET sock):s(sock){}
    ~Wire(){closesocket(s);}
    void interrupt(){
        if(!closed.exchange(true))::shutdown(s,SD_BOTH);
    }
    void timeouts(int ms){
        DWORD readMs=ms,writeMs=700;
        setsockopt(s,SOL_SOCKET,SO_RCVTIMEO,(char*)&readMs,sizeof readMs);
        setsockopt(s,SOL_SOCKET,SO_SNDTIMEO,(char*)&writeMs,sizeof writeMs);
    }
    void read(void* out,size_t n,uint64_t deadline){
        auto p=(uint8_t*)out;
        while(n){
            if(closed||now()>=deadline)throw Interrupt{};
            if(pos==end){
                if(n>in.size()){
                    int r=::recv(s,(char*)p,int(n),0);if(r<=0)throw Interrupt{};
                    n-=r;p+=r;continue;
                }
                int r=::recv(s,(char*)in.data(),int(in.size()),0);
                if(r<=0)throw Interrupt{};
                pos=0;end=r;
            }
            size_t count=min(n,end-pos);
            memcpy(p,in.data()+pos,count);pos+=count;n-=count;p+=count;
        }
    }
    Request request(){
        Request r;uint64_t deadline=now()+3500;
        Str head;head.reserve(1200);
        while(head.size()<16384){
            char ch;read(&ch,1,deadline);if(!ch)throw Interrupt{};
            head+=ch;if(head.size()>=4&&head.compare(head.size()-4,4,"\r\n\r\n")==0)break;
        }
        if(head.size()>=16384)throw Interrupt{};
        istringstream lines(head);Str line,proto;
        getline(lines,line);istringstream first(line);
        Str extra;
        if(!(first>>r.method>>r.path>>proto)||proto!="HTTP/1.1"||(first>>extra)||r.path.size()>2000)throw Interrupt{};
        while(getline(lines,line)&&line!="\r"){
            if(line.empty()||line.back()!='\r')throw Interrupt{};line.pop_back();
            auto split=line.find(':');if(!split||split==Str::npos)throw Interrupt{};
            auto k=lower(line.substr(0,split)),v=line.substr(split+1);
            auto start=v.find_first_not_of(" \t");v=start==Str::npos?"":v.substr(start);
            if(k.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789-")!=Str::npos||
               k=="transfer-encoding"||!r.headers.emplace(k,v).second)throw Interrupt{};
        }
        auto len=r.get("content-length");if(r.headers.count("content-length")){
            unsigned size=0;auto res=from_chars(len.data(),len.data()+len.size(),size);
            if(res.ec!=errc{}||res.ptr!=len.data()+len.size()||size>4096||r.method!="POST")throw Interrupt{};
            r.body.resize(size);read(r.body.data(),size,deadline);
        }
        return r;
    }
    bool write(const void* pv,size_t size){
        auto data=(const char*)pv;Lock lock(sending);const auto deadline=now()+1000;
        while(size&&!closed&&now()<deadline){
            int n=::send(s,data,int(size),0);
            if(n<=0){interrupt();return false;}
            data+=n;size-=n;
        }
        if(size)interrupt();
        return !size;
    }
    bool sendFrame(int kind,string_view data){
        if(data.size()>2*1024*1024||(kind>=8&&data.size()>125))return false;
        Str bytes;bytes.reserve(data.size()+10);bytes+=char(128|kind);
        if(data.size()<126)bytes+=char(data.size());
        else if(data.size()<=65535){bytes+=char(126);bytes+=char(data.size()>>8);bytes+=char(data.size());}
        else{bytes+=char(127);for(int i=56;i>=0;i-=8)bytes+=char(uint64_t(data.size())>>i);}
        if(!data.empty())bytes.append(data.data(),data.size());
        return write(bytes.data(),bytes.size());
    }
    bool sendJson(const Obj& obj){return sendFrame(1,json(obj));}
    void finish(int code,const Str& reason){
        if(!closed){sendFrame(8,Str{char(code>>8),char(code)}+reason);interrupt();}
    }
    void respond(int status,const Str& content="",const Str& mime="application/json"){
        Str headers="HTTP/1.1 "+to_string(status)+(status==200?" OK":status==204?" No Content":" Error")+
            "\r\nConnection: close\r\nContent-Type: "+mime+"; charset=utf-8"+
            (status==204?Str{}:"\r\nContent-Length: "+to_string(content.size()))+
            "\r\nCache-Control: no-store\r\nX-Frame-Options: DENY\r\nX-Content-Type-Options: nosniff"
            "\r\nReferrer-Policy: no-referrer\r\nPermissions-Policy: camera=(self), microphone=(self), geolocation=()"
            "\r\nContent-Security-Policy: default-src 'self'; img-src 'self' data: blob:; connect-src 'self' ws://"+address+
            "; frame-ancestors 'none'; base-uri 'none'; object-src 'none'; form-action 'none'\r\n\r\n";
        if(write(headers.data(),headers.size())&&!content.empty())write(content.data(),content.size());
    }
    bool upgrade(const Request& req){
        auto key=req.get("sec-websocket-key");
        if(lower(req.get("upgrade"))!="websocket"||lower(req.get("connection")).find("upgrade")==Str::npos||
           req.get("sec-websocket-version")!="13"||key.size()!=24||decode(key).size()!=16)return false;
        key+="258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
        auto bytes=hash(BCRYPT_SHA1_ALG_HANDLE,key.data(),key.size(),20);
        Str response="HTTP/1.1 101 Switching Protocols\r\nConnection: Upgrade\r\nUpgrade: websocket\r\nSec-WebSocket-Accept: "+
                      b64(bytes.data(),bytes.size())+"\r\n\r\n";
        return write(response.data(),response.size());
    }
    int frame(Bytes& out,bool active,bool waiting=false){
        // The APK and browsers mask client frames. Cap the complete message before allocation.
        int type=0;out.clear();auto deadline=now()+(active?16000:4500);
        for(;;){
            uint8_t h[2];read(h,2,deadline);
            if((h[0]&112)||!(h[1]&128))throw Interrupt{};
            int op=h[0]&15;bool fin=(h[0]&128)!=0;
            uint64_t len=h[1]&127;
            if(op>=8&&(!fin||len>125))throw Interrupt{};
            if(len>=126){
                int count=len==126?2:8;len=0;
                while(count--){uint8_t octet;read(&octet,1,deadline);len=(len<<8)|octet;}
            }
            if(op<8){
                if(waiting)throw Interrupt{};
                if(op==0?!type:(type||op>2))throw Interrupt{};
                if(op)type=op;
                size_t cap=active&&type==2?3*1024*1024:4096;
                if(out.size()>cap||len>cap-out.size())throw Interrupt{};
            }
            uint8_t mask[4];read(mask,4,deadline);
            if(op>=8){
                Str data(size_t(len),0);if(len)read(data.data(),size_t(len),deadline);
                for(size_t i=0;i<len;i++)data[i]^=mask[i%4];
                if(op==8){sendFrame(8,data);return 8;}
                if(op==9)sendFrame(10,data);else if(op!=10)throw Interrupt{};
                if(waiting||(active&&!type))return op;
                continue;
            }
            size_t before=out.size();out.resize(before+size_t(len));
            if(len)read(out.data()+before,size_t(len),deadline);
            for(size_t i=0;i<len;i++)out[before+i]^=mask[i%4];
            if(fin)return type;
        }
    }
};
Obj channels(const Settings& cfg,bool hd){
    Obj o;put(o,L"speaker",cfg.speaker);put(o,L"mic",cfg.mic);put(o,L"camera",cfg.camera);put(o,L"hd",hd);return o;
}
bool sameChannels(const Obj& o,const Settings& cfg,bool hd,bool resume){
    for(auto key:{L"camera",L"speaker",L"mic",L"hd"})
        if(!o.HasKey(key)||o.GetNamedValue(key).ValueType()!=JsonValueType::Boolean)return false;
    bool cam=flag(o,L"camera"),mic=flag(o,L"mic"),spk=flag(o,L"speaker");
    return (cam||mic||spk)&&spk==cfg.speaker&&hd==flag(o,L"hd")&&(!cam||cfg.camera)&&(!mic||cfg.mic)&&
           (!resume||(cam==cfg.camera&&mic==cfg.mic));
}
bool validRoute(const Str& r,bool mic,bool cable){
    return r=="phone"||r=="pc"||r=="both"||(r=="system"&&cable&&!mic);
}
struct Stats{
    uint64_t start=now(),last=start,base=cpu(),prev=base;
    double recent=0,peak=0;
    static uint64_t cpu(){
        FILETIME a{},b{},c{},d{};GetProcessTimes(GetCurrentProcess(),&a,&b,&c,&d);
        auto t=[](FILETIME f){return (uint64_t(f.dwHighDateTime)<<32)|f.dwLowDateTime;};return t(c)+t(d);
    }
    Obj get(){
        Obj obj;auto t=now(),u=cpu();
        if(t>last+500){recent=(u-prev)/100.0/(t-last);prev=u;last=t;}
        PROCESS_MEMORY_COUNTERS c{};GetProcessMemoryInfo(GetCurrentProcess(),&c,sizeof c);
        double rss=c.WorkingSetSize/1048576.;peak=max(peak,rss);
        auto rnd=[](double x){return round(x*100)/100;};
        put(obj,L"cpu",rnd(recent));put(obj,L"machineCPU",round(recent*1000/max<DWORD>(1,GetActiveProcessorCount(ALL_PROCESSOR_GROUPS)))/1000);put(obj,L"avgCPU",rnd((u-base)/100.0/max<uint64_t>(1,t-start)));
        put(obj,L"rss",rnd(rss));put(obj,L"peakRSS",rnd(peak));put(obj,L"duration",int((t-start)/1000));return obj;
    }
};
struct Record{
    int micLevel=0,speakerLevel=0,underruns=0,overruns=0,lost=0,mobileDrops=0,played=0;
    uint64_t frames=0,drops=0,errors=0,speakerBlocks=0,micBlocks=0,videoBytes=0,videoPackets=0;
    bool previewOnly=false,paused=false,dim=false;
    wstring routeError;Str codec;
    int fps=0;
    Obj counters()const{
        Obj o;put(o,L"underruns",underruns);put(o,L"overruns",overruns);put(o,L"lostSamples",lost);
        put(o,L"mobileDrops",mobileDrops);put(o,L"played",played);put(o,L"frames",frames);put(o,L"drops",drops);
        put(o,L"videoBytes",videoBytes);put(o,L"videoPackets",videoPackets);put(o,L"errors",errors);put(o,L"speakerBlocks",speakerBlocks);put(o,L"micBlocks",micBlocks);
        put(o,L"sent",previewOnly?0:frames);put(o,L"fps",fps);return o;
    }
};
int level(const uint8_t* p,size_t n){
    int v=0;for(size_t i=0;i+1<n;i+=2){int16_t s;memcpy(&s,p+i,2);v=max(v,abs(int(s)));}return v*100/32768;
}
// Each raw PCM block stays one WebSocket message. Coalesce only socket writes.
struct Sender{
    Wire& wire;atomic<bool> batch;atomic<uint64_t> count{0};atomic<int> meter{0};
    array<uint8_t,3*1925> data{};size_t used=0;uint64_t last=0,nextMeter=0;unsigned prior=0;
    bool native=false,playing=false;
    bool endBurst(){
        if(!native||!exchange(playing,false))return true;
        meter=0;nextMeter=last=0;
        auto size=exchange(used,0);
        if(wire.closed)return false;
        // Do not release pre-mute data past the volume acknowledgement barrier.
        if(wire.holdSpeaker.load()||wire.generation.load()!=prior)size=0;
        // An incomplete batch always has room for a one-byte binary message.
        data[size]=0x82;data[size+1]=1;data[size+2]=5;
        if(!wire.write(data.data(),size+3))return false;
        count+=size/1925;
        return true;
    }
    bool emit(const uint8_t* p,size_t n){
        if(n!=1920||wire.closed)return false;
        if(wire.holdSpeaker.load()){used=0;meter=0;return endBurst();}
        playing=true;
        const auto stamp=now();if(stamp>=nextMeter){meter=level(p,n);nextMeter=stamp+100;}
        auto gen=wire.generation.load();if(stamp-last>90||gen!=prior){used=0;prior=gen;}
        auto ptr=data.data()+used;
        static const uint8_t head[]={130,126,7,129,5};
        memcpy(ptr,head,5);memcpy(ptr+5,p,n);used+=1925;
        static const uint8_t silence[1920]{};
        if(!batch||used==data.size()||stamp-last>=38||memcmp(p,silence,1920)==0){
            last=stamp;auto size=exchange(used,0);
            if(!wire.write(data.data(),size))return false;
            count+=size/1925;
        }
        return true;
    }
};
} // namespace


struct Host::Impl {
    HWND hwnd;
    mutex mu;
    condition_variable cv, images;
    uint64_t imageSeq=0, nextNativeFrame=0;
    unsigned webViewers=0, fastViewers=0;
    // Published JPEGs are never modified. Slow consumers only retain their current frame.
    shared_ptr<Bytes> latest;
    bool previewPosted=false; // guarded by mu
    atomic<bool> changePosted{false};

    deque<function<void()>> jobs;
    View v;
    PlaybackVolume playback;
    Stats stats;
    Record record;
    Str lastReport="{}",webKey=token(),webPhone=token(),key,proof,resume;
    Settings requested;
    Caps deviceCaps{Obj{}};
    Mode mode=options[0];
    bool nativeTicket=false,explicitStop=false,allowed=false,webEnabled=false,previewing=false;
    optional<bool> pendingMute;
    uint64_t retainNote=0,expires=0,requestId=0,retryAt=0,pingAt=0;
    shared_ptr<Wire> link;
    shared_ptr<NativeAudio> audio;
    atomic<bool> quitting{false};
    SOCKET listener=INVALID_SOCKET;
    thread accepting,worker;
    set<shared_ptr<Wire>> clients;
    Usb usb;
    Impl(HWND h):hwnd(h){
        SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_SYSTEM32);
        recheck(true);
        worker=thread([this]{run();});
    }
    ~Impl(){shutdown();if(worker.joinable())worker.join();}
    void notify(){
        if(!changePosted.exchange(true) && !PostMessageW(hwnd,HOST_CHANGED,0,0))
            changePosted=false;
    }
    void publishPreview(Bytes&& frame){
        Lock l(mu);
        if(quitting||explicitStop||v.phase!="active"||!v.opt.camera||(!previewing&&!webViewers)||frame.empty())return;
        latest=make_shared<Bytes>(move(frame));++imageSeq;
        if(webViewers)images.notify_all();
        if(previewing&&!previewPosted&&now()>=nextNativeFrame){
            previewPosted=PostMessageW(hwnd,HOST_PREVIEW,0,0)!=FALSE;
            if(previewPosted)nextNativeFrame=now()+72;
        }
    }
    void queue(function<void()> fn){if(!quitting&&jobs.size()<32){jobs.emplace_back(move(fn));cv.notify_all();}}
    void shutdown(){{Lock l(mu);quitting=true;usb.cancel=true;}cv.notify_all();images.notify_all();}
    void revoke(){
        webPhone=token();expires=0;nativeTicket=false;pendingMute.reset();resume.clear();proof.clear();key.clear();v.reconnecting=false;retryAt=0;++requestId;
    }
    void run(){
        HRESULT hr=RoInitialize(RO_INIT_MULTITHREADED);
        WSADATA wsa{};bool ws=WSAStartup(MAKEWORD(2,2),&wsa)==0;
        try{
            while(!quitting){
                function<void()> job;
                shared_ptr<Wire> ping;
                bool remap=false;
                {
                    unique_lock<mutex> lock(mu);
                    if(jobs.empty()&&!quitting){
                        if(link||v.reconnecting||expires)cv.wait_for(lock,1s);else cv.wait(lock);
                    }
                    if(quitting)break;
                    if(!jobs.empty()){job=move(jobs.front());jobs.pop_front();}
                    if(link&&v.phase=="active"&&now()>=pingAt){ping=link;pingAt=now()+5500;}
                    if(!link&&expires&&now()>=expires){revoke();v.note=L"连接请求已超时，请重新连接。";notify();}
                    if(v.reconnecting&&now()>=retryAt){remap=true;retryAt=now()+4000;}
                }
                if(ping)ping->sendFrame(9,"");
                if(job)try{job();}catch(...){Lock l(mu);v.busy=false;v.note=L"操作失败，请检查 USB 连接。";notify();}
                if(remap)try{usb.selectDevice();usb.mapPort();}catch(...){}
            }
        }catch(...){}
        quitting=true;shared_ptr<Wire> current;
        {Lock l(mu);explicitStop=true;revoke();current=link;cv.notify_all();}
        if(current)current->finish(1000,"stopped");
        if(listener!=INVALID_SOCKET)closesocket(listener);
        if(accepting.joinable())accepting.join();
        {
            unique_lock<mutex> l(mu);
            for(auto& client:clients)client->interrupt();
            cv.wait(l,[&]{return clients.empty();});
        }
        usb.release();
        if(ws)WSACleanup();
        if(SUCCEEDED(hr))RoUninitialize();
        PostMessageW(hwnd,HOST_EXIT,0,0);
    }
    void serve(){
        if(listener!=INVALID_SOCKET)return;
        SOCKET ls=socket(AF_INET,SOCK_STREAM,IPPROTO_TCP);if(ls==INVALID_SOCKET)throw Interrupt{};
        if(!SetHandleInformation(HANDLE(ls),HANDLE_FLAG_INHERIT,0)){closesocket(ls);throw Interrupt{};}
        int exclusive=1;setsockopt(ls,SOL_SOCKET,SO_EXCLUSIVEADDRUSE,(char*)&exclusive,sizeof exclusive);
        sockaddr_in a{};a.sin_family=AF_INET;a.sin_port=htons(port);a.sin_addr.s_addr=htonl(INADDR_LOOPBACK);
        if(::bind(ls,(sockaddr*)&a,sizeof a)||listen(ls,12)){
            closesocket(ls);fail(L"本机 18765 端口被占用。请退出旧版程序后重试。");
        }
        listener=ls;
        try{accepting=thread([this,ls]{
            while(!quitting){
                SOCKET socket=accept(ls,nullptr,nullptr);
                if(socket==INVALID_SOCKET){if(quitting)return;Sleep(200);continue;}
                if(!SetHandleInformation(HANDLE(socket),HANDLE_FLAG_INHERIT,0)){closesocket(socket);continue;}
                int on=1;setsockopt(socket,IPPROTO_TCP,TCP_NODELAY,(char*)&on,sizeof on);
                auto peer=make_shared<Wire>(socket);peer->timeouts(3500);
                Lock guard(mu);
                if(quitting||clients.size()>=10)continue;
                clients.insert(peer);
                try{
                    thread([this,peer]{
                        HRESULT init=RoInitialize(RO_INIT_MULTITHREADED);
                        try{handle(peer);}catch(...){}
                        peer->interrupt();
                        if(SUCCEEDED(init))RoUninitialize();
                        Lock lock(mu);clients.erase(peer);cv.notify_all();
                    }).detach();
                }catch(...){clients.erase(peer);}
            }
        });}catch(...){closesocket(ls);listener=INVALID_SOCKET;throw;}
    }
    void openWeb(){
        Lock l(mu);
        if(quitting)return;
        queue([this]{
            try{
                serve();
                Str url=origin+"/?manual=1#"+webKey;
                bool was;
                {Lock l(mu);was=webEnabled;webEnabled=true;}
                auto res=ShellExecuteW(nullptr,L"open",wide(url).c_str(),nullptr,nullptr,SW_SHOWNORMAL);
                if(INT_PTR(res)<=32){
                    Lock l(mu);webEnabled=was;v.note=L"未能打开默认浏览器。";notify();
                }
            }catch(const Error& e){Lock l(mu);v.note=e.text;notify();}
        });
    }
    void applyCaps(const Caps& caps){
        deviceCaps=caps;v.rear=caps.choices(0);v.front=caps.choices(1);v.specs=caps.description;
    }
    // Local checks only on startup. Never start ADB, query a handset or
    // start the web listener just to populate the setup view.
    bool recheck(bool startup=false){
        Lock l(mu);
        if(quitting||v.phase!="idle"||v.busy||v.reconnecting||jobs.size()>=32||expires)return false;
        const bool phone=!startup&&!v.issue.empty()&&v.issue!="adb";
        v.checking=v.busy=true;v.note.clear();
        if(!startup)notify();
        queue([this,phone]{
            wstring cableName;
            bool mic=false,playback=NativeAudio::cable(mic,&cableName),obs=NativeVideo::obs();
            Str issue;wstring message;
            try{
                auto path=locateAdb();
                if(path.empty())fail(L"缺少 ADB。请按配置指引放入官方平台工具。","adb");
                if(path!=usb.exe){
                    if(usb.owned)fail(L"平台工具已变更。请退出后重新打开 TriLink。","adb");
                    usb.serial.clear();
                    usb.exe=path;
                }
                if(phone){
                    usb.selectDevice(true,true);
                    usb.checkApk();
                }
            }catch(const Error& e){issue=e.issue;message=e.text;}
            catch(...){issue="adb";message=L"未能检测平台工具，请检查文件和读取权限。";}
            Lock l(mu);
            v.adb=issue!="adb";v.cable=playback;v.micCable=mic;v.obs=obs;v.cableName=move(cableName);
            v.issue=issue;v.note=message;v.busy=v.checking=false;
            notify();
        });
        return true;
    }
    void scan(bool popup){
        Lock l(mu);
        if(v.phase!="idle"||v.busy||v.reconnecting||quitting||jobs.size()>=32)return;
        v.busy=true;v.specs.clear();v.issue.clear();v.note=L"正在读取手机规格…";notify();
        queue([this,popup]{
            try{
                usb.selectDevice(true);
                usb.checkApk();
                Caps caps(usb.inspect(popup));
                Lock l(mu);applyCaps(caps);
                v.note=caps.known?L"已读取手机规格。":L"未读到规格，请解锁手机后点「检测规格」。";
            }catch(const Error& e){Lock l(mu);v.note=e.text;v.issue=e.issue;}
             catch(...){Lock l(mu);v.note=L"未读到手机规格。";}
            Lock l(mu);v.adb=v.issue!="adb";v.busy=false;notify();if(popup&&v.issue.empty())PostMessageW(hwnd,HOST_SPECS,0,0);
        });
    }
    bool launch(Settings cfg,bool native=true,bool jpeg=false,bool dark=false){
        if(cfg.mic&&cfg.route=="system")cfg.route="phone";
        Lock lock(mu);
        if(quitting||jobs.size()>=32||v.phase!="idle"||v.busy||v.reconnecting||!(cfg.mic||cfg.camera||cfg.speaker)||
           !validRoute(cfg.route,cfg.mic,v.cable)||(cfg.lens!="environment"&&cfg.lens!="user"))return false;
        revoke();auto id=requestId;
        v.note=L"正在连接手机…";v.issue.clear();v.busy=true;notify();
        queue([=]{
            wstring err;Str issue;
            try{
                usb.selectDevice(true);
                if(native)usb.checkApk();
                Caps caps(native?usb.inspect(true):Obj{});
                if(cfg.speaker&&!caps.out48)fail(L"手机未通过 48 kHz 播放检查，可用手机网页版。");
                if(cfg.mic&&!caps.in48)fail(L"手机未通过 48 kHz 麦克风检查，请关闭麦克风。");
                auto fmt=caps.choose(cfg);
                auto ticket=token(),challenge=token();
                Obj o=::channels(cfg,fmt.h>=1080);
                put(o,L"lens",cfg.lens);put(o,L"stable",cfg.stable);put(o,L"aec",cfg.aec);
                put(o,L"eco",cfg.eco||fmt.fps==15);put(o,L"ultra",cfg.quality=="ultra");
                put(o,L"dim",dark);put(o,L"codec",jpeg?"jpeg":"auto");
                if(native){
                    put(o,L"port",port);put(o,L"token",ticket);put(o,L"proof",challenge);
                    // Older APKs otherwise default to 30 percent in their ready message.
                    put(o,L"gain",100);
                    if(fmt.fps>30||fmt.h>1080)put(o,L"videoMode",fmt.key);
                }
                serve();
                Str parameter=encode(json(o));
                {
                    Lock l(mu);if(quitting||id!=requestId){v.busy=false;notify();return;}
                    applyCaps(caps);
                    key=ticket;proof=challenge;mode=fmt;requested=cfg;nativeTicket=native;expires=now()+120000;
                    if(!native)parameter=origin+"/phone?open="+token()+"#"+webPhone+"."+parameter;
                }
                usb.launch(native,parameter);
            }catch(const Error& e){err=e.text;issue=e.issue;}catch(...){err=L"操作失败，请检查 USB 与手机权限。";}
            Lock l(mu);
            v.busy=false;
            if(id==requestId&&v.phase=="idle"){
                v.adb=issue!="adb";v.issue=issue;
                if(!err.empty()){revoke();v.note=err;}
                else v.note=L"已请求打开手机端。请解锁并核对配对码。";
            }
            notify();
        });
        return true;
    }
    struct Switch {
        Settings target;
        Mode fmt;
        int id;
        uint64_t expires;
    };
    optional<Switch> pending;
    int channelSeq=0;
    bool channels(Settings next,const wstring& pair={},bool web=false,const Str& channel={}){
        Lock guard(mu);
        if(quitting||!link||v.phase!="active"||!v.live||!v.canSwitch||v.switching||
           (web&&(pair.empty()||pair!=v.pair))||jobs.size()>=32)return false;
        Settings cfg=v.opt;
        const auto before=cfg;
        int n=int(cfg.mic!=next.mic)+int(cfg.camera!=next.camera)+int(cfg.speaker!=next.speaker);
        if(n!=1||!(next.camera||next.mic||next.speaker))return false;
        if(web&&channel!=(cfg.mic!=next.mic?"mic":cfg.camera!=next.camera?"camera":"speaker"))return false;
        cfg.speaker=next.speaker;cfg.mic=next.mic;cfg.camera=next.camera;
        if(!before.mic && cfg.mic && cfg.speaker && v.cable && v.live &&
           (cfg.route=="system" || cfg.route=="phone" || cfg.route=="pc"))
            cfg.route=v.route=="pc" ? "pc" : "phone";
        if(cfg.mic&&cfg.route=="system")cfg.route="phone";
        if(!validRoute(cfg.route,cfg.mic,v.cable)){
            v.note=L"声音模式不可用，请检查当前播放设备。";notify();return false;
        }
        Mode fmt=mode;
        if(!before.camera&&cfg.camera){
            try{fmt=deviceCaps.choose(cfg);}
            catch(const Error& e){v.note=e.text;notify();return false;}
        }
        if((cfg.speaker&&!deviceCaps.out48)||(cfg.mic&&!deviceCaps.in48)){
            v.note=L"当前手机暂不支持所选 48 kHz 通道。";notify();return false;
        }
        bool front=v.native&&((!before.camera&&cfg.camera)||(!before.mic&&cfg.mic));
        const int seq=channelSeq=channelSeq>=10000000?1:channelSeq+1;
        pending=Switch{cfg,fmt,seq,now()+55000};
        retainNote=0;v.switching=true;v.note=front?L"正在请求开启。请解锁手机并按提示授权。":L"正在切换通道…";
        auto w=link;bool meter=cfg.mic&&(before.mic?v.meterOnly:!v.micCable);
        bool muted=cfg.mic&&before.mic&&v.muted;
        queue([=]{
            if(front){
                try{usb.run("shell am start -W -n io.trilink.usb/.MainActivity");}
                catch(...){}
            }
            {Lock l(mu);if(!pending||pending->id!=seq||link!=w||v.phase!="active"||quitting)return;}
            Obj msg=::channels(cfg,fmt.h>=1080);
            put(msg,L"type","channels");put(msg,L"id",seq);put(msg,L"lens",cfg.lens);
            put(msg,L"stable",cfg.stable);put(msg,L"aec",cfg.aec);put(msg,L"meterOnly",meter);
            put(msg,L"muted",muted);put(msg,L"eco",cfg.eco||fmt.fps==15);
            put(msg,L"ultra",cfg.quality=="ultra");put(msg,L"videoMode",(fmt.fps>30||fmt.h>1080)?fmt.key:"");
            if(!w->sendJson(msg))w->interrupt();
        });
        notify();return true;
    }
    bool approve(wstring pair){
        Lock l(mu);if(v.phase!="waiting"||v.pair!=pair||!link||quitting)return false;
        v.phase="starting";allowed=true;cv.notify_all();notify();return true;
    }
    bool stop(const wstring& pair={},bool browser=false,bool cancelRetry=false){
        Lock l(mu);
        if(browser&&(cancelRetry?!v.reconnecting:(!link||pair.empty()||v.pair!=pair)))return false;
        explicitStop=true;revoke();v.muted=false;v.note.clear();
        if(link){
            v.phase="closing";auto w=link;auto a=audio;
            if(a)a->route("pc",false);
            jobs.emplace_front([w]{w->finish(1000,"stopped");});cv.notify_all();
        }
        notify();return true;
    }
    bool volumeLocked(int value,bool silence,bool local,bool opening=false){
        if(!link||!v.native||v.phase!="active"||!v.live||!v.opt.speaker||v.blocked||
           quitting||explicitStop||value<0||value>100||jobs.size()>=32)return false;
        if(playback.precise&&!playback.refused&&v.systemVolume==value&&v.speakerMuted==silence)return true;
        int id=playback.submit(v,value,silence,now(),opening);
        auto w=link;
        w->holdSpeaker.store(playback.waiting);
        queue([this,w,value,silence,id]{
            {
                Lock l(mu);
                if(link!=w||explicitStop||!v.opt.speaker||quitting||(id&&id!=playback.pending))return;
            }
            Obj cmd;put(cmd,L"type","control");put(cmd,L"name","systemVolume");put(cmd,L"value",value);
            if(id){put(cmd,L"volumeId",id);put(cmd,L"speakerMuted",silence);}
            w->sendJson(cmd);
        });
        if(local&&audio&&playback.precise)audio->volume(value,silence);
        notify();return true;
    }
    bool volumeKeysLocked() const{
        return !quitting&&!explicitStop&&PlaybackVolume::keys(v);
    }
    bool change(const Str& name,const Str& route,int value,const wstring& pair={},bool browser=false){
        Lock l(mu);
        if(!link||v.phase!="active"||v.switching||(browser&&v.pair!=pair)||quitting)return false;
        if(name=="mirror"){
            if(!v.opt.camera)return false;
            requested.mirror=v.opt.mirror=(value!=0);
            notify();return true;
        }
        if(name=="route"){
            if(!v.opt.speaker||!v.live||!validRoute(route,v.opt.mic,v.cable)||(route=="phone"&&v.blocked))return false;
            requested.route=v.opt.route=route;link->generation++;
            if(audio)audio->route(route,!v.blocked,true);
            v.note=L"正在切换声音输出…";notify();return true;
        }
        if(jobs.size()>=32)return false;
        if(name=="systemVolume"){
            if(v.route=="pc"||!audio||audio->current()!=v.route)return false;
            return volumeLocked(value,false,true);
        }else if(name=="mute"){
            if(!v.opt.mic)return false;
            v.muted=value!=0;pendingMute=v.muted;if(audio)audio->mute(v.muted);
        }else if(name=="dim"){if(v.native)return false;}
        else return false;
        auto w=link;queue([name,w,value]{
            Obj cmd;put(cmd,L"type","control");put(cmd,L"name",name);
            put(cmd,L"value",value!=0);
            w->sendJson(cmd);
        });
        notify();return true;
    }
    bool action(const Obj& o){
        auto a=field(o,L"action");auto pair=wide(field(o,L"pair"));
        if(a=="recheck")return recheck();
        if(a=="allow")return approve(pair);
        if(a=="stop"||a=="cancelReconnect")return stop(pair,true,a=="cancelReconnect");
        if(a=="channels"){
            auto c=o.GetNamedObject(L"settings");
            Settings next;next.speaker=c.GetNamedBoolean(L"speaker");next.mic=c.GetNamedBoolean(L"mic");
            next.camera=c.GetNamedBoolean(L"camera");
            return channels(next,pair,true,field(o,L"channel"));
        }
        if(a=="repair"){
            auto c=o.GetNamedObject(L"settings");
            Settings cfg;cfg.mic=c.GetNamedBoolean(L"mic");cfg.speaker=c.GetNamedBoolean(L"speaker");
            cfg.camera=c.GetNamedBoolean(L"camera");cfg.mirror=flag(c,L"mirror");cfg.stable=c.GetNamedBoolean(L"stable");
            cfg.aec=c.GetNamedBoolean(L"aec");cfg.eco=c.GetNamedBoolean(L"eco");cfg.lens=field(c,L"lens");
            cfg.route=winrt::to_string(c.GetNamedString(L"route",L"phone"));
            cfg.quality=flag(c,L"ultra")?"ultra":flag(c,L"hd")?"1080":"720";
            return launch(cfg,flag(c,L"native"),field(c,L"codec")=="jpeg",flag(c,L"dim"));
        }
        if(a!="control"||pair.empty())return false;
        auto name=field(o,L"name");
        if(name=="route")return change(name,field(o,L"value"),0,pair,true);
        int value=name=="systemVolume"?number(o,L"value",-1,100):int(o.GetNamedBoolean(L"value"));
        return change(name,"",value,pair,true);
    }
    Obj report(){
        Obj o;put(o,L"metrics",stats.get());put(o,L"channels",::channels(v.opt,mode.h>=1080));
        put(o,L"demo",false);put(o,L"version",version);put(o,L"counters",record.counters());put(o,L"codec",record.codec);return o;
    }
    Str status(){
        Lock l(mu);
        Obj data,drivers,info=record.counters();
        put(drivers,L"obs",v.obs);put(drivers,L"cable",v.cable);
        put(drivers,L"adb",v.adb);put(drivers,L"micCable",v.micCable);
        if(!v.cableName.empty())put(drivers,L"cableName",v.cableName);
        put(drivers,L"issue",v.issue);put(data,L"drivers",drivers);
        put(data,L"version",version);put(data,L"phase",v.phase);put(data,L"pair",v.pair);put(data,L"demo",false);
        put(data,L"native",v.native);put(data,L"reconnecting",v.reconnecting);put(data,L"repair",true);
        put(data,L"switching",v.switching);put(data,L"canSwitch",v.canSwitch);put(data,L"busy",v.busy);put(data,L"note",v.note);put(data,L"link",origin+"/phone#"+webPhone);
        put(data,L"metrics",stats.get());auto opt=::channels(v.opt,mode.h>=1080);
        put(opt,L"mirror",v.opt.mirror);put(data,L"opt",opt);put(info,L"mirror",v.opt.mirror);
        put(data,L"videoLabel",v.videoLabel);put(data,L"lastReport",parse(lastReport));
        put(info,L"route",v.route);put(info,L"requestedRoute",v.opt.route);put(info,L"routeError",record.routeError);
        put(info,L"outputName",v.outputName);
        put(info,L"blocked",v.blocked);put(info,L"live",v.live);put(info,L"muted",v.muted);
        put(info,L"meterOnly",v.meterOnly);put(info,L"dim",record.dim);put(info,L"previewOnly",record.previewOnly);
        put(info,L"previewPaused",record.paused);put(info,L"capture",v.capture);put(info,L"codec",record.codec);
        put(info,L"micLevel",v.micLevel);put(info,L"speakerLevel",record.speakerLevel);
        if(v.systemVolume>=0)put(info,L"systemVolume",v.systemVolume);
        put(info,L"volumeLinked",v.volumeLinked);put(info,L"speakerMuted",v.speakerMuted);

        if(v.phase=="active"){
            put(info,L"camera",v.opt.camera?v.videoStatus:L"已关闭");
            put(info,L"mic",!v.opt.mic?L"已关闭":v.meterOnly?L"未找到可用 CABLE 接口":L"CABLE Output · 48 kHz");
            put(info,L"speaker",v.opt.speaker?L"48 kHz · 双声道":L"已关闭");
        }
        put(data,L"info",info);return json(data);
    }
    // A single authenticated connection per visible preview. The browser
    // acknowledges one frame at a time. A slow tab always gets the newest image.
    void previewStream(const shared_ptr<Wire>& w,bool smooth){
        Bytes msg;
        if(w->frame(msg,false)!=1)return;
        shared_ptr<Wire> conn;
        {
            Lock l(mu);
            if(!quitting&&webEnabled&&link&&v.phase=="active"&&v.live&&v.opt.camera&&
               webViewers<3&&match(Str(msg.begin(),msg.end()),webKey+"."+str(v.pair))){
                conn=link;++webViewers;if(smooth)++fastViewers;
            }
        }
        if(!conn){w->finish(1008,"inactive");return;}
        struct Subscription{
            Impl& host;bool smooth;
            ~Subscription(){Lock l(host.mu);--host.webViewers;if(smooth)--host.fastViewers;}
        } subscription{*this,smooth};
        uint64_t seq=0;
        using Clock=chrono::steady_clock;
        Clock::time_point next{};
        while(!w->closed&&!quitting){
            shared_ptr<Bytes> jpg;
            {
                unique_lock<mutex> l(mu);
                auto ended=[&]{return quitting||conn!=link||v.phase!="active"||!v.opt.camera||!v.live;};
                if(!smooth&&fastViewers)images.wait_until(l,next,ended);
                images.wait_for(l,420ms,[&]{return ended()||(latest&&imageSeq!=seq);});
                if(ended())return;
                if(latest&&seq!=imageSeq){
                    seq=imageSeq;
                    jpg=latest;
                    if(!smooth)next=Clock::now()+83ms;
                }
            }
            const auto payload=jpg ? string_view(reinterpret_cast<const char*>(jpg->data()),jpg->size()) : string_view{};
            if(!w->sendFrame(2,payload)||w->frame(msg,false)!=1||msg.size()!=1||msg[0]!='n')return;
        }
    }
    void handle(const shared_ptr<Wire>& w){
        auto r=w->request();
        bool enabled;{Lock l(mu);enabled=webEnabled;}
        if(r.get("host")!=address||(r.method=="POST"||r.path=="/stream")&&r.get("origin")!=origin){
            w->respond(403);return;
        }
        if(r.path=="/stream"&&r.method=="GET"){
            if(!w->upgrade(r)){w->respond(400);return;}
            try{session(w);}catch(...){}
            release(w);return;
        }
        if(!enabled){w->respond(403);return;}
        Str path=r.path.substr(0,r.path.find('?'));
        if(path=="/api/preview"&&r.method=="GET"){
            if(r.get("origin")!=origin){w->respond(403);return;}
            if((r.path!="/api/preview?fps=30"&&r.path!="/api/preview?fps=12")||!w->upgrade(r)){
                w->respond(400);return;
            }
            previewStream(w,r.path.ends_with("=30"));return;
        }
        if(path.rfind("/api/",0)==0){
            if(!match(r.get("authorization"),"Bearer "+webKey)){w->respond(401);return;}
            if(path=="/api/status"&&r.method=="GET"){
                w->respond(200,status());return;
            }
            if(path=="/api/action"&&r.method=="POST"){
                try{
                    auto obj=parse(r.body);
                    if(field(obj,L"action")=="quit"){
                        w->respond(200,"{\"ok\":true}");shutdown();return;
                    }
                    if(action(obj))w->respond(200,"{\"ok\":true}");else w->respond(409);
                }catch(...){w->respond(400);}
                return;
            }
            w->respond(404);return;
        }
        if(r.method!="GET"){w->respond(405);return;}
        static const map<Str,Str> pages={{"/","index.html"},{"/phone","phone.html"},{"/host.js","host.js"},
            {"/phone.js","phone.js"},{"/audio.js","audio.js"},{"/style.css","style.css"}};
        auto it=pages.find(path);if(it==pages.end()){w->respond(404);return;}
        auto content=readfile(root()/L"app"/L"web"/it->second,512*1024);
        w->respond(content.empty()?404:200,content,it->second.find(".html")!=Str::npos?"text/html":
                  path=="/style.css"?"text/css":"text/javascript");
        return;
    }


    void session(const shared_ptr<Wire>& w){
        Bytes bytes;
        if(w->frame(bytes,false)!=1)return;
        auto hello=parse(Str(bytes.begin(),bytes.end()));
        auto opt=hello.GetNamedObject(L"opt");
        bool native=flag(hello,L"native"),resuming=false;
        Settings cfg; Mode fmt{};wstring pair;
        Str decline;
        {
            Lock l(mu);
            auto cred=field(hello,L"token");
            resuming=!resume.empty();
            bool manual=!native&&!expires&&!v.busy;
            if(link||quitting)decline="busy";
            else if(native?(!nativeTicket||!match(key,cred)):(!webEnabled||nativeTicket||!match(webPhone,cred)))decline="invalid";
            else if(!manual&&(now()>=expires||nativeTicket!=native))decline="expired";
            else if(resuming?!match(resume,field(hello,L"resume")):!field(hello,L"resume").empty())decline="invalid";
            else{
                cfg=manual?Settings{}:requested;
                fmt=manual?options[flag(opt,L"hd")?1:0]:mode;
                if(manual){cfg.camera=cfg.mic=true;cfg.speaker=flag(opt,L"speaker");}
                if(!sameChannels(opt,cfg,fmt.h>=1080,resuming))decline="invalid";
                else{
                    cfg.camera=flag(opt,L"camera");cfg.mic=flag(opt,L"mic");
                    requested=cfg;mode=fmt;
                    pair=pin();link=w;explicitStop=false;allowed=resuming;
                    v.phase=resuming?"starting":"waiting";v.pair=pair;v.opt=cfg;
                    v.canSwitch=number(hello,L"channelsV")==1;retainNote=0;v.native=native;v.reconnecting=false;v.route="pc";v.note.clear();
                    v.videoLabel=cfg.camera?to_wstring(fmt.w)+L" × "+to_wstring(fmt.h)+L" · "+to_wstring(fmt.fps)+L" fps":L"";
                    retryAt=0;notify();cv.notify_all();
                }
            }
        }
        if(!decline.empty()){w->finish(1008,decline);return;}
        if(!resuming){
            Obj wait;put(wait,L"type","wait");put(wait,L"pair",pair);
            if(!w->sendJson(wait))return;
            unique_lock<mutex> l(mu);auto deadline=now()+60000;
            while(!allowed&&!explicitStop&&!quitting&&now()<deadline){
                cv.wait_for(l,300ms);
                WSAPOLLFD poll{w->s,POLLRDNORM,0};
                if(w->pos!=w->end||WSAPoll(&poll,1,0)!=0){
                    l.unlock();
                    int op=w->frame(bytes,false,true);
                    if(op!=9&&op!=10)return;
                    l.lock();
                }
            }
            if(explicitStop||quitting||!allowed){
                l.unlock();w->finish(1008,"stopped");return;
            }
        }
        w->timeouts(14000);
        Sender sender{*w,native&&cfg.speaker&&!cfg.camera&&!cfg.mic};
        sender.native=native;
        auto a=make_shared<NativeAudio>();
        struct Cleanup{shared_ptr<NativeAudio> a;~Cleanup(){a->stop();}} cleanup{a};
        NativeVideo vid([this](Bytes&& preview){publishPreview(move(preview));});
        if(cfg.camera)vid.start(fmt.w,fmt.h,fmt.fps);
        auto startAudio=[&](const Settings& channels){
            NativeAudio::VolumeChanged changed;
            if(native&&channels.speaker)changed=[this,w](int value,bool silence,bool opening){
                Lock l(mu);
                if(w!=link||!playback.precise||!audio||!audio->volumeLinked())return;
                if(opening){
                    v.volumeLinked=audio->volumeLinked();
                    v.route=audio->current();
                    v.outputName=audio->outputName();
                    notify();
                }
                if(!volumeLocked(value,silence,false,opening)&&opening){
                    playback.waiting=playback.refused=true;
                    w->holdSpeaker.store(true);
                }
            };
            a->start(channels.speaker,channels.mic,native,[&](const uint8_t* data,size_t n){
                return sender.emit(data,n);
            },move(changed),-1,false,[&sender]{return sender.endBurst();},[this,w]{
                Lock l(mu);
                if(w!=link||!audio||explicitStop||quitting||v.phase!="active"||!v.opt.speaker)return;
                v.route=audio->current();
                v.outputName=audio->outputName();
                v.volumeLinked=playback.precise&&audio->volumeLinked();
                record.routeError=audio->error();
                if(now()>=retainNote)v.note=record.routeError;
                notify();
            });
        };
        if(cfg.mic||cfg.speaker)startAudio(cfg);
        Obj ready;
        {
            Lock l(mu);if(explicitStop||quitting)return;
            if(!resuming)resume=native?token():"";
            put(ready,L"type","ready");put(ready,L"proof",proof);put(ready,L"resume",resume);
            put(ready,L"demo",false);put(ready,L"muted",v.muted);put(ready,L"paths",Obj{});
            v.meterOnly=cfg.mic&&a->meterOnly();put(ready,L"meterOnly",v.meterOnly);
            if(cfg.mic)a->mute(v.muted);
            audio=a;v.phase="active";v.live=false;v.blocked=false;v.note.clear();
            stats=Stats{};record=Record{};pingAt=now()+5500;expires=UINT64_MAX;
            notify();
        }
        if(!w->sendJson(ready))return;
        uint64_t nextKey=0,nextVideo=0,heartbeat=now()+45000;
        int demand=-1;
        while(!quitting&&!w->closed){
            int kind=w->frame(bytes,true);
            auto t=now();
            if(t>heartbeat)throw Interrupt{};
            if(kind==8){Lock l(mu);explicitStop=true;return;}
            bool changed=false;
            if(kind==1){
                auto o=parse(Str(bytes.begin(),bytes.end()));
                if(field(o,L"type")=="channels"){
                    Settings next; Mode changedFmt{};
                    bool accepted=false;
                    {
                        Lock l(mu);if(explicitStop||quitting)return;
                        if(!pending||number(o,L"id")!=pending->id)continue;
                        if(t>pending->expires){explicitStop=true;return;}
                        accepted=flag(o,L"ok");
                        cfg.route=v.opt.route;
                        next=pending->target;changedFmt=pending->fmt;
                        if(!accepted){
                            pending.reset();v.switching=false;
                            retainNote=t+5500;v.note=wide(field(o,L"notice"));if(v.note.empty())v.note=L"变更未完成，请检查手机授权。";
                            notify();
                        }
                    }
                    if(!accepted)continue;
                    const bool audioChange=cfg.mic!=next.mic||cfg.speaker!=next.speaker;
                    if(cfg.camera!=next.camera){
                        if(next.camera)vid.start(changedFmt.w,changedFmt.h,changedFmt.fps);else vid.stop();
                        demand=-1;nextKey=nextVideo=0;
                    }
                    if(audioChange){
                        // A user can select a virtual device after entering follow mode.
                        // Re-read that selection only when explicitly adding a mic.
                        bool resnapshot=!cfg.mic&&next.mic&&(cfg.route=="system"||cfg.route=="phone");
                        a->stop((next.mic||next.speaker)&&!resnapshot);
                        sender.used=0;sender.meter=0;sender.last=0;
                        if(next.speaker||next.mic)startAudio(next);
                    }
                    {
                        Lock l(mu);if(explicitStop||quitting)return;
                        if(!next.camera){latest.reset();v.videoStatus.clear();v.capture.clear();record.codec.clear();
                            previewing=false;images.notify_all();record.fps=0;}
                        if(!next.mic||!cfg.mic){v.micLevel=0;v.muted=false;pendingMute.reset();}
                        if(!next.speaker){playback.reset(v);w->holdSpeaker.store(false);v.blocked=false;v.route="pc";v.outputName.clear();}
                        v.meterOnly=next.mic&&a->meterOnly();
                        if(next.mic)a->mute(v.muted);
                        if(next.speaker&&audioChange){
                            if(playback.precise)a->volume(v.systemVolume,v.speakerMuted);
                            a->route(next.route,cfg.speaker&&v.live&&!v.blocked);
                        }
                        sender.batch=native&&next.speaker&&!next.mic&&!next.camera;
                        v.opt=requested=cfg=next;mode=fmt=changedFmt;
                        v.videoLabel=cfg.camera?to_wstring(fmt.w)+L" × "+to_wstring(fmt.h)+L" · "+to_wstring(fmt.fps)+L" fps":L"";
                        pending.reset();v.switching=false;v.note.clear();notify();
                    }
                    continue;
                }
                Lock l(mu);if(explicitStop||quitting)return;
                auto update=[&](auto& dest,const auto& x){if(dest!=x){dest=x;changed=true;}};
                if(o.HasKey(L"failure")){
                    v.note=wide(field(o,L"failure").substr(0,256));explicitStop=true;return;
                }
                if(o.HasKey(L"live")){
                    heartbeat=t+15000;
                    if(pending&&pending->expires<=t){v.note=L"通道变更超时，已断开连接。";explicitStop=true;return;}
                    update(v.live,flag(o,L"live"));update(v.blocked,flag(o,L"blocked",true));
                    if(cfg.mic&&o.HasKey(L"muted")){
                        bool muted=flag(o,L"muted",true);
                        if(!pendingMute||*pendingMute==muted){
                            pendingMute.reset();update(v.muted,muted);a->mute(v.muted);
                        }
                    }
                    update(v.capture,wide(field(o,L"capture")));
                    if(native&&cfg.speaker){
                        if(playback.report(v,o,t)){
                            if(playback.precise)a->volume(v.systemVolume,v.speakerMuted);
                            changed=true;
                        }
                        // A quieter or muted startup target must reach the phone before PCM.
                        w->holdSpeaker.store(playback.waiting||v.speakerMuted);
                        if(o.HasKey(L"volumeAck")&&!playback.precise)update(v.blocked,true);
                    }
                    record.played=number(o,L"played");record.underruns=number(o,L"underruns");
                    record.lost=number(o,L"lostSamples");record.overruns=number(o,L"overruns");
                    record.mobileDrops=number(o,L"mobileDrops");record.dim=flag(o,L"dim");
                    record.speakerBlocks=sender.count;record.speakerLevel=sender.meter;
                    if(cfg.speaker){
                        a->route(requested.route,v.live&&!v.blocked);
                        auto actual=a->current();
                        if(actual!=v.route)w->generation++;
                        update(v.route,actual);
                        update(v.outputName,a->outputName());
                        update(v.volumeLinked,playback.precise&&a->volumeLinked());
                        if(v.route=="both"&&requested.route=="phone"&&a->manualOverride()){
                            requested.route=v.opt.route="both";changed=true;
                        }
                    }
                    record.routeError=a->error();
                    auto notice=wide(field(o,L"notice"));
                    if(!record.routeError.empty())notice=record.routeError;
                    if(playback.refused)notice=L"手机未确认安全音量，已暂停传声。请重新调节音量。";
                    if(!v.switching&&t>=retainNote)update(v.note,notice);
                }
                if(cfg.mic&&o.HasKey(L"meter"))update(v.micLevel,number(o,L"meter",0,1000)/10);
            }else if(kind==2&&!bytes.empty()){
                if(bytes[0]==4&&cfg.mic&&bytes.size()==961){
                    a->receive(bytes.data()+1,960);
                    Lock l(mu);if(explicitStop||quitting)return;
                    if(++record.micBlocks%35==0){int n=level(bytes.data()+1,960);changed=v.micLevel!=n;v.micLevel=n;}
                }else if(cfg.camera&&bytes.size()>2&&bytes[0]>=1&&bytes[0]<=3){
                    vid.submit(bytes[0],bytes[1]&1,native?(bytes[1]>>1)&3:0,bytes.data()+2,bytes.size()-2);
                    {Lock l(mu);record.videoBytes+=bytes.size()-2;++record.videoPackets;if(t>=nextVideo)record.codec=bytes[0]==1?"JPEG":bytes[0]==2?"H.264":"VP8";}
                }else if(bytes[0]<1||bytes[0]>4)throw Interrupt{};
                // Old binary packets can still be in flight at a channel boundary.
                else continue;
            }
            if(cfg.camera){
                bool show,mirror;int rate;
                {
                    Lock l(mu);if(explicitStop||quitting)return;
                    show=previewing||webViewers;rate=fastViewers?30:12;mirror=v.opt.mirror;
                }
                vid.mirror(mirror);vid.preview(show,rate);
                int want=vid.demand();
                if(want!=demand){
                    Obj d;put(d,L"type","demand");
                    if(!native&&want>12)d.SetNamedValue(L"fps",Val::CreateNullValue());
                    else put(d,L"fps",want);
                    if(!w->sendJson(d))return;
                    demand=want;nextVideo=0;
                }
                if(t>=nextKey&&vid.needKey()){
                    Obj cmd;put(cmd,L"type","key");if(!w->sendJson(cmd))return;nextKey=t+300;
                }
                if(t>=nextVideo){
                    nextVideo=t+500;auto label=vid.status();bool previewOnly=vid.previewOnly();
                    auto frames=vid.frames(),drops=vid.drops(),errors=vid.errors();
                    Lock l(mu);record.frames=frames;record.drops=drops;record.errors=errors;
                    record.fps=want;record.paused=want==0;record.previewOnly=previewOnly;
                    if(v.videoStatus!=label){v.videoStatus=label;changed=true;}
                    if(!previewing&&!webViewers)latest.reset();
                }
            }
            if(changed)notify();
        }
    }
    void release(const shared_ptr<Wire>& w){
        Lock l(mu);if(w!=link)return;
        bool retry=!v.switching&&v.native&&v.phase=="active"&&!explicitStop&&!quitting&&!resume.empty();
        if(v.phase=="active"||v.phase=="closing")try{lastReport=json(report());}catch(...){}
        audio.reset();link.reset();images.notify_all();allowed=false;v.canSwitch=false;v.switching=false;pending.reset();
        if(retry){
            expires=now()+120000;retryAt=now()+1000;v.reconnecting=true;
            v.note=L"USB 连接已中断，正在尝试恢复…";
        }else{
            revoke();v.muted=false;
            if(!explicitStop&&v.note.empty())v.note=L"连接已结束，请重新连接。";
        }
        v.phase="idle";v.pair.clear();v.native=v.live=v.blocked=v.meterOnly=false;
        latest.reset();v.videoStatus.clear();v.capture.clear();v.videoLabel.clear();
        playback.reset(v);v.micLevel=0;v.route="pc";v.outputName.clear();previewing=false;nextNativeFrame=0;
        notify();cv.notify_all();
    }
};
Host::Host(HWND hwnd):p(make_unique<Impl>(hwnd)){}
Host::~Host()=default;
View Host::view(){Lock l(p->mu);return p->v;}
// Clear before reading state so a concurrent change can post another notification.
void Host::beginUpdate(){p->changePosted=false;}
shared_ptr<vector<uint8_t>> Host::takePreview(){
    Lock l(p->mu);
    p->previewPosted=false;
    if(!p->previewing||!p->v.opt.camera||p->v.phase!="active")return {};
    return p->webViewers ? p->latest : exchange(p->latest,{});
}
void Host::recheck(){p->recheck();}
void Host::scan(bool popup){p->scan(popup);}
void Host::connect(Settings cfg){p->launch(cfg);}
void Host::channels(Settings cfg){p->channels(cfg);}
void Host::allow(wstring code){p->approve(code);}
void Host::stop(){p->stop();}
void Host::route(Str key){p->change("route",key,0);}
void Host::volume(int value){p->change("systemVolume","",value);}
bool Host::volumeKeys(){Lock l(p->mu);return p->volumeKeysLocked();}
void Host::volumeKey(UINT key){
    Lock l(p->mu);
    if(!p->volumeKeysLocked()||p->v.switching)return;
    int n=p->v.systemVolume;bool mute=p->v.speakerMuted;
    if(PlaybackVolume::key(key,n,mute))p->volumeLocked(n,mute,true);
}
void Host::mute(bool value){p->change("mute","",int(value));}
void Host::preview(bool value){
    Lock l(p->mu);p->previewing=value;p->nextNativeFrame=0;
    if(!value&&!p->webViewers)p->latest.reset();
}
void Host::change(const Str& name,const Str& value){
    if(name=="mirror"&&(value=="1"||value=="0"))p->change(name,"",value=="1");
}
void Host::web(){p->openWeb();}
void Host::shutdown(){p->shutdown();}
