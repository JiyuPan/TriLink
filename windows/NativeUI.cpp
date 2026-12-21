// TriLink native desktop. UI owns the controls; Host owns all device work.
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#include "Host.h"
#include <commctrl.h>
#include <shellapi.h>
#include <roapi.h>
#include <wincodec.h>
#include <wrl/client.h>
#include <algorithm>
#include <array>
#include <stdexcept>
#include <utility>

#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "comctl32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "runtimeobject.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "windowscodecs.lib")
#pragma comment(linker,"/manifestdependency:\"type='win32' name='Microsoft.Windows.Common-Controls' version='6.0.0.0' processorArchitecture='amd64' publicKeyToken='6595b64144ccf1df' language='*'\"")

namespace {
using Microsoft::WRL::ComPtr;
using std::wstring;
using std::string;

constexpr wchar_t WindowClass[] = L"TriLink.NativeConsole";
constexpr wchar_t InstanceName[] = L"Local\\TriLink.NativeConsole.18765";
constexpr UINT TrayMessage=WM_APP+37, RestoreMessage=WM_APP+38, ExitMessage=WM_APP+39, RefreshRoute=WM_APP+40;
constexpr UINT TrayOpen=1, TrayStop=2, TrayQuit=3;
constexpr UINT volumeButton(LPARAM l) {
    switch (GET_APPCOMMAND_LPARAM(l)) {
        case APPCOMMAND_VOLUME_UP: return VK_VOLUME_UP;
        case APPCOMMAND_VOLUME_DOWN: return VK_VOLUME_DOWN;
        case APPCOMMAND_VOLUME_MUTE: return VK_VOLUME_MUTE;
        default: return 0;
    }
}
constexpr DWORD WindowStyle = WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX | WS_CLIPCHILDREN;
constexpr int Width = 456, Inset = 36, Inner = Width - Inset * 2, MaxHeight = 740;
constexpr COLORREF
    Paper = RGB(242, 246, 249), White = RGB(255, 255, 255), Ink = RGB(20, 44, 59),
    Muted = RGB(75, 98, 114), Subtle = RGB(231, 239, 244), Line = RGB(214, 226, 232),
    Teal = RGB(0, 114, 103), Mint = RGB(218, 244, 236), Deep = RGB(0, 86, 78),
    Amber = RGB(166, 102, 0), Red = RGB(164, 43, 47), Rose = RGB(255, 231, 230);
enum Item {
    Brand, Version, Specs, Web, Title, Hint, Section, Speaker, Mic, Camera, RouteLabel, Route,
    VolumeLabel, Volume, Value, Stable, Aec, Lens, Quality, Eco, Mute, Meter, Preview,
    Capture, Detail, Reject, Main, Quit, Mirror, Guide, Count
};
enum Face { Normal, Small, Bold, Heading, Logo, FaceCount };
enum Style { Plain, Selected, Primary, Danger };
struct Control {
    HWND hwnd{};
    wstring text;
    RECT pos{};
    Face face = Normal;
    COLORREF ink = Ink;
    Style style = Plain;
    bool placed = false, visible = false, enabled = true;
};
struct Choice { const char* key; const wchar_t* label; };
constexpr Choice Routes[] = {
    {"system", L"跟随 Windows"}, {"phone", L"仅手机"},
    {"pc", L"仅电脑 / 耳机"}, {"both", L"电脑与手机"}
};
constexpr Choice Formats[] = {
    {"auto", L"自动 · 均衡"}, {"720", L"720p"}, {"1080", L"1080p"},
    {"ultra", L"1080p 高码率"}, {"hd60", L"720p · 60 fps"},
    {"fhd60", L"1080p · 60 fps"}, {"uhd30", L"4K · 30 fps"}
};
wstring channels(const Settings& s) {
    wstring text;
    for (auto label : {s.speaker ? L"电脑声音" : L"", s.mic ? L"麦克风" : L"",
                       s.camera ? L"摄像头" : L""}) {
        if (!*label) continue;
        if (!text.empty()) text += L"   ·   ";
        text += label;
    }
    return text;
}
bool sameChannels(const Settings& a,const Settings& b) {
    return a.speaker==b.speaker && a.mic==b.mic && a.camera==b.camera;
}

void fill(HDC dc, RECT area, COLORREF color, int radius = 0) {
    SetDCBrushColor(dc, color);
    HBRUSH brush = static_cast<HBRUSH>(GetStockObject(DC_BRUSH));
    if (radius <= 0) {
        FillRect(dc, &area, brush);
        return;
    }
    auto pen = SelectObject(dc, GetStockObject(NULL_PEN));
    auto old = SelectObject(dc, brush);
    RoundRect(dc, area.left, area.top, area.right, area.bottom, radius * 2, radius * 2);
    SelectObject(dc, old);
    SelectObject(dc, pen);
}

// No imaging library is loaded until the user requests a live picture.
struct Thumbnail {
    ComPtr<IWICImagingFactory> factory;
    std::vector<BYTE> pixels;
    BITMAPINFO dib{};

    void clear() {
        std::vector<BYTE>().swap(pixels);
        factory.Reset();
    }
    void decode(std::vector<uint8_t>& jpeg) {
        pixels.clear();
        if (jpeg.empty() || jpeg.size() > 4 * 1024 * 1024) return;
        if (!factory && FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr,
                CLSCTX_INPROC_SERVER, IID_PPV_ARGS(factory.GetAddressOf())))) return;
        ComPtr<IWICStream> stream;
        ComPtr<IWICBitmapDecoder> decoder;
        ComPtr<IWICBitmapFrameDecode> frame;
        ComPtr<IWICFormatConverter> image;
        UINT w{}, h{};
        if (FAILED(factory->CreateStream(&stream)) ||
            FAILED(stream->InitializeFromMemory(jpeg.data(), static_cast<DWORD>(jpeg.size()))) ||
            FAILED(factory->CreateDecoder(GUID_ContainerFormatJpeg, nullptr, &decoder)) ||
            FAILED(decoder->Initialize(stream.Get(), WICDecodeMetadataCacheOnDemand)) ||
            FAILED(decoder->GetFrame(0, &frame)) || FAILED(frame->GetSize(&w, &h)) ||
            w == 0 || h == 0 || w > 2048 || h > 2048 ||
            FAILED(factory->CreateFormatConverter(&image)) ||
            FAILED(image->Initialize(frame.Get(), GUID_WICPixelFormat32bppBGR,
                WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom))) return;
        pixels.resize(w*h*4);
        if (FAILED(image->CopyPixels(nullptr, w*4, w*h*4, pixels.data()))) {
            pixels.clear();
            return;
        }
        dib.bmiHeader = {sizeof(BITMAPINFOHEADER), static_cast<LONG>(w), -static_cast<LONG>(h),
                         1, 32, BI_RGB, 0, 0, 0, 0, 0};
    }
    void paint(HDC dc, RECT area) const {
        fill(dc, area, Ink);
        if (pixels.empty()) {
            SetBkMode(dc, TRANSPARENT);
            SetTextColor(dc, White);
            DrawTextW(dc, L"等待画面", -1, &area, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
            return;
        }
        int w = dib.bmiHeader.biWidth, h = -dib.bmiHeader.biHeight;
        double scale = std::min(double(area.right-area.left)/w, double(area.bottom-area.top)/h);
        int dx = int(w*scale + .5), dy = int(h*scale + .5);
        SetStretchBltMode(dc, COLORONCOLOR);
        StretchDIBits(dc, (area.left+area.right-dx)/2, (area.top+area.bottom-dy)/2,
                      dx, dy, 0, 0, w, h, pixels.data(), &dib, DIB_RGB_COLORS, SRCCOPY);
    }
};

