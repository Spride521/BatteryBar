#pragma once
#include <windows.h>
#include <setupapi.h>
extern "C" {
#include <hidsdi.h>
}
#include <bluetoothapis.h>
#include <bluetoothleapis.h>
#include <initguid.h>
#include <devpkey.h>
#include <algorithm>
#include <array>
#include <cwctype>
#include <functional>
#include <map>
#include <string>
#include <vector>

using std::wstring;
using Bytes = std::vector<BYTE>;
enum class Kind { Mouse, Keyboard, Headset, Bluetooth };
struct Device {
    wstring name, label, source;
    Kind kind = Kind::Bluetooth;
    int level = -1;
    bool charging = false;
    wstring key;
    bool previous=false;
    FILETIME measured{};
    bool g2Receiver=false;
};
static wstring upper(wstring name) {
    std::transform(name.begin(),name.end(),name.begin(),[](wchar_t c){return wchar_t(towupper(c));});
    return name;
}
static bool g2Bluetooth(const Device &d) {
    if (d.source!=L"蓝牙") return false;
    auto s=upper(d.name);
    s.erase(std::remove_if(s.begin(),s.end(),[](wchar_t c){return iswspace(c)!=0;}),s.end());
    return s==L"HECATEG2无线版" || s==L"HECATEG2WIRELESS";
}
static wstring shortLabel(const wstring &name,const wstring &fallback) {
    auto s=upper(name);
    for (size_t i=0;i<s.size();) {
        if (s[i]<L'A'||s[i]>L'Z') {++i;continue;}
        size_t start=i;
        while (i<s.size() && s[i]>=L'A' && s[i]<=L'Z') ++i;
        size_t letters=i;
        while (i<s.size() && s[i]>=L'0' && s[i]<=L'9') ++i;
        if (i>letters && i-start<=4) return s.substr(start,i-start);
    }
    return s.empty()?fallback:s.substr(0,std::min<size_t>(3,s.size()));
}
struct Handle {
    HANDLE h;
    ~Handle() { if (h && h != INVALID_HANDLE_VALUE) CloseHandle(h); }
    explicit operator bool() const { return h && h != INVALID_HANDLE_VALUE; }
};
struct DeviceSet {
    HDEVINFO h;
    ~DeviceSet() { if (h != INVALID_HANDLE_VALUE) SetupDiDestroyDeviceInfoList(h); }
};

