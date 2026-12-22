#pragma once

#include <cstdint>

namespace rex::filesystem::opus {

struct Decoder;

Decoder* Create(int channels);
void Destroy(Decoder* decoder);
void Reset(Decoder* decoder);
int Decode(Decoder* decoder, const uint8_t* packet, int size, float* pcm, int max_samples);

}
