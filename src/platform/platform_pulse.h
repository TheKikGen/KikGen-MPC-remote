// PulseAudio backend entry points (Linux, loaded at run time).
#pragma once

namespace plat {

// True when libpulse-simple can be loaded and a server answers.
bool pulseAvailable();

// Creates a sink that plays through PulseAudio; the caller owns it.
class AudioSink* createPulseSink();

}  // namespace plat
