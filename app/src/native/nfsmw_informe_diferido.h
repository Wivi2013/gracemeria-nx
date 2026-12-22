#pragma once
#include <string>

#include <rex/logging.h>

namespace nfsmw::nativo {
void InformeDiferido(std::string linea);
}

#define NFSMW_INFORME_DIFERIDO(...) ::nfsmw::nativo::InformeDiferido(fmt::format(__VA_ARGS__))
