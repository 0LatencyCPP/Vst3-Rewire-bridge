#undef UNICODE
#undef _UNICODE

// Set to 0 for Instrument Bridge (Vst3Bridge.dll) or 1 for Audio FX Bridge (Vst3FxBridge.dll)
#define IS_FX_BRIDGE 0
#define MAX_BRIDGE_PARAMS 64

#include <windows.h>
#include <commdlg.h>
#include <commctrl.h>
#include <stdio.h>
#include <vector>
#include <string>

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
#include "pluginterfaces/gui/iplugview.h"
#include "public.sdk/source/vst/hosting/eventlist.cpp"
#include "public.sdk/source/vst/hosting/parameterchanges.cpp"
#include "public.sdk/source/common/memorystream.cpp"

#pragma comment(lib, "comdlg32.lib")
#pragma comment(lib, "comctl32.lib")

#define IDM_FILE_LOAD_VST3  1001
#define IDM_FILE_UNLOAD     1002
#define IDC_SLIDER_BASE     2000
#define gDllInstance        ((HINSTANCE)hInstance)

using namespace Steinberg;
using namespace Steinberg::Vst;

static void String128ToAscii (const String128 src, char* dst, int maxLen)
{
	int i = 0;
	for (; i < maxLen - 1 && src[i] != 0; ++i)
		dst[i] = (src[i] < 128) ? (char)src[i] : '?';
	dst[i] = 0;
}

class BridgePlugFrame : public IPlugFrame, public FObject
{
public:
	BridgePlugFrame (HWND hwnd, ERect* r, AudioEffectX* fx) : window (hwnd), rect (r), effect (fx) {}
	tresult PLUGIN_API resizeView (IPlugView* view, ViewRect* newSize) override
	{
		if (!newSize) return kResultFalse;
		int w = newSize->right - newSize->left;
		int h = (newSize->bottom - newSize->top) + 36;
		if (rect)
		{
			rect->top    = 0;
			rect->left   = 0;
			rect->bottom = (VstInt16)h;
			rect->right  = (VstInt16)w;
		}
		if (window)
			SetWindowPos (window, NULL, 0, 0, w, h, SWP_NOMOVE | SWP_NOZORDER);
		if (effect)
			effect->sizeWindow (w, h);
		if (view) view->onSize (newSize);
		return kResultTrue;
	}
	OBJ_METHODS (BridgePlugFrame, FObject)
	REFCOUNT_METHODS (FObject)
	DEF_INTERFACES_1 (IPlugFrame, FObject)
private:
	HWND window;
	ERect* rect;
	AudioEffectX* effect;
};

class BridgeEditor : public AEffEditor
{
public:
	BridgeEditor (AudioEffect* effect);
	~BridgeEditor ();

	bool getRect (ERect** ppRect) override { *ppRect = &rect; return true; }
	bool open (void* ptr) override;
	void close () override;
	void RebuildUI ();
	void SyncSliderFromHost (int paramIndex, float value);

private:
	static LRESULT CALLBACK HostContainerProc (HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
	void UpdateScrollBar ();

	HWND containerWnd;
	IPlugView* view;
	BridgePlugFrame* frame;
	ERect rect;
	int contentHeight;
	int scrollY;
	std::vector<HWND> sliders;
	std::vector<HWND> valueLabels;
};
class Vst3BridgeEffect : public AudioEffectX
{
public:
	Vst3BridgeEffect (audioMasterCallback audioMaster)
		: AudioEffectX (audioMaster, 1, MAX_BRIDGE_PARAMS),
		  module (0), provider (0), component (0), processor (0), controller (0),
		  maxBlockSize (512), editorPtr (0)
	{
		InitializeCriticalSection (&lock);
		setNumInputs (2);
		setNumOutputs (2);
		canProcessReplacing (true);

#if IS_FX_BRIDGE
		setUniqueID ('V3FX');
		isSynth (false);
		strcpy (pluginName, "VST3 FX Bridge");
#else
		setUniqueID ('V3BR');
		isSynth (true);
		strcpy (pluginName, "VST3 Bridge");
#endif

		char* fakeArgv[1] = { (char*)"Vst3Bridge.dll" };
		static Validator hostCtx (1, fakeArgv);

		TryAutoLoadFromIni ();

		editorPtr = new BridgeEditor (this);
		setEditor (editorPtr);
	}

