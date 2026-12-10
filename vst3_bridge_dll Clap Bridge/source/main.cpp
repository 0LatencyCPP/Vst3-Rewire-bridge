#undef UNICODE
#undef _UNICODE

// Set to 0 for Instrument Bridge (ClapVst3Bridge.dll) or 1 for Audio FX Bridge (ClapVst3FxBridge.dll)
#define IS_FX_BRIDGE 0
#define MAX_BRIDGE_PARAMS 64

#include <windows.h>
#include <commdlg.h>
#include <commctrl.h>
#include <stdio.h>
#include <vector>
#include <string>

// VS 2010 C99 stdbool shim for CLAP C headers
#if defined(_MSC_VER) && (_MSC_VER < 1800) && !defined(__cplusplus)
typedef unsigned char bool;
#define true 1
#define false 0
#endif
#include <clap/clap.h>

// VST 2.4 SDK Implementation (from C:\vstsdk2.4)
#include "pluginterfaces/vst2.x/aeffect.h"
#include "pluginterfaces/vst2.x/aeffectx.h"
#include "public.sdk/source/vst2.x/audioeffect.h"
#include "public.sdk/source/vst2.x/audioeffectx.h"
#include "public.sdk/source/vst2.x/aeffeditor.h"
#include "public.sdk/source/vst2.x/audioeffect.cpp"
#include "public.sdk/source/vst2.x/audioeffectx.cpp"
#include "public.sdk/source/vst2.x/vstplugmain.cpp"

// VST 3.6.6 Hosting Implementation (from C:\vstsdk366)
#include "validator.h"
#include "pluginterfaces/vst/ivstcomponent.h"
#include "pluginterfaces/vst/ivstaudioprocessor.h"
#include "pluginterfaces/vst/ivsteditcontroller.h"
#include "pluginterfaces/vst/ivstparameterchanges.h"
#include "pluginterfaces/vst/ivstevents.h"
#include "pluginterfaces/gui/iplugview.h"
#include "public.sdk/source/vst/hosting/hostclasses.h"
#include "public.sdk/source/vst/hosting/processdata.h"
#include "public.sdk/source/vst/hosting/eventlist.h"
#include "public.sdk/source/vst/hosting/parameterchanges.h"
#include "pluginterfaces/base/ustring.h"
#include "pluginterfaces/base/funknown.h"
#include "public.sdk/source/vst/hosting/eventlist.cpp"
#include "public.sdk/source/vst/hosting/parameterchanges.cpp"

#pragma comment(lib, "comctl32.lib")

using namespace Steinberg;
using namespace Steinberg::Vst;

extern void* hInstance;
#define gInstance ((HINSTANCE)hInstance)

static bool HasClapExtension(const char* path) {
    if (!path) return false;
    size_t len = strlen(path);
    if (len < 5) return false;
    return (_stricmp(path + len - 5, ".clap") == 0);
}

// ============================================================================
// CLAP Event Queue Helpers (Input & Output Events for CLAP process)
// ============================================================================
struct BridgeClapEvent {
    union {
        clap_event_header_t header;
        clap_event_note_t note;
        clap_event_midi_t midi;
        clap_event_param_value_t param;
    };
};

class BridgeClapInputEvents {
public:
    clap_input_events_t iface;
    std::vector<BridgeClapEvent> events;

    BridgeClapInputEvents() {
        iface.ctx = this;
        iface.size = &SizeCallback;
        iface.get = &GetCallback;
    }

    void Clear() { events.clear(); }

    void AddMidi(uint32_t sampleOffset, uint8_t b0, uint8_t b1, uint8_t b2) {
        uint8_t status = b0 & 0xF0;
        uint8_t ch = b0 & 0x0F;
        if (status == 0x90 && b2 > 0) {
            BridgeClapEvent ev;
            memset(&ev, 0, sizeof(ev));
            ev.note.header.size = sizeof(clap_event_note_t);
            ev.note.header.time = sampleOffset;
            ev.note.header.space_id = CLAP_CORE_EVENT_SPACE_ID;
            ev.note.header.type = CLAP_EVENT_NOTE_ON;
            ev.note.header.flags = 0;
            ev.note.note_id = -1;
            ev.note.port_index = 0;
            ev.note.channel = ch;
            ev.note.key = b1;
            ev.note.velocity = (double)b2 / 127.0;
            events.push_back(ev);
        } else if (status == 0x80 || (status == 0x90 && b2 == 0)) {
            BridgeClapEvent ev;
            memset(&ev, 0, sizeof(ev));
            ev.note.header.size = sizeof(clap_event_note_t);
            ev.note.header.time = sampleOffset;
            ev.note.header.space_id = CLAP_CORE_EVENT_SPACE_ID;
            ev.note.header.type = CLAP_EVENT_NOTE_OFF;
            ev.note.header.flags = 0;
            ev.note.note_id = -1;
            ev.note.port_index = 0;
            ev.note.channel = ch;
            ev.note.key = b1;
            ev.note.velocity = (double)b2 / 127.0;
            events.push_back(ev);
        } else {
            BridgeClapEvent ev;
            memset(&ev, 0, sizeof(ev));
            ev.midi.header.size = sizeof(clap_event_midi_t);
            ev.midi.header.time = sampleOffset;
            ev.midi.header.space_id = CLAP_CORE_EVENT_SPACE_ID;
            ev.midi.header.type = CLAP_EVENT_MIDI;
            ev.midi.header.flags = 0;
            ev.midi.port_index = 0;
            ev.midi.data[0] = b0;
            ev.midi.data[1] = b1;
            ev.midi.data[2] = b2;
            events.push_back(ev);
        }
    }