struct Console {
    HINSTANCE instance{};
    HWND window{};
    HICON icon{};
    std::unique_ptr<Host> host;
    std::array<Control, Count> ui{};
    std::array<HFONT, FaceCount> fonts{};
    View state;
    Settings options;
    string setupRoute; // Explicit connection preference, independent of live device changes.
    std::vector<string> formats, routes;
    bool minimized = false, hidden = false, closing = false, arranging = false, preview = false;
    bool tray = false, trayV4 = false, pendingSpecs = false;
    UINT taskbarCreated = 0;
    bool subscribed = false, dragging = false, submitted = false;
    ULONGLONG confirmAfter = 0, nextMeter = 0;
    bool keysWanted = false;
    unsigned keysActive = 0;
    void syncKeys(bool enable) {
        if (keysWanted==enable) return;
        keysWanted=enable;
        keysActive=0;
        for (int key : {VK_VOLUME_UP,VK_VOLUME_DOWN,VK_VOLUME_MUTE}) {
            if (!enable) UnregisterHotKey(window,key);
            else if (RegisterHotKey(window,key,key==VK_VOLUME_MUTE?MOD_NOREPEAT:0,key)) ++keysActive;
        }
    }
    int shownLevel = -1;
    int slider = -1, bottom = 0, previewY = 0, previewH = 0, height = 0, hintH = 42;
    UINT dpi = 96;
    double scale = 1;
    COLORREF dot = Muted;
    Thumbnail thumb;

