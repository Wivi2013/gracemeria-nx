#pragma once

#include <cstdint>

namespace nfsmw::ajustes {

struct Posproceso {
  bool activo = false;
  float brillo = 0.0f;
  float contraste = 1.0f;
  float saturacion = 1.0f;
  float vibracion = 0.0f;
  float temperatura = 0.0f;
  float gamma = 1.0f;
  float tinte_r = 1.0f;
  float tinte_g = 1.0f;
  float tinte_b = 1.0f;
  float tinte = 0.0f;
  float vineta = 0.0f;
  float lineas = 0.0f;
};

Posproceso LeerPosproceso();

uint64_t VersionPosproceso();

bool AntialiasingFxaa();

int ResplandorCielo();

int TratamientoVisual();

void VigilarAjustesEnVivo();

void AplicarAjustesGraficos();

void OcultarAjustesSinEfecto();

}