    void AddParamValue(uint32_t sampleOffset, clap_id paramId, void* cookie, double value) {
        BridgeClapEvent ev;
        memset(&ev, 0, sizeof(ev));
        ev.param.header.size = sizeof(clap_event_param_value_t);
        ev.param.header.time = sampleOffset;
        ev.param.header.space_id = CLAP_CORE_EVENT_SPACE_ID;
        ev.param.header.type = CLAP_EVENT_PARAM_VALUE;
        ev.param.header.flags = 0;
        ev.param.param_id = paramId;
        ev.param.cookie = cookie;
        ev.param.note_id = -1;
        ev.param.port_index = -1;
        ev.param.channel = -1;
        ev.param.key = -1;
        ev.param.value = value;
        events.push_back(ev);
    }

    static uint32_t CLAP_ABI SizeCallback(const struct clap_input_events* list) {
        BridgeClapInputEvents* self = (BridgeClapInputEvents*)list->ctx;
        return (uint32_t)self->events.size();
    }

    static const clap_event_header_t* CLAP_ABI GetCallback(const struct clap_input_events* list, uint32_t index) {
        BridgeClapInputEvents* self = (BridgeClapInputEvents*)list->ctx;
        if (index >= self->events.size()) return NULL;
        return &self->events[index].header;
    }
};

class BridgeClapOutputEvents {
public:
    clap_output_events_t iface;
    BridgeClapOutputEvents() {
        iface.ctx = this;
        iface.try_push = &TryPushCallback;
    }
    static bool CLAP_ABI TryPushCallback(const struct clap_output_events* list, const clap_event_header_t* event) {
        return true;
    }
};

// ============================================================================
// Minimal VST3 Host Application & PlugFrame
// ============================================================================
class BridgeHostApp : public HostApplication {
public:
    tresult PLUGIN_API getName(String128 name)  {
        UString128("XP_Universal_Bridge").copyTo(name, 128);
        return kResultTrue;
    }
};

class BridgePlugFrame : public IPlugFrame {
public:
    HWND containerWnd;
    int width, height;
    BridgePlugFrame(HWND wnd) : containerWnd(wnd), width(500), height(350) {}

    tresult PLUGIN_API resizeView(IPlugView* view, ViewRect* newSize)  {
        if (!newSize || !containerWnd) return kResultFalse;
        width = newSize->getWidth();
        height = newSize->getHeight();
        SetWindowPos(containerWnd, NULL, 0, 36, width, height, SWP_NOZORDER | SWP_NOMOVE);
        HWND parent = GetParent(containerWnd);
        if (parent) {
            SetWindowPos(parent, NULL, 0, 0, width < 380 ? 380 : width, height + 36, SWP_NOZORDER | SWP_NOMOVE);
        }
        if (view) view->onSize(newSize);
        return kResultTrue;
    }

    tresult PLUGIN_API queryInterface(const TUID _iid, void** obj)  {
        if (FUnknownPrivate::iidEqual(_iid, IPlugFrame::iid) || FUnknownPrivate::iidEqual(_iid, FUnknown::iid)) {
            *obj = this;
            return kResultTrue;
        }
        *obj = 0;
        return kNoInterface;
    }
    uint32 PLUGIN_API addRef()  { return 1; }
    uint32 PLUGIN_API release()  { return 1; }
};

struct BridgeParamInfo {
    bool isClap;
    ParamID vst3Id;
    clap_id clapId;
    void* clapCookie;
    double clapMin;
    double clapMax;
    char title[64];
    float currentValue; // Normalized 0.0 to 1.0
};

class Vst3BridgeEditor;

// ============================================================================
// Universal VST 2.4 -> CLAP & VST 3.6.6 Effect / Instrument Bridge
// ============================================================================
class Vst3BridgeEffect : public AudioEffectX {
public:
    Vst3BridgeEffect(audioMasterCallback audioMaster);
    ~Vst3BridgeEffect();

    void processReplacing(float** inputs, float** outputs, VstInt32 sampleFrames);
    VstInt32 processEvents(VstEvents* events);
    void setSampleRate(float sampleRate);
    void setBlockSize(VstInt32 blockSize);
    void resume();
    void suspend();

    void setParameter(VstInt32 index, float value);
    float getParameter(VstInt32 index);
    void getParameterLabel(VstInt32 index, char* label);
    void getParameterDisplay(VstInt32 index, char* text);
    void getParameterName(VstInt32 index, char* text);

    bool getEffectName(char* name);
    bool getVendorString(char* text);
    bool getProductString(char* text);
    VstInt32 canDo(char* text);

    bool LoadPlugin(const char* path);
    bool LoadVst3Plugin(const char* path);
    bool LoadClapPlugin(const char* path);
    void UnloadPlugin();
    void TryAutoLoadFromIni();

    // Shared State
    CRITICAL_SECTION cs;
    std::string loadedPath;
    std::string loadedName;
    Vst3BridgeEditor* bridgeEditor;

    // VST3 State
    BridgeHostApp* hostApp;
    VstModule* vst3Module;
    PlugProvider* plugProvider;
    IComponent* component;
    IEditController* controller;
    IAudioProcessor* processor;
    EventList vst3EventList;
    ParameterChanges vst3ParamChanges;

