#include "Controller.h"
#include "PluginIds.h"
#include "Processor.h"
#include "engine/Version.h"
#include "public.sdk/source/main/pluginfactory_constexpr.h"

using namespace orizon;

BEGIN_FACTORY_DEF(vst3::kVendorName, vst3::kVendorUrl, vst3::kVendorEmail, 2)

// Class flags are 0, not kDistributable: the controller shares the processor's engine
// in-process.
DEF_CLASS(vst3::kProcessorUid, Steinberg::PClassInfo::kManyInstances, kVstAudioEffectClass,
          vst3::kProductName, 0, vst3::kSubCategories, engine::kVersionString, kVstVersionString,
          vst3::Processor::createInstance, nullptr)

DEF_CLASS(vst3::kControllerUid, Steinberg::PClassInfo::kManyInstances, kVstComponentControllerClass,
          vst3::kProductName, 0, "", engine::kVersionString, kVstVersionString,
          vst3::Controller::createInstance, nullptr)

END_FACTORY
