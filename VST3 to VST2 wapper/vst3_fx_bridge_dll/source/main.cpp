#undef UNICODE
#undef _UNICODE
#include <windows.h>
#include <commdlg.h>
#include <stdio.h>
#include <vector>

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

using namespace Steinberg;
using namespace Steinberg::Vst;

class Vst3BridgeEffect;

// Custom IPlugFrame so VST3 GUIs resize inside the VST2 host editor window
class BridgePlugFrame : public IPlugFrame, public FObject
{
public:
	BridgePlugFrame (HWND hwnd, ERect* r) : window (hwnd), rect (r) {}
	tresult PLUGIN_API resizeView (IPlugView* view, ViewRect* newSize) override
	{
		if (!newSize) return kResultFalse;
		if (rect)
		{
			rect->top    = (VstInt16)newSize->top;
			rect->left   = (VstInt16)newSize->left;
			rect->bottom = (VstInt16)newSize->bottom;
			rect->right  = (VstInt16)newSize->right;
		}
		if (window)
			SetWindowPos (window, NULL, 0, 0, newSize->right - newSize->left, newSize->bottom - newSize->top, SWP_NOMOVE | SWP_NOZORDER);
		if (view) view->onSize (newSize);
		return kResultTrue;
	}
	OBJ_METHODS (BridgePlugFrame, FObject)
	REFCOUNT_METHODS (FObject)
	DEF_INTERFACES_1 (IPlugFrame, FObject)
private:
	HWND window;
	ERect* rect;
};
class BridgeEditor : public AEffEditor
{
public:
	BridgeEditor (AudioEffect* effect, IEditController* ctrl)
		: AEffEditor (effect), controller (ctrl), view (0), frame (0)
	{
		rect.top = 0; rect.left = 0; rect.bottom = 320; rect.right = 520;
		if (controller)
		{
			view = controller->createView (ViewType::kEditor);
			if (view)
			{
				ViewRect vr;
				if (view->getSize (&vr) == kResultTrue)
				{
					rect.top    = (VstInt16)vr.top;
					rect.left   = (VstInt16)vr.left;
					rect.bottom = (VstInt16)vr.bottom;
					rect.right  = (VstInt16)vr.right;
				}
			}
		}
	}

	~BridgeEditor ()
	{
		if (view) { view->release (); view = 0; }
	}

	bool getRect (ERect** ppRect) override { *ppRect = &rect; return true; }

	bool open (void* ptr) override
	{
		AEffEditor::open (ptr);
		HWND parent = (HWND)ptr;
		if (view && view->isPlatformTypeSupported (kPlatformTypeHWND) == kResultTrue)
		{
			frame = new BridgePlugFrame (parent, &rect);
			view->setFrame (frame);
			view->attached (ptr, kPlatformTypeHWND);
		}
		return true;
	}

	void close () override
	{
		if (view) view->removed ();
		if (frame) { frame->release (); frame = 0; }
		AEffEditor::close ();
	}

private:
	IEditController* controller;
	IPlugView* view;
	BridgePlugFrame* frame;
	ERect rect;
};

class Vst3BridgeEffect : public AudioEffectX
{
public:
	Vst3BridgeEffect (audioMasterCallback audioMaster)
		: AudioEffectX (audioMaster, 1, 0),
		  module (0), provider (0), component (0), processor (0), controller (0),
		  maxBlockSize (512)
	{
		InitializeCriticalSection (&lock);
		setNumInputs (2);
		setNumOutputs (2);
        setUniqueID ('V3FX');
        canProcessReplacing (true);
        isSynth (false);
        strcpy (pluginName, "VST3 FX Bridge");


		char* fakeArgv[1] = { (char*)"Vst3Bridge.dll" };
		static Validator hostCtx (1, fakeArgv);

		char vstPath[MAX_PATH] = {0};
		OPENFILENAMEA ofn;
		ZeroMemory (&ofn, sizeof (ofn));
		ofn.lStructSize = sizeof (ofn);
		ofn.lpstrFilter = "VST3 Plugins (*.vst3)\0*.vst3\0All Files (*.*)\0*.*\0";
		ofn.lpstrFile = vstPath;
		ofn.nMaxFile = MAX_PATH;
		ofn.lpstrTitle = "Select a VST3 Plugin to Wrap Inside VST2 Host";
		ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;

		if (GetOpenFileNameA (&ofn))
			LoadVst3Plugin (vstPath);

		if (controller)
			setEditor (new BridgeEditor (this, controller));
	}

	~Vst3BridgeEffect ()
	{
		EnterCriticalSection (&lock);
		IAudioProcessor* p = processor;
		processor = 0;
		LeaveCriticalSection (&lock);

		if (p) { p->setProcessing (false); p->release (); }
		if (component) component->setActive (false);
		if (provider) { provider->releasePlugIn (component, controller); delete provider; }
		if (module) delete module;
		DeleteCriticalSection (&lock);
	}

	void LoadVst3Plugin (const char* path)
	{
		module = new VstModule (path);
		if (!module->isValid ()) return;

		IPluginFactory* factory = module->getFactory ();
		IPluginFactory2* factory2 = 0;
		factory->queryInterface (IPluginFactory2::iid, (void**)&factory2);
		if (!factory2) return;

		// Pick first Audio/Instrument class (or prompt if multi-plugin bundle like mda-vst3)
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

		// If multi-plugin bundle (like mda-vst3.vst3), show quick selection console
		if (audioIndices.size () > 1)
		{
			AllocConsole ();
			FILE* fp;
			freopen_s (&fp, "CONOUT$", "w", stdout);
			freopen_s (&fp, "CONIN$", "r", stdin);
			printf ("=== Select Plugin From VST3 Bundle ===\n");
			for (size_t k = 0; k < audioIndices.size (); ++k)
			{
				PClassInfo2 info;
				factory2->getClassInfo2 (audioIndices[k], &info);
				printf (" [%d] %s (%s)\n", (int)k, info.name, info.subCategories);
			}
			printf ("\nEnter number: ");
			int pick = 0;
			if (scanf ("%d", &pick) == 1 && pick >= 0 && pick < (int)audioIndices.size ())
				chosen = audioIndices[pick];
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
				}
				component->activateBus (kAudio, kInput, 0, true);
				component->activateBus (kAudio, kOutput, 0, true);
				component->activateBus (kEvent, kInput, 0, true);
				SetupVst3Audio ();
			}
		}
		factory2->release ();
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
			if (ev->events[i]->type == kVstMidiType)
			{
				VstMidiEvent* me = (VstMidiEvent*)ev->events[i];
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
		if (processor && sampleFrames > 0)
		{
			static std::vector<float> tmpInL, tmpInR;
			if ((int)tmpInL.size () < sampleFrames)
			{
				tmpInL.resize (sampleFrames);
				tmpInR.resize (sampleFrames);
			}
			memcpy (&tmpInL[0], inputs[0], sampleFrames * sizeof (float));
			memcpy (&tmpInR[0], inputs[1], sampleFrames * sizeof (float));

			memset (outputs[0], 0, sampleFrames * sizeof (float));
			memset (outputs[1], 0, sampleFrames * sizeof (float));

			float* inPtrs[2] = { &tmpInL[0], &tmpInR[0] };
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
		else if (inputs[0] != outputs[0])
		{
			memcpy (outputs[0], inputs[0], sampleFrames * sizeof (float));
			memcpy (outputs[1], inputs[1], sampleFrames * sizeof (float));
		}
		midiEvents.clear ();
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
};

AudioEffect* createEffectInstance (audioMasterCallback audioMaster)
{
	return new Vst3BridgeEffect (audioMaster);
}