    // CLAP State
    HMODULE clapDll;
    const clap_plugin_entry_t* clapEntry;
    const clap_plugin_t* clapPlugin;
    const clap_plugin_params_t* clapParams;
    const clap_plugin_gui_t* clapGui;
    clap_host_t clapHost;
    BridgeClapInputEvents clapInEvents;
    BridgeClapOutputEvents clapOutEvents;
    bool clapActivated;
    bool clapProcessing;
    volatile bool clapCallbackRequested;

    std::vector<BridgeParamInfo> params;
    float* silentInL;
    float* silentInR;
    float* silentOutL;
    float* silentOutR;
    int allocatedFrames;
    bool isLoaded;
    bool isClapLoaded;
    bool isActive;

    // CLAP Host Callbacks
    static void CLAP_ABI ClapLog(const struct clap_host* host, clap_log_severity severity, const char* msg) {}
    static const void* CLAP_ABI ClapGetExtension(const struct clap_host* host, const char* extension_id) {
        if (!strcmp(extension_id, CLAP_EXT_LOG)) {
            static const clap_host_log_t logExt = { &ClapLog };
            return &logExt;
        }
        return NULL;
    }

    static void CLAP_ABI ClapRequestRestart(const struct clap_host* host) {}
    static void CLAP_ABI ClapRequestProcess(const struct clap_host* host) {}
    static void CLAP_ABI ClapRequestCallback(const struct clap_host* host) {
        Vst3BridgeEffect* self = (Vst3BridgeEffect*)host->host_data;
        if (self) self->clapCallbackRequested = true;
    }
};

// ============================================================================
// Bridge Editor Window (Hosts Native CLAP/VST3 GUI or 64 Sliders)
// ============================================================================
class Vst3BridgeEditor : public AEffEditor {
public:
    Vst3BridgeEffect* bridge;
    HWND mainWnd;
    HWND containerWnd;
    HWND btnLoad;
    HWND lblStatus;
    IPlugView* vst3View;
    BridgePlugFrame* plugFrame;
    bool clapGuiCreated;
    bool clapGuiAttached;
    ERect rect;
    std::vector<HWND> sliders;
    std::vector<HWND> labels;

    Vst3BridgeEditor(Vst3BridgeEffect* effect)
        : AEffEditor(effect), bridge(effect), mainWnd(NULL), containerWnd(NULL),
          btnLoad(NULL), lblStatus(NULL), vst3View(NULL), plugFrame(NULL),
          clapGuiCreated(false), clapGuiAttached(false) {
        rect.top = 0; rect.left = 0; rect.bottom = 386; rect.right = 500;
    }

    ~Vst3BridgeEditor() { ClosePluginView(); }

    bool getRect(ERect** ppRect) { *ppRect = &rect; return true; }

    void ClosePluginView() {
        if (bridge && bridge->isClapLoaded && bridge->clapGui && bridge->clapPlugin) {
            if (clapGuiAttached) {
                bridge->clapGui->hide(bridge->clapPlugin);
                clapGuiAttached = false;
            }
            if (clapGuiCreated) {
                bridge->clapGui->destroy(bridge->clapPlugin);
                clapGuiCreated = false;
            }
        }
        if (vst3View) {
            vst3View->removed();
            vst3View->setFrame(NULL);
            vst3View->release();
            vst3View = NULL;
        }
        if (plugFrame) { delete plugFrame; plugFrame = NULL; }
        for (size_t i = 0; i < sliders.size(); i++) DestroyWindow(sliders[i]);
        for (size_t i = 0; i < labels.size(); i++) DestroyWindow(labels[i]);
        sliders.clear();
        labels.clear();
    }

    void SyncSliderToHost(int idx, float val) {
        if (idx >= 0 && idx < (int)sliders.size() && sliders[idx]) {
            SendMessageA(sliders[idx], TBM_SETPOS, TRUE, (LPARAM)(val * 1000.0f));
        }
    }

    void ResizeHostWindow(int w, int h) {
        if (w < 380) w = 380;
        if (h < 100) h = 100;
        rect.right = (VstInt16)w;
        rect.bottom = (VstInt16)(h + 36);
        if (containerWnd) SetWindowPos(containerWnd, NULL, 0, 36, w, h, SWP_NOZORDER);
        if (mainWnd) SetWindowPos(mainWnd, NULL, 0, 0, w, h + 36, SWP_NOZORDER | SWP_NOMOVE);
        if (bridge) bridge->sizeWindow(w, h + 36);
    }

    void BuildGenericSliders() {
        int count = (int)bridge->params.size();
        if (count == 0) {
            HWND lbl = CreateWindowA("STATIC", "Plugin loaded (No adjustable parameters).",
                WS_CHILD | WS_VISIBLE, 15, 20, 420, 20, containerWnd, NULL, gInstance, NULL);
            labels.push_back(lbl);
            ResizeHostWindow(460, 120);
            return;
        }

        int cols = (count > 16) ? 2 : 1;
        int rowsPerCol = (count + cols - 1) / cols;
        int winW = cols * 310 + 20;
        int winH = rowsPerCol * 28 + 20;
        if (winH > 540) winH = 540;

        for (int i = 0; i < count; i++) {
            int col = i / rowsPerCol;
            int row = i % rowsPerCol;
            int x = 10 + col * 310;
            int y = 10 + row * 28;
            if (y + 24 > 540) break;

            HWND lbl = CreateWindowA("STATIC", bridge->params[i].title,
                WS_CHILD | WS_VISIBLE | SS_LEFT, x, y + 3, 135, 20, containerWnd, NULL, gInstance, NULL);
            HWND sld = CreateWindowA(TRACKBAR_CLASSA, "",
                WS_CHILD | WS_VISIBLE | TBS_HORZ | TBS_NOTICKS,
                x + 140, y, 155, 24, containerWnd, (HMENU)(INT_PTR)(2000 + i), gInstance, NULL);

            SendMessageA(sld, TBM_SETRANGE, TRUE, MAKELPARAM(0, 1000));
            SendMessageA(sld, TBM_SETPOS, TRUE, (LPARAM)(bridge->params[i].currentValue * 1000.0f));
            labels.push_back(lbl);
            sliders.push_back(sld);
        }
        ResizeHostWindow(winW, winH);
    }