    ~Console() {
        removeTray();
        host.reset();
        for (auto f : fonts) if (f) DeleteObject(f);
        if (icon) DestroyIcon(icon);
    }
    bool background() const { return minimized || hidden; }
    int px(int units) const { return int(units * scale + .5); }
    RECT box(int x, int y, int w, int h) const {
        return {px(x),px(y),px(x+w),px(y+h)};
    }
    RECT workArea() const {
        MONITORINFO m{};
        m.cbSize = sizeof(m);
        GetMonitorInfoW(MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST), &m);
        return m.rcWork;
    }
    void rescale(UINT value) {
        dpi = value;
        auto area = workArea();
        RECT frame{};
        AdjustWindowRectExForDpi(&frame, WindowStyle, FALSE, 0, dpi);
        scale = std::max(.60, std::min({dpi/96., (area.right-area.left-20.)/Width,
                       (area.bottom-area.top-(frame.bottom-frame.top)-12.)/MaxHeight}));
        const int size[] = {14, 13, 15, 19, 23};
        auto old = fonts;
        for (int i=0;i<FaceCount;++i)
            fonts[i] = CreateFontW(-px(size[i]),0,0,0,i>=Bold ? FW_SEMIBOLD : FW_NORMAL,
                FALSE,FALSE,FALSE,DEFAULT_CHARSET,OUT_DEFAULT_PRECIS,CLIP_DEFAULT_PRECIS,
                CLEARTYPE_QUALITY,DEFAULT_PITCH,L"Microsoft YaHei UI");
        for (auto& c : ui)
            if (c.hwnd) SendMessageW(c.hwnd, WM_SETFONT, WPARAM(fonts[c.face]), TRUE);
        for (auto f : old) if (f) DeleteObject(f);
        height = 0;
    }
    void resize(int units) {
        if (background() || height == units) return;
        RECT r = box(0,0,Width,units), old{}, a = workArea();
        AdjustWindowRectExForDpi(&r, WindowStyle, FALSE, 0, dpi);
        GetWindowRect(window,&old);
        int w=r.right-r.left, h=r.bottom-r.top;
        int x=old.left, y=old.top;
        if (!IsWindowVisible(window)) {
            x = (a.left + a.right - w) / 2;
            y = (a.top + a.bottom - h) / 2;
        }
        x = std::clamp(x, int(a.left), std::max(int(a.left),int(a.right)-w));
        y = std::clamp(y, int(a.top), std::max(int(a.top),int(a.bottom)-h));
        height = units;
        SetWindowPos(window,nullptr,x,y,w,h,SWP_NOZORDER | SWP_NOACTIVATE);
    }
    LRESULT send(Item id, UINT msg, WPARAM w=0, LPARAM l=0) const {
        return SendMessageW(ui[id].hwnd, msg, w, l);
    }
    void add(Item id, const wchar_t* kind, DWORD style, const wchar_t* name,
             Face face=Normal, COLORREF color=Ink) {
        auto& c=ui[id];
        c.hwnd = CreateWindowExW(0,kind,name,WS_CHILD | style,0,0,0,0,window,
            HMENU(INT_PTR(100+id)),instance,nullptr);
        if (!c.hwnd) throw std::runtime_error("control");
        c.face=face;
        c.ink=color;
        c.text=name;
        send(id,WM_SETFONT,WPARAM(fonts[face]));
    }
    void build() {
        rescale(GetDpiForWindow(window));
        auto label=[&](Item id,const wchar_t* name=L"",Face font=Normal,COLORREF color=Ink) {
            DWORD style=(id==Hint || id==Detail) ? SS_EDITCONTROL : SS_CENTERIMAGE | SS_ENDELLIPSIS;
            add(id,L"STATIC",style|SS_NOPREFIX,name,font,color);
        };
        auto button=[&](Item id,const wchar_t* name) {
            add(id,L"BUTTON",WS_TABSTOP|BS_OWNERDRAW,name,id==Main ? Bold : Normal);
        };
        auto check=[&](Item id,const wchar_t* name,bool value) {
            const bool tile=(id==Speaker || id==Mic || id==Camera);
            add(id,L"BUTTON",WS_TABSTOP|BS_AUTOCHECKBOX|(tile ? BS_PUSHLIKE : 0),name);
            send(id,BM_SETCHECK,value ? BST_CHECKED : BST_UNCHECKED);
        };
        auto combo=[&](Item id,const wchar_t* name) {
            add(id,L"COMBOBOX",WS_TABSTOP|CBS_DROPDOWNLIST|WS_VSCROLL,name);
        };
        label(Brand,L"TriLink",Logo);
        label(Version,L"0.14.1",Small,Muted);
        button(Specs,L"检测规格");
        button(Web,L"网页版");
        label(Title,L"",Heading);
        label(Hint,L"",Small,Muted);
        label(Section,L"",Bold);
        check(Speaker,L"电脑声音",options.speaker);
        check(Mic,L"麦克风",options.mic);
        check(Camera,L"摄像头",options.camera);
        label(RouteLabel,L"声音输出");
        combo(Route,L"声音输出");
        label(VolumeLabel,L"手机音量");
        add(Volume,TRACKBAR_CLASSW,WS_TABSTOP|TBS_NOTICKS,L"手机音量");
        send(Volume,TBM_SETRANGE,FALSE,MAKELPARAM(0,100));
        send(Volume,TBM_SETPAGESIZE,0,5);
        label(Value,L"",Small,Teal);
        check(Stable,L"优先连续播放  ·  关闭后固定 48 kHz",options.stable);
        check(Aec,L"回声消除与降噪",options.aec);
        combo(Lens,L"镜头");
        for (auto* name : {L"后置镜头",L"前置镜头"}) send(Lens,CB_ADDSTRING,0,LPARAM(name));
        send(Lens,CB_SETCURSEL,0);
        combo(Quality,L"画质");
        check(Eco,L"省电模式  ·  最高 15 fps",options.eco);
        check(Mirror,L"水平镜像  ·  预览和虚拟摄像头",options.mirror);
        button(Mute,L"静音麦克风");
        label(Meter,L"",Small,Muted);
        button(Preview,L"显示预览");
        label(Capture,L"",Small,Muted);
        label(Detail,L"",Small,Muted);
        button(Reject,L"拒绝");
        button(Main,L"连接手机");
        button(Quit,L"退出");
        button(Guide,L"配置指引");
    }
    void text(Item id, const wstring& value) {
        auto& c=ui[id];
        if (c.text==value) return;
        c.text=value;
        SetWindowTextW(c.hwnd,value.c_str());
    }
    void button(Item id, const wstring& value, Style style) {
        auto& c=ui[id];
        if (c.style!=style) {
            c.style=style;
            InvalidateRect(c.hwnd,nullptr,FALSE);
        }
        text(id,value);
    }
    void place(Item id, int x, int y, int w, int h, bool enabled=true) {
        auto& c=ui[id];
        c.placed=true;
        if (enabled!=c.enabled) {
            c.enabled=enabled;
            EnableWindow(c.hwnd,enabled);
        }
        auto pos=box(x,y,w,h);
        if (!c.visible || !EqualRect(&c.pos,&pos)) {
            c.pos=pos;
            c.visible=true;
            SetWindowPos(c.hwnd,nullptr,pos.left,pos.top,pos.right-pos.left,pos.bottom-pos.top,
                         SWP_NOZORDER|SWP_NOACTIVATE|SWP_SHOWWINDOW);
        }
    }
    int wrappedHeight(const wstring& value) const {
        HDC dc=GetDC(window);
        if (!dc) return 42;
        auto old=SelectObject(dc,fonts[Small]);
        RECT bounds=box(0,0,Inner,0);
        DrawTextW(dc,value.c_str(),-1,&bounds,DT_CALCRECT|DT_WORDBREAK|DT_NOPREFIX|DT_EDITCONTROL);
        SelectObject(dc,old);
        ReleaseDC(window,dc);
        return std::clamp(int(bounds.bottom/scale)+2,21,105);
    }
    int comboRow(Item id, int preferred) const {
        // Windows sizes the selection field separately from the drop-down list.
        RECT field{};
        GetWindowRect(ui[id].hwnd,&field);
        return std::max(preferred,int((field.bottom-field.top)/scale)+7);
    }
    template<size_t N, class Allowed>
    void choices(Item id,const Choice (&specs)[N],std::vector<string>& list,string& selected,
                 const char* fallback,Allowed allowed) {
        if (ui[id].visible && send(id,CB_GETDROPPEDSTATE)) return;
        std::vector<string> keys;
        for (const auto& spec : specs) if (allowed(string(spec.key))) keys.emplace_back(spec.key);
        if (keys!=list) {
            send(id,CB_RESETCONTENT);
            for (const auto& spec : specs)
                if (std::find(keys.begin(),keys.end(),spec.key)!=keys.end())
                    send(id,CB_ADDSTRING,0,LPARAM(spec.label));
            list=std::move(keys);
        }
        auto index=std::find(list.begin(),list.end(),selected);
        if (index==list.end()) {
            selected=fallback;
            index=std::find(list.begin(),list.end(),selected);
        }
        if (index!=list.end() && send(id,CB_GETCURSEL)!=index-list.begin())
            send(id,CB_SETCURSEL,index-list.begin());
    }

    bool addTray() {
        if (tray || closing) return tray;
        NOTIFYICONDATAW data{};
        data.cbSize=sizeof(data);
        data.hWnd=window;
        data.uID=1;
        data.uFlags=NIF_ICON|NIF_MESSAGE|NIF_TIP|NIF_SHOWTIP;
        data.uCallbackMessage=TrayMessage;
        data.hIcon=icon ? icon : LoadIconW(nullptr,IDI_APPLICATION);
        wcscpy_s(data.szTip,L"TriLink · 单击打开，右键断开或退出");
        // Explorer can rebroadcast TaskbarCreated while retaining an existing icon.
        if (!Shell_NotifyIconW(NIM_ADD,&data) && !Shell_NotifyIconW(NIM_MODIFY,&data)) return false;
        tray=true;
        data.uVersion=NOTIFYICON_VERSION_4;
        trayV4=Shell_NotifyIconW(NIM_SETVERSION,&data)!=FALSE;
        return true;
    }
    void removeTray() {
        if (!tray) return;
        tray=false;
        NOTIFYICONDATAW data{};
        data.cbSize=sizeof(data);
        data.hWnd=window;
        data.uID=1;
        Shell_NotifyIconW(NIM_DELETE,&data);
    }
    static HRESULT CALLBACK guideLink(HWND dialog,UINT msg,WPARAM,LPARAM l,LONG_PTR) {
        if(msg!=TDN_HYPERLINK_CLICKED||!l)return S_OK;
        const auto id=reinterpret_cast<const wchar_t*>(l);
        // Never open URLs supplied by a device, browser or environment variable.
        const wchar_t* url=nullptr;
        if(!wcscmp(id,L"adb"))url=L"https://developer.android.com/tools/releases/platform-tools";
        if(!wcscmp(id,L"usb"))url=L"https://developer.android.com/tools/adb";
        if(!wcscmp(id,L"vb"))url=L"https://vb-audio.com/Cable/";
        if(!wcscmp(id,L"obs"))url=L"https://obsproject.com/download";
        if(url&&INT_PTR(ShellExecuteW(dialog,L"open",url,nullptr,nullptr,SW_SHOWNORMAL))<=32)
            MessageBoxW(dialog,url,L"请在浏览器中打开官方页面",MB_OK|MB_ICONINFORMATION);
        return S_OK;
    }
    bool needCable() const {
        return options.speaker&&options.route=="system"&&!state.cable;
    }
    bool needsSetup() const {
        return !state.adb||!state.issue.empty()||needCable();
    }
    void guide(){
        wstring tips;
        auto add=[&](const wchar_t* tip){
            if(!tips.empty())tips+=L"\n\n";
            tips+=tip;
        };
        if(!state.adb||state.issue=="adb")
            add(L"USB 连接需要 ADB\n从 <a href=\"adb\">Google 官方平台工具</a> 下载 Windows 版。解压后将同一版本的 adb.exe、AdbWinApi.dll 和 AdbWinUsbApi.dll 放在 TriLink 目录下的 app\\tools 中。");
        else if(state.issue=="apk")
            add(L"安装安卓客户端\n将随附的 TriLink.apk 复制到手机，核对来源后在手机上安装并打开。已安装时请检查当前用户是否已启用它。也可在电脑端点「网页版」，选择手机网页版。");
        else if(state.issue=="multiple")
            add(L"选择手机\n只保留要使用的那台安卓手机，断开其他手机后再检测。");
        else if(!state.issue.empty())
            add(L"连接手机\n使用支持数据传输的 USB 线。在安卓开发者选项中开启 USB 调试，解锁后仅授权可信电脑。离线时请重新插拔，仍无法识别时检查手机厂商的 USB 驱动。\n<a href=\"usb\">查看 Google 的 USB 调试说明</a>");
        if((options.mic&&!state.micCable)||needCable())
            add(L"VB-CABLE 虚拟声卡\n从 <a href=\"vb\">VB-Audio 官网</a> 下载 Windows 版。解压并核对来源后，以管理员身份运行 VBCABLE_Setup_x64.exe，选择 Install Driver，按厂商说明重启。已安装时检查标准虚拟扬声器是否启用。会议应用的麦克风选 CABLE Output。");
        if(options.camera&&!state.obs)
            add(L"虚拟摄像头\n只看预览可跳过。要在会议中使用，请从 <a href=\"obs\">OBS 官网</a> 安装 Windows 版 OBS Studio，保留虚拟摄像头组件。在会议应用里选择 OBS Virtual Camera。");
        if(tips.empty())return;
        TASKDIALOG_BUTTON retry{101,L"重新检测"};
        TASKDIALOGCONFIG cfg{};cfg.cbSize=sizeof(cfg);cfg.hwndParent=window;
        cfg.pszWindowTitle=L"TriLink · 配置指引";
        cfg.pszMainInstruction=L"完成所需配置后，点「重新检测」";
        cfg.dwFlags=TDF_ALLOW_DIALOG_CANCELLATION|TDF_ENABLE_HYPERLINKS|TDF_POSITION_RELATIVE_TO_WINDOW;
        cfg.dwCommonButtons=TDCBF_CLOSE_BUTTON;cfg.nDefaultButton=IDCLOSE;
        cfg.cButtons=1;cfg.pButtons=&retry;cfg.pszContent=tips.c_str();cfg.pfCallback=guideLink;
        int selected=0;
        if(FAILED(TaskDialogIndirect(&cfg,&selected,nullptr,nullptr))){
            MessageBoxW(window,L"请查看 TriLink 目录中的「先读我.txt」，按需配置后重新检测。",L"TriLink",MB_OK);
        }else if(selected==101&&host&&!closing)host->recheck();
    }
    void showSpecs() {
        pendingSpecs=false;
        const wstring content=!state.specs.empty() ? state.specs :
            !state.note.empty() ? state.note : L"请检查 USB 连接，解锁手机并重试。";
        MessageBoxW(window,content.c_str(),L"TriLink · 手机规格",
                    MB_OK|(state.specs.empty()?MB_ICONWARNING:MB_ICONINFORMATION));
    }
    void restore() {
        if (closing || !host) return;
        if (hidden) {
            ShowWindow(window,IsIconic(window)?SW_RESTORE:SW_SHOW);
            hidden=false;
            minimized=false;
            removeTray();
            update(true);
        } else if (IsIconic(window)) ShowWindow(window,SW_RESTORE);
        SetForegroundWindow(GetLastActivePopup(window));
        if (pendingSpecs && !background()) showSpecs();
    }
    void hide() {
        if (!host || hidden || closing) return;
        if (!taskbarCreated || !addTray()) {
            if (MessageBoxW(window,L"无法创建通知区域图标。退出会断开连接并恢复电脑声音，确定退出？",
                            L"TriLink",MB_ICONWARNING|MB_YESNO|MB_DEFBUTTON2)==IDYES) close();
            return;
        }
        hidden=true;
        dragging=false;
        syncPreview();
        ShowWindow(window,SW_HIDE);
    }
    void trayMenu(WPARAM position) {
        HMENU menu=CreatePopupMenu();
        if (!menu) { restore(); return; }
        POINT point{SHORT(LOWORD(position)),SHORT(HIWORD(position))};
        if (!trayV4 || (point.x==-1 && point.y==-1)) GetCursorPos(&point);
        auto current=host->view();
        bool connected=current.reconnecting || (current.phase!="idle" && current.phase!="closing");
        AppendMenuW(menu,MF_STRING,TrayOpen,L"打开 TriLink");
        SetMenuDefaultItem(menu,TrayOpen,FALSE);
        AppendMenuW(menu,MF_STRING|(connected?MF_ENABLED:MF_GRAYED),TrayStop,
                    current.reconnecting ? L"取消重连" : L"断开连接");
        AppendMenuW(menu,MF_SEPARATOR,0,nullptr);
        AppendMenuW(menu,MF_STRING,TrayQuit,L"退出 TriLink");
        SetForegroundWindow(window);
        UINT command=TrackPopupMenuEx(menu,TPM_RETURNCMD|TPM_NONOTIFY|TPM_RIGHTBUTTON,
                                      point.x,point.y,window,nullptr);
        DestroyMenu(menu);
        PostMessageW(window,WM_NULL,0,0);
        if (closing || !host || !IsWindow(window)) return;
        if (command==TrayOpen) restore();
        if (command==TrayQuit) close();
        if (command==TrayStop && connected) {
            auto latest=host->view();
            if (latest.pair==current.pair && latest.reconnecting==current.reconnecting) host->stop();
        }
    }
    void syncPreview() {
        bool want = preview && !background() && !closing && state.live &&
                    state.phase=="active" && state.opt.camera;
        if (want == subscribed) return;
        subscribed=want;
        if (!want) {
            thumb.clear();
        }
        host->preview(want);
    }
    void syncLevel(bool force=false) {
        if (background() || !state.live || state.phase!="active") return;
        const auto now=GetTickCount64();
        if (state.opt.mic && (force || (!state.muted && shownLevel!=state.micLevel &&
            (now>=nextMeter || !state.micLevel)))) {
            shownLevel=state.micLevel;
            nextMeter=now+350;
            wstring value=state.meterOnly ? L"仅测电平" : L"麦克风";
            value += state.muted ? L"  ·  已静音" : L"   "+std::to_wstring(std::clamp(state.micLevel,0,100))+L"%";
            text(Meter,value);
        }
        if (state.opt.speaker && state.systemVolume>=0 && !dragging) {
            if (slider!=state.systemVolume) {
                slider=std::clamp(state.systemVolume,0,100);
                send(Volume,TBM_SETPOS,TRUE,slider);
            }
            text(Value,state.speakerMuted ? L"静音" : std::to_wstring(slider)+L"%");
        }
    }
    void syncButtons(const Settings& opt) const {
        for (auto id : {Speaker,Mic,Camera}) {
            bool on=id==Speaker ? opt.speaker : id==Mic ? opt.mic : opt.camera;
            if ((send(id,BM_GETCHECK)==BST_CHECKED)!=on)
                send(id,BM_SETCHECK,on ? BST_CHECKED : BST_UNCHECKED);
        }
    }
    void arrange() {
        if (arranging || background() || closing || !host) return;
        arranging=true;
        for (auto& c : ui) c.placed=false;
        const bool setup=state.phase=="idle" && !state.reconnecting;
        const bool busy=state.busy || submitted || state.switching;
        const bool waiting=state.phase=="waiting";
        const bool live=state.phase=="active" && (state.live || state.switching);
        if (setup) {
            options.route=setupRoute.empty() ? (state.cable ? "system" : "phone") : setupRoute;
            if (options.mic && options.route=="system") options.route="phone";
        }
        const Settings& opt=setup ? options : state.opt;
        const auto selected=channels(opt);
        const bool check=setup&&!state.checking&&needsSetup();
        const bool guideVisible=check||(setup&&!state.checking&&
            ((opt.mic&&!state.micCable)||(opt.camera&&!state.obs)));
        const auto oldDot=dot;
        int oldBottom=bottom, oldY=previewY, oldHint=hintH;
        dot=Muted;
        wstring title, hint;
        if (state.reconnecting) {
            title=L"正在重连";
            hint=L"请接回原来的手机，连接恢复后将继续传输。";
            dot=Amber;
        } else if (setup) {
            title=busy ? L"正在准备" : L"等待连接";
            hint=L"请用 USB 数据线连接手机，解锁并允许 USB 调试。";
            if (state.checking) { title=L"正在检测环境";hint=L"正在检查所需组件…"; }
            else if (busy) { hint=L"正在与手机通信，请稍候。"; dot=Amber; }
            else if (check) {
                title=!state.adb ? L"需要配置 ADB" : state.issue=="apk" ? L"需要手机端" :
                      state.issue.empty()? L"需要虚拟声卡" : L"请检查 USB 连接";
                if(state.issue.empty())hint=L"跟随 Windows 需要 VB-CABLE，直接选「仅手机」无需安装。";
                dot=Amber;
            }
            else if (selected.empty()) hint=L"请至少选择一项功能。";
        } else if (waiting) {
            title=L"配对码   " + state.pair;
            hint=L"请与手机核对配对码和下方功能，一致后再同意连接。";
            dot=Amber;
        } else if (state.switching) {
            title=L"正在切换功能";
            hint=L"正在等待手机确认，下方显示当前使用的功能。";
            dot=Amber;
        } else if (live) {
            title=L"已连接";
            dot=Teal;
            hint=state.native ? L"USB  ·  Android 客户端" : L"USB  ·  手机网页版";
            if (opt.speaker) {
                if (state.route=="phone") hint=L"声音由手机播放，电脑默认输出已临时静音。";
                if (state.route=="both") hint=L"电脑和手机同步播放。";
                if (state.route=="pc") hint=L"当前由电脑播放，手机已暂停。";
                if (state.route=="system") hint=L"已选手机。音量键只调节当前输出设备。";
                if (state.volumeLinked && state.route=="phone" && opt.route=="phone")
                    hint=keysActive==3 ? L"键盘音量键控制手机，电脑保持静音。"
                                       : L"部分音量键被占用，可用下方滑块调节。";
            }
            if (state.blocked) { dot=Amber; hint=L"手机播放受阻，请检查手机上的音频提示。"; }
        } else if (state.phase=="closing") {
            title=L"正在断开";
            hint=L"正在释放设备和恢复电脑声音。";
        } else {
            title=L"正在连接";
            hint=L"正在准备已授权的设备。";
            dot=Amber;
        }
        text(Title,title);
        text(Hint,state.note.empty()?hint:state.note);
        place(Brand,65,10,88,42);
        place(Version,155,18,58,29);
        if (setup) place(Specs,217,14,83,34,!busy);
        place(Web,307,14,69,34,!busy && state.phase!="closing");
        place(Quit,383,14,55,34);
        place(Title,56,84,Inner-20,32);
        hintH=std::max(42,wrappedHeight(ui[Hint].text));
        place(Hint,Inset,119,Inner,hintH);
        text(Section,setup ? L"选择功能" : selected.empty() ? L"USB 连接" :
             live ? L"当前使用    "+selected : selected);
        place(Section,Inset,150+hintH,Inner,28);
        int y=188+hintH;
        const int checkH=std::max(27,int(GetSystemMetricsForDpi(SM_CYMENUCHECK,dpi)/scale)+3);
        wstring detail;
        auto addNote=[&](const wstring& note) {
            if (!detail.empty()) detail+=L"\r\n";
            detail+=note;
        };
        if (setup || live) {
            syncButtons(opt);
            int x=Inset;
            for (auto id : {Speaker,Mic,Camera}) {
                place(id,x,y,120,38,!busy && (setup || state.canSwitch));
                x+=132;
            }
            y+=52;
            if (live && !state.canSwitch && !state.switching)
                addNote(L"连接中切换功能需要手机端 0.9.0 或更高版本。");
        }
        if ((setup || live) && opt.speaker) {
            // A Windows endpoint change updates the selection without sending a route command.
            string route=setup ? opt.route : state.route=="system" ? "phone" : state.route;
            choices(Route,Routes,routes,route,live && state.blocked?"pc":"phone",
                [&](const string& key) {
                    if (key=="system") return setup && !opt.mic;
                    return key!="phone" || !live || !state.blocked || route=="phone";
                });
            if (setup) options.route=route;
            place(RouteLabel,Inset,y,84,28);
            place(Route,126,y,294,170,!busy);
            y+=comboRow(Route,37);
            if (setup) {
                place(Stable,Inset,y,Inner,checkH,!busy);
                y+=checkH+7;
                if (route=="system" && state.cable && !guideVisible)
                    addNote(L"按 Win + Ctrl + V，选「"+(state.cableName.empty() ?
                        wstring(state.micCable ? L"CABLE Input" : L"CABLE In 16ch") : state.cableName)+
                        L"」用手机播放，选耳机切回电脑。");
                if (route=="phone" && !guideVisible)
                    addNote(state.cable&&!opt.mic ?
                        L"连接时切到手机。按 Win + Ctrl + V 可切回耳机。" :
                        L"兼容模式会临时静音电脑。独立输出需要空闲的 VB-CABLE。");
            } else if (state.native && state.systemVolume>=0 && state.route!="pc" && route!="pc") {
                text(VolumeLabel,state.volumeLinked && state.route!="system" ? L"同步音量" : L"手机音量");
                place(VolumeLabel,Inset,y,84,30);
                place(Volume,122,y+1,242,28,!busy);
                place(Value,374,y,46,30);
                y+=39;
            }
            if (live && !state.blocked && !opt.mic && (state.route=="system" || (state.route=="pc" && state.cable)))
                addNote(state.outputName.empty() ? L"按 Win + Ctrl + V 切换手机和电脑耳机。" :
                    L"Win + Ctrl + V   ·   "+state.outputName);
        }
        if (setup && opt.mic) {
            place(Aec,Inset,y,Inner,checkH,!busy);
            y+=checkH+7;
            if (!state.checking&&!state.micCable) addNote(L"未检测到标准 VB-CABLE，麦克风仅显示电平。");
        }
        if (setup && opt.camera) {
            const auto& available = opt.lens=="user" ? state.front : state.rear;
            choices(Quality,Formats,formats,options.quality,"auto",[&](const string& key) {
                if (key=="auto") return true;
                bool extra=key=="hd60" || key=="fhd60" || key=="uhd30";
                if (extra && opt.eco) return false;
                if (available.empty()) return !extra;
                return std::find(available.begin(),available.end(),key)!=available.end();
            });
            place(Lens,Inset,y+3,166,124,!busy);
            place(Quality,214,y+3,206,265,!busy);
            y+=3+comboRow(Quality,33);
            place(Eco,Inset,y,Inner,checkH,!busy);
            y+=checkH+7;
            if (!state.checking&&!state.obs) addNote(L"未检测到 OBS 虚拟摄像头，目前仅可预览。");
        }
        if (live && opt.mic) {
            button(Mute,state.muted ? L"取消静音" : L"静音麦克风",state.muted ? Selected : Plain);
            place(Mute,Inset,y,136,34,!busy);
            place(Meter,188,y,232,34);
            y+=43;
        }
        if (live && opt.camera) {
            button(Preview,preview ? L"关闭预览" : L"显示预览",preview ? Selected : Plain);
            place(Preview,Inset,y,136,34,!busy);
            text(Capture,state.capture.empty() ? state.videoLabel : state.capture);
            place(Capture,188,y,232,34);
            y+=43;
            if (!state.videoStatus.empty()) addNote(state.videoStatus);
        }
        if ((setup || live) && opt.camera) {
            if ((send(Mirror,BM_GETCHECK)==BST_CHECKED)!=opt.mirror)
                send(Mirror,BM_SETCHECK,opt.mirror ? BST_CHECKED : BST_UNCHECKED);
            place(Mirror,Inset,y,Inner,checkH,!busy);
            y+=checkH+7;
        }
        if (!setup && !live && opt.camera && !state.videoLabel.empty()) addNote(state.videoLabel);
        if (waiting && opt.speaker) {
            for (const auto& r : Routes)
                if (opt.route==r.key) addNote(wstring(L"声音输出    ")+r.label);
        }
        if (!detail.empty()) {
            int block=wrappedHeight(detail);
            text(Detail,detail);
            place(Detail,Inset,y+3,Inner,block);
            y+=block+6;
        }
        syncPreview();
        syncLevel(true);
        previewY=subscribed ? y+4 : 0;
        if (previewY) {
            previewH=std::clamp(MaxHeight-previewY-90,36,216);
            y=previewY+previewH;
        }
        bottom=y+10;
        y=bottom+16;
        if (waiting) {
            button(Reject,L"拒绝",Danger);
            place(Reject,18,y,124,46,!submitted);
            button(Main,L"同意连接",Primary);
            place(Main,154,y,284,46,!submitted);
        } else {
            const bool stop=!setup;
            if(guideVisible) {
                button(Guide,L"配置指引",check?Primary:Plain);
                place(Guide,18,y,130,46,!busy);
            }
            button(Main,state.reconnecting ? L"取消重连" : stop ? L"断开连接" :
                        busy ? L"请稍候…" : check ? L"重新检测" : L"连接手机",
                        stop ? Danger : check ? Plain : Primary);
            place(Main,guideVisible?160:18,y,guideVisible?278:420,46,setup ? (!busy && (check||!selected.empty())) :
                  (!submitted && state.phase!="closing"));
        }
        for (auto& c : ui) {
            if (c.visible && !c.placed) {
                c.visible=false;
                ShowWindow(c.hwnd,SW_HIDE);
            }
        }
        resize(y+64);
        if (oldBottom!=bottom || oldY!=previewY || oldHint!=hintH)
            InvalidateRect(window,nullptr,FALSE);
        else if (oldDot!=dot) {
            RECT indicator=box(Inset,95,10,10);
            InvalidateRect(window,&indicator,FALSE);
        }
        arranging=false;
    }
    void update(bool force=false) {
        if (closing || background() || !host) return;
        View next=host->view();
        if (state.route!=next.route || state.outputName!=next.outputName ||
            state.opt.route!=next.opt.route || state.opt.speaker!=next.opt.speaker) {
            dragging=false;
            if (GetCapture()==ui[Volume].hwnd) {
                arranging=true;
                SendMessageW(ui[Volume].hwnd,WM_CANCELMODE,0,0);
                arranging=false;
            }
            slider=-1;
        }
        if (state.phase!=next.phase || state.pair!=next.pair) {
            dragging=false;
            slider=-1;
            if (next.phase=="waiting") confirmAfter=GetTickCount64()+420;
            if (state.pair!=next.pair || next.phase=="idle" || next.phase=="waiting") preview=false;
        }
        if (!next.opt.camera) preview=false;
        if (state.live && next.live && state.pair==next.pair) {
            if (state.opt.mic && !next.opt.mic) options.mic=false;
            if (state.opt.camera && !next.opt.camera) options.camera=false;
        }
        const bool captureChanged=state.capture!=next.capture;
        // Audio heartbeats that only changed a meter don't need a layout pass.
        const bool layout=force || submitted || state.phase!=next.phase || state.pair!=next.pair ||
            state.note!=next.note || state.busy!=next.busy || state.reconnecting!=next.reconnecting ||
            state.videoLabel!=next.videoLabel || state.videoStatus!=next.videoStatus ||
            state.live!=next.live || state.blocked!=next.blocked || state.volumeLinked!=next.volumeLinked ||
            state.muted!=next.muted || state.route!=next.route || state.opt.route!=next.opt.route ||
            state.outputName!=next.outputName ||
            state.opt.mirror!=next.opt.mirror || state.meterOnly!=next.meterOnly || state.native!=next.native ||
            state.switching!=next.switching || state.canSwitch!=next.canSwitch ||
            !sameChannels(state.opt,next.opt) ||
            state.obs!=next.obs || state.cable!=next.cable || state.cableName!=next.cableName || state.front!=next.front ||
            state.adb!=next.adb || state.micCable!=next.micCable || state.checking!=next.checking || state.issue!=next.issue ||
            state.rear!=next.rear || (state.systemVolume<0)!=(next.systemVolume<0);
        state=std::move(next);
        submitted=false;
        if (layout) arrange();
        else {
            if (captureChanged && ui[Capture].visible)
                text(Capture,state.capture.empty() ? state.videoLabel : state.capture);
            syncLevel();
        }
    }
    void volumeChanged(UINT code) {
        if (!state.live || !state.native || !ui[Volume].visible || !ui[Volume].enabled || closing) return;
        int value=int(send(Volume,TBM_GETPOS));
        if (slider!=value) {
            slider=value;
            text(Value,std::to_wstring(value)+L"%");
            dragging=true;
        }
        if ((code==TB_ENDTRACK || code==TB_THUMBPOSITION) && dragging) {
            dragging=false;
            host->volume(value);
            // A route switch may have rejected the edit.
            PostMessageW(window,HOST_CHANGED,0,0);
        }
    }
    void changeChannel(Item id, bool enable) {
        // The checked tiles always represent the phone's acknowledged channels.
        syncButtons(state.opt);
        if (!state.live || !state.canSwitch || state.switching || state.busy || submitted) return;
        const auto pair=state.pair;
        const auto previous=state.opt;
        const auto output=state.route;
        Settings target=previous;
        if (id==Mic) target.mic=enable;
        if (id==Camera) target.camera=enable;
        if (id==Speaker) target.speaker=enable;
        if (sameChannels(previous,target)) return;
        const bool disconnect=!target.mic && !target.camera && !target.speaker;
        const wchar_t* question=nullptr;
        if (disconnect) question=L"关闭最后一项功能会断开手机连接，确定断开？";
        else if (enable && id==Mic) {
            question=L"打开手机麦克风并将声音传到这台电脑？\n首次使用请在手机上授权。";
            if (target.speaker && output=="system")
                question=L"打开手机麦克风并将声音传到这台电脑？\n为避免 VB-CABLE 冲突，「仅手机」会改用临时静音电脑的兼容模式。\n首次使用请在手机上授权。";
            if (target.speaker && output=="pc" && state.micCable)
                question=L"打开手机麦克风并将声音传到这台电脑？\n麦克风将使用 VB-CABLE，声音仍由电脑播放。\n首次使用请在手机上授权。";
        } else if (enable && id==Camera) {
            question=target.lens=="user" ? L"打开手机前置摄像头并将画面传到这台电脑？\n首次使用请在手机上授权。" :
                                           L"打开手机后置摄像头并将画面传到这台电脑？\n首次使用请在手机上授权。";
        }
        if (question && MessageBoxW(window,question,L"TriLink · 切换功能",
                MB_ICONQUESTION|MB_YESNO|MB_DEFBUTTON2)!=IDYES) return;
        if (closing || !host || !IsWindow(window)) return;
        // A message box pumps messages. Never apply a stale selection to a
        // replacement connection or restore a channel turned off from the web.
        auto current=host->view();
        if (current.phase=="active" && current.live && current.canSwitch &&
            !current.busy && !current.switching && !current.reconnecting &&
            current.pair==pair && sameChannels(current.opt,previous) &&
            (id!=Mic || !enable || !target.speaker || current.route==output) &&
            current.opt.route==previous.route && current.opt.lens==previous.lens) {
            if (disconnect) host->stop();
            else host->channels(target);
        }
        update(true);
    }
    void command(Item id,UINT code) {
        if (closing || background() || arranging || !host || !ui[id].visible || !ui[id].enabled) return;
        if (id==Route || id==Lens || id==Quality) {
            // choices() defers external changes while the drop-down is open.
            if (id==Route && code==CBN_CLOSEUP) PostMessageW(window,RefreshRoute,0,0);
            if (code!=CBN_SELCHANGE) return;
            size_t i=size_t(send(id,CB_GETCURSEL));
            if (id==Route && i<routes.size()) {
                if (state.live) {
                    host->route(routes[i]);
                    return;
                }
                setupRoute=routes[i];
            } else if (id==Lens && i<2) options.lens=i==0 ? "environment" : "user";
            else if (id==Quality && i<formats.size()) options.quality=formats[i];
            arrange();
            return;
        }
        if (code!=BN_CLICKED) return;
        const bool checked=(id==Mic || id==Speaker || id==Camera ||
            id==Stable || id==Aec || id==Eco || id==Mirror) && send(id,BM_GETCHECK)==BST_CHECKED;
        if ((id==Mic || id==Speaker || id==Camera) && state.phase=="active") {
            changeChannel(id,checked);
            return;
        }
        switch (id) {
        case Speaker: options.speaker=checked; break;
        case Mic:
            options.mic=checked;
            break;
        case Camera:
            options.camera=checked;
            break;
        case Stable: options.stable=checked; break;
        case Eco: options.eco=checked; break;
        case Mirror:
            if (state.phase=="idle") options.mirror=checked;
            else if (state.live && state.opt.camera) {
                host->change("mirror",checked?"1":"0");
                update(true);
                return;
            }
            break;
        case Aec: options.aec=checked; break;
        case Guide: guide();return;
        case Specs: host->scan(true); break;
        case Web: host->web(); break;
        case Quit: close(); return;
        case Mute: host->mute(!state.muted); break;
        case Preview: preview=!preview; break;
        case Reject:
            submitted=true;
            host->stop();
            break;
        case Main:
            if (state.phase=="waiting" && GetTickCount64()<confirmAfter) return;
            if(state.phase=="idle"&&!state.reconnecting&&needsSetup()){host->recheck();return;}
            submitted=true;
            if (state.reconnecting) host->stop();
            else if (state.phase=="idle") host->connect(options);
            else if (state.phase=="waiting") host->allow(state.pair);
            else host->stop();
            break;
        default: return;
        }
        arrange();
    }

    void drawButton(Item id,HDC dc,RECT rect,bool pressed,bool focus) const {
        const auto& c=ui[id];
        const bool tile=id==Speaker || id==Mic || id==Camera;
        const bool checked=tile && send(id,BM_GETCHECK)==BST_CHECKED;
        const bool selected=checked || c.style==Selected;
        COLORREF bg=selected ? Mint : RGB(239,244,247), fg=selected ? Teal : Ink;
        if (c.style==Primary) { bg=Teal; fg=White; }
        if (c.style==Danger) { bg=Rose; fg=Red; }
        if (!c.enabled) { bg=Subtle; fg=Muted; }
        else if (pressed) bg=c.style==Primary ? Deep : Line;
        int saved=SaveDC(dc);
        fill(dc,rect,(id==Main || id==Reject || id==Guide)?Paper:White);
        if (checked) {
            fill(dc,rect,Teal,px(9));
            InflateRect(&rect,-1,-1);
        }
        fill(dc,rect,bg,px(8));
        SetBkMode(dc,TRANSPARENT);
        SetTextColor(dc,fg);
        SelectObject(dc,fonts[c.face]);
        wstring label=(checked ? L"✓  " : L"")+c.text;
        DrawTextW(dc,label.c_str(),-1,&rect,DT_SINGLELINE|DT_CENTER|DT_VCENTER|DT_NOPREFIX);
        if (focus) {
            InflateRect(&rect,-px(4),-px(4));
            DrawFocusRect(dc,&rect);
        }
        RestoreDC(dc,saved);
    }
    void paint() const {
        PAINTSTRUCT ps{};
        HDC dc=BeginPaint(window,&ps);
        if (!dc) return;
        RECT picture=box(Inset,previewY,Inner,previewH);
        if (!previewY || !EqualRect(&ps.rcPaint,&picture)) {
            fill(dc,ps.rcPaint,Paper);
            fill(dc,box(0,0,Width,62),White);
            if (icon) DrawIconEx(dc,px(18),px(13),icon,px(36),px(36),0,nullptr,DI_NORMAL);
            fill(dc,box(18,74,Width-36,54+hintH),White,px(13));
            fill(dc,box(Inset,95,10,10),dot,px(5));
            fill(dc,box(18,140+hintH,Width-36,bottom-140-hintH),White,px(13));
        }
        if (previewY && RectVisible(dc,&picture)) {
            auto old=SelectObject(dc,fonts[Normal]);
            thumb.paint(dc,picture);
            SelectObject(dc,old);
        }
        EndPaint(window,&ps);
    }
    void close() {
        if (closing) return;
        closing=true;
        syncKeys(false);
        removeTray();
        if (!host) { DestroyWindow(window); return; }
        if (!background()) {
            text(Title,L"正在退出");
            text(Hint,L"正在释放设备和恢复电脑声音。");
            EnableWindow(window,FALSE);
        }
        host->shutdown(); // Window outlives the last worker; HOST_EXIT completes closure.
    }
    LRESULT message(UINT msg,WPARAM w,LPARAM l) {
        if (taskbarCreated && msg==taskbarCreated) {
            tray=false;
            if (hidden && !closing && !addTray()) restore();
            return 0;
        }
        switch (msg) {
        case WM_CLOSE: hide(); return 0;
        case RestoreMessage: restore(); return 0;
        case RefreshRoute: arrange(); return 0;
        case ExitMessage: close(); return 0;
        case TrayMessage:
            if (tray && hidden && !closing && host) {
                UINT event=LOWORD(l);
                if (event==WM_LBUTTONUP || event==NIN_KEYSELECT || event==NIN_SELECT) restore();
                else if (event==WM_CONTEXTMENU || (!trayV4 && event==WM_RBUTTONUP)) trayMenu(w);
            }
            return 0;
        case WM_QUERYENDSESSION: return TRUE;
        case WM_ENDSESSION:
            if (w) {
                close();
                // Windows can terminate the process immediately after this reply.
                // Join the host here so the original audio endpoint is restored.
                host.reset();
                if (IsWindow(window)) DestroyWindow(window);
            }
            return 0;
        case WM_DESTROY: syncKeys(false); removeTray(); PostQuitMessage(0); return 0;
        case HOST_EXIT: DestroyWindow(window); return 0;
        case HOST_PREVIEW: {
            if (closing || !host) return 0;
            auto frame=host->takePreview();
            if (frame && subscribed && !background() && previewY) {
                thumb.decode(*frame);
                RECT rect=box(Inset,previewY,Inner,previewH);
                InvalidateRect(window,&rect,FALSE);
            }
            return 0;
        }
        case HOST_CHANGED: {
            if (closing || !host) return 0;
            host->beginUpdate();
            syncKeys(host->volumeKeys());
            update();
            return 0;
        }
        case WM_HOTKEY:
            if (keysWanted && host && !closing && w==HIWORD(l)) host->volumeKey(UINT(w));
            return 0;
        case WM_APPCOMMAND:
            // Some media controls target the foreground window directly.
            if (const UINT key=volumeButton(l); key && keysWanted && host && !closing && host->volumeKeys()) {
                host->volumeKey(key);
                return TRUE;
            }
            break;
        case HOST_SPECS:
            if (host && !closing) {
                if (background()) pendingSpecs=true;
                else { update(); showSpecs(); }
            }
            return 0;
        case WM_SIZE:
            if (host && !closing && minimized!=(w==SIZE_MINIMIZED)) {
                minimized=w==SIZE_MINIMIZED;
                if (minimized) {
                    dragging=false;
                    syncPreview();
                } else if (!hidden) {
                    update(true);
                    if (pendingSpecs) showSpecs();
                }
            }
            return 0;
        case WM_DPICHANGED:
            if (host && !closing) {
                auto pos=reinterpret_cast<RECT*>(l);
                SetWindowPos(window,nullptr,pos->left,pos->top,0,0,SWP_NOSIZE|SWP_NOZORDER|SWP_NOACTIVATE);
                rescale(HIWORD(w));
                arrange();
                InvalidateRect(window,nullptr,TRUE);
            }
            return 0;
        case WM_COMMAND:
            if (LOWORD(w)>=100 && LOWORD(w)<100+Count && HWND(l)==ui[LOWORD(w)-100].hwnd) {
                command(Item(LOWORD(w)-100),HIWORD(w));
                return 0;
            }
            break;
        case WM_HSCROLL:
            if (l && HWND(l)==ui[Volume].hwnd && !arranging) volumeChanged(LOWORD(w));
            return 0;
        case WM_DRAWITEM:
            if (w>=100 && w<100+Count && l) {
                const auto& d=*reinterpret_cast<DRAWITEMSTRUCT*>(l);
                drawButton(Item(w-100),d.hDC,d.rcItem,(d.itemState&ODS_SELECTED)!=0,
                           (d.itemState&ODS_FOCUS) && !(d.itemState&ODS_NOFOCUSRECT));
                return TRUE;
            }
            break;
        case WM_NOTIFY:
            if (l) {
                const auto& d=*reinterpret_cast<NMCUSTOMDRAW*>(l);
                if (d.hdr.code==NM_CUSTOMDRAW && d.hdr.idFrom>=100+Speaker &&
                    d.hdr.idFrom<=100+Camera && d.dwDrawStage==CDDS_PREPAINT) {
                    drawButton(Item(d.hdr.idFrom-100),d.hdc,d.rc,(d.uItemState&CDIS_SELECTED)!=0,
                               (d.uItemState&CDIS_FOCUS)!=0);
                    return CDRF_SKIPDEFAULT;
                }
            }
            break;
        case WM_CTLCOLORBTN:
        case WM_CTLCOLORSTATIC:
            if (l) {
                const int index=GetDlgCtrlID(HWND(l))-100;
                if (index>=0 && index<Count) {
                    SetTextColor(HDC(w),ui[index].ink);
                    SetBkColor(HDC(w),White);
                    SetBkMode(HDC(w),TRANSPARENT);
                    return LRESULT(GetStockObject(WHITE_BRUSH));
                }
            }
            break;
        case WM_ERASEBKGND: return TRUE;
        case WM_PAINT: paint(); return 0;
        }
        return DefWindowProcW(window,msg,w,l);
    }
    static LRESULT CALLBACK dispatch(HWND hwnd,UINT msg,WPARAM w,LPARAM l) {
        auto self=reinterpret_cast<Console*>(GetWindowLongPtrW(hwnd,GWLP_USERDATA));
        if (msg==WM_NCCREATE) {
            self=static_cast<Console*>(reinterpret_cast<CREATESTRUCTW*>(l)->lpCreateParams);
            self->window=hwnd;
            SetWindowLongPtrW(hwnd,GWLP_USERDATA,LONG_PTR(self));
        }
        if (!self) return DefWindowProcW(hwnd,msg,w,l);
        try {
            return self->message(msg,w,l);
        } catch (...) {
            if (!self->closing) PostMessageW(hwnd,ExitMessage,0,0);
            return 0;
        }
    }
    int run(HINSTANCE module) {
        instance=module;
        wchar_t path[32768]{};
        DWORD n=GetModuleFileNameW(nullptr,path,DWORD(std::size(path)));
        wstring file(path,n);
        file.resize(file.find_last_of(L"\\/")+1);
        file+=L"app\\TriLink.ico";
        icon=HICON(LoadImageW(nullptr,file.c_str(),IMAGE_ICON,0,0,LR_LOADFROMFILE|LR_DEFAULTSIZE));
        taskbarCreated=RegisterWindowMessageW(L"TaskbarCreated");
        INITCOMMONCONTROLSEX cc{sizeof(cc),ICC_BAR_CLASSES|ICC_STANDARD_CLASSES};
        InitCommonControlsEx(&cc);
        WNDCLASSW cls{};
        cls.lpfnWndProc=dispatch;
        cls.hInstance=instance;
        cls.hIcon=icon;
        cls.hCursor=LoadCursorW(nullptr,IDC_ARROW);
        cls.lpszClassName=WindowClass;
        if (!RegisterClassW(&cls) ||
            !CreateWindowExW(0,WindowClass,L"TriLink",WindowStyle,0,0,0,0,nullptr,nullptr,instance,this))
            throw std::runtime_error("window");
        build();
        host=std::make_unique<Host>(window);
        state=host->view();
        arrange();
        SetWindowPos(window,nullptr,0,0,0,0,SWP_SHOWWINDOW|SWP_NOACTIVATE|SWP_NOMOVE|SWP_NOSIZE|SWP_NOZORDER);
        MSG msg{};
        while (GetMessageW(&msg,nullptr,0,0)>0) {
            if (msg.message==WM_KEYDOWN && msg.wParam==VK_RETURN) {
                int id=GetDlgCtrlID(msg.hwnd)-100;
                if (id==Specs || id==Guide || id==Web || id==Preview || id==Mute || id==Main || id==Reject || id==Quit) {
                    if (!(msg.lParam & (1L<<30))) SendMessageW(msg.hwnd,BM_CLICK,0,0);
                    continue;
                }
            }
            if (msg.message<WM_KEYFIRST || msg.message>WM_KEYLAST || !IsDialogMessageW(window,&msg)) {
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
        }
        host.reset();
        UnregisterClassW(WindowClass,instance);
        return static_cast<int>(msg.wParam);
    }
};
} // namespace

int WINAPI wWinMain(HINSTANCE instance,HINSTANCE,PWSTR,int) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    HANDLE singleton=CreateMutexW(nullptr,FALSE,InstanceName);
    if (!singleton) return 1;
    if (GetLastError()==ERROR_ALREADY_EXISTS) {
        if (HWND current=FindWindowW(WindowClass,nullptr)) {
            DWORD pid=0;
            GetWindowThreadProcessId(current,&pid);
            if (pid) AllowSetForegroundWindow(pid);
            if (!PostMessageW(current,RestoreMessage,0,0)) ShowWindowAsync(current,SW_RESTORE);
        }
        CloseHandle(singleton);
        return 0;
    }
    HRESULT hr=RoInitialize(RO_INIT_MULTITHREADED);
    int result=1;
    try {
        if (FAILED(hr)) throw std::runtime_error("COM");
        Console app;
        result=app.run(instance);
    } catch (...) {
        MessageBoxW(nullptr,L"无法初始化 TriLink，请检查程序文件是否完整。",L"TriLink",MB_ICONERROR);
    }
    if (SUCCEEDED(hr)) RoUninitialize();
    CloseHandle(singleton);
    return result;
}
