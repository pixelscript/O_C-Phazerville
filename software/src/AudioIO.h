#pragma once

#include <Audio.h>

namespace OC {
  namespace AudioIO {
    // total block size including header is 260 bytes
    // 252 * 260 fits nicely into two 32KB pages
    const int AUDIO_MEMORY = 252;
    AudioStream& InputStream(int interface = 0);
    AudioStream& OutputStream();
#ifdef STANDALONE_FIRMWARE
    // The I2S2 output itself, without the routing passthrough (one block less
    // latency). Create your source objects before calling this.
    AudioStream& DirectOutput();
#endif
    void Init();
  }
}
