#pragma once

#include <cstdint>

namespace rex::audio::xmo_opus {

struct Decoder;

Decoder* Create(int channels, int rate = 48000);
void Destroy(Decoder* decoder);
void Reset(Decoder* decoder);
int Decode(Decoder* decoder, const uint8_t* packet, int size, float* pcm, int max_samples);

}
