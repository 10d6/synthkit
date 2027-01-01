// The synth's sample pack (API.md §5c): one read-only block of bytes shipped
// with it, in a format of the synth's own. Named by PACK in
// synthkit_add_synth.
#pragma once

#include <cstddef>

namespace sk {

struct Pack {
  const unsigned char* data = nullptr;   // 16-byte aligned
  std::size_t size = 0;
  bool empty() const { return size == 0; }
};

// The pack, from Synth::prepare on (any thread; it never changes or moves
// after that). Empty for a synth without one, and in the page's silent copies
// of the synth, which are never prepared.
Pack pack();

#if defined(__wasm__)
void setPack(Pack p);   // for web/wasm/api.cpp: the page hands the audio copy its pack
#endif

}  // namespace sk