	~Vst3BridgeEffect ()
	{
		UnloadVst3Plugin ();
		DeleteCriticalSection (&lock);
	}

	void TryAutoLoadFromIni ()
	{
		if (!gDllInstance) return;
		char iniPath[MAX_PATH] = {0};
		GetModuleFileNameA (gDllInstance, iniPath, MAX_PATH);
		char* dot = strrchr (iniPath, '.');
		if (dot) strcpy (dot, ".ini");

		FILE* f = fopen (iniPath, "r");
		if (f)
		{
			char vstPath[MAX_PATH] = {0};
			int idx = 0;
			if (fgets (vstPath, MAX_PATH, f))
			{
				size_t len = strlen (vstPath);
				while (len > 0 && (vstPath[len - 1] == '\r' || vstPath[len - 1] == '\n'))
					vstPath[--len] = 0;
				fscanf (f, "%d", &idx);
				if (vstPath[0] != 0)
					LoadVst3Plugin (vstPath, idx);
			}
			fclose (f);
		}
	}

	void UnloadVst3Plugin ()
	{
		EnterCriticalSection (&lock);
		IAudioProcessor* p = processor;
		processor = 0;
		mappedParams.clear ();
		LeaveCriticalSection (&lock);

		if (p) { p->setProcessing (false); p->release (); }
		if (component) { component->setActive (false); }
		if (provider) { provider->releasePlugIn (component, controller); delete provider; provider = 0; }
		component = 0;
		controller = 0;
		if (module) { delete module; module = 0; }
	}

	void LoadVst3Plugin (const char* path, int forcedIndex = -1)
	{
		UnloadVst3Plugin ();

		module = new VstModule (path);
		if (!module->isValid ()) { delete module; module = 0; return; }

		IPluginFactory* factory = module->getFactory ();
		IPluginFactory2* factory2 = 0;
		factory->queryInterface (IPluginFactory2::iid, (void**)&factory2);
		if (!factory2) return;

		int chosen = -1;
		std::vector<int> audioIndices;
		for (int32 i = 0; i < factory->countClasses (); ++i)
		{
			PClassInfo2 info;
			if (factory2->getClassInfo2 (i, &info) == kResultTrue && strcmp (info.category, kVstAudioEffectClass) == 0)
			{
				audioIndices.push_back (i);
				if (chosen == -1) chosen = i;
			}
		}

		if (forcedIndex >= 0 && forcedIndex < (int)audioIndices.size ())
		{
			chosen = audioIndices.at (forcedIndex);
		}
		else if (audioIndices.size () > 1)
		{
			AllocConsole ();
			FILE* fp;
			freopen_s (&fp, "CONOUT$", "w", stdout);
			freopen_s (&fp, "CONIN$", "r", stdin);
			printf ("=== Select Plugin From VST3 Bundle ===\n");
			for (size_t k = 0; k < audioIndices.size (); ++k)
			{
				PClassInfo2 info;
				factory2->getClassInfo2 (audioIndices.at (k), &info);
				printf (" [%d] %s (%s)\n", (int)k, info.name, info.subCategories);
			}
			printf ("\nEnter number: ");
			int pick = 0;
			if (scanf ("%d", &pick) == 1 && pick >= 0 && pick < (int)audioIndices.size ())
				chosen = audioIndices.at (pick);
			FreeConsole ();
		}

		if (chosen >= 0)
		{
			PClassInfo2 sel;
			factory2->getClassInfo2 (chosen, &sel);
			strncpy (pluginName, sel.name, 63);

			provider = new PlugProvider (factory, sel, true);
			component = provider->getComponent ();
			controller = provider->getController ();
			if (component)
			{
				component->queryInterface (IAudioProcessor::iid, (void**)&processor);
				if (controller)
				{
					MemoryStream ms;
					if (component->getState (&ms) == kResultTrue)
					{
						ms.seek (0, IBStream::kIBSeekSet, 0);
						controller->setComponentState (&ms);
					}
					BuildParameterMap ();
				}
				component->activateBus (kAudio, kInput, 0, true);
				component->activateBus (kAudio, kOutput, 0, true);
				component->activateBus (kEvent, kInput, 0, true);
				SetupVst3Audio ();
			}
		}
		factory2->release ();
		updateDisplay ();
	}

