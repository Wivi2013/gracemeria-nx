#pragma once

#include <cstdint>

namespace nfsmw::reflejo_demanda {

constexpr uint32_t kDireccion = 0x07C5A000;

void AnotarLectura();
void AnotarCopia();
void AnotarSwap();

bool MedirVisibilidad();
bool VisibilidadComprobada();
void AnotarVisible(bool medido);
void AnotarOculto();
void AnotarTestigo(bool con_muestras);

}