    void RebuildUI() {
        if (!mainWnd || !containerWnd) return;
        ClosePluginView();

        if (!bridge->isLoaded) {
            SetWindowTextA(lblStatus, "No plugin loaded (.clap or .vst3)");
            return;
        }
        SetWindowTextA(lblStatus, bridge->loadedName.c_str());

        // 1. Try Native CLAP GUI (Win32 HWND)
        if (bridge->isClapLoaded && bridge->clapGui && bridge->clapPlugin) {
            if (bridge->clapGui->is_api_supported(bridge->clapPlugin, CLAP_WINDOW_API_WIN32, false)) {
                if (bridge->clapGui->create(bridge->clapPlugin, CLAP_WINDOW_API_WIN32, false)) {
                    clapGuiCreated = true;
                    uint32_t w = 500, h = 350;
                    bridge->clapGui->get_size(bridge->clapPlugin, &w, &h);
                    ResizeHostWindow((int)w, (int)h);

                    clap_window_t win;
                    win.api = CLAP_WINDOW_API_WIN32;
                    win.win32 = (clap_hwnd)containerWnd;
                    if (bridge->clapGui->set_parent(bridge->clapPlugin, &win)) {
                        clapGuiAttached = true;
                        bridge->clapGui->show(bridge->clapPlugin);
                        return;
                    } else {
                        bridge->clapGui->destroy(bridge->clapPlugin);
                        clapGuiCreated = false;
                    }
                }
            }
            BuildGenericSliders();
            return;
        }

        // 2. Try Native VST3 GUI (Win32 HWND)
        if (bridge->controller) {
            vst3View = bridge->controller->createView(ViewType::kEditor);
            if (vst3View && vst3View->isPlatformTypeSupported(kPlatformTypeHWND) == kResultTrue) {
                plugFrame = new BridgePlugFrame(containerWnd);
                vst3View->setFrame(plugFrame);
                ViewRect vr;
                if (vst3View->getSize(&vr) == kResultTrue) {
                    ResizeHostWindow(vr.getWidth(), vr.getHeight());
                }
                if (vst3View->attached((void*)containerWnd, kPlatformTypeHWND) == kResultTrue) {
                    return;
                }
            }
            if (vst3View) { vst3View->release(); vst3View = NULL; }
        }

        // 3. Fallback to Generic Sliders
        BuildGenericSliders();
    }

    void idle() {
        if (bridge && bridge->isClapLoaded && bridge->clapPlugin && bridge->clapCallbackRequested) {
            bridge->clapCallbackRequested = false;
            if (bridge->clapPlugin->on_main_thread) {
                bridge->clapPlugin->on_main_thread(bridge->clapPlugin);
            }
        }
    }

    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
        Vst3BridgeEditor* ed = (Vst3BridgeEditor*)GetWindowLongA(hwnd, GWLP_USERDATA);
        if (msg == WM_COMMAND && LOWORD(wParam) == 1001 && ed) {
            char fileBuf[MAX_PATH] = {0};
            OPENFILENAMEA ofn = {0};
            ofn.lStructSize = sizeof(ofn);
            ofn.hwndOwner = hwnd;
            ofn.lpstrFilter = "CLAP & VST3 Plugins (*.clap;*.vst3)\0*.clap;*.vst3\0CLAP Plugins (*.clap)\0*.clap\0VST3 Plugins (*.vst3)\0*.vst3\0All Files (*.*)\0*.*\0";
            ofn.lpstrFile = fileBuf;
            ofn.nMaxFile = MAX_PATH;
            ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;
            if (GetOpenFileNameA(&ofn)) {
                if (ed->bridge->LoadPlugin(fileBuf)) ed->RebuildUI();
            }
            return 0;
        }
        if (msg == WM_HSCROLL && ed) {
            HWND sld = (HWND)lParam;
            int id = GetDlgCtrlID(sld);
            if (id >= 2000 && id < 2000 + MAX_BRIDGE_PARAMS) {
                int paramIdx = id - 2000;
                int pos = (int)SendMessageA(sld, TBM_GETPOS, 0, 0);
                ed->bridge->setParameterAutomated(paramIdx, pos / 1000.0f);
            }
            return 0;
        }
        if (msg == WM_TIMER && wParam == 1 && ed) {
            ed->idle();
            return 0;
        }
        return DefWindowProcA(hwnd, msg, wParam, lParam);
    }

    bool open(void* ptr) {
        AEffEditor::open(ptr);
        HWND parent = (HWND)ptr;
        InitCommonControls();

        WNDCLASSA wc = {0};
        wc.lpfnWndProc = WndProc;
        wc.hInstance = gInstance;
        wc.lpszClassName = "UniversalClapVst3BridgeHostWnd";
        wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
        RegisterClassA(&wc);

        mainWnd = CreateWindowA("UniversalClapVst3BridgeHostWnd", "",
            WS_CHILD | WS_VISIBLE, 0, 0, rect.right, rect.bottom, parent, NULL, gInstance, NULL);
        SetWindowLongA(mainWnd, GWLP_USERDATA, (LONG)this);

        btnLoad = CreateWindowA("BUTTON", "Load Plugin...",
            WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON, 6, 5, 105, 26, mainWnd, (HMENU)1001, gInstance, NULL);
        lblStatus = CreateWindowA("STATIC", "No plugin loaded",
            WS_CHILD | WS_VISIBLE | SS_LEFT, 120, 10, 370, 20, mainWnd, NULL, gInstance, NULL);
        containerWnd = CreateWindowA("STATIC", "",
            WS_CHILD | WS_VISIBLE, 0, 36, rect.right, rect.bottom - 36, mainWnd, NULL, gInstance, NULL);

        SetTimer(mainWnd, 1, 30, NULL);
        RebuildUI();
        return true;
    }

    void close() {
        if (mainWnd) KillTimer(mainWnd, 1);
        ClosePluginView();
        if (mainWnd) { DestroyWindow(mainWnd); mainWnd = NULL; containerWnd = NULL; }
        AEffEditor::close();
    }
};

