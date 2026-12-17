#pragma once
// sceSas, the PSP's sound mixer library (HLE): the game's voices (VAG ADPCM
// sounds, music, effects) with their pitch, volume and envelopes, mixed in
// software and sent to the audio output.
#include "psprecomp/runtime.hpp"

namespace spongebob {

void register_sas_hle(psprecomp::Runtime &runtime);

}
