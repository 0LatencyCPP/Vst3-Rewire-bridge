#include "pluginterfaces/base/ipluginbase.h"
#include "pluginterfaces/base/ibstream.h"
#include "pluginterfaces/test/itest.h"
#include "pluginterfaces/gui/iplugview.h"

namespace Steinberg {
	DEF_CLASS_IID (ITest)
	DEF_CLASS_IID (ITestFactory)
	DEF_CLASS_IID (ITestResult)
	DEF_CLASS_IID (ITestSuite)

	DEF_CLASS_IID (IPluginBase)
	DEF_CLASS_IID (IPluginFactory2)
	DEF_CLASS_IID (IPlugView)
	DEF_CLASS_IID (IPlugFrame)
	DEF_CLASS_IID (IBStream)
}