static bool property(HDEVINFO set, SP_DEVINFO_DATA &node, const DEVPROPKEY &key,
                     void *dst, DWORD size, DEVPROPTYPE expected) {
    DEVPROPTYPE type = 0;
    return SetupDiGetDevicePropertyW(set, &node, &key, &type, (BYTE*)dst, size, nullptr, 0) && type == expected;
}
static wstring deviceName(HDEVINFO set, SP_DEVINFO_DATA &node) {
    wchar_t name[512]{};
    if (!property(set,node,DEVPKEY_Device_FriendlyName,name,sizeof name,DEVPROP_TYPE_STRING))
        property(set,node,DEVPKEY_Device_BusReportedDeviceDesc,name,sizeof name,DEVPROP_TYPE_STRING);
    return name;
}
static wstring container(HDEVINFO set, SP_DEVINFO_DATA &node) {
    GUID id{};
    if (!property(set,node,DEVPKEY_Device_ContainerId,&id,sizeof id,DEVPROP_TYPE_GUID) ||
        IsEqualGUID(id,GUID_NULL)) return {};
    wchar_t formatted[40]{};
    StringFromGUID2(id,formatted,40);
    return formatted;
}
template<class Callback>
static void interfaces(const GUID &guid, Callback visit) {
    DeviceSet set{SetupDiGetClassDevsW(&guid,nullptr,nullptr,DIGCF_PRESENT|DIGCF_DEVICEINTERFACE)};
    SP_DEVICE_INTERFACE_DATA iface{sizeof iface};
    for (DWORD i=0; SetupDiEnumDeviceInterfaces(set.h,nullptr,&guid,i,&iface); ++i) {
        DWORD required=0;
        SetupDiGetDeviceInterfaceDetailW(set.h,&iface,nullptr,0,&required,nullptr);
        if (!required) continue;
        Bytes storage(required);
        auto detail = reinterpret_cast<SP_DEVICE_INTERFACE_DETAIL_DATA_W*>(storage.data());
        detail->cbSize=sizeof *detail;
        SP_DEVINFO_DATA node{sizeof node};
        if (SetupDiGetDeviceInterfaceDetailW(set.h,&iface,detail,required,nullptr,&node))
            visit(detail->DevicePath,set.h,node);
    }
}
// Bound each HID transfer, including the completion of a cancellation before releasing its buffer.
static bool transfer(HANDLE device, Bytes &frame, bool sending, DWORD timeout) {
    Handle event{CreateEventW(nullptr,TRUE,FALSE,nullptr)};
    if (!event) return false;
    OVERLAPPED ov{}; ov.hEvent=event.h;
    DWORD size=(DWORD)frame.size(), done=0;
    BOOL ok = sending ? WriteFile(device,frame.data(),size,&done,&ov)
                      : ReadFile(device,frame.data(),size,&done,&ov);
    if (!ok) {
        if (GetLastError()!=ERROR_IO_PENDING) return false;
        if (WaitForSingleObject(event.h,timeout)!=WAIT_OBJECT_0) {
            CancelIoEx(device,&ov);
            GetOverlappedResult(device,&ov,&done,TRUE);
            return false;
        }
        if (!GetOverlappedResult(device,&ov,&done,FALSE)) return false;
    }
    if (!sending) frame.resize(done);
    return sending ? done==size : done>0;
}
static bool queryMouse(HANDLE h, Device &device) {
    Bytes query(64); query[0]=0x4d; query[1]=1; query[2]=1; query[5]=9; query[8]=8;
    for (int retry=0; retry<2; ++retry) {
        if (!transfer(h,query,true,250)) continue;
        ULONGLONG end=GetTickCount64()+400;
        while (GetTickCount64()<end) {
            Bytes r(64);
            if (!transfer(h,r,false,150)) break;
            if (r.size()<22 || r[0]!=0x4d || r[4]!=0 || r[5]!=9 || r[3]<14 ||
                size_t(8+r[3])>=r.size() || r[8]!=0x37 || r[9]!=0x38) continue;
            BYTE checksum=0;
            for (int i=2;i<8+r[3];++i) checksum^=r[i];
            if (checksum!=r[8+r[3]] || !r[18] || r[20]>100) continue;
            device.level=r[20]; device.charging=r[19]==1; return true;
        }
    }
    return false;
}
static bool queryKeyboard(HANDLE h,Device &device) {
    // The receiver echoes the request sequence. An unmodified request is not a level.
    auto power=[&](BYTE seq) {
        Bytes query(64); query[0]=4; query[1]=seq; query[3]=0x1a;
        if (!transfer(h,query,true,250)) return false;
        ULONGLONG end=GetTickCount64()+600;
        while (GetTickCount64()<end) {
            Bytes r(64);
            if (!transfer(h,r,false,400)) break;
            if (r.size()<10 || !std::equal(query.begin(),query.begin()+4,r.begin()) ||
                r[8]>100 || r[9]>2 || r==query) continue;
            device.level=r[8]; device.charging=r[9]!=0; return true;
        }
        return false;
    };
    if (power(33)) return true;
    // The Z87 web driver reads the LED map and two info pages before power_info.
    for (int i=0;i<16;++i) {
        Bytes frame(64);
        frame[0]=4; frame[1]=BYTE(i+1); frame[3]=i<14?0x1b:0x03;
        frame[4]=i==15?0x0e:0x18;
        unsigned offset=i<14?i*0x18:i==15?0x18:0;
        frame[5]=BYTE(offset); frame[6]=BYTE(offset>>8);
        if (!transfer(h,frame,true,200)) return false;
        Sleep(15);
        Bytes ack(64); transfer(h,ack,false,75);
    }
    return power(17);
}
static const DEVPROPKEY batteryKey={{0x104ea319,0x6ee2,0x4701,{0xbd,0x47,0x8d,0xdb,0xf4,0x25,0xbb,0xe5}},2};
static int systemBattery(HDEVINFO set,SP_DEVINFO_DATA &node) {
    DWORD raw=0,bytes=0; DEVPROPTYPE type=0;
    if (!SetupDiGetDevicePropertyW(set,&node,&batteryKey,&type,(BYTE*)&raw,sizeof raw,&bytes,0)) return -1;
    if (!((type==DEVPROP_TYPE_BYTE && bytes==1) ||
          ((type==DEVPROP_TYPE_UINT32 || type==DEVPROP_TYPE_INT32) && bytes==4))) return -1;
    return raw<=100?int(raw):-1;
}
static int standardHidBattery(const wchar_t *path) {
    Handle info{CreateFileW(path,0,FILE_SHARE_READ|FILE_SHARE_WRITE,nullptr,OPEN_EXISTING,0,nullptr)};
    PHIDP_PREPARSED_DATA prep=nullptr;
    if (!info || !HidD_GetPreparsedData(info.h,&prep)) return -1;
    HIDP_CAPS caps{}; HidP_GetCaps(prep,&caps);
    int result=-1;
    for (HIDP_REPORT_TYPE type:{HidP_Feature,HidP_Input}) {
        USHORT n=type==HidP_Feature?caps.NumberFeatureValueCaps:caps.NumberInputValueCaps;
        USHORT size=type==HidP_Feature?caps.FeatureReportByteLength:caps.InputReportByteLength;
        if (!n || !size) continue;
        std::vector<HIDP_VALUE_CAPS> descriptors(n);
        if (HidP_GetValueCaps(type,descriptors.data(),&n,prep)!=HIDP_STATUS_SUCCESS) continue;
        for (const auto &c:descriptors) {
            USAGE usage=c.UsagePage==6?0x20:c.UsagePage==0x85?0x64:0;
            if (!usage || c.LogicalMin!=0 || c.LogicalMax<2) continue;
            if (c.IsRange ? usage<c.Range.UsageMin || usage>c.Range.UsageMax : usage!=c.NotRange.Usage) continue;
            Handle read{CreateFileW(path,GENERIC_READ,3,nullptr,OPEN_EXISTING,0,nullptr)};
            HANDLE handle=read?read.h:info.h;
            Bytes bytes(size); bytes[0]=c.ReportID;
            BOOL ok=type==HidP_Feature?HidD_GetFeature(handle,bytes.data(),size):HidD_GetInputReport(handle,bytes.data(),size);
            ULONG raw=0;
            if (ok && HidP_GetUsageValue(type,c.UsagePage,c.LinkCollection,usage,&raw,prep,(PCHAR)bytes.data(),size)==HIDP_STATUS_SUCCESS &&
                raw<=(ULONG)c.LogicalMax)
                result=int((100ULL*raw+c.LogicalMax/2)/c.LogicalMax);
            if (result>=0) break;
        }
        if (result>=0) break;
    }
    HidD_FreePreparsedData(prep);
    return result;
}
static void receivers(std::vector<Device> &out,bool poll) {
    GUID hid; HidD_GetHidGuid(&hid);
    std::map<wstring,Device> seen;
    interfaces(hid,[&](const wchar_t *path,HDEVINFO set,SP_DEVINFO_DATA &node) {
        wstring p(path);
        bool mouse=false;
        for (auto id:{L"1018",L"1014",L"1016",L"102c",L"102d"})
            if (p.find(wstring(L"vid_3837&pid_")+id)!=wstring::npos) mouse=true;
        bool keyboard=p.find(L"vid_373b&pid_1012")!=wstring::npos;
        bool headset=p.find(L"vid_35bb&pid_a209")!=wstring::npos;
        int standard=systemBattery(set,node);
        if (standard<0 && !(mouse||keyboard)) standard=standardHidBattery(path);
        if (!(mouse||keyboard||headset) && standard<0) return;
        wstring key=container(set,node);
        if (key.empty()) key=path;
        Device &d=seen[key];
        d.key=key;
        d.kind=mouse?Kind::Mouse:keyboard?Kind::Keyboard:Kind::Headset;
        d.label=mouse?L"A7":keyboard?L"Z87":L"G2";
        d.name=mouse?L"MCHOSE 鼠标":keyboard?L"ATK Z87":L"HECATE G2 无线版";
        d.g2Receiver=headset;
        Handle info{CreateFileW(path,0,3,nullptr,OPEN_EXISTING,0,nullptr)};
        wchar_t model[128]{};
        if (info && HidD_GetProductString(info.h,model,sizeof model) && model[0]) d.name=model;
        if (mouse) d.label=shortLabel(d.name,L"鼠标");
        d.source=L"2.4 GHz 接收器";
        if (standard>=0) {
            d.level=standard;
            if (!(mouse||keyboard||headset)) {
                d.kind=Kind::Bluetooth; d.source=L"HID";
                if (!model[0]) d.name=deviceName(set,node);
                d.label=shortLabel(d.name,L"HID");
            }
        }
        if (!poll || headset || d.level>=0) return;
        Handle dev{CreateFileW(path,GENERIC_READ|GENERIC_WRITE,FILE_SHARE_READ|FILE_SHARE_WRITE,nullptr,OPEN_EXISTING,FILE_FLAG_OVERLAPPED,nullptr)};
        if (!dev) return;
        PHIDP_PREPARSED_DATA parsed=nullptr;
        if (!HidD_GetPreparsedData(dev.h,&parsed)) return;
        HIDP_CAPS caps{}; auto status=HidP_GetCaps(parsed,&caps);
        HidD_FreePreparsedData(parsed);
        if (status!=HIDP_STATUS_SUCCESS || caps.InputReportByteLength!=64 || caps.OutputReportByteLength!=64) return;
        if (mouse && caps.UsagePage==0xff01 && caps.Usage==1) queryMouse(dev.h,d);
        if (keyboard && caps.UsagePage==0xff1c && caps.Usage==0x92) queryKeyboard(dev.h,d);
    });
    for (const auto &it:seen) out.push_back(it.second);
}

