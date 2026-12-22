#pragma once

namespace nfsmw::perfil_pc {

#if defined(_WIN32)
void Arrancar();
void Parar();
void VolcarPilas(const char* motivo);
#else
inline void Arrancar() {}
inline void Parar() {}
inline void VolcarPilas(const char*) {}
#endif

}
