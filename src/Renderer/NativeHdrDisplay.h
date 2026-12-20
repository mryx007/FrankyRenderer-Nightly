#pragma once
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_6.h>
#include <libplacebo/colorspace.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include "Renderer/DisplayModes.h"
#include "Renderer/Trace.h"

// Minimal public NVAPI V1 ABI. See deps/nvapi/LICENSE.txt and source.json.
// Driver-provided NVAPI is loaded from System32; no private API or DLL is shipped.
namespace NativeNvHdr
{
// NV_INFOFRAME_VIDEO; 7 (15 for extendedColorimetry) means "driver decides".
struct AviInfoFrame
{
    unsigned vic : 8, pixelRepeat : 5, colorSpace : 3, colorimetry : 3, extendedColorimetry : 4, rgbQuantization : 3,
        yccQuantization : 3, itContent : 2;
    unsigned contentTypes : 3, scanInfo : 3, formatInfoPresent : 2, formatAspect : 5, pictureAspect : 3,
        nonuniformScaling : 3, barInfo : 3;
    unsigned top : 17;
    unsigned bottom : 17;
    unsigned left : 17;
    unsigned right : 17, future17 : 2, future47 : 2;
};

// NV_INFOFRAME_DATA V1 for the AVI InfoFrame (type 2).
struct InfoFrame
{
    unsigned version = sizeof(InfoFrame) | (1u << 16);
    unsigned short size = sizeof(InfoFrame);
    unsigned char command = 0, type = 2;
    AviInfoFrame video = {};
};

enum InfoFrameCommand : unsigned char
{
    GetOverride = 4,
    SetOverride = 5
};

// Colorimetry "extended" with extended colorimetry 6: BT.2020 RGB.
inline bool Bt2020(const AviInfoFrame& video)
{
    return video.colorimetry == 3 && video.extendedColorimetry == 6;
}

static_assert(sizeof(InfoFrame) == 32);
using Query = void*(__cdecl*)(unsigned);
using Initialize = int(__cdecl*)();
using DisplayId = int(__cdecl*)(const char*, unsigned*);
using FrameControl = int(__cdecl*)(unsigned, InfoFrame*);
}

// NVIDIA driver calls for the display: BT.2020 colorimetry in the HDMI AVI
// InfoFrame. HDR itself is switched through Windows (WindowsHdrSwitch.h).
class NativeHdrDisplay
{
    friend struct NativeHdrDisplayTest;

  private:
    HMODULE nvModule = nullptr;
    NativeNvHdr::Initialize nvUnload = nullptr;
    NativeNvHdr::DisplayId nvDisplayId = nullptr;
    bool injectedTestApi = false;
    bool initialized = false;
    // BT.2020 colorimetry in the AVI InfoFrame (HDMI only).
    NativeNvHdr::FrameControl nvFrame = nullptr;
    HMONITOR colorimetryMonitor = nullptr, colorimetryFailed = nullptr;
    unsigned colorimetryDisplay = 0;
    bool colorimetryOwned = false;
    NativeNvHdr::InfoFrame savedFrame;
    std::wstring colorimetryRecord;

    // Crash safety, like display modes: the record holds the values to go
    // back to, "colorimetry.extended.device".
    static constexpr wchar_t PendingColorimetry[] = L"PendingColorimetry.";

    void Record(const std::wstring& device, bool pending) const
    {
        if (injectedTestApi)
            return;
        HKEY key;
        if (RegCreateKeyExW(HKEY_CURRENT_USER,
                            DisplayProfiles::Root().c_str(),
                            0,
                            nullptr,
                            0,
                            KEY_SET_VALUE,
                            nullptr,
                            &key,
                            nullptr) != ERROR_SUCCESS)
            return;
        const auto name = DisplayModes::PendingName(PendingColorimetry, device.c_str());
        if (pending)
            RegSetValueExW(key, name.c_str(), 0, REG_SZ, reinterpret_cast<const BYTE*>(L""), sizeof(wchar_t));
        else
            RegDeleteValueW(key, name.c_str());
        RegCloseKey(key);
    }

    bool NvidiaDisplay(const wchar_t* device, unsigned& id)
    {
        Initialize();
        char name[128] = {};
        return nvDisplayId && WideCharToMultiByte(CP_UTF8, 0, device, -1, name, sizeof(name), nullptr, nullptr) &&
               nvDisplayId(name, &id) == 0;
    }

    // Puts the colorimetry back if it is still the BT.2020 this renderer set.
    bool PutBackColorimetry(unsigned display, unsigned colorimetry, unsigned extended)
    {
        NativeNvHdr::InfoFrame frame;
        frame.command = NativeNvHdr::GetOverride;
        if (!nvFrame || nvFrame(display, &frame) != 0)
            return false;
        if (!NativeNvHdr::Bt2020(frame.video))
            return true;
        frame.video.colorimetry = colorimetry;
        frame.video.extendedColorimetry = extended;
        frame.command = NativeNvHdr::SetOverride;
        return nvFrame(display, &frame) == 0;
    }

