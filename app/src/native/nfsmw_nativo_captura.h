#pragma once

#include <functional>

namespace rex::ui {
class Presenter;
struct RawImage;
}

namespace nfsmw::captura {

void Arrancar(std::function<rex::ui::Presenter*()> obtener_presentador);

using Capturador = std::function<bool(rex::ui::RawImage&)>;
void Arrancar(Capturador capturar);

void Parar();

}