	void BuildParameterMap ()
	{
		EnterCriticalSection (&lock);
		mappedParams.clear ();
		if (controller)
		{
			int32 total = controller->getParameterCount ();
			for (int32 i = 0; i < total && (int)mappedParams.size () < MAX_BRIDGE_PARAMS; ++i)
			{
				ParameterInfo pInfo;
				if (controller->getParameterInfo (i, pInfo) == kResultTrue)
				{
					if (!(pInfo.flags & ParameterInfo::kIsReadOnly))
						mappedParams.push_back (pInfo);
				}
			}
		}
		LeaveCriticalSection (&lock);
	}

	void setParameter (VstInt32 index, float value) override
	{
		EnterCriticalSection (&lock);
		if (controller && index >= 0 && index < (VstInt32)mappedParams.size ())
		{
			ParamID id = mappedParams.at (index).id;
			controller->setParamNormalized (id, value);
			int32 qIdx = 0;
			IParamValueQueue* q = paramChanges.addParameterData (id, qIdx);
			if (q)
			{
				int32 ptIdx = 0;
				q->addPoint (0, value, ptIdx);
			}
		}
		LeaveCriticalSection (&lock);

		if (editorPtr)
			editorPtr->SyncSliderFromHost (index, value);
	}

	float getParameter (VstInt32 index) override
	{
		float val = 0.0f;
		EnterCriticalSection (&lock);
		if (controller && index >= 0 && index < (VstInt32)mappedParams.size ())
			val = (float)controller->getParamNormalized (mappedParams.at (index).id);
		LeaveCriticalSection (&lock);
		return val;
	}

	void getParameterName (VstInt32 index, char* text) override
	{
		EnterCriticalSection (&lock);
		if (index >= 0 && index < (VstInt32)mappedParams.size ())
			String128ToAscii (mappedParams.at (index).title, text, kVstMaxParamStrLen);
		else
			sprintf (text, "Param %d", (int)index + 1);
		LeaveCriticalSection (&lock);
	}

	void getParameterDisplay (VstInt32 index, char* text) override
	{
		EnterCriticalSection (&lock);
		if (controller && index >= 0 && index < (VstInt32)mappedParams.size ())
		{
			ParamID id = mappedParams.at (index).id;
			ParamValue norm = controller->getParamNormalized (id);
			String128 str;
			if (controller->getParamStringByValue (id, norm, str) == kResultTrue)
				String128ToAscii (str, text, kVstMaxParamStrLen);
			else
				sprintf (text, "%.2f", norm);
		}
		else
		{
			strcpy (text, "-");
		}
		LeaveCriticalSection (&lock);
	}

	void getParameterLabel (VstInt32 index, char* text) override
	{
		EnterCriticalSection (&lock);
		if (index >= 0 && index < (VstInt32)mappedParams.size ())
			String128ToAscii (mappedParams.at (index).units, text, kVstMaxParamStrLen);
		else
			text[0] = 0;
		LeaveCriticalSection (&lock);
	}

	void SetupVst3Audio ()
	{
		if (!processor || !component) return;
		ProcessSetup setup;
		setup.processMode = kRealtime;
		setup.symbolicSampleSize = kSample32;
		setup.maxSamplesPerBlock = maxBlockSize;
		setup.sampleRate = getSampleRate () > 0 ? getSampleRate () : 44100.0;

		processor->setupProcessing (setup);
		component->setActive (true);
		processor->setProcessing (true);
	}

	void setSampleRate (float sampleRate) override
	{
		AudioEffectX::setSampleRate (sampleRate);
		EnterCriticalSection (&lock);
		if (processor && component)
		{
			processor->setProcessing (false);
			component->setActive (false);
			SetupVst3Audio ();
		}
		LeaveCriticalSection (&lock);
	}

	void setBlockSize (VstInt32 blockSize) override
	{
		AudioEffectX::setBlockSize (blockSize);
		maxBlockSize = blockSize;
		EnterCriticalSection (&lock);
		if (processor && component)
		{
			processor->setProcessing (false);
			component->setActive (false);
			SetupVst3Audio ();
		}
		LeaveCriticalSection (&lock);
	}