// ============================================================================
// Vst3BridgeEffect Implementation
// ============================================================================
Vst3BridgeEffect::Vst3BridgeEffect(audioMasterCallback audioMaster)
    : AudioEffectX(audioMaster, 1, MAX_BRIDGE_PARAMS),
      bridgeEditor(NULL), hostApp(NULL), vst3Module(NULL), plugProvider(NULL),
      component(NULL), controller(NULL), processor(NULL),
      clapDll(NULL), clapEntry(NULL), clapPlugin(NULL), clapParams(NULL), clapGui(NULL),
      clapActivated(false), clapProcessing(false), clapCallbackRequested(false),
      silentInL(NULL), silentInR(NULL), silentOutL(NULL), silentOutR(NULL),
      allocatedFrames(0), isLoaded(false), isClapLoaded(false), isActive(false) {

    InitializeCriticalSection(&cs);
    memset(&clapHost, 0, sizeof(clapHost));
    clapHost.clap_version = CLAP_VERSION;
    clapHost.host_data = this;
    clapHost.name = "Universal Clap/VST3 Bridge";
    clapHost.vendor = "Custom";
    clapHost.url = "";
    clapHost.version = "1.0.0";
    clapHost.get_extension = &ClapGetExtension;
    clapHost.request_restart = &ClapRequestRestart;
    clapHost.request_process = &ClapRequestProcess;
    clapHost.request_callback = &ClapRequestCallback;

    setNumInputs(2);
    setNumOutputs(2);
#if IS_FX_BRIDGE
    setUniqueID('CFxB');
    isSynth(false);
#else
    setUniqueID('CSyB');
    isSynth(true);
#endif
    canProcessReplacing();

    bridgeEditor = new Vst3BridgeEditor(this);
    setEditor(bridgeEditor);
    TryAutoLoadFromIni();
}

Vst3BridgeEffect::~Vst3BridgeEffect() {
    UnloadPlugin();
    if (silentInL) delete[] silentInL;
    if (silentInR) delete[] silentInR;
    if (silentOutL) delete[] silentOutL;
    if (silentOutR) delete[] silentOutR;
    DeleteCriticalSection(&cs);
}

void Vst3BridgeEffect::TryAutoLoadFromIni() {
    char dllPath[MAX_PATH] = {0};
    if (GetModuleFileNameA(gInstance, dllPath, MAX_PATH)) {
        char* dot = strrchr(dllPath, '.');
        if (dot) strcpy(dot, ".ini");
        FILE* f = fopen(dllPath, "r");
        if (f) {
            char targetPath[MAX_PATH] = {0};
            if (fgets(targetPath, MAX_PATH, f)) {
                size_t len = strlen(targetPath);
                while (len > 0 && (targetPath[len - 1] == '\r' || targetPath[len - 1] == '\n'))
                    targetPath[--len] = '\0';
                if (len > 0) LoadPlugin(targetPath);
            }
            fclose(f);
        }
    }
}

void Vst3BridgeEffect::UnloadPlugin() {
    EnterCriticalSection(&cs);
    isLoaded = false;
    isClapLoaded = false;
    isActive = false;

    // Clean up CLAP
    if (clapPlugin) {
        if (clapProcessing) { clapPlugin->stop_processing(clapPlugin); clapProcessing = false; }
        if (clapActivated) { clapPlugin->deactivate(clapPlugin); clapActivated = false; }
        clapPlugin->destroy(clapPlugin);
        clapPlugin = NULL;
    }
    clapParams = NULL;
    clapGui = NULL;
    if (clapEntry) { clapEntry->deinit(); clapEntry = NULL; }
    if (clapDll) { FreeLibrary(clapDll); clapDll = NULL; }

    // Clean up VST3
    if (processor && component) {
        processor->setProcessing(false);
        component->setActive(false);
    }
    if (processor) { processor->release(); processor = NULL; }
    if (plugProvider) { delete plugProvider; plugProvider = NULL; component = NULL; controller = NULL; }
    if (vst3Module) { delete vst3Module; vst3Module = NULL; }
    if (hostApp) { hostApp->release(); hostApp = NULL; }
    params.clear();
    LeaveCriticalSection(&cs);
}

