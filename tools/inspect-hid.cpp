// Print collection metadata for one VID/PID. No device reports are requested or sent.
#include "../readings.hpp"
#include <cstdio>
#include <set>
#include <string>

static bool parseId(const char *arg, unsigned &number) {
    std::string text(arg);
    if (text.size()!=4 || text.find_first_not_of("0123456789abcdefABCDEF")!=std::string::npos) return false;
    number=static_cast<unsigned>(std::stoul(text,nullptr,16));
    return true;
}
static void printReports(PHIDP_PREPARSED_DATA prep, HIDP_REPORT_TYPE type, const char *name,
                         USHORT length, USHORT valueCount, USHORT buttonCount) {
    if (!length) return;
    std::set<unsigned> ids;
    std::vector<HIDP_VALUE_CAPS> values(valueCount);
    if (valueCount && HidP_GetValueCaps(type,values.data(),&valueCount,prep)==HIDP_STATUS_SUCCESS)
        for (USHORT i=0;i<valueCount;++i) ids.insert(values[i].ReportID);
    std::vector<HIDP_BUTTON_CAPS> buttons(buttonCount);
    if (buttonCount && HidP_GetButtonCaps(type,buttons.data(),&buttonCount,prep)==HIDP_STATUS_SUCCESS)
        for (USHORT i=0;i<buttonCount;++i) ids.insert(buttons[i].ReportID);
    std::printf("  %-7s bytes=%u ids=",name,unsigned(length));
    if (ids.empty()) std::printf("(unavailable)");
    for (auto id:ids) std::printf(" %02X",id);
    std::puts("");
}
int main(int argc,char **argv) {
    unsigned vendor=0,product=0;
    if (argc!=3 || !parseId(argv[1],vendor) || !parseId(argv[2],product)) {
        std::fprintf(stderr,"Usage: inspect-hid.exe VID PID (four hex digits each, e.g. 3837 1018)\n");
        return 2;
    }
    GUID hid; HidD_GetHidGuid(&hid);
    int matches=0;
    interfaces(hid,[&](const wchar_t *path,HDEVINFO,SP_DEVINFO_DATA &) {
        Handle dev{CreateFileW(path,0,FILE_SHARE_READ|FILE_SHARE_WRITE,nullptr,OPEN_EXISTING,0,nullptr)};
        HIDD_ATTRIBUTES attrs{}; attrs.Size=sizeof attrs;
        if (!dev || !HidD_GetAttributes(dev.h,&attrs) || attrs.VendorID!=vendor || attrs.ProductID!=product) return;
        PHIDP_PREPARSED_DATA prep=nullptr;
        if (!HidD_GetPreparsedData(dev.h,&prep)) return;
        HIDP_CAPS caps{};
        if (HidP_GetCaps(prep,&caps)==HIDP_STATUS_SUCCESS) {
            ++matches;
            std::printf("%04X:%04X  page=%04X usage=%04X\n",vendor,product,unsigned(caps.UsagePage),unsigned(caps.Usage));
            printReports(prep,HidP_Input,"Input",caps.InputReportByteLength,caps.NumberInputValueCaps,caps.NumberInputButtonCaps);
            printReports(prep,HidP_Output,"Output",caps.OutputReportByteLength,caps.NumberOutputValueCaps,caps.NumberOutputButtonCaps);
            printReports(prep,HidP_Feature,"Feature",caps.FeatureReportByteLength,caps.NumberFeatureValueCaps,caps.NumberFeatureButtonCaps);
        }
        HidD_FreePreparsedData(prep);
    });
    if (!matches) std::fprintf(stderr,"No accessible HID collection for %04X:%04X.\n",vendor,product);
    return matches?0:1;
}