	VstInt32 processEvents (VstEvents* ev) override
	{
		if (!ev) return 0;
		EnterCriticalSection (&lock);
		for (VstInt32 i = 0; i < ev->numEvents; ++i)
		{
			VstEvent* baseEv = *(ev->events + i);
			if (baseEv->type == kVstMidiType)
			{
				VstMidiEvent* me = (VstMidiEvent*)baseEv;
				BYTE status = me->midiData[0] & 0xF0;
				BYTE ch     = me->midiData[0] & 0x0F;
				BYTE d1     = me->midiData[1] & 0x7F;
				BYTE d2     = me->midiData[2] & 0x7F;

				Event e;
				ZeroMemory (&e, sizeof (e));
				e.busIndex = 0;
				e.sampleOffset = me->deltaFrames;
				e.flags = Event::kIsLive;

				if (status == 0x90 && d2 > 0)
				{
					e.type = Event::kNoteOnEvent;
					e.noteOn.channel = ch;
					e.noteOn.pitch = d1;
					e.noteOn.velocity = d2 / 127.0f;
					e.noteOn.noteId = d1;
					midiEvents.addEvent (e);
				}
				else if (status == 0x80 || (status == 0x90 && d2 == 0))
				{
					e.type = Event::kNoteOffEvent;
					e.noteOff.channel = ch;
					e.noteOff.pitch = d1;
					e.noteOff.velocity = d2 / 127.0f;
					e.noteOff.noteId = d1;
					midiEvents.addEvent (e);
				}
			}
		}
		LeaveCriticalSection (&lock);
		return 1;
	}

	void processReplacing (float** inputs, float** outputs, VstInt32 sampleFrames) override
	{
		EnterCriticalSection (&lock);
		float* inL = *inputs;
		float* inR = *(inputs + 1);
		float* outL = *outputs;
		float* outR = *(outputs + 1);

		if (processor && sampleFrames > 0)
		{
			static std::vector<float> tmpInL, tmpInR;
			if ((int)tmpInL.size () < sampleFrames)
			{
				tmpInL.resize (sampleFrames);
				tmpInR.resize (sampleFrames);
			}
			memcpy (&tmpInL.at (0), inL, sampleFrames * sizeof (float));
			memcpy (&tmpInR.at (0), inR, sampleFrames * sizeof (float));

			memset (outL, 0, sampleFrames * sizeof (float));
			memset (outR, 0, sampleFrames * sizeof (float));

			float* inPtrs[2] = { &tmpInL.at (0), &tmpInR.at (0) };
			AudioBusBuffers inBus;
			inBus.numChannels = 2;
			inBus.channelBuffers32 = inPtrs;

			AudioBusBuffers outBus;
			outBus.numChannels = 2;
			outBus.channelBuffers32 = outputs;

			ProcessData data;
			data.processMode = kRealtime;
			data.symbolicSampleSize = kSample32;
			data.numSamples = sampleFrames;
			data.numInputs = 1;
			data.numOutputs = 1;
			data.inputs = &inBus;
			data.outputs = &outBus;
			data.inputEvents = &midiEvents;
			data.inputParameterChanges = &paramChanges;

			processor->process (data);
		}
		else if (inL != outL)
		{
			memcpy (outL, inL, sampleFrames * sizeof (float));
			memcpy (outR, inR, sampleFrames * sizeof (float));
		}
		midiEvents.clear ();
		paramChanges.clearQueue ();
		LeaveCriticalSection (&lock);
	}

	bool getEffectName (char* name) override { vst_strncpy (name, pluginName, kVstMaxEffectNameLen); return true; }
	bool getProductString (char* text) override { vst_strncpy (text, pluginName, kVstMaxProductStrLen); return true; }
	bool getVendorString (char* text) override { vst_strncpy (text, "XP VST3 Bridge", kVstMaxVendorStrLen); return true; }
	VstInt32 canDo (char* text) override
	{
		if (!strcmp (text, "receiveVstEvents") || !strcmp (text, "receiveVstMidiEvent")) return 1;
		return 0;
	}