bool Vst3BridgeEffect::LoadPlugin(const char* path) {
    if (HasClapExtension(path)) return LoadClapPlugin(path);
    return LoadVst3Plugin(path);
}

bool Vst3BridgeEffect::LoadClapPlugin(const char* path) {
    UnloadPlugin();
    EnterCriticalSection(&cs);

    HMODULE dll = LoadLibraryA(path);
    if (!dll) {
        char buf[128];
        sprintf(buf, "LoadLibraryA failed (Error %lu) - needs Win7+ API", GetLastError());
        MessageBoxA(NULL, buf, "CLAP Bridge", MB_OK | MB_ICONERROR);
        LeaveCriticalSection(&cs);
        return false;
    }

    const clap_plugin_entry_t* entry = (const clap_plugin_entry_t*)GetProcAddress(dll, "clap_entry");
    if (!entry || !entry->init(path)) {
        MessageBoxA(NULL, "clap_entry missing or entry->init() failed", "CLAP Bridge", MB_OK | MB_ICONERROR);
        FreeLibrary(dll);
        LeaveCriticalSection(&cs);
        return false;
    }

    const clap_plugin_factory_t* factory = (const clap_plugin_factory_t*)entry->get_factory(CLAP_PLUGIN_FACTORY_ID);
    if (!factory || factory->get_plugin_count(factory) == 0) {
        entry->deinit();
        FreeLibrary(dll);
        LeaveCriticalSection(&cs);
        return false;
    }

    const clap_plugin_descriptor_t* desc = factory->get_plugin_descriptor(factory, 0);
    if (!desc) {
        entry->deinit();
        FreeLibrary(dll);
        LeaveCriticalSection(&cs);
        return false;
    }

    const clap_plugin_t* plug = factory->create_plugin(factory, &clapHost, desc->id);
    if (!plug || !plug->init(plug)) {
        if (plug) plug->destroy(plug);
        entry->deinit();
        FreeLibrary(dll);
        LeaveCriticalSection(&cs);
        return false;
    }

    clapDll = dll;
    clapEntry = entry;
    clapPlugin = plug;
    clapParams = (const clap_plugin_params_t*)plug->get_extension(plug, CLAP_EXT_PARAMS);
    clapGui = (const clap_plugin_gui_t*)plug->get_extension(plug, CLAP_EXT_GUI);

    if (clapParams) {
        uint32_t count = clapParams->count(plug);
        for (uint32_t i = 0; i < count && params.size() < MAX_BRIDGE_PARAMS; i++) {
            clap_param_info_t info;
            if (clapParams->get_info(plug, i, &info)) {
                BridgeParamInfo bp;
                bp.isClap = true;
                bp.vst3Id = 0;
                bp.clapId = info.id;
                bp.clapCookie = info.cookie;
                bp.clapMin = info.min_value;
                bp.clapMax = info.max_value;
                strncpy(bp.title, info.name, 63);
                bp.title[63] = '\0';

                double curVal = info.default_value;
                clapParams->get_value(plug, info.id, &curVal);
                double span = bp.clapMax - bp.clapMin;
                bp.currentValue = (span > 0.0) ? (float)((curVal - bp.clapMin) / span) : 0.0f;
                params.push_back(bp);
            }
        }
    }

    loadedPath = path;
    loadedName = desc->name ? desc->name : "CLAP Plugin";
    isLoaded = true;
    isClapLoaded = true;

    double sr = getSampleRate() > 0 ? getSampleRate() : 44100.0;
    uint32_t bs = getBlockSize() > 0 ? (uint32_t)getBlockSize() : 512;
    if (clapPlugin->activate(clapPlugin, sr, 1, bs)) {
        clapActivated = true;
        if (clapPlugin->start_processing(clapPlugin)) clapProcessing = true;
        isActive = true;
    }

    LeaveCriticalSection(&cs);
    updateDisplay();
    return true;
}