static const GUID batteryService={0x180f,0,0x1000,{0x80,0x00,0x00,0x80,0x5f,0x9b,0x34,0xfb}};
static int bleBattery(const wchar_t *path) {
    Handle dev{CreateFileW(path,GENERIC_READ,FILE_SHARE_READ|FILE_SHARE_WRITE,nullptr,OPEN_EXISTING,0,nullptr)};
    if (!dev) return -1;
    USHORT n=0;
    BluetoothGATTGetCharacteristics(dev.h,nullptr,0,nullptr,&n,0);
    if (!n || n>128) return -1;
    std::vector<BTH_LE_GATT_CHARACTERISTIC> chars(n);
    if (FAILED(BluetoothGATTGetCharacteristics(dev.h,nullptr,n,chars.data(),&n,0))) return -1;
    for (const auto &c:chars) {
        if (!c.IsReadable || !c.CharacteristicUuid.IsShortUuid || c.CharacteristicUuid.Value.ShortUuid!=0x2a19) continue;
        alignas(BTH_LE_GATT_CHARACTERISTIC_VALUE) BYTE bytes[64]{};
        auto value=reinterpret_cast<PBTH_LE_GATT_CHARACTERISTIC_VALUE>(bytes);
        auto characteristic=c;
        if (SUCCEEDED(BluetoothGATTGetCharacteristicValue(dev.h,&characteristic,sizeof bytes,value,nullptr,BLUETOOTH_GATT_FLAG_FORCE_READ_FROM_DEVICE))
            && value->DataSize==1 && value->Data[0]<=100) return value->Data[0];
    }
    return -1;
}
static std::map<wstring,wstring> connectedClassic() {
    std::map<wstring,wstring> result;
    BLUETOOTH_DEVICE_SEARCH_PARAMS search{sizeof search};
    search.fReturnConnected=TRUE;
    BLUETOOTH_DEVICE_INFO device{sizeof device};
    auto finder=BluetoothFindFirstDevice(&search,&device);
    if (finder) {
        do {
            if (!device.fConnected) continue;
            wchar_t addr[16]; swprintf(addr,16,L"%012llX",device.Address.ullLong);
            result[addr]=device.szName;
        } while (BluetoothFindNextDevice(finder,&device));
        BluetoothFindDeviceClose(finder);
    }
    return result;
}
static void bluetooth(std::vector<Device> &out) {
    struct Group { wstring name,addr; int pct=-1; bool live=false,ble=false,bt=false; };
    std::map<wstring,Group> groups;
    auto classic=connectedClassic();
    DeviceSet set{SetupDiGetClassDevsW(nullptr,nullptr,nullptr,DIGCF_ALLCLASSES|DIGCF_PRESENT)};
    SP_DEVINFO_DATA node{sizeof node};
    for (DWORD i=0; SetupDiEnumDeviceInfo(set.h,i,&node); ++i) {
        wchar_t instance[512]{};
        if (!SetupDiGetDeviceInstanceIdW(set.h,&node,instance,512,nullptr)) continue;
        wstring id(instance);
        int value=systemBattery(set.h,node);
        bool has=value>=0;
        bool root=id.rfind(L"BTHENUM\\DEV_",0)==0 || id.rfind(L"BTHLE\\DEV_",0)==0;
        if (!root && !has) continue;
        wstring key=container(set.h,node);
        if (key.empty()) continue;
        Group &g=groups[key];
        if (has) g.pct=value;
        if (!root) continue;
        g.bt=true;
        g.name=deviceName(set.h,node); g.addr=id.substr(id.find(L"DEV_")+4,12);
        g.ble=id.rfind(L"BTHLE",0)==0;
        DEVPROP_BOOLEAN active=0;
        g.live=classic.count(g.addr) || (property(set.h,node,DEVPKEY_DeviceContainer_IsConnected,&active,1,DEVPROP_TYPE_BOOLEAN) && active);
    }
    interfaces(batteryService,[&](const wchar_t *path,HDEVINFO s,SP_DEVINFO_DATA &node) {
        wstring key=container(s,node);
        if (key.empty()) return;
        int v=bleBattery(path);
        if (v<0) return;
        Group &g=groups[key]; g.bt=g.live=g.ble=true; g.pct=v;
        if (g.name.empty()) g.name=deviceName(s,node);
    });
    for (auto &entry:groups) {
        auto &g=entry.second;
        if (!g.bt) continue;
        // For BLE a Windows battery property may exist even when connection state is unavailable.
        if (!g.live && !(g.ble && g.pct>=0)) continue;
        wstring name=g.name.empty()?L"蓝牙设备":g.name;
        out.push_back({name,L"BT",g.live?L"蓝牙":L"蓝牙 · 系统记录",Kind::Bluetooth,g.pct,false,entry.first,!g.live});
        classic.erase(g.addr);
    }
    for (const auto &entry:classic) out.push_back({entry.second,L"BT",L"蓝牙",Kind::Bluetooth,-1});
}
static std::vector<Device> scan(bool poll=true) {
    std::vector<Device> result;
    receivers(result,poll); bluetooth(result);
    for (auto &d:result) if (d.source.rfind(L"蓝牙",0)==0) {
        d.label=shortLabel(d.name,L"BT");
        auto s=upper(d.name);
        if (g2Bluetooth(d) || s.find(L"HEADSET")!=wstring::npos || s.find(L"耳机")!=wstring::npos) d.kind=Kind::Headset;
        else if (s.find(L"MOUSE")!=wstring::npos || s.find(L"鼠标")!=wstring::npos) d.kind=Kind::Mouse;
        else if (s.find(L"KEYBOARD")!=wstring::npos || s.find(L"键盘")!=wstring::npos) d.kind=Kind::Keyboard;
    }
    // A Bluetooth HID interface can expose the same physical battery through both APIs.
    for (auto &bt:result) if (bt.source.rfind(L"蓝牙",0)==0 && !bt.key.empty()) {
        for (const auto &hid:result) if (hid.source==L"HID" && hid.key==bt.key && bt.level<0)
            bt.level=hid.level;
    }
    std::vector<wstring> bluetoothKeys;
    for (const auto &d:result) if(d.source.rfind(L"蓝牙",0)==0 && !d.key.empty()) bluetoothKeys.push_back(d.key);
    result.erase(std::remove_if(result.begin(),result.end(),[&](const Device &d){
        return d.source==L"HID" && std::find(bluetoothKeys.begin(),bluetoothKeys.end(),d.key)!=bluetoothKeys.end();
    }),result.end());
    std::stable_sort(result.begin(),result.end(),[](const Device &a,const Device &b){return a.kind<b.kind;});
    return result;
}