	IEditController* getVst3Controller () { return controller; }
	const char* getLoadedName () const { return pluginName; }
	int getMappedParamCount () const { return (int)mappedParams.size (); }
	const ParameterInfo& getMappedParamInfo (int i) const { return mappedParams.at (i); }

private:
	VstModule* module;
	PlugProvider* provider;
	IComponent* component;
	IAudioProcessor* processor;
	IEditController* controller;
	CRITICAL_SECTION lock;
	EventList midiEvents;
	ParameterChanges paramChanges;
	VstInt32 maxBlockSize;
	char pluginName[64];
	BridgeEditor* editorPtr;
	std::vector<ParameterInfo> mappedParams;
};
BridgeEditor::BridgeEditor (AudioEffect* effect)
	: AEffEditor (effect), containerWnd (0), view (0), frame (0), contentHeight (380), scrollY (0)
{
	rect.top = 0; rect.left = 0; rect.bottom = 420; rect.right = 640;
}

BridgeEditor::~BridgeEditor ()
{
	close ();
}

void BridgeEditor::SyncSliderFromHost (int paramIndex, float value)
{
	if (!containerWnd || paramIndex < 0 || paramIndex >= (int)sliders.size ()) return;
	if (sliders.at (paramIndex))
		SendMessageA (sliders.at (paramIndex), TBM_SETPOS, TRUE, (LPARAM)(value * 1000.0f));
	if (paramIndex < (int)valueLabels.size () && valueLabels.at (paramIndex))
	{
		char buf[32];
		sprintf (buf, "%.2f", value);
		SetWindowTextA (valueLabels.at (paramIndex), buf);
	}
}

void BridgeEditor::UpdateScrollBar ()
{
	if (!containerWnd) return;
	RECT rc;
	GetClientRect (containerWnd, &rc);
	int clientH = rc.bottom - rc.top;

	SCROLLINFO si;
	ZeroMemory (&si, sizeof (si));
	si.cbSize = sizeof (si);
	si.fMask = SIF_RANGE | SIF_PAGE | SIF_POS;
	si.nMin = 0;
	si.nMax = (contentHeight > clientH) ? contentHeight : clientH;
	si.nPage = clientH;
	si.nPos = scrollY;
	SetScrollInfo (containerWnd, SB_VERT, &si, TRUE);
}

LRESULT CALLBACK BridgeEditor::HostContainerProc (HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
{
	BridgeEditor* ed = (BridgeEditor*)GetWindowLongPtr (hwnd, GWLP_USERDATA);
	if (msg == WM_SIZE && ed)
	{
		ed->rect.right = LOWORD (lParam);
		ed->rect.bottom = HIWORD (lParam);
		ed->UpdateScrollBar ();
		return 0;
	}
	else if (msg == WM_VSCROLL && ed)
	{
		SCROLLINFO si;
		ZeroMemory (&si, sizeof (si));
		si.cbSize = sizeof (si);
		si.fMask = SIF_ALL;
		GetScrollInfo (hwnd, SB_VERT, &si);

		int oldY = si.nPos;
		switch (LOWORD (wParam))
		{
			case SB_LINEUP:        si.nPos -= 28; break;
			case SB_LINEDOWN:      si.nPos += 28; break;
			case SB_PAGEUP:        si.nPos -= si.nPage; break;
			case SB_PAGEDOWN:      si.nPos += si.nPage; break;
			case SB_THUMBTRACK:    si.nPos = si.nTrackPos; break;
		}
		si.fMask = SIF_POS;
		SetScrollInfo (hwnd, SB_VERT, &si, TRUE);
		GetScrollInfo (hwnd, SB_VERT, &si);
		if (si.nPos != oldY)
		{
			ed->scrollY = si.nPos;
			ScrollWindowEx (hwnd, 0, oldY - si.nPos, NULL, NULL, NULL, NULL, SW_SCROLLCHILDREN | SW_INVALIDATE);
		}
		return 0;
	}
	else if (msg == WM_COMMAND && ed)
	{
		int id = LOWORD (wParam);
		Vst3BridgeEffect* fx = (Vst3BridgeEffect*)ed->getEffect ();
		if (id == IDM_FILE_LOAD_VST3 && fx)
		{
			char vstPath[MAX_PATH] = {0};
			OPENFILENAMEA ofn;
			ZeroMemory (&ofn, sizeof (ofn));
			ofn.lStructSize = sizeof (ofn);
			ofn.hwndOwner = hwnd;
			ofn.lpstrFilter = "VST3 Plugins (*.vst3)\0*.vst3\0All Files (*.*)\0*.*\0";
			ofn.lpstrFile = vstPath;
			ofn.nMaxFile = MAX_PATH;
			ofn.lpstrTitle = "Select a VST3 Plugin";
			ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;
			if (GetOpenFileNameA (&ofn))
			{
				fx->LoadVst3Plugin (vstPath);
				ed->RebuildUI ();
			}
			return 0;
		}
		else if (id == IDM_FILE_UNLOAD && fx)
		{
			fx->UnloadVst3Plugin ();
			ed->RebuildUI ();
			return 0;
		}
	}
	else if (msg == WM_HSCROLL && ed)
	{
		HWND slider = (HWND)lParam;
		int ctrlId = GetDlgCtrlID (slider);
		int idx = ctrlId - IDC_SLIDER_BASE;
		Vst3BridgeEffect* fx = (Vst3BridgeEffect*)ed->getEffect ();
		if (fx && idx >= 0 && idx < fx->getMappedParamCount ())
		{
			LRESULT pos = SendMessageA (slider, TBM_GETPOS, 0, 0);
			float norm = (float)pos / 1000.0f;
			fx->setParameterAutomated (idx, norm);

			if (idx < (int)ed->valueLabels.size () && ed->valueLabels.at (idx))
			{
				char buf[32];
				sprintf (buf, "%.2f", norm);
				SetWindowTextA (ed->valueLabels.at (idx), buf);
			}
		}
		return 0;
	}
	else if (msg == WM_CTLCOLORSTATIC)
	{
		HDC hdc = (HDC)wParam;
		SetTextColor (hdc, RGB (230, 230, 230));
		SetBkColor (hdc, RGB (42, 45, 52));
		static HBRUSH hBrush = CreateSolidBrush (RGB (42, 45, 52));
		return (LRESULT)hBrush;
	}
	return DefWindowProcA (hwnd, msg, wParam, lParam);
}
bool BridgeEditor::open (void* ptr)
{
	AEffEditor::open (ptr);
	InitCommonControls ();
	HWND parent = (HWND)ptr;

	LONG style = GetWindowLongA (parent, GWL_STYLE);
	SetWindowLongA (parent, GWL_STYLE, style | WS_THICKFRAME | WS_MAXIMIZEBOX);

	WNDCLASSA wc;
	ZeroMemory (&wc, sizeof (wc));
	wc.lpfnWndProc = HostContainerProc;
	wc.hInstance = gDllInstance;
	wc.lpszClassName = "XpVst3BridgeContainer";
	wc.hbrBackground = CreateSolidBrush (RGB (42, 45, 52));
	RegisterClassA (&wc);

	containerWnd = CreateWindowA ("XpVst3BridgeContainer", "",
		WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN | WS_VSCROLL,
		0, 0, rect.right, rect.bottom, parent, NULL, gDllInstance, NULL);
	SetWindowLongPtr (containerWnd, GWLP_USERDATA, (LONG_PTR)this);

	RebuildUI ();
	return true;
}

void BridgeEditor::RebuildUI ()
{
	if (!containerWnd) return;

	if (view) { view->removed (); view->release (); view = 0; }
	if (frame) { frame->release (); frame = 0; }
	scrollY = 0;

	HWND child = GetWindow (containerWnd, GW_CHILD);
	while (child)
	{
		HWND next = GetWindow (child, GW_HWNDNEXT);
		DestroyWindow (child);
		child = next;
	}
	sliders.clear ();
	valueLabels.clear ();

	Vst3BridgeEffect* fx = (Vst3BridgeEffect*)getEffect ();
	IEditController* ctrl = fx ? fx->getVst3Controller () : 0;

	CreateWindowA ("BUTTON", "Load VST3...", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
		8, 6, 95, 24, containerWnd, (HMENU)IDM_FILE_LOAD_VST3, gDllInstance, NULL);
	CreateWindowA ("BUTTON", "Unload", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
		108, 6, 65, 24, containerWnd, (HMENU)IDM_FILE_UNLOAD, gDllInstance, NULL);

	char statusTxt[128];
	sprintf (statusTxt, "Loaded: %s", ctrl ? fx->getLoadedName () : "None (Click 'Load VST3...')");
	CreateWindowA ("STATIC", statusTxt, WS_CHILD | WS_VISIBLE | SS_LEFT,
		182, 10, 420, 20, containerWnd, NULL, gDllInstance, NULL);

	if (!ctrl)
	{
		contentHeight = 160;
		UpdateScrollBar ();
		return;
	}

	view = ctrl->createView (ViewType::kEditor);
	if (view && view->isPlatformTypeSupported (kPlatformTypeHWND) == kResultTrue)
	{
		ViewRect vr;
		if (view->getSize (&vr) == kResultTrue)
		{
			rect.right = (VstInt16)(vr.right - vr.left);
			rect.bottom = (VstInt16)((vr.bottom - vr.top) + 36);
			contentHeight = rect.bottom;
			SetWindowPos (containerWnd, NULL, 0, 0, rect.right, rect.bottom, SWP_NOMOVE | SWP_NOZORDER);
			fx->sizeWindow (rect.right, rect.bottom);
		}
		HWND viewHost = CreateWindowA ("STATIC", "", WS_CHILD | WS_VISIBLE,
			0, 36, rect.right, rect.bottom - 36, containerWnd, NULL, gDllInstance, NULL);
		frame = new BridgePlugFrame (viewHost, &rect, fx);
		view->setFrame (frame);
		view->attached ((void*)viewHost, kPlatformTypeHWND);
		UpdateScrollBar ();
		return;
	}

	if (view) { view->release (); view = 0; }

	int count = fx->getMappedParamCount ();
	int cols = (count > 10) ? 2 : 1;
	int rows = (cols == 2) ? (count + 1) / 2 : count;

	contentHeight = 52 + rows * 28;
	if (contentHeight < 180) contentHeight = 180;

	rect.right = (cols == 2) ? 650 : 350;
	rect.bottom = (VstInt16)((contentHeight > 520) ? 520 : contentHeight);
	SetWindowPos (containerWnd, NULL, 0, 0, rect.right, rect.bottom, SWP_NOMOVE | SWP_NOZORDER);
	fx->sizeWindow (rect.right, rect.bottom);
	UpdateScrollBar ();

	for (int i = 0; i < count; ++i)
	{
		const ParameterInfo& pInfo = fx->getMappedParamInfo (i);
		int col = i / rows;
		int row = i % rows;
		int x = 10 + col * 310;
		int y = 44 + row * 28;

		char pName[64];
		String128ToAscii (pInfo.title, pName, 64);

		CreateWindowA ("STATIC", pName, WS_CHILD | WS_VISIBLE | SS_LEFT,
			x, y + 3, 105, 18, containerWnd, NULL, gDllInstance, NULL);

		HWND hSlider = CreateWindowA (TRACKBAR_CLASSA, "", WS_CHILD | WS_VISIBLE | TBS_HORZ | TBS_NOTICKS,
			x + 108, y, 145, 22, containerWnd, (HMENU)(UINT_PTR)(IDC_SLIDER_BASE + i), gDllInstance, NULL);
		SendMessageA (hSlider, TBM_SETRANGE, TRUE, MAKELONG (0, 1000));
		ParamValue cur = ctrl->getParamNormalized (pInfo.id);
		SendMessageA (hSlider, TBM_SETPOS, TRUE, (LPARAM)(cur * 1000.0));
		sliders.push_back (hSlider);

		char valBuf[32];
		sprintf (valBuf, "%.2f", cur);
		HWND hVal = CreateWindowA ("STATIC", valBuf, WS_CHILD | WS_VISIBLE | SS_RIGHT,
			x + 256, y + 3, 38, 18, containerWnd, NULL, gDllInstance, NULL);
		valueLabels.push_back (hVal);
	}
}

void BridgeEditor::close ()
{
	if (view) { view->removed (); view->release (); view = 0; }
	if (frame) { frame->release (); frame = 0; }
	if (containerWnd) { DestroyWindow (containerWnd); containerWnd = 0; }
	AEffEditor::close ();
}

AudioEffect* createEffectInstance (audioMasterCallback audioMaster)
{
	return new Vst3BridgeEffect (audioMaster);
}
