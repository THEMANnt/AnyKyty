# libSceAudioOut

## change [sceAudioOut2LoPortGetStateEx](../../../core/libs/prx/libSceAudioOut/src/Unimplemented.cpp) (libSceAudioOut) - absent

- [sceAudioOut2LoPortGetStateEx](../../../core/libs/prx/libSceAudioOut/src/AudioOut2Low.cpp) (libSceAudioOut) - the later firmware module takes a port, a state output and an optional extra byte output. AnyKyty rejects a null state and calls `sceAudioOut2PortGetState` to validate the handle and fill the state. After success it writes zero to the extra byte when supplied, with a checked copy preserving `errno`. An unwritable extra byte returns the invalid-parameter error after the state call. The console's extended device flags and extra byte remain unverified.

## remove [sceAudioOut2LoPortGetStateEx](../../../core/libs/prx/libSceAudioOut/src/Unimplemented.cpp) (libSceAudioOut) - unknown signature