bool Vst3BridgeEffect::LoadVst3Plugin(const char* path) {
    UnloadPlugin();
    EnterCriticalSection(&cs);

    hostApp = new BridgeHostApp();
    vst3Module = new VstModule(path);
    IPluginFactory* factory = vst3Module->getFactory();
    if (!factory) {
        delete vst3Module; vst3Module = NULL;
        hostApp->release(); hostApp = NULL;
        LeaveCriticalSection(&cs);
        return false;
    }

    IPluginFactory2* factory2 = NULL;
    if (factory) factory->queryInterface(IPluginFactory2::iid, (void**)&factory2);

    PClassInfo2 targetClass;
    bool found = false;
    if (factory2) {
        for (int32 i = 0; i < factory2->countClasses(); i++) {
            PClassInfo2 ci;
            if (factory2->getClassInfo2(i, &ci) == kResultTrue && strcmp(ci.category, kVstAudioEffectClass) == 0) {
                targetClass = ci;
                found = true;
                break;
            }
        }
        factory2->release();
    }

    if (!found) {
        delete vst3Module; vst3Module = NULL;
        hostApp->release(); hostApp = NULL;
        LeaveCriticalSection(&cs);
        return false;
    }

    plugProvider = new PlugProvider(factory, targetClass, true);
    component = plugProvider->getComponent();
    if (!component) {
        delete plugProvider; plugProvider = NULL;
        delete vst3Module; vst3Module = NULL;
        hostApp->release(); hostApp = NULL;
        LeaveCriticalSection(&cs);
        return false;
    }

    controller = plugProvider->getController();
    component->queryInterface(IAudioProcessor::iid, (void**)&processor);

    if (controller) {
        int32 count = controller->getParameterCount();
        for (int32 i = 0; i < count && params.size() < MAX_BRIDGE_PARAMS; i++) {
            ParameterInfo pi;
            if (controller->getParameterInfo(i, pi) == kResultTrue) {
                if (pi.flags & ParameterInfo::kIsReadOnly) continue;
                BridgeParamInfo bp;
                bp.isClap = false;
                bp.vst3Id = pi.id;
                bp.clapId = 0;
                bp.clapCookie = NULL;
                bp.clapMin = 0.0;
                bp.clapMax = 1.0;
                UString128(pi.title).toAscii(bp.title, 63);
                bp.title[63] = '\0';
                bp.currentValue = (float)controller->getParamNormalized(pi.id);
                params.push_back(bp);
            }
        }
    }

    loadedPath = path;
    loadedName = targetClass.name;
    isLoaded = true;
    isClapLoaded = false;

    SpeakerArrangement stereo = SpeakerArr::kStereo;
    if (processor) {
        processor->setBusArrangements(&stereo, 1, &stereo, 1);
        ProcessSetup setup;
        setup.processMode = kRealtime;
        setup.symbolicSampleSize = kSample32;
        setup.maxSamplesPerBlock = getBlockSize() > 0 ? getBlockSize() : 512;
        setup.sampleRate = getSampleRate() > 0 ? getSampleRate() : 44100.0;
        processor->setupProcessing(setup);
    }

    component->activateBus(kAudio, kOutput, 0, true);
    component->activateBus(kAudio, kInput, 0, true);
    component->activateBus(kEvent, kInput, 0, true);
    component->setActive(true);
    if (processor) processor->setProcessing(true);
    isActive = true;

    LeaveCriticalSection(&cs);
    updateDisplay();
    return true;
}

void Vst3BridgeEffect::setSampleRate(float sampleRate) {
    AudioEffectX::setSampleRate(sampleRate);
    if (isLoaded) LoadPlugin(loadedPath.c_str());
}

void Vst3BridgeEffect::setBlockSize(VstInt32 blockSize) {
    AudioEffectX::setBlockSize(blockSize);
    if (isLoaded) LoadPlugin(loadedPath.c_str());
}

void Vst3BridgeEffect::resume() {
    AudioEffectX::resume();
}

void Vst3BridgeEffect::suspend() {
    AudioEffectX::suspend();
}

VstInt32 Vst3BridgeEffect::processEvents(VstEvents* events) {
    EnterCriticalSection(&cs);
    if (isLoaded && events) {
        for (VstInt32 i = 0; i < events->numEvents; i++) {
            if (events->events[i]->type == kVstMidiType) {
                VstMidiEvent* me = (VstMidiEvent*)events->events[i];
                uint8_t b0 = (uint8_t)me->midiData[0];
                uint8_t b1 = (uint8_t)me->midiData[1];
                uint8_t b2 = (uint8_t)me->midiData[2];

                if (isClapLoaded) {
                    clapInEvents.AddMidi((uint32_t)me->deltaFrames, b0, b1, b2);
                } else {
                    Event e = {0};
                    e.busIndex = 0;
                    e.sampleOffset = me->deltaFrames;
                    e.flags = Event::kIsLive;
                    uint8_t status = b0 & 0xF0;
                    uint8_t channel = b0 & 0x0F;
                    if (status == 0x90 && b2 > 0) {
                        e.type = Event::kNoteOnEvent;
                        e.noteOn.channel = channel;
                        e.noteOn.pitch = b1;
                        e.noteOn.velocity = b2 / 127.0f;
                        e.noteOn.noteId = -1;
                        vst3EventList.addEvent(e);
                    } else if (status == 0x80 || (status == 0x90 && b2 == 0)) {
                        e.type = Event::kNoteOffEvent;
                        e.noteOff.channel = channel;
                        e.noteOff.pitch = b1;
                        e.noteOff.velocity = b2 / 127.0f;
                        e.noteOff.noteId = -1;
                        vst3EventList.addEvent(e);
                    }
                }
            }
        }
    }
    LeaveCriticalSection(&cs);
    return 1;
}

