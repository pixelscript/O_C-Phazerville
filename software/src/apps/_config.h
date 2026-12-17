// workaround
namespace menu = OC::menu;

#ifdef TAPE_FIRMWARE
// Tape image (multiboot slot 2): Setup/About plus the tape looper only.
#include "SETTINGS.h"
#include "Tape.h"

namespace OC {
static AppContainer<void
  , AppSettings
  , AppTape
> app_container;

static constexpr int DEFAULT_APP_INDEX = 1;
static constexpr uint16_t DEFAULT_APP_ID = decltype(app_container)::GetAppIDAtIndex<DEFAULT_APP_INDEX>();
}

#elif defined(BREAKS_FIRMWARE)
// Breaks image (multiboot slot 3): Setup/About plus the break sampler only.
#include "SETTINGS.h"
#include "Breaks.h"

namespace OC {
static AppContainer<void
  , AppSettings
  , AppBreaks
> app_container;

static constexpr int DEFAULT_APP_INDEX = 1;
static constexpr uint16_t DEFAULT_APP_ID = decltype(app_container)::GetAppIDAtIndex<DEFAULT_APP_INDEX>();
}

#else // !TAPE_FIRMWARE && !BREAKS_FIRMWARE

#ifndef NO_HEMISPHERE

#ifdef ARDUINO_TEENSY41
#include "Quadrants.h"
#else
#include "Hemisphere.h"
#endif

#endif

#include "Calibr8or.h"
#include "Scenery.h"
#include "ASR.h"
#ifdef ENABLE_APP_H1200
#include "H1200.h"
#endif
#ifdef ENABLE_APP_AUTOMATONNETZ
#include "Automatonnetz.h"
#endif
#include "Sequins.h"
#include "QQ.h"
#include "DQ.h"
#include "Quadraturia.h"
#include "Lorenz.h"
#include "Piqued.h"
#include "BBGEN.h"
#include "Viznutcracker.h"
#include "Chords.h"
#ifdef ENABLE_APP_REFERENCES
#include "References.h"
#endif
// #include "Passencore.h"
#include "CaptainMIDI.h"
#include "TheDarkestTimeline.h"
#include "Enigma.h"
#ifdef ENABLE_APP_NEURAL_NETWORK
#include "NeuralNetwork.h"
#endif
#include "ScaleEditor.h"
#include "WaveformEditor.h"
#include "PongGame.h"
#ifdef ENABLE_APP_OCTOPUS
#include "Octopus.h"
#endif
#include "Backup.h"
#include "SETTINGS.h"


namespace OC {

/*
// The order in the AppContainer is not inconsequential.
// Each app's Start() method is called in sequence.
// For example, the default quantizer settings from Hemisphere
// are overwritten when Calibr8or loads its settings
*/

// Instantiate the available apps below.
// Any type not listed here should not exist, i.e. the linker should be able to
// triage all code (minus any dangling static parts).

static AppContainer<void // this space intentionally left blank
  , AppSettings
#ifndef NO_HEMISPHERE
  #ifdef ARDUINO_TEENSY41
  , AppQuadrants
  #else
  , AppHemisphere
  #endif
#endif
#ifdef ENABLE_APP_CALIBR8OR
  , AppCalibr8or
#endif
#ifdef ENABLE_APP_SCENES
  , AppScenery
#endif
#ifdef ENABLE_APP_MIDI
  , AppCaptainMIDI
#endif
#ifdef ENABLE_APP_DARKEST_TIMELINE
  , TheDarkestTimeline
#endif
#ifdef ENABLE_APP_ENIGMA
  , AppEnigma
#endif
#ifdef ENABLE_APP_NEURAL_NETWORK
  , AppNeuralNetwork
#endif
#ifdef ENABLE_APP_PASSENCORE
  // , AppPassencore
#endif
#ifdef ENABLE_APP_ASR
  , AppASR
#endif
#ifdef ENABLE_APP_H1200
  , AppH1200
#endif
#ifdef ENABLE_APP_AUTOMATONNETZ
  , AppAutomatonnetz
#endif
#ifdef ENABLE_APP_QUANTERMAIN
  , AppQuadQuantizer
#endif
#ifdef ENABLE_APP_METAQ
  , AppDualQuantizer
#endif
#ifdef ENABLE_APP_POLYLFO
  , AppPolyLfo
#endif
#ifdef ENABLE_APP_LORENZ
  , AppLorenzGenerator
#endif
#ifdef ENABLE_APP_PIQUED
  , AppQuadEnvelopeGenerator
#endif
#ifdef ENABLE_APP_SEQUINS
  , AppDualSequencer
#endif
#ifdef ENABLE_APP_BBGEN
  , AppQuadBouncingBalls
#endif
#ifdef ENABLE_APP_BYTEBEATGEN
  , AppQuadByteBeats
#endif
#ifdef ENABLE_APP_CHORDS
  , AppChordQuantizer
#endif
#ifdef ENABLE_APP_REFERENCES
  , AppReferences
#endif
#ifdef ENABLE_APP_PONG
  , AppPong
#endif
#ifdef ENABLE_APP_OCTOPUS
  , AppOctopus
#endif
  , AppScaleEditor
#ifndef NO_HEMISPHERE
  , AppWaveformEditor
#endif
  , AppBackup
> app_container;

static_assert(decltype(app_container)::TotalAppDataStorageSize() < AppData::kAppDataSize,
              "Apps use too much EEPROM space!");

static constexpr int DEFAULT_APP_INDEX = 1;
static constexpr uint16_t DEFAULT_APP_ID = decltype(app_container)::GetAppIDAtIndex<DEFAULT_APP_INDEX>();

}

#endif // TAPE_FIRMWARE / BREAKS_FIRMWARE
