#define NOMINMAX
#include "readings.hpp"
#include <windowsx.h>
#include <commctrl.h>
#include <shellapi.h>
#include <gdiplus.h>
#include <memory>
#include <thread>

using namespace Gdiplus;
static constexpr wchar_t WindowClass[]=L"PocketBatteryStrip.Window.1";
static constexpr wchar_t Prefs[]=L"Software\\PocketBatteryStrip";
static constexpr UINT ScanDone=WM_APP+1, TrayMessage=WM_APP+2;
static HWND strip,tip,shellList;
static RECT original{},applied{};
static bool reserved=false,attached=false,light=false,onlyLevels=false,busy=false,pending=false,menuOpen=false,exitRequested=false;
static bool linkCurrentG2=false;
static UINT taskbarCreated;
static float scale=1;
static std::vector<Device> devices,visible;
static wstring tipText;
static NOTIFYICONDATAW tray{sizeof tray};
static int cell=79;
static const wchar_t *title=L"外设电量";

static int px(int n) { return int(n*scale+0.5f); }
static DWORD option(const wchar_t *key,DWORD fallback=0) {
    DWORD value=fallback,size=sizeof value;
    RegGetValueW(HKEY_CURRENT_USER,Prefs,key,RRF_RT_REG_DWORD,nullptr,&value,&size);
    return value;
}
static void saveOption(const wchar_t *key,DWORD v) {
    RegSetKeyValueW(HKEY_CURRENT_USER,Prefs,key,REG_DWORD,&v,sizeof v);
}
static wstring percent(const Device &d) {
    return d.level<0?L"—":std::to_wstring(d.level)+L"%";
}
static wstring description(const Device &d) {
    wstring s=d.name+L"    "+percent(d)+L"\n"+d.source;
    if (d.level<0) return s+(d.g2Receiver?L" · 当前无法读取接收器电量，可用蓝牙连接读取":L" · 未上报电量");
    if (d.previous) {
        s+=L" · 上次读数";
        SYSTEMTIME local{},utc{};
        if (d.measured.dwHighDateTime && FileTimeToSystemTime(&d.measured,&utc) &&
            SystemTimeToTzSpecificLocalTime(nullptr,&utc,&local)) {
            wchar_t at[12]; swprintf(at,12,L" %02u:%02u",local.wHour,local.wMinute); s+=at;
        }
    } else if (d.charging) s+=L" · 充电中";
    return s;
}
struct Sample { FILETIME time; DWORD pct; };
static void mergeHistory(Device &d) {
    bool bluetooth=g2Bluetooth(d);
    if (d.key.empty() || (!bluetooth && d.source!=L"2.4 GHz 接收器")) return;
    wstring k=L"Last-"+d.key;
    Sample last{}; DWORD size=sizeof last;
    bool saved=RegGetValueW(HKEY_CURRENT_USER,Prefs,k.c_str(),RRF_RT_REG_BINARY,nullptr,&last,&size)==ERROR_SUCCESS && size==sizeof last && last.pct<=100;
    FILETIME now; GetSystemTimeAsFileTime(&now);
    auto ticks=[](FILETIME t){return (ULONGLONG(t.dwHighDateTime)<<32)|t.dwLowDateTime;};
    auto age=ticks(now)-ticks(last.time);
    if (d.level>=0) {
        d.measured=now;
        if (!saved || (DWORD)d.level!=last.pct || age>600000000ULL) {
            Sample next{now,(DWORD)d.level};
            RegSetKeyValueW(HKEY_CURRENT_USER,Prefs,k.c_str(),REG_BINARY,&next,sizeof next);
        }
    } else if (!bluetooth && saved && age<864000000000ULL) {
        d.level=int(last.pct); d.previous=true; d.measured=last.time; d.charging=false;
    }
}
static void refresh(bool force) {
    if (busy) { pending|=force; return; }
    busy=true;
    LASTINPUTINFO input{sizeof input};
    bool active=force || !GetLastInputInfo(&input) || DWORD(GetTickCount()-input.dwTime)<60000;
    std::thread([active](){
        auto result=std::make_unique<std::vector<Device>>(scan(active));
        for (auto &d:*result) mergeHistory(d);
        if (PostMessageW(strip,ScanDone,0,(LPARAM)result.get())) result.release();
    }).detach();
}
static RECT inParent(HWND wnd) {
    RECT r{}; GetWindowRect(wnd,&r); MapWindowPoints(nullptr,GetParent(wnd),(POINT*)&r,2); return r;
}
static void releaseSpace() {
    if (reserved && IsWindow(shellList)) {
        RECT r=inParent(shellList);
        if (EqualRect(&r,&applied))
            SetWindowPos(shellList,nullptr,original.left,original.top,original.right-original.left,original.bottom-original.top,
                         SWP_NOACTIVATE|SWP_NOZORDER|SWP_ASYNCWINDOWPOS);
    }
    reserved=false; shellList=nullptr;
}
static bool fullscreen(HWND bar,const RECT &screen) {
    HWND fg=GetForegroundWindow();
    if (!fg || fg==bar || fg==strip || IsIconic(fg) || menuOpen) return false;
    wchar_t cls[80]{}; GetClassNameW(fg,cls,80);
    if (!wcscmp(cls,L"Progman") || !wcscmp(cls,L"WorkerW")) return false;
    RECT r{}; GetWindowRect(fg,&r);
    return r.left<=screen.left && r.top<=screen.top && r.right>=screen.right && r.bottom>=screen.bottom;
}
static void place() {
    HWND bar=FindWindowW(L"Shell_TrayWnd",nullptr);
    if (!bar) { releaseSpace(); ShowWindow(strip,SW_HIDE); return; }
    RECT b{}; GetWindowRect(bar,&b);
    MONITORINFO mon{sizeof mon}; GetMonitorInfoW(MonitorFromWindow(bar,MONITOR_DEFAULTTOPRIMARY),&mon);
    RECT screen=mon.rcMonitor,work=mon.rcWork;
    UINT dpi=GetDpiForWindow(bar); scale=(dpi?dpi:96)/96.f;
    int width=px(cell*int(std::max<size_t>(visible.size(),1))+4), height=px(33);
    width=std::min<int>(width,screen.right-screen.left);
    RECT intersection{};
    if (fullscreen(bar,screen) || !IntersectRect(&intersection,&screen,&b) ||
        intersection.bottom-intersection.top<px(8) || intersection.right-intersection.left<px(8)) {
        ShowWindow(strip,SW_HIDE); return;
    }
    HWND rebar=FindWindowExW(bar,nullptr,L"ReBarWindow32",nullptr);
    HWND band=rebar?FindWindowExW(rebar,nullptr,L"MSTaskSwWClass",nullptr):nullptr;
    HWND list=band?FindWindowExW(band,nullptr,L"MSTaskListWClass",nullptr):nullptr;
    if (reserved && list!=shellList) releaseSpace();
    int x=work.right-width-px(5),y=work.bottom-height-px(3);
    attached=false;
    if (list && b.right-b.left>b.bottom-b.top) {
        RECT current=inParent(list),parent{};
        GetClientRect(band,&parent);
        if (!reserved || !EqualRect(&current,&applied)) original=current;
        // Explorer may change its band width while keeping our previous child bounds.
        original.right=parent.right;
        if (original.right-original.left>width+px(100)) {
            applied=original; applied.right-=width+px(4);
            shellList=list;
            if (!EqualRect(&current,&applied))
                SetWindowPos(list,nullptr,applied.left,applied.top,applied.right-applied.left,applied.bottom-applied.top,
                             SWP_NOACTIVATE|SWP_NOZORDER|SWP_ASYNCWINDOWPOS);
            reserved=attached=true;
            POINT pos{applied.right+px(2),(parent.bottom-height)/2};
            ClientToScreen(band,&pos); x=pos.x; y=pos.y;
        } else releaseSpace();
    }
    if (!attached && b.right-b.left>b.bottom-b.top) {
        y=b.top<=screen.top?b.bottom+px(2):b.top-height-px(2);
    }
    RECT cur{}; GetWindowRect(strip,&cur);
    if (cur.left!=x || cur.top!=y || cur.right-cur.left!=width || cur.bottom-cur.top!=height || !IsWindowVisible(strip))
        SetWindowPos(strip,HWND_TOPMOST,x,y,width,height,SWP_NOACTIVATE|SWP_SHOWWINDOW);
    else if (GetForegroundWindow()==bar) SetWindowPos(strip,HWND_TOPMOST,0,0,0,0,SWP_NOMOVE|SWP_NOSIZE|SWP_NOACTIVATE);
}
static void drawString(Graphics &g,const wstring &s,float x,float y,float w,float h,float fs,
                       Color color,bool bold=false,bool middle=false) {
    FontFamily family(L"Segoe UI");
    Font font(&family,fs,bold?FontStyleBold:FontStyleRegular,UnitPixel);
    SolidBrush ink(color); StringFormat fmt; fmt.SetFormatFlags(StringFormatFlagsNoWrap);
    fmt.SetAlignment(middle?StringAlignmentCenter:StringAlignmentNear); fmt.SetLineAlignment(StringAlignmentCenter);
    SolidBrush shadow(light?Color(130,255,255,255):Color(170,0,0,0));
    g.DrawString(s.c_str(),-1,&font,RectF(x+0.5f,y+0.7f,w,h),&fmt,&shadow);
    g.DrawString(s.c_str(),-1,&font,RectF(x,y,w,h),&fmt,&ink);
}
static void glyph(Graphics &g,Kind k,Color c) {
    Pen p(c,1.5f); p.SetStartCap(LineCapRound); p.SetEndCap(LineCapRound); p.SetLineJoin(LineJoinRound);
    if (k==Kind::Mouse) {
        GraphicsPath path; path.AddArc(7,3,13,12,180,180); path.AddArc(7,9,13,12,0,180); path.CloseFigure();
        g.DrawPath(&p,&path); g.DrawLine(&p,13.5f,5.f,13.5f,10.f);
    } else if (k==Kind::Keyboard) {
        g.DrawRectangle(&p,3,7,21,12);
        for(int row=0;row<2;++row) for(int col=0;col<5;++col) g.DrawLine(&p,6+3*col,10+3*row,7+3*col,10+3*row);
        g.DrawLine(&p,9,16,18,16);
    } else if (k==Kind::Headset) {
        g.DrawArc(&p,5,4,17,19,180,180); g.DrawRectangle(&p,5,13,4,7); g.DrawRectangle(&p,18,13,4,7);
    } else {
        Point points[]={{8,7},{19,16},{13,21},{13,3},{19,8},{8,17}}; g.DrawLines(&p,points,6);
    }
}
static void paint(HWND w) {
    PAINTSTRUCT ps; HDC dc=BeginPaint(w,&ps); RECT r; GetClientRect(w,&r);
    int width=r.right,height=r.bottom;
    if (width<=0 || height<=0) {EndPaint(w,&ps);return;}
    BITMAPINFO info{};
    info.bmiHeader.biSize=sizeof(BITMAPINFOHEADER); info.bmiHeader.biWidth=width;
    info.bmiHeader.biHeight=-height; info.bmiHeader.biPlanes=1; info.bmiHeader.biBitCount=32;
    void *pixels=nullptr;
    HDC back=CreateCompatibleDC(dc); HBITMAP bmp=CreateDIBSection(dc,&info,DIB_RGB_COLORS,&pixels,nullptr,0);
    if (!back || !bmp) { if(back) DeleteDC(back); if(bmp) DeleteObject(bmp); EndPaint(w,&ps); return; }
    auto old=SelectObject(back,bmp);
    {
        Bitmap surface(width,height,width*4,PixelFormat32bppPARGB,static_cast<BYTE*>(pixels));
        Graphics g(&surface); g.SetSmoothingMode(SmoothingModeAntiAlias); g.SetTextRenderingHint(TextRenderingHintAntiAliasGridFit);
        Color ink=light?Color(36,44,55):Color(246,248,251);
        Color muted=light?Color(93,105,119):Color(170,181,194);
        Color track=light?Color(205,212,219):Color(77,87,100);
        g.Clear(Color(0,0,0,0)); g.ScaleTransform(scale,scale); g.TranslateTransform(2,0);
        if (visible.empty()) drawString(g,busy?L"正在读取":L"暂无读数",0,0,cell,33,12,muted,false,true);
        for (const auto &d:visible) {
            Color accent=d.kind==Kind::Mouse?(light?Color(0,118,150):Color(93,208,233)):
                         d.kind==Kind::Keyboard?(light?Color(25,112,92):Color(109,219,177)):
                         d.kind==Kind::Headset?(light?Color(164,75,110):Color(246,151,185)):
                         (light?Color(74,96,178):Color(153,177,255));
            if (d.level<0 || d.previous) accent=muted;
            if (d.level>=0 && d.level<=15 && !d.previous) accent=light?Color(183,53,55):Color(255,126,126);
            glyph(g,d.kind,accent);
            drawString(g,d.label,0,21,27,11,8.8f,accent,true,true);
            drawString(g,percent(d),26,2,51,22,16,d.previous?muted:ink);
            SolidBrush rail(track),fill(accent);
            g.FillRectangle(&rail,29,25,39,2);
            if (d.level>=0) g.FillRectangle(&fill,29,25,int((39*d.level+50)/100),2);
            if (d.previous) {Pen p(muted,1.f);g.DrawEllipse(&p,67,4,6,6);g.DrawLine(&p,70,5,70,7);g.DrawLine(&p,70,7,72,8);}
            else if (d.charging) drawString(g,L"+",65,0,11,12,11,accent,true);
            g.TranslateTransform(float(cell),0);
        }
    }
    POINT src{}; SIZE size{width,height}; BLENDFUNCTION blend{AC_SRC_OVER,0,255,AC_SRC_ALPHA};
    UpdateLayeredWindow(w,nullptr,nullptr,&size,back,&src,0,&blend,ULW_ALPHA);
    SelectObject(back,old); DeleteObject(bmp); DeleteDC(back); EndPaint(w,&ps);
}
static wstring linkedHeadset(const Device &receiver) {
    wchar_t name[64]{}; DWORD n=sizeof name;
    RegGetValueW(HKEY_CURRENT_USER,Prefs,(L"G2Link-"+receiver.key).c_str(),RRF_RT_REG_SZ,nullptr,name,&n);
    return name;
}
static const Device *uniqueG2(bool receiver) {
    const Device *found=nullptr;
    for (const auto &d:devices) if (receiver?d.g2Receiver:g2Bluetooth(d) && d.level>=0 && !d.key.empty()) {
        if (found) return nullptr;
        found=&d;
    }
    return found;
}
static bool bindG2() {
    auto rx=uniqueG2(true), bt=uniqueG2(false);
    if (!rx || !bt) return false;
    return RegSetKeyValueW(HKEY_CURRENT_USER,Prefs,(L"G2Link-"+rx->key).c_str(),REG_SZ,
                           bt->key.c_str(),DWORD((bt->key.size()+1)*sizeof(wchar_t)))==ERROR_SUCCESS;
}
static std::vector<Device> displayDevices() {
    std::vector<Device> rows;
    for (auto d:devices) {
        if (d.g2Receiver && d.level<0) {
            wstring key=linkedHeadset(d);
            if (!key.empty()) {
                bool live=std::any_of(devices.begin(),devices.end(),[&](const Device &bt){
                    return g2Bluetooth(bt) && bt.key==key && bt.level>=0;
                });
                if (live) continue;
                Sample last{}; DWORD size=sizeof last; FILETIME now;GetSystemTimeAsFileTime(&now);
                auto ticks=[](FILETIME t){return (ULONGLONG(t.dwHighDateTime)<<32)|t.dwLowDateTime;};
                if (RegGetValueW(HKEY_CURRENT_USER,Prefs,(L"Last-"+key).c_str(),RRF_RT_REG_BINARY,nullptr,&last,&size)==ERROR_SUCCESS &&
                    size==sizeof last && last.pct<=100 && ticks(now)-ticks(last.time)<864000000000ULL) {
                    d.level=last.pct;d.previous=true;d.measured=last.time;d.source=L"蓝牙历史记录 · 接收器已插入";
                }
            }
        }
        rows.push_back(std::move(d));
    }
    return rows;
}
static void rebuild() {
    visible.clear();
    auto rows=displayDevices();
    for (auto &d:rows) if (!onlyLevels || d.level>=0) visible.push_back(d);
    wstring s;
    for (auto &d:rows) { if (!s.empty()) s+=L"\n\n"; s+=description(d); }
    tipText=s.empty()?L"暂无外设电量 · 右键刷新":s;
    place(); InvalidateRect(strip,nullptr,FALSE);
}
static void showMenu() {
    if (menuOpen) return;
    menuOpen=true;
    HMENU m=CreatePopupMenu();
    for (const auto &d:displayDevices()) {
        wstring line=description(d); std::replace(line.begin(),line.end(),L'\n',L' ');
        AppendMenuW(m,MF_STRING|MF_GRAYED,0,line.c_str());
    }
    if (!devices.empty()) AppendMenuW(m,MF_SEPARATOR,0,nullptr);
    AppendMenuW(m,MF_STRING,1,L"立即刷新");
    AppendMenuW(m,MF_STRING|(onlyLevels?MF_CHECKED:0),2,L"只显示有电量的设备");
    auto rx=uniqueG2(true),bt=uniqueG2(false);
    bool linked=rx && !linkedHeadset(*rx).empty();
    if (rx) AppendMenuW(m,MF_STRING|(linked?MF_CHECKED:0)|(!linked && !bt?MF_GRAYED:0),4,L"G2 切回接收器时保留蓝牙读数");
    AppendMenuW(m,MF_SEPARATOR,0,nullptr);
    AppendMenuW(m,MF_STRING,3,L"退出电量条");
    SetForegroundWindow(strip); POINT pos; GetCursorPos(&pos);
    int choice=TrackPopupMenu(m,TPM_RETURNCMD|TPM_NONOTIFY|TPM_RIGHTBUTTON,pos.x,pos.y,0,strip,nullptr);
    DestroyMenu(m); menuOpen=false; PostMessageW(strip,WM_NULL,0,0);
    if (choice==1) refresh(true);
    if (choice==2) {onlyLevels=!onlyLevels; saveOption(L"OnlyLevels",onlyLevels);rebuild();}
    if (choice==3) PostMessageW(strip,WM_CLOSE,0,0);
    if (choice==4) {
        if (linked) {
            auto current=uniqueG2(true);
            if (current) RegDeleteKeyValueW(HKEY_CURRENT_USER,Prefs,(L"G2Link-"+current->key).c_str());
        } else bindG2();
        rebuild();
    }
}
static void theme() {
    DWORD v=0,n=sizeof v;
    RegGetValueW(HKEY_CURRENT_USER,L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",L"SystemUsesLightTheme",
                 RRF_RT_REG_DWORD,nullptr,&v,&n);
    light=v!=0;
}
static LRESULT CALLBACK proc(HWND w,UINT msg,WPARAM wp,LPARAM lp) {
    if (taskbarCreated && msg==taskbarCreated) { Shell_NotifyIconW(NIM_ADD,&tray);place();return 0; }
    switch(msg) {
    case WM_PAINT: paint(w); return 0;
    case WM_ERASEBKGND: return 1;
    case WM_MOUSEACTIVATE: return MA_NOACTIVATE;
    case WM_LBUTTONUP: case WM_RBUTTONUP: showMenu(); return 0;
    case TrayMessage: if (lp==WM_RBUTTONUP || lp==WM_LBUTTONUP) showMenu(); return 0;
    case WM_DISPLAYCHANGE: case WM_DPICHANGED: place();InvalidateRect(w,nullptr,FALSE);return 0;
    case WM_SETTINGCHANGE: theme();InvalidateRect(w,nullptr,FALSE);return 0;
    case WM_TIMER:
        if (wp==1) place();
        if (wp==2) refresh(false);
        if (wp==3) {KillTimer(w,3);refresh(true);}
        return 0;
    case WM_DEVICECHANGE: case WM_POWERBROADCAST: SetTimer(w,3,1500,nullptr);return TRUE;
    case WM_NOTIFY: {
        auto hdr=(NMHDR*)lp;
        if (hdr->code==TTN_GETDISPINFOW) ((NMTTDISPINFOW*)lp)->lpszText=const_cast<wchar_t*>(tipText.c_str());
        return 0;
    }
    case ScanDone: {
        std::unique_ptr<std::vector<Device>> found((std::vector<Device>*)lp);
        devices=std::move(*found); busy=false;
        if (linkCurrentG2) {bindG2(); linkCurrentG2=false;}
        if (exitRequested) {DestroyWindow(w);return 0;}
        rebuild();
        if (pending) {pending=false;refresh(true);}
        return 0;
    }
    case WM_CLOSE:
        if (busy) {exitRequested=true; KillTimer(w,1);KillTimer(w,2);KillTimer(w,3);releaseSpace();ShowWindow(w,SW_HIDE);}
        else DestroyWindow(w);
        return 0;
    case WM_DESTROY: releaseSpace();Shell_NotifyIconW(NIM_DELETE,&tray);PostQuitMessage(0);return 0;
    }
    return DefWindowProcW(w,msg,wp,lp);
}
int WINAPI wWinMain(HINSTANCE instance,HINSTANCE,LPWSTR args,int) {
    Handle singleton{CreateMutexW(nullptr,FALSE,L"Local\\PocketBatteryStrip.v1")};
    if (GetLastError()==ERROR_ALREADY_EXISTS) {
        HWND existing=FindWindowW(WindowClass,nullptr);if(existing) PostMessageW(existing,WM_TIMER,3,0);return 0;
    }
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    INITCOMMONCONTROLSEX cc{sizeof cc,ICC_WIN95_CLASSES};InitCommonControlsEx(&cc);
    GdiplusStartupInput input; ULONG_PTR graphics; if(GdiplusStartup(&graphics,&input,nullptr)!=Ok) return 1;
    WNDCLASSEXW wc{sizeof wc};wc.hInstance=instance;wc.lpszClassName=WindowClass;wc.lpfnWndProc=proc;
    wc.hCursor=LoadCursorW(nullptr,IDC_ARROW);RegisterClassExW(&wc);
    strip=CreateWindowExW(WS_EX_LAYERED|WS_EX_NOACTIVATE|WS_EX_TOOLWINDOW|WS_EX_TOPMOST,WindowClass,title,WS_POPUP,0,0,1,1,nullptr,nullptr,instance,nullptr);
    if (!strip) return 2;
    linkCurrentG2=wcscmp(args,L"--link-current-g2")==0;
    theme();onlyLevels=option(L"OnlyLevels")!=0;
    tip=CreateWindowExW(WS_EX_TOPMOST,TOOLTIPS_CLASSW,nullptr,WS_POPUP|TTS_ALWAYSTIP|TTS_NOPREFIX,CW_USEDEFAULT,CW_USEDEFAULT,CW_USEDEFAULT,CW_USEDEFAULT,strip,nullptr,instance,nullptr);
    TOOLINFOW ti{sizeof ti};ti.uFlags=TTF_IDISHWND|TTF_SUBCLASS;ti.hwnd=strip;ti.uId=(UINT_PTR)strip;ti.lpszText=LPSTR_TEXTCALLBACKW;
    SendMessageW(tip,TTM_ADDTOOLW,0,(LPARAM)&ti);SendMessageW(tip,TTM_SETMAXTIPWIDTH,0,480);
    tray.hWnd=strip;tray.uID=1;tray.uFlags=NIF_TIP|NIF_ICON|NIF_MESSAGE;tray.uCallbackMessage=TrayMessage;
    tray.hIcon=LoadIconW(instance,MAKEINTRESOURCEW(1));wcscpy(tray.szTip,title);
    Shell_NotifyIconW(NIM_ADD,&tray);taskbarCreated=RegisterWindowMessageW(L"TaskbarCreated");
    SetTimer(strip,1,1800,nullptr);SetTimer(strip,2,60000,nullptr);refresh(true);rebuild();
    MSG m;while(GetMessageW(&m,nullptr,0,0)>0) { TranslateMessage(&m);DispatchMessageW(&m); }
    GdiplusShutdown(graphics);return 0;
}