    void Initialize()
    {
        if (initialized)
            return;
        initialized = true;
        nvModule = LoadLibraryExW(L"nvapi64.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        const auto query =
            nvModule ? reinterpret_cast<NativeNvHdr::Query>(GetProcAddress(nvModule, "nvapi_QueryInterface")) : nullptr;
        if (query)
        {
            const auto init = reinterpret_cast<NativeNvHdr::Initialize>(query(0x0150e828));
            if (init && init() == 0)
            {
                nvUnload = reinterpret_cast<NativeNvHdr::Initialize>(query(0xd22bdd7e));
                nvDisplayId = reinterpret_cast<NativeNvHdr::DisplayId>(query(0xae457190));
                nvFrame = reinterpret_cast<NativeNvHdr::FrameControl>(query(0x6067af3f));
            }
        }
    }

  public:
    NativeHdrDisplay() = default;
    NativeHdrDisplay(const NativeHdrDisplay&) = delete;
    NativeHdrDisplay& operator=(const NativeHdrDisplay&) = delete;

    ~NativeHdrDisplay()
    {
        RestoreColorimetry();
        if (nvUnload)
            nvUnload();
        if (nvModule)
            FreeLibrary(nvModule);
    }

    // SDR mapped to BT.2020 for a display in its BT.2020 mode: the HDMI AVI
    // InfoFrame says BT.2020 too, so the display picks that mode by itself.
    // The override stays across mode changes and is put back afterwards.
    void SignalBt2020(HMONITOR display, bool wanted)
    {
        if (!wanted || display != colorimetryMonitor)
            RestoreColorimetry();
        if (!wanted)
        {
            colorimetryFailed = nullptr;
            return;
        }
        if (display == colorimetryMonitor || display == colorimetryFailed)
            return;
        colorimetryFailed = display;
        // Private test graphs must never switch a physical display.
        if (!injectedTestApi && GetEnvironmentVariableW(L"PLACEBO_RENDERER_TEST_ROOT", nullptr, 0))
            return;
        MONITORINFOEXW info = {};
        info.cbSize = sizeof(info);
        unsigned id = 0;
        if (!display || !GetMonitorInfoW(display, &info) || !NvidiaDisplay(info.szDevice, id) || !nvFrame)
            return;
        savedFrame = {};
        savedFrame.command = NativeNvHdr::GetOverride;
        if (nvFrame(id, &savedFrame) != 0)
            return;
        colorimetryFailed = nullptr;
        colorimetryMonitor = display;
        colorimetryDisplay = id;
        // Already BT.2020 by someone else: leave it as it is.
        if (NativeNvHdr::Bt2020(savedFrame.video))
            return;
        colorimetryRecord = std::to_wstring(savedFrame.video.colorimetry) + L"." +
                            std::to_wstring(savedFrame.video.extendedColorimetry) + L"." + info.szDevice;
        Record(colorimetryRecord, true);
        auto next = savedFrame;
        next.command = NativeNvHdr::SetOverride;
        next.video.colorimetry = 3;
        next.video.extendedColorimetry = 6;
        const int result = nvFrame(id, &next);
        Trace("BT.2020 InfoFrame display=%u result=%d", id, result);
        if (result != 0)
        {
            Record(colorimetryRecord, false);
            colorimetryMonitor = nullptr;
            colorimetryFailed = display;
            return;
        }
        colorimetryOwned = true;
    }

    void RestoreColorimetry()
    {
        if (colorimetryOwned)
        {
            const int result = PutBackColorimetry(
                colorimetryDisplay, savedFrame.video.colorimetry, savedFrame.video.extendedColorimetry);
            Trace("BT.2020 InfoFrame put back display=%u ok=%d", colorimetryDisplay, result);
            Record(colorimetryRecord, false);
        }
        colorimetryOwned = false;
        colorimetryMonitor = nullptr;
    }

    // For Ctrl+J: sent, not possible here (not NVIDIA, not HDMI), or not wanted.
    const wchar_t* ColorimetryStatus() const
    {
        return colorimetryMonitor  ? L"BT.2020 colorimetry"
               : colorimetryFailed ? L"BT.2020 colorimetry unavailable"
                                   : nullptr;
    }

    // A crashed player leaves the override set: put it back.
    static void RecoverAbandoned()
    {
        DisplayModes::ForEachAbandoned(
            PendingColorimetry,
            [](const wchar_t* record)
            {
                unsigned colorimetry = 7, extended = 15;
                wchar_t device[64] = {};
                if (swscanf_s(record, L"%u.%u.%63ls", &colorimetry, &extended, device, unsigned(std::size(device))) !=
                    3)
                    return;
                NativeHdrDisplay driver;
                unsigned id = 0;
                if (driver.NvidiaDisplay(device, id))
                    driver.PutBackColorimetry(id, colorimetry, extended);
            });
    }
};