void Vst3BridgeEffect::processReplacing(float** inputs, float** outputs, VstInt32 sampleFrames) {
    if (!TryEnterCriticalSection(&cs)) {
        for (int c = 0; c < 2; c++) memset(outputs[c], 0, sampleFrames * sizeof(float));
        return;
    }

    if (!isLoaded || !isActive) {
        for (int c = 0; c < 2; c++) {
#if IS_FX_BRIDGE
            if (inputs && inputs[c]) memcpy(outputs[c], inputs[c], sampleFrames * sizeof(float));
            else memset(outputs[c], 0, sampleFrames * sizeof(float));
#else
            memset(outputs[c], 0, sampleFrames * sizeof(float));
#endif
        }
        LeaveCriticalSection(&cs);
        return;
    }

    if (allocatedFrames < sampleFrames) {
        if (silentInL) delete[] silentInL;
        if (silentInR) delete[] silentInR;
        if (silentOutL) delete[] silentOutL;
        if (silentOutR) delete[] silentOutR;
        silentInL = new float[sampleFrames];
        silentInR = new float[sampleFrames];
        silentOutL = new float[sampleFrames];
        silentOutR = new float[sampleFrames];
        allocatedFrames = sampleFrames;
    }
    memset(silentInL, 0, sampleFrames * sizeof(float));
    memset(silentInR, 0, sampleFrames * sizeof(float));
    memset(silentOutL, 0, sampleFrames * sizeof(float));
    memset(silentOutR, 0, sampleFrames * sizeof(float));

    float* inPtrs[2] = {
        (inputs && inputs[0]) ? inputs[0] : silentInL,
        (inputs && inputs[1]) ? inputs[1] : silentInR
    };
    float* outPtrs[2] = {
        (outputs && outputs[0]) ? outputs[0] : silentOutL,
        (outputs && outputs[1]) ? outputs[1] : silentOutR
    };

    // 1. Process CLAP Plugin
    if (isClapLoaded && clapPlugin) {
        clap_audio_buffer_t inBuf = {0};
        inBuf.data32 = inPtrs;
        inBuf.channel_count = 2;

        clap_audio_buffer_t outBuf = {0};
        outBuf.data32 = outPtrs;
        outBuf.channel_count = 2;

        clap_process_t proc = {0};
        proc.steady_time = -1;
        proc.frames_count = (uint32_t)sampleFrames;
        proc.transport = NULL;
        proc.audio_inputs = &inBuf;
        proc.audio_inputs_count = 1;
        proc.audio_outputs = &outBuf;
        proc.audio_outputs_count = 1;
        proc.in_events = &clapInEvents.iface;
        proc.out_events = &clapOutEvents.iface;

        clapPlugin->process(clapPlugin, &proc);
        clapInEvents.Clear();
        LeaveCriticalSection(&cs);
        return;
    }

    // 2. Process VST3 Plugin
    if (processor) {
        AudioBusBuffers inBus;
        inBus.numChannels = 2;
        inBus.silenceFlags = 0;
        inBus.channelBuffers32 = inPtrs;

        AudioBusBuffers outBus;
        outBus.numChannels = 2;
        outBus.silenceFlags = 0;
        outBus.channelBuffers32 = outPtrs;

        ProcessData data;
        data.processMode = kRealtime;
        data.symbolicSampleSize = kSample32;
        data.numSamples = sampleFrames;
        data.numInputs = 1;
        data.numOutputs = 1;
        data.inputs = &inBus;
        data.outputs = &outBus;
        data.inputEvents = &vst3EventList;
        data.inputParameterChanges = &vst3ParamChanges;

        processor->process(data);
        vst3EventList.clear();
        vst3ParamChanges.clearQueue();
    }
    LeaveCriticalSection(&cs);
}

void Vst3BridgeEffect::setParameter(VstInt32 index, float value) {
    if (index < 0 || index >= (VstInt32)params.size()) return;
    params[index].currentValue = value;
    if (bridgeEditor) bridgeEditor->SyncSliderToHost(index, value);

    EnterCriticalSection(&cs);
    if (params[index].isClap && isClapLoaded) {
        double scaled = params[index].clapMin + (double)value * (params[index].clapMax - params[index].clapMin);
        clapInEvents.AddParamValue(0, params[index].clapId, params[index].clapCookie, scaled);
    } else {
        if (controller) controller->setParamNormalized(params[index].vst3Id, value);
        int32 queueIdx = 0;
        IParamValueQueue* queue = vst3ParamChanges.addParameterData(params[index].vst3Id, queueIdx);
        if (queue) {
            int32 ptIdx = 0;
            queue->addPoint(0, value, ptIdx);
        }
    }
    LeaveCriticalSection(&cs);
}

float Vst3BridgeEffect::getParameter(VstInt32 index) {
    if (index < 0 || index >= (VstInt32)params.size()) return 0.0f;
    return params[index].currentValue;
}

void Vst3BridgeEffect::getParameterName(VstInt32 index, char* text) {
    if (index >= 0 && index < (VstInt32)params.size()) strcpy(text, params[index].title);
    else sprintf(text, "Slot %d", index + 1);
}

void Vst3BridgeEffect::getParameterDisplay(VstInt32 index, char* text) {
    if (index >= 0 && index < (VstInt32)params.size()) sprintf(text, "%.2f", params[index].currentValue);
    else strcpy(text, "-");
}

void Vst3BridgeEffect::getParameterLabel(VstInt32 index, char* label) {
    strcpy(label, "");
}

bool Vst3BridgeEffect::getEffectName(char* name) {
    if (isLoaded) strncpy(name, loadedName.c_str(), 31);
#if IS_FX_BRIDGE
    else strcpy(name, "XP CLAP/VST3 FX");
#else
    else strcpy(name, "XP CLAP/VST3 Synth");
#endif
    name[31] = '\0';
    return true;
}

bool Vst3BridgeEffect::getVendorString(char* text) { strcpy(text, "Custom Bridge"); return true; }
bool Vst3BridgeEffect::getProductString(char* text) { strcpy(text, "Universal CLAP/VST3 Bridge"); return true; }

VstInt32 Vst3BridgeEffect::canDo(char* text) {
    if (!strcmp(text, "receiveVstEvents") || !strcmp(text, "receiveVstMidiEvent") ||
        !strcmp(text, "sendVstEvents") || !strcmp(text, "sendVstMidiEvent") ||
        !strcmp(text, "sizeWindow")) return 1;
    return -1;
}

AudioEffect* createEffectInstance(audioMasterCallback audioMaster) {
    return new Vst3BridgeEffect(audioMaster);
}
