set(SYNTHKIT_PACK_PART_BYTES 30000)   # a small pack, still in several parts: the page's loader is tested
synthkit_add_synth(hits SOURCES src/Synth.cpp PACK hits.pack)
