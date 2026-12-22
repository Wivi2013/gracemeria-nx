#pragma once

#include <chrono>
#include <cstdint>
#include <memory>

#include <rex/system/interfaces/graphics.h>

namespace nfsmw::nativo {

bool Activo();

uint32_t ProgresoAnillo();

bool EsperarProgresoAnillo(uint32_t visto, std::chrono::microseconds limite);

void AvisarProgresoAnillo();

uint64_t SwapsNativos();

std::unique_ptr<rex::system::IGraphicsSystem> CrearSistemaGrafico();

}
