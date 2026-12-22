#include <cstdint>
#include <string>

#include "native/nfsmw_ajustes_graficos.h"
#include "native/nfsmw_reflejo_demanda.h"

namespace nfsmw::guardia30 {
void Latir(double) {}
void Informe() {}
bool SinSombras(bool del_usuario) { return del_usuario; }
}

namespace nfsmw::escenario_lod {
std::string Resumen() { return {}; }
}

namespace nfsmw::render_targets {
uint32_t MuestrasOriginalesModoActual(const uint8_t*) { return 1; }
}

namespace nfsmw::reflejo_demanda {
void AnotarLectura() {}
void AnotarCopia() {}
void AnotarSwap() {}
bool MedirVisibilidad() { return false; }
bool VisibilidadComprobada() { return false; }
void AnotarVisible(bool) {}
void AnotarOculto() {}
void AnotarTestigo(bool) {}
}

namespace nfsmw::ajustes {
Posproceso LeerPosproceso() { return {}; }
uint64_t VersionPosproceso() { return 0; }
bool AntialiasingFxaa() { return false; }
int ResplandorCielo() { return 0; }
int TratamientoVisual() { return 0; }
void VigilarAjustesEnVivo() {}
void AplicarAjustesGraficos() {}
void OcultarAjustesSinEfecto() {}
}

namespace nfsmw::nativo {
void ActivarConsumidorMarcadores(bool) {}
void AnotarComprobacionMarcador(bool, uint32_t, uint32_t, uint32_t, uint32_t) {}
}
