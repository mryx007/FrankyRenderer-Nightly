#define NOMINMAX
#include "Renderer/NativeHdrDisplay.h"
#include <cstdio>
#include <stdexcept>

static void Check(bool ok, const char* text)
{
    if (!ok)
        throw std::runtime_error(text);
}

struct NativeHdrDisplayTest
{
    // AVI InfoFrame override of one HDMI display.
    static inline NativeNvHdr::InfoFrame frame;
    static inline int frameCalls = 0, frameSets = 0;
    static inline bool frameFail = false;

    static int __cdecl Frame(unsigned display, NativeNvHdr::InfoFrame* data)
    {
        Check(display == 7 && data->type == 2 && data->size == 32, "AVI InfoFrame request");
        ++frameCalls;
        if (frameFail)
            return -104; // NVAPI_NOT_SUPPORTED: DisplayPort, not HDMI.
        if (data->command == NativeNvHdr::GetOverride)
        {
            data->video = frame.video;
            return 0;
        }
        Check(data->command == NativeNvHdr::SetOverride, "override, so a mode change keeps it");
        ++frameSets;
        frame.video = data->video;
        return 0;
    }

    static int __cdecl Id(const char*, unsigned* id)
    {
        *id = 7;
        return 0;
    }

    static HMONITOR SetupColorimetry(NativeHdrDisplay& output)
    {
        output.initialized = output.injectedTestApi = true;
        output.nvFrame = Frame;
        output.nvDisplayId = Id;
        frame = {};
        frame.video.vic = 255;
        frame.video.colorSpace = frame.video.colorimetry = frame.video.rgbQuantization = 7;
        frame.video.extendedColorimetry = 15;
        frameCalls = frameSets = 0;
        frameFail = false;
        return MonitorFromPoint({0, 0}, MONITOR_DEFAULTTOPRIMARY);
    }

    static void RunColorimetry()
    {
        {
            NativeHdrDisplay output;
            const auto display = SetupColorimetry(output);
            output.SignalBt2020(display, true);
            Check(frameSets == 1 && NativeNvHdr::Bt2020(frame.video), "BT.2020 sent");
            Check(frame.video.rgbQuantization == 7 && frame.video.vic == 255, "other fields stay automatic");
            Check(output.ColorimetryStatus() && !wcscmp(output.ColorimetryStatus(), L"BT.2020 colorimetry"),
                  "Ctrl+J shows it");
            output.SignalBt2020(display, true);
            Check(frameCalls == 2, "no driver call per frame");
            output.SignalBt2020(display, false);
            Check(frameSets == 2 && frame.video.colorimetry == 7 && frame.video.extendedColorimetry == 15,
                  "put back to automatic");
            Check(!output.ColorimetryStatus(), "nothing shown when not wanted");
            output.RestoreColorimetry();
            Check(frameSets == 2, "idempotent restoration");
            output.SignalBt2020(display, true);
            Check(frameSets == 3 && NativeNvHdr::Bt2020(frame.video), "sent again for the next video");
        }
        Check(frameSets == 4 && frame.video.colorimetry == 7, "destroyed renderer puts it back");
        {
            NativeHdrDisplay output;
            const auto display = SetupColorimetry(output);
            frame.video.colorimetry = 3;
            frame.video.extendedColorimetry = 6;
            output.SignalBt2020(display, true);
            output.RestoreColorimetry();
            Check(!frameSets && NativeNvHdr::Bt2020(frame.video), "BT.2020 set by someone else stays");
        }
        {
            NativeHdrDisplay output;
            const auto display = SetupColorimetry(output);
            output.SignalBt2020(display, true);
            frame.video.colorimetry = 2;
            frame.video.extendedColorimetry = 15;
            output.RestoreColorimetry();
            Check(frameSets == 1 && frame.video.colorimetry == 2, "a later external change is not overwritten");
        }
        {
            NativeHdrDisplay output;
            const auto display = SetupColorimetry(output);
            frameFail = true;
            output.SignalBt2020(display, true);
            output.SignalBt2020(display, true);
            Check(frameCalls == 1 && !frameSets, "no repeated polling where it is not possible");
            Check(output.ColorimetryStatus() && !wcscmp(output.ColorimetryStatus(), L"BT.2020 colorimetry unavailable"),
                  "Ctrl+J says it is not possible");
        }
    }
};

int main()
{
    try
    {
        Check(GetEnvironmentVariableW(L"PLACEBO_RENDERER_TEST_ROOT", nullptr, 0) > 0, "isolated test required");
        NativeHdrDisplayTest::RunColorimetry();
        puts("PASS NVIDIA BT.2020 colorimetry: sent, kept, put back, left alone when set by others or unavailable");
        return 0;
    }
    catch (const std::exception& error)
    {
        printf("FAIL native HDR: %s\n", error.what());
        return 1;
    }
}
