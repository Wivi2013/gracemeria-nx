#include "nfsmw_nativo_dibujos.h"
#include "nfsmw_esperas_tiron.h"

#include "nfsmw_nativo_vertices_dedupe.h"
#include "nfsmw_nativo_texturas_pool.h"

#include "nfsmw_ajustes_graficos.h"
#if __has_include("nfsmw_nativo_resplandor_energia_spirv.h") && __has_include("nfsmw_nativo_resplandor_suave_spirv.h")
#include "nfsmw_nativo_resplandor_energia_spirv.h"
#include "nfsmw_nativo_resplandor_suave_spirv.h"
#else
#define NFSMW_SIN_VARIANTES_RESPLANDOR 1
static const uint32_t kSpirvResplandorEnergia[1] = {0};
static const uint32_t kSpirvResplandorSuave[1] = {0};
#endif
#include "nfsmw_nativo_shaders.h"
#include "nfsmw_nativo_ganchos.h"
#include "nfsmw_reflejo_demanda.h"
#include "nfsmw_shader_library.h"

#include <rex/cvar.h>
#include <rex/filesystem.h>

#include <rex/graphics/registers.h>
#include <rex/graphics/xenos.h>
#include <rex/logging.h>
#include <rex/system/xmemory.h>
#include <rex/thread.h>
#include <rex/ui/vulkan/util.h>

#if defined(__aarch64__)
#include <arm_neon.h>
#endif

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <new>
#include <thread>
#include <type_traits>
#include <utility>
#include <fstream>
#include <set>
#include <string>
#include <system_error>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#if defined(XXH_IMPLEM_13a8737387)
#error "xxhash.h ya se ha incluido con su implementacion antes de este punto: XXH_FORCE_MEMORY_ACCESS 0 llegaria tarde"
#endif
#undef XXH_FORCE_MEMORY_ACCESS
#define XXH_FORCE_MEMORY_ACCESS 0
#define XXH_INLINE_ALL
#include <xxhash.h>

#if REX_PLATFORM_SWITCH
#include "../../../sdk/src/core/threading_switch.h"
#endif

REXCVAR_DEFINE_BOOL(nfsmw_nativo_mosaico_rapido, true, "NFSMW",
                    "Renderizador nativo (24/09, build 167): desenmosaicado de texturas de 16 en 16 bytes con el "
                    "calculo de la fila hecho una vez. Los primeros 2000 niveles se comprueban contra el de siempre "
                    "y, si uno difiere, se apaga solo. false = el de siempre, bloque a bloque");

REXCVAR_DEFINE_BOOL(nfsmw_nativo_framebuffers_olvidan_vistas, true, "NFSMW",
                    "Renderizador nativo (25/09, build 184): al destruir una imagen de C2 se destruyen los "
                    "framebuffers que usan su vista, para que un handle reutilizado no devuelva uno viejo. false = "
                    "como antes");

REXCVAR_DEFINE_INT32(nfsmw_nativo_huellas_kb_fotograma, 6144, "NFSMW",
                     "Renderizador nativo (24/09, build 165): KB de texturas ESTABLES que el anillo vuelve a "
                     "comprobar como mucho en un fotograma; las que no caben esperan 1-2 fotogramas (8 veces "
                     "seguidas como mucho). Reparte las comprobaciones que coincidian en el mismo fotograma. "
                     "0 = sin limite, como antes");

REXCVAR_DEFINE_INT32(nfsmw_nativo_huellas_muestreo, 8, "NFSMW",
                     "Renderizador nativo (25/09, build 170): las texturas ESTABLES se recomprueban con la huella de "
                     "una muestra (primer y ultimo bloque de 4 KB y 1 de cada 8, base y mips) en vez de con todos sus "
                     "bytes; si la muestra cambia se sigue por el camino completo. N = 1 de cada N recomprobaciones de "
                     "cada textura sigue siendo completa, y las 3000 primeras hacen las dos huellas: con un solo "
                     "desacuerdo se apaga solo. 0 = siempre la huella completa, como antes")
    .range(0, 64);

REXCVAR_DEFINE_BOOL(nfsmw_sombras_sin_vegetacion, false, "NFSMW",
                    "No dibujar en el mapa de sombras lo que lleva prueba de alfa: arboles, arbustos y "
                    "vallas de alambre. Son el 55 % de los dibujos del pase y el 12 % de sus triangulos, "
                    "asi que ahorra poca GPU (-1,2 ms) y bastante CPU (-3,1 ms). Los arboles dejan de "
                    "proyectar sombra");

REXCVAR_DEFINE_BOOL(nfsmw_nativo_sin_desenfoque, true, "NFSMW",
                    "Quitar el desenfoque radial de la composicion final. Son 7 de los 12 muestreos del "
                    "unico cuadrilatero a pantalla completa del posproceso (1,5-2,0 ms reales). Se pierde "
                    "el difuminado de los bordes al acelerar y con el NOS: la imagen queda mas nitida");

REXCVAR_DEFINE_BOOL(nfsmw_nativo_omitir_sombras, false, "NFSMW",
                    "Renderizador nativo (prueba de FPS): no graba los dibujos del mapa de sombras "
                    "(destino solo de profundidad de 1600 o mas de pitch); recorte visible");
REXCVAR_DEFINE_BOOL(nfsmw_nativo_constantes_ubo, true, "NFSMW",
                    "Renderizador nativo: los shaders leen sus constantes de UBO dinamicos (banco de constantes en "
                    "Maxwell) en vez de por puntero de 64 bits. Mismos bytes: no cambia la imagen. Necesita la "
                    "biblioteca de shaders con SPEC_CONSTANT_CONSTANTES_UBO; false vuelve al puntero");
REXCVAR_DEFINE_INT32(nfsmw_nativo_constantes_ubo_alternar_s, 0, "NFSMW",
                     "Renderizador nativo (prueba): con N > 0 alterna las constantes entre puntero (tramos pares) y "
                     "UBO (tramos impares) cada N segundos y anota cada cambio, para comparar capturas de una escena "
                     "quieta en la misma ejecucion");
REXCVAR_DEFINE_BOOL(nfsmw_nativo_set4_diferencias, true, "NFSMW",
                    "Renderizador nativo (25/09, build 184): el conjunto 4 (constantes por UBO) por diferencias en "
                    "NVK: solo se mandan y se reenlazan los descriptores que cambian. Mismo resultado (se comprueba "
                    "sola). Necesita el Mesa con parche_nvk_set4; false = como siempre");
REXCVAR_DEFINE_INT32(nfsmw_nativo_set4_diferencias_alternar_s, 0, "NFSMW",
                     "Renderizador nativo (prueba, build 184): con N > 0 alterna el conjunto 4 por diferencias "
                     "(tramos impares) y como siempre (tramos pares) cada N segundos y anota cada cambio, para "
                     "comparar C6 subetapas en la misma ejecucion. 0 = no alterna");
REXCVAR_DEFINE_INT32(nfsmw_nativo_nvk_medir, 64, "NFSMW",
                     "Renderizador nativo (26/09, build 186): mide por partes dentro de NVK 1 de cada N llamadas "
                     "(potencia de 2; C6 NVK por partes cada 10 s). 0 = no mide")
    .range(0, 4096);
REXCVAR_DEFINE_BOOL(nfsmw_nativo_nvk_medir_fallos, false, "NFSMW",
                    "Renderizador nativo (prueba, build 186): lee antes lo que va a usar el enlace de pipeline y el "
                    "flush de shaders y lo mide aparte (cuanto son fallos de cache). Hace trabajo de mas: solo para "
                    "medir");
REXCVAR_DEFINE_BOOL(nfsmw_nativo_nvk_emision, true, "NFSMW",
                    "Renderizador nativo (26/09, build 186): NVK escribe cada orden del dibujo de una vez, con los "
                    "mismos bytes (se comprueba sola). false = como siempre");
REXCVAR_DEFINE_BOOL(nfsmw_nativo_nvk_cbufs, true, "NFSMW",
                    "Renderizador nativo (26/09, build 186): NVK solo mira las casillas de cbufs que pueden ensuciarse "
                    "y se salta el flush de cbufs si no hay nada sucio (se comprueba sola). false = como siempre");
REXCVAR_DEFINE_BOOL(nfsmw_nativo_nvk_dinamico, true, "NFSMW",
                    "Renderizador nativo (26/09, build 186): NVK solo emite los grupos de estado dinamico con bits "
                    "sucios (se comprueba sola). false = como siempre");
REXCVAR_DEFINE_BOOL(nfsmw_nativo_nvk_precarga, true, "NFSMW",
                    "Renderizador nativo (26/09, build 186): pistas de cache (PRFM) del pipeline y de los shaders antes "
                    "de usarlos, y el pipeline pedido tras PipelineDe. No cambia nada. false = sin pistas");
REXCVAR_DEFINE_INT32(nfsmw_nativo_nvk_alternar_s, 0, "NFSMW",
                     "Renderizador nativo (prueba, build 186): con N > 0 alterna las cuatro mejoras de NVK (tramos "
                     "impares encendidas, pares apagadas) cada N segundos, para comparar en la misma ejecucion. "
                     "0 = no alterna");

#if REX_PLATFORM_SWITCH
extern "C" {
struct NvkSwitchSet4Cuentas {
  uint64_t enlaces_diferencia;
  uint64_t enlaces_completos;
  uint64_t escrituras_raiz;
  uint64_t dwords_raiz;
  uint64_t cbufs_sucios;
  uint64_t cbufs_ahorrados;
  uint64_t dibujos;
  uint64_t comprobaciones;
  uint64_t diferencias;
};
struct NvkSwitchSet4 {
  int32_t version;
  int32_t pedido;
  int32_t entorno;
  int32_t apagado;
  NvkSwitchSet4Cuentas total;
};
extern NvkSwitchSet4 nvk_switch_set4 __attribute__((weak));
}
static_assert(sizeof(NvkSwitchSet4) == 16 + 9 * 8, "NvkSwitchSet4 tiene que medir lo mismo que en NVK");
#endif
#if REX_PLATFORM_SWITCH
extern "C" {
struct NvkSwParte {
  uint64_t veces;
  uint64_t ticks;
};
struct NvkSwMejora {
  int32_t pedido;
  int32_t apagado;
  uint64_t usos;
  uint64_t validadas;
  uint64_t diferencias;
  uint64_t sin_comprobar;
};
struct NvkSwitchDibujo {
  int32_t version;
  int32_t medir;
  int32_t medir_fallos;
  int32_t entorno;
  uint64_t ticks_por_segundo;
  NvkSwParte partes[16];
  uint64_t cuentas[13];
  NvkSwMejora mejoras[5];
};
extern NvkSwitchDibujo nvk_switch_dibujo __attribute__((weak));
void vk_switch_precargar_pipeline(VkPipeline pipeline) __attribute__((weak));
}
static_assert(sizeof(NvkSwitchDibujo) == 24 + 16 * 16 + 13 * 8 + 5 * 40, "NvkSwitchDibujo: el mismo tamano que en NVK");
#endif
REXCVAR_DEFINE_BOOL(nfsmw_nativo_cache_texturas_entre_fotogramas, true, "NFSMW",
                    "Renderizador nativo: las caches de samplers valen entre fotogramas (build 128) mientras no toque "
                    "comprobar el contenido de la textura. false: caducan en cada fotograma, como antes")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(nfsmw_nativo_mipmaps, true, "NFSMW",
                    "Renderizador nativo: sube los niveles de mip que trae el juego (como en la Xbox 360). false: solo "
                    "el nivel base, como antes de la build 136")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
#if REX_PLATFORM_SWITCH
constexpr int32_t kTexturasMbMaxPorDefecto = 512;
#else
constexpr int32_t kTexturasMbMaxPorDefecto = 384;
#endif
REXCVAR_DEFINE_INT32(nfsmw_nativo_texturas_mb_max, kTexturasMbMaxPorDefecto, "NFSMW",
                     "Renderizador nativo: MB de texturas a partir de los que se sueltan las que llevan mas tiempo sin "
                     "usarse (al menos 120 fotogramas), hasta bajar al 75 %. Si el juego las vuelve a pedir, se suben "
                     "otra vez. 0 = sin limite, como antes de la build 144")
    .range(0, 4096)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(nfsmw_nativo_texturas_enlace_hilo, true, "NFSMW",
                    "Renderizador nativo (25/09, build 184): el vkBindImageMemory de las texturas nuevas (reserva de "
                    "direccion y mapeo en Horizon, ~0,6 ms cada una) va en un hilo aparte y el anillo sigue grabando; "
                    "antes de enviar se espera lo que falte. Mismo resultado (se comprueba sola). false = en el anillo")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(nfsmw_nativo_texturas_enlace_hilo_prioridad, 0x2D, "NFSMW",
                     "Renderizador nativo (build 184): prioridad del hilo de enlaces de texturas. 0x2D, la del anillo: "
                     "por encima del invitado (0x3B) para que un ioctl terminado no espere nucleo, y fuera de las "
                     "franjas del audio (0x2B) y de la presentacion (0x2C). Casi todo el tiempo duerme en el ioctl")
    .range(0x2C, 0x3B)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(nfsmw_nativo_texturas_huella_hilo, false, "NFSMW",
                    "Renderizador nativo (26/09, build 185): la huella (XXH3), el desenmosaicado y el orden de bytes de "
                    "las texturas nuevas los hace un hilo aparte sobre una copia de la memoria del invitado tomada en el "
                    "anillo; antes de enviar se recoge lo que falte. Mismo resultado (se comprueba sola). false = en el "
                    "anillo, como antes")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(nfsmw_nativo_texturas_huella_hilo_prioridad, 0x2E, "NFSMW",
                     "Renderizador nativo (build 185): prioridad del hilo de huellas de texturas. 0x2E: por debajo del "
                     "anillo (0x2D), que lo desaloja en cuanto tiene trabajo, y por encima del invitado (0x3B), que asi "
                     "no lo deja sin nucleo; fuera del audio (0x2B) y de la presentacion (0x2C)")
    .range(0x2C, 0x3B)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(nfsmw_nativo_texturas_huella_hilo_nucleo, -2, "NFSMW",
                     "Renderizador nativo (build 185): nucleo preferido del hilo de huellas. -2 = automatico: el 2, o el "
                     "1 si el anillo corre en el 2 (en el nucleo del anillo, ocupado, casi no correria); -1 = el de por "
                     "defecto del proceso; 0-2 = uno concreto. No es exclusivo")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(nfsmw_nativo_texturas_huella_hilo_mb, 16, "NFSMW",
                     "Renderizador nativo (build 185): MB para las copias de la memoria del invitado de las texturas "
                     "nuevas de un envio. Lo que no cabe se prepara en el anillo, como antes")
    .range(4, 64)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(nfsmw_nativo_diag_reutilizar, true, "NFSMW",
                    "Renderizador nativo (26/09, build 186, solo medida): cuenta cuantas texturas nuevas tienen el "
                    "mismo contenido y forma que otra viva de la cache (el juego recarga los packs en otra direccion) "
                    "y cuantas de esas otras llevan mas de 120 fotogramas sin usarse. No cambia nada. false = sin "
                    "contar")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(nfsmw_nativo_pipelines_precalentar, true, "NFSMW",
                    "Renderizador nativo (26/09, build 186): al arrancar, un hilo de la prioridad mas baja vuelve a "
                    "crear en la cache de Vulkan los pipelines que el anillo creo en partidas anteriores "
                    "(su lista va en cache/nfsmw_nativo_pipelines.bin), con la misma funcion que el anillo, y los destruye: cuando el "
                    "anillo los pide ya estan compilados (sin los tirones de 70-160 ms por pipeline de la primera "
                    "carrera tras un cambio). No cambia ningun pipeline ni ningun dibujo. false = sin precalentar (la "
                    "lista se sigue guardando)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(nfsmw_nativo_prueba_sin_memoria_cada, 0, "NFSMW",
                     "Renderizador nativo (solo pruebas): finge que falta memoria en la GPU una de cada N reservas "
                     "de textura, para ejercitar la recuperacion. 0 = apagado")
    .range(0, 100000)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(nfsmw_nativo_diag_mips, false, "NFSMW",
                    "Renderizador nativo (diagnostico): compara el color medio de cada nivel de mip con el de la base en "
                    "las texturas DXT1/3/5 y 8888 y anota las que no se parecen (un nivel leido de otro sitio). No "
                    "cambia la imagen")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(nfsmw_nativo_prueba_depth_clamp, false, "NFSMW",
                    "Renderizador nativo (solo pruebas, 17/09 build 149): depthClampEnable en todos los pipelines. Imita "
                    "lo que parece hacer NVK en la consola con lo que queda detras del plano lejano (el sol de las "
                    "consultas de oclusion de la escena)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(nfsmw_nativo_resplandor_suave_alternar_s, 0, "NFSMW",
                     "Renderizador nativo (prueba, build 150): con N > 0 va rotando el resplandor del cielo original, "
                     "natural y suave (nfsmw_resplandor_cielo) cada N segundos y anota cada cambio, para comparar "
                     "capturas del mismo sitio");
REXCVAR_DEFINE_BOOL(nfsmw_nativo_prueba_oclusion_siempre, false, "NFSMW",
                    "Renderizador nativo (solo pruebas, 17/09 build 150): los dibujos sin color de una consulta de "
                    "oclusion en un destino de 640 o mas pasan la prueba de profundidad siempre. Separa un sol que no "
                    "cubre pixeles de uno tapado por la profundidad. Cambia lo que ve el juego")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(nfsmw_nativo_pase_sombras_sin_load, true, "NFSMW",
                    "Renderizador nativo (prueba de FPS): abre el pase del mapa de sombras sin cargar su "
                    "contenido previo (loadOp = DONT_CARE). Medido en la 112: no hay nada que ganar, el "
                    "loadOp de la profundidad no se paga en esta GPU (el pase con 0 triangulos cuesta "
                    "0,037 ms)");
REXCVAR_DEFINE_INT32(nfsmw_nativo_omitir_sombras_alternar_s, 0, "NFSMW",
                     "Renderizador nativo (prueba): con N > 0 omite las sombras en los tramos impares "
                     "de N segundos y anota cada cambio, para comparar capturas del mismo sitio");
REXCVAR_DEFINE_BOOL(nfsmw_nativo_diag_vertices_repetidos, false, "NFSMW",
                    "Renderizador nativo (diagnostico): cuenta los bytes de vertices que repiten "
                    "direccion, tamano y contenido en el mismo fotograma o respecto a uno anterior");
REXCVAR_DEFINE_BOOL(nfsmw_nativo_subidas_hilo, true, "NFSMW",
                    "Renderizador nativo: las copias de vertices al bufer de subida las hace un hilo aparte "
                    "mientras el hilo del anillo sigue grabando; se esperan antes de enviar el trabajo a la "
                    "GPU y antes de devolver el puntero de lectura al juego")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(nfsmw_nativo_subidas_hilo_prioridad, 0x2E, "NFSMW",
                     "Renderizador nativo (26/09, build 187): prioridad del hilo de copias de vertices. 0x2E: por "
                     "debajo del anillo (0x2D) y por encima del invitado (0x3A-0x3B), para que copie mientras el "
                     "anillo graba. 0x3B = como hasta la 186")
    .range(0x2C, 0x3B)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(nfsmw_nativo_subidas_hilo_nucleo, -2, "NFSMW",
                     "Renderizador nativo (26/09, build 191): nucleo preferido del hilo de copias de vertices. -2 = uno "
                     "distinto del del anillo; -1 = sin preferencia (como hasta la 190); 0-2 = ese")
    .range(-2, 2)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(nfsmw_nativo_indices_neon, true, "NFSMW",
                    "Renderizador nativo (26/09, build 187): los indices de 16 bits se copian y se miden (minimo y "
                    "maximo) con NEON, 16 por vuelta. Mismo resultado (se comprueba sola). false = el bucle de siempre")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(nfsmw_nativo_subidas_ayuda, true, "NFSMW",
                    "Renderizador nativo (26/09, build 185): cuando el hilo del anillo tiene que esperar las copias "
                    "de vertices, copia el mismo las que el hilo de copias aun no ha empezado y espera la que este en "
                    "curso con herencia de prioridad. Mismos datos (se comprueba sola). false = espera como antes")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REXCVAR_DEFINE_BOOL(nfsmw_nativo_diag_vacias_grises, false, "NFSMW",
                    "Renderizador nativo: las texturas que aun no se soportan (cubo, 3D, "
                    "formatos pendientes) se muestrean grises en vez de a cero (solo pruebas)");
REXCVAR_DEFINE_BOOL(nfsmw_nativo_inv_tamano_tex, true, "NFSMW",
                    "Renderizador nativo (18/09, build 164): los shaders toman 1/tamano de textura de las "
                    "constantes en vez de preguntarselo a la textura en cada muestreo con desplazamiento. Es "
                    "la misma cuenta con el mismo numero: la imagen no cambia. Necesita una biblioteca de "
                    "shaders regenerada con el ayudante nuevo");
REXCVAR_DEFINE_BOOL(nfsmw_nativo_pcf_barato, false, "NFSMW",
                    "Renderizador nativo (20/09): un solo muestreo del mapa de sombras en vez del patron "
                    "3x3 a medio texel. El humo (p_000101) hace once por pixel en rectangulos de pantalla "
                    "completa y es el 21 % de la escena. El borde de la sombra queda algo menos suave "
                    "(25/09, build 183: true por defecto otra vez; las bandas de las paredes eran acne y las "
                    "quita el desplazamiento de profundidad). Necesita la biblioteca de shaders regenerada");

REXCVAR_DEFINE_INT32(nfsmw_nativo_anisotropico, 0, "NFSMW",
                     "Renderizador nativo (25/09, build 179): filtrado anisotropico de las texturas del mundo "
                     "(samplers lineales con mips). 0 = como la Xbox 360 (trilineal, borroso de lado y a "
                     "distancia); 2, 4, 8 o 16 = mas nitido, con coste de GPU")
    .range(0, 16)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REXCVAR_DEFINE_INT32(nfsmw_nativo_sombras_sesgo_pendiente, 0, "NFSMW",
                     "Renderizador nativo (25/09, build 181): desplazamiento de profundidad por pendiente en el mapa de "
                     "sombras, en decimas (20 = 2,0). Quita el acne (rejilla de puntos en diagonal en paredes y puertas "
                     "de garaje). Demasiado alto despega las sombras de los objetos. 0 = como antes. Se cambia en marcha")
    .range(0, 100);
REXCVAR_DEFINE_INT32(nfsmw_nativo_sombras_sesgo_constante, 0, "NFSMW",
                     "Renderizador nativo (25/09, build 181): desplazamiento de profundidad constante en el mapa de "
                     "sombras, en miles de unidades de 24 bits (1 = 1000). 0 = sin constante. Se cambia en marcha")
    .range(0, 100);

REXCVAR_DEFINE_INT32(nfsmw_nativo_diag_mip_minimo, 0, "NFSMW",
                     "Diagnostico (25/09, build 180): las texturas con mips empiezan N niveles mas abajo, tambien de "
                     "cerca, para ver si sus niveles de mip estan bien. 0 = normal; 1, 2 o 3 para mirar. Se cambia en "
                     "marcha")
    .range(0, 4);
REXCVAR_DEFINE_BOOL(nfsmw_nativo_enviar_tras_sombras, false, "NFSMW",
                    "Renderizador nativo (20/09): enviar el trabajo a la GPU en cuanto se cierra el pase de "
                    "sombras, en vez de todo junto al final del fotograma. La GPU deja de estar parada "
                    "esperando a que la CPU acabe de grabar");
REXCVAR_DEFINE_INT32(nfsmw_nativo_pcf_barato_alternar_s, 0, "NFSMW",
                     "Renderizador nativo (20/09): con N > 0 alterna cada N segundos el muestreo del mapa de "
                     "sombras entre el patron 3x3 y un solo texel, y lo anota. Sirve para medirlo A/B en la "
                     "MISMA carrera: comparar entre carreras distintas no vale porque el tramo cambia");
REXCVAR_DEFINE_INT32(nfsmw_nativo_inv_tamano_tex_alternar_s, 0, "NFSMW",
                     "Renderizador nativo (prueba, build 164): con N > 0 alterna cada N segundos tomar "
                     "1/tamano de las constantes o preguntarselo a la textura");
REXCVAR_DEFINE_INT32(nfsmw_nativo_estadisticas_por_dibujo_s, 0, "NFSMW",
                     "Renderizador nativo (diagnostico, build 159): con N > 0 mide un fotograma de cada N "
                     "segundos con una consulta por dibujo y reparte los fragmentos por pixel shader");
REXCVAR_DEFINE_INT32(nfsmw_nativo_prueba_tijera, 0, "NFSMW",
                     "Renderizador nativo (prueba, build 159): recorta a 1x1 los dibujos de una categoria "
                     "(1 sombras, 2 escena, 3 cubo, 4 posproceso). Se manda todo el estado y todos los "
                     "dibujos pero no se sombrea: la diferencia de tiempo es el suelo por dibujo. ROMPE LA "
                     "IMAGEN mientras esta puesta: solo para medir");
REXCVAR_DEFINE_INT32(nfsmw_nativo_prueba_tijera_alternar_s, 0, "NFSMW",
                     "Renderizador nativo (prueba, build 159): con N > 0 alterna cada N segundos la tijera "
                     "de nfsmw_nativo_prueba_tijera");
REXCVAR_DEFINE_BOOL(nfsmw_nativo_prueba_mip_puntual, false, "NFSMW",
                    "Renderizador nativo (prueba, 21/09): el filtro ENTRE niveles de mip pasa de lineal a "
                    "puntual (trilineal -> bilineal). La TMU hace la mitad de trabajo y la ALU no cambia: "
                    "si la escena baja manda el muestreo, si no se mueve manda la ALU. Se ve el salto de "
                    "mip al alejarse: solo para medir");
REXCVAR_DEFINE_INT32(nfsmw_nativo_prueba_mip_puntual_alternar_s, 0, "NFSMW",
                     "Renderizador nativo (prueba, 21/09): con N > 0 alterna cada N segundos "
                     "nfsmw_nativo_prueba_mip_puntual (los dos samplers conviven en la cache, no hay "
                     "parones al cambiar)");
REXCVAR_DEFINE_BOOL(nfsmw_nativo_dedupe_vertices, true, "NFSMW",
                    "Renderizador nativo (21/09): si dos dibujos del mismo fotograma piden el mismo rango de "
                    "vertices, se sube una sola vez. El informe C6 anota aciertos y MB ahorrados");

REXCVAR_DEFINE_BOOL(nfsmw_nativo_vertices_base_cero, true, "NFSMW",
                    "Renderizador nativo (25/09, build 179): en los dibujos de un solo enlace de vertices, el bufer de "
                    "subida se queda enlazado en 0 y el dibujo se desplaza con vertexOffset/firstVertex, sin un "
                    "vkCmdBindVertexBuffers por dibujo. La GPU lee los mismos bytes. false = como antes");

REXCVAR_DEFINE_BOOL(nfsmw_nativo_ps_solo_alfa, true, "NFSMW",
                    "Renderizador nativo (18/09, build 158): en las pasadas sin destino de color, compila el "
                    "pixel shader sin las escrituras de color. La imagen no cambia (Vulkan las descarta) y el "
                    "driver borra por muerto lo que solo alimentaba el color: queda la prueba de alfa");
REXCVAR_DEFINE_INT32(nfsmw_nativo_ps_solo_alfa_alternar_s, 0, "NFSMW",
                     "Renderizador nativo (prueba, build 158): con N > 0 alterna cada N segundos compilar el "
                     "pixel shader con y sin las escrituras de color en las pasadas sin color");

REXCVAR_DEFINE_BOOL(nfsmw_nativo_z_temprana, true, "NFSMW",
                    "Renderizador nativo (20/09): en los dibujos que prueban la profundidad pero NO la "
                    "escriben (humo, particulas, cristales, calcomanias), declarar EarlyFragmentTests en el "
                    "pixel shader para que la GPU pruebe la profundidad ANTES de sombrear en vez de despues. "
                    "Sin esto, cualquier shader con prueba de alfa o kill sombrea todos sus fragmentos "
                    "aunque queden tapados. La imagen es identica: no hay escritura de Z que adelantar");
REXCVAR_DEFINE_INT32(nfsmw_nativo_z_temprana_alternar_s, 0, "NFSMW",
                     "Renderizador nativo (prueba, 20/09): con N > 0 alterna cada N segundos la prueba de "
                     "profundidad temprana, para medirla A/B en la MISMA carrera");
REXCVAR_DEFINE_BOOL(nfsmw_nativo_cielo_aplazado, false, "NFSMW",
                    "Renderizador nativo (22/09): aplazar el dibujo del cielo hasta despues de los opacos "
                    "del mismo pase, en vez de dibujarlo el primero sobre un Z-buffer vacio. Es un solo "
                    "dibujo opaco que prueba la profundidad y no la escribe, asi que la imagen es identica: "
                    "lo que hoy se sobreescribe, manana lo descarta la prueba de profundidad");
REXCVAR_DEFINE_BOOL(nfsmw_nativo_saltar_invisibles, true, "NFSMW",
                    "Renderizador nativo (20/09): saltarse los dibujos que no pueden cambiar ni un pixel "
                    "(mezcla que copia el destino, o prueba de alfa con la funcion NUNCA). La imagen es "
                    "identica por definicion");
REXCVAR_DEFINE_BOOL(nfsmw_nativo_encuadre_cache, true, "NFSMW",
                    "Renderizador nativo (25/09, build 179): el viewport, el ndc y la tijera de un dibujo se reutilizan "
                    "mientras no cambien los registros del encuadre (su generacion) ni el pase. Se comprueba sola. "
                    "false = se calculan en cada dibujo, como antes");
REXCVAR_DEFINE_BOOL(nfsmw_nativo_alto_util_memo, true, "NFSMW",
                    "Renderizador nativo (25/09, build 179): el alto util del destino se apunta en el elemento del mapa "
                    "del ultimo pitch, sin buscarlo en cada dibujo. Se comprueba sola. false = como antes");
REXCVAR_DEFINE_BOOL(nfsmw_nativo_clave_pase_rapida, true, "NFSMW",
                    "Renderizador nativo (25/09, build 179): si los destinos de un dibujo son los mismos bytes que los "
                    "del pase abierto no se recalcula su XXH3. Se comprueba sola. false = XXH3 en cada dibujo");
REXCVAR_DEFINE_BOOL(nfsmw_nativo_cvars_por_fotograma, true, "NFSMW",
                    "Renderizador nativo (25/09, build 179): nfsmw_nativo_ps_solo_alfa y nfsmw_nativo_sin_ps_sin_color "
                    "(y sus alternancias) se leen una vez por fotograma y no en cada dibujo sin color. false = como "
                    "antes");
REXCVAR_DEFINE_INT32(nfsmw_nativo_sin_ps_sin_color_alternar_s, 0, "NFSMW",
                     "Renderizador nativo (prueba, build 157): con N > 0 alterna cada N segundos montar el "
                     "pipeline con y sin etapa de fragmentos en los dibujos sin color, para comparar capturas "
                     "del mismo sitio con el juego en pausa");
REXCVAR_DEFINE_BOOL(nfsmw_nativo_sin_ps_sin_color, true, "NFSMW",
                    "Renderizador nativo (17/09, build 157): en los dibujos que no escriben ningun color, "
                    "monta el pipeline sin etapa de fragmentos si el pixel shader no puede descartar pixeles "
                    "ni escribe profundidad. La imagen no cambia y la GPU no sombrea (mapa de sombras)");
REXCVAR_DEFINE_STRING(nfsmw_nativo_diag_omitir_ps, "", "NFSMW",
                      "Renderizador nativo: numeros de PS separados por comas cuyos dibujos no "
                      "se graban (solo pruebas, para localizar un dibujo)");
REXCVAR_DEFINE_INT32(nfsmw_nativo_subida_memoria, 0, "NFSMW",
                     "Renderizador nativo: memoria del bufer de subida. 0 = la que elige el SDK (en la Switch, sin "
                     "cache de CPU), 1 = con cache de CPU (se publica con vkFlushMappedMemoryRanges antes de "
                     "enviar), 2 = sin cache de CPU")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(nfsmw_nativo_compartidas_cache, true, "NFSMW",
                    "Renderizador nativo (23/09, build 156): las constantes compartidas de cada dibujo (488 bytes) "
                    "en un bufer pequeno CON cache de CPU, aparte del de subida. Medido en la 155: escribirlas sin "
                    "cache costaba 2,0 us por dibujo y con cache 0,4. Solo con las constantes por UBO")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(nfsmw_nativo_pipelines_directa, true, "NFSMW",
                    "Renderizador nativo (25/09, build 179): cache directa de 256 pipelines delante del mapa de "
                    "PipelineDe. Mismo resultado que el mapa (se comprueba sola). false = solo el mapa, como antes");
REXCVAR_DEFINE_BOOL(nfsmw_nativo_contar_cambios_pipeline, false, "NFSMW",
                    "Renderizador nativo (25/09, build 184): cuenta que cambia en cada vkCmdBindPipeline (solo "
                    "medida, no cambia ningun dibujo). Lineas C6 cambios de pipeline cada 20 s. false = no se cuenta");
REXCVAR_DEFINE_BOOL(nfsmw_nativo_clave_canonica, false, "NFSMW",
                    "Renderizador nativo (25/09, build 184): el pipeline se busca con la clave en forma canonica (solo "
                    "lo que Vulkan mira): menos pipelines y menos vkCmdBindPipeline. Se comprueba sola. false = la "
                    "clave de siempre");
REXCVAR_DEFINE_BOOL(nfsmw_nativo_pipeline_entre_pases, true, "NFSMW",
                    "Renderizador nativo (25/09, build 184): el pipeline enlazado se conserva al empezar un pase del "
                    "mismo bufer de comandos (Vulkan lo conserva). false = se vuelve a enlazar en cada pase, como "
                    "antes");
REXCVAR_DEFINE_BOOL(nfsmw_nativo_estado_dinamico, false, "NFSMW",
                    "Renderizador nativo (25/09, build 184): cara, frente, topologia, Z, estencil, sesgo y reinicio "
                    "con vkCmdSet* (EDS1/EDS2 de Vulkan 1.3) en vez de en el pipeline: menos vkCmdBindPipeline. Se "
                    "comprueba sola. false = todo en el pipeline, como antes");
REXCVAR_DEFINE_BOOL(nfsmw_nativo_estado_dinamico3, false, "NFSMW",
                    "Renderizador nativo (25/09, build 184): mezcla, ecuacion y mascara de color con vkCmdSet* "
                    "(VK_EXT_extended_dynamic_state3) en vez de en el pipeline. Se comprueba sola. false = en el "
                    "pipeline, como antes");
REXCVAR_DEFINE_BOOL(nfsmw_nativo_diag_memoria_subida, true, "NFSMW",
                    "Renderizador nativo: al crear el bufer de subida mide una vez cuantos MB/s se escriben desde la "
                    "CPU en cada tipo de memoria visible (8 MB) y cuanto cuesta publicarlos")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

namespace nfsmw::guardia30 {
bool SinSombras(bool del_usuario);
}

namespace nfsmw::nativo {

std::atomic<uint32_t> g_sincronizaciones_anillo{0};
namespace {

inline uint32_t CategoriaDeDestino(uint32_t pitch, const uint64_t* claves) {
  const bool color = claves[0] || claves[1] || claves[2] || claves[3];
  if (!color && claves[4] && pitch >= 1600) {
    return kGpuSombras;
  }
  if (pitch >= 1280) {
    return claves[4] ? kGpuEscena : kGpuEscenaSinProfundidad;
  }
  if (pitch >= 640) {
    return kGpuReflejo;
  }
  if (pitch >= 320) {
    return kGpu320;
  }
  return kGpuMenores;
}

namespace gr = rex::graphics;
namespace xenos = rex::graphics::xenos;
using rex::ui::vulkan::VulkanDevice;

constexpr uint32_t kRegConstantesVs = 0x4000;
constexpr uint32_t kRegConstantesPs = 0x4400;
constexpr uint32_t kRegFetch = 0x4800;
constexpr uint32_t kRegBooleanos = 0x4900;
constexpr uint32_t kRegistrosConstantes = 0x400;

constexpr uint32_t kCapacidadMonton[4] = {4096, 16, 64, 512};
constexpr size_t kRanurasDeTrabajo = 3;
constexpr VkDeviceSize kTamanoSubida = VkDeviceSize(64) << 20;
constexpr VkDeviceSize kTamanoCompartidas = VkDeviceSize(4) << 20;
constexpr const char* kCarpetaCache = "cache";
constexpr const char* kFicheroPipelines = "banjo_nativo_pipelines.bin";
constexpr uint32_t kMagiaFicheroPipelines = 0x4350464Eu;
constexpr uint32_t kVersionFicheroPipelines = 1;
constexpr size_t kCabeceraFicheroPipelines = 2 * sizeof(uint32_t) + 2 * sizeof(uint64_t);
constexpr const char* kFicheroCacheViejo = "nfsmw_nativo_pipelines.bin";
constexpr const char* kFicheroListaVieja = "nfsmw_nativo_pipelines_lista.bin";
constexpr uint32_t kMagiaListaPipelines = 0x4C50464Eu;
constexpr uint32_t kVersionListaPipelines = 1;
constexpr size_t kCabeceraLista = 4 * sizeof(uint32_t);
constexpr size_t kMaxRegistrosLista = 4096;
constexpr uint32_t kPalabrasCompartidas = 122;
constexpr uint32_t kPalabraInvTamano = 90;
constexpr uint32_t kSpecConstantesUbo = uint32_t(1) << 8;
constexpr uint32_t kSpecInvTamanoTex = uint32_t(1) << 9;
constexpr uint32_t kSpecResplandorNatural = uint32_t(1) << 12;
constexpr uint32_t kSpecResplandorSuave = uint32_t(1) << 13;
constexpr uint32_t kSpecSoloAlfa = uint32_t(1) << 14;
constexpr uint32_t kSpecPcfBarato = uint32_t(1) << 15;
constexpr uint32_t kSpecFuncionAlfaDesplazamiento = 16;
constexpr uint32_t kSpecSinDesenfoque = uint32_t(1) << 19;
constexpr uint32_t kSpecZTemprana = uint32_t(1) << 20;
constexpr uint32_t kSpecSombraMinimo = uint32_t(1) << 23;
constexpr uint64_t kHuellaComposicion = 0x19C0C358044A29BFull;
constexpr uint32_t kBytesTratamiento = 11 * 16;
void AplicarTratamientoVisual(float* c, int modo) {
  static constexpr float kNeutro[4][4] = {{0, 1, 1, 1}, {0, 0, 0, 0}, {0, 0, 0, 0}, {0, 0, 0, 0}};
  const float f = modo == 2 ? 1.0f : 0.5f;
  for (int k = 0; k < 4; ++k) {
    for (int i = 0; i < 4; ++i) {
      float& v = c[(6 + k) * 4 + i];
      v += (kNeutro[k][i] - v) * f;
    }
  }
  c[1 * 4 + 0] *= 1.0f - f;
}

REXCVAR_DEFINE_BOOL(nfsmw_nativo_pase_area_util, true, "NFSMW",
                    "Renderizador nativo (20/09): abrir cada pase sobre el rectangulo que el juego usa de "
                    "verdad en vez de sobre la imagen entera. El alto de los destinos se deduce del pitch, "
                    "asi que la escena abre 1280x1280 para dibujar 1280x720 y el cubo 320x720 para dibujar "
                    "320x256. La imagen es identica: Vulkan solo carga y guarda el renderArea");
constexpr uint64_t kHuellaBrightPass = 0xE849A9F6D3323B87ull;
constexpr uint64_t kHuellaCielo = 0x28AA3CDAC6C19705ull;
constexpr uint32_t kIndicesDomoCielo = 480;
constexpr uint32_t kCieloFotogramasPrueba = 90;
constexpr uint32_t kCieloFotogramasConUno = 90;
constexpr VkDeviceSize kUboBytesVs = 256 * 16;
constexpr VkDeviceSize kUboBytesPs = 256 * 16;
constexpr VkDeviceSize kUboBytesCompartidas = 31 * 16;
constexpr uint32_t kRemapeoIdentidad = 0xFFF;
constexpr uint32_t kMaxVerticesPorDibujo = uint32_t(1) << 20;
constexpr uint32_t kMemoriaFisica = 0x20000000;
#define NFSMW_SUB(k, ...) \
  do { \
    if (cronometrar_) { \
      const auto t0_sub_ = std::chrono::steady_clock::now(); \
      __VA_ARGS__; \
      sub_ns_[k] += uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>( \
                                 std::chrono::steady_clock::now() - t0_sub_) \
                                 .count()); \
      ++sub_n_[k]; \
    } else { \
      __VA_ARGS__; \
    } \
  } while (0)

constexpr uint32_t kCronometroCada = 64;
constexpr size_t kCopiasPorAviso = 64;
constexpr size_t kCopiasPorTrozo = 16;
constexpr uint64_t kEsperasCopiasMirando = 512;

struct TrabajoCopia {
  const uint8_t* origen = nullptr;
  uint8_t* destino = nullptr;
  uint32_t palabras = 0;
  xenos::Endian orden = xenos::Endian::kNone;
};

void CopiarVertices(const TrabajoCopia& t) {
  const uint8_t* const origen = t.origen;
  uint8_t* const destino = t.destino;
  const uint32_t palabras = t.palabras;
  const xenos::Endian orden = t.orden;
  if (orden == xenos::Endian::k8in32) {
    for (uint32_t i = 0; i < palabras; ++i) {
      uint32_t v;
      std::memcpy(&v, origen + size_t(i) * 4, 4);
      v = std::byteswap(v);
      std::memcpy(destino + size_t(i) * 4, &v, 4);
    }
  } else {
    for (uint32_t i = 0; i < palabras; ++i) {
      uint32_t v;
      std::memcpy(&v, origen + size_t(i) * 4, 4);
      v = xenos::GpuSwap(v, orden);
      std::memcpy(destino + size_t(i) * 4, &v, 4);
    }
  }
}

template <class T>
struct SinInicializar : std::allocator<T> {
  using value_type = T;
  SinInicializar() = default;
  template <class U>
  SinInicializar(const SinInicializar<U>&) noexcept {}
  template <class U>
  struct rebind {
    using other = SinInicializar<U>;
  };
  template <class U>
  void construct(U* p) noexcept(std::is_nothrow_default_constructible_v<U>) {
    ::new (static_cast<void*>(p)) U;
  }
  template <class U, class... Args>
  void construct(U* p, Args&&... args) {
    ::new (static_cast<void*>(p)) U(std::forward<Args>(args)...);
  }
};

using FnDireccionBufer = VkDeviceAddress(VKAPI_PTR*)(VkDevice, const VkBufferDeviceAddressInfo*);
using FnCopiarImagen = void(VKAPI_PTR*)(VkCommandBuffer, VkImage, VkImageLayout, VkImage,
                                        VkImageLayout, uint32_t, const VkImageCopy*);

float Flotante(uint32_t valor) {
  return std::bit_cast<float>(valor);
}

uint32_t Log2Techo(uint32_t v) {
  return v <= 1 ? 0 : 32 - uint32_t(std::countl_zero(v - 1));
}

uint32_t Log2Suelo(uint32_t v) {
  return v ? 31 - uint32_t(std::countl_zero(v)) : 0;
}

constexpr uint64_t kBloqueMuestra = 4096;
constexpr uint64_t kMuestraCada = 8;

inline uint64_t BytesMuestra(uint64_t bytes) {
  if (!bytes) {
    return 0;
  }
  const uint64_t ultimo = (bytes - 1) / kBloqueMuestra;
  return (ultimo + kMuestraCada - 1) / kMuestraCada * kBloqueMuestra + (bytes - ultimo * kBloqueMuestra);
}

inline uint64_t HuellaMuestra(const uint8_t* datos, uint64_t bytes, uint64_t semilla) {
  if (!bytes) {
    return semilla;
  }
  const uint64_t ultimo = (bytes - 1) / kBloqueMuestra;
  uint64_t huella = semilla;
  for (uint64_t b = 0; b < ultimo; b += kMuestraCada) {
    huella = XXH3_64bits_withSeed(datos + b * kBloqueMuestra, size_t(kBloqueMuestra), huella);
  }
  return XXH3_64bits_withSeed(datos + ultimo * kBloqueMuestra, size_t(bytes - ultimo * kBloqueMuestra), huella);
}

uint32_t NivelEmpaquetado(uint32_t ancho, uint32_t alto) {
  const uint32_t l = Log2Techo(std::min(ancho, alto));
  return l > 4 ? l - 4 : 0;
}

void DesplazamientoEmpaquetado(uint32_t ancho, uint32_t alto, uint32_t bloque, uint32_t nivel, uint32_t& x,
                               uint32_t& y) {
  const uint32_t l2_ancho = Log2Techo(ancho);
  const uint32_t l2_alto = Log2Techo(alto);
  const uint32_t l2 = std::min(l2_ancho, l2_alto);
  x = 0;
  y = 0;
  if (l2 > 4 + nivel) {
    return;
  }
  const uint32_t base = l2 > 4 ? l2 - 4 : 0;
  const uint32_t m = nivel - base;
  if (m < 3) {
    if (l2_ancho > l2_alto) {
      y = 16u >> m;
    } else {
      x = 16u >> m;
    }
  } else if (l2_ancho > l2_alto) {
    x = (1u << (l2_ancho - base)) >> (m - 2);
  } else {
    y = (1u << (l2_alto - base)) >> (m - 2);
  }
  x /= bloque;
  y /= bloque;
}

int32_t DesplazamientoMosaico2D(int32_t x, int32_t y, uint32_t pitch, uint32_t log2_bytes) {
  pitch = (pitch + 31) & ~uint32_t(31);
  const int32_t macro = ((x >> 5) + (y >> 5) * int32_t(pitch >> 5)) << (log2_bytes + 7);
  const int32_t micro = ((x & 7) + ((y & 0xE) << 2)) << log2_bytes;
  const int32_t offset = macro + ((micro & ~0xF) << 1) + (micro & 0xF) + ((y & 1) << 4);
  return ((offset & ~0x1FF) << 3) + ((y & 16) << 7) + ((offset & 0x1C0) << 2) +
         (((((y & 8) >> 2) + (x >> 3)) & 3) << 6) + (offset & 0x3F);
}

template <uint32_t kLog2>
void DesenmosaicarNivel(const uint8_t* origen, uint32_t pitch, uint32_t ox, uint32_t oy, uint32_t bx, uint32_t by,
                        uint32_t bx_host, uint8_t* destino) {
  constexpr uint32_t kBytes = 1u << kLog2;
  constexpr uint32_t kGrupo = (16u >> kLog2) < 8u ? (16u >> kLog2) : 8u;
  const int32_t macros_fila = int32_t(((pitch + 31) & ~uint32_t(31)) >> 5);
  for (uint32_t fila = 0; fila < by; ++fila) {
    const int32_t y = int32_t(oy + fila);
    const int32_t macro_y = (y >> 5) * macros_fila;
    const int32_t micro_y = (y & 0xE) << 2;
    const int32_t y1 = (y & 1) << 4;
    const int32_t y16 = (y & 16) << 7;
    const int32_t y8 = (y & 8) >> 2;
    uint8_t* salida = destino + size_t(fila) * bx_host * kBytes;
    uint32_t columna = 0;
    while (columna < bx) {
      const int32_t x = int32_t(ox + columna);
      const int32_t macro = ((x >> 5) + macro_y) << (kLog2 + 7);
      const int32_t micro = ((x & 7) + micro_y) << kLog2;
      const int32_t offset = macro + ((micro & ~0xF) << 1) + (micro & 0xF) + y1;
      const int32_t desplazamiento = ((offset & ~0x1FF) << 3) + y16 + ((offset & 0x1C0) << 2) +
                                     (((y8 + (x >> 3)) & 3) << 6) + (offset & 0x3F);
      if (kGrupo > 1 && (uint32_t(x) % kGrupo) == 0 && columna + kGrupo <= bx) {
        std::memcpy(salida + size_t(columna) * kBytes, origen + desplazamiento, kGrupo * kBytes);
        columna += kGrupo;
      } else {
        std::memcpy(salida + size_t(columna) * kBytes, origen + desplazamiento, kBytes);
        ++columna;
      }
    }
  }
}

inline void CambiarOrdenBytes(uint8_t* datos, size_t bytes, uint32_t unidad, uint32_t orden) {
  constexpr uint32_t k8in16 = 1, k8in32 = 2, k16in32 = 3;
  size_t n = unidad == 2 ? bytes & ~size_t(1) : bytes & ~size_t(3);
  if ((unidad == 2 && orden != k8in16) || (unidad != 2 && unidad != 4) || orden == 0) {
    return;
  }
  size_t i = 0;
#if defined(__aarch64__)
  for (; i + 16 <= n; i += 16) {
    const uint8x16_t v = vld1q_u8(datos + i);
    uint8x16_t r;
    if (unidad == 2 || orden == k8in16) {
      r = vrev16q_u8(v);
    } else if (orden == k8in32) {
      r = vrev32q_u8(v);
    } else {
      r = vreinterpretq_u8_u16(vrev32q_u16(vreinterpretq_u16_u8(v)));
    }
    vst1q_u8(datos + i, r);
  }
#endif
  if (unidad == 2 || orden == k8in16) {
    for (; i + 2 <= n; i += 2) {
      std::swap(datos[i], datos[i + 1]);
    }
  } else if (orden == k8in32) {
    for (; i + 4 <= n; i += 4) {
      std::swap(datos[i], datos[i + 3]);
      std::swap(datos[i + 1], datos[i + 2]);
    }
  } else if (orden == k16in32) {
    for (; i + 4 <= n; i += 4) {
      std::swap(datos[i], datos[i + 2]);
      std::swap(datos[i + 1], datos[i + 3]);
    }
  }
}

int32_t DesplazamientoMosaico3D(int32_t x, int32_t y, int32_t z, uint32_t pitch, uint32_t alto,
                                uint32_t log2_bytes) {
  pitch = (pitch + 31) & ~uint32_t(31);
  alto = (alto + 31) & ~uint32_t(31);
  const int32_t macro_exterior = ((y >> 4) + (z >> 2) * int32_t(alto >> 4)) * int32_t(pitch >> 5);
  const int32_t macro = ((((x >> 5) + macro_exterior) << (log2_bytes + 6)) & 0xFFFFFFF) << 1;
  const int32_t micro = (((x & 7) + ((y & 6) << 2)) << (log2_bytes + 6)) >> 6;
  const int32_t exterior = ((y >> 3) + (z >> 2)) & 1;
  const int32_t offset1 = exterior + ((((x >> 3) + (exterior << 1)) & 3) << 1);
  const int32_t offset2 = ((macro + (micro & ~15)) << 1) + (micro & 15) +
                          ((z & 3) << (log2_bytes + 6)) + ((y & 1) << 4);
  int32_t direccion = (offset1 & 1) << 3;
  direccion += (offset2 >> 6) & 7;
  direccion <<= 3;
  direccion += offset1 & ~1;
  direccion <<= 2;
  direccion += offset2 & ~511;
  direccion <<= 3;
  direccion += offset2 & 63;
  return direccion;
}

int32_t UbicacionDeUso(uint8_t uso, uint8_t indice) {
  switch (uso) {
    case 0:
      return indice == 0 ? 0 : (indice == 1 ? 15 : -1);
    case 3:
      return indice == 0 ? 1 : -1;
    case 6:
      return indice == 0 ? 2 : -1;
    case 7:
      return indice == 0 ? 3 : -1;
    case 5:
      return indice < 4 ? 4 + indice : (indice < 8 ? 12 + (indice - 4) : -1);
    case 10:
      return indice == 0 ? 8 : (indice == 1 ? 11 : -1);
    case 2:
      return indice == 0 ? 9 : -1;
    case 1:
      return indice == 0 ? 10 : -1;
    default:
      return -1;
  }
}

bool EntradaEntera(uint8_t uso) {
  return uso == 2;
}

uint32_t ComponentesVertice(uint32_t formato) {
  switch (formato) {
    case 33:
    case 36:
      return 1;
    case 25:
    case 31:
    case 34:
    case 37:
      return 2;
    case 16:
    case 17:
    case 57:
      return 3;
    default:
      return 4;
  }
}

uint32_t MascaraEscrita(uint32_t swizzle) {
  uint32_t mascara = 0;
  for (uint32_t i = 0; i < 4; ++i) {
    if (((swizzle >> (i * 3)) & 0x7) != 7) {
      mascara |= 1u << i;
    }
  }
  return mascara;
}

uint32_t CodigoRemapeo(uint32_t original, uint32_t parcheado) {
  uint32_t codigo = kRemapeoIdentidad;
  for (uint32_t i = 0; i < 4; ++i) {
    const uint32_t o = (original >> (i * 3)) & 0x7;
    const uint32_t d = (parcheado >> (i * 3)) & 0x7;
    if (o <= 3 && d != 7) {
      codigo = (codigo & ~(uint32_t(0x7) << (o * 3))) | (d << (o * 3));
    }
  }
  return codigo;
}

VkFormat FormatoAtributo(uint32_t formato, bool entrada_entera, bool con_signo, bool entero,
                         bool rojo_azul, bool& r11g11b10) {
  r11g11b10 = false;
  const auto elegir = [&](VkFormat unorm, VkFormat snorm, VkFormat uscaled, VkFormat sscaled,
                          VkFormat uint_, VkFormat sint) {
    if (entrada_entera) {
      return con_signo ? sint : uint_;
    }
    if (entero) {
      return con_signo ? sscaled : uscaled;
    }
    return con_signo ? snorm : unorm;
  };
  switch (formato) {
    case 6:
      return rojo_azul ? elegir(VK_FORMAT_B8G8R8A8_UNORM, VK_FORMAT_B8G8R8A8_SNORM,
                                VK_FORMAT_B8G8R8A8_USCALED, VK_FORMAT_B8G8R8A8_SSCALED,
                                VK_FORMAT_B8G8R8A8_UINT, VK_FORMAT_B8G8R8A8_SINT)
                       : elegir(VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R8G8B8A8_SNORM,
                                VK_FORMAT_R8G8B8A8_USCALED, VK_FORMAT_R8G8B8A8_SSCALED,
                                VK_FORMAT_R8G8B8A8_UINT, VK_FORMAT_R8G8B8A8_SINT);
    case 7:
      if (rojo_azul) break;
      return elegir(VK_FORMAT_A2B10G10R10_UNORM_PACK32, VK_FORMAT_A2B10G10R10_SNORM_PACK32,
                    VK_FORMAT_A2B10G10R10_USCALED_PACK32, VK_FORMAT_A2B10G10R10_SSCALED_PACK32,
                    VK_FORMAT_A2B10G10R10_UINT_PACK32, VK_FORMAT_A2B10G10R10_SINT_PACK32);
    case 16:
      if (!entrada_entera || rojo_azul) break;
      r11g11b10 = true;
      return VK_FORMAT_R32_UINT;
    case 25:
      if (rojo_azul) break;
      return elegir(VK_FORMAT_R16G16_UNORM, VK_FORMAT_R16G16_SNORM, VK_FORMAT_R16G16_USCALED,
                    VK_FORMAT_R16G16_SSCALED, VK_FORMAT_R16G16_UINT, VK_FORMAT_R16G16_SINT);
    case 26:
      if (rojo_azul) break;
      return elegir(VK_FORMAT_R16G16B16A16_UNORM, VK_FORMAT_R16G16B16A16_SNORM,
                    VK_FORMAT_R16G16B16A16_USCALED, VK_FORMAT_R16G16B16A16_SSCALED,
                    VK_FORMAT_R16G16B16A16_UINT, VK_FORMAT_R16G16B16A16_SINT);
    case 31:
      return entrada_entera || rojo_azul ? VK_FORMAT_UNDEFINED : VK_FORMAT_R16G16_SFLOAT;
    case 32:
      return entrada_entera || rojo_azul ? VK_FORMAT_UNDEFINED : VK_FORMAT_R16G16B16A16_SFLOAT;
    case 33:
      return entrada_entera && !rojo_azul ? (con_signo ? VK_FORMAT_R32_SINT : VK_FORMAT_R32_UINT)
                                         : VK_FORMAT_UNDEFINED;
    case 34:
      return entrada_entera && !rojo_azul
                 ? (con_signo ? VK_FORMAT_R32G32_SINT : VK_FORMAT_R32G32_UINT)
                 : VK_FORMAT_UNDEFINED;
    case 35:
      return entrada_entera && !rojo_azul
                 ? (con_signo ? VK_FORMAT_R32G32B32A32_SINT : VK_FORMAT_R32G32B32A32_UINT)
                 : VK_FORMAT_UNDEFINED;
    case 36:
      return rojo_azul ? VK_FORMAT_UNDEFINED
                       : (entrada_entera ? VK_FORMAT_R32_UINT : VK_FORMAT_R32_SFLOAT);
    case 37:
      return rojo_azul ? VK_FORMAT_UNDEFINED
                       : (entrada_entera ? VK_FORMAT_R32G32_UINT : VK_FORMAT_R32G32_SFLOAT);
    case 57:
      return rojo_azul ? VK_FORMAT_UNDEFINED
                       : (entrada_entera ? VK_FORMAT_R32G32B32_UINT : VK_FORMAT_R32G32B32_SFLOAT);
    case 38:
      return rojo_azul ? VK_FORMAT_UNDEFINED
                       : (entrada_entera ? VK_FORMAT_R32G32B32A32_UINT
                                         : VK_FORMAT_R32G32B32A32_SFLOAT);
    default:
      break;
  }
  return VK_FORMAT_UNDEFINED;
}

constexpr uint16_t kSwizzleRRRR = 0;
constexpr uint16_t kSwizzleRGGG = (1 << 3) | (1 << 6) | (1 << 9);
constexpr uint16_t kSwizzleRGBA = (1 << 3) | (2 << 6) | (3 << 9);
constexpr uint16_t kSwizzleBGRA = 2 | (1 << 3) | (0 << 6) | (3 << 9);

struct FormatoTextura {
  VkFormat formato = VK_FORMAT_UNDEFINED;
  uint8_t bloque = 1;
  uint8_t bytes = 1;
  uint8_t unidad_orden = 0;
  uint16_t swizzle_host = kSwizzleRGBA;
};

bool FormatoTexturaDe(uint32_t formato, FormatoTextura& f) {
  switch (formato) {
    case 2:
    case 8:
      f = {VK_FORMAT_R8_UNORM, 1, 1, 0, kSwizzleRRRR};
      return true;
    case 10:
      f = {VK_FORMAT_R8G8_UNORM, 1, 2, 2, kSwizzleRGGG};
      return true;
    case 6:
    case 50:
      f = {VK_FORMAT_R8G8B8A8_UNORM, 1, 4, 4, kSwizzleRGBA};
      return true;
    case 7:
    case 54:
      f = {VK_FORMAT_A2B10G10R10_UNORM_PACK32, 1, 4, 4, kSwizzleRGBA};
      return true;
    case 18:
    case 51:
      f = {VK_FORMAT_BC1_RGBA_UNORM_BLOCK, 4, 8, 2, kSwizzleRGBA};
      return true;
    case 19:
    case 52:
      f = {VK_FORMAT_BC2_UNORM_BLOCK, 4, 16, 2, kSwizzleRGBA};
      return true;
    case 20:
    case 53:
      f = {VK_FORMAT_BC3_UNORM_BLOCK, 4, 16, 2, kSwizzleRGBA};
      return true;
    case 49:
      f = {VK_FORMAT_BC5_UNORM_BLOCK, 4, 16, 2, kSwizzleRGGG};
      return true;
    case 59:
      f = {VK_FORMAT_BC4_UNORM_BLOCK, 4, 8, 2, kSwizzleRRRR};
      return true;
    case 24:
      f = {VK_FORMAT_R16_UNORM, 1, 2, 2, kSwizzleRRRR};
      return true;
    case 25:
      f = {VK_FORMAT_R16G16_UNORM, 1, 4, 2, kSwizzleRGGG};
      return true;
    case 26:
      f = {VK_FORMAT_R16G16B16A16_UNORM, 1, 8, 2, kSwizzleRGBA};
      return true;
    case 30:
      f = {VK_FORMAT_R16_SFLOAT, 1, 2, 2, kSwizzleRRRR};
      return true;
    case 31:
      f = {VK_FORMAT_R16G16_SFLOAT, 1, 4, 2, kSwizzleRGGG};
      return true;
    case 32:
      f = {VK_FORMAT_R16G16B16A16_SFLOAT, 1, 8, 2, kSwizzleRGBA};
      return true;
    case 36:
      f = {VK_FORMAT_R32_SFLOAT, 1, 4, 4, kSwizzleRRRR};
      return true;
    case 37:
      f = {VK_FORMAT_R32G32_SFLOAT, 1, 8, 4, kSwizzleRGGG};
      return true;
    case 38:
      f = {VK_FORMAT_R32G32B32A32_SFLOAT, 1, 16, 4, kSwizzleRGBA};
      return true;
    default:
      return false;
  }
}

bool EsProfundidad(VkFormat formato) {
  return formato == VK_FORMAT_D24_UNORM_S8_UINT || formato == VK_FORMAT_D32_SFLOAT_S8_UINT;
}

VkComponentMapping MapeoComponentes(uint32_t swizzle_guest, uint16_t swizzle_host) {
  VkComponentMapping mapeo{};
  VkComponentSwizzle* salida[4] = {&mapeo.r, &mapeo.g, &mapeo.b, &mapeo.a};
  for (uint32_t i = 0; i < 4; ++i) {
    const uint32_t valor = (swizzle_guest >> (i * 3)) & 0x7;
    if (valor <= 3) {
      const uint32_t host = (swizzle_host >> (valor * 3)) & 0x7;
      *salida[i] = VkComponentSwizzle(VK_COMPONENT_SWIZZLE_R + host);
    } else if (valor == 4) {
      *salida[i] = VK_COMPONENT_SWIZZLE_ZERO;
    } else {
      *salida[i] = VK_COMPONENT_SWIZZLE_ONE;
    }
  }
  return mapeo;
}

struct AtributoVertices {
  uint32_t ubicacion;
  uint32_t enlace;
  VkFormat formato;
  uint32_t offset;
};

struct EnlaceVertices {
  uint32_t ranura;
  uint32_t zancada;
};

struct EntradaVertices {
  std::vector<AtributoVertices> atributos;
  std::vector<EnlaceVertices> enlaces;
  std::array<uint32_t, 16> remapeos{};
  uint32_t especializacion = 0;
  uint64_t huella = 0;
};

std::vector<uint32_t> PodarEscriturasDeColor(const std::vector<uint32_t>& spirv, uint32_t& quitadas) {
  constexpr uint32_t kMagia = 0x07230203u;
  constexpr uint32_t kOpEntryPoint = 15, kOpDecorate = 71, kOpVariable = 59, kOpStore = 62;
  constexpr uint32_t kOpAccessChain = 65, kOpInBoundsAccessChain = 66;
  constexpr uint32_t kDecoracionBuiltIn = 11, kDecoracionLocation = 30, kDecoracionIndex = 29;
  constexpr uint32_t kAlmacenSalida = 3;
  quitadas = 0;
  if (spirv.size() < 5 || spirv[0] != kMagia) {
    return {};
  }
  std::unordered_set<uint32_t> con_location, descartadas;
  for (size_t i = 5; i < spirv.size();) {
    const uint32_t palabras = spirv[i] >> 16;
    const uint32_t codigo = spirv[i] & 0xFFFF;
    if (palabras == 0 || i + palabras > spirv.size()) {
      return {};
    }
    if (codigo == kOpDecorate && palabras >= 3) {
      const uint32_t objetivo = spirv[i + 1];
      const uint32_t decoracion = spirv[i + 2];
      if (decoracion == kDecoracionLocation && palabras >= 4 && spirv[i + 3] <= 3) {
        con_location.insert(objetivo);
      } else if (decoracion == kDecoracionBuiltIn ||
                 (decoracion == kDecoracionIndex && palabras >= 4 && spirv[i + 3] != 0)) {
        descartadas.insert(objetivo);
      }
    }
    i += palabras;
  }
  std::unordered_set<uint32_t> punteros;
  for (size_t i = 5; i < spirv.size();) {
    const uint32_t palabras = spirv[i] >> 16;
    const uint32_t codigo = spirv[i] & 0xFFFF;
    if (codigo == kOpVariable && palabras >= 4 && spirv[i + 3] == kAlmacenSalida) {
      const uint32_t id = spirv[i + 2];
      if (con_location.count(id) && !descartadas.count(id)) {
        punteros.insert(id);
      }
    } else if ((codigo == kOpAccessChain || codigo == kOpInBoundsAccessChain) && palabras >= 4 &&
               punteros.count(spirv[i + 3])) {
      punteros.insert(spirv[i + 2]);
    }
    i += palabras;
  }
  if (punteros.empty()) {
    return {};
  }
  std::vector<uint32_t> salida;
  salida.reserve(spirv.size());
  salida.insert(salida.end(), spirv.begin(), spirv.begin() + 5);
  for (size_t i = 5; i < spirv.size();) {
    const uint32_t palabras = spirv[i] >> 16;
    const uint32_t codigo = spirv[i] & 0xFFFF;
    const bool fuera = codigo == kOpStore && palabras >= 3 && punteros.count(spirv[i + 1]);
    if (fuera) {
      ++quitadas;
    } else {
      salida.insert(salida.end(), spirv.begin() + i, spirv.begin() + i + palabras);
    }
    i += palabras;
  }
  (void)kOpEntryPoint;
  return quitadas ? salida : std::vector<uint32_t>();
}

std::vector<uint32_t> ConPruebasTempranas(const std::vector<uint32_t>& spirv, const char*& motivo) {
  constexpr uint32_t kMagia = 0x07230203u;
  constexpr uint32_t kOpEntryPoint = 15, kOpExecutionMode = 16;
  constexpr uint32_t kModeloFragmento = 4;
  constexpr uint32_t kModoEarly = 9, kModoDepthReplacing = 12;
  motivo = "";
  if (spirv.size() < 5 || spirv[0] != kMagia) {
    motivo = "no es SPIR-V";
    return {};
  }
  uint32_t entrada = 0;
  size_t donde = 0;
  for (size_t i = 5; i < spirv.size();) {
    const uint32_t palabras = spirv[i] >> 16;
    const uint32_t codigo = spirv[i] & 0xFFFF;
    if (palabras == 0 || i + palabras > spirv.size()) {
      motivo = "modulo mal formado";
      return {};
    }
    if (codigo == kOpEntryPoint && palabras >= 3) {
      if (spirv[i + 1] == kModeloFragmento) {
        if (entrada) {
          motivo = "mas de un punto de entrada de fragmentos";
          return {};
        }
        entrada = spirv[i + 2];
      }
      if (donde < i + palabras) {
        donde = i + palabras;
      }
    } else if (codigo == kOpExecutionMode && palabras >= 3) {
      if (spirv[i + 2] == kModoEarly) {
        motivo = "ya la declaraba";
        return {};
      }
      if (spirv[i + 2] == kModoDepthReplacing) {
        motivo = "escribe gl_FragDepth";
        return {};
      }
      if (donde < i + palabras) {
        donde = i + palabras;
      }
    }
    i += palabras;
  }
  if (!entrada || !donde) {
    motivo = "sin punto de entrada de fragmentos";
    return {};
  }
  std::vector<uint32_t> salida;
  salida.reserve(spirv.size() + 3);
  salida.insert(salida.end(), spirv.begin(), spirv.begin() + donde);
  salida.push_back((3u << 16) | kOpExecutionMode);
  salida.push_back(entrada);
  salida.push_back(kModoEarly);
  salida.insert(salida.end(), spirv.begin() + donde, spirv.end());
  return salida;
}

struct ClavePipeline {
  uint32_t vs = 0;
  uint32_t ps = 0;
  uint64_t entrada = 0;
  uint32_t topologia = 0;
  uint32_t especializacion = 0;
  uint32_t formatos[5] = {};
  uint32_t mezcla[4] = {};
  uint32_t mascaras = 0;
  uint32_t profundidad = 0;
  uint32_t rasterizado = 0;
  uint32_t relleno = 0;
  uint32_t relleno2 = 0;
};
static_assert(std::has_unique_object_representations_v<ClavePipeline>,
              "ClavePipeline no puede tener relleno implicito: se hashea y se compara byte a byte");

struct AtributoRegistro {
  uint32_t ubicacion = 0;
  uint32_t enlace = 0;
  uint32_t formato = 0;
  uint32_t offset = 0;
};

struct RegistroPipeline {
  static constexpr uint32_t kMaxAtributos = 16;
  static constexpr uint32_t kMaxEnlaces = 16;
  ClavePipeline clave;
  uint64_t huella_vs = 0;
  uint64_t huella_ps = 0;
  uint32_t n_atributos = 0;
  uint32_t n_enlaces = 0;
  AtributoRegistro atributos[kMaxAtributos] = {};
  uint32_t zancadas[kMaxEnlaces] = {};
};
static_assert(std::has_unique_object_representations_v<RegistroPipeline>,
              "RegistroPipeline se guarda en disco byte a byte: sin relleno implicito");

struct Textura {
  ImagenNativa imagen;
  uint32_t capas = 1;
  uint32_t fondo = 0;
  uint64_t huella = 0;
  uint64_t fotograma = UINT64_MAX;
  uint64_t huella_cruda = 0;
  uint64_t siguiente = 0;
  uint32_t intervalo = 1;
  uint32_t aplazamientos = 0;
  uint64_t huella_muestra = 0;
  bool muestra_valida = false;
  uint8_t muestras_seguidas = 0;
  bool subir = false;
  std::vector<uint8_t> datos;
  uint32_t niveles = 1;
  std::array<uint32_t, 16> desplazamiento_nivel{};
  uint64_t bytes = 0;
  uint32_t en_vuelo = 0;
  uint32_t huella_trabajo = 0;
  uint64_t forma_contenido = 0;
  uint64_t clave_contenido = 0;
  uint32_t direccion = 0;
  bool contenido_por_medir = false;
};

struct Vista {
  VkImage imagen = VK_NULL_HANDLE;
  VkImageView vista = VK_NULL_HANDLE;
  uint32_t ranura = 0;
  uint32_t monton = 0;
};

class DibujosVulkanImpl final : public DibujosVulkan {
 public:
  DibujosVulkanImpl(const VulkanDevice* dispositivo, rex::memory::Memory* memoria,
                    ContextoDestinos* contexto)
      : dispositivo_(dispositivo),
        dfn_(dispositivo->functions()),
        device_(dispositivo->device()),
        memoria_(memoria),
        contexto_(contexto) {}

  ~DibujosVulkanImpl() override {
    PararPrecalentado();
    PararCopias();
    PararEnlaces();
    PararHuellas();
    GuardarCachePipelines();
    PararEscritorCache();
    for (auto& [clave, par] : pipelines_) {
      dfn_.vkDestroyPipeline(device_, par.second, nullptr);
    }
    if (cache_pipelines_ != VK_NULL_HANDLE) {
      destruir_cache_(device_, cache_pipelines_, nullptr);
    }
    for (auto& [clave, framebuffer] : framebuffers_) {
      dfn_.vkDestroyFramebuffer(device_, framebuffer, nullptr);
    }
    for (VkFramebuffer framebuffer : fb_retirados_) {
      dfn_.vkDestroyFramebuffer(device_, framebuffer, nullptr);
    }
    for (auto& [clave, pase] : pases_) {
      dfn_.vkDestroyRenderPass(device_, pase, nullptr);
    }
    for (auto& [entrada, modulo] : modulos_) {
      dfn_.vkDestroyShaderModule(device_, modulo, nullptr);
    }
    for (auto& [entrada, modulo] : modulos_solo_alfa_) {
      if (modulo != VK_NULL_HANDLE) {
        dfn_.vkDestroyShaderModule(device_, modulo, nullptr);
      }
    }
    for (auto& [entrada, modulo] : modulos_z_temprana_) {
      if (modulo != VK_NULL_HANDLE) {
        dfn_.vkDestroyShaderModule(device_, modulo, nullptr);
      }
    }
    for (VkShaderModule modulo : modulos_variantes_) {
      if (modulo != VK_NULL_HANDLE) {
        dfn_.vkDestroyShaderModule(device_, modulo, nullptr);
      }
    }
    for (auto& [clave, vista] : vistas_) {
      dfn_.vkDestroyImageView(device_, vista.vista, nullptr);
    }
    for (auto& [clave, textura] : texturas_) {
      DestruirImagen(textura.imagen);
    }
    for (auto& [clave, par] : samplers_) {
      dfn_.vkDestroySampler(device_, par.first, nullptr);
    }
    for (ImagenNativa& vacia : vacias_) {
      DestruirImagen(vacia);
    }
    pool_texturas_.Terminar();
    if (sampler_vacio_ != VK_NULL_HANDLE) dfn_.vkDestroySampler(device_, sampler_vacio_, nullptr);
    if (layout_pipeline_ != VK_NULL_HANDLE)
      dfn_.vkDestroyPipelineLayout(device_, layout_pipeline_, nullptr);
    if (pool_ != VK_NULL_HANDLE) dfn_.vkDestroyDescriptorPool(device_, pool_, nullptr);
    if (pool_ubo_ != VK_NULL_HANDLE) dfn_.vkDestroyDescriptorPool(device_, pool_ubo_, nullptr);
    if (layout_ubo_ != VK_NULL_HANDLE) dfn_.vkDestroyDescriptorSetLayout(device_, layout_ubo_, nullptr);
    for (VkDescriptorSetLayout layout : layouts_) {
      if (layout != VK_NULL_HANDLE) dfn_.vkDestroyDescriptorSetLayout(device_, layout, nullptr);
    }
    for (const BuferSubida& s : compartidas_bufs_) {
      if (s.datos) dfn_.vkUnmapMemory(device_, s.memoria);
      if (s.bufer != VK_NULL_HANDLE) dfn_.vkDestroyBuffer(device_, s.bufer, nullptr);
      if (s.memoria != VK_NULL_HANDLE) dfn_.vkFreeMemory(device_, s.memoria, nullptr);
    }
    for (const BuferSubida& s : subidas_) {
      if (s.datos) dfn_.vkUnmapMemory(device_, s.memoria);
      if (s.bufer != VK_NULL_HANDLE) dfn_.vkDestroyBuffer(device_, s.bufer, nullptr);
      if (s.memoria != VK_NULL_HANDLE) dfn_.vkFreeMemory(device_, s.memoria, nullptr);
    }
  }

  bool Inicializar() {
    const auto& propiedades = dispositivo_->properties();
    const std::pair<bool, const char*> requisitos[] = {
        {propiedades.shaderInt64, "shaderInt64"},
        {propiedades.bufferDeviceAddress, "bufferDeviceAddress"},
        {propiedades.runtimeDescriptorArray, "runtimeDescriptorArray"},
        {propiedades.shaderSampledImageArrayDynamicIndexing,
         "shaderSampledImageArrayDynamicIndexing"},
        {propiedades.descriptorBindingPartiallyBound, "descriptorBindingPartiallyBound"},
        {propiedades.descriptorBindingSampledImageUpdateAfterBind,
         "descriptorBindingSampledImageUpdateAfterBind"},
        {propiedades.descriptorBindingUpdateUnusedWhilePending,
         "descriptorBindingUpdateUnusedWhilePending"},
    };
    for (const auto& [presente, nombre] : requisitos) {
      if (!presente) {
        REXLOG_ERROR("[nativo] C6: el dispositivo Vulkan no tiene {}: no se dibuja", nombre);
        return false;
      }
    }
    direccion_bufer_ = reinterpret_cast<FnDireccionBufer>(
        dispositivo_->vulkan_instance()->functions().vkGetDeviceProcAddr(device_,
                                                                          "vkGetBufferDeviceAddress"));
    copiar_imagen_ = reinterpret_cast<FnCopiarImagen>(
        dispositivo_->vulkan_instance()->functions().vkGetDeviceProcAddr(device_, "vkCmdCopyImage"));
    CargarCachePipelines();
    CargarEstadoDinamico();
    if (!direccion_bufer_ || !CrearSubida() || !CrearDescriptores()) {
      return false;
    }
    pool_texturas_.Iniciar(dispositivo_, texturas_mb_max_);
    return CrearVacias();
  }

  bool Dibujar(const PeticionDibujo& p) override {
    VeredictoVegetacion(p);
    cronometrar_ = (++cronometro_contador_ & (kCronometroCada - 1)) == 0;
    auto marca = cronometrar_ ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
    const uint32_t* r = p.registros;
    if (!r || !p.vs) {
      return false;
    }
    const uint32_t modo_edram = r[gr::XE_GPU_REG_RB_MODECONTROL] & 0x7;
    if (modo_edram != uint32_t(xenos::EdramMode::kColorDepth) && modo_edram != 5) {
      return Rechazar(1, "modo EDRAM sin color ni profundidad");
    }
    const EntradaShader* ps =
        modo_edram == uint32_t(xenos::EdramMode::kColorDepth) ? p.ps : nullptr;
    if (!ps && modo_edram == uint32_t(xenos::EdramMode::kColorDepth)) {
      return false;
    }
    const std::string& omitir = diag_omitir_ps_texto_;
    if (omitir != omitir_texto_) {
      omitir_texto_ = omitir;
      omitir_ps_.clear();
      uint32_t numero = 0;
      bool hay = false;
      for (char c : omitir + ",") {
        if (c >= '0' && c <= '9') {
          numero = numero * 10 + uint32_t(c - '0');
          hay = true;
        } else if (hay) {
          omitir_ps_.insert(numero);
          numero = 0;
          hay = false;
        }
      }
      if (!omitir_ps_.empty()) {
        REXLOG_WARN("[nativo] C6 diag: no se dibujan los PS {}", omitir_texto_);
      }
    }
    if (ps && !omitir_ps_.empty() && omitir_ps_.count(ps->numero)) {
      return true;
    }
    const uint32_t iniciador = r[gr::XE_GPU_REG_VGT_DRAW_INITIATOR];
    const uint32_t tipo = iniciador & 0x3F;
    const uint32_t fuente = (iniciador >> 6) & 0x3;
    const bool indices32 = (iniciador >> 11) & 0x1;
    const uint32_t cuenta = iniciador >> 16;
    if (!cuenta) {
      return true;
    }
    VkPrimitiveTopology topologia;
    bool cuadrilateros = false;
    bool admite_reinicio = false;
    switch (tipo) {
      case 2:
        topologia = VK_PRIMITIVE_TOPOLOGY_LINE_LIST;
        break;
      case 3:
        topologia = VK_PRIMITIVE_TOPOLOGY_LINE_STRIP;
        admite_reinicio = true;
        break;
      case 4:
        topologia = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        break;
      case 5:
        topologia = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN;
        admite_reinicio = true;
        break;
      case 6:
        topologia = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
        admite_reinicio = true;
        break;
      case 13:
        topologia = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        cuadrilateros = true;
        break;
      default:
        return Rechazar(100 + tipo, "tipo de primitiva todavia no soportado");
    }
    if (fuente == uint32_t(xenos::SourceSelect::kImmediate)) {
      return Rechazar(2, "indices inmediatos");
    }
    const bool sin_recorte = (r[gr::XE_GPU_REG_PA_CL_CLIP_CNTL] >> 16) & 0x1;
    const uint32_t modo_sc = r[gr::XE_GPU_REG_PA_SU_SC_MODE_CNTL];
    if (((modo_sc >> 3) & 0x3) == 2 && ((modo_sc >> 5) & 0x7) != 2) {
      return Rechazar(4, "poligonos dibujados como puntos o lineas");
    }

    const EntradaVertices* entrada = EntradaDe(p);
    if (!entrada) {
      return false;
    }
    Etapa(0, marca);
    std::chrono::steady_clock::time_point t_indices_185 = marca;

    const uint32_t pitch = r[gr::XE_GPU_REG_RB_SURFACE_INFO] & 0x3FFF;
    const uint32_t mascara_registro =
        modo_edram == uint32_t(xenos::EdramMode::kColorDepth) ? r[gr::XE_GPU_REG_RB_COLOR_MASK] : 0;
    static constexpr uint32_t kInfoColor[4] = {
        gr::XE_GPU_REG_RB_COLOR_INFO, gr::XE_GPU_REG_RB_COLOR1_INFO,
        gr::XE_GPU_REG_RB_COLOR2_INFO, gr::XE_GPU_REG_RB_COLOR3_INFO};
    uint64_t claves[5] = {};
    uint32_t mascaras = 0;
    bool hay_destino = false;
    for (uint32_t i = 0; i < 4; ++i) {
      const uint32_t mascara = (mascara_registro >> (i * 4)) & 0xF;
      if (!mascara || !ps || !((ps->salidas >> i) & 0x1)) {
        continue;
      }
      const uint32_t info = r[kInfoColor[i]];
      const uint32_t formato = (info >> 16) & 0xF;
      if (formato != uint32_t(xenos::ColorRenderTargetFormat::k_8_8_8_8) &&
          formato != uint32_t(xenos::ColorRenderTargetFormat::k_8_8_8_8_GAMMA)) {
        return Rechazar(200 + formato, "formato de destino de color todavia no soportado");
      }
      claves[i] = (uint64_t(1) << 63) | (uint64_t(info & 0xFFF) << 24) | (uint64_t(formato) << 16) |
                  pitch;
      mascaras |= mascara << (i * 4);
      hay_destino = true;
    }
    if (saltar_invisibles_ && mascaras) {
      static constexpr uint32_t kMezclaDe[4] = {
          gr::XE_GPU_REG_RB_BLENDCONTROL0, gr::XE_GPU_REG_RB_BLENDCONTROL1,
          gr::XE_GPU_REG_RB_BLENDCONTROL2, gr::XE_GPU_REG_RB_BLENDCONTROL3};
      const uint32_t control_color_inv = r[gr::XE_GPU_REG_RB_COLORCONTROL];
      const bool alfa_nunca =
          ((control_color_inv >> 3) & 0x1) && (control_color_inv & 0x7) == 0;
      uint32_t mascaras_utiles = 0;
      for (uint32_t i = 0; i < 4; ++i) {
        const uint32_t mascara_i = (mascaras >> (i * 4)) & 0xF;
        if (!mascara_i) {
          continue;
        }
        const uint32_t m = r[kMezclaDe[i]] & 0x1FFF1FFF;
        const bool copia_color = (m & 0x1F) == 0 && ((m >> 8) & 0x1F) == 1 && ((m >> 5) & 0x7) == 0;
        const bool copia_alfa =
            ((m >> 16) & 0x1F) == 0 && ((m >> 24) & 0x1F) == 1 && ((m >> 21) & 0x7) == 0;
        const bool escribe_rgb = (mascara_i & 0x7) != 0 && !copia_color;
        const bool escribe_alfa = (mascara_i & 0x8) != 0 && !copia_alfa;
        if (escribe_rgb || escribe_alfa) {
          mascaras_utiles |= mascara_i << (i * 4);
        }
      }
      if ((!mascaras_utiles || alfa_nunca) && !oclusion_abierta_) {
        const uint32_t dc = r[gr::XE_GPU_REG_RB_DEPTHCONTROL];
        const bool deja_rastro =
            !alfa_nunca && ((((dc >> 1) & 0x1) && ((dc >> 2) & 0x1)) || (dc & 0x1));
        ++cuentas_z_[alfa_nunca ? kInvisibleAlfa : kInvisibleMezcla];
        if (!deja_rastro) {
          return true;
        }
        ++cuentas_z_[kInvisibleSoloColor];
      }
    }
    if (mascaras && ps && hay_destino) {
      const uint32_t control_color_ahora = r[gr::XE_GPU_REG_RB_COLORCONTROL];
      const bool prueba_alfa =
          ((control_color_ahora >> 3) & 0x1) && (control_color_ahora & 0x7) != 7;
      const bool descarta = prueba_alfa || ps->descarta || (ps->salidas & 0x10);
      if (pitch >= 1600) {
      } else if (descarta) {
        ++escena_con_descarte_;
      } else {
        ++escena_sin_descarte_;
      }
    }
    bool solo_alfa = false;
    if (!mascaras && ps) {
      const uint32_t control_color_ahora = r[gr::XE_GPU_REG_RB_COLORCONTROL];
      const bool prueba_alfa =
          ((control_color_ahora >> 3) & 0x1) && (control_color_ahora & 0x7) != 7;
      if (!prueba_alfa && !ps->descarta && !(ps->salidas & 0x10)) {
        ++dibujos_ps_inutil_;
        if (cvars_por_fotograma_ ? sin_ps_sin_color_fotograma_ : SinPsSinColor()) {
          ps = nullptr;
        }
      } else {
        ++dibujos_ps_necesario_;
        if (pitch >= 1600) {
          (Flotante(r[kRegConstantesPs + 4]) != 0.0f ? ++sombras_alfa_activa_ : ++sombras_alfa_apagada_);
        }
        if (cvars_por_fotograma_ ? ps_solo_alfa_fotograma_ : PsSoloAlfa()) {
          solo_alfa = true;
        }
      }
    }
    const bool vegetacion_temprana = solo_alfa && sin_vegetacion_ && !oclusion_abierta_;
    if (vegetacion_calculada_ && cvars_por_fotograma_ && vegetacion_anillo_ != vegetacion_temprana) {
      vegetacion_detalle_.temprana = vegetacion_temprana;
      AnotarVegetacionModelo(vegetacion_banderas_, vegetacion_detalle_);
    }
    if (vegetacion_temprana) {
      ++dibujos_vegetacion_pronto_;
      return true;
    }
    const uint32_t control_profundidad = r[gr::XE_GPU_REG_RB_DEPTHCONTROL];
    if (control_profundidad & 0x3) {
      const uint32_t info = r[gr::XE_GPU_REG_RB_DEPTH_INFO];
      claves[4] = (uint64_t(1) << 62) | (uint64_t(info & 0xFFF) << 24) |
                  (uint64_t((info >> 16) & 0x1) << 16) | pitch;
      hay_destino = true;
    }
    if (!hay_destino || !pitch) {
      if (oclusion_abierta_ && pitch >= 640 && avisos_oclusion_dibujo_ < 8) {
        ++avisos_oclusion_dibujo_;
        REXLOG_INFO("[nativo] C2 oclusion dibujo {}: SIN DESTINO (no se dibuja): VS n{} PS n{} tipo {} cuenta {} pitch {} "
                    "mascara {:08X} profundidad {:08X} modo EDRAM {}",
                    avisos_oclusion_dibujo_, p.vs->numero, ps ? int(ps->numero) : -1, tipo, cuenta, pitch,
                    mascara_registro, control_profundidad, modo_edram);
      }
      return true;
    }
    const bool destino_sombras =
        pitch >= 1600 && claves[4] && !claves[0] && !claves[1] && !claves[2] && !claves[3];
    if (destino_sombras) {
      bool omitir = nfsmw::guardia30::SinSombras(REXCVAR_GET(nfsmw_nativo_omitir_sombras));
      const int32_t alternar = REXCVAR_GET(nfsmw_nativo_omitir_sombras_alternar_s);
      if (!omitir && alternar > 0) {
        const auto segundos = std::chrono::duration_cast<std::chrono::seconds>(
                                  std::chrono::steady_clock::now() - inicio_sombras_)
                                  .count();
        omitir = (segundos / alternar) % 2 == 1;
        if (omitir != sombras_omitidas_) {
          sombras_omitidas_ = omitir;
          REXLOG_INFO("[nativo] prueba de sombras: {} (fotograma {})",
                      omitir ? "sin sombras" : "con sombras", fotograma_);
        }
      }
      if (omitir) {
        return true;
      }
    }

    CortarSubetapa(15, t_indices_185);
    const uint32_t desplazamiento = r[gr::XE_GPU_REG_VGT_INDX_OFFSET] & 0xFFFFFF;
    const bool reinicio = admite_reinicio && ((modo_sc >> 21) & 0x1);
    float escala_sesgo = 0.0f, desplazamiento_sesgo = 0.0f;
    if (tipo >= 4) {
      if (((modo_sc >> 11) & 0x1) && !(modo_sc & 0x1)) {
        escala_sesgo = Flotante(r[gr::XE_GPU_REG_PA_SU_POLY_OFFSET_FRONT_SCALE]);
        desplazamiento_sesgo = Flotante(r[gr::XE_GPU_REG_PA_SU_POLY_OFFSET_FRONT_OFFSET]);
      }
      if (((modo_sc >> 12) & 0x1) && !((modo_sc >> 1) & 0x1) && escala_sesgo == 0.0f &&
          desplazamiento_sesgo == 0.0f) {
        escala_sesgo = Flotante(r[gr::XE_GPU_REG_PA_SU_POLY_OFFSET_BACK_SCALE]);
        desplazamiento_sesgo = Flotante(r[gr::XE_GPU_REG_PA_SU_POLY_OFFSET_BACK_OFFSET]);
      }
    } else if ((modo_sc >> 13) & 0x1) {
      escala_sesgo = Flotante(r[gr::XE_GPU_REG_PA_SU_POLY_OFFSET_FRONT_SCALE]);
      desplazamiento_sesgo = Flotante(r[gr::XE_GPU_REG_PA_SU_POLY_OFFSET_FRONT_OFFSET]);
    }
    float sesgo[2] = {
        desplazamiento_sesgo * (((r[gr::XE_GPU_REG_RB_DEPTH_INFO] >> 16) & 0x1)
                                    ? float(uint32_t(1) << 24)
                                    : float((uint32_t(1) << 24) - 1)),
        escala_sesgo * (1.0f / 16.0f)};
    if (destino_sombras && tipo >= 4 && sesgo[0] == 0.0f && sesgo[1] == 0.0f &&
        (sombras_sesgo_constante_ != 0 || sombras_sesgo_pendiente_ != 0)) {
      sesgo[0] = float(sombras_sesgo_constante_) * 1000.0f;
      sesgo[1] = float(sombras_sesgo_pendiente_) * 0.1f;
    }
    const bool con_sesgo = sesgo[0] != 0.0f || sesgo[1] != 0.0f;
    if (con_sesgo && avisos_sesgo_ < 8 &&
        std::memcmp(sesgo, sesgo_avisado_, sizeof(sesgo)) != 0) {
      ++avisos_sesgo_;
      std::memcpy(sesgo_avisado_, sesgo, sizeof(sesgo));
      REXLOG_INFO("[nativo] C6: desplazamiento de profundidad: escala {} desplazamiento {} "
                  "(modo {:08X}) -> constante {} pendiente {}",
                  escala_sesgo, desplazamiento_sesgo, modo_sc, sesgo[0], sesgo[1]);
    }
    CortarSubetapa(16, t_indices_185);
    uint32_t vmin = UINT32_MAX;
    uint32_t vmax = 0;
    bool con_indices = false;
    bool indices_de_16 = false;
    indices_.clear();
    if (fuente == uint32_t(xenos::SourceSelect::kDMA)) {
      const uint32_t tamano = r[gr::XE_GPU_REG_VGT_DMA_SIZE];
      const auto orden = static_cast<xenos::Endian>(tamano >> 30);
      const uint32_t bytes = indices32 ? 4 : 2;
      const uint32_t base = r[gr::XE_GPU_REG_VGT_DMA_BASE] & ~(bytes - 1);
      if (cuenta > (tamano & 0xFFFFFF) || uint64_t(base & 0x1FFFFFFF) + uint64_t(cuenta) * bytes >
                                               kMemoriaFisica) {
        if (avisos_indices_ < 8) {
          ++avisos_indices_;
          REXLOG_WARN("[nativo] C6 diag: indices: cuenta {} palabras {} VGT_DMA_SIZE {:08X} "
                      "VGT_DMA_BASE {:08X} 32 bits {} tipo {} VS n{} PS n{}",
                      cuenta, tamano & 0xFFFFFF, tamano, r[gr::XE_GPU_REG_VGT_DMA_BASE], indices32,
                      tipo, p.vs->numero, ps ? int(ps->numero) : -1);
        }
        return Rechazar(7, "indices fuera de su bufer");
      }
      const uint8_t* datos = memoria_->TranslatePhysical(base & 0x1FFFFFFF);
      const uint32_t indice_reinicio = r[gr::XE_GPU_REG_VGT_MULTI_PRIM_IB_RESET_INDX] & 0xFFFFFF;
      if (!indices32 && !reinicio && !desplazamiento && !cuadrilateros &&
          (orden == xenos::Endian::k8in16 || orden == xenos::Endian::kNone)) {
        indices16_.resize(cuenta);
        uint16_t* salida = indices16_.data();
        uint32_t minimo = 0xFFFF;
        uint32_t maximo = 0;
        IndicesDe16(datos, cuenta, salida, orden == xenos::Endian::k8in16, minimo, maximo);
        vmin = minimo;
        vmax = maximo;
        indices_de_16 = true;
      } else {
        indices_.resize(cuenta);
        uint32_t* salida = indices_.data();
        for (uint32_t i = 0; i < cuenta; ++i) {
          uint32_t v;
          if (indices32) {
            uint32_t crudo;
            std::memcpy(&crudo, datos + size_t(i) * 4, 4);
            v = xenos::GpuSwap(crudo, orden) & 0xFFFFFF;
          } else {
            uint16_t crudo;
            std::memcpy(&crudo, datos + size_t(i) * 2, 2);
            v = xenos::GpuSwap(crudo, orden);
          }
          if (reinicio && v == indice_reinicio) {
            salida[i] = UINT32_MAX;
            continue;
          }
          v = (v + desplazamiento) & 0xFFFFFF;
          vmin = std::min(vmin, v);
          vmax = std::max(vmax, v);
          salida[i] = v;
        }
      }
      if (vmin > vmax) {
        return true;
      }
      con_indices = true;
    } else {
      vmin = desplazamiento;
      vmax = desplazamiento + cuenta - 1;
      if (cuadrilateros) {
        indices_.resize(cuenta);
        for (uint32_t i = 0; i < cuenta; ++i) {
          indices_[i] = desplazamiento + i;
        }
        con_indices = true;
      }
    }
    if (vmax - vmin >= kMaxVerticesPorDibujo) {
      return Rechazar(8, "rango de vertices demasiado grande");
    }
    if (cuadrilateros) {
      const size_t n = indices_.size() / 4;
      convertidos_.resize(n * 6);
      for (size_t q = 0; q < n; ++q) {
        const uint32_t* i = &indices_[q * 4];
        uint32_t* o = &convertidos_[q * 6];
        o[0] = i[0]; o[1] = i[1]; o[2] = i[2];
        o[3] = i[0]; o[4] = i[2]; o[5] = i[3];
      }
      indices_.swap(convertidos_);
    }
    CortarSubetapa(17, t_indices_185);
    const uint32_t vertices = vmax - vmin + 1;

    struct Origen {
      const uint8_t* datos;
      xenos::Endian orden;
      uint32_t bytes;
      uint64_t direccion;
    };
    std::array<Origen, 16> origenes{};
    if (entrada->enlaces.size() > origenes.size()) {
      return Rechazar(9, "demasiados streams de vertices");
    }
    VkDeviceSize bytes_vertices = 0;
    for (size_t b = 0; b < entrada->enlaces.size(); ++b) {
      const EnlaceVertices& enlace = entrada->enlaces[b];
      const uint32_t d0 = r[kRegFetch + enlace.ranura * 2];
      const uint32_t d1 = r[kRegFetch + enlace.ranura * 2 + 1];
      if ((d0 & 0x3) != uint32_t(xenos::FetchConstantType::kVertex)) {
        return Rechazar(10, "fetch constant de vertices invalida");
      }
      const uint64_t direccion = uint64_t(d0 & 0x1FFFFFFC);
      const uint64_t disponibles = uint64_t((d1 >> 2) & 0xFFFFFF) * 4;
      const uint64_t inicio = uint64_t(vmin) * enlace.zancada;
      uint64_t necesarios = uint64_t(vertices) * enlace.zancada;
      if (inicio + necesarios > disponibles) {
        Avisar(11, "vertices mas alla del final de su bufer: se recorta");
        necesarios = disponibles > inicio ? (disponibles - inicio) / enlace.zancada * enlace.zancada : 0;
      }
      if (!necesarios || direccion + inicio + necesarios > kMemoriaFisica) {
        return Rechazar(12, "vertices fuera de la memoria");
      }
      origenes[b] = {memoria_->TranslatePhysical(uint32_t(direccion + inicio)),
                     static_cast<xenos::Endian>(d1 & 0x3), uint32_t(necesarios),
                     direccion + inicio};
      bytes_vertices += (necesarios + 3) & ~VkDeviceSize(3);
    }

    if (diagnosticos_ < 32) {
      const uint64_t clave_diagnostico = (uint64_t(p.vs->numero) << 44) ^
                                         (uint64_t(ps ? ps->numero + 1 : 0) << 32) ^ claves[0] ^
                                         (sin_recorte ? 1 : 0);
      if (diagnosticados_.insert(clave_diagnostico).second) {
        ++diagnosticos_;
        float posicion[4] = {};
        for (const AtributoVertices& a : entrada->atributos) {
          if (a.ubicacion != 0) {
            continue;
          }
          const Origen& origen = origenes[a.enlace];
          if (origen.bytes >= a.offset + 16) {
            for (uint32_t k = 0; k < 4; ++k) {
              uint32_t palabra;
              std::memcpy(&palabra, origen.datos + a.offset + k * 4, 4);
              posicion[k] = Flotante(xenos::GpuSwap(palabra, origen.orden));
            }
          }
          break;
        }
        REXLOG_INFO(
            "[nativo] C6 diag: VS n{} PS n{} tipo {} cuenta {} {} VTE {:08X} CLIP {:08X} "
            "vp x {}+-{} y {}+-{} z {}+{} ventana {:08X} sc {:08X} superficie {:08X} "
            "color0 {:08X} mascara {:08X} profundidad {:08X} edram {} vtx {:08X} "
            "pos0 ({:.3f} {:.3f} {:.3f} {:.3f}){}",
            p.vs->numero, ps ? int(ps->numero) : -1, tipo, cuenta,
            fuente == 0 ? "indices" : "auto",
            r[gr::XE_GPU_REG_PA_CL_VTE_CNTL], r[gr::XE_GPU_REG_PA_CL_CLIP_CNTL],
            Flotante(r[gr::XE_GPU_REG_PA_CL_VPORT_XOFFSET]),
            Flotante(r[gr::XE_GPU_REG_PA_CL_VPORT_XSCALE]),
            Flotante(r[gr::XE_GPU_REG_PA_CL_VPORT_YOFFSET]),
            Flotante(r[gr::XE_GPU_REG_PA_CL_VPORT_YSCALE]),
            Flotante(r[gr::XE_GPU_REG_PA_CL_VPORT_ZOFFSET]),
            Flotante(r[gr::XE_GPU_REG_PA_CL_VPORT_ZSCALE]), r[gr::XE_GPU_REG_PA_SC_WINDOW_OFFSET],
            modo_sc, r[gr::XE_GPU_REG_RB_SURFACE_INFO], r[gr::XE_GPU_REG_RB_COLOR_INFO],
            r[gr::XE_GPU_REG_RB_COLOR_MASK], control_profundidad, modo_edram,
            r[gr::XE_GPU_REG_PA_SU_VTX_CNTL], posicion[0], posicion[1], posicion[2], posicion[3],
            sin_recorte ? " [sin recorte]" : "");
      }
    }

    CortarSubetapa(18, t_indices_185);
    Etapa(1, marca);
    uint32_t compartidas[kPalabrasCompartidas] = {};
    VkDeviceSize bytes_texturas = 0;
    DescartarHuellasPlaneadas();
    texturas_a_subir_.clear();
    const auto t_samplers =
        cronometrar_ ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
    const bool composicion_sin_desenfoque =
        ps && ps->shader && ps->shader->huella == kHuellaComposicion && sin_desenfoque_fotograma_;
    if (composicion_sin_desenfoque) {
      contexto_->LecturasDeProfundidadMuertas(true);
    }
    bool lee_reflejo = false;
    for (const SamplerShader& sampler :
         ps ? std::span<const SamplerShader>(ps->samplers) : std::span<const SamplerShader>()) {
      if (sampler.registro >= 16) {
        continue;
      }
      const uint32_t* fetch = r + kRegFetch + uint32_t(sampler.registro) * 6;
      if (medir_visibilidad_ && (fetch[0] & 0x3) == uint32_t(xenos::FetchConstantType::kTexture) &&
          ((fetch[1] & 0xFFFFF000u) & 0x1FFFFFFFu) == nfsmw::reflejo_demanda::kDireccion) {
        lee_reflejo = true;
      }
      ++samplers_preparados_;
      bool sin_cache = false;
      CacheSampler& cache = cache_samplers_[sampler.registro];
      if ((cache_entre_fotogramas_ ? fotograma_ <= cache.valido_hasta : cache.fotograma == fotograma_) &&
          cache.generacion == generacion_texturas_ &&
          std::memcmp(cache.fetch.data(), fetch, sizeof(cache.fetch)) == 0) {
        compartidas[cache.monton * 16 + sampler.registro] = cache.ranura;
        compartidas[48 + sampler.registro] = cache.sampler;
        EscribirInvTamano(compartidas, sampler.registro, cache.ancho, cache.alto);
        ++samplers_cache_;
        continue;
      }
      uint32_t ranura_textura = 0;
      uint32_t monton = 0;
      uint32_t ranura_sampler = 0;
      uint32_t ancho_host = 0, alto_host = 0;
      CacheSampler& por_fetch =
          cache_fetch_[XXH3_64bits(fetch, sizeof(uint32_t) * 6) & (cache_fetch_.size() - 1)];
      uint64_t valido_hasta = fotograma_;
      if ((cache_entre_fotogramas_ ? fotograma_ <= por_fetch.valido_hasta : por_fetch.fotograma == fotograma_) &&
          por_fetch.generacion == generacion_texturas_ &&
          std::memcmp(por_fetch.fetch.data(), fetch, sizeof(por_fetch.fetch)) == 0) {
        ranura_textura = por_fetch.ranura;
        monton = por_fetch.monton;
        ranura_sampler = por_fetch.sampler;
        valido_hasta = por_fetch.valido_hasta;
        ancho_host = por_fetch.ancho;
        alto_host = por_fetch.alto;
        ++samplers_cache_fetch_;
      } else {
        if (std::memcmp(por_fetch.fetch.data(), fetch, sizeof(por_fetch.fetch)) != 0) {
          ++(por_fetch.fotograma == UINT64_MAX ? fetch_fallos_vacia_ : fetch_fallos_choque_);
        } else if (por_fetch.generacion != generacion_texturas_) {
          ++fetch_fallos_generacion_;
        } else {
          ++fetch_fallos_caducada_;
        }
        bool muestreo_puntual = false;
        PrepararTextura(fetch, ranura_textura, monton, bytes_texturas, muestreo_puntual, valido_hasta,
                        ancho_host, alto_host);
        ranura_sampler = RanuraSampler(fetch, muestreo_puntual);
        por_fetch.fotograma = fotograma_;
        por_fetch.generacion = generacion_texturas_;
        std::memcpy(por_fetch.fetch.data(), fetch, sizeof(por_fetch.fetch));
        por_fetch.ranura = ranura_textura;
        por_fetch.monton = monton;
        por_fetch.sampler = ranura_sampler;
        por_fetch.valido_hasta = valido_hasta;
        por_fetch.ancho = ancho_host;
        por_fetch.alto = alto_host;
        if (composicion_sin_desenfoque && muestreo_puntual) {
          por_fetch.fotograma = 0;
          por_fetch.valido_hasta = 0;
          valido_hasta = 0;
          sin_cache = true;
        }
      }
      compartidas[monton * 16 + sampler.registro] = ranura_textura;
      compartidas[48 + sampler.registro] = ranura_sampler;
      EscribirInvTamano(compartidas, sampler.registro, ancho_host, alto_host);
      cache.fotograma = fotograma_;
      cache.generacion = generacion_texturas_;
      std::memcpy(cache.fetch.data(), fetch, sizeof(cache.fetch));
      cache.ranura = ranura_textura;
      cache.monton = monton;
      cache.sampler = ranura_sampler;
      cache.valido_hasta = valido_hasta;
      cache.ancho = ancho_host;
      cache.alto = alto_host;
      if (sin_cache) {
        cache.fotograma = 0;
      }
    }
    if (composicion_sin_desenfoque) {
      contexto_->LecturasDeProfundidadMuertas(false);
    }
    bool sombra_minimo_dibujo = false;
    if (ps && !ps->samplers.empty()) {
      if (const uint32_t dir_coches = contexto_->DireccionSombraCoches()) {
        for (const SamplerShader& s : ps->samplers) {
          if (s.registro >= 16) {
            continue;
          }
          const uint32_t* f = r + kRegFetch + uint32_t(s.registro) * 6;
          if ((f[0] & 0x3) != uint32_t(xenos::FetchConstantType::kTexture) ||
              (((f[1] >> 12) << 12) & 0x1FFFFFFF) != dir_coches) {
            continue;
          }
          const bool capaz = ps->sombra_minimo && s.mapa_sombras &&
                             ((f[5] >> 9) & 0x3) == uint32_t(xenos::DataDimension::k2DOrStacked);
          const ImagenNativa* pareja = contexto_->CompaneraSombraCoches(capaz, ps->numero);
          if (!pareja) {
            continue;
          }
          const uint32_t ranura_pareja =
              RanuraVista(pareja->imagen, pareja->formato, (f[3] >> 1) & 0xFFF, kSwizzleRRRR);
          if (!ranura_pareja) {
            contexto_->CompaneraSombraCoches(false, ps->numero);
            continue;
          }
          compartidas[16 + s.registro] = ranura_pareja;
          sombra_minimo_dibujo = true;
        }
      }
    }

    if (cronometrar_) {
      sub_ns_[14] += uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                  std::chrono::steady_clock::now() - t_samplers)
                                  .count());
      ++sub_n_[14];
    }
    Etapa(2, marca);
    const VkDeviceSize bytes_indices =
        indices_de_16 ? VkDeviceSize(indices16_.size()) * 2 : VkDeviceSize(indices_.size()) * 4;
    const VkDeviceSize hueco_base_cero =
        vertices_base_cero_ && entrada->enlaces.size() == 1 ? VkDeviceSize(entrada->enlaces[0].zancada) : 0;
    const VkDeviceSize necesarios = hueco_base_cero + bytes_vertices + bytes_indices + bytes_texturas +
                                    2 * VkDeviceSize(kRegistrosConstantes) * 4 +
                                    kPalabrasCompartidas * 4 + 64 * 8 +
                                    (usar_ubo_ ? kUboBytesVs + kUboBytesPs + kUboBytesCompartidas +
                                                     3 * alineacion_ubo_
                                               : 0);
    if (necesarios > kTamanoSubida) {
      return Rechazar(13, "dibujo mayor que el bufer de subida");
    }
    const bool compartidas_llenas =
        compartidas_aparte_ && usar_ubo_ &&
        compartidas_usado_ + kUboBytesCompartidas + alineacion_ubo_ > kTamanoCompartidas;
    if (subida_usado_ + necesarios > kTamanoSubida || compartidas_llenas) {
      const auto antes_envio = std::chrono::steady_clock::now();
      const bool enviado = contexto_->EnviarYEsperar();
      ++envios_llenos_;
      ns_envios_llenos_ += uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                        std::chrono::steady_clock::now() - antes_envio)
                                        .count());
      if (!enviado) {
        return false;
      }
    }

    uint64_t clave_pase;
    if (clave_pase_rapida_ && pase_claves_validas_ && std::memcmp(claves, pase_claves_, sizeof(claves)) == 0) {
      const uint64_t n = ++claves_pase_rapidas_;
      clave_pase = (n <= kClavesPaseAComprobar || (n & 4095) == 0) ? ComprobarClavePase(claves, n) : pase_clave_;
    } else {
      clave_pase = XXH3_64bits(claves, sizeof(claves));
    }
    if (!pase_activo_ || clave_pase != pase_clave_ ||
        pase_generacion_ != contexto_->GeneracionComandos()) {
      const auto antes_pase = std::chrono::steady_clock::now();
      if (pase_generacion_ != contexto_->GeneracionComandos()) {
        ++pases_por_generacion_;
      } else if (!pase_activo_ && clave_pase == pase_clave_) {
        ++pases_reanudados_;
      } else {
        ++pases_por_destino_;
      }
      TerminarPase();
      const auto tras_terminar = std::chrono::steady_clock::now();
      if (cronometrar_) {
        etapas_ns_[8] += uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
            tras_terminar - antes_pase).count());
      }
      const bool empezado = EmpezarPase(r, claves, pitch, clave_pase);
      const auto tras_pase = std::chrono::steady_clock::now();
      ns_pases_ += uint64_t(
          std::chrono::duration_cast<std::chrono::nanoseconds>(tras_pase - antes_pase).count());
      if (cronometrar_) {
        etapas_ns_[7] += uint64_t(
            std::chrono::duration_cast<std::chrono::nanoseconds>(tras_pase - antes_pase).count());
      }
      if (!empezado) {
        return false;
      }
    }
    const VkCommandBuffer cmd = pase_comandos_;
    if (grabacion_generacion_ != contexto_->GeneracionComandos()) {
      grabacion_generacion_ = contexto_->GeneracionComandos();
      pipeline_enlazado_ = VK_NULL_HANDLE;
      eds_valido_ = false;
      clave_enlazada_valida_ = false;
      sets_enlazados_ = false;
      ubo_enlazado_ = false;
      estado_grabado_ = false;
      enlaces_grabados_ = 0;
    }

    Etapa(3, marca);
    for (Textura* textura : texturas_a_subir_) {
      if (!SubirTextura(*textura)) {
        return false;
      }
    }
    std::array<VkDeviceSize, 16> offsets_vertices{};
    if (dedupe_activo_) {
      const uint32_t sinc = g_sincronizaciones_anillo.load(std::memory_order_relaxed);
      if (sinc != dedupe_sinc_vista_) {
        dedupe_sinc_vista_ = sinc;
        dedupe_.Olvidar();
      }
    }
    const auto antes_vertices =
        cronometrar_ ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
    for (size_t b = 0; b < entrada->enlaces.size(); ++b) {
      const Origen& origen = origenes[b];
      if (diag_vertices_repetidos_) {
        AnotarVerticesRepetidos(origen.direccion, origen.bytes, uint32_t(origen.orden), origen.datos);
      }
      VkDeviceSize offset;
      if (dedupe_activo_ &&
          dedupe_.Buscar(origen.direccion, origen.bytes, uint32_t(origen.orden), offset)) {
        offsets_vertices[b] = offset;
        continue;
      }
      if (vertices_base_cero_ && entrada->enlaces.size() == 1) {
        ReservarMultiplo(origen.bytes, entrada->enlaces[0].zancada, offset);
      } else {
        Reservar(origen.bytes, 4, offset);
      }
      const TrabajoCopia trabajo{origen.datos, subida_datos_ + offset, origen.bytes / 4, origen.orden};
      if (!copias_activas_ || !EncolarCopia(trabajo)) {
        CopiarVertices(trabajo);
      }
      bytes_vertices_ += origen.bytes;
      offsets_vertices[b] = offset;
      if (dedupe_activo_) {
        dedupe_.Anotar(origen.direccion, origen.bytes, uint32_t(origen.orden), offset);
      }
    }
    if (cronometrar_) {
      ns_vertices_ += uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                   std::chrono::steady_clock::now() - antes_vertices)
                                   .count());
    }
    VkDeviceSize offset_indices = 0;
    if (con_indices) {
      Reservar(bytes_indices, 4, offset_indices);
      bytes_indices_subidos_ += bytes_indices;
      std::memcpy(subida_datos_ + offset_indices,
                  indices_de_16 ? static_cast<const void*>(indices16_.data())
                                : static_cast<const void*>(indices_.data()),
                  size_t(bytes_indices));
    }
    const uint32_t bytes_vs = std::min<uint32_t>(p.vs->constantes_bytes, kRegistrosConstantes * 4);
    if (constantes_vs_generacion_ != p.generacion_constantes_vs ||
        constantes_vs_epoca_ != epoca_subida_ || bytes_vs > constantes_vs_bytes_) {
      ++resubidas_vs_[constantes_vs_generacion_ != p.generacion_constantes_vs ? 0
                      : constantes_vs_epoca_ != epoca_subida_                 ? 1
                                                                              : 2];
      Reservar(usar_ubo_ ? std::max<VkDeviceSize>(bytes_vs, kUboBytesVs) : bytes_vs, usar_ubo_ ? alineacion_ubo_ : 16,
               constantes_vs_offset_);
      std::memcpy(subida_datos_ + constantes_vs_offset_, r + kRegConstantesVs, bytes_vs);
      constantes_vs_generacion_ = p.generacion_constantes_vs;
      constantes_vs_epoca_ = epoca_subida_;
      constantes_vs_bytes_ = bytes_vs;
    }
    const uint32_t bytes_ps =
        ps ? std::min<uint32_t>(ps->constantes_bytes, kRegistrosConstantes * 4) : 0;
    if (ps && (constantes_ps_generacion_ != p.generacion_constantes_ps ||
               constantes_ps_epoca_ != epoca_subida_ || bytes_ps > constantes_ps_bytes_)) {
      ++resubidas_ps_[constantes_ps_generacion_ != p.generacion_constantes_ps ? 0
                      : constantes_ps_epoca_ != epoca_subida_                 ? 1
                                                                              : 2];
      Reservar(usar_ubo_ ? std::max<VkDeviceSize>(bytes_ps, kUboBytesPs) : bytes_ps, usar_ubo_ ? alineacion_ubo_ : 16,
               constantes_ps_offset_);
      std::memcpy(subida_datos_ + constantes_ps_offset_, r + kRegConstantesPs, bytes_ps);
      constantes_ps_generacion_ = p.generacion_constantes_ps;
      constantes_ps_epoca_ = epoca_subida_;
      constantes_ps_bytes_ = bytes_ps;
    }
    CopiaComposicionTratada(ps, r, bytes_ps);

    Etapa(4, marca);
    const uint32_t vte = r[gr::XE_GPU_REG_PA_CL_VTE_CNTL];
    VkViewport viewport{};
    float ndc[4] = {1.0f, 1.0f, 0.0f, 0.0f};
    VkRect2D tijera{};
    uint32_t encuadre_vacio = 0;
    const bool encuadre_en_cache = encuadre_cache_ && encuadre_valido_ &&
                                   p.generacion_encuadre == encuadre_generacion_ && pase_serie_ == encuadre_pase_serie_;
    bool comprobar_encuadre = false;
    if (encuadre_en_cache) {
      const uint64_t n = ++encuadre_aciertos_;
      comprobar_encuadre = n <= kEncuadresAComprobar || (n & 4095) == 0;
      ++encuadre_aciertos_informe_;
    }
    if (encuadre_en_cache && !comprobar_encuadre) {
      viewport = encuadre_viewport_;
      std::memcpy(ndc, encuadre_ndc_, sizeof(ndc));
      tijera = encuadre_tijera_;
      encuadre_vacio = encuadre_vacio_;
    } else {
      encuadre_vacio = CalcularEncuadre(r, vte, sin_recorte, modo_sc, viewport, ndc, tijera);
      ++encuadre_calculos_informe_;
      if (comprobar_encuadre) {
        CompararEncuadre(viewport, ndc, tijera, encuadre_vacio);
      }
      encuadre_viewport_ = viewport;
      std::memcpy(encuadre_ndc_, ndc, sizeof(ndc));
      encuadre_tijera_ = tijera;
      encuadre_vacio_ = encuadre_vacio;
      encuadre_generacion_ = p.generacion_encuadre;
      encuadre_pase_serie_ = pase_serie_;
      encuadre_valido_ = true;
    }
    if (encuadre_vacio != 0) {
      return true;
    }

    uint32_t especializacion = entrada->especializacion;
    if (composicion_sin_desenfoque) {
      especializacion |= kSpecSinDesenfoque;
    }
#ifndef NFSMW_SIN_VARIANTES_RESPLANDOR
    if (ps && ps->shader && ps->shader->huella == kHuellaBrightPass) {
      const int modo = ResplandorCielo();
      especializacion |= modo == 1 ? kSpecResplandorNatural : modo == 2 ? kSpecResplandorSuave : 0;
    }
#endif
    const uint32_t control_color = r[gr::XE_GPU_REG_RB_COLORCONTROL];
    float umbral_alfa = 0.0f;
    uint32_t funcion_alfa = 7;
    if (ps && ((control_color >> 3) & 0x1) && (control_color & 0x7) != 7) {
      umbral_alfa = Flotante(r[gr::XE_GPU_REG_RB_ALPHA_REF]);
      funcion_alfa = control_color & 0x7;
      especializacion |= 0x2;
      especializacion |= (funcion_alfa & 0x7u) << kSpecFuncionAlfaDesplazamiento;
    }
    compartidas[64] = (r[kRegBooleanos] & 0xFFFF) | ((r[kRegBooleanos + 4] & 0xFFFF) << 16);
    compartidas[65] = 0;
    if (!(r[gr::XE_GPU_REG_PA_SU_VTX_CNTL] & 0x1)) {
      const float medio[2] = {1.0f / viewport.width, -1.0f / std::abs(viewport.height)};
      std::memcpy(&compartidas[66], medio, sizeof(medio));
    }
    std::memcpy(&compartidas[68], &umbral_alfa, sizeof(umbral_alfa));
    compartidas[69] = funcion_alfa;
    std::memcpy(&compartidas[70], ndc, sizeof(ndc));
    std::copy(entrada->remapeos.begin(), entrada->remapeos.end(), compartidas + 74);
    VkDeviceSize offset_compartidas;
    ++compartidas_miradas_;
    const auto t_compartidas =
        cronometrar_ ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
    if (compartidas_epoca_ == epoca_subida_ &&
        std::memcmp(compartidas, compartidas_previas_, sizeof(compartidas)) == 0) {
      offset_compartidas = compartidas_offset_;
    } else {
      ++compartidas_cambiadas_;
      if (compartidas_aparte_ && usar_ubo_) {
        offset_compartidas = (compartidas_usado_ + alineacion_ubo_ - 1) & ~(alineacion_ubo_ - 1);
        compartidas_usado_ = offset_compartidas + kUboBytesCompartidas;
        std::memcpy(compartidas_datos_ + offset_compartidas, compartidas, sizeof(compartidas));
      } else {
        Reservar(usar_ubo_ ? kUboBytesCompartidas : kPalabrasCompartidas * 4, usar_ubo_ ? alineacion_ubo_ : 16,
                 offset_compartidas);
        std::memcpy(subida_datos_ + offset_compartidas, compartidas, sizeof(compartidas));
      }
      std::memcpy(compartidas_previas_, compartidas, sizeof(compartidas));
      compartidas_offset_ = offset_compartidas;
      compartidas_epoca_ = epoca_subida_;
    }
    if (cronometrar_) {
      sub_ns_[12] += uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                  std::chrono::steady_clock::now() - t_compartidas)
                                  .count());
      ++sub_n_[12];
    }

    ClavePipeline clave;
    clave.vs = p.vs->numero + 1;
    clave.ps = ps ? ps->numero + 1 : 0;
    clave.entrada = entrada->huella;
    clave.topologia = uint32_t(topologia);
    if (usar_ubo_) {
      especializacion |= kSpecConstantesUbo;
    }
    if (inv_tamano_tex_) {
      especializacion |= kSpecInvTamanoTex;
    }
    if (pcf_barato_) {
      especializacion |= kSpecPcfBarato;
    }
    if (solo_alfa && ps) {
      if (sin_vegetacion_) {
        return true;
      }
      especializacion |= kSpecSoloAlfa;
    }
    if (ps && claves[4] && mascaras) {
      const bool prueba_z = ((control_profundidad >> 1) & 0x1) != 0;
      const bool escribe_z = prueba_z && ((control_profundidad >> 2) & 0x1) != 0;
      const bool estencil = (control_profundidad & 0x1) != 0;
      const bool ps_escribe_z = (ps->salidas & 0x10) != 0;
      const bool tardio = (especializacion & 0x2) || ps->descarta || ps_escribe_z;
      if (!prueba_z) {
      } else if (!tardio) {
        ++cuentas_z_[kZYaTemprano];
      } else if (escribe_z || ps_escribe_z) {
        ++cuentas_z_[kZEscribeZ];
      } else if (estencil) {
        ++cuentas_z_[kZEstencil];
      } else if (oclusion_abierta_) {
        ++cuentas_z_[kZOclusion];
      } else if (ps->shader && ps->shader->huella != kHuellaBrightPass &&
                 ps->shader->huella != kHuellaComposicion) {
        ++cuentas_z_[kZPuesta];
        if (z_temprana_) {
          especializacion |= kSpecZTemprana;
        }
      }
    }
    if (sombra_minimo_dibujo) {
      especializacion |= kSpecSombraMinimo;
    }
    if (pase_coches_sombra_) {
      const uint32_t control_z_coches = claves[4] ? control_profundidad : 0;
      const bool escribe_z_coches = ((control_z_coches >> 1) & 0x1) && ((control_z_coches >> 2) & 0x1);
      const uint32_t funcion_z_coches = (control_z_coches >> 4) & 0x7;
      contexto_->DibujoDeCochesSombra(!(control_z_coches & 0x1) && !oclusion_abierta_ &&
                                          (!escribe_z_coches || funcion_z_coches == 0 || funcion_z_coches == 1 ||
                                           funcion_z_coches == 3),
                                      control_z_coches);
    }
    clave.especializacion = especializacion;
    std::copy(std::begin(pase_formatos_), std::end(pase_formatos_), std::begin(clave.formatos));
    static constexpr uint32_t kMezcla[4] = {
        gr::XE_GPU_REG_RB_BLENDCONTROL0, gr::XE_GPU_REG_RB_BLENDCONTROL1,
        gr::XE_GPU_REG_RB_BLENDCONTROL2, gr::XE_GPU_REG_RB_BLENDCONTROL3};
    for (uint32_t i = 0; i < 4; ++i) {
      if (claves[i]) {
        clave.mezcla[i] = r[kMezcla[i]] & 0x1FFF1FFF;
      }
    }
    clave.mascaras = mascaras;
    clave.profundidad = claves[4] ? control_profundidad : 0;
    if (clave.profundidad && oclusion_abierta_ && pitch >= 640 && !mascaras &&
        REXCVAR_GET(nfsmw_nativo_prueba_oclusion_siempre)) {
      clave.profundidad |= 0x7 << 4;
    }
    clave.rasterizado = (modo_sc & 0x7) | (reinicio ? 0x8 : 0) | (con_sesgo ? 0x10 : 0);
    VkPipeline pipeline = VK_NULL_HANDLE;
    NFSMW_SUB(11, pipeline = PipelineDe(ClaveDeBusqueda(clave), *entrada, p));
    if (pipeline == VK_NULL_HANDLE) {
      return false;
    }
#if REX_PLATFORM_SWITCH
    if (nvk_precarga_app_ && pipeline != pipeline_enlazado_ && vk_switch_precargar_pipeline) {
      vk_switch_precargar_pipeline(pipeline);
    }
#endif

    Etapa(5, marca);
    VkRect2D tijera_final = tijera;
    if (const uint32_t categoria_tijera = tijera_prueba_; categoria_tijera != 0) {
      const uint32_t categoria = CategoriaDeDestino(pitch, claves);
      static constexpr uint32_t kCategoriaDe[5] = {0, kGpuSombras, kGpuEscena, kGpu320,
                                                   kGpuEscenaSinProfundidad};
      if (categoria_tijera <= 4 && categoria == kCategoriaDe[categoria_tijera]) {
        tijera_final.extent = {1, 1};
      }
    }
    if (area_util_) {
      const uint32_t hasta = uint32_t(std::max(0, tijera.offset.y + int32_t(tijera.extent.height)));
      const uint32_t redondeado = (hasta + 63u) & ~63u;
      uint32_t& apuntado = AltoUtilDe(pitch);
      if (redondeado > apuntado) {
        apuntado = redondeado;
      }
    }
    const float mezcla_constante[4] = {Flotante(r[gr::XE_GPU_REG_RB_BLEND_RED]),
                                       Flotante(r[gr::XE_GPU_REG_RB_BLEND_GREEN]),
                                       Flotante(r[gr::XE_GPU_REG_RB_BLEND_BLUE]),
                                       Flotante(r[gr::XE_GPU_REG_RB_BLEND_ALPHA])};
    const uint32_t stencil_frente = r[gr::XE_GPU_REG_RB_STENCILREFMASK];
    const uint32_t stencil_dorso = ((control_profundidad >> 7) & 0x1)
                                       ? r[gr::XE_GPU_REG_RB_STENCILREFMASK_BF]
                                       : stencil_frente;
    bool opaco_en_todos = true;
    for (uint32_t i = 0; i < 4 && opaco_en_todos; ++i) {
      const uint32_t mascara_i = (mascaras >> (i * 4)) & 0xF;
      if (!mascara_i) {
        continue;
      }
      const uint32_t m = clave.mezcla[i];
      const bool color_directo = (m & 0x1F) == 1 && ((m >> 8) & 0x1F) == 0 && ((m >> 5) & 0x7) == 0;
      const bool alfa_directo =
          ((m >> 16) & 0x1F) == 1 && ((m >> 24) & 0x1F) == 0 && ((m >> 21) & 0x7) == 0;
      const bool mezcla_encendida =
          (((mascara_i & 0x7) != 0) && !color_directo) || (((mascara_i & 0x8) != 0) && !alfa_directo);
      if (mezcla_encendida) {
        opaco_en_todos = false;
      }
    }
    const bool prueba_z_dibujo = ((control_profundidad >> 1) & 0x1) != 0;
    const bool escribe_z_dibujo = prueba_z_dibujo && ((control_profundidad >> 2) & 0x1) != 0 &&
                                  claves[4] != 0;
    bool es_cielo = false;
    if (ps && ps->shader && ps->shader->huella == kHuellaCielo && mascaras) {
      ++cielo_vistos_;
      const bool estencil = (control_profundidad & 0x1) != 0;
      const bool en_la_escena = CategoriaDeDestino(pitch, claves) == kGpuEscena;
      const uint32_t indices_dibujo =
          uint32_t(indices_de_16 ? indices16_.size() : indices_.size());
      const bool geometria_de_domo = indices_dibujo == kIndicesDomoCielo;
      const bool primero_del_pase = dibujos_en_pase_ == 0;
      const bool es_el_domo = en_la_escena && opaco_en_todos && prueba_z_dibujo &&
                              !escribe_z_dibujo && !estencil && !(ps->salidas & 0x10) &&
                              !oclusion_abierta_ && geometria_de_domo && primero_del_pase;
      if (es_el_domo) {
        ++cielo_candidatos_;
        if (++cielo_guardia_en_fotograma_ > 1 && cielo_guardia_ != kCieloDescartado) {
          cielo_guardia_ = kCieloDescartado;
          REXLOG_WARN("[nativo] C6 cielo: la guardia ve {} domos en el MISMO fotograma; no se aplaza "
                      "nada en toda la sesion (es el fallo de la 137). La imagen queda intacta",
                      cielo_guardia_en_fotograma_);
        }
      }
      es_cielo = cielo_aplazado_ && es_el_domo && cielo_guardia_ == kCieloAplazando;
      if (!es_cielo && cielo_aplazado_) {
        ++cielo_no_aplazables_;
      }
    }
    if (cielo_pendiente_) {
      if (es_cielo) {
        ++cielo_dos_en_pase_;
        EmitirCieloAplazado(cmd, kCieloPorOtroCielo);
      } else if (!(opaco_en_todos && escribe_z_dibujo)) {
        EmitirCieloAplazado(cmd, opaco_en_todos ? kCieloPorSinZ : kCieloPorMezcla);
      }
    }
    if (es_cielo && lee_reflejo) {
      nfsmw::reflejo_demanda::AnotarVisible(false);
    }
    if (es_cielo) {
      CieloAplazado& c = cielo_;
      c.pipeline = pipeline;
      c.bufer = subida_;
      c.usa_ubo = usar_ubo_;
      c.push[0] = subida_direccion_ + constantes_vs_offset_;
      c.push[1] = subida_direccion_ + constantes_ps_offset_;
      c.push[2] = subida_direccion_ + offset_compartidas;
      c.offsets_ubo = usar_ubo_ ? std::array<uint32_t, 3>{uint32_t(constantes_vs_offset_),
                                                          uint32_t(constantes_ps_offset_),
                                                          uint32_t(offset_compartidas)}
                                : std::array<uint32_t, 3>{0, 0, 0};
      c.ranura_ubo = ranura_actual_;
      c.viewport = viewport;
      c.tijera = tijera_final;
      std::memcpy(c.mezcla, mezcla_constante, sizeof(c.mezcla));
      std::memcpy(c.sesgo, sesgo, sizeof(c.sesgo));
      c.con_estencil = claves[4] != 0;
      c.stencil[0] = stencil_frente;
      c.stencil[1] = stencil_dorso;
      c.n_enlaces = uint32_t(entrada->enlaces.size());
      c.offsets_vertices = offsets_vertices;
      c.con_indices = con_indices;
      c.indices_de_16 = indices_de_16;
      c.indices = uint32_t(indices_de_16 ? indices16_.size() : indices_.size());
      c.primer_indice = uint32_t(offset_indices / (indices_de_16 ? 2 : 4));
      c.vmin = vmin;
      c.cuenta = cuenta;
      c.ps_mas_uno = ps ? ps->numero + 1 : 0;
      c.categoria = CategoriaDeDestino(pitch, claves);
      c.dibujos_al_aplazar = dibujos_en_pase_;
      c.eds_modo = eds_modo_;
      if (eds_modo_) {
        EstadoEdsDe(clave, c.eds, eds_modo_);
      }
      cielo_pendiente_ = true;
      ++cielo_aplazados_;
      ++dibujos_por_categoria_[c.categoria];
      triangulos_por_categoria_[c.categoria] += (con_indices ? c.indices : cuenta) / 3;
      Etapa(6, marca);
      ++dibujados_;
      dibujados_cronometrados_ += cronometrar_ ? 1 : 0;
      return true;
    }
    if (pipeline != pipeline_enlazado_) {
      if (contar_cambios_pipeline_) {
        ContarCambioPipeline(clave, pipeline_enlazado_ == VK_NULL_HANDLE);
      }
      NFSMW_SUB(0, dfn_.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline));
      pipeline_enlazado_ = pipeline;
    }
    if (eds_modo_ && !FijarEstadoDinamico(cmd, clave)) {
      NFSMW_SUB(11, pipeline = PipelineDe(ClaveDeBusqueda(clave), *entrada, p));
      if (pipeline == VK_NULL_HANDLE) {
        return false;
      }
      NFSMW_SUB(0, dfn_.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline));
      pipeline_enlazado_ = pipeline;
      clave_enlazada_valida_ = false;
    }
    if (!sets_enlazados_) {
      NFSMW_SUB(1, dfn_.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_pipeline_, 0, 4,
                                                sets_.data(), 0, nullptr));
      sets_enlazados_ = true;
    }
    const bool grabado = estado_grabado_;
    if (!usar_ubo_) {
      const uint64_t push[3] = {subida_direccion_ + constantes_vs_offset_,
                                subida_direccion_ + constantes_ps_offset_,
                                subida_direccion_ + offset_compartidas};
      if (!grabado || std::memcmp(push, push_grabado_, sizeof(push)) != 0) {
        dfn_.vkCmdPushConstants(cmd, layout_pipeline_,
                                VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0,
                                sizeof(push), push);
        std::memcpy(push_grabado_, push, sizeof(push));
      }
    }
    {
      const std::array<uint32_t, 3> offsets_ubo =
          usar_ubo_ ? std::array<uint32_t, 3>{uint32_t(constantes_vs_offset_), uint32_t(constantes_ps_offset_),
                                              uint32_t(offset_compartidas)}
                    : std::array<uint32_t, 3>{0, 0, 0};
      ++set4_dibujos_;
      if (!ubo_enlazado_ || ranura_ubo_enlazada_ != ranura_actual_ || offsets_ubo != offsets_ubo_enlazados_) {
        if (!ubo_enlazado_ || ranura_ubo_enlazada_ != ranura_actual_) {
          ++set4_primeros_;
        } else {
          ++set4_cambios_[(offsets_ubo[0] != offsets_ubo_enlazados_[0] ? 1u : 0u) |
                          (offsets_ubo[1] != offsets_ubo_enlazados_[1] ? 2u : 0u) |
                          (offsets_ubo[2] != offsets_ubo_enlazados_[2] ? 4u : 0u)];
        }
        NFSMW_SUB(2, dfn_.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_pipeline_, 4, 1,
                                                  &sets_ubo_[ranura_actual_], 3, offsets_ubo.data()));
        offsets_ubo_enlazados_ = offsets_ubo;
        ranura_ubo_enlazada_ = ranura_actual_;
        ubo_enlazado_ = true;
      }
    }
    if (!grabado || std::memcmp(&viewport, &viewport_grabado_, sizeof(viewport)) != 0) {
      NFSMW_SUB(3, dfn_.vkCmdSetViewport(cmd, 0, 1, &viewport));
      viewport_grabado_ = viewport;
    }
    if (!grabado || std::memcmp(&tijera_final, &tijera_grabada_, sizeof(tijera_final)) != 0) {
      NFSMW_SUB(4, dfn_.vkCmdSetScissor(cmd, 0, 1, &tijera_final));
      tijera_grabada_ = tijera_final;
    }
    if (!grabado ||
        std::memcmp(mezcla_constante, mezcla_grabada_, sizeof(mezcla_constante)) != 0) {
      NFSMW_SUB(5, dfn_.vkCmdSetBlendConstants(cmd, mezcla_constante));
      std::memcpy(mezcla_grabada_, mezcla_constante, sizeof(mezcla_constante));
    }
    if (!grabado || std::memcmp(sesgo, sesgo_grabado_, sizeof(sesgo)) != 0) {
      NFSMW_SUB(6, dfn_.vkCmdSetDepthBias(cmd, sesgo[0], 0.0f, sesgo[1]));
      std::memcpy(sesgo_grabado_, sesgo, sizeof(sesgo));
    }
    if (!grabado) {
      stencil_grabado_valido_ = false;
      tipo_indices_grabado_ = VK_INDEX_TYPE_MAX_ENUM;
    }
    if (claves[4]) {
      const uint32_t frente = stencil_frente;
      const uint32_t dorso = stencil_dorso;
      if (!stencil_grabado_valido_ || frente != stencil_grabado_[0] ||
          dorso != stencil_grabado_[1]) {
        NFSMW_SUB(7, {
          dfn_.vkCmdSetStencilReference(cmd, VK_STENCIL_FACE_FRONT_BIT, frente & 0xFF);
          dfn_.vkCmdSetStencilReference(cmd, VK_STENCIL_FACE_BACK_BIT, dorso & 0xFF);
          dfn_.vkCmdSetStencilCompareMask(cmd, VK_STENCIL_FACE_FRONT_BIT, (frente >> 8) & 0xFF);
          dfn_.vkCmdSetStencilCompareMask(cmd, VK_STENCIL_FACE_BACK_BIT, (dorso >> 8) & 0xFF);
          dfn_.vkCmdSetStencilWriteMask(cmd, VK_STENCIL_FACE_FRONT_BIT, (frente >> 16) & 0xFF);
          dfn_.vkCmdSetStencilWriteMask(cmd, VK_STENCIL_FACE_BACK_BIT, (dorso >> 16) & 0xFF);
        });
        stencil_grabado_[0] = frente;
        stencil_grabado_[1] = dorso;
        stencil_grabado_valido_ = true;
      }
    }
    estado_grabado_ = true;
    bool base_cero = false;
    uint32_t primer_vertice = 0;
    if (vertices_base_cero_ && entrada->enlaces.size() == 1) {
      const VkDeviceSize zancada = entrada->enlaces[0].zancada;
      if (offsets_vertices[0] % zancada == 0) {
        base_cero = ComprobarBaseCero(offsets_vertices[0], zancada, origenes[0].bytes, vmin, primer_vertice);
      } else {
        ++base_cero_desalineados_;
      }
    } else if (entrada->enlaces.size() > 1) {
      ++base_cero_varios_enlaces_;
    }
    if (!entrada->enlaces.empty()) {
      if (bufers_vertices_[0] != subida_) {
        bufers_vertices_.fill(subida_);
        enlaces_grabados_ = 0;
      }
      static constexpr VkDeviceSize kEnlaceEnCero = 0;
      const VkDeviceSize* a_enlazar = base_cero ? &kEnlaceEnCero : offsets_vertices.data();
      const uint32_t n_enlaces = uint32_t(entrada->enlaces.size());
      bool igual = n_enlaces == enlaces_grabados_;
      for (uint32_t i = 0; igual && i < n_enlaces; ++i) {
        igual = a_enlazar[i] == offsets_grabados_[i];
      }
      if (!igual) {
        NFSMW_SUB(8, dfn_.vkCmdBindVertexBuffers(cmd, 0, n_enlaces, bufers_vertices_.data(), a_enlazar));
        ++base_cero_enlaces_grabados_;
        enlaces_grabados_ = n_enlaces;
        for (uint32_t i = 0; i < n_enlaces; ++i) {
          offsets_grabados_[i] = a_enlazar[i];
        }
      } else {
        ++enlaces_ahorrados_;
      }
      ++base_cero_total_;
      base_cero_dibujos_ += base_cero ? 1 : 0;
    }
    if (oclusion_abierta_ && consulta_oclusion_ == UINT32_MAX) {
      NFSMW_SUB(13, consulta_oclusion_ = contexto_->EmpezarConsultaOclusion());
    }
    if (oclusion_abierta_ && pitch >= 640 && avisos_oclusion_dibujo_ < 16 &&
        (avisos_oclusion_dibujo_ < 12 ||
         std::chrono::steady_clock::now() - ultimo_aviso_oclusion_dibujo_ >= std::chrono::seconds(2))) {
      ++avisos_oclusion_dibujo_;
      ultimo_aviso_oclusion_dibujo_ = std::chrono::steady_clock::now();
      REXLOG_INFO("[nativo] C2 oclusion dibujo {}: consulta del host {}: VS n{} PS n{} tipo {} cuenta {} pitch {} "
                  "mascaras {:08X} profundidad {:08X} (escribe {}, prueba {}, funcion z {}) viewport {:.1f},{:.1f} "
                  "{:.1f}x{:.1f} z {:.3f}-{:.3f} tijera {},{} {}x{} con indices {}",
                  avisos_oclusion_dibujo_, consulta_oclusion_ == UINT32_MAX ? -1 : int64_t(consulta_oclusion_),
                  p.vs->numero, ps ? int(ps->numero) : -1, tipo, cuenta, pitch, mascaras, control_profundidad,
                  (control_profundidad >> 2) & 0x1, (control_profundidad >> 1) & 0x1, (control_profundidad >> 4) & 0x7,
                  viewport.x, viewport.y, viewport.width, viewport.height, viewport.minDepth, viewport.maxDepth,
                  tijera.offset.x, tijera.offset.y, tijera.extent.width, tijera.extent.height, con_indices);
      std::string posiciones;
      for (const AtributoVertices& a : entrada->atributos) {
        if (a.ubicacion != 0) {
          continue;
        }
        const Origen& origen = origenes[a.enlace];
        const uint32_t zancada = entrada->enlaces[a.enlace].zancada;
        for (uint32_t v = 0; v < std::min<uint32_t>(cuenta, 4); ++v) {
          const uint64_t desde = uint64_t(v) * zancada + a.offset;
          if (desde + 16 > origen.bytes) {
            break;
          }
          posiciones += " (";
          for (uint32_t k = 0; k < 4; ++k) {
            uint32_t palabra;
            std::memcpy(&palabra, origen.datos + desde + k * 4, 4);
            posiciones += fmt::format("{}{:.7g}", k ? "," : "", Flotante(xenos::GpuSwap(palabra, origen.orden)));
          }
          posiciones += ")";
        }
        posiciones += fmt::format(" formato {} zancada {}", int(a.formato), zancada);
        break;
      }
      std::string constantes;
      for (uint32_t k = 0; k < 7; ++k) {
        constantes += fmt::format(" c{}=(", k);
        for (uint32_t c = 0; c < 4; ++c) {
          constantes += fmt::format("{}{:.7g}", c ? "," : "", Flotante(r[kRegConstantesVs + k * 4 + c]));
        }
        constantes += ")";
      }
      REXLOG_INFO("[nativo] C2 oclusion dibujo {} (geometria): VTE {:08X} CLIP {:08X} sc {:08X} RB_DEPTH_INFO {:08X} "
                  "pase {}x{} ndc ({:.5g},{:.5g},{:.5g},{:.5g}) funcion z del pipeline {} vmin {}; posiciones{}; "
                  "constantes VS{}",
                  avisos_oclusion_dibujo_, vte, r[gr::XE_GPU_REG_PA_CL_CLIP_CNTL], modo_sc,
                  r[gr::XE_GPU_REG_RB_DEPTH_INFO], pase_ancho_, pase_alto_, ndc[0], ndc[1], ndc[2], ndc[3],
                  (clave.profundidad >> 4) & 0x7, vmin, posiciones, constantes);
    }
    {
      const uint32_t categoria = CategoriaDeDestino(pitch, claves);
      const uint32_t vertices_dibujo = con_indices ? uint32_t(indices_de_16 ? indices16_.size() : indices_.size())
                                                   : cuenta;
      ++dibujos_por_categoria_[categoria];
      triangulos_por_categoria_[categoria] += vertices_dibujo / 3;
    }
    const uint32_t consulta_dibujo =
        !diag_estadisticas_dibujo_
            ? UINT32_MAX
            : contexto_->EmpezarEstadisticasDibujo(
                  ps ? ps->numero + 1 : 0,
                  CategoriaDeDestino(pitch, claves));
    uint32_t consulta_visibilidad = UINT32_MAX;
    if (lee_reflejo) {
      if (!oclusion_abierta_ && consulta_oclusion_ == UINT32_MAX) {
        consulta_visibilidad = contexto_->EmpezarConsultaVisibilidad(false);
      }
      if (consulta_visibilidad == UINT32_MAX) {
        nfsmw::reflejo_demanda::AnotarVisible(false);
      }
    } else if (testigo_pendiente_ && ps && ps->shader && ps->shader->huella == kHuellaComposicion &&
               !oclusion_abierta_ && consulta_oclusion_ == UINT32_MAX) {
      consulta_visibilidad = contexto_->EmpezarConsultaVisibilidad(true);
      if (consulta_visibilidad != UINT32_MAX) {
        testigo_pendiente_ = false;
        testigo_siguiente_ =
            fotograma_ + (nfsmw::reflejo_demanda::VisibilidadComprobada() ? kTestigoCada : uint64_t(2));
      }
    }
    if (con_indices) {
      const VkIndexType tipo_indices = indices_de_16 ? VK_INDEX_TYPE_UINT16 : VK_INDEX_TYPE_UINT32;
      if (tipo_indices != tipo_indices_grabado_) {
        NFSMW_SUB(9, dfn_.vkCmdBindIndexBuffer(cmd, subida_, 0, tipo_indices));
        tipo_indices_grabado_ = tipo_indices;
      }
      const int32_t desplazamiento_vertices =
          base_cero ? int32_t(int64_t(primer_vertice) - int64_t(vmin)) : -int32_t(vmin);
      NFSMW_SUB(10, dfn_.vkCmdDrawIndexed(cmd, uint32_t(indices_de_16 ? indices16_.size() : indices_.size()),
                                          1, uint32_t(offset_indices / (indices_de_16 ? 2 : 4)),
                                          desplazamiento_vertices, 0));
    } else {
      NFSMW_SUB(10, dfn_.vkCmdDraw(cmd, cuenta, 1, base_cero ? primer_vertice : 0, 0));
    }
    if (consulta_visibilidad != UINT32_MAX) {
      contexto_->TerminarConsultaVisibilidad(consulta_visibilidad);
    }
    if (consulta_dibujo != UINT32_MAX) {
      contexto_->TerminarEstadisticasDibujo(consulta_dibujo);
    }
    Etapa(6, marca);
    if (cronometrar_) {
      ++sub_muestras_;
      InformeSubetapas();
    }
    ++dibujados_;
    ++dibujos_en_pase_;
    dibujados_cronometrados_ += cronometrar_ ? 1 : 0;
    return true;
  }

  void EmitirCieloAplazado(VkCommandBuffer cmd, uint32_t motivo) {
    if (!cielo_pendiente_ || cmd == VK_NULL_HANDLE) {
      return;
    }
    cielo_pendiente_ = false;
    const CieloAplazado& c = cielo_;
    ++cielo_emitidos_[motivo < kCieloMotivos ? motivo : kCieloMotivos - 1];
    const uint64_t posicion = dibujos_en_pase_ - c.dibujos_al_aplazar;
    cielo_posicion_suma_ += posicion;
    cielo_posicion_max_ = std::max(cielo_posicion_max_, posicion);
    dfn_.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, c.pipeline);
    pipeline_enlazado_ = c.pipeline;
    if (c.eds_modo) {
      EmitirEstadoDinamico(cmd, c.eds, true, c.eds_modo);
    }
    eds_valido_ = false;
    clave_enlazada_valida_ = false;
    if (!sets_enlazados_) {
      dfn_.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_pipeline_, 0, 4,
                                   sets_.data(), 0, nullptr);
      sets_enlazados_ = true;
    }
    if (!c.usa_ubo) {
      dfn_.vkCmdPushConstants(cmd, layout_pipeline_,
                              VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0,
                              sizeof(c.push), c.push);
    }
    dfn_.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_pipeline_, 4, 1,
                                 &sets_ubo_[c.ranura_ubo], 3, c.offsets_ubo.data());
    dfn_.vkCmdSetViewport(cmd, 0, 1, &c.viewport);
    dfn_.vkCmdSetScissor(cmd, 0, 1, &c.tijera);
    dfn_.vkCmdSetBlendConstants(cmd, c.mezcla);
    dfn_.vkCmdSetDepthBias(cmd, c.sesgo[0], 0.0f, c.sesgo[1]);
    if (c.con_estencil) {
      dfn_.vkCmdSetStencilReference(cmd, VK_STENCIL_FACE_FRONT_BIT, c.stencil[0] & 0xFF);
      dfn_.vkCmdSetStencilReference(cmd, VK_STENCIL_FACE_BACK_BIT, c.stencil[1] & 0xFF);
      dfn_.vkCmdSetStencilCompareMask(cmd, VK_STENCIL_FACE_FRONT_BIT, (c.stencil[0] >> 8) & 0xFF);
      dfn_.vkCmdSetStencilCompareMask(cmd, VK_STENCIL_FACE_BACK_BIT, (c.stencil[1] >> 8) & 0xFF);
      dfn_.vkCmdSetStencilWriteMask(cmd, VK_STENCIL_FACE_FRONT_BIT, (c.stencil[0] >> 16) & 0xFF);
      dfn_.vkCmdSetStencilWriteMask(cmd, VK_STENCIL_FACE_BACK_BIT, (c.stencil[1] >> 16) & 0xFF);
    }
    if (c.n_enlaces) {
      std::array<VkBuffer, 16> bufers{};
      bufers.fill(c.bufer);
      dfn_.vkCmdBindVertexBuffers(cmd, 0, c.n_enlaces, bufers.data(), c.offsets_vertices.data());
    }
    const uint32_t consulta = !diag_estadisticas_dibujo_
                                  ? UINT32_MAX
                                  : contexto_->EmpezarEstadisticasDibujo(c.ps_mas_uno, c.categoria);
    if (c.con_indices) {
      const VkIndexType tipo = c.indices_de_16 ? VK_INDEX_TYPE_UINT16 : VK_INDEX_TYPE_UINT32;
      dfn_.vkCmdBindIndexBuffer(cmd, c.bufer, 0, tipo);
      dfn_.vkCmdDrawIndexed(cmd, c.indices, 1, c.primer_indice, -int32_t(c.vmin), 0);
    } else {
      dfn_.vkCmdDraw(cmd, c.cuenta, 1, 0, 0);
    }
    if (consulta != UINT32_MAX) {
      contexto_->TerminarEstadisticasDibujo(consulta);
    }
    ++dibujos_en_pase_;
    estado_grabado_ = false;
    ubo_enlazado_ = false;
    enlaces_grabados_ = 0;
    stencil_grabado_valido_ = false;
    tipo_indices_grabado_ = VK_INDEX_TYPE_MAX_ENUM;
  }

  void InformeSubetapas() {
    const auto ahora = std::chrono::steady_clock::now();
    if (ahora < sub_siguiente_) {
      return;
    }
    const bool primera = sub_siguiente_ == std::chrono::steady_clock::time_point{};
    sub_siguiente_ = ahora + std::chrono::seconds(10);
    if (primera || !sub_muestras_) {
      sub_ns_.fill(0);
      sub_n_.fill(0);
      sub_muestras_ = 0;
      return;
    }
    static constexpr const char* kNombres[19] = {
        "BindPipeline", "sets 0-3", "set 4 (UBO)", "Viewport", "Scissor", "BlendConstants", "DepthBias",
        "Stencil (6)", "BindVertexBuffers", "BindIndexBuffer", "Draw", "PipelineDe", "compartidas",
        "oclusion", "samplers (etapa texturas)",
        "etapa indices: destinos y descartes", "etapa indices: desplazamiento de profundidad",
        "etapa indices: indices", "etapa indices: vertices y diagnostico"};
    std::string linea;
    double total = 0.0;
    for (size_t k = 0; k < 19; ++k) {
      if (!sub_n_[k]) {
        continue;
      }
      const double por_dibujo = double(sub_ns_[k]) / 1e3 / double(sub_muestras_);
      total += por_dibujo;
      linea += fmt::format(" | {} {:.2f} us/dibujo ({:.2f} us x {:.2f} por dibujo)", kNombres[k], por_dibujo,
                           double(sub_ns_[k]) / 1e3 / double(sub_n_[k]),
                           double(sub_n_[k]) / double(sub_muestras_));
    }
    NFSMW_INFORME_ANILLO("[nativo] C6 subetapas ({} dibujos cronometrados; suma {:.2f} us por dibujo){}", sub_muestras_,
                total, linea);
    sub_ns_.fill(0);
    sub_n_.fill(0);
    sub_muestras_ = 0;
  }

  bool ComprobarBaseCero(VkDeviceSize offset, VkDeviceSize zancada, uint64_t bytes, uint32_t vmin,
                         uint32_t& primer_vertice) {
    const VkDeviceSize primero = offset / zancada;
    if (primero > VkDeviceSize(INT32_MAX)) {
      return false;
    }
    const uint64_t n = ++base_cero_comprobados_;
    if (n <= kBaseCeroAComprobar || (n & 4095) == 0) {
      const int64_t desplazamiento = int64_t(primero) - int64_t(vmin);
      const bool bien = primero * zancada == offset &&
                        (desplazamiento + int64_t(vmin)) * int64_t(zancada) == int64_t(offset) &&
                        desplazamiento >= int64_t(INT32_MIN) && desplazamiento <= int64_t(INT32_MAX) &&
                        offset + bytes <= kTamanoSubida && offset + bytes <= subida_tamano_real_;
      if (!bien) {
        vertices_base_cero_apagado_ = true;
        vertices_base_cero_ = false;
        REXLOG_ERROR("[nativo] C6 vertices base cero: DIFERENCIA (offset {} zancada {} bytes {} vmin {} primero {}): "
                     "este dibujo y los demas de la sesion enlazan como siempre",
                     offset, zancada, bytes, vmin, primero);
        return false;
      }
      if (n == kBaseCeroAComprobar) {
        NFSMW_INFORME_ANILLO("[nativo] C6 vertices base cero: {} dibujos comprobados, 0 diferencias; sigue comprobando 1 de "
                    "cada 4096", n);
      }
    }
    primer_vertice = uint32_t(primero);
    return true;
  }

  void ControlSet4() {
    bool pedido = REXCVAR_GET(nfsmw_nativo_set4_diferencias);
    const int32_t alternar = REXCVAR_GET(nfsmw_nativo_set4_diferencias_alternar_s);
    if (alternar > 0) {
      const auto segundos = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() -
                                                                             set4_inicio_alternancia_)
                                .count();
      pedido = (segundos / alternar) % 2 == 1;
    }
#if REX_PLATFORM_SWITCH
    NvkSwitchSet4* const nvk = &nvk_switch_set4;
    const bool con_parche = nvk != nullptr && nvk->version == 1;
#else
    const bool con_parche = false;
#endif
    if (pedido != set4_pedido_ || !set4_pedido_anotado_) {
      set4_pedido_ = pedido;
      set4_pedido_anotado_ = true;
      REXLOG_INFO("[nativo] C6 set 4 por diferencias (build 184): {} (fotograma {}){}",
                  pedido ? "pedido a NVK" : "NO pedido: NVK enlaza el conjunto entero", fotograma_,
                  con_parche ? "" : "; este NVK no tiene parche_nvk_set4 (Mesa anterior o PC): enlaza como siempre");
    }
#if REX_PLATFORM_SWITCH
    if (con_parche) {
      __atomic_store_n(&nvk->pedido, pedido ? 1 : 0, __ATOMIC_RELAXED);
      if (!set4_diferencia_avisada_ && __atomic_load_n(&nvk->apagado, __ATOMIC_RELAXED) != 0) {
        set4_diferencia_avisada_ = true;
        REXLOG_ERROR("[nativo] C6 set 4 por diferencias: DIFERENCIA vista por la guardia de NVK ({} cbufs mal "
                     "enlazados, cada uno arreglado en su dibujo; detalle en rex_stderr.log). Apagado para el resto "
                     "de la sesion: NVK enlaza el conjunto entero, como siempre",
                     __atomic_load_n(&nvk->total.diferencias, __ATOMIC_RELAXED));
      }
    }
#endif
  }

  void ControlDibujoNvk() {
#if REX_PLATFORM_SWITCH
    NvkSwitchDibujo* const nvk = &nvk_switch_dibujo;
    if (nvk == nullptr || nvk->version != 1) {
      nvk_precarga_app_ = false;
      if (!nvk_dibujo_anotado_) {
        nvk_dibujo_anotado_ = true;
        REXLOG_INFO("[nativo] C6 NVK por dibujo (build 186): este NVK no tiene el contrato nvk_switch_dibujo (Mesa "
                    "anterior): sin medida ni mejoras");
      }
      return;
    }
    int32_t medir = std::max<int32_t>(0, REXCVAR_GET(nfsmw_nativo_nvk_medir));
    if (medir > 0) {
      medir = int32_t(std::bit_floor(uint32_t(medir)));
    }
    bool mejoras = true;
    const int32_t alternar = REXCVAR_GET(nfsmw_nativo_nvk_alternar_s);
    if (alternar > 0) {
      const auto segundos =
          std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - nvk_dibujo_inicio_)
              .count();
      mejoras = (segundos / alternar) % 2 == 1;
    }
    const int32_t pedidos[5] = {mejoras && REXCVAR_GET(nfsmw_nativo_nvk_emision) ? 1 : 0,
                                mejoras && REXCVAR_GET(nfsmw_nativo_nvk_cbufs) ? 1 : 0,
                                mejoras && REXCVAR_GET(nfsmw_nativo_nvk_dinamico) ? 1 : 0,
                                0,
                                mejoras && REXCVAR_GET(nfsmw_nativo_nvk_precarga) ? 1 : 0};
    __atomic_store_n(&nvk->medir, medir, __ATOMIC_RELAXED);
    __atomic_store_n(&nvk->medir_fallos, REXCVAR_GET(nfsmw_nativo_nvk_medir_fallos) ? 1 : 0, __ATOMIC_RELAXED);
    for (size_t m = 0; m < 5; ++m) {
      __atomic_store_n(&nvk->mejoras[m].pedido, pedidos[m], __ATOMIC_RELAXED);
    }
    nvk_precarga_app_ = pedidos[4] != 0;
    if (!nvk_dibujo_anotado_ || mejoras != nvk_mejoras_pedidas_) {
      nvk_dibujo_anotado_ = true;
      nvk_mejoras_pedidas_ = mejoras;
      REXLOG_INFO("[nativo] C6 NVK por dibujo (build 186): mejoras {} (emision {}, cbufs {}, dinamico {}, precarga {}); "
                  "medida 1 de cada {} llamadas{}; entorno NVK_SWITCH_DIBUJO {} (fotograma {})",
                  mejoras ? "pedidas" : "NO pedidas", pedidos[0], pedidos[1], pedidos[2], pedidos[4], medir,
                  REXCVAR_GET(nfsmw_nativo_nvk_medir_fallos) ? " con los fallos de cache aparte" : "",
                  __atomic_load_n(&nvk->entorno, __ATOMIC_RELAXED), fotograma_);
    }
    static constexpr const char* kNombres[5] = {"emision", "cbufs", "dinamico", "set 4 rapido", "precarga"};
    for (size_t m = 0; m < 5; ++m) {
      if (!nvk_apagado_avisado_[m] && __atomic_load_n(&nvk->mejoras[m].apagado, __ATOMIC_RELAXED) != 0) {
        nvk_apagado_avisado_[m] = true;
        REXLOG_ERROR("[nativo] C6 NVK por dibujo: DIFERENCIA vista por la guardia de «{}» ({} comprobaciones "
                     "distintas; detalle en rex_stderr.log). Apagada para el resto de la sesion: NVK lo hace como "
                     "siempre",
                     kNombres[m], __atomic_load_n(&nvk->mejoras[m].diferencias, __ATOMIC_RELAXED));
      }
    }
#endif
  }

  void InformeDibujoNvk() {
#if REX_PLATFORM_SWITCH
    const auto ahora = std::chrono::steady_clock::now();
    if (ahora - nvk_informe_ < std::chrono::seconds(10)) {
      return;
    }
    const bool primera = nvk_informe_ == std::chrono::steady_clock::time_point{};
    nvk_informe_ = ahora;
    NvkSwitchDibujo* const nvk = &nvk_switch_dibujo;
    if (nvk == nullptr || nvk->version != 1) {
      return;
    }
    uint64_t veces[16], ticks[16], cuentas[13], mejoras[5][4];
    for (size_t i = 0; i < 16; ++i) {
      const uint64_t v = __atomic_load_n(&nvk->partes[i].veces, __ATOMIC_RELAXED);
      const uint64_t t = __atomic_load_n(&nvk->partes[i].ticks, __ATOMIC_RELAXED);
      veces[i] = v - nvk_partes_previas_[i][0];
      ticks[i] = t - nvk_partes_previas_[i][1];
      nvk_partes_previas_[i][0] = v;
      nvk_partes_previas_[i][1] = t;
    }
    for (size_t i = 0; i < 13; ++i) {
      const uint64_t c = __atomic_load_n(&nvk->cuentas[i], __ATOMIC_RELAXED);
      cuentas[i] = c - nvk_cuentas_previas_[i];
      nvk_cuentas_previas_[i] = c;
    }
    for (size_t m = 0; m < 5; ++m) {
      const uint64_t c[4] = {__atomic_load_n(&nvk->mejoras[m].usos, __ATOMIC_RELAXED),
                             __atomic_load_n(&nvk->mejoras[m].validadas, __ATOMIC_RELAXED),
                             __atomic_load_n(&nvk->mejoras[m].diferencias, __ATOMIC_RELAXED),
                             __atomic_load_n(&nvk->mejoras[m].sin_comprobar, __ATOMIC_RELAXED)};
      for (size_t k = 0; k < 4; ++k) {
        mejoras[m][k] = c[k] - nvk_mejoras_previas_[m][k];
        nvk_mejoras_previas_[m][k] = c[k];
      }
    }
    if (primera) {
      return;
    }
    const uint64_t tps = __atomic_load_n(&nvk->ticks_por_segundo, __ATOMIC_RELAXED);
    const double us_tick = tps ? 1e6 / double(tps) : 0.0;
    const uint64_t dibujos = cuentas[0];
    const auto parte = [&](size_t i) {
      return fmt::format("{:.2f} [{:.2f}]", veces[i] ? double(ticks[i]) * us_tick / double(veces[i]) : 0.0,
                         dibujos ? double(ticks[i]) * us_tick / double(dibujos) : 0.0);
    };
    const auto por_dibujo = [&](size_t i) { return dibujos ? double(cuentas[i]) / double(dibujos) : 0.0; };
    if (dibujos) {
      NFSMW_INFORME_ANILLO(
          "[nativo] C6 NVK por partes (build 186; us por llamada medida [us por dibujo medido]; {} dibujos medidos): "
          "dibujo entero {} | push desc {} | dinamico {} | toque shaders {} | shaders {} | cbufs {} | emitir {} | "
          "BindPipeline: shaders {} toque {} copia del estado {} | sets {} (raiz {} ensuciar {}) | tabla raiz {} | "
          "trozo nuevo {} | BindVertexBuffers {}",
          dibujos, parte(0), parte(1), parte(2), parte(3), parte(4), parte(5), parte(6), parte(7), parte(8),
          parte(9), parte(10), parte(11), parte(12), parte(13), parte(14), parte(15));
      NFSMW_INFORME_ANILLO(
          "[nativo] C6 NVK por dibujo medido: {:.1f} dwords; {:.2f} con estado dinamico sucio ({:.1f} bits); {:.2f} con "
          "shaders sucios; {:.2f} cbufs reenlazados | pipelines: {} enlaces medidos, {:.1f} % copias que no cambiaron "
          "nada, {:.2f} bits nuevos por enlace | {} subidas a la tabla raiz ({:.1f} palabras cada una), {} trozos nuevos",
          por_dibujo(1), por_dibujo(2), cuentas[2] ? double(cuentas[3]) / double(cuentas[2]) : 0.0, por_dibujo(4),
          por_dibujo(5), cuentas[6], cuentas[6] ? 100.0 * double(cuentas[7]) / double(cuentas[6]) : 0.0,
          cuentas[6] ? double(cuentas[8]) / double(cuentas[6]) : 0.0, cuentas[10],
          cuentas[10] ? double(cuentas[11]) / double(cuentas[10]) : 0.0, cuentas[12]);
    }
    static constexpr size_t kMostradas[4] = {0, 1, 2, 4};
    static constexpr const char* kNombres[5] = {"emision", "cbufs", "dinamico", "set 4 rapido", "precarga"};
    std::string texto;
    for (const size_t m : kMostradas) {
      const char* estado = __atomic_load_n(&nvk->mejoras[m].apagado, __ATOMIC_RELAXED) != 0 ? "APAGADA por la guardia"
                           : __atomic_load_n(&nvk->mejoras[m].pedido, __ATOMIC_RELAXED) == 0 ? "no pedida"
                                                                                              : "encendida";
      texto += fmt::format(" | {} ({}): {} usos, {} comprobadas iguales, {} distintas, {} sin comprobar", kNombres[m],
                           estado, mejoras[m][0], mejoras[m][1], mejoras[m][2], mejoras[m][3]);
    }
    NFSMW_INFORME_ANILLO("[nativo] C6 NVK mejoras (build 186, ultimos 10 s){}", texto);
#endif
  }

  void InformeSet4() {
    const auto ahora = std::chrono::steady_clock::now();
    if (ahora - set4_informe_ < std::chrono::seconds(10)) {
      return;
    }
    const bool primera = set4_informe_ == std::chrono::steady_clock::time_point{};
    set4_informe_ = ahora;
    uint64_t enlaces = set4_primeros_;
    for (const uint64_t n : set4_cambios_) {
      enlaces += n;
    }
    if (!primera && set4_dibujos_ && enlaces) {
      const auto pct = [enlaces](uint64_t n) { return 100.0 * double(n) / double(enlaces); };
      NFSMW_INFORME_ANILLO(
          "[nativo] C6 set 4: {:.2f} enlaces por dibujo ({} en {} dibujos); cambia solo VS {:.1f} %, solo PS "
          "{:.1f} %, solo compartidas {:.1f} %, VS+PS {:.1f} %, VS+compartidas {:.1f} %, PS+compartidas {:.1f} %, "
          "las tres {:.1f} %, tras bufer, ranura o cielo {:.1f} % | constantes subidas otra vez: VS {} por "
          "generacion, {} por epoca y {} porque el shader lee mas; PS {}, {} y {}",
          double(enlaces) / double(set4_dibujos_), enlaces, set4_dibujos_, pct(set4_cambios_[1]),
          pct(set4_cambios_[2]), pct(set4_cambios_[4]), pct(set4_cambios_[3]), pct(set4_cambios_[5]),
          pct(set4_cambios_[6]), pct(set4_cambios_[7]), pct(set4_primeros_), resubidas_vs_[0], resubidas_vs_[1],
          resubidas_vs_[2], resubidas_ps_[0], resubidas_ps_[1], resubidas_ps_[2]);
#if REX_PLATFORM_SWITCH
      if (NvkSwitchSet4* const nvk = &nvk_switch_set4; nvk != nullptr && nvk->version == 1) {
        const uint64_t cuentas[9] = {__atomic_load_n(&nvk->total.enlaces_diferencia, __ATOMIC_RELAXED),
                                     __atomic_load_n(&nvk->total.enlaces_completos, __ATOMIC_RELAXED),
                                     __atomic_load_n(&nvk->total.escrituras_raiz, __ATOMIC_RELAXED),
                                     __atomic_load_n(&nvk->total.dwords_raiz, __ATOMIC_RELAXED),
                                     __atomic_load_n(&nvk->total.cbufs_sucios, __ATOMIC_RELAXED),
                                     __atomic_load_n(&nvk->total.cbufs_ahorrados, __ATOMIC_RELAXED),
                                     __atomic_load_n(&nvk->total.dibujos, __ATOMIC_RELAXED),
                                     __atomic_load_n(&nvk->total.comprobaciones, __ATOMIC_RELAXED),
                                     __atomic_load_n(&nvk->total.diferencias, __ATOMIC_RELAXED)};
        uint64_t d[9];
        for (size_t i = 0; i < 9; ++i) {
          d[i] = cuentas[i] - set4_nvk_previo_[i];
          set4_nvk_previo_[i] = cuentas[i];
        }
        const char* const estado = __atomic_load_n(&nvk->apagado, __ATOMIC_RELAXED) != 0 ? "APAGADO por la guardia"
                                   : __atomic_load_n(&nvk->entorno, __ATOMIC_RELAXED) == 0
                                       ? "apagado por NVK_SWITCH_DYN_UBO_DELTA"
                                   : !set4_pedido_ ? "apagado por el cvar"
                                                   : "encendido";
        NFSMW_INFORME_ANILLO(
            "[nativo] C6 set 4 por diferencias (NVK, {}): {} enlaces por diferencias y {} enteros; {:.2f} escrituras "
            "a la tabla raiz por enlace (antes 4) con {:.2f} palabras; cbufs ensuciados {} y sin ensuciar {} ({:.1f} % "
            "menos); guardia: {} cbufs comprobados ({} dibujos por el camino nuevo), {} diferencias",
            estado, d[0], d[1], d[0] ? double(d[2]) / double(d[0]) : 0.0, d[0] ? double(d[3]) / double(d[0]) : 0.0,
            d[4], d[5], d[4] + d[5] ? 100.0 * double(d[5]) / double(d[4] + d[5]) : 0.0, d[7], d[6], d[8]);
      }
#endif
    }
    set4_cambios_.fill(0);
    set4_primeros_ = 0;
    set4_dibujos_ = 0;
    resubidas_vs_.fill(0);
    resubidas_ps_.fill(0);
  }

  void InformeBaseCero() {
    const auto ahora = std::chrono::steady_clock::now();
    if (ahora - base_cero_informe_ < std::chrono::seconds(10)) {
      return;
    }
    const bool primera = base_cero_informe_ == std::chrono::steady_clock::time_point{};
    base_cero_informe_ = ahora;
    if (!primera && base_cero_total_) {
      NFSMW_INFORME_ANILLO("[nativo] C6 vertices base cero ({}): {} de {} dibujos con vertices sin enlazar su propio "
                  "desplazamiento ({:.1f} %); {} con varios enlaces y {} con la copia del dedupe fuera de un "
                  "multiplo de la zancada; {:.2f} vkCmdBindVertexBuffers por dibujo",
                  vertices_base_cero_apagado_ ? "APAGADO por la guardia"
                  : vertices_base_cero_       ? "encendido"
                                              : "apagado",
                  base_cero_dibujos_, base_cero_total_, 100.0 * double(base_cero_dibujos_) / double(base_cero_total_),
                  base_cero_varios_enlaces_, base_cero_desalineados_,
                  double(base_cero_enlaces_grabados_) / double(base_cero_total_));
    }
    base_cero_dibujos_ = 0;
    base_cero_total_ = 0;
    base_cero_varios_enlaces_ = 0;
    base_cero_desalineados_ = 0;
    base_cero_enlaces_grabados_ = 0;
  }

  uint32_t CalcularEncuadre(const uint32_t* r, uint32_t vte, bool sin_recorte, uint32_t modo_sc, VkViewport& viewport,
                            float ndc[4], VkRect2D& tijera) {
    float escala_x = (vte & 0x1) ? Flotante(r[gr::XE_GPU_REG_PA_CL_VPORT_XSCALE]) : 1.0f;
    float centro_x = (vte & 0x2) ? Flotante(r[gr::XE_GPU_REG_PA_CL_VPORT_XOFFSET]) : 0.0f;
    float escala_y = (vte & 0x4) ? Flotante(r[gr::XE_GPU_REG_PA_CL_VPORT_YSCALE]) : 1.0f;
    float centro_y = (vte & 0x8) ? Flotante(r[gr::XE_GPU_REG_PA_CL_VPORT_YOFFSET]) : 0.0f;
    const float escala_z = (vte & 0x10) ? Flotante(r[gr::XE_GPU_REG_PA_CL_VPORT_ZSCALE]) : 1.0f;
    const float centro_z = (vte & 0x20) ? Flotante(r[gr::XE_GPU_REG_PA_CL_VPORT_ZOFFSET]) : 0.0f;
    const uint32_t ventana = r[gr::XE_GPU_REG_PA_SC_WINDOW_OFFSET];
    const int32_t ventana_x = int32_t((ventana & 0x7FFF) << 17) >> 17;
    const int32_t ventana_y = int32_t(((ventana >> 16) & 0x7FFF) << 17) >> 17;
    if ((modo_sc >> 16) & 0x1) {
      centro_x += float(ventana_x);
      centro_y += float(ventana_y);
    }
    if (pase_escala_ != 1.0f) {
      escala_x *= pase_escala_;
      centro_x *= pase_escala_;
      escala_y *= pase_escala_;
      centro_y *= pase_escala_;
    }
    viewport = VkViewport{};
    viewport.x = centro_x - std::abs(escala_x);
    viewport.width = 2.0f * std::abs(escala_x);
    viewport.y = centro_y + escala_y;
    viewport.height = -2.0f * escala_y;
    if (!((r[gr::XE_GPU_REG_PA_CL_CLIP_CNTL] >> 19) & 0x1)) {
      Avisar(14, "espacio de recorte OpenGL (dx_clip_space_def = 0): Z sin ajustar");
    }
    viewport.minDepth = std::clamp(centro_z, 0.0f, 1.0f);
    viewport.maxDepth = std::clamp(centro_z + escala_z, 0.0f, 1.0f);
    ndc[0] = 1.0f;
    ndc[1] = 1.0f;
    ndc[2] = 0.0f;
    ndc[3] = 0.0f;
    if (sin_recorte) {
      const float ancho = float(pase_ancho_);
      const float alto = float(pase_alto_);
      ndc[0] = escala_x * 2.0f / ancho;
      ndc[2] = (centro_x - ancho * 0.5f) * 2.0f / ancho;
      ndc[1] = -escala_y * 2.0f / alto;
      ndc[3] = -(centro_y - alto * 0.5f) * 2.0f / alto;
      viewport.x = 0.0f;
      viewport.y = 0.0f;
      viewport.width = ancho;
      viewport.height = alto;
    }
    tijera = VkRect2D{};
    if (viewport.width < 1.0f || std::abs(viewport.height) < 1.0f) {
      return 1;
    }
    const uint32_t tl = r[gr::XE_GPU_REG_PA_SC_WINDOW_SCISSOR_TL];
    const uint32_t br = r[gr::XE_GPU_REG_PA_SC_WINDOW_SCISSOR_BR];
    int32_t x0 = int32_t(tl & 0x3FFF), y0 = int32_t((tl >> 16) & 0x3FFF);
    int32_t x1 = int32_t(br & 0x3FFF), y1 = int32_t((br >> 16) & 0x3FFF);
    if (!((tl >> 31) & 0x1)) {
      x0 += ventana_x;
      y0 += ventana_y;
      x1 += ventana_x;
      y1 += ventana_y;
    }
    if (pase_escala_ != 1.0f) {
      x0 = int32_t(std::floor(float(x0) * pase_escala_));
      y0 = int32_t(std::floor(float(y0) * pase_escala_));
      x1 = int32_t(std::ceil(float(x1) * pase_escala_));
      y1 = int32_t(std::ceil(float(y1) * pase_escala_));
    }
    x0 = std::clamp(x0, 0, int32_t(pase_ancho_));
    x1 = std::clamp(x1, 0, int32_t(pase_ancho_));
    y0 = std::clamp(y0, 0, int32_t(pase_alto_));
    y1 = std::clamp(y1, 0, int32_t(pase_alto_));
    if (x1 <= x0 || y1 <= y0) {
      return 2;
    }
    tijera = VkRect2D{{x0, y0}, {uint32_t(x1 - x0), uint32_t(y1 - y0)}};
    return 0;
  }

  void CompararEncuadre(const VkViewport& viewport, const float ndc[4], const VkRect2D& tijera, uint32_t vacio) {
    ++encuadre_comprobados_;
    const bool igual = vacio == encuadre_vacio_ &&
                       std::memcmp(&viewport, &encuadre_viewport_, sizeof(viewport)) == 0 &&
                       std::memcmp(ndc, encuadre_ndc_, sizeof(encuadre_ndc_)) == 0 &&
                       std::memcmp(&tijera, &encuadre_tijera_, sizeof(tijera)) == 0;
    if (!igual) {
      encuadre_cache_apagada_ = true;
      encuadre_cache_ = false;
      REXLOG_ERROR("[nativo] C6 encuadre en cache: DIFERENCIA en la comprobacion {} (vacio {} / {}; viewport {},{} "
                   "{}x{} / {},{} {}x{}; tijera {},{} {}x{} / {},{} {}x{}). Apagada para el resto de la sesion: este "
                   "dibujo usa el recalculado",
                   encuadre_comprobados_, vacio, encuadre_vacio_, viewport.x, viewport.y, viewport.width,
                   viewport.height, encuadre_viewport_.x, encuadre_viewport_.y, encuadre_viewport_.width,
                   encuadre_viewport_.height, tijera.offset.x, tijera.offset.y, tijera.extent.width,
                   tijera.extent.height, encuadre_tijera_.offset.x, encuadre_tijera_.offset.y,
                   encuadre_tijera_.extent.width, encuadre_tijera_.extent.height);
    } else if (encuadre_comprobados_ == kEncuadresAComprobar) {
      NFSMW_INFORME_ANILLO("[nativo] C6 encuadre en cache: {} aciertos comprobados contra el calculo, 0 diferencias; sigue "
                  "comprobando 1 de cada 4096", encuadre_comprobados_);
    }
  }

  uint32_t& AltoUtilDe(uint32_t pitch) {
    if (!alto_util_memo_activo_) {
      return alto_util_[pitch];
    }
    if (alto_util_memo_ == nullptr || pitch != alto_util_memo_pitch_) {
      alto_util_memo_ = &alto_util_[pitch];
      alto_util_memo_pitch_ = pitch;
      return *alto_util_memo_;
    }
    const uint64_t n = ++alto_util_memo_aciertos_;
    if (n <= kAltoUtilAComprobar || (n & 4095) == 0) {
      uint32_t* const del_mapa = &alto_util_[pitch];
      if (del_mapa != alto_util_memo_) {
        alto_util_memo_apagado_ = true;
        alto_util_memo_activo_ = false;
        alto_util_memo_ = nullptr;
        REXLOG_ERROR("[nativo] C6 alto util recordado: DIFERENCIA (pitch {}, comprobacion {}): no es el elemento "
                     "del mapa. Apagado para el resto de la sesion", pitch, n);
        return *del_mapa;
      }
      if (n == kAltoUtilAComprobar) {
        NFSMW_INFORME_ANILLO("[nativo] C6 alto util recordado: {} comprobaciones contra el mapa, 0 diferencias; sigue "
                    "comprobando 1 de cada 4096", n);
      }
    }
    return *alto_util_memo_;
  }

  uint64_t ComprobarClavePase(const uint64_t claves[5], uint64_t n) {
    const uint64_t calculada = XXH3_64bits(claves, sizeof(uint64_t) * 5);
    if (calculada != pase_clave_) {
      clave_pase_rapida_apagada_ = true;
      clave_pase_rapida_ = false;
      REXLOG_ERROR("[nativo] C6 clave del pase: DIFERENCIA (comprobacion {}: {:016X} calculada, {:016X} guardada). "
                   "Apagada para el resto de la sesion", n, calculada, pase_clave_);
    } else if (n == kClavesPaseAComprobar) {
      NFSMW_INFORME_ANILLO("[nativo] C6 clave del pase: {} reutilizadas comprobadas con XXH3, 0 diferencias; sigue "
                  "comprobando 1 de cada 4096", n);
    }
    return calculada;
  }

  void InformeMinucias() {
    const auto ahora = std::chrono::steady_clock::now();
    if (ahora - minucias_informe_ < std::chrono::seconds(10)) {
      return;
    }
    const bool primera = minucias_informe_ == std::chrono::steady_clock::time_point{};
    minucias_informe_ = ahora;
    const uint64_t encuadres = encuadre_aciertos_informe_ + encuadre_calculos_informe_;
    if (!primera && encuadres) {
      NFSMW_INFORME_ANILLO("[nativo] C6 minucias (build 179): encuadre de la cache en {} de {} dibujos ({:.1f} %; {}{}); "
                  "clave del pase sin XXH3 {} veces ({}); alto util recordado {} veces ({}); ajustes de los "
                  "dibujos sin color {}",
                  encuadre_aciertos_informe_, encuadres,
                  100.0 * double(encuadre_aciertos_informe_) / double(encuadres),
                  encuadre_cache_apagada_ ? "APAGADA por la guardia" : encuadre_cache_ ? "encendida" : "apagada",
                  encuadre_comprobados_ >= kEncuadresAComprobar ? ", guardia superada" : ", comprobando",
                  claves_pase_rapidas_ - claves_pase_rapidas_previas_,
                  clave_pase_rapida_apagada_ ? "APAGADA por la guardia" : clave_pase_rapida_ ? "encendida" : "apagada",
                  alto_util_memo_aciertos_ - alto_util_memo_aciertos_previos_,
                  alto_util_memo_apagado_ ? "APAGADO por la guardia" : alto_util_memo_activo_ ? "encendido" : "apagado",
                  cvars_por_fotograma_ ? "una vez por fotograma" : "en cada dibujo");
    }
    encuadre_aciertos_informe_ = 0;
    encuadre_calculos_informe_ = 0;
    claves_pase_rapidas_previas_ = claves_pase_rapidas_;
    alto_util_memo_aciertos_previos_ = alto_util_memo_aciertos_;
  }

  bool ComprobarCasillaPipeline(uint64_t huella, const ClavePipeline& clave, VkPipeline en_casilla, uint64_t n) {
    ++pipelines_directa_comprobadas_;
    VkPipeline del_mapa = VK_NULL_HANDLE;
    if (const auto it = pipelines_.find(huella);
        it != pipelines_.end() && std::memcmp(&it->second.first, &clave, sizeof(clave)) == 0) {
      del_mapa = it->second.second;
    }
    if (del_mapa != en_casilla) {
      pipelines_directa_apagada_ = true;
      pipelines_directa_ = false;
      REXLOG_ERROR("[nativo] C6 pipelines: DIFERENCIA entre la cache directa y el mapa (comprobacion {}, VS {} PS {} "
                   "especializacion {:08X}). Apagada para el resto de la sesion: manda el mapa",
                   n, clave.vs, clave.ps, clave.especializacion);
      return false;
    }
    if (n == kPipelinesAComprobar) {
      NFSMW_INFORME_ANILLO("[nativo] C6 pipelines: {} aciertos de la cache directa comprobados contra el mapa, 0 "
                  "diferencias; sigue comprobando 1 de cada 4096", n);
    }
    return true;
  }

  static uint32_t ClaseTopologia(uint32_t topologia) {
    switch (topologia) {
      case VK_PRIMITIVE_TOPOLOGY_POINT_LIST:
        return 0;
      case VK_PRIMITIVE_TOPOLOGY_LINE_LIST:
      case VK_PRIMITIVE_TOPOLOGY_LINE_STRIP:
      case VK_PRIMITIVE_TOPOLOGY_LINE_LIST_WITH_ADJACENCY:
      case VK_PRIMITIVE_TOPOLOGY_LINE_STRIP_WITH_ADJACENCY:
        return 1;
      case VK_PRIMITIVE_TOPOLOGY_PATCH_LIST:
        return 3;
      default:
        return 2;
    }
  }

  static void EstadoCanonico(const ClavePipeline& c, uint32_t mezcla[4], uint32_t& mascaras, uint32_t& profundidad) {
    mascaras = 0;
    for (uint32_t i = 0; i < 4; ++i) {
      mezcla[i] = 0;
      if (!c.formatos[i]) {
        continue;
      }
      const uint32_t mascara = (c.mascaras >> (i * 4)) & 0xF;
      mascaras |= mascara << (i * 4);
      const uint32_t m = c.mezcla[i];
      const bool color_directo = (m & 0x1F) == 1 && ((m >> 8) & 0x1F) == 0 && ((m >> 5) & 0x7) == 0;
      const bool alfa_directo = ((m >> 16) & 0x1F) == 1 && ((m >> 24) & 0x1F) == 0 && ((m >> 21) & 0x7) == 0;
      if (((mascara & 0x7) && !color_directo) || ((mascara & 0x8) && !alfa_directo)) {
        mezcla[i] = m;
      }
    }
    uint32_t d = c.formatos[4] ? c.profundidad : 0;
    d &= ~0x8u;
    if (!((d >> 1) & 0x1)) {
      d &= ~0x74u;
    }
    if (!(d & 0x1)) {
      d &= 0x77u;
    } else if (!((d >> 7) & 0x1)) {
      d &= 0x000FFFF7u;
    }
    profundidad = d;
  }

  void ContarCambioPipeline(const ClavePipeline& nueva, bool tras_empezar_pase) {
    uint64_t* const n = cambios_pipeline_.data();
    ++n[kCambioEnlaces];
    n[kCambioTrasPase] += tras_empezar_pase ? 1 : 0;
    const ClavePipeline& a = clave_enlazada_;
    constexpr uint32_t kBitsPruebaAlfa = 0x2u | (0x7u << kSpecFuncionAlfaDesplazamiento);
    if (!clave_enlazada_valida_) {
      ++n[kCambioPrimero];
    } else if (std::memcmp(&a, &nueva, sizeof(nueva)) == 0) {
      ++n[kCambioIdentica];
    } else if (a.vs != nueva.vs || a.ps != nueva.ps) {
      ++n[kCambioShaders];
    } else if (a.entrada != nueva.entrada) {
      ++n[kCambioEntrada];
    } else if (std::memcmp(a.formatos, nueva.formatos, sizeof(a.formatos)) != 0) {
      ++n[kCambioFormatos];
    } else if (const uint32_t spec = a.especializacion ^ nueva.especializacion; spec != 0) {
      ++n[(spec & ~kBitsPruebaAlfa) == 0                      ? kCambioSpecAlfa
          : (spec & ~(kBitsPruebaAlfa | kSpecZTemprana)) == 0 ? kCambioSpecZTemprana
                                                              : kCambioSpecOtra];
    } else {
      uint32_t mezcla_a[4], mezcla_n[4], mascaras_a, mascaras_n, prof_a, prof_n;
      EstadoCanonico(a, mezcla_a, mascaras_a, prof_a);
      EstadoCanonico(nueva, mezcla_n, mascaras_n, prof_n);
      const bool topologia = a.topologia != nueva.topologia;
      const bool clase = ClaseTopologia(a.topologia) != ClaseTopologia(nueva.topologia);
      const bool mezcla = std::memcmp(mezcla_a, mezcla_n, sizeof(mezcla_a)) != 0;
      const bool mascaras = mascaras_a != mascaras_n;
      const uint32_t prof = prof_a ^ prof_n;
      const uint32_t rast = a.rasterizado ^ nueva.rasterizado;
      if (!topologia && !mezcla && !mascaras && !prof && !rast) {
        ++n[kCambioSinEfecto];
        n[kCambioSinEfectoTrasPase] += tras_empezar_pase ? 1 : 0;
      } else {
        const bool eds12 = !mezcla && !mascaras && !clase;
        ++n[kCambioSoloEstado];
        n[kCambioEstadoTrasPase] += tras_empezar_pase ? 1 : 0;
        n[kCambioEds12] += eds12 ? 1 : 0;
        n[kCambioEds12TrasPase] += (eds12 && tras_empezar_pase) ? 1 : 0;
        n[kCampoTopologia] += topologia ? 1 : 0;
        n[kCampoClaseTopologia] += clase ? 1 : 0;
        n[kCampoMezcla] += mezcla ? 1 : 0;
        n[kCampoMascaras] += mascaras ? 1 : 0;
        n[kCampoZ] += (prof & 0x76u) ? 1 : 0;
        n[kCampoEstencil] += (prof & ~0x76u) ? 1 : 0;
        n[kCampoCara] += (rast & 0x7u) ? 1 : 0;
        n[kCampoReinicio] += (rast & 0x8u) ? 1 : 0;
        n[kCampoSesgo] += (rast & 0x10u) ? 1 : 0;
      }
    }
    clave_enlazada_ = nueva;
    clave_enlazada_valida_ = true;
  }

  void InformeCambiosPipeline(std::chrono::steady_clock::time_point ahora) {
    const bool contar = REXCVAR_GET(nfsmw_nativo_contar_cambios_pipeline);
    if (contar != contar_cambios_pipeline_) {
      contar_cambios_pipeline_ = contar;
      clave_enlazada_valida_ = false;
    }
    if (ahora - cambios_informe_ < std::chrono::seconds(20)) {
      return;
    }
    const bool primera = cambios_informe_ == std::chrono::steady_clock::time_point{};
    const double segundos = std::chrono::duration<double>(ahora - cambios_informe_).count();
    cambios_informe_ = ahora;
    const uint64_t dibujos = dibujados_ - cambios_dibujos_previos_;
    const uint64_t fotogramas = fotograma_ - cambios_fotogramas_previos_;
    cambios_dibujos_previos_ = dibujados_;
    cambios_fotogramas_previos_ = fotograma_;
    const std::array<uint64_t, kCambiosN> n = cambios_pipeline_;
    cambios_pipeline_.fill(0);
    if (primera || !contar_cambios_pipeline_ || !n[kCambioEnlaces] || !dibujos || !fotogramas) {
      return;
    }
    const double enlaces = double(n[kCambioEnlaces]);
    const double f = double(fotogramas);
    const auto por_dibujo = [&](uint64_t x) { return double(x) / double(dibujos); };
    const auto pct = [&](uint64_t x) { return 100.0 * double(x) / enlaces; };
    const uint64_t spec = n[kCambioSpecAlfa] + n[kCambioSpecZTemprana] + n[kCambioSpecOtra];
    NFSMW_INFORME_ANILLO(
        "[nativo] C6 cambios de pipeline (build 184, solo medida): {} vkCmdBindPipeline en {:.0f} s ({:.3f} por "
        "dibujo, {:.1f} por fotograma; {} son el primero de un pase) | sin clave anterior {} | la MISMA clave tras "
        "empezar pase {} ({:.1f} %) | cambian shaders {} ({:.1f} %) | otra entrada {} | otros formatos {} | "
        "especializacion {} ({:.1f} %: prueba de alfa {}, con Z temprana {}, otra {}) | sin efecto (bits que "
        "PipelineDe no lee) {} ({:.1f} %) | SOLO ESTADO {} ({:.1f} %, {:.3f} por dibujo): EDS1/EDS2 sin tocar el SDK "
        "{}, el resto pide EDS3",
        n[kCambioEnlaces], segundos, por_dibujo(n[kCambioEnlaces]), enlaces / f, n[kCambioTrasPase],
        n[kCambioPrimero], n[kCambioIdentica], pct(n[kCambioIdentica]), n[kCambioShaders], pct(n[kCambioShaders]),
        n[kCambioEntrada], n[kCambioFormatos], spec, pct(spec), n[kCambioSpecAlfa], n[kCambioSpecZTemprana],
        n[kCambioSpecOtra], n[kCambioSinEfecto], pct(n[kCambioSinEfecto]), n[kCambioSoloEstado],
        pct(n[kCambioSoloEstado]), por_dibujo(n[kCambioSoloEstado]), n[kCambioEds12]);
    constexpr double kUsPorEnlace = 3.0;
    const uint64_t canonica = n[kCambioSinEfecto] - n[kCambioSinEfectoTrasPase];
    const uint64_t eds12 = n[kCambioEds12] - n[kCambioEds12TrasPase];
    const uint64_t eds123 = n[kCambioSoloEstado] - n[kCambioEstadoTrasPase];
    NFSMW_INFORME_ANILLO(
        "[nativo] C6 cambios de pipeline, campos del solo estado: topologia {} (de clase {}), mezcla {}, mascaras {}, "
        "Z {}, estencil {}, cara {}, reinicio {}, sesgo {}; {} de ellos el primero de un pase | enlaces evitables por "
        "fotograma (a ~3 us cada uno): {:.1f} con la clave canonica ({:.2f} ms), {:.1f} sin olvidar el pipeline al "
        "empezar pase ({:.2f} ms), {:.1f} con EDS1/EDS2 ({:.2f} ms), {:.1f} con EDS1/EDS2/EDS3 ({:.2f} ms)",
        n[kCampoTopologia], n[kCampoClaseTopologia], n[kCampoMezcla], n[kCampoMascaras], n[kCampoZ],
        n[kCampoEstencil], n[kCampoCara], n[kCampoReinicio], n[kCampoSesgo], n[kCambioEstadoTrasPase],
        double(canonica) / f, double(canonica) / f * kUsPorEnlace / 1000.0, double(n[kCambioIdentica]) / f,
        double(n[kCambioIdentica]) / f * kUsPorEnlace / 1000.0, double(eds12) / f,
        double(eds12) / f * kUsPorEnlace / 1000.0, double(eds123) / f, double(eds123) / f * kUsPorEnlace / 1000.0);
  }

  void InformePipelinesDirecta() {
    const auto ahora = std::chrono::steady_clock::now();
    InformeCambiosPipeline(ahora);
    IntentarPrecalentar();
    InformePrecalentado(ahora);
    if (ahora - pipelines_directa_informe_ < std::chrono::seconds(10)) {
      return;
    }
    const bool primera = pipelines_directa_informe_ == std::chrono::steady_clock::time_point{};
    pipelines_directa_informe_ = ahora;
    const uint64_t aciertos = pipelines_directa_aciertos_ - pipelines_directa_aciertos_previos_;
    const uint64_t fallos = pipelines_directa_fallos_ - pipelines_directa_fallos_previos_;
    pipelines_directa_aciertos_previos_ = pipelines_directa_aciertos_;
    pipelines_directa_fallos_previos_ = pipelines_directa_fallos_;
    if (!primera && (aciertos || fallos)) {
      NFSMW_INFORME_ANILLO("[nativo] C6 pipelines (build 179): cache directa {} aciertos y {} fallos ({:.1f} % de las "
                  "busquedas que no resuelve el atajo de una entrada); {} comprobadas contra el mapa ({})",
                  aciertos, fallos, 100.0 * double(aciertos) / double(aciertos + fallos),
                  pipelines_directa_comprobadas_,
                  pipelines_directa_apagada_ ? "APAGADA por la guardia"
                  : pipelines_directa_comprobadas_ >= kPipelinesAComprobar ? "guardia superada"
                                                                           : "comprobando");
    }
  }

  void CortarSubetapa(size_t k, std::chrono::steady_clock::time_point& t) {
    if (!cronometrar_) {
      return;
    }
    const auto ahora = std::chrono::steady_clock::now();
    sub_ns_[k] += uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(ahora - t).count());
    ++sub_n_[k];
    t = ahora;
  }

  void Etapa(size_t etapa, std::chrono::steady_clock::time_point& marca) {
    if (!cronometrar_) {
      return;
    }
    const auto ahora = std::chrono::steady_clock::now();
    etapas_ns_[etapa] += uint64_t(
        std::chrono::duration_cast<std::chrono::nanoseconds>(ahora - marca).count());
    marca = ahora;
  }

  void AnotarVerticesRepetidos(uint64_t direccion, uint32_t bytes, uint32_t orden,
                               const uint8_t* datos) {
    const auto antes = std::chrono::steady_clock::now();
    const uint64_t huella = XXH3_64bits(datos, bytes);
    const uint64_t clave =
        XXH3_64bits_withSeed(&direccion, sizeof(direccion), (uint64_t(bytes) << 2) | orden);
    if (vertices_vistos_.size() > 200000) {
      vertices_vistos_.clear();
    }
    VerticesVistos& visto = vertices_vistos_[clave];
    if (visto.huella == huella && visto.fotograma == fotograma_) {
      bytes_repetidos_fotograma_ += bytes;
    } else if (visto.huella == huella && visto.fotograma != UINT64_MAX &&
               visto.fotograma < fotograma_) {
      bytes_iguales_anterior_ += bytes;
    }
    visto.fotograma = fotograma_;
    visto.huella = huella;
    ns_hash_vertices_ += uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                      std::chrono::steady_clock::now() - antes)
                                      .count());
  }

  void TerminarPase() override {
    if (pase_activo_) {
      if (cielo_pendiente_) {
        EmitirCieloAplazado(pase_comandos_, kCieloPorFinDePase);
      }
      if (consulta_oclusion_ != UINT32_MAX) {
        contexto_->TerminarConsultaOclusion(consulta_oclusion_);
        consulta_oclusion_ = UINT32_MAX;
      }
      const auto antes_fin = std::chrono::steady_clock::now();
      dfn_.vkCmdEndRenderPass(pase_comandos_);
      if (estadisticas_pase_ != UINT32_MAX) {
        contexto_->TerminarEstadisticas(estadisticas_pase_);
        estadisticas_pase_ = UINT32_MAX;
      }
      ns_render_pass_ += uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
          std::chrono::steady_clock::now() - antes_fin).count());
      const uint32_t categoria_cerrada = categoria_pase_;
      pase_activo_ = false;
      if (cielo_pendiente_) {
        cielo_pendiente_ = false;
        ++cielo_perdidos_;
      }
      if (categoria_cerrada == kGpuSombras && !enviado_tras_sombras_ && contexto_ &&
          REXCVAR_GET(nfsmw_nativo_enviar_tras_sombras)) {
        enviado_tras_sombras_ = true;
        ++envios_tras_sombras_;
        contexto_->EnviarYEsperar();
      }
    }
  }

  void AntesDeEnviar() override {
    EsperarSubidas();
    TerminarPase();
    RecogerEnlaces(true);
    RecogerHuellas();
    if (subida_usado_ && !subida_coherente_) {
      rex::ui::vulkan::util::FlushMappedMemoryRange(dispositivo_, subida_memoria_, subida_tipo_, 0,
                                                    subida_tamano_real_, subida_usado_);
    }
    if (compartidas_aparte_ && compartidas_usado_ && !compartidas_coherente_) {
      rex::ui::vulkan::util::FlushMappedMemoryRange(dispositivo_, compartidas_memoria_, compartidas_tipo_, 0,
                                                    compartidas_tamano_real_, compartidas_usado_);
      compartidas_bytes_publicados_ += compartidas_usado_;
    }
  }

  void UsarRanura(uint32_t ranura) override {
    EsperarSubidas();
    InformeCopias();
    InformeCacheFetch();
    ComprobarEnlacesAlCambiarDeBufer();
    ComprobarHuellasAlCambiarDeBufer();
    const BuferSubida& s = subidas_[ranura % subidas_.size()];
    subida_ = s.bufer;
    subida_memoria_ = s.memoria;
    subida_tamano_real_ = s.tamano_real;
    subida_datos_ = s.datos;
    subida_direccion_ = s.direccion;
    ranura_actual_ = uint32_t(ranura % subidas_.size());
    subida_usado_ = 0;
    if (compartidas_aparte_) {
      const BuferSubida& c = compartidas_bufs_[ranura_actual_];
      compartidas_datos_ = c.datos;
      compartidas_memoria_ = c.memoria;
      compartidas_tamano_real_ = c.tamano_real;
      compartidas_usado_ = 0;
    }
    ++epoca_subida_;
    ++fotograma_;
    CerrarFotogramaDeLaGuardiaDelCielo();
    medir_visibilidad_ = nfsmw::reflejo_demanda::MedirVisibilidad();
    if (medir_visibilidad_ && fotograma_ >= testigo_siguiente_) {
      testigo_pendiente_ = true;
    }
    dedupe_.NuevoFotograma(fotograma_);
    enviado_tras_sombras_ = false;
    diag_omitir_ps_texto_ = REXCVAR_GET(nfsmw_nativo_diag_omitir_ps);
    diag_vertices_repetidos_ = REXCVAR_GET(nfsmw_nativo_diag_vertices_repetidos);
    dedupe_activo_ = REXCVAR_GET(nfsmw_nativo_dedupe_vertices);
    vertices_base_cero_ = REXCVAR_GET(nfsmw_nativo_vertices_base_cero) && !vertices_base_cero_apagado_;
    diag_estadisticas_dibujo_ = REXCVAR_GET(nfsmw_nativo_estadisticas_por_dibujo_s) > 0;
    area_util_ = REXCVAR_GET(nfsmw_nativo_pase_area_util);
    encuadre_cache_ = REXCVAR_GET(nfsmw_nativo_encuadre_cache) && !encuadre_cache_apagada_;
    alto_util_memo_activo_ = REXCVAR_GET(nfsmw_nativo_alto_util_memo) && !alto_util_memo_apagado_;
    clave_pase_rapida_ = REXCVAR_GET(nfsmw_nativo_clave_pase_rapida) && !clave_pase_rapida_apagada_;
    cvars_por_fotograma_ = REXCVAR_GET(nfsmw_nativo_cvars_por_fotograma);
    ps_solo_alfa_fotograma_ = PsSoloAlfa();
    sin_ps_sin_color_fotograma_ = SinPsSinColor();
    sin_vegetacion_ = REXCVAR_GET(nfsmw_sombras_sin_vegetacion);
    pipelines_directa_ = REXCVAR_GET(nfsmw_nativo_pipelines_directa) && !pipelines_directa_apagada_;
    clave_canonica_ = REXCVAR_GET(nfsmw_nativo_clave_canonica) && !clave_canonica_apagada_;
    {
      const bool nuevo = REXCVAR_GET(nfsmw_nativo_pipeline_entre_pases);
      if (nuevo != pipeline_entre_pases_ || !pipeline_entre_pases_anotado_) {
        pipeline_entre_pases_ = nuevo;
        pipeline_entre_pases_anotado_ = true;
        REXLOG_INFO("[nativo] C6 pipeline al empezar pase: {} (fotograma {})",
                    nuevo ? "se CONSERVA el enlazado (fase 0b del estado dinamico)" : "se vuelve a enlazar, como antes",
                    fotograma_);
      }
    }
    {
      uint32_t modo = 0;
      if (eds12_disponible_ && !eds_apagado_ && REXCVAR_GET(nfsmw_nativo_estado_dinamico)) {
        modo |= kEds12;
      }
      if (eds3_disponible_ && !eds_apagado_ && REXCVAR_GET(nfsmw_nativo_estado_dinamico3)) {
        modo |= kEds3;
      }
      if (modo != eds_modo_ || !eds_modo_anotado_) {
        eds_modo_anotado_ = true;
        REXLOG_INFO("[nativo] C6 estado dinamico: {} (fotograma {})", NombreModoEds(modo), fotograma_);
      }
      eds_modo_ = modo;
    }
    tijera_prueba_ = TijeraDePrueba();
    sin_desenfoque_fotograma_ = REXCVAR_GET(nfsmw_nativo_sin_desenfoque);
    {
      bool nuevo = REXCVAR_GET(nfsmw_nativo_pcf_barato);
      const int32_t alternar_pcf = REXCVAR_GET(nfsmw_nativo_pcf_barato_alternar_s);
      if (alternar_pcf > 0) {
        const auto segundos = std::chrono::duration_cast<std::chrono::seconds>(
                                  std::chrono::steady_clock::now() - inicio_alternancia_ps_)
                                  .count();
        nuevo = (segundos / alternar_pcf) % 2 == 1;
      }
      if (nuevo != pcf_barato_) {
        pcf_barato_ = nuevo;
        REXLOG_INFO("[nativo] C2 muestreo del mapa de sombras: {}",
                    nuevo ? "un solo texel (PCF barato)" : "patron 3x3 a medio texel");
      }
    }
    {
      bool nuevo = REXCVAR_GET(nfsmw_nativo_prueba_mip_puntual);
      const int32_t alternar_mip = REXCVAR_GET(nfsmw_nativo_prueba_mip_puntual_alternar_s);
      if (alternar_mip > 0) {
        const auto segundos = std::chrono::duration_cast<std::chrono::seconds>(
                                  std::chrono::steady_clock::now() - inicio_alternancia_ps_)
                                  .count();
        nuevo = (segundos / alternar_mip) % 2 == 1;
      }
      if (nuevo != mip_puntual_prueba_) {
        mip_puntual_prueba_ = nuevo;
        REXLOG_INFO("[nativo] C4 filtro entre niveles de mip: {}",
                    nuevo ? "PUNTUAL (prueba: trilineal -> bilineal, la TMU hace la mitad)"
                          : "lineal (el que pide el juego)");
      }
    }
    {
      const uint32_t nuevo = uint32_t(std::clamp(int32_t(REXCVAR_GET(nfsmw_nativo_diag_mip_minimo)), 0, 4));
      if (nuevo != diag_mip_minimo_) {
        diag_mip_minimo_ = nuevo;
        ++generacion_texturas_;
        REXLOG_INFO("[nativo] C4 diagnostico de mips: las texturas con mips empiezan {} niveles mas abajo{}", nuevo,
                    nuevo ? " (DIAGNOSTICO: todo se vera borroso)" : " (normal)");
      }
    }
    {
      const int32_t constante = std::clamp(int32_t(REXCVAR_GET(nfsmw_nativo_sombras_sesgo_constante)), 0, 100);
      const int32_t pendiente = std::clamp(int32_t(REXCVAR_GET(nfsmw_nativo_sombras_sesgo_pendiente)), 0, 100);
      if (constante != sombras_sesgo_constante_ || pendiente != sombras_sesgo_pendiente_ || !sombras_sesgo_anotado_) {
        sombras_sesgo_constante_ = constante;
        sombras_sesgo_pendiente_ = pendiente;
        sombras_sesgo_anotado_ = true;
        REXLOG_INFO("[nativo] C4 desplazamiento de profundidad del mapa de sombras: pendiente {:.1f}, constante {} "
                    "(x1000 unidades de 24 bits){}",
                    double(pendiente) * 0.1, constante, (constante || pendiente) ? "" : " (apagado, como antes)");
      }
    }
    {
      const int32_t alternar = REXCVAR_GET(nfsmw_nativo_inv_tamano_tex_alternar_s);
      bool nuevo = REXCVAR_GET(nfsmw_nativo_inv_tamano_tex);
      if (alternar > 0) {
        const auto segundos = std::chrono::duration_cast<std::chrono::seconds>(
                                  std::chrono::steady_clock::now() - inicio_alternancia_ps_)
                                  .count();
        nuevo = (segundos / alternar) % 2 == 1;
      }
      if (nuevo != inv_tamano_tex_) {
        inv_tamano_tex_ = nuevo;
        REXLOG_INFO("[nativo] C2 tamano de textura: {}",
                    nuevo ? "por constante" : "preguntado a la textura");
      }
    }
    {
      const int32_t alternar = REXCVAR_GET(nfsmw_nativo_z_temprana_alternar_s);
      bool nuevo = REXCVAR_GET(nfsmw_nativo_z_temprana);
      if (alternar > 0) {
        const auto segundos = std::chrono::duration_cast<std::chrono::seconds>(
                                  std::chrono::steady_clock::now() - inicio_alternancia_z_)
                                  .count();
        nuevo = (segundos / alternar) % 2 == 1;
      }
      if (nuevo != z_temprana_ || !alternancia_z_anotada_) {
        z_temprana_ = nuevo;
        alternancia_z_anotada_ = true;
        REXLOG_INFO("[nativo] C6 prueba de profundidad: {} (fotograma {})",
                    nuevo ? "ANTES de sombrear donde no se escribe Z (Z temprana)"
                          : "despues de sombrear, como antes",
                    fotograma_);
      }
    }
    saltar_invisibles_ = REXCVAR_GET(nfsmw_nativo_saltar_invisibles);
    {
      const bool nuevo = REXCVAR_GET(nfsmw_nativo_cielo_aplazado);
      if (nuevo != cielo_aplazado_ || !cielo_anotado_) {
        cielo_aplazado_ = nuevo;
        cielo_anotado_ = true;
        REXLOG_INFO("[nativo] C6 cielo: {} (fotograma {})",
                    nuevo ? "APLAZADO hasta despues de los opacos del pase"
                          : "en su sitio original (el primero, sobre el Z vacio)",
                    fotograma_);
      }
    }
    InformeZTemprana();
    InformePipelinesDirecta();
    InformeMinucias();
    InformeBaseCero();
    ControlSet4();
    InformeSet4();
    ControlDibujoNvk();
    InformeDibujoNvk();
    InformeClaveCanonica();
    InformePipelineEntrePases();
    InformeEstadoDinamico();
    InformeEnlaces();
    InformeHuellas();
    InformeReutilizar();
    ExpulsarTexturasSiHaceFalta();
    pool_texturas_.PorFotograma(fotograma_);
    if (alternar_ubo_s_ > 0) {
      const auto segundos =
          std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - inicio_ubo_).count();
      const bool ubo = (segundos / alternar_ubo_s_) % 2 == 1;
      if (ubo != usar_ubo_) {
        usar_ubo_ = ubo;
        std::memset(push_grabado_, 0, sizeof(push_grabado_));
        REXLOG_INFO("[nativo] prueba de constantes: {} (fotograma {})", ubo ? "por UBO" : "por puntero", fotograma_);
      }
    }
    ++envios_;
    if (usar_ubo_) {
      ++envios_ubo_;
    }
    if (const uint32_t compilados = precalentado_compilados_.load(std::memory_order_relaxed);
        compilados != precalentado_contados_) {
      pipelines_sin_guardar_ += compilados - precalentado_contados_;
      precalentado_contados_ = compilados;
    }
    if (pipelines_sin_guardar_ &&
        (pipelines_sin_guardar_ >= 64 ||
         std::chrono::steady_clock::now() - cache_guardada_ >= std::chrono::seconds(60))) {
      GuardarCachePipelines();
    }
  }

  void InvalidarTexturas() override { ++generacion_texturas_; }

  void InvalidarImagenes(VkImage a, VkImage b) override {
    std::array<std::pair<uint32_t, uint32_t>, 64> ranuras{};
    size_t n = 0;
    for (VkImage imagen : {a, b}) {
      if (imagen == VK_NULL_HANDLE || (imagen == b && a == b)) {
        continue;
      }
      const auto it = vistas_por_imagen_.find(imagen);
      if (it == vistas_por_imagen_.end()) {
        continue;
      }
      for (uint64_t clave : it->second) {
        const auto v = vistas_.find(clave);
        if (v != vistas_.end() && v->second.imagen == imagen && n < ranuras.size()) {
          ranuras[n++] = {v->second.monton, v->second.ranura};
        }
      }
    }
    if (!n) {
      return;
    }
    const auto afectada = [&](const CacheSampler& c) {
      for (size_t i = 0; i < n; ++i) {
        if (ranuras[i].first == c.monton && ranuras[i].second == c.ranura) {
          return true;
        }
      }
      return false;
    };
    for (CacheSampler& c : cache_samplers_) {
      if (afectada(c)) {
        c.fotograma = UINT64_MAX;
        c.valido_hasta = 0;
      }
    }
    for (CacheSampler& c : cache_fetch_) {
      if (afectada(c)) {
        c.fotograma = UINT64_MAX;
        c.valido_hasta = 0;
      }
    }
  }

  void OclusionAbierta(bool abierta) override {
    if (!abierta && consulta_oclusion_ != UINT32_MAX) {
      contexto_->TerminarConsultaOclusion(consulta_oclusion_);
      consulta_oclusion_ = UINT32_MAX;
    }
    oclusion_abierta_ = abierta;
  }

  uint64_t Dibujados() const override { return dibujados_; }

  static constexpr uint64_t kFotogramasSinUsoParaSoltar = 120;
  void AnotarMemoriaDeLaGpu() {
    const auto* instancia = dispositivo_->vulkan_instance();
    if (!instancia) {
      return;
    }
    const auto& ifn = instancia->functions();
    const VkPhysicalDevice fisico = dispositivo_->physical_device();
    const bool hay_presupuesto = dispositivo_->extensions().ext_EXT_memory_budget &&
                                 ifn.vkGetPhysicalDeviceMemoryProperties2 != nullptr;
    VkPhysicalDeviceMemoryBudgetPropertiesEXT presupuesto{};
    presupuesto.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT;
    VkPhysicalDeviceMemoryProperties2 propiedades2{};
    propiedades2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2;
    propiedades2.pNext = hay_presupuesto ? &presupuesto : nullptr;
    if (hay_presupuesto) {
      ifn.vkGetPhysicalDeviceMemoryProperties2(fisico, &propiedades2);
    } else {
      ifn.vkGetPhysicalDeviceMemoryProperties(fisico, &propiedades2.memoryProperties);
    }
    const auto& mp = propiedades2.memoryProperties;
    std::string texto;
    for (uint32_t i = 0; i < mp.memoryHeapCount; ++i) {
      if (!texto.empty()) {
        texto += " | ";
      }
      const bool local = (mp.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) != 0;
      if (hay_presupuesto) {
        texto += fmt::format("monton {}{}: {} MB usados de {} MB presupuestados (tamano {} MB)", i,
                             local ? " (GPU)" : "", presupuesto.heapUsage[i] >> 20,
                             presupuesto.heapBudget[i] >> 20, mp.memoryHeaps[i].size >> 20);
      } else {
        texto += fmt::format("monton {}{}: {} MB", i, local ? " (GPU)" : "",
                             mp.memoryHeaps[i].size >> 20);
      }
    }
    REXLOG_INFO("[nativo] C3 memoria de la GPU: {}{}; la cache de texturas lleva {} MB de {} MB", texto,
                hay_presupuesto ? "" : " (sin VK_EXT_memory_budget: solo tamanos)", bytes_texturas_ >> 20,
                texturas_mb_max_);
    if (pool_texturas_.Activo()) {
      REXLOG_INFO("[nativo] C3 {}", pool_texturas_.Resumen());
    }
  }

  static constexpr uint32_t kSoltarPorFotograma = 4;

  void ExpulsarTexturasSiHaceFalta() {
    const uint64_t limite = uint64_t(std::max(texturas_mb_max_, 0)) << 20;
    if (!limite) {
      return;
    }
    if (bytes_texturas_ > limite / 4 * 3) {
      SoltarUnasPocasFrias();
    }
    if (bytes_texturas_ > limite && fotograma_ >= intento_expulsion_ + 60) {
      intento_expulsion_ = fotograma_;
      SoltarTexturas(limite / 4 * 3, kFotogramasSinUsoParaSoltar, "por encima del limite");
    }
  }

  void SoltarUnasPocasFrias() {
    std::array<std::pair<uint64_t, uint64_t>, kSoltarPorFotograma> elegidas{};
    uint32_t cuantas = 0;
    for (const auto& [clave, textura] : texturas_) {
      if (textura.imagen.imagen == VK_NULL_HANDLE || textura.subir || textura.en_vuelo || textura.huella_trabajo ||
          textura.fotograma == UINT64_MAX ||
          textura.fotograma + kFotogramasSinUsoParaSoltar >= fotograma_) {
        continue;
      }
      if (cuantas < kSoltarPorFotograma) {
        elegidas[cuantas++] = {textura.fotograma, clave};
        continue;
      }
      uint32_t peor = 0;
      for (uint32_t i = 1; i < cuantas; ++i) {
        if (elegidas[i].first > elegidas[peor].first) {
          peor = i;
        }
      }
      if (textura.fotograma < elegidas[peor].first) {
        elegidas[peor] = {textura.fotograma, clave};
      }
    }
    if (cuantas == 0) {
      return;
    }
    std::unordered_set<VkImage> imagenes;
    for (uint32_t i = 0; i < cuantas; ++i) {
      auto it = texturas_.find(elegidas[i].second);
      if (it == texturas_.end()) {
        continue;
      }
      imagenes.insert(it->second.imagen.imagen);
      bytes_texturas_ -= std::min(bytes_texturas_, it->second.bytes);
    }
    SoltarImagenes(imagenes);
    texturas_soltadas_ += imagenes.size();
    soltadas_poco_a_poco_ += imagenes.size();
    if (fotograma_ >= aviso_goteo_ + 600) {
      aviso_goteo_ = fotograma_;
      REXLOG_INFO("[nativo] C3: cache de texturas cerca del limite: se sueltan frias a goteo ({} en total); "
                  "quedan {} texturas y {} MB de {} MB",
                  soltadas_poco_a_poco_, texturas_.size(), bytes_texturas_ >> 20, texturas_mb_max_);
    }
  }

  bool SoltarTexturasPorFaltaDeMemoria() override {
    if (texturas_.empty() || bytes_texturas_ == 0 || soltando_por_falta_de_memoria_) {
      return false;
    }
    soltando_por_falta_de_memoria_ = true;
    bool algo = false;
    if (contexto_ && contexto_->EsperarGpuDelTodo()) {
      algo = SoltarTexturas(bytes_texturas_ / 2, 0, "SIN MEMORIA EN LA GPU") > 0;
    }
    soltando_por_falta_de_memoria_ = false;
    return algo;
  }

  void SoltarImagenes(const std::unordered_set<VkImage>& imagenes) {
    ++generacion_texturas_;
    for (auto it = vistas_.begin(); it != vistas_.end();) {
      if (!imagenes.count(it->second.imagen)) {
        ++it;
        continue;
      }
      EscribirImagen(it->second.monton, it->second.ranura, vacias_[it->second.monton].vista);
      montones_[it->second.monton].libres.push_back(it->second.ranura);
      dfn_.vkDestroyImageView(device_, it->second.vista, nullptr);
      vistas_por_imagen_.erase(it->second.imagen);
      it = vistas_.erase(it);
    }
    for (auto it = texturas_.begin(); it != texturas_.end();) {
      if (!imagenes.count(it->second.imagen.imagen)) {
        ++it;
        continue;
      }
      QuitarContenidoTextura(it->second, it->first);
      DestruirImagen(it->second.imagen);
      it = texturas_.erase(it);
    }
  }

  uint64_t SoltarTexturas(uint64_t objetivo, uint64_t edad_minima, const char* motivo) {
    std::vector<std::pair<uint64_t, uint64_t>> candidatas;
    for (const auto& [clave, textura] : texturas_) {
      if (textura.imagen.imagen != VK_NULL_HANDLE && !textura.subir && !textura.en_vuelo && !textura.huella_trabajo &&
          textura.fotograma != UINT64_MAX &&
          textura.fotograma + edad_minima < fotograma_) {
        candidatas.emplace_back(textura.fotograma, clave);
      }
    }
    std::sort(candidatas.begin(), candidatas.end());
    const uint64_t antes = bytes_texturas_;
    std::unordered_set<VkImage> imagenes;
    for (const auto& [ultimo, clave] : candidatas) {
      if (bytes_texturas_ <= objetivo) {
        break;
      }
      auto it = texturas_.find(clave);
      imagenes.insert(it->second.imagen.imagen);
      bytes_texturas_ -= std::min(bytes_texturas_, it->second.bytes);
    }
    if (imagenes.empty()) {
      return 0;
    }
    SoltarImagenes(imagenes);
    texturas_soltadas_ += imagenes.size();
    REXLOG_INFO("[nativo] C3: cache de texturas {} ({} MB): fuera {} sin usar desde hace mas de {} fotogramas "
                "({} MB); quedan {} texturas y {} MB ({} soltadas en total)",
                motivo, antes >> 20, imagenes.size(), edad_minima,
                (antes - bytes_texturas_) >> 20, texturas_.size(), bytes_texturas_ >> 20, texturas_soltadas_);
    return antes - bytes_texturas_;
  }

  bool BorrarProfundidadEnPase(VkCommandBuffer comandos, const ImagenNativa& imagen,
                               float profundidad, uint32_t stencil) override {
    if (comandos == VK_NULL_HANDLE || imagen.vista == VK_NULL_HANDLE || !imagen.ancho ||
        !imagen.alto) {
      return false;
    }
    TerminarPase();
    uint32_t formatos[5] = {0, 0, 0, 0, uint32_t(imagen.formato)};
    const VkRenderPass pase = PaseDe(formatos, kCargaBorrar);
    if (pase == VK_NULL_HANDLE) {
      return false;
    }
    std::array<VkImageView, 5> vistas{};
    vistas[4] = imagen.vista;
    const VkFramebuffer framebuffer = FramebufferDe(pase, vistas, imagen.ancho, imagen.alto);
    if (framebuffer == VK_NULL_HANDLE) {
      return false;
    }
    VkClearValue borrado{};
    borrado.depthStencil = {profundidad, stencil};
    VkRenderPassBeginInfo inicio{};
    inicio.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
    inicio.renderPass = pase;
    inicio.framebuffer = framebuffer;
    inicio.renderArea.extent = {imagen.ancho, imagen.alto};
    inicio.clearValueCount = 1;
    inicio.pClearValues = &borrado;
    dfn_.vkCmdBeginRenderPass(comandos, &inicio, VK_SUBPASS_CONTENTS_INLINE);
    dfn_.vkCmdEndRenderPass(comandos);
    ++borrados_profundidad_en_pase_;
    return true;
  }

  bool BorrarColorEnPase(VkCommandBuffer comandos, const ImagenNativa& imagen, const VkClearColorValue& color,
                         const VkRect2D& area) override {
    if (comandos == VK_NULL_HANDLE || imagen.vista == VK_NULL_HANDLE || !area.extent.width || !area.extent.height ||
        area.offset.x < 0 || area.offset.y < 0 || uint32_t(area.offset.x) + area.extent.width > imagen.ancho ||
        uint32_t(area.offset.y) + area.extent.height > imagen.alto) {
      return false;
    }
    TerminarPase();
    uint32_t formatos[5] = {uint32_t(imagen.formato), 0, 0, 0, 0};
    const VkRenderPass pase = PaseDe(formatos, kCargaBorrar);
    if (pase == VK_NULL_HANDLE) {
      return false;
    }
    std::array<VkImageView, 5> vistas{};
    vistas[0] = imagen.vista;
    const VkFramebuffer framebuffer = FramebufferDe(pase, vistas, imagen.ancho, imagen.alto);
    if (framebuffer == VK_NULL_HANDLE) {
      return false;
    }
    VkClearValue borrado{};
    borrado.color = color;
    VkRenderPassBeginInfo inicio{};
    inicio.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
    inicio.renderPass = pase;
    inicio.framebuffer = framebuffer;
    inicio.renderArea = area;
    inicio.clearValueCount = 1;
    inicio.pClearValues = &borrado;
    dfn_.vkCmdBeginRenderPass(comandos, &inicio, VK_SUBPASS_CONTENTS_INLINE);
    dfn_.vkCmdEndRenderPass(comandos);
    return true;
  }

  void OlvidarVista(VkImageView vista) override {
    if (vista == VK_NULL_HANDLE || !REXCVAR_GET(nfsmw_nativo_framebuffers_olvidan_vistas)) {
      return;
    }
    const bool a_la_par = framebuffers_vistas_.size() == framebuffers_.size();
    if (!fb_retirar_ && (pase_activo_ || !a_la_par)) {
      fb_retirar_ = true;
      REXLOG_ERROR("[nativo] C6 framebuffers (build 184): DIFERENCIA al destruir la vista {:016X}: {}. Para el resto "
                   "de la sesion los framebuffers afectados se retiran sin destruirlos (se destruyen al cerrar)",
                   uint64_t(reinterpret_cast<uintptr_t>(vista)),
                   pase_activo_ ? "hay un pase abierto (quien destruye la vista no ha enviado el trabajo)"
                                : "la cache y su lista de vistas no van a la par (alguien crea framebuffers por otro "
                                  "camino)");
    }
    uint32_t fuera = 0;
    if (!a_la_par) {
      for (auto& [clave, framebuffer] : framebuffers_) {
        fb_retirados_.push_back(framebuffer);
      }
      fuera = uint32_t(framebuffers_.size());
      framebuffers_.clear();
      framebuffers_vistas_.clear();
    } else {
      for (auto it = framebuffers_vistas_.begin(); it != framebuffers_vistas_.end();) {
        if (std::find(it->second.begin(), it->second.end(), vista) == it->second.end()) {
          ++it;
          continue;
        }
        const auto fb = framebuffers_.find(it->first);
        if (fb != framebuffers_.end()) {
          if (fb_retirar_) {
            fb_retirados_.push_back(fb->second);
          } else {
            dfn_.vkDestroyFramebuffer(device_, fb->second, nullptr);
          }
          framebuffers_.erase(fb);
          ++fuera;
        }
        it = framebuffers_vistas_.erase(it);
      }
    }
    ++fb_vistas_olvidadas_;
    fb_olvidados_ += fuera;
    if (fb_vistas_olvidadas_ <= 16 || (fb_vistas_olvidadas_ & 63) == 0) {
      NFSMW_INFORME_ANILLO("[nativo] C6 framebuffers (build 184): vista {:016X} destruida: {} framebuffers {} con "
                           "ella; quedan {} en la cache ({} vistas y {} framebuffers desde el arranque; {} "
                           "retirados)",
                           uint64_t(reinterpret_cast<uintptr_t>(vista)), fuera,
                           fb_retirar_ ? "retirados (sin destruir)" : "destruidos", framebuffers_.size(),
                           fb_vistas_olvidadas_, fb_olvidados_, fb_retirados_.size());
    }
  }

  void OlvidarImagen(VkImage imagen) override {
    ++generacion_texturas_;
    const auto indice = vistas_por_imagen_.find(imagen);
    if (indice == vistas_por_imagen_.end()) {
      return;
    }
    for (uint64_t clave : indice->second) {
      const auto it = vistas_.find(clave);
      if (it == vistas_.end() || it->second.imagen != imagen) {
        continue;
      }
      EscribirImagen(it->second.monton, it->second.ranura, vacias_[it->second.monton].vista);
      montones_[it->second.monton].libres.push_back(it->second.ranura);
      dfn_.vkDestroyImageView(device_, it->second.vista, nullptr);
      vistas_.erase(it);
    }
    vistas_por_imagen_.erase(indice);
  }

  EstadisticasDibujos Estadisticas() const override {
    EstadisticasDibujos e;
    e.dibujados = dibujados_;
    e.rechazados = rechazados_;
    e.pipelines = pipelines_.size();
    e.texturas = texturas_.size();
    e.subidas_textura = subidas_textura_;
    e.megas_subidos = megas_bytes_ >> 20;
    e.megas_texturas = bytes_texturas_ >> 20;
    e.ms_pipelines = ns_pipelines_ / 1000000;
    e.pases = pases_empezados_;
    e.envios_llenos = envios_llenos_;
    e.ns_envios_llenos = ns_envios_llenos_;
    e.bytes_vertices = bytes_vertices_;
    e.dedupe_aciertos = dedupe_.aciertos();
    e.dedupe_bytes = dedupe_.bytes_ahorrados();
    e.dedupe_colisiones = dedupe_.colisiones();
    e.bytes_indices = bytes_indices_subidos_;
    e.samplers = samplers_preparados_;
    e.samplers_cache = samplers_cache_ + samplers_cache_fetch_;
    e.ns_pases = ns_pases_;
    e.ns_vertices = ns_vertices_;
    e.entradas_calculadas = entradas_calculadas_;
    e.ns_entradas = ns_entradas_;
    e.entradas_reutilizadas = entradas_reutilizadas_ + entradas_cache_aciertos_;
    e.pases_por_generacion = pases_por_generacion_;
    e.pases_por_destino = pases_por_destino_;
    e.pases_reanudados = pases_reanudados_;
    e.ns_render_pass = ns_render_pass_;
    e.texels_pases = texels_pases_;
    e.texels_por_categoria = texels_por_categoria_;
    e.dibujos_por_categoria = dibujos_por_categoria_;
    e.dibujos_ps_inutil = dibujos_ps_inutil_;
    e.dibujos_ps_necesario = dibujos_ps_necesario_;
    e.sombras_alfa_activa = sombras_alfa_activa_;
    e.sombras_alfa_apagada = sombras_alfa_apagada_;
    e.triangulos_por_categoria = triangulos_por_categoria_;
    e.pases_por_categoria = pases_por_categoria_;
    e.envios = envios_;
    e.envios_ubo = envios_ubo_;
    e.compartidas_miradas = compartidas_miradas_;
    e.compartidas_cambiadas = compartidas_cambiadas_;
    e.bytes_repetidos_fotograma = bytes_repetidos_fotograma_;
    e.bytes_iguales_anterior = bytes_iguales_anterior_;
    e.ns_hash_vertices = ns_hash_vertices_;
    e.causas.assign(causas_.begin(), causas_.end());
    e.etapas_ns = etapas_ns_;
    e.escena_con_descarte = escena_con_descarte_;
    e.escena_sin_descarte = escena_sin_descarte_;
    e.dibujados_cronometrados = dibujados_cronometrados_;
    e.vegetacion_pronto = dibujos_vegetacion_pronto_;
    std::sort(e.causas.begin(), e.causas.end(),
              [](const auto& a, const auto& b) { return a.second > b.second; });
    return e;
  }

 private:
  bool Rechazar(uint32_t causa, const char* texto) {
    ++rechazados_;
    ++causas_[causa];
    ultima_causa_ = causa;
    Avisar(causa, texto);
    return false;
  }

  void Avisar(uint32_t causa, const char* texto) {
    if (avisados_.insert(causa).second) {
      REXLOG_WARN("[nativo] C6: {} (causa {})", texto, causa);
    }
  }

  void DecidirEnlaces() {
    const bool pedido = REXCVAR_GET(nfsmw_nativo_texturas_enlace_hilo);
    enlaces_prioridad_ = std::clamp<int32_t>(REXCVAR_GET(nfsmw_nativo_texturas_enlace_hilo_prioridad), 0x2C, 0x3B);
    enlaces_fase_ = pedido ? kEnlacesMirando : kEnlacesApagado;
    REXLOG_INFO("[nativo] C3: enlace de las texturas nuevas en un hilo aparte (nfsmw_nativo_texturas_enlace_hilo) = {}",
                pedido ? fmt::format("SI, prioridad {:#x}; fase MIRANDO: las {} primeras esperan su enlace al momento "
                                     "(solo texturas del pool, que esta {})",
                                     enlaces_prioridad_, kEnlacesAComprobar,
                                     pool_texturas_.Activo() ? "encendido" : "APAGADO: no se usara")
                       : std::string("no, en el hilo del anillo como siempre"));
  }

  void ApagarEnlaces(const std::string& motivo) {
    if (enlaces_fase_ == kEnlacesApagado) {
      return;
    }
    enlaces_fase_ = kEnlacesApagado;
    REXLOG_ERROR("[nativo] C3: hilo de enlaces de texturas APAGADO para el resto de la sesion: {}. Las texturas nuevas "
                 "vuelven a crearse enteras en el hilo del anillo ({} enlazadas en el hilo, {} fallidas, {} vistas y {} "
                 "copias aplazadas)",
                 motivo, enlaces_hilo_total_, enlaces_fallidos_, vistas_aplazadas_, copias_aplazadas_);
  }

  bool EncolarEnlace(VkImage imagen, VkDeviceMemory memoria, VkDeviceSize offset, uint64_t& ticket) {
    if (!enlaces_hilo_.joinable()) {
      try {
        enlaces_hilo_ = std::thread([this] { BucleEnlaces(); });
      } catch (const std::system_error& error) {
        ApagarEnlaces(fmt::format("DIFERENCIA: no se pudo crear el hilo ({})", error.what()));
        return false;
      }
    }
    bool avisar = false;
    {
      std::lock_guard<std::mutex> cerrojo(enlaces_mutex_);
      if (enlaces_pedidos_ - enlaces_recogidos_ >= kColaEnlaces) {
        ++enlaces_cola_llena_;
        return false;
      }
      PeticionEnlace& peticion = cola_enlaces_[enlaces_pedidos_ & (kColaEnlaces - 1)];
      peticion.imagen = imagen;
      peticion.memoria = memoria;
      peticion.offset = offset;
      peticion.resultado = VK_NOT_READY;
      peticion.ns = 0;
      ticket = enlaces_pedidos_++;
      avisar = enlaces_durmiendo_;
    }
    if (avisar) {
      enlaces_cv_.notify_one();
    }
    return true;
  }

  void BucleEnlaces() {
    rex::thread::set_current_thread_name("NFSMW enlaces de texturas");
#if REX_PLATFORM_SWITCH
    const bool prioridad_ok = RexSwitchSetCurrentThreadPriorityOk(int(enlaces_prioridad_));
#else
    const bool prioridad_ok = true;
#endif
    std::unique_lock<std::mutex> cerrojo(enlaces_mutex_);
    enlaces_prioridad_ok_ = prioridad_ok;
    for (;;) {
      if (enlaces_hechos_ == enlaces_pedidos_) {
        if (enlaces_parar_) {
          return;
        }
        if (enlaces_esperando_) {
          enlaces_hechos_cv_.notify_one();
        }
        enlaces_durmiendo_ = true;
        enlaces_cv_.wait(cerrojo, [this] { return enlaces_parar_ || enlaces_hechos_ != enlaces_pedidos_; });
        enlaces_durmiendo_ = false;
        continue;
      }
      PeticionEnlace& peticion = cola_enlaces_[enlaces_hechos_ & (kColaEnlaces - 1)];
      const VkImage imagen = peticion.imagen;
      const VkDeviceMemory memoria = peticion.memoria;
      const VkDeviceSize offset = peticion.offset;
      cerrojo.unlock();
      const auto antes = std::chrono::steady_clock::now();
      const VkResult resultado = dfn_.vkBindImageMemory(device_, imagen, memoria, offset);
      const uint64_t ns = uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                       std::chrono::steady_clock::now() - antes)
                                       .count());
      cerrojo.lock();
      peticion.resultado = resultado;
      peticion.ns = ns;
      ns_enlaces_hilo_ += ns;
      ns_enlace_peor_ = std::max(ns_enlace_peor_, ns);
      ++enlaces_hechos_;
      if (enlaces_esperando_) {
        enlaces_hechos_cv_.notify_one();
      }
    }
  }

  void PararEnlaces() {
    if (!enlaces_hilo_.joinable()) {
      return;
    }
    {
      std::lock_guard<std::mutex> cerrojo(enlaces_mutex_);
      enlaces_parar_ = true;
    }
    enlaces_cv_.notify_one();
    enlaces_hilo_.join();
    REXLOG_INFO("[nativo] C3: hilo de enlaces de texturas parado ({} enlazadas en el hilo, {} fallidas, {} vistas y {} "
                "copias aplazadas, {} ranuras perdidas)",
                enlaces_hilo_total_, enlaces_fallidos_, vistas_aplazadas_, copias_aplazadas_, ranuras_perdidas_);
  }

  void EsperarEnlaces(uint64_t objetivo) {
    std::unique_lock<std::mutex> cerrojo(enlaces_mutex_);
    if (enlaces_hechos_ >= objetivo) {
      return;
    }
    const auto antes = std::chrono::steady_clock::now();
    enlaces_esperando_ = true;
    if (enlaces_durmiendo_) {
      enlaces_cv_.notify_one();
    }
    int segundos = 0;
    while (!enlaces_hechos_cv_.wait_for(cerrojo, std::chrono::seconds(2),
                                        [this, objetivo] { return enlaces_hechos_ >= objetivo; })) {
      segundos += 2;
      enlaces_atascado_ = true;
      REXLOG_ERROR("[nativo] C3: el hilo del anillo lleva {} s esperando los enlaces de texturas: objetivo {}, hechos "
                   "{}, pedidos {}; el hilo esta {}",
                   segundos, objetivo, enlaces_hechos_, enlaces_pedidos_,
                   enlaces_durmiendo_ ? "DORMIDO (aviso perdido)" : "despierto (un ioctl que no vuelve)");
    }
    enlaces_esperando_ = false;
    cerrojo.unlock();
    const uint64_t ns = uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                     std::chrono::steady_clock::now() - antes)
                                     .count());
    ns_espera_enlaces_total_ += ns;
    ns_espera_enlaces_informe_ += ns;
    ns_espera_enlaces_peor_ = std::max(ns_espera_enlaces_peor_, ns);
    ++esperas_enlaces_informe_;
    nfsmw::esperas::g_ns_esperando_enlaces.fetch_add(ns, std::memory_order_relaxed);
  }

  bool CrearTexturaEnHilo(Textura& textura, VkFormat formato, uint32_t ancho, uint32_t alto, uint32_t capas,
                          uint32_t fondo, uint32_t niveles) {
    if (enlaces_fase_ == kEnlacesSinDecidir) {
      DecidirEnlaces();
    }
    if (enlaces_fase_ == kEnlacesApagado || !pool_texturas_.Activo() || prueba_sin_memoria_cada_ > 0) {
      return false;
    }
    const VkImageCreateInfo info = InfoImagenTextura(formato, ancho, alto, capas, fondo, niveles);
    VkImage imagen = VK_NULL_HANDLE;
    if (dfn_.vkCreateImage(device_, &info, nullptr, &imagen) != VK_SUCCESS) {
      return false;
    }
    VkMemoryRequirements req{};
    dfn_.vkGetImageMemoryRequirements(device_, imagen, &req);
    VkDeviceMemory bloque = VK_NULL_HANDLE;
    VkDeviceSize offset = 0;
    uint32_t id_bloque = 0xFFFFFFFFu;
    if (!pool_texturas_.Reservar(req, bloque, offset, id_bloque)) {
      dfn_.vkDestroyImage(device_, imagen, nullptr);
      return false;
    }
    uint64_t ticket = 0;
    if (!EncolarEnlace(imagen, bloque, offset, ticket)) {
      dfn_.vkDestroyImage(device_, imagen, nullptr);
      pool_texturas_.Liberar(id_bloque);
      return false;
    }
    textura.imagen.imagen = imagen;
    textura.imagen.memoria = VK_NULL_HANDLE;
    textura.imagen.pool_bloque = id_bloque;
    textura.imagen.ancho = ancho;
    textura.imagen.alto = alto;
    textura.imagen.formato = formato;
    textura.imagen.preparada = false;
    TexturaEnVuelo vuelo;
    vuelo.textura = &textura;
    vuelo.ticket = ticket;
    vuelo.imagen = imagen;
    vuelo.formato = formato;
    vuelo.ancho = ancho;
    vuelo.alto = alto;
    vuelo.capas = capas;
    vuelo.fondo = fondo;
    vuelo.niveles = niveles;
    en_vuelo_.push_back(vuelo);
    textura.en_vuelo = uint32_t(en_vuelo_.size());
    imagenes_en_vuelo_.insert(imagen);
    if (enlaces_fase_ == kEnlacesMirando) {
      RecogerEnlaces(true);
      if (textura.imagen.imagen == VK_NULL_HANDLE) {
        return false;
      }
      if (++enlaces_comprobados_ >= kEnlacesAComprobar && enlaces_fase_ == kEnlacesMirando) {
        enlaces_fase_ = kEnlacesAplicando;
        uint64_t ns_hilo = 0;
        bool prioridad_ok = true;
        {
          std::lock_guard<std::mutex> cerrojo(enlaces_mutex_);
          ns_hilo = ns_enlaces_hilo_;
          prioridad_ok = enlaces_prioridad_ok_;
        }
        REXLOG_INFO("[nativo] C3: hilo de enlaces de texturas: {} enlaces con espera inmediata y ninguno fallido ({:.0f} "
                    "us de media dentro de vkBindImageMemory; el anillo espero {:.0f} us de media por textura). Pasa a "
                    "fase APLICANDO: la espera va antes de cada envio{}",
                    enlaces_comprobados_, double(ns_hilo) / 1e3 / double(enlaces_comprobados_),
                    double(ns_espera_enlaces_total_) / 1e3 / double(enlaces_comprobados_),
                    prioridad_ok ? "" : " (el kernel NO acepto la prioridad del hilo)");
      }
    }
    return true;
  }

  uint32_t RanuraVistaEnVuelo(uint64_t clave, VkImage imagen, VkFormat formato, uint32_t swizzle,
                              uint16_t swizzle_host, uint32_t monton) {
    Vista vista;
    vista.imagen = imagen;
    vista.monton = monton;
    vista.ranura = ReservarRanura(monton);
    if (!vista.ranura) {
      Avisar(35, "monton de texturas lleno");
      return 0;
    }
    vistas_.emplace(clave, vista);
    vistas_por_imagen_[imagen].push_back(clave);
    VistaEnVuelo aplazada;
    aplazada.clave = clave;
    aplazada.imagen = imagen;
    aplazada.formato = formato;
    aplazada.swizzle = swizzle;
    aplazada.swizzle_host = swizzle_host;
    aplazada.monton = monton;
    aplazada.ranura = vista.ranura;
    vistas_en_vuelo_.push_back(aplazada);
    ++vistas_aplazadas_;
    ++vistas_aplazadas_informe_;
    return vista.ranura;
  }

  bool AplazarCopia(Textura& textura, VkDeviceSize offset, VkCommandBuffer subida) {
    const size_t indice = size_t(textura.en_vuelo) - 1;
    if (indice >= en_vuelo_.size() || en_vuelo_[indice].textura != &textura || en_vuelo_[indice].copia) {
      ApagarEnlaces(fmt::format("DIFERENCIA: indice de textura en vuelo incoherente ({} de {})", indice,
                                en_vuelo_.size()));
      return false;
    }
    TexturaEnVuelo& vuelo = en_vuelo_[indice];
    vuelo.copia = true;
    vuelo.copia_offset = offset;
    vuelo.copia_epoca = epoca_subida_;
    vuelo.copia_comandos = subida;
    ++copias_aplazadas_;
    ++copias_aplazadas_informe_;
    return true;
  }

  void MoverVistasEnVuelo(VkImage vieja, VkImage nueva) {
    if (vieja == nueva) {
      return;
    }
    std::vector<uint64_t> claves;
    for (VistaEnVuelo& aplazada : vistas_en_vuelo_) {
      if (aplazada.imagen != vieja) {
        continue;
      }
      const auto it = vistas_.find(aplazada.clave);
      if (it == vistas_.end()) {
        continue;
      }
      Vista vista = it->second;
      vistas_.erase(it);
      vista.imagen = nueva;
      aplazada.imagen = nueva;
      if (nueva != VK_NULL_HANDLE) {
        aplazada.clave = ClaveVista(nueva, aplazada.swizzle, aplazada.swizzle_host, aplazada.monton);
      }
      if (!vistas_.emplace(aplazada.clave, vista).second) {
        aplazada.clave = 0;
        continue;
      }
      claves.push_back(aplazada.clave);
    }
    vistas_por_imagen_.erase(vieja);
    if (nueva != VK_NULL_HANDLE && !claves.empty()) {
      auto& lista = vistas_por_imagen_[nueva];
      lista.insert(lista.end(), claves.begin(), claves.end());
    }
  }

  void RecogerEnlaces(bool con_copias) {
    if (en_vuelo_.empty() || recogiendo_enlaces_) {
      return;
    }
    recogiendo_enlaces_ = true;
    const auto inicio = std::chrono::steady_clock::now();
    const uint64_t espera_antes = ns_espera_enlaces_total_;
    const uint64_t objetivo = en_vuelo_.back().ticket + 1;
    EsperarEnlaces(objetivo);
    if (enlaces_atascado_) {
      enlaces_atascado_ = false;
      ApagarEnlaces("DIFERENCIA: una espera de mas de 2 s al hilo (ver las lineas de arriba)");
    }
    {
      std::lock_guard<std::mutex> cerrojo(enlaces_mutex_);
      for (TexturaEnVuelo& vuelo : en_vuelo_) {
        vuelo.resultado = cola_enlaces_[vuelo.ticket & (kColaEnlaces - 1)].resultado;
      }
      enlaces_recogidos_ = objetivo;
    }
    for (TexturaEnVuelo& vuelo : en_vuelo_) {
      Textura& textura = *vuelo.textura;
      imagenes_en_vuelo_.erase(vuelo.imagen);
      textura.en_vuelo = 0;
      if (vuelo.resultado == VK_SUCCESS) {
        ++enlaces_hilo_total_;
        ++enlaces_hilo_informe_;
        nfsmw::esperas::g_texturas_enlazadas_hilo.fetch_add(1, std::memory_order_relaxed);
        continue;
      }
      ++enlaces_fallidos_;
      ApagarEnlaces(fmt::format("DIFERENCIA: vkBindImageMemory devolvio {} en el hilo para una textura de {}x{} ({} "
                                "niveles, {} capas)",
                                int32_t(vuelo.resultado), vuelo.ancho, vuelo.alto, vuelo.niveles, vuelo.capas));
      dfn_.vkDestroyImage(device_, vuelo.imagen, nullptr);
      pool_texturas_.Liberar(textura.imagen.pool_bloque);
      textura.imagen.imagen = VK_NULL_HANDLE;
      textura.imagen.pool_bloque = 0xFFFFFFFFu;
      if (!CrearTextura(textura.imagen, vuelo.formato, vuelo.ancho, vuelo.alto, vuelo.capas, vuelo.fondo,
                        vuelo.niveles, false)) {
        textura.imagen = ImagenNativa{};
        bytes_texturas_ -= std::min(bytes_texturas_, textura.bytes);
        textura.bytes = 0;
      }
      MoverVistasEnVuelo(vuelo.imagen, textura.imagen.imagen);
    }
    for (const VistaEnVuelo& aplazada : vistas_en_vuelo_) {
      const auto it = aplazada.clave ? vistas_.find(aplazada.clave) : vistas_.end();
      if (it != vistas_.end() && it->second.imagen != VK_NULL_HANDLE &&
          CrearVistaTextura(it->second.imagen, aplazada.formato, aplazada.swizzle, aplazada.swizzle_host,
                            aplazada.monton, it->second.vista) == VK_SUCCESS) {
        EscribirImagen(aplazada.monton, aplazada.ranura, it->second.vista);
        continue;
      }
      EscribirImagen(aplazada.monton, aplazada.ranura, vacias_[aplazada.monton].vista);
      if (it != vistas_.end()) {
        vistas_.erase(it);
      }
      ++ranuras_perdidas_;
      Avisar(34, "no se pudo crear la vista de una textura");
    }
    vistas_en_vuelo_.clear();
    VkCommandBuffer subida = VK_NULL_HANDLE;
    for (const TexturaEnVuelo& vuelo : en_vuelo_) {
      if (!vuelo.copia) {
        continue;
      }
      Textura& textura = *vuelo.textura;
      if (textura.imagen.imagen == VK_NULL_HANDLE) {
        continue;
      }
      if (con_copias && subida == VK_NULL_HANDLE) {
        subida = contexto_->ComandosSubida();
      }
      if (!con_copias || subida == VK_NULL_HANDLE || subida != vuelo.copia_comandos ||
          vuelo.copia_epoca != epoca_subida_) {
        ApagarEnlaces(fmt::format("DIFERENCIA: una copia aplazada ya no puede ir en su bufer de subida (epoca {} "
                                  "frente a {}, {})",
                                  vuelo.copia_epoca, epoca_subida_,
                                  con_copias ? "otro bufer de subida" : "recogida al cambiar de bufer"));
        textura.imagen.preparada = false;
        textura.siguiente = 0;
        continue;
      }
      if (!textura.imagen.preparada) {
        Barrera(subida, textura.imagen.imagen, textura.capas);
        textura.imagen.preparada = true;
      }
      GrabarCopiaTextura(subida, textura, vuelo.copia_offset);
    }
    en_vuelo_.clear();
    recogiendo_enlaces_ = false;
    if (!midiendo_creacion_) {
      const uint64_t ns = uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                       std::chrono::steady_clock::now() - inicio)
                                       .count());
      const uint64_t espera = ns_espera_enlaces_total_ - espera_antes;
      const uint64_t propio = ns > espera ? ns - espera : 0;
      nfsmw::esperas::g_ns_crear_texturas.fetch_add(propio, std::memory_order_relaxed);
      ns_crear_informe_ += propio;
    }
  }

  void ComprobarEnlacesAlCambiarDeBufer() {
    for (const TexturaEnVuelo& vuelo : en_vuelo_) {
      if (vuelo.copia) {
        RecogerEnlaces(false);
        return;
      }
    }
  }

  void InformeEnlaces() {
    if (enlaces_fase_ == kEnlacesSinDecidir) {
      return;
    }
    const auto ahora = std::chrono::steady_clock::now();
    if (ahora - informe_enlaces_ < std::chrono::seconds(10)) {
      return;
    }
    informe_enlaces_ = ahora;
    uint64_t ns_hilo = 0;
    uint64_t peor_hilo = 0;
    uint64_t cola_llena = 0;
    bool prioridad_ok = true;
    {
      std::lock_guard<std::mutex> cerrojo(enlaces_mutex_);
      ns_hilo = ns_enlaces_hilo_ - ns_enlaces_hilo_previo_;
      ns_enlaces_hilo_previo_ = ns_enlaces_hilo_;
      peor_hilo = ns_enlace_peor_;
      ns_enlace_peor_ = 0;
      cola_llena = enlaces_cola_llena_ - cola_llena_previa_;
      cola_llena_previa_ = enlaces_cola_llena_;
      prioridad_ok = enlaces_prioridad_ok_;
    }
    const uint64_t creadas = texturas_creadas_ - creadas_informe_previas_;
    creadas_informe_previas_ = texturas_creadas_;
    if (creadas || enlaces_hilo_informe_ || esperas_enlaces_informe_) {
      static constexpr const char* kFases[] = {"apagada", "MIRANDO", "APLICANDO"};
      NFSMW_INFORME_ANILLO(
          "[nativo] C3 texturas nuevas (build 184), ultimos 10 s: {} creadas, {} con el enlace en el hilo; el anillo "
          "gasto {:.1f} ms creando y espero al hilo {:.1f} ms en {} veces (peor {:.2f} ms); el hilo, {:.1f} ms dentro de "
          "vkBindImageMemory (media {:.0f} us, peor {:.2f} ms); {} vistas y {} copias aplazadas; {} por la ruta de "
          "siempre con la cola llena; fase {}{}",
          creadas, enlaces_hilo_informe_, double(ns_crear_informe_) / 1e6, double(ns_espera_enlaces_informe_) / 1e6,
          esperas_enlaces_informe_, double(ns_espera_enlaces_peor_) / 1e6, double(ns_hilo) / 1e6,
          enlaces_hilo_informe_ ? double(ns_hilo) / 1e3 / double(enlaces_hilo_informe_) : 0.0,
          double(peor_hilo) / 1e6, vistas_aplazadas_informe_, copias_aplazadas_informe_, cola_llena,
          kFases[std::clamp<int32_t>(enlaces_fase_, 0, 2)], prioridad_ok ? "" : " (el kernel NO acepto la prioridad)");
    }
    if (enlaces_fase_ == kEnlacesAplicando && enlaces_hilo_informe_ >= 16) {
      informes_sin_compensar_ = ns_espera_enlaces_informe_ > ns_hilo ? informes_sin_compensar_ + 1 : 0;
      if (informes_sin_compensar_ >= 3) {
        ApagarEnlaces(fmt::format("no compensa: en 3 informes seguidos el anillo espero al hilo mas de lo que el hilo "
                                  "tardo en enlazar (el ultimo, {:.1f} ms de espera por {:.1f} ms de enlaces)",
                                  double(ns_espera_enlaces_informe_) / 1e6, double(ns_hilo) / 1e6));
      }
    }
    enlaces_hilo_informe_ = 0;
    esperas_enlaces_informe_ = 0;
    ns_espera_enlaces_informe_ = 0;
    ns_espera_enlaces_peor_ = 0;
    ns_crear_informe_ = 0;
    vistas_aplazadas_informe_ = 0;
    copias_aplazadas_informe_ = 0;
  }

  struct LecturaHuella {
    uint64_t origen = 0;
    uint64_t fila_bytes = 0;
    size_t destino = 0;
    uint32_t pitch_bloques = 0;
    uint32_t ox = 0;
    uint32_t oy = 0;
    uint32_t bx = 0;
    uint32_t by = 0;
    uint32_t bx_host = 0;
    bool mosaico = false;
    bool comprobar = false;
  };
  struct TrabajoHuella {
    Textura* textura = nullptr;
    uint64_t clave = 0;
    uint64_t secuencia = 0;
    uint64_t inst_base = 0;
    uint64_t bytes_base = 0;
    uint64_t inst_mips = 0;
    uint64_t bytes_mips = 0;
    size_t bytes_datos = 0;
    uint8_t* destino = nullptr;
    uint64_t epoca = 0;
    uint32_t lectura_inicio = 0;
    uint32_t lecturas = 0;
    uint32_t bytes_bloque = 1;
    uint32_t log2_bloque = 0;
    uint32_t unidad_orden = 0;
    uint32_t orden = 0;
    uint32_t direccion = 0;
    uint32_t ancho = 0;
    uint32_t alto = 0;
    uint32_t formato = 0;
    bool rapido = false;
    bool comprobar_orden = false;
    bool comparar = false;
    bool aviso_niveles = false;
    bool aviso_ordenes = false;
    int32_t estado = 0;
    bool por_anillo = false;
    bool orden_distinto = false;
    uint32_t niveles_distintos = 0;
    std::array<uint32_t, 5> distinto{};
    uint64_t huella_cruda = 0;
    uint64_t huella_datos = 0;
    uint64_t ns_huella = 0;
    uint64_t ns_resto = 0;
  };
  struct ComparacionHuella {
    uint64_t cruda = 0;
    uint64_t datos = 0;
    bool anotada = false;
  };
  static constexpr size_t kLecturasPorTextura = 6 * 16;
  static constexpr uint32_t kLecturasHuella = 8192;
  static constexpr uint64_t kColaHuellas = 256;
  static constexpr uint32_t kTrabajoHuellaPublicado = 0xFFFFFFFFu;
  static constexpr int32_t kTrabajoPendiente = 1;
  static constexpr int32_t kTrabajoEnHilo = 2;
  static constexpr int32_t kTrabajoEnAnillo = 3;
  static constexpr int32_t kTrabajoHecho = 4;
  static constexpr int32_t kHuellasSinDecidir = -1;
  static constexpr int32_t kHuellasApagado = 0;
  static constexpr int32_t kHuellasMirando = 1;
  static constexpr int32_t kHuellasAplicando = 2;
  static constexpr uint64_t kHuellasAComprobar = 64;
  static constexpr uint64_t kComprobarHuellaUnaDeCada = 128;

  void DecidirHuellas() {
    const bool pedido = REXCVAR_GET(nfsmw_nativo_texturas_huella_hilo);
    huellas_prioridad_ = std::clamp<int32_t>(REXCVAR_GET(nfsmw_nativo_texturas_huella_hilo_prioridad), 0x2C, 0x3B);
    huellas_nucleo_pedido_ = std::clamp<int32_t>(REXCVAR_GET(nfsmw_nativo_texturas_huella_hilo_nucleo), -2, 2);
    instantaneas_bytes_ = uint64_t(std::clamp<int32_t>(REXCVAR_GET(nfsmw_nativo_texturas_huella_hilo_mb), 4, 64))
                          << 20;
    huellas_fase_ = pedido ? kHuellasMirando : kHuellasApagado;
    REXLOG_INFO("[nativo] C3: huella y desenmosaicado de las texturas nuevas en un hilo aparte "
                "(nfsmw_nativo_texturas_huella_hilo) = {}",
                pedido ? fmt::format("SI, prioridad {:#x}, {} MB de instantaneas; fase MIRANDO: las {} primeras van "
                                     "tambien por el camino de siempre y se comparan",
                                     huellas_prioridad_, instantaneas_bytes_ >> 20, kHuellasAComprobar)
                       : std::string("no, en el hilo del anillo como siempre"));
  }

  void ApagarHuellas(const std::string& motivo) {
    if (huellas_fase_ == kHuellasApagado) {
      return;
    }
    huellas_fase_ = kHuellasApagado;
    REXLOG_ERROR("[nativo] C3: hilo de huellas de texturas APAGADO para el resto de la sesion: {}. Las texturas nuevas "
                 "vuelven a prepararse enteras en el hilo del anillo ({} hechas por el hilo, {} por el anillo, {} "
                 "comparadas)",
                 motivo, huellas_hilo_total_, huellas_anillo_total_, huellas_comparadas_);
  }

  static bool PlanearLecturaHuella(std::array<LecturaHuella, kLecturasPorTextura>& lecturas, uint32_t& n,
                                   uint64_t direccion, bool mosaico, uint32_t pitch_bloques, uint64_t fila_bytes,
                                   const FormatoTextura& tf, uint32_t ox, uint32_t oy, uint32_t bx, uint32_t by,
                                   uint32_t bx_host, size_t destino, uint64_t rango_inicio, uint64_t rango_bytes,
                                   uint64_t en_copia) {
    if (!bx || !by) {
      return true;
    }
    const uint32_t log2 = tf.bytes >= 16 ? 4 : tf.bytes >= 8 ? 3 : tf.bytes >= 4 ? 2 : tf.bytes >= 2 ? 1 : 0;
    const uint64_t holgado =
        mosaico ? uint64_t(std::max<int64_t>(DesplazamientoMosaico2D(int32_t((ox + bx + 31) & ~31u),
                                                                     int32_t((oy + by + 31) & ~31u), pitch_bloques,
                                                                     log2),
                                             0))
                : fila_bytes * (oy + by - 1) + uint64_t(ox + bx) * tf.bytes;
    if (direccion + holgado > kMemoriaFisica) {
      return false;
    }
    const uint64_t leido =
        mosaico ? uint64_t(std::max<int64_t>(DesplazamientoMosaico2D(int32_t((ox + bx - 1) & ~31u),
                                                                     int32_t((oy + by - 1) & ~31u), pitch_bloques,
                                                                     log2),
                                             0)) +
                      (log2 == 0 ? 0xA00u : log2 == 1 ? 0xC00u : (0x400u << log2))
                : fila_bytes * (oy + by - 1) + uint64_t(ox + bx) * tf.bytes;
    if (n >= lecturas.size() || direccion < rango_inicio || direccion + leido > rango_inicio + rango_bytes) {
      return false;
    }
    LecturaHuella& l = lecturas[n++];
    l.origen = en_copia + (direccion - rango_inicio);
    l.fila_bytes = fila_bytes;
    l.destino = destino;
    l.pitch_bloques = pitch_bloques;
    l.ox = ox;
    l.oy = oy;
    l.bx = bx;
    l.by = by;
    l.bx_host = bx_host;
    l.mosaico = mosaico;
    l.comprobar = false;
    return true;
  }

  bool PlanearHuella(Textura& textura, uint64_t clave, uint32_t n_lecturas, const uint8_t* crudo_base,
                     uint64_t extension, const uint8_t* crudo_mips, uint64_t extension_mips, const FormatoTextura& tf,
                     uint32_t orden, size_t bytes_datos, const std::array<size_t, 16>& desplazamientos,
                     uint32_t direccion, uint32_t ancho, uint32_t alto, uint32_t formato, VkDeviceSize& bytes_subida) {
    comparacion_textura_ = nullptr;
    if (huellas_fase_ == kHuellasSinDecidir) {
      DecidirHuellas();
    }
    if (huellas_fase_ == kHuellasApagado || textura.huella_trabajo != 0 ||
        (huellas_fase_ == kHuellasMirando &&
         huellas_comparaciones_planeadas_ >= kHuellasAComprobar + huellas_sin_comparar_)) {
      return false;
    }
    if (!instantaneas_) {
      instantaneas_.reset(new (std::nothrow) uint8_t[size_t(instantaneas_bytes_)]);
      lecturas_huella_.reset(new (std::nothrow) LecturaHuella[kLecturasHuella]);
      if (!instantaneas_ || !lecturas_huella_) {
        instantaneas_.reset();
        lecturas_huella_.reset();
        ApagarHuellas(fmt::format("DIFERENCIA: no hay memoria para {} MB de instantaneas", instantaneas_bytes_ >> 20));
        return false;
      }
    }
    const uint64_t inst_base = (instantaneas_usado_ + 63) & ~uint64_t(63);
    const uint64_t inst_mips = inst_base + ((extension + 63) & ~uint64_t(63));
    const uint64_t en_cola = huellas_publicados_ - huellas_recogidos_ + huellas_planeadas_pendientes_;
    if (en_cola >= kColaHuellas || lecturas_usadas_ + n_lecturas > kLecturasHuella ||
        inst_mips + extension_mips > instantaneas_bytes_) {
      ++huellas_sin_sitio_informe_;
      return false;
    }
    const bool comparar =
        huellas_fase_ == kHuellasMirando || (++huellas_nuevas_aplicando_ % kComprobarHuellaUnaDeCada) == 0;
    const auto antes_copia = std::chrono::steady_clock::now();
    std::memcpy(instantaneas_.get() + inst_base, crudo_base, size_t(extension));
    if (extension_mips) {
      std::memcpy(instantaneas_.get() + inst_mips, crudo_mips, size_t(extension_mips));
    }
    const uint64_t ns_copia = uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                           std::chrono::steady_clock::now() - antes_copia)
                                           .count());
    instantaneas_usado_ = inst_mips + extension_mips;
    ns_instantaneas_informe_ += ns_copia;
    bytes_instantaneas_informe_ += extension + extension_mips;
    nfsmw::esperas::g_ns_huella_instantanea.fetch_add(ns_copia, std::memory_order_relaxed);
    const uint32_t log2 = tf.bytes >= 16 ? 4 : tf.bytes >= 8 ? 3 : tf.bytes >= 4 ? 2 : tf.bytes >= 2 ? 1 : 0;
    TrabajoHuella t;
    t.textura = &textura;
    t.clave = clave;
    t.inst_base = inst_base;
    t.bytes_base = extension;
    t.inst_mips = inst_mips;
    t.bytes_mips = extension_mips;
    t.bytes_datos = bytes_datos;
    t.lectura_inicio = lecturas_usadas_;
    t.lecturas = n_lecturas;
    t.bytes_bloque = tf.bytes;
    t.log2_bloque = log2;
    t.unidad_orden = tf.unidad_orden;
    t.orden = orden;
    t.direccion = direccion;
    t.ancho = ancho;
    t.alto = alto;
    t.formato = formato;
    t.rapido = mosaico_rapido_ > 0;
    t.comparar = comparar;
    for (uint32_t i = 0; i < n_lecturas; ++i) {
      LecturaHuella l = lecturas_plan_[i];
      l.origen += inst_base;
      if (!comparar && l.mosaico && t.rapido && tf.bytes == (1u << log2)) {
        ++niveles_vistos_;
        l.comprobar = niveles_vistos_ <= kNivelesAComprobar || niveles_vistos_ % kComprobarUnaDeCada == 0;
        if (l.comprobar && ++niveles_comprobados_ == kNivelesAComprobar) {
          t.aviso_niveles = true;
        }
      }
      lecturas_huella_[lecturas_usadas_ + i] = l;
    }
    lecturas_usadas_ += n_lecturas;
    if (!comparar && t.rapido && orden != 0 && (tf.unidad_orden == 2 || tf.unidad_orden == 4)) {
      ++ordenes_vistos_;
      t.comprobar_orden = ordenes_vistos_ <= kNivelesAComprobar || ordenes_vistos_ % kComprobarUnaDeCada == 0;
      if (t.comprobar_orden && ++ordenes_comprobados_ == kNivelesAComprobar) {
        t.aviso_ordenes = true;
      }
    }
    ++huellas_planeadas_informe_;
    if (comparar) {
      ++huellas_comparaciones_planeadas_;
      ++huellas_comparacion_informe_;
      const uint64_t secuencia = PublicarTrabajoHuella(t, nullptr);
      comparaciones_huella_[secuencia & (kColaHuellas - 1)] = ComparacionHuella{};
      comparacion_textura_ = &textura;
      comparacion_secuencia_ = secuencia;
      return false;
    }
    huellas_planeadas_.push_back(t);
    ++huellas_planeadas_pendientes_;
    textura.huella_trabajo = uint32_t(huellas_planeadas_.size());
    textura.muestra_valida = false;
    textura.muestras_seguidas = 0;
    for (uint32_t n = 0; n < textura.niveles; ++n) {
      textura.desplazamiento_nivel[n] = uint32_t(desplazamientos[n]);
    }
    textura.intervalo = 1;
    textura.siguiente = fotograma_ + 1;
    textura.huella = 0;
    textura.subir = true;
    texturas_a_subir_.push_back(&textura);
    nfsmw::esperas::g_texturas_subidas.fetch_add(1, std::memory_order_relaxed);
    nfsmw::esperas::g_bytes_subidos.fetch_add(bytes_datos, std::memory_order_relaxed);
    bytes_subida += (bytes_datos + 3) & ~size_t(3);
    return true;
  }

  uint64_t PublicarTrabajoHuella(const TrabajoHuella& trabajo, uint8_t* destino) {
    if (!huellas_hilo_.joinable() && !huellas_sin_hilo_) {
#if REX_PLATFORM_SWITCH
      const int anillo = RexSwitchCurrentCore();
#else
      const int anillo = -1;
#endif
      huellas_nucleo_ = huellas_nucleo_pedido_ != -2 ? huellas_nucleo_pedido_ : anillo == 2 ? 1 : 2;
      try {
        huellas_hilo_ = std::thread([this] { BucleHuellas(); });
        REXLOG_INFO("[nativo] C3: hilo de huellas de texturas creado: nucleo preferido {} (el anillo corre en el {}), "
                    "prioridad {:#x}",
                    huellas_nucleo_, anillo, huellas_prioridad_);
      } catch (const std::system_error& error) {
        huellas_sin_hilo_ = true;
        ApagarHuellas(fmt::format("DIFERENCIA: no se pudo crear el hilo ({})", error.what()));
      }
    }
    bool avisar = false;
    uint64_t secuencia = 0;
    {
      std::lock_guard<std::mutex> cerrojo(huellas_mutex_);
      secuencia = huellas_publicados_;
      TrabajoHuella& casilla = cola_huellas_[secuencia & (kColaHuellas - 1)];
      casilla = trabajo;
      casilla.secuencia = secuencia;
      casilla.destino = destino;
      casilla.epoca = epoca_subida_;
      casilla.estado = kTrabajoPendiente;
      ++huellas_publicados_;
      avisar = huellas_durmiendo_;
    }
    if (avisar) {
      huellas_cv_.notify_one();
    }
    return secuencia;
  }

  size_t BytesHuellaPlaneada(const Textura& textura) const {
    const size_t indice = size_t(textura.huella_trabajo) - 1;
    return indice < huellas_planeadas_.size() && huellas_planeadas_[indice].textura == &textura
               ? huellas_planeadas_[indice].bytes_datos
               : size_t(textura.bytes);
  }

  void PublicarHuella(Textura& textura, uint8_t* destino, size_t bytes) {
    const size_t indice = size_t(textura.huella_trabajo) - 1;
    if (indice >= huellas_planeadas_.size() || huellas_planeadas_[indice].textura != &textura) {
      std::memset(destino, 0, bytes);
      textura.huella_trabajo = 0;
      textura.huella_cruda = 0;
      textura.siguiente = 0;
      ApagarHuellas(fmt::format("DIFERENCIA: trabajo planeado incoherente ({} de {})", indice,
                                huellas_planeadas_.size()));
      return;
    }
    PublicarTrabajoHuella(huellas_planeadas_[indice], destino);
    huellas_planeadas_[indice].textura = nullptr;
    --huellas_planeadas_pendientes_;
    textura.huella_trabajo = kTrabajoHuellaPublicado;
  }

  void DescartarHuellasPlaneadas() {
    if (!huellas_planeadas_pendientes_) {
      return;
    }
    for (TrabajoHuella& t : huellas_planeadas_) {
      if (t.textura) {
        t.textura->huella_trabajo = 0;
        t.textura = nullptr;
        ++huellas_descartadas_;
      }
    }
    huellas_planeadas_pendientes_ = 0;
  }

  void AnotarComparacionHuella(const Textura& textura, const std::vector<uint8_t>& datos) {
    comparacion_textura_ = nullptr;
    if (comparacion_secuencia_ < huellas_recogidos_) {
      return;
    }
    ComparacionHuella& c = comparaciones_huella_[comparacion_secuencia_ & (kColaHuellas - 1)];
    c.cruda = textura.huella_cruda;
    c.datos = XXH3_64bits(datos.data(), datos.size());
    c.anotada = true;
  }

  void EjecutarHuella(TrabajoHuella& t, std::vector<uint8_t>& datos, std::vector<uint8_t>& comprobacion,
                      bool& rapido_apagado) {
    const auto inicio = std::chrono::steady_clock::now();
    const uint8_t* const instantanea = instantaneas_.get();
    uint64_t huella = XXH3_64bits(instantanea + t.inst_base, size_t(t.bytes_base));
    if (t.bytes_mips) {
      huella = XXH3_64bits_withSeed(instantanea + t.inst_mips, size_t(t.bytes_mips), huella);
    }
    t.huella_cruda = huella;
    const auto tras_huella = std::chrono::steady_clock::now();
    datos.assign(t.bytes_datos, 0);
    const uint32_t b = t.bytes_bloque;
    for (uint32_t i = 0; i < t.lecturas; ++i) {
      const LecturaHuella& l = lecturas_huella_[t.lectura_inicio + i];
      const uint8_t* const origen = instantanea + l.origen;
      uint8_t* const destino = datos.data() + l.destino;
      if (!l.mosaico) {
        for (uint32_t y = 0; y < l.by; ++y) {
          std::memcpy(destino + size_t(y) * l.bx_host * b,
                      origen + uint64_t(l.oy + y) * l.fila_bytes + uint64_t(l.ox) * b, size_t(l.bx) * b);
        }
        continue;
      }
      if (t.rapido && !rapido_apagado && b == (1u << t.log2_bloque)) {
        switch (t.log2_bloque) {
          case 0: DesenmosaicarNivel<0>(origen, l.pitch_bloques, l.ox, l.oy, l.bx, l.by, l.bx_host, destino); break;
          case 1: DesenmosaicarNivel<1>(origen, l.pitch_bloques, l.ox, l.oy, l.bx, l.by, l.bx_host, destino); break;
          case 2: DesenmosaicarNivel<2>(origen, l.pitch_bloques, l.ox, l.oy, l.bx, l.by, l.bx_host, destino); break;
          case 3: DesenmosaicarNivel<3>(origen, l.pitch_bloques, l.ox, l.oy, l.bx, l.by, l.bx_host, destino); break;
          default: DesenmosaicarNivel<4>(origen, l.pitch_bloques, l.ox, l.oy, l.bx, l.by, l.bx_host, destino); break;
        }
        if (l.comprobar) {
          comprobacion.assign(size_t(l.by) * l.bx_host * b, 0);
          for (uint32_t y = 0; y < l.by; ++y) {
            std::memcpy(comprobacion.data() + size_t(y) * l.bx_host * b, destino + size_t(y) * l.bx_host * b,
                        size_t(l.bx) * b);
          }
          LeerNivelMosaicoDeSiempre(origen, l.pitch_bloques, t.log2_bloque, b, l.ox, l.oy, l.bx, l.by, l.bx_host,
                                    destino);
          bool iguales = true;
          for (uint32_t y = 0; y < l.by && iguales; ++y) {
            iguales = std::memcmp(comprobacion.data() + size_t(y) * l.bx_host * b,
                                  destino + size_t(y) * l.bx_host * b, size_t(l.bx) * b) == 0;
          }
          if (!iguales) {
            if (!t.niveles_distintos++) {
              t.distinto = {l.bx, l.by, l.pitch_bloques, l.ox, l.oy};
            }
            rapido_apagado = true;
          }
        }
        continue;
      }
      LeerNivelMosaicoDeSiempre(origen, l.pitch_bloques, t.log2_bloque, b, l.ox, l.oy, l.bx, l.by, l.bx_host, destino);
    }
    const auto orden = static_cast<xenos::Endian>(t.orden);
    if (t.rapido && !rapido_apagado && orden != xenos::Endian::kNone && (t.unidad_orden == 2 || t.unidad_orden == 4)) {
      if (t.comprobar_orden) {
        comprobacion = datos;
      }
      CambiarOrdenBytes(datos.data(), datos.size(), t.unidad_orden, t.orden);
      if (t.comprobar_orden) {
        OrdenDeSiempre(comprobacion, t.unidad_orden, orden);
        if (comprobacion != datos) {
          t.orden_distinto = true;
          datos.swap(comprobacion);
          rapido_apagado = true;
        }
      }
    } else {
      OrdenDeSiempre(datos, t.unidad_orden, orden);
    }
    if (t.comparar) {
      t.huella_datos = XXH3_64bits(datos.data(), datos.size());
    }
    if (t.destino) {
      std::memcpy(t.destino, datos.data(), datos.size());
    }
    const auto fin = std::chrono::steady_clock::now();
    t.ns_huella = uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(tras_huella - inicio).count());
    t.ns_resto = uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(fin - tras_huella).count());
  }

  void BucleHuellas() {
    rex::thread::set_current_thread_name("NFSMW huellas de texturas");
#if REX_PLATFORM_SWITCH
    const bool prioridad_ok = RexSwitchSetCurrentThreadPriorityOk(int(huellas_prioridad_));
    const bool nucleo_ok = RexSwitchSetCurrentThreadCore(int(huellas_nucleo_));
    const int nucleo = RexSwitchCurrentCore();
#else
    const bool prioridad_ok = true;
    const bool nucleo_ok = true;
    const int nucleo = -1;
#endif
    std::vector<uint8_t> datos;
    std::vector<uint8_t> comprobacion;
    bool rapido_apagado = false;
    std::unique_lock<std::mutex> cerrojo(huellas_mutex_);
    huellas_prioridad_ok_ = prioridad_ok;
    huellas_nucleo_ok_ = nucleo_ok;
    huellas_nucleo_real_ = nucleo;
    for (;;) {
      while (huellas_tomados_ != huellas_publicados_ &&
             cola_huellas_[huellas_tomados_ & (kColaHuellas - 1)].estado != kTrabajoPendiente) {
        ++huellas_tomados_;
      }
      if (huellas_tomados_ == huellas_publicados_) {
        if (huellas_parar_) {
          return;
        }
        if (huellas_esperando_) {
          huellas_hechos_cv_.notify_one();
        }
        huellas_durmiendo_ = true;
        huellas_cv_.wait(cerrojo, [this] { return huellas_parar_ || huellas_tomados_ != huellas_publicados_; });
        huellas_durmiendo_ = false;
        continue;
      }
      TrabajoHuella& t = cola_huellas_[huellas_tomados_ & (kColaHuellas - 1)];
      t.estado = kTrabajoEnHilo;
      ++huellas_tomados_;
      cerrojo.unlock();
      EjecutarHuella(t, datos, comprobacion, rapido_apagado);
      cerrojo.lock();
      t.estado = kTrabajoHecho;
      ++huellas_hechos_;
      if (huellas_esperando_) {
        huellas_hechos_cv_.notify_one();
      }
    }
  }

  void RecogerHuellas() {
    if (recogiendo_huellas_) {
      return;
    }
    if (huellas_publicados_ == huellas_recogidos_) {
      if (!huellas_planeadas_pendientes_ && (instantaneas_usado_ || lecturas_usadas_)) {
        instantaneas_usado_ = 0;
        lecturas_usadas_ = 0;
        huellas_planeadas_.clear();
      }
      return;
    }
    recogiendo_huellas_ = true;
    uint64_t ns_espera = 0;
    uint64_t ns_anillo = 0;
    uint64_t hechas_anillo = 0;
    {
      std::unique_lock<std::mutex> cerrojo(huellas_mutex_);
      int segundos = 0;
      while (huellas_hechos_ != huellas_publicados_) {
        TrabajoHuella* mio = nullptr;
        for (uint64_t i = huellas_publicados_; i > huellas_tomados_; --i) {
          TrabajoHuella& t = cola_huellas_[(i - 1) & (kColaHuellas - 1)];
          if (t.estado == kTrabajoPendiente) {
            t.estado = kTrabajoEnAnillo;
            mio = &t;
            break;
          }
        }
        if (mio) {
          cerrojo.unlock();
          const auto antes = std::chrono::steady_clock::now();
          EjecutarHuella(*mio, huellas_datos_anillo_, huellas_comprobacion_anillo_, huellas_rapido_apagado_anillo_);
          ns_anillo += uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                    std::chrono::steady_clock::now() - antes)
                                    .count());
          ++hechas_anillo;
          cerrojo.lock();
          mio->por_anillo = true;
          mio->estado = kTrabajoHecho;
          ++huellas_hechos_;
          continue;
        }
        const auto antes = std::chrono::steady_clock::now();
        huellas_esperando_ = true;
        if (huellas_durmiendo_) {
          huellas_cv_.notify_one();
        }
        const bool listos = huellas_hechos_cv_.wait_for(cerrojo, std::chrono::seconds(2),
                                                         [this] { return huellas_hechos_ == huellas_publicados_; });
        huellas_esperando_ = false;
        const uint64_t ns = uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                         std::chrono::steady_clock::now() - antes)
                                         .count());
        ns_espera += ns;
        ns_espera_huellas_peor_ = std::max(ns_espera_huellas_peor_, ns);
        ++esperas_huellas_informe_;
        if (!listos) {
          segundos += 2;
          huellas_atascado_ = true;
          REXLOG_ERROR("[nativo] C3: el hilo del anillo lleva {} s esperando al hilo de huellas de texturas: "
                       "publicados {}, tomados {}, hechos {}; el hilo esta {}",
                       segundos, huellas_publicados_, huellas_tomados_, huellas_hechos_,
                       huellas_durmiendo_ ? "DORMIDO (aviso perdido)" : "despierto (un trabajo que no acaba)");
        }
      }
      huellas_recogidas_.clear();
      for (uint64_t s = huellas_recogidos_; s < huellas_publicados_; ++s) {
        huellas_recogidas_.push_back(cola_huellas_[s & (kColaHuellas - 1)]);
      }
      huellas_recogidos_ = huellas_publicados_;
    }
    comparacion_textura_ = nullptr;
    bool diferencia = false;
    std::string detalle;
    uint64_t hilo = 0;
    uint64_t ns_hilo = 0;
    for (TrabajoHuella& t : huellas_recogidas_) {
      if (t.por_anillo) {
        ++huellas_anillo_total_;
      } else {
        ++huellas_hilo_total_;
        if (!t.comparar) {
          ++hilo;
          ns_hilo += t.ns_huella + t.ns_resto;
          ns_huella_cruda_hilo_informe_ += t.ns_huella;
        }
      }
      if (t.niveles_distintos) {
        REXLOG_ERROR("[nativo] C3: el desenmosaicado rapido NO coincide ({}x{} bloques de {} bytes, pitch {}, desde "
                     "{},{}). Se APAGA y se usa el de siempre.",
                     t.distinto[0], t.distinto[1], t.bytes_bloque, t.distinto[2], t.distinto[3], t.distinto[4]);
        mosaico_rapido_ = 0;
      } else if (t.aviso_niveles) {
        REXLOG_INFO("[nativo] C3: desenmosaicado rapido: {} niveles comprobados contra el de siempre, todos iguales. "
                    "Sigue el rapido.",
                    kNivelesAComprobar);
      }
      if (t.orden_distinto) {
        REXLOG_ERROR("[nativo] C3: el cambio de orden rapido NO coincide (unidad {}, orden {}, {} bytes). Se APAGAN el "
                     "orden y el desenmosaicado rapidos.",
                     t.unidad_orden, t.orden, t.bytes_datos);
        mosaico_rapido_ = 0;
      } else if (t.aviso_ordenes) {
        REXLOG_INFO("[nativo] C3: cambio de orden rapido: {} texturas comprobadas contra el de siempre, todas iguales.",
                    kNivelesAComprobar);
      }
      if (t.comparar) {
        const ComparacionHuella& c = comparaciones_huella_[t.secuencia & (kColaHuellas - 1)];
        if (!c.anotada) {
          ++huellas_sin_comparar_;
          continue;
        }
        ++huellas_comparadas_;
        if (c.cruda != t.huella_cruda || c.datos != t.huella_datos) {
          diferencia = true;
          detalle = fmt::format("DIFERENCIA en la textura {:08X} {}x{} formato {}: huella cruda {:016X} en el anillo y "
                                "{:016X} en el hilo; datos {:016X} y {:016X}",
                                t.direccion, t.ancho, t.alto, t.formato, c.cruda, t.huella_cruda, c.datos,
                                t.huella_datos);
        }
        continue;
      }
      const auto it = texturas_.find(t.clave);
      if (it == texturas_.end() || &it->second != t.textura || t.textura->huella_trabajo != kTrabajoHuellaPublicado) {
        diferencia = true;
        detalle = fmt::format("DIFERENCIA: la textura {:08X} de un trabajo recogido ya no esta como se dejo",
                              t.direccion);
        t.textura = nullptr;
        continue;
      }
      if (t.epoca != epoca_subida_) {
        diferencia = true;
        detalle = fmt::format("DIFERENCIA: los datos de la textura {:08X} fueron a otro bufer de subida (epoca {} "
                              "frente a {})",
                              t.direccion, t.epoca, epoca_subida_);
      }
      t.textura->huella_cruda = t.huella_cruda;
      t.textura->huella_trabajo = 0;
      AnotarContenidoTextura(*t.textura, t.clave);
    }
    if (diferencia) {
      huellas_sospechosas_ = true;
      ApagarHuellas(detalle);
    }
    if (huellas_atascado_) {
      huellas_atascado_ = false;
      ApagarHuellas("DIFERENCIA: una espera de mas de 2 s al hilo de huellas (ver las lineas de arriba)");
    }
    if (huellas_sospechosas_) {
      for (const TrabajoHuella& t : huellas_recogidas_) {
        if (!t.comparar && t.textura) {
          t.textura->imagen.preparada = false;
          t.textura->siguiente = 0;
          t.textura->huella_trabajo = 0;
          ++huellas_resubidas_;
        }
      }
    } else if (huellas_fase_ == kHuellasMirando && huellas_comparadas_ >= kHuellasAComprobar) {
      huellas_fase_ = kHuellasAplicando;
      bool prioridad_ok = true;
      bool nucleo_ok = true;
      int nucleo = -1;
      {
        std::lock_guard<std::mutex> cerrojo(huellas_mutex_);
        prioridad_ok = huellas_prioridad_ok_;
        nucleo_ok = huellas_nucleo_ok_;
        nucleo = huellas_nucleo_real_;
      }
      REXLOG_INFO("[nativo] C3: hilo de huellas de texturas: {} texturas nuevas hechas por los dos caminos, todas "
                  "iguales (huella cruda y datos; {} sin poder comparar). Pasa a fase APLICANDO: las prepara el hilo y "
                  "se sigue comparando 1 de cada {}. El hilo corre en el nucleo {}{}{}",
                  huellas_comparadas_, huellas_sin_comparar_, kComprobarHuellaUnaDeCada, nucleo,
                  nucleo_ok ? "" : " (el kernel NO acepto el nucleo preferido)",
                  prioridad_ok ? "" : " (el kernel NO acepto la prioridad)");
    }
    huellas_hilo_informe_ += hilo;
    huellas_anillo_informe_ += hechas_anillo;
    ns_huellas_hilo_informe_ += ns_hilo;
    ns_huellas_anillo_informe_ += ns_anillo;
    ns_espera_huellas_informe_ += ns_espera;
    nfsmw::esperas::g_texturas_huella_hilo.fetch_add(hilo, std::memory_order_relaxed);
    nfsmw::esperas::g_ns_huella_hilo.fetch_add(ns_hilo, std::memory_order_relaxed);
    nfsmw::esperas::g_texturas_huella_anillo.fetch_add(hechas_anillo, std::memory_order_relaxed);
    nfsmw::esperas::g_ns_huella_anillo.fetch_add(ns_anillo, std::memory_order_relaxed);
    nfsmw::esperas::g_ns_esperando_huellas.fetch_add(ns_espera, std::memory_order_relaxed);
    if (!huellas_planeadas_pendientes_) {
      instantaneas_usado_ = 0;
      lecturas_usadas_ = 0;
      huellas_planeadas_.clear();
    }
    recogiendo_huellas_ = false;
  }

  void ComprobarHuellasAlCambiarDeBufer() {
    if (huellas_publicados_ == huellas_recogidos_) {
      return;
    }
    const uint64_t sin_recoger = huellas_publicados_ - huellas_recogidos_;
    huellas_sospechosas_ = true;
    RecogerHuellas();
    ApagarHuellas(fmt::format("DIFERENCIA: {} trabajos del hilo de huellas sin recoger al cambiar de bufer de subida",
                              sin_recoger));
  }

  void PararHuellas() {
    if (!huellas_hilo_.joinable()) {
      return;
    }
    {
      std::lock_guard<std::mutex> cerrojo(huellas_mutex_);
      huellas_parar_ = true;
    }
    huellas_cv_.notify_one();
    huellas_hilo_.join();
    REXLOG_INFO("[nativo] C3: hilo de huellas de texturas parado ({} texturas hechas por el hilo, {} por el anillo, {} "
                "comparadas, {} descartadas, {} vueltas a subir)",
                huellas_hilo_total_, huellas_anillo_total_, huellas_comparadas_, huellas_descartadas_,
                huellas_resubidas_);
  }

  void InformeHuellas() {
    if (huellas_fase_ == kHuellasSinDecidir) {
      return;
    }
    const auto ahora = std::chrono::steady_clock::now();
    if (ahora - informe_huellas_ < std::chrono::seconds(10)) {
      return;
    }
    informe_huellas_ = ahora;
    bool prioridad_ok = true;
    int nucleo = -1;
    {
      std::lock_guard<std::mutex> cerrojo(huellas_mutex_);
      prioridad_ok = huellas_prioridad_ok_;
      nucleo = huellas_nucleo_real_;
    }
    if (huellas_planeadas_informe_ || huellas_hilo_informe_ || huellas_anillo_informe_ || huellas_sin_sitio_informe_) {
      static constexpr const char* kFases[] = {"apagada", "MIRANDO", "APLICANDO"};
      NFSMW_INFORME_ANILLO(
          "[nativo] C3 huellas de texturas nuevas (build 185), ultimos 10 s: {} planeadas ({} de comparacion); el hilo "
          "preparo {} en {:.1f} ms (huella {:.1f} ms) y el anillo {} al enviar en {:.1f} ms; el anillo copio {:.1f} MB "
          "de instantaneas en {:.1f} ms y espero al hilo {:.1f} ms en {} veces (peor {:.2f} ms); {} por la ruta de "
          "siempre sin sitio; {} comparadas desde el principio ({} sin poder); hilo en el nucleo {}, prioridad "
          "{:#x}{}; fase {}",
          huellas_planeadas_informe_, huellas_comparacion_informe_, huellas_hilo_informe_,
          double(ns_huellas_hilo_informe_) / 1e6, double(ns_huella_cruda_hilo_informe_) / 1e6,
          huellas_anillo_informe_, double(ns_huellas_anillo_informe_) / 1e6,
          double(bytes_instantaneas_informe_) / 1048576.0, double(ns_instantaneas_informe_) / 1e6,
          double(ns_espera_huellas_informe_) / 1e6, esperas_huellas_informe_, double(ns_espera_huellas_peor_) / 1e6,
          huellas_sin_sitio_informe_, huellas_comparadas_, huellas_sin_comparar_, nucleo, huellas_prioridad_,
          prioridad_ok ? "" : " (el kernel NO acepto la prioridad)", kFases[std::clamp<int32_t>(huellas_fase_, 0, 2)]);
    }
    if (huellas_fase_ == kHuellasAplicando && huellas_hilo_informe_ + huellas_anillo_informe_ >= 16) {
      const bool compensa = ns_huellas_hilo_informe_ > ns_instantaneas_informe_ + ns_espera_huellas_informe_;
      informes_sin_compensar_huellas_ = compensa ? 0 : informes_sin_compensar_huellas_ + 1;
      if (informes_sin_compensar_huellas_ >= 3) {
        ApagarHuellas(fmt::format("no compensa: en 3 informes seguidos el hilo le quito al anillo menos de lo que el "
                                  "anillo gasto copiando y esperandolo (el ultimo: hilo {:.1f} ms, copias {:.1f} ms, "
                                  "espera {:.1f} ms)",
                                  double(ns_huellas_hilo_informe_) / 1e6, double(ns_instantaneas_informe_) / 1e6,
                                  double(ns_espera_huellas_informe_) / 1e6));
      }
    }
    huellas_planeadas_informe_ = 0;
    huellas_comparacion_informe_ = 0;
    huellas_hilo_informe_ = 0;
    huellas_anillo_informe_ = 0;
    ns_huellas_hilo_informe_ = 0;
    ns_huella_cruda_hilo_informe_ = 0;
    ns_huellas_anillo_informe_ = 0;
    ns_instantaneas_informe_ = 0;
    bytes_instantaneas_informe_ = 0;
    ns_espera_huellas_informe_ = 0;
    ns_espera_huellas_peor_ = 0;
    esperas_huellas_informe_ = 0;
    huellas_sin_sitio_informe_ = 0;
  }

  enum FaseCopias : int32_t { kCopiasSinAyuda = 0, kCopiasMirando = 1, kCopiasAplicando = 2 };

  void AvisarOtroHiloCopias(const char* donde) {
    if (!copias_otro_hilo_avisado_) {
      copias_otro_hilo_avisado_ = true;
      REXLOG_ERROR("[nativo] C6: {} desde un hilo que no es el que encola las copias de vertices", donde);
    }
  }

  bool EncolarCopia(const TrabajoCopia& trabajo) {
    if (copias_sin_hilo_) {
      ++copias_inf_.en_linea;
      copias_inf_.bytes_en_linea += uint64_t(trabajo.palabras) * 4;
      return false;
    }
    if (!copias_hilo_.joinable()) {
      copias_productor_ = std::this_thread::get_id();
      copias_fase_ = copias_ayuda_pedida_ ? kCopiasMirando : kCopiasSinAyuda;
#if REX_PLATFORM_SWITCH
      const int anillo_nucleo = RexSwitchCurrentCore();
#else
      const int anillo_nucleo = -1;
#endif
      try {
        copias_hilo_ = std::thread([this, anillo_nucleo] {
          rex::thread::set_current_thread_name("NFSMW copias de vertices");
#if REX_PLATFORM_SWITCH
          const int32_t prioridad = REXCVAR_GET(nfsmw_nativo_subidas_hilo_prioridad);
          const bool prioridad_ok = RexSwitchSetCurrentThreadPriorityOk(int(prioridad));
          const int32_t pedido = REXCVAR_GET(nfsmw_nativo_subidas_hilo_nucleo);
          const int nucleo = pedido == -2 ? (anillo_nucleo == 2 ? 1 : 2) : int(pedido);
          const bool nucleo_ok = nucleo < 0 || RexSwitchSetCurrentThreadCore(nucleo);
          REXLOG_INFO("[nativo] C6: hilo de copias de vertices a prioridad {:#x}{}; nucleo preferido {}{} (el anillo corre "
                      "en el {}), ahora en el {}",
                      prioridad, prioridad_ok ? "" : " (NO aceptada: se queda con la de su creacion)", nucleo,
                      nucleo_ok ? "" : " (NO aceptado)", anillo_nucleo, RexSwitchCurrentCore());
#endif
          BucleCopias();
        });
      } catch (const std::system_error& error) {
        copias_sin_hilo_ = true;
        REXLOG_ERROR("[nativo] C6: no se pudo crear el hilo de copias de vertices ({}): las copias van en el anillo",
                     error.what());
        return false;
      }
      REXLOG_INFO("[nativo] C6: copias de vertices en un hilo aparte (nfsmw_nativo_subidas_hilo); el anillo las copia "
                  "el mismo al esperarlas (nfsmw_nativo_subidas_ayuda) = {}",
                  copias_ayuda_pedida_
                      ? fmt::format("SI, en trozos de {}; fase MIRANDO durante las {} primeras esperas con copias "
                                    "pendientes",
                                    kCopiasPorTrozo, kEsperasCopiasMirando)
                      : std::string("no, espera al hilo como antes"));
    } else if (std::this_thread::get_id() != copias_productor_) {
      AvisarOtroHiloCopias("EncolarCopia");
    }
    const size_t escritas = copias_escritas_.load(std::memory_order_relaxed);
    if (escritas - copias_hechas_.load(std::memory_order_acquire) >= copias_.size()) {
      ++copias_en_linea_;
      ++copias_inf_.en_linea;
      copias_inf_.bytes_en_linea += uint64_t(trabajo.palabras) * 4;
      return false;
    }
    copias_[escritas & (copias_.size() - 1)] = trabajo;
    copias_escritas_.store(escritas + 1);
    ++copias_inf_.encoladas;
    copias_inf_.bytes_encolados += uint64_t(trabajo.palabras) * 4;
    if (((escritas + 1) & (kCopiasPorAviso - 1)) == 0) {
      DespertarCopias();
    }
    return true;
  }

  void DespertarCopias() {
    bool avisar;
    {
      std::lock_guard<std::mutex> cerrojo(copias_mutex_);
      avisar = copias_durmiendo_;
    }
    if (avisar) {
      copias_cv_.notify_one();
    }
  }

  size_t CopiasPendientes() const override {
    if (!copias_hilo_.joinable()) {
      return 0;
    }
    const size_t escritas = copias_escritas_.load(std::memory_order_relaxed);
    const size_t hechas = copias_hechas_.load(std::memory_order_relaxed);
    return escritas > hechas ? escritas - hechas : 0;
  }

  void EsperarSubidas() override {
    if (!copias_hilo_.joinable()) {
      return;
    }
    const bool productor = std::this_thread::get_id() == copias_productor_;
    if (!productor) {
      AvisarOtroHiloCopias("EsperarSubidas");
    }
    const size_t objetivo = copias_escritas_.load(std::memory_order_relaxed);
    if (copias_hechas_.load(std::memory_order_acquire) == objetivo) {
      if (productor) {
        ComprobarCopias(objetivo);
      }
      return;
    }
    const auto antes = std::chrono::steady_clock::now();
    copias_inf_.sin_tomar += objetivo - std::min(objetivo, copias_tomadas_.load(std::memory_order_acquire));
    uint64_t ns_ayudando = 0;
    uint64_t ayudadas = 0;
    if (productor && copias_fase_ == kCopiasAplicando) {
      uint64_t bytes = 0;
      while (TomarYCopiar(true, ayudadas, bytes)) {
      }
      const auto tras_ayudar = std::chrono::steady_clock::now();
      ns_ayudando = uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(tras_ayudar - antes).count());
      copias_ayudadas_ += ayudadas;
      copias_bytes_ayudados_ += bytes;
      copias_ns_ayudando_ += ns_ayudando;
      copias_inf_.ayudadas += ayudadas;
      copias_inf_.bytes_ayudados += bytes;
      copias_inf_.ns_ayudando += ns_ayudando;
      if (ayudadas) {
        ++copias_inf_.esperas_con_ayuda;
      }
      if (copias_hechas_.load(std::memory_order_acquire) != objetivo) {
        {
          std::lock_guard<std::mutex> trozo(copias_trozo_mutex_);
          if (copias_hechas_.load(std::memory_order_acquire) != objetivo) {
            RepararCopias(objetivo, "con el cerrojo del trozo el hilo no tiene nada entre manos y aun faltan copias");
          }
        }
        const uint64_t ns_trozo = uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                               std::chrono::steady_clock::now() - tras_ayudar)
                                               .count());
        ++copias_inf_.esperas_trozo;
        copias_inf_.ns_trozo += ns_trozo;
        copias_inf_.ns_trozo_peor = std::max(copias_inf_.ns_trozo_peor, ns_trozo);
      }
    } else {
      EsperarCopiasComoSiempre(objetivo);
    }
    if (productor) {
      ComprobarCopias(objetivo);
      if (copias_fase_ == kCopiasMirando && ++copias_esperas_mirando_ >= kEsperasCopiasMirando) {
        copias_fase_ = kCopiasAplicando;
        REXLOG_INFO("[nativo] C6: copias de vertices: {} esperas con copias pendientes en fase MIRANDO y {} copias "
                    "comprobadas, todas con su marca y los contadores cuadrados. Pasa a fase APLICANDO: el anillo "
                    "copia lo que el hilo no ha tomado y espera el trozo en curso con su cerrojo",
                    copias_esperas_mirando_, copias_comprobadas_);
      }
    }
    ++esperas_copias_;
    const uint64_t ns_total = uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                           std::chrono::steady_clock::now() - antes)
                                           .count());
    const uint64_t ns_espera = ns_total > ns_ayudando ? ns_total - ns_ayudando : 0;
    ns_esperando_copias_ += ns_espera;
    ++copias_inf_.esperas;
    copias_inf_.ns_espera += ns_espera;
    copias_inf_.ns_espera_peor = std::max(copias_inf_.ns_espera_peor, ns_espera);
    nfsmw::esperas::g_ns_esperando_copias.fetch_add(ns_espera, std::memory_order_relaxed);
    nfsmw::esperas::g_esperas_copias.fetch_add(1, std::memory_order_relaxed);
    nfsmw::esperas::g_ns_ayudando_copias.fetch_add(ns_ayudando, std::memory_order_relaxed);
    nfsmw::esperas::g_copias_ayudadas.fetch_add(ayudadas, std::memory_order_relaxed);
  }

  void EsperarCopiasComoSiempre(size_t objetivo) {
    bool a_tiempo = false;
    {
      std::unique_lock<std::mutex> cerrojo(copias_mutex_);
      if (copias_durmiendo_) {
        copias_cv_.notify_one();
      }
      copias_esperando_ = true;
      a_tiempo = copias_hechas_cv_.wait_for(cerrojo, std::chrono::seconds(2), [this, objetivo] {
        return copias_hechas_.load(std::memory_order_acquire) == objetivo;
      });
      copias_esperando_ = false;
    }
    ++copias_inf_.esperas_enteras;
    if (a_tiempo) {
      return;
    }
    REXLOG_ERROR("[nativo] C6: el hilo del anillo lleva 2 s esperando las copias de vertices: objetivo {}, hechas {}, "
                 "tomadas {}, escritas {}, copiadas por el hilo {}",
                 objetivo, copias_hechas_.load(std::memory_order_acquire),
                 copias_tomadas_.load(std::memory_order_acquire), copias_escritas_.load(std::memory_order_acquire),
                 copias_progreso_.load(std::memory_order_relaxed));
    std::lock_guard<std::mutex> trozo(copias_trozo_mutex_);
    if (copias_hechas_.load(std::memory_order_acquire) != objetivo) {
      RepararCopias(objetivo, "2 s esperando al hilo y, con el hilo fuera de su bucle, siguen faltando copias");
    }
  }

  bool TomarYCopiar(bool anillo, uint64_t& copias, uint64_t& bytes) {
    const size_t escritas = copias_escritas_.load(std::memory_order_acquire);
    size_t tomadas = copias_tomadas_.load(std::memory_order_acquire);
    size_t n = 0;
    do {
      if (tomadas >= escritas) {
        return false;
      }
      n = std::min<size_t>(escritas - tomadas, kCopiasPorTrozo);
    } while (!copias_tomadas_.compare_exchange_weak(tomadas, tomadas + n, std::memory_order_acq_rel,
                                                    std::memory_order_acquire));
    const size_t mascara = copias_.size() - 1;
    for (size_t i = tomadas; i < tomadas + n; ++i) {
      const TrabajoCopia& trabajo = copias_[i & mascara];
      CopiarVertices(trabajo);
      bytes += uint64_t(trabajo.palabras) * 4;
      copias_marcas_[i & mascara].store(uint32_t(i + 1), std::memory_order_relaxed);
      if (!anillo) {
        copias_progreso_.store(i + 1, std::memory_order_relaxed);
      }
    }
    copias += n;
    copias_hechas_.fetch_add(n, std::memory_order_acq_rel);
    return true;
  }

  bool HayCopiasSinTomar() const {
    return copias_tomadas_.load(std::memory_order_acquire) != copias_escritas_.load(std::memory_order_acquire);
  }

  void ComprobarCopias(size_t objetivo) {
    if (objetivo == copias_verificadas_ || copias_sin_hilo_) {
      return;
    }
    const size_t mascara = copias_.size() - 1;
    const size_t desde =
        std::max(copias_verificadas_, objetivo > copias_.size() ? objetivo - copias_.size() : size_t(0));
    size_t sin_marca = 0;
    size_t primera = 0;
    for (size_t i = desde; i < objetivo; ++i) {
      if (copias_marcas_[i & mascara].load(std::memory_order_relaxed) != uint32_t(i + 1)) {
        if (!sin_marca) {
          primera = i;
        }
        ++sin_marca;
      }
    }
    copias_comprobadas_ += objetivo - desde;
    copias_inf_.comprobadas += objetivo - desde;
    const size_t tomadas = copias_tomadas_.load(std::memory_order_acquire);
    const size_t hechas = copias_hechas_.load(std::memory_order_acquire);
    if (!sin_marca && tomadas == objetivo && hechas == objetivo) {
      copias_verificadas_ = objetivo;
      return;
    }
    const std::string motivo = sin_marca ? fmt::format("{} de {} copias sin su marca (la primera, la {})", sin_marca,
                                                       objetivo - desde, primera)
                                         : std::string("todas con su marca, pero los contadores no cuadran");
    std::lock_guard<std::mutex> trozo(copias_trozo_mutex_);
    if (copias_fase_ == kCopiasAplicando && tomadas == objetivo && hechas == objetivo) {
      const size_t rehechas = RehacerSinMarca(objetivo);
      copias_verificadas_ = objetivo;
      ++copias_diferencias_;
      copias_fase_ = kCopiasSinAyuda;
      REXLOG_ERROR("[nativo] C6: copias de vertices: DIFERENCIA: {} ({} encoladas, contadores cuadrados; {} rehechas "
                   "en el anillo antes de enviar). Ayuda del anillo APAGADA para el resto de la sesion: espera al hilo "
                   "como antes",
                   motivo, objetivo, rehechas);
      return;
    }
    RepararCopias(objetivo, motivo);
  }

  size_t RehacerSinMarca(size_t objetivo) {
    const size_t mascara = copias_.size() - 1;
    const size_t desde =
        std::max(copias_verificadas_, objetivo > copias_.size() ? objetivo - copias_.size() : size_t(0));
    size_t rehechas = 0;
    for (size_t i = desde; i < objetivo; ++i) {
      if (copias_marcas_[i & mascara].load(std::memory_order_relaxed) != uint32_t(i + 1)) {
        CopiarVertices(copias_[i & mascara]);
        copias_marcas_[i & mascara].store(uint32_t(i + 1), std::memory_order_relaxed);
        ++rehechas;
      }
    }
    return rehechas;
  }

  void RepararCopias(size_t objetivo, const std::string& motivo) {
    const size_t tomadas = copias_tomadas_.load(std::memory_order_acquire);
    const size_t hechas = copias_hechas_.load(std::memory_order_acquire);
    const size_t rehechas = RehacerSinMarca(objetivo);
    copias_tomadas_.store(objetivo, std::memory_order_release);
    copias_hechas_.store(objetivo, std::memory_order_release);
    copias_verificadas_ = objetivo;
    ++copias_diferencias_;
    copias_sin_hilo_ = true;
    REXLOG_ERROR("[nativo] C6: copias de vertices: DIFERENCIA: {} (encoladas {}, tomadas {}, hechas {}; {} rehechas en "
                 "el anillo antes de enviar). Hilo de copias APAGADO para el resto de la sesion: las copias van en el "
                 "anillo, como antes de la build 90",
                 motivo, objetivo, tomadas, hechas, rehechas);
  }

  const char* NombreFaseCopias() const {
    if (copias_sin_hilo_) {
      return "SIN HILO (copias en el anillo)";
    }
    return copias_fase_ == kCopiasAplicando ? "APLICANDO" : copias_fase_ == kCopiasMirando ? "MIRANDO" : "SIN AYUDA";
  }

  void InformeCopias() {
    if (!copias_hilo_.joinable() && !copias_sin_hilo_) {
      return;
    }
    const auto ahora = std::chrono::steady_clock::now();
    if (ahora - copias_informe_ < std::chrono::seconds(10)) {
      return;
    }
    copias_informe_ = ahora;
    const uint64_t hilo_n = copias_hilo_n_.load(std::memory_order_relaxed);
    const uint64_t hilo_bytes = copias_hilo_bytes_.load(std::memory_order_relaxed);
    const uint64_t d_hilo_n = hilo_n - copias_hilo_n_previo_;
    const uint64_t d_hilo_bytes = hilo_bytes - copias_hilo_bytes_previo_;
    copias_hilo_n_previo_ = hilo_n;
    copias_hilo_bytes_previo_ = hilo_bytes;
    const InformeCopiasCifras& c = copias_inf_;
    if (c.encoladas || c.en_linea || c.esperas) {
      NFSMW_INFORME_ANILLO(
          "[nativo] C6 copias de vertices (build 185), ultimos 10 s: {} encoladas ({:.1f} MB) y {} en el anillo sin "
          "pasar por la cola ({:.1f} MB); el hilo copio {} ({:.1f} MB) y el anillo ayudo con {} ({:.1f} MB, {:.1f} ms) "
          "en {} de {} esperas con copias pendientes ({} sin tomar al llegar); espero el trozo del hilo {} veces "
          "({:.2f} ms, peor {:.2f} ms) y entero {} veces; espera pura {:.1f} ms (peor {:.2f} ms); {} copias "
          "comprobadas, {} diferencias; fase {}",
          c.encoladas, double(c.bytes_encolados) / 1048576.0, c.en_linea, double(c.bytes_en_linea) / 1048576.0,
          d_hilo_n, double(d_hilo_bytes) / 1048576.0, c.ayudadas, double(c.bytes_ayudados) / 1048576.0,
          double(c.ns_ayudando) / 1e6, c.esperas_con_ayuda, c.esperas, c.sin_tomar, c.esperas_trozo,
          double(c.ns_trozo) / 1e6, double(c.ns_trozo_peor) / 1e6, c.esperas_enteras, double(c.ns_espera) / 1e6,
          double(c.ns_espera_peor) / 1e6, c.comprobadas, copias_diferencias_, NombreFaseCopias());
    }
    copias_inf_ = InformeCopiasCifras{};
  }

  void InformeCacheFetch() {
    const auto ahora = std::chrono::steady_clock::now();
    if (ahora - fetch_informe_ < std::chrono::seconds(10)) {
      return;
    }
    fetch_informe_ = ahora;
    const std::array<uint64_t, 6> ahora_cifras{samplers_cache_fetch_, fetch_fallos_choque_, fetch_fallos_vacia_,
                                               fetch_fallos_generacion_, fetch_fallos_caducada_, samplers_cache_};
    std::array<uint64_t, 6> d{};
    for (size_t i = 0; i < d.size(); ++i) {
      d[i] = ahora_cifras[i] - fetch_informe_previos_[i];
    }
    fetch_informe_previos_ = ahora_cifras;
    const uint64_t fallos = d[1] + d[2] + d[3] + d[4];
    if (d[0] + fallos == 0) {
      return;
    }
    NFSMW_INFORME_ANILLO(
        "[nativo] C6 cache de samplers por fetch (build 192, {} casillas), ultimos 10 s: {} aciertos del registro, {} "
        "busquedas en la tabla con {} aciertos y {} fallos ({:.1f} %): {} choques con otra fetch en su casilla, {} en "
        "casilla vacia, {} por generacion y {} caducadas (toca comprobar la textura)",
        cache_fetch_.size(), d[5], d[0] + fallos, d[0], fallos,
        100.0 * double(fallos) / double(std::max<uint64_t>(d[0] + fallos, 1)), d[1], d[2], d[3], d[4]);
  }

  void PararCopias() {
    if (!copias_hilo_.joinable()) {
      return;
    }
    {
      std::lock_guard<std::mutex> cerrojo(copias_mutex_);
      copias_parar_ = true;
    }
    copias_cv_.notify_one();
    copias_hilo_.join();
    REXLOG_INFO("[nativo] C6: hilo de copias de vertices parado ({} copias en el anillo por cola llena, {} "
                "esperas del anillo, {:.1f} ms esperando; 26/09 (build 185): el anillo copio {} al esperar ({:.1f} MB, "
                "{:.1f} ms), {} comprobadas, {} diferencias, fase {})",
                copias_en_linea_, esperas_copias_, double(ns_esperando_copias_) / 1e6, copias_ayudadas_,
                double(copias_bytes_ayudados_) / 1048576.0, double(copias_ns_ayudando_) / 1e6, copias_comprobadas_,
                copias_diferencias_, NombreFaseCopias());
  }

  void BucleCopias() {
    for (;;) {
      if (HayCopiasSinTomar()) {
        uint64_t copias = 0;
        uint64_t bytes = 0;
        {
          std::lock_guard<std::mutex> trozo(copias_trozo_mutex_);
          while (TomarYCopiar(false, copias, bytes)) {
          }
        }
        copias_hilo_n_.fetch_add(copias, std::memory_order_relaxed);
        copias_hilo_bytes_.fetch_add(bytes, std::memory_order_relaxed);
        continue;
      }
      std::unique_lock<std::mutex> cerrojo(copias_mutex_);
      if (copias_esperando_) {
        copias_hechas_cv_.notify_one();
      }
      copias_durmiendo_ = true;
      copias_cv_.wait(cerrojo, [this] { return copias_parar_ || HayCopiasSinTomar(); });
      copias_durmiendo_ = false;
      if (copias_parar_ && !HayCopiasSinTomar()) {
        return;
      }
    }
  }

  [[gnu::noinline]] void CopiaComposicionTratada(const EntradaShader* ps, const uint32_t* r,
                                                 uint32_t bytes_ps) noexcept {
    if (!ps || !ps->shader || ps->shader->huella != kHuellaComposicion) {
      return;
    }
    const int modo = nfsmw::ajustes::TratamientoVisual();
    static std::atomic<int> modo_anotado{-1};
    if (modo_anotado.exchange(modo, std::memory_order_relaxed) != modo) {
      const float* k = reinterpret_cast<const float*>(r + kRegConstantesPs);
      REXLOG_INFO("[nativo] filtro de color {}: composicion con {} bytes de constantes. El juego pone Coeffs0 ({:.3f}, "
                  "{:.3f}, {:.3f}, {:.3f}), Coeffs1 ({:.3f}, {:.3f}, {:.3f}, {:.3f}), Desaturation {:.3f} y vineta {:.3f}",
                  modo, bytes_ps, k[24], k[25], k[26], k[27], k[28], k[29], k[30], k[31], k[8], k[4]);
    }
    if (bytes_ps < kBytesTratamiento) {
      return;
    }
    VkDeviceSize offset = 0;
    if (modo == 0 || !Reservar(usar_ubo_ ? std::max<VkDeviceSize>(bytes_ps, kUboBytesPs) : bytes_ps,
                               usar_ubo_ ? alineacion_ubo_ : 16, offset)) {
      return;
    }
    std::memcpy(subida_datos_ + offset, r + kRegConstantesPs, bytes_ps);
    AplicarTratamientoVisual(reinterpret_cast<float*>(subida_datos_ + offset), modo);
    constantes_ps_offset_ = offset;
    constantes_ps_generacion_ = UINT64_MAX;
  }

  bool Reservar(VkDeviceSize bytes, VkDeviceSize alineacion, VkDeviceSize& offset) {
    const VkDeviceSize inicio = (subida_usado_ + alineacion - 1) & ~(alineacion - 1);
    if (inicio + bytes > kTamanoSubida) {
      offset = 0;
      return false;
    }
    offset = inicio;
    subida_usado_ = inicio + bytes;
    megas_bytes_ += bytes;
    return true;
  }

  bool ReservarMultiplo(VkDeviceSize bytes, VkDeviceSize multiplo, VkDeviceSize& offset) {
    const VkDeviceSize inicio = (subida_usado_ + multiplo - 1) / multiplo * multiplo;
    if (inicio + bytes > kTamanoSubida) {
      offset = 0;
      return false;
    }
    offset = inicio;
    subida_usado_ = inicio + bytes;
    megas_bytes_ += bytes;
    return true;
  }

  static std::filesystem::path RutaFicheroPipelines() {
    return rex::filesystem::GetExecutableFolder() / kCarpetaCache / kFicheroPipelines;
  }

  static void LeerFicheroEntero(const std::filesystem::path& ruta, std::vector<uint8_t>& datos) {
    std::ifstream fichero(ruta, std::ios::binary | std::ios::ate);
    const std::streamoff bytes = fichero ? std::streamoff(fichero.tellg()) : 0;
    if (bytes > 0 && bytes < (std::streamoff(256) << 20)) {
      datos.resize(size_t(bytes));
      fichero.seekg(0);
      if (!fichero.read(reinterpret_cast<char*>(datos.data()), std::streamsize(bytes))) {
        datos.clear();
      }
    }
  }

  void LeerFicheroPipelines(std::vector<uint8_t>& cache, std::vector<uint8_t>& lista) {
    std::vector<uint8_t> todo;
    LeerFicheroEntero(RutaFicheroPipelines(), todo);
    if (!todo.empty()) {
      uint32_t magia = 0;
      uint32_t version = 0;
      uint64_t bytes_lista = 0;
      uint64_t bytes_cache = 0;
      if (todo.size() >= kCabeceraFicheroPipelines) {
        std::memcpy(&magia, todo.data(), 4);
        std::memcpy(&version, todo.data() + 4, 4);
        std::memcpy(&bytes_lista, todo.data() + 8, 8);
        std::memcpy(&bytes_cache, todo.data() + 16, 8);
      }
      if (magia != kMagiaFicheroPipelines || version != kVersionFicheroPipelines ||
          bytes_lista > todo.size() || bytes_cache > todo.size() ||
          kCabeceraFicheroPipelines + bytes_lista + bytes_cache != todo.size()) {
        REXLOG_WARN("[nativo] C6: fichero de pipelines de otra version o danado: se empieza de cero");
        return;
      }
      const auto inicio = todo.begin() + kCabeceraFicheroPipelines;
      lista.assign(inicio, inicio + std::ptrdiff_t(bytes_lista));
      cache.assign(inicio + std::ptrdiff_t(bytes_lista), todo.end());
      return;
    }
    const std::filesystem::path carpeta = rex::filesystem::GetExecutableFolder();
    LeerFicheroEntero(carpeta / kFicheroCacheViejo, cache);
    LeerFicheroEntero(carpeta / kFicheroListaVieja, lista);
    ficheros_viejos_ = !cache.empty() || !lista.empty();
  }

  void CargarCachePipelines() {
    const auto& ifn = dispositivo_->vulkan_instance()->functions();
    const auto crear = reinterpret_cast<FnCrearCachePipelines>(
        ifn.vkGetDeviceProcAddr(device_, "vkCreatePipelineCache"));
    datos_cache_ = reinterpret_cast<FnDatosCachePipelines>(
        ifn.vkGetDeviceProcAddr(device_, "vkGetPipelineCacheData"));
    destruir_cache_ = reinterpret_cast<FnDestruirCachePipelines>(
        ifn.vkGetDeviceProcAddr(device_, "vkDestroyPipelineCache"));
    if (!crear || !datos_cache_ || !destruir_cache_) {
      REXLOG_WARN("[nativo] C6: sin cache de pipelines (el driver no da sus funciones)");
      return;
    }
    const std::filesystem::path ruta = RutaFicheroPipelines();
    std::vector<uint8_t> datos;
    LeerFicheroPipelines(datos, lista_leida_);
    VkPipelineCacheCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO;
    info.initialDataSize = datos.size();
    info.pInitialData = datos.empty() ? nullptr : datos.data();
    if (crear(device_, &info, nullptr, &cache_pipelines_) != VK_SUCCESS) {
      info.initialDataSize = 0;
      info.pInitialData = nullptr;
      datos.clear();
      if (crear(device_, &info, nullptr, &cache_pipelines_) != VK_SUCCESS) {
        cache_pipelines_ = VK_NULL_HANDLE;
      }
    }
    bytes_cache_guardados_ = datos.size();
    cache_guardada_ = std::chrono::steady_clock::now();
    REXLOG_INFO("[nativo] C6: cache de pipelines {} ({} KB leidos de {}{})",
                cache_pipelines_ != VK_NULL_HANDLE ? "activa" : "no disponible",
                datos.size() >> 10, ruta.string(), ficheros_viejos_ ? ", de los dos ficheros de antes" : "");
    escrito_cache_ = std::move(datos);
    if (ficheros_viejos_) {
      bytes_cache_guardados_ = 0;
      pipelines_sin_guardar_ = 1;
      lista_sin_guardar_ = 1;
    }
    CargarListaPipelines();
  }

  void GuardarCachePipelines() {
    cache_guardada_ = std::chrono::steady_clock::now();
    std::vector<uint8_t> lista;
    if (lista_sin_guardar_) {
      lista_sin_guardar_ = 0;
      lista = SerializarListaPipelines();
    }
    std::vector<uint8_t> datos;
    if (pipelines_sin_guardar_) {
      pipelines_sin_guardar_ = 0;
      size_t bytes = 0;
      if (cache_pipelines_ != VK_NULL_HANDLE &&
          datos_cache_(device_, cache_pipelines_, &bytes, nullptr) == VK_SUCCESS && bytes &&
          bytes != bytes_cache_guardados_) {
        datos.resize(bytes);
        const VkResult resultado = datos_cache_(device_, cache_pipelines_, &bytes, datos.data());
        if ((resultado != VK_SUCCESS && resultado != VK_INCOMPLETE) || !bytes) {
          datos.clear();
        } else {
          datos.resize(bytes);
          bytes_cache_guardados_ = bytes;
        }
      }
    }
    if (datos.empty() && lista.empty()) {
      return;
    }
    std::lock_guard<std::mutex> cerrojo(escritor_mutex_);
    if (!escritor_cache_.joinable()) {
      escritor_cache_ = std::thread([this] {
        rex::thread::set_current_thread_name("NFSMW cache de pipelines");
        EscritorCacheMain();
      });
    }
    if (!datos.empty()) {
      escritor_datos_ = std::move(datos);
    }
    if (!lista.empty()) {
      escritor_lista_ = std::move(lista);
    }
    escritor_pendiente_ = true;
    escritor_aviso_.notify_one();
  }

  void EscritorCacheMain() {
    std::vector<uint8_t> datos;
    std::vector<uint8_t> lista;
    for (;;) {
      {
        std::unique_lock<std::mutex> cerrojo(escritor_mutex_);
        escritor_aviso_.wait(cerrojo, [this] { return escritor_pendiente_ || escritor_parar_; });
        if (!escritor_pendiente_) {
          return;
        }
        datos = std::move(escritor_datos_);
        escritor_datos_ = {};
        lista = std::move(escritor_lista_);
        escritor_lista_ = {};
        escritor_pendiente_ = false;
      }
      if (!datos.empty()) {
        escrito_cache_ = std::move(datos);
      }
      if (!lista.empty()) {
        escrito_lista_ = std::move(lista);
      }
      EscribirFicheroPipelines();
    }
  }

  void EscribirFicheroPipelines() {
    const auto antes = std::chrono::steady_clock::now();
    const std::filesystem::path ruta = RutaFicheroPipelines();
    std::error_code error;
    std::filesystem::create_directories(ruta.parent_path(), error);
    std::filesystem::path temporal = ruta;
    temporal += ".tmp";
    {
      const uint32_t magia = kMagiaFicheroPipelines;
      const uint32_t version = kVersionFicheroPipelines;
      const uint64_t bytes_lista = escrito_lista_.size();
      const uint64_t bytes_cache = escrito_cache_.size();
      std::ofstream fichero(temporal, std::ios::binary | std::ios::trunc);
      if (!fichero || !fichero.write(reinterpret_cast<const char*>(&magia), 4) ||
          !fichero.write(reinterpret_cast<const char*>(&version), 4) ||
          !fichero.write(reinterpret_cast<const char*>(&bytes_lista), 8) ||
          !fichero.write(reinterpret_cast<const char*>(&bytes_cache), 8) ||
          !fichero.write(reinterpret_cast<const char*>(escrito_lista_.data()), std::streamsize(bytes_lista)) ||
          !fichero.write(reinterpret_cast<const char*>(escrito_cache_.data()), std::streamsize(bytes_cache))) {
        return;
      }
    }
    error.clear();
    std::filesystem::rename(temporal, ruta, error);
    if (error) {
      std::filesystem::remove(ruta, error);
      std::filesystem::rename(temporal, ruta, error);
    }
    if (!error && ficheros_viejos_) {
      const std::filesystem::path carpeta = rex::filesystem::GetExecutableFolder();
      std::error_code sin_importancia;
      std::filesystem::remove(carpeta / kFicheroCacheViejo, sin_importancia);
      std::filesystem::remove(carpeta / kFicheroListaVieja, sin_importancia);
      ficheros_viejos_ = false;
    }
    if (guardados_cache_++ < 8) {
      REXLOG_INFO("[nativo] C6: pipelines guardados ({} KB de cache y {} en la lista del precalentado, en {} ms, desde "
                  "su hilo{})",
                  escrito_cache_.size() >> 10,
                  escrito_lista_.size() >= kCabeceraLista
                      ? (escrito_lista_.size() - kCabeceraLista) / sizeof(RegistroPipeline)
                      : 0,
                  std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - antes)
                      .count(),
                  error ? ", no se pudo renombrar" : "");
    }
  }

  void PararEscritorCache() {
    {
      std::lock_guard<std::mutex> cerrojo(escritor_mutex_);
      escritor_parar_ = true;
      escritor_aviso_.notify_one();
    }
    if (escritor_cache_.joinable()) {
      escritor_cache_.join();
    }
  }

  bool CrearSubida() {
    for (BuferSubida& s : subidas_) {
      const bool creado = CrearBuferSubida();
      s = {subida_, subida_memoria_, subida_tamano_real_, subida_datos_, subida_direccion_};
      subida_ = VK_NULL_HANDLE;
      subida_memoria_ = VK_NULL_HANDLE;
      subida_datos_ = nullptr;
      if (!creado) {
        return false;
      }
    }
    const auto& tipos = dispositivo_->memory_types();
    REXLOG_INFO("[nativo] C6: bufer de subida en el tipo de memoria {} ({}, {}; nfsmw_nativo_subida_memoria = {})",
                subida_tipo_, ((tipos.host_cached >> subida_tipo_) & 1) ? "con cache de CPU" : "sin cache de CPU",
                subida_coherente_ ? "coherente, sin publicar" : "se publica antes de enviar",
                REXCVAR_GET(nfsmw_nativo_subida_memoria));
    MedirMemoriaSubida();
    CrearCompartidasAparte();
    UsarRanura(0);
    return true;
  }

  void CrearCompartidasAparte() {
    compartidas_aparte_ = false;
    if (!REXCVAR_GET(nfsmw_nativo_compartidas_cache)) {
      REXLOG_INFO("[nativo] C6: constantes compartidas en el bufer de subida (nfsmw_nativo_compartidas_cache = false)");
      return;
    }
    const auto& tipos = dispositivo_->memory_types();
    for (BuferSubida& c : compartidas_bufs_) {
      VkBufferCreateInfo info{};
      info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
      info.size = kTamanoCompartidas;
      info.usage = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;
      info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
      if (dfn_.vkCreateBuffer(device_, &info, nullptr, &c.bufer) != VK_SUCCESS) {
        REXLOG_WARN("[nativo] C6: no se pudo crear el bufer de constantes compartidas; van en el de subida");
        return;
      }
      VkMemoryRequirements requisitos;
      dfn_.vkGetBufferMemoryRequirements(device_, c.bufer, &requisitos);
      uint32_t tipo = 0;
      if (!rex::bit_scan_forward(requisitos.memoryTypeBits & tipos.host_visible & tipos.host_cached, &tipo)) {
        REXLOG_WARN("[nativo] C6: no hay memoria visible con cache de CPU; las constantes compartidas van en el de subida");
        return;
      }
      VkMemoryAllocateInfo reserva{};
      reserva.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
      reserva.allocationSize = requisitos.size;
      reserva.memoryTypeIndex = tipo;
      if (dfn_.vkAllocateMemory(device_, &reserva, nullptr, &c.memoria) != VK_SUCCESS ||
          dfn_.vkBindBufferMemory(device_, c.bufer, c.memoria, 0) != VK_SUCCESS) {
        REXLOG_WARN("[nativo] C6: no se pudo reservar el bufer de constantes compartidas; van en el de subida");
        return;
      }
      void* mapeado = nullptr;
      if (dfn_.vkMapMemory(device_, c.memoria, 0, VK_WHOLE_SIZE, 0, &mapeado) != VK_SUCCESS) {
        REXLOG_WARN("[nativo] C6: no se pudo mapear el bufer de constantes compartidas; van en el de subida");
        return;
      }
      c.datos = static_cast<uint8_t*>(mapeado);
      c.tamano_real = requisitos.size;
      compartidas_tipo_ = tipo;
    }
    compartidas_coherente_ = (tipos.host_coherent >> compartidas_tipo_) & 0x1;
    compartidas_aparte_ = true;
    REXLOG_INFO("[nativo] C6: constantes compartidas aparte, en el tipo de memoria {} (con cache de CPU, {}), {} MB "
                "por ranura",
                compartidas_tipo_, compartidas_coherente_ ? "coherente" : "se publica antes de enviar",
                kTamanoCompartidas >> 20);
  }

  bool CrearBuferSubida() {
    VkBufferCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    info.size = kTamanoSubida;
    info.usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT |
                 VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
                 VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;
    info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    if (dfn_.vkCreateBuffer(device_, &info, nullptr, &subida_) != VK_SUCCESS) {
      return false;
    }
    VkMemoryRequirements requisitos;
    dfn_.vkGetBufferMemoryRequirements(device_, subida_, &requisitos);
    const auto& tipos = dispositivo_->memory_types();
    subida_tipo_ = UINT32_MAX;
    const int32_t preferencia = REXCVAR_GET(nfsmw_nativo_subida_memoria);
    if (preferencia == 1 || preferencia == 2) {
      const uint32_t visibles = requisitos.memoryTypeBits & tipos.host_visible;
      uint32_t tipo = 0;
      if (rex::bit_scan_forward(visibles & (preferencia == 1 ? tipos.host_cached : ~tipos.host_cached), &tipo)) {
        subida_tipo_ = tipo;
      }
    }
    if (subida_tipo_ == UINT32_MAX) {
      subida_tipo_ = rex::ui::vulkan::util::ChooseMemoryType(tipos, requisitos.memoryTypeBits,
                                                             rex::ui::vulkan::util::MemoryPurpose::kUpload);
    }
    if (subida_tipo_ == UINT32_MAX) {
      return false;
    }
    subida_coherente_ = (dispositivo_->memory_types().host_coherent >> subida_tipo_) & 0x1;
    VkMemoryAllocateFlagsInfo banderas{};
    banderas.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO;
    banderas.flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT;
    VkMemoryAllocateInfo reserva{};
    reserva.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    reserva.pNext = &banderas;
    reserva.allocationSize = requisitos.size;
    reserva.memoryTypeIndex = subida_tipo_;
    if (dfn_.vkAllocateMemory(device_, &reserva, nullptr, &subida_memoria_) != VK_SUCCESS) {
      return false;
    }
    subida_tamano_real_ = requisitos.size;
    if (dfn_.vkBindBufferMemory(device_, subida_, subida_memoria_, 0) != VK_SUCCESS) {
      return false;
    }
    void* mapeado = nullptr;
    if (dfn_.vkMapMemory(device_, subida_memoria_, 0, VK_WHOLE_SIZE, 0, &mapeado) != VK_SUCCESS) {
      return false;
    }
    subida_datos_ = static_cast<uint8_t*>(mapeado);
    VkBufferDeviceAddressInfo direccion{};
    direccion.sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO;
    direccion.buffer = subida_;
    subida_direccion_ = direccion_bufer_(device_, &direccion);
    return subida_direccion_ != 0;
  }

  void MedirMemoriaSubida() {
    if (!REXCVAR_GET(nfsmw_nativo_diag_memoria_subida)) {
      return;
    }
    constexpr VkDeviceSize kBytes = VkDeviceSize(8) << 20;
    std::vector<uint8_t> origen(static_cast<size_t>(kBytes));
    for (size_t i = 0; i < origen.size(); ++i) {
      origen[i] = uint8_t((i * 131) ^ (i >> 11));
    }
    const auto& tipos = dispositivo_->memory_types();
    std::string informe;
    for (uint32_t tipo = 0; tipo < 32; ++tipo) {
      if (!((tipos.host_visible >> tipo) & 1)) {
        continue;
      }
      VkMemoryAllocateInfo reserva{};
      reserva.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
      reserva.allocationSize = kBytes;
      reserva.memoryTypeIndex = tipo;
      VkDeviceMemory memoria = VK_NULL_HANDLE;
      if (dfn_.vkAllocateMemory(device_, &reserva, nullptr, &memoria) != VK_SUCCESS) {
        continue;
      }
      void* mapeado = nullptr;
      if (dfn_.vkMapMemory(device_, memoria, 0, VK_WHOLE_SIZE, 0, &mapeado) == VK_SUCCESS) {
        using Reloj = std::chrono::steady_clock;
        std::memcpy(mapeado, origen.data(), size_t(kBytes));
        const auto antes = Reloj::now();
        std::memcpy(mapeado, origen.data(), size_t(kBytes));
        const auto copiado = Reloj::now();
        const bool coherente = (tipos.host_coherent >> tipo) & 1;
        if (!coherente) {
          VkMappedMemoryRange rango{};
          rango.sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE;
          rango.memory = memoria;
          rango.size = VK_WHOLE_SIZE;
          dfn_.vkFlushMappedMemoryRanges(device_, 1, &rango);
        }
        const auto publicado = Reloj::now();
        const double segundos = std::chrono::duration<double>(copiado - antes).count();
        informe += fmt::format(
            "{}tipo {} ({}{}): {:.0f} MB/s{}", informe.empty() ? "" : "; ", tipo,
            ((tipos.host_cached >> tipo) & 1) ? "con cache de CPU" : "sin cache de CPU", coherente ? ", coherente" : "",
            segundos > 0 ? 8.0 / segundos : 0.0,
            coherente ? std::string()
                      : fmt::format(", publicar {:.2f} ms",
                                    std::chrono::duration<double, std::milli>(publicado - copiado).count()));
        dfn_.vkUnmapMemory(device_, memoria);
      }
      dfn_.vkFreeMemory(device_, memoria, nullptr);
    }
    REXLOG_INFO("[nativo] C6: escritura desde la CPU por tipo de memoria (8 MB): {}",
                informe.empty() ? std::string("sin tipos medibles") : informe);
  }

  bool CrearDescriptores() {
    static constexpr VkDescriptorType kTipos[4] = {
        VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,
        VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, VK_DESCRIPTOR_TYPE_SAMPLER};
    const VkDescriptorBindingFlags banderas_enlace =
        VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT | VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT |
        VK_DESCRIPTOR_BINDING_UPDATE_UNUSED_WHILE_PENDING_BIT;
    for (uint32_t i = 0; i < 4; ++i) {
      VkDescriptorSetLayoutBinding enlace{};
      enlace.binding = 0;
      enlace.descriptorType = kTipos[i];
      enlace.descriptorCount = kCapacidadMonton[i];
      enlace.stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
      VkDescriptorSetLayoutBindingFlagsCreateInfo banderas{};
      banderas.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO;
      banderas.bindingCount = 1;
      banderas.pBindingFlags = &banderas_enlace;
      VkDescriptorSetLayoutCreateInfo info{};
      info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
      info.pNext = &banderas;
      info.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT;
      info.bindingCount = 1;
      info.pBindings = &enlace;
      if (dfn_.vkCreateDescriptorSetLayout(device_, &info, nullptr, &layouts_[i]) != VK_SUCCESS) {
        return false;
      }
      montones_[i].capacidad = kCapacidadMonton[i];
    }
    const VkDescriptorPoolSize tamanos[2] = {
        {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,
         kCapacidadMonton[0] + kCapacidadMonton[1] + kCapacidadMonton[2]},
        {VK_DESCRIPTOR_TYPE_SAMPLER, kCapacidadMonton[3]}};
    VkDescriptorPoolCreateInfo info_pool{};
    info_pool.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    info_pool.flags = VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT;
    info_pool.maxSets = 4;
    info_pool.poolSizeCount = 2;
    info_pool.pPoolSizes = tamanos;
    if (dfn_.vkCreateDescriptorPool(device_, &info_pool, nullptr, &pool_) != VK_SUCCESS) {
      return false;
    }
    VkDescriptorSetAllocateInfo reserva{};
    reserva.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    reserva.descriptorPool = pool_;
    reserva.descriptorSetCount = 4;
    reserva.pSetLayouts = layouts_.data();
    if (dfn_.vkAllocateDescriptorSets(device_, &reserva, sets_.data()) != VK_SUCCESS) {
      return false;
    }
    usar_ubo_ = REXCVAR_GET(nfsmw_nativo_constantes_ubo);
    cache_entre_fotogramas_ = REXCVAR_GET(nfsmw_nativo_cache_texturas_entre_fotogramas);
    REXLOG_INFO("[nativo] C6: caches de texturas entre fotogramas (nfsmw_nativo_cache_texturas_entre_fotogramas) = {}",
                cache_entre_fotogramas_ ? "SI" : "no");
    mipmaps_ = REXCVAR_GET(nfsmw_nativo_mipmaps);
    REXLOG_INFO("[nativo] C3: niveles de mip de las texturas (nfsmw_nativo_mipmaps) = {}", mipmaps_ ? "SI" : "no");
    texturas_mb_max_ = REXCVAR_GET(nfsmw_nativo_texturas_mb_max);
    prueba_sin_memoria_cada_ = REXCVAR_GET(nfsmw_nativo_prueba_sin_memoria_cada);
    if (prueba_sin_memoria_cada_ > 0) {
      REXLOG_WARN("[nativo] C3: PRUEBA activa: se fingira falta de memoria cada {} reservas de textura",
                  prueba_sin_memoria_cada_);
    }
    REXLOG_INFO("[nativo] C3: limite de la cache de texturas (nfsmw_nativo_texturas_mb_max) = {} MB{}", texturas_mb_max_,
                texturas_mb_max_ > 0 ? "" : " (sin limite)");
    diag_mips_ = REXCVAR_GET(nfsmw_nativo_diag_mips);
    if (diag_mips_) {
      REXLOG_INFO("[nativo] C3: diagnostico de mips (nfsmw_nativo_diag_mips) = SI");
    }
    alineacion_ubo_ = std::max<VkDeviceSize>(16, dispositivo_->properties().minUniformBufferOffsetAlignment);
    alternar_ubo_s_ = REXCVAR_GET(nfsmw_nativo_constantes_ubo_alternar_s);
    REXLOG_INFO("[nativo] C6: constantes por UBO dinamico (nfsmw_nativo_constantes_ubo) = {}; alternar cada {} s; "
                "alineacion {} bytes",
                usar_ubo_ ? "SI" : "no", alternar_ubo_s_, alineacion_ubo_);
    std::array<VkDescriptorSetLayoutBinding, 3> enlaces_ubo{};
    for (uint32_t b = 0; b < 3; ++b) {
      enlaces_ubo[b].binding = b;
      enlaces_ubo[b].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
      enlaces_ubo[b].descriptorCount = 1;
      enlaces_ubo[b].stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
    }
    VkDescriptorSetLayoutCreateInfo info_ubo{};
    info_ubo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    info_ubo.bindingCount = 3;
    info_ubo.pBindings = enlaces_ubo.data();
    if (dfn_.vkCreateDescriptorSetLayout(device_, &info_ubo, nullptr, &layout_ubo_) != VK_SUCCESS) {
      return false;
    }
    const VkDescriptorPoolSize tamano_ubo{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 3 * uint32_t(sets_ubo_.size())};
    VkDescriptorPoolCreateInfo info_pool_ubo{};
    info_pool_ubo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    info_pool_ubo.maxSets = uint32_t(sets_ubo_.size());
    info_pool_ubo.poolSizeCount = 1;
    info_pool_ubo.pPoolSizes = &tamano_ubo;
    if (dfn_.vkCreateDescriptorPool(device_, &info_pool_ubo, nullptr, &pool_ubo_) != VK_SUCCESS) {
      return false;
    }
    std::array<VkDescriptorSetLayout, kRanurasDeTrabajo> layouts_ubo;
    layouts_ubo.fill(layout_ubo_);
    VkDescriptorSetAllocateInfo reserva_ubo{};
    reserva_ubo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    reserva_ubo.descriptorPool = pool_ubo_;
    reserva_ubo.descriptorSetCount = uint32_t(sets_ubo_.size());
    reserva_ubo.pSetLayouts = layouts_ubo.data();
    if (dfn_.vkAllocateDescriptorSets(device_, &reserva_ubo, sets_ubo_.data()) != VK_SUCCESS) {
      return false;
    }
    for (size_t ranura = 0; ranura < sets_ubo_.size(); ++ranura) {
      const VkDescriptorBufferInfo bloques[3] = {{subidas_[ranura].bufer, 0, kUboBytesVs},
                                                 {subidas_[ranura].bufer, 0, kUboBytesPs},
                                                 {compartidas_aparte_ ? compartidas_bufs_[ranura].bufer
                                                                      : subidas_[ranura].bufer,
                                                  0, kUboBytesCompartidas}};
      std::array<VkWriteDescriptorSet, 3> escrituras_ubo{};
      for (uint32_t b = 0; b < 3; ++b) {
        escrituras_ubo[b].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        escrituras_ubo[b].dstSet = sets_ubo_[ranura];
        escrituras_ubo[b].dstBinding = b;
        escrituras_ubo[b].descriptorCount = 1;
        escrituras_ubo[b].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
        escrituras_ubo[b].pBufferInfo = &bloques[b];
      }
      dfn_.vkUpdateDescriptorSets(device_, 3, escrituras_ubo.data(), 0, nullptr);
    }
    const VkPushConstantRange rango{VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0,
                                    24};
    VkPipelineLayoutCreateInfo info_layout{};
    info_layout.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    const std::array<VkDescriptorSetLayout, 5> layouts_pipeline = {layouts_[0], layouts_[1], layouts_[2],
                                                                    layouts_[3], layout_ubo_};
    info_layout.setLayoutCount = 5;
    info_layout.pSetLayouts = layouts_pipeline.data();
    info_layout.pushConstantRangeCount = 1;
    info_layout.pPushConstantRanges = &rango;
    return dfn_.vkCreatePipelineLayout(device_, &info_layout, nullptr, &layout_pipeline_) ==
           VK_SUCCESS;
  }

  bool CrearVacias() {
    const std::array<std::pair<VkImageViewType, uint32_t>, 3> tipos = {
        {{VK_IMAGE_VIEW_TYPE_2D, 1}, {VK_IMAGE_VIEW_TYPE_3D, 1}, {VK_IMAGE_VIEW_TYPE_CUBE, 6}}};
    for (uint32_t i = 0; i < 3; ++i) {
      VkImageCreateInfo info{};
      info.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
      info.imageType = i == 1 ? VK_IMAGE_TYPE_3D : VK_IMAGE_TYPE_2D;
      info.flags = i == 2 ? VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT : 0;
      info.format = VK_FORMAT_R8G8B8A8_UNORM;
      info.extent = {1, 1, 1};
      info.mipLevels = 1;
      info.arrayLayers = tipos[i].second;
      info.samples = VK_SAMPLE_COUNT_1_BIT;
      info.tiling = VK_IMAGE_TILING_OPTIMAL;
      info.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
      info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
      info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
      if (!rex::ui::vulkan::util::CreateDedicatedAllocationImage(
              dispositivo_, info, rex::ui::vulkan::util::MemoryPurpose::kDeviceLocal,
              vacias_[i].imagen, vacias_[i].memoria)) {
        return false;
      }
      VkImageViewCreateInfo vista{};
      vista.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
      vista.image = vacias_[i].imagen;
      vista.viewType = tipos[i].first;
      vista.format = VK_FORMAT_R8G8B8A8_UNORM;
      vista.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, tipos[i].second};
      if (dfn_.vkCreateImageView(device_, &vista, nullptr, &vacias_[i].vista) != VK_SUCCESS) {
        return false;
      }
      vacias_[i].ancho = vacias_[i].alto = 1;
      vacias_[i].formato = VK_FORMAT_R8G8B8A8_UNORM;
      EscribirImagen(i, 0, vacias_[i].vista);
    }
    VkSamplerCreateInfo sampler{};
    sampler.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    sampler.addressModeU = sampler.addressModeV = sampler.addressModeW =
        VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sampler.maxLod = VK_LOD_CLAMP_NONE;
    if (dfn_.vkCreateSampler(device_, &sampler, nullptr, &sampler_vacio_) != VK_SUCCESS) {
      return false;
    }
    EscribirSampler(0, sampler_vacio_);
    return true;
  }

  bool PrepararVacias() {
    if (vacias_preparadas_) {
      return true;
    }
    const VkCommandBuffer subida = contexto_->ComandosSubida();
    if (!subida) {
      return false;
    }
    for (uint32_t i = 0; i < 3; ++i) {
      const uint32_t capas = i == 2 ? 6 : 1;
      Barrera(subida, vacias_[i].imagen, capas);
      VkClearColorValue cero{};
      if (REXCVAR_GET(nfsmw_nativo_diag_vacias_grises)) {
        cero.float32[0] = cero.float32[1] = cero.float32[2] = 0.5f;
        cero.float32[3] = 1.0f;
      }
      const VkImageSubresourceRange rango{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, capas};
      dfn_.vkCmdClearColorImage(subida, vacias_[i].imagen, VK_IMAGE_LAYOUT_GENERAL, &cero, 1,
                                &rango);
      vacias_[i].preparada = true;
    }
    vacias_preparadas_ = true;
    return true;
  }

  void Barrera(VkCommandBuffer cmd, VkImage imagen, uint32_t capas) {
    VkImageMemoryBarrier barrera{};
    barrera.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    barrera.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    barrera.newLayout = VK_IMAGE_LAYOUT_GENERAL;
    barrera.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrera.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrera.image = imagen;
    barrera.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, VK_REMAINING_MIP_LEVELS, 0, capas};
    barrera.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    dfn_.vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                              VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1,
                              &barrera);
  }

  void EscribirImagen(uint32_t monton, uint32_t ranura, VkImageView vista) {
    VkDescriptorImageInfo imagen{};
    imagen.imageView = vista;
    imagen.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
    VkWriteDescriptorSet escritura{};
    escritura.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    escritura.dstSet = sets_[monton];
    escritura.dstBinding = 0;
    escritura.dstArrayElement = ranura;
    escritura.descriptorCount = 1;
    escritura.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
    escritura.pImageInfo = &imagen;
    dfn_.vkUpdateDescriptorSets(device_, 1, &escritura, 0, nullptr);
  }

  void EscribirSampler(uint32_t ranura, VkSampler sampler) {
    VkDescriptorImageInfo imagen{};
    imagen.sampler = sampler;
    VkWriteDescriptorSet escritura{};
    escritura.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    escritura.dstSet = sets_[3];
    escritura.dstBinding = 0;
    escritura.dstArrayElement = ranura;
    escritura.descriptorCount = 1;
    escritura.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER;
    escritura.pImageInfo = &imagen;
    dfn_.vkUpdateDescriptorSets(device_, 1, &escritura, 0, nullptr);
  }

  uint32_t ReservarRanura(uint32_t monton) {
    auto& m = montones_[monton];
    if (!m.libres.empty()) {
      const uint32_t ranura = m.libres.back();
      m.libres.pop_back();
      return ranura;
    }
    return m.siguiente < m.capacidad ? m.siguiente++ : 0;
  }

  const EntradaVertices* EntradaDe(const PeticionDibujo& p) {
    if (entrada_generacion_ == p.generacion_vs && entrada_vs_ == p.vs) {
      if (entrada_valida_) {
        ++entradas_reutilizadas_;
        return entrada_actual_;
      }
      ++rechazados_;
      ++causas_[entrada_causa_];
      return nullptr;
    }
    entrada_generacion_ = p.generacion_vs;
    entrada_vs_ = p.vs;
    entrada_valida_ = false;
    const uint64_t clave_entrada = ClaveEntrada(p);
    if (clave_entrada) {
      if (const auto it = entradas_cache_.find(clave_entrada); it != entradas_cache_.end()) {
        entrada_actual_ = &it->second;
        entrada_valida_ = true;
        entrada_causa_ = 0;
        ++entradas_cache_aciertos_;
        return entrada_actual_;
      }
    }
    entrada_ = EntradaVertices{};
    const uint64_t rechazados_antes = rechazados_;
    const auto antes_entrada = std::chrono::steady_clock::now();
    const EntradaVertices* entrada = CalcularEntrada(p);
    ns_entradas_ += uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                 std::chrono::steady_clock::now() - antes_entrada)
                                 .count());
    ++entradas_calculadas_;
    entrada_causa_ = rechazados_ != rechazados_antes ? ultima_causa_ : 0;
    entrada_actual_ = &entrada_;
    if (entrada && clave_entrada && entradas_cache_.size() < 4096) {
      entradas_cache_.emplace(clave_entrada, entrada_);
    }
    return entrada;
  }

  uint64_t ClaveEntrada(const PeticionDibujo& p) const {
    const EntradaShader& vs = *p.vs;
    const auto& parcheado = p.vs_microcodigo;
    if (parcheado.size() != vs.microcodigo.size() || vs.elementos.size() > 32) {
      return 0;
    }
    std::array<uint32_t, 32 * 6> palabras;
    size_t n = 0;
    for (const ElementoVertice& elemento : vs.elementos) {
      const size_t i = size_t(elemento.instruccion) * 3;
      if (i + 2 >= parcheado.size()) {
        return 0;
      }
      palabras[n++] = (uint32_t(elemento.instruccion) << 16) | (uint32_t(elemento.uso) << 8) |
                      elemento.indice_uso;
      palabras[n++] = vs.microcodigo[i];
      palabras[n++] = vs.microcodigo[i + 1];
      palabras[n++] = parcheado[i];
      palabras[n++] = parcheado[i + 1];
      palabras[n++] = parcheado[i + 2];
    }
    const uint64_t clave =
        XXH3_64bits_withSeed(palabras.data(), n * sizeof(uint32_t), uint64_t(uintptr_t(p.vs)));
    return clave ? clave : 1;
  }

  const EntradaVertices* CalcularEntrada(const PeticionDibujo& p) {
    const EntradaShader& vs = *p.vs;
    entrada_.remapeos.fill(kRemapeoIdentidad);
    const auto& parcheado = p.vs_microcodigo;
    if (parcheado.size() != vs.microcodigo.size()) {
      Rechazar(20, "el VS del anillo no tiene la longitud del contenedor");
      return nullptr;
    }
    uint32_t ubicaciones_usadas = 0;
    for (const ElementoVertice& elemento : vs.elementos) {
      const uint32_t registro = (vs.microcodigo[size_t(elemento.instruccion) * 3] >> 12) & 0x3F;
      const uint32_t original = vs.microcodigo[size_t(elemento.instruccion) * 3 + 1] & 0xFFF;
      size_t q = SIZE_MAX;
      for (const ElementoVertice& otro : vs.elementos) {
        const size_t i = size_t(otro.instruccion) * 3;
        if (((parcheado[i] >> 12) & 0x3F) != registro || (parcheado[i] & 0x1F) != 0) {
          continue;
        }
        if (q == SIZE_MAX) {
          q = i;
        }
        if (MascaraEscrita(parcheado[i + 1] & 0xFFF) == MascaraEscrita(original)) {
          q = i;
          break;
        }
      }
      if (q == SIZE_MAX) {
        if (avisados_vs_.size() < 16 && avisados_vs_.insert(vs.numero).second) {
          std::string detalle;
          for (const ElementoVertice& otro : vs.elementos) {
            const size_t i = size_t(otro.instruccion) * 3;
            detalle += fmt::format(" {}{}@{}: original r{} op{}, parcheado r{} op{} {:08X} {:08X} {:08X};",
                                   NombreUso(otro.uso), otro.indice_uso, otro.instruccion,
                                   (vs.microcodigo[i] >> 12) & 0x3F, vs.microcodigo[i] & 0x1F,
                                   (parcheado[i] >> 12) & 0x3F, parcheado[i] & 0x1F, parcheado[i],
                                   parcheado[i + 1], parcheado[i + 2]);
          }
          REXLOG_WARN("[nativo] C6 diag: VS n{} sin fetch para {}{} (registro r{}):{}", vs.numero,
                      NombreUso(elemento.uso), elemento.indice_uso, registro, detalle);
        }
        Rechazar(21, "fetch de vertices no encontrado en el VS parcheado");
        return nullptr;
      }
      const uint32_t d0 = parcheado[q], d1 = parcheado[q + 1], d2 = parcheado[q + 2];
      const uint32_t ranura = ((d0 >> 20) & 0x1F) * 3 + ((d0 >> 25) & 0x3);
      const uint32_t formato = (d1 >> 16) & 0x3F;
      const uint32_t zancada = (d2 & 0xFF) * 4;
      const int32_t offset = (int32_t(d2 << 1) >> 9) * 4;
      const int32_t ubicacion = UbicacionDeUso(elemento.uso, elemento.indice_uso);
      if (ubicacion < 0 || ((ubicaciones_usadas >> ubicacion) & 0x1)) {
        Avisar(22, "elemento de vertices sin ubicacion libre en el shader: se omite");
        continue;
      }
      const uint32_t codigo = CodigoRemapeo(original, d1 & 0xFFF);
      if (codigo != kRemapeoIdentidad && avisos_swizzle_ < 24) {
        ++avisos_swizzle_;
        REXLOG_INFO("[nativo] C6: VS n{} {}{} (formato {}): swizzle original {:03X}, parcheado {:03X}, "
                    "remapeo {:03X}",
                    vs.numero, NombreUso(elemento.uso), elemento.indice_uso, formato, original,
                    d1 & 0xFFF, codigo);
      }
      bool r11g11b10 = false;
      const VkFormat vk = FormatoAtributo(formato, EntradaEntera(elemento.uso), (d1 >> 12) & 0x1,
                                          (d1 >> 13) & 0x1, false, r11g11b10);
      if (vk == VK_FORMAT_UNDEFINED) {
        Rechazar(300 + formato, "formato de vertice todavia no soportado");
        return nullptr;
      }
      if (r11g11b10) {
        entrada_.especializacion |= 0x1;
      }
      uint32_t enlace = 0;
      while (enlace < entrada_.enlaces.size() && entrada_.enlaces[enlace].ranura != ranura) {
        ++enlace;
      }
      if (enlace == entrada_.enlaces.size()) {
        entrada_.enlaces.push_back({ranura, zancada});
      } else if (!entrada_.enlaces[enlace].zancada) {
        entrada_.enlaces[enlace].zancada = zancada;
      }
      if (offset < 0) {
        Rechazar(24, "offset de vertice negativo");
        return nullptr;
      }
      entrada_.atributos.push_back({uint32_t(ubicacion), enlace, vk, uint32_t(offset)});
      entrada_.remapeos[ubicacion] = codigo;
      ubicaciones_usadas |= uint32_t(1) << ubicacion;
    }
    for (const EnlaceVertices& enlace : entrada_.enlaces) {
      if (!enlace.zancada) {
        Rechazar(25, "stream de vertices sin zancada");
        return nullptr;
      }
    }
    uint64_t huella = XXH3_64bits(entrada_.atributos.data(),
                                  entrada_.atributos.size() * sizeof(AtributoVertices));
    huella = XXH3_64bits_withSeed(entrada_.enlaces.data(),
                                  entrada_.enlaces.size() * sizeof(EnlaceVertices), huella);
    entrada_.huella = huella ^ entrada_.especializacion;
    entrada_valida_ = true;
    return &entrada_;
  }

  void PrepararTextura(const uint32_t* f, uint32_t& ranura, uint32_t& monton,
                       VkDeviceSize& bytes_subida, bool& muestreo_puntual, uint64_t& valido_hasta,
                       uint32_t& ancho_host_out, uint32_t& alto_host_out) {
    ranura = 0;
    monton = 0;
    ancho_host_out = 0;
    alto_host_out = 0;
    muestreo_puntual = false;
    valido_hasta = fotograma_;
    if ((f[0] & 0x3) != uint32_t(xenos::FetchConstantType::kTexture)) {
      return;
    }
    const uint32_t dimension = (f[5] >> 9) & 0x3;
    const bool cubo = dimension == uint32_t(xenos::DataDimension::kCube);
    const bool volumen = dimension == uint32_t(xenos::DataDimension::k3D);
    if (dimension != uint32_t(xenos::DataDimension::k2DOrStacked) && !cubo && !volumen) {
      Avisar(30, "texturas 1D todavia no soportadas: se usa una vacia");
      return;
    }
    monton = cubo ? 2 : volumen ? 1 : 0;
    const uint32_t capas = cubo ? 6 : 1;
    if ((f[0] >> 2) & 0xFF) {
      Avisar(31, "texturas con signo o gamma: se leen sin signo");
    }
    const uint32_t swizzle = (f[3] >> 1) & 0xFFF;
    const uint32_t base = (f[1] >> 12) << 12;
    if (!cubo && !volumen) {
      if (const ImagenNativa* resuelta = contexto_->TexturaResuelta(base & 0x1FFFFFFF)) {
        ancho_host_out = resuelta->ancho;
        alto_host_out = resuelta->alto;
        if (avisos_invtam_resuelta_.insert(uint64_t(resuelta->ancho) << 32 | resuelta->alto).second) {
          REXLOG_INFO("[nativo] C3: textura resuelta {}x{}: 1/tamano = {:.6f}, {:.6f}",
                      resuelta->ancho, resuelta->alto, 1.0f / float(resuelta->ancho),
                      1.0f / float(resuelta->alto));
        }
        if (EsProfundidad(resuelta->formato)) {
          ranura = RanuraVista(resuelta->imagen, resuelta->formato, swizzle, kSwizzleRRRR);
          muestreo_puntual = true;
          valido_hasta = fotograma_;
          return;
        }
        ranura = RanuraVista(resuelta->imagen, resuelta->formato, swizzle,
                             resuelta->intercambio_rb ? kSwizzleBGRA : kSwizzleRGBA);
        valido_hasta = fotograma_;
        return;
      }
    }
    const uint32_t formato = f[1] & 0x3F;
    FormatoTextura tf;
    if (!FormatoTexturaDe(formato, tf)) {
      Avisar(400 + formato, "formato de textura todavia no soportado: se usa una vacia");
      return;
    }
    const uint32_t ancho = volumen ? (f[2] & 0x7FF) + 1 : (f[2] & 0x1FFF) + 1;
    const uint32_t alto = volumen ? ((f[2] >> 11) & 0x7FF) + 1 : ((f[2] >> 13) & 0x1FFF) + 1;
    const uint32_t fondo = volumen ? ((f[2] >> 22) & 0x3FF) + 1 : 0;
    if (volumen && tf.bloque > 1) {
      Avisar(38, "textura 3D comprimida: se usa una vacia");
      return;
    }
    const uint32_t bloques_x = (ancho + tf.bloque - 1) / tf.bloque;
    const uint32_t bloques_y = (alto + tf.bloque - 1) / tf.bloque;
    const uint32_t pitch_bloques = std::max<uint32_t>((((f[0] >> 22) & 0x1FF) << 5) / tf.bloque, 1);
    const uint64_t zancada_cara =
        (uint64_t((pitch_bloques + 31) & ~uint32_t(31)) * tf.bytes *
             ((bloques_y + 31) & ~uint32_t(31)) +
         4095) &
        ~uint64_t(4095);
    const uint32_t claves[5] = {f[0] & 0xFFC003FC, f[1], f[2], (f[4] >> 2) & 0xFF, f[5] >> 9};
    const uint64_t clave = XXH3_64bits(claves, sizeof(claves));

    const bool mosaico_textura = (f[0] >> 31) & 0x1;
    const uint64_t dir_base = uint64_t(base) & 0x1FFFFFFF;
    const uint64_t dir_mips = uint64_t((f[5] >> 12) & 0x1FFFF) << 12;
    const uint32_t nivel_empaquetado =
        mipmaps_ && !volumen && ((f[5] >> 11) & 0x1) ? NivelEmpaquetado(ancho, alto) : UINT32_MAX;
    uint32_t nivel_max = 0;
    bool leer_base = true;
    if (mipmaps_ && !volumen && dir_mips != 0) {
      const uint32_t tam_max = Log2Suelo(std::max(ancho, alto));
      uint32_t nivel_min = std::min((f[4] >> 2) & 0xFu, tam_max);
      nivel_max = std::max(std::min((f[4] >> 6) & 0xFu, tam_max), nivel_min);
      if (nivel_max != 0) {
        if (dir_base == 0) {
          nivel_min = std::max(nivel_min, 1u);
        }
        leer_base = nivel_min == 0;
      }
    }
    struct RegionMip {
      uint64_t desplazamiento = 0;
      uint64_t fila_bytes = 0;
      uint64_t zancada = 0;
      uint32_t pitch_bloques = 0;
    };
    std::array<RegionMip, 16> regiones{};
    uint64_t extension_mips = 0;
    if (nivel_max != 0) {
      const uint32_t ultima = nivel_empaquetado == 0 ? 0 : std::min(nivel_max, nivel_empaquetado);
      for (uint32_t s = nivel_empaquetado == 0 ? 0 : 1; s <= ultima; ++s) {
        RegionMip& region = regiones[s];
        const uint32_t fila_texels = std::max(std::bit_ceil(ancho) >> s, 1u);
        const uint32_t filas_texels = std::max(std::bit_ceil(alto) >> s, 1u);
        region.pitch_bloques = ((fila_texels + tf.bloque - 1) / tf.bloque + 31) & ~31u;
        region.fila_bytes = uint64_t(region.pitch_bloques) * tf.bytes;
        if (!mosaico_textura) {
          region.fila_bytes = (region.fila_bytes + 255) & ~uint64_t(255);
        }
        const uint64_t filas_bloques = uint64_t(((filas_texels + tf.bloque - 1) / tf.bloque + 31) & ~31u);
        region.zancada = (region.fila_bytes * filas_bloques + 4095) & ~uint64_t(4095);
        region.desplazamiento = extension_mips;
        extension_mips += region.zancada * capas;
      }
      if (dir_mips + extension_mips > kMemoriaFisica) {
        nivel_max = 0;
        extension_mips = 0;
        leer_base = true;
      }
    }
    uint32_t base_ox = 0;
    uint32_t base_oy = 0;
    if (nivel_empaquetado == 0) {
      DesplazamientoEmpaquetado(ancho, alto, tf.bloque, 0, base_ox, base_oy);
    }

    if (cubo && copiar_imagen_) {
      std::array<const ImagenNativa*, 6> caras{};
      bool resueltas = true;
      for (uint32_t c = 0; c < 6 && resueltas; ++c) {
        caras[c] = contexto_->TexturaResuelta(
            uint32_t((uint64_t(base) + c * zancada_cara) & 0x1FFFFFFF));
        resueltas = caras[c] && caras[c]->formato == VK_FORMAT_R8G8B8A8_UNORM &&
                    caras[c]->ancho >= ancho && caras[c]->alto >= alto;
      }
      if (resueltas) {
        const uint64_t clave_resuelto = clave ^ 0x9E3779B97F4A7C15ull;
        Textura& textura = texturas_[clave_resuelto];
        if (textura.imagen.imagen == VK_NULL_HANDLE) {
          if (!CrearTextura(textura.imagen, VK_FORMAT_R8G8B8A8_UNORM, ancho, alto, capas)) {
            texturas_.erase(clave_resuelto);
            Avisar(32, "no se pudo crear una textura");
            return;
          }
          textura.capas = capas;
          textura.bytes = uint64_t(ancho) * alto * 4 * capas;
          bytes_texturas_ += textura.bytes;
          REXLOG_INFO("[nativo] C3: cubo {:08X} {}x{} con sus caras resueltas por C2 (fetch {:08X} "
                      "{:08X} {:08X} {:08X} {:08X} {:08X})",
                      base, ancho, alto, f[0], f[1], f[2], f[3], f[4], f[5]);
        }
        if (textura.fotograma != fotograma_) {
          const VkCommandBuffer subida = contexto_->ComandosSubida();
          if (!subida) {
            return;
          }
          textura.fotograma = fotograma_;
          if (!textura.imagen.preparada) {
            Barrera(subida, textura.imagen.imagen, capas);
            textura.imagen.preparada = true;
          }
          for (uint32_t c = 0; c < 6; ++c) {
            VkImageCopy copia{};
            copia.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            copia.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, c, 1};
            copia.extent = {ancho, alto, 1};
            copiar_imagen_(subida, caras[c]->imagen, VK_IMAGE_LAYOUT_GENERAL, textura.imagen.imagen,
                           VK_IMAGE_LAYOUT_GENERAL, 1, &copia);
          }
          ++cubos_refrescados_;
          const auto ahora = std::chrono::steady_clock::now();
          if (ahora - informe_cubos_ >= std::chrono::seconds(10)) {
            NFSMW_INFORME_ANILLO("[nativo] C3 cubos con caras de C2: {} refrescos en {} trabajos",
                                 cubos_refrescados_ - cubos_refrescados_previos_,
                                 fotograma_ - fotograma_informe_cubos_);
            informe_cubos_ = ahora;
            cubos_refrescados_previos_ = cubos_refrescados_;
            fotograma_informe_cubos_ = fotograma_;
          }
        }
        ranura = RanuraVista(textura.imagen.imagen, VK_FORMAT_R8G8B8A8_UNORM, swizzle,
                             caras[0]->intercambio_rb ? kSwizzleBGRA : kSwizzleRGBA, monton);
        ancho_host_out = textura.imagen.ancho;
        alto_host_out = textura.imagen.alto;
        return;
      }
    }

    Textura& textura = texturas_[clave];
    if (textura.imagen.imagen == VK_NULL_HANDLE) {
      const uint32_t ancho_host = tf.bloque > 1 ? (ancho + 3) & ~uint32_t(3) : ancho;
      const uint32_t alto_host = tf.bloque > 1 ? (alto + 3) & ~uint32_t(3) : alto;
      const uint32_t niveles = std::min(nivel_max + 1, Log2Suelo(std::max(ancho_host, alto_host)) + 1);
      const auto antes_crear = std::chrono::steady_clock::now();
      const uint64_t espera_antes_crear = ns_espera_enlaces_total_;
      midiendo_creacion_ = true;
      const bool creada = CrearTexturaEnHilo(textura, tf.formato, ancho_host, alto_host, capas, fondo, niveles) ||
                          CrearTextura(textura.imagen, tf.formato, ancho_host, alto_host, capas, fondo, niveles);
      midiendo_creacion_ = false;
      {
        const uint64_t ns = uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                         std::chrono::steady_clock::now() - antes_crear)
                                         .count());
        const uint64_t espera = ns_espera_enlaces_total_ - espera_antes_crear;
        const uint64_t propio = ns > espera ? ns - espera : 0;
        nfsmw::esperas::g_ns_crear_texturas.fetch_add(propio, std::memory_order_relaxed);
        ns_crear_informe_ += propio;
      }
      if (!creada) {
        texturas_.erase(clave);
        Avisar(32, "no se pudo crear una textura");
        return;
      }
      textura.capas = capas;
      textura.fondo = fondo;
      textura.niveles = niveles;
      niveles_mip_subidos_ += niveles - 1;
      if (DiagReutilizar()) {
        QuitarContenidoTextura(textura, clave);
        const uint32_t forma[5] = {claves[0], f[1] & 0x7FF, claves[2], claves[3], (f[5] >> 9) & 0x7};
        textura.forma_contenido = XXH3_64bits(forma, sizeof(forma));
        textura.direccion = base;
        textura.contenido_por_medir = true;
      }
      for (uint32_t n = 0; n < niveles; ++n) {
        textura.bytes += uint64_t((std::max(ancho_host >> n, 1u) + tf.bloque - 1) / tf.bloque) *
                         ((std::max(alto_host >> n, 1u) + tf.bloque - 1) / tf.bloque) * tf.bytes * capas *
                         (fondo ? fondo : 1);
      }
      bytes_texturas_ += textura.bytes;
      {
        ++texturas_creadas_;
        nfsmw::esperas::g_texturas_creadas.fetch_add(1, std::memory_order_relaxed);
        const uint64_t forma = XXH3_64bits_withSeed(&base, sizeof(base), (uint64_t(formato) << 40) ^
                                                                              (uint64_t(ancho) << 20) ^ alto);
        if (creadas_por_direccion_[base]++ > 0) {
          ++creadas_en_direccion_vista_;
        }
        const auto [it_forma, nueva_forma] = clave_por_forma_.try_emplace(forma, clave);
        if (!nueva_forma && it_forma->second != clave) {
          ++creadas_misma_forma_otra_clave_;
          it_forma->second = clave;
          const auto [it_palabras, nuevas] = palabras_por_forma_.try_emplace(forma);
          if (!nuevas && std::equal(std::begin(claves), std::end(claves), it_palabras->second.begin())) {
            const uint64_t veces = ++claves_incoherentes_;
            if (veces == 1 || veces == 10 || veces == 100 || veces == 1000 || veces % 10000 == 0) {
              REXLOG_ERROR("[nativo] C3 clave de textura INCOHERENTE ({} veces): {:08X} {}x{} formato {} con las "
                           "mismas cinco palabras que la vez anterior y otra clave; la clave no sale de sus palabras",
                           veces, base, ancho, alto, formato);
            }
          }
          if (!nuevas && avisos_otra_clave_ < 40) {
            ++avisos_otra_clave_;
            const auto& antes = it_palabras->second;
            REXLOG_INFO("[nativo] C3 misma textura con otra clave: {:08X} {}x{} formato {} | antes {:08X} {:08X} "
                        "{:08X} {:02X} {:06X} | ahora {:08X} {:08X} {:08X} {:02X} {:06X} | cambian {:08X} {:08X} "
                        "{:08X} {:02X} {:06X}",
                        base, ancho, alto, formato, antes[0], antes[1], antes[2], antes[3], antes[4], claves[0],
                        claves[1], claves[2], claves[3], claves[4], antes[0] ^ claves[0], antes[1] ^ claves[1],
                        antes[2] ^ claves[2], antes[3] ^ claves[3], antes[4] ^ claves[4]);
          }
          std::copy(std::begin(claves), std::end(claves), it_palabras->second.begin());
        } else if (nueva_forma) {
          auto& palabras = palabras_por_forma_[forma];
          std::copy(std::begin(claves), std::end(claves), palabras.begin());
        }
        if (texturas_creadas_ % 1024 == 0) {
          REXLOG_INFO("[nativo] C3 diag cache: {} texturas creadas ({} en la cache, {} MB): {} en una direccion que ya "
                      "tuvo otra textura; {} con la misma direccion, formato y tamano que otra pero distinta clave",
                      texturas_creadas_, texturas_.size(), bytes_texturas_ >> 20, creadas_en_direccion_vista_,
                      creadas_misma_forma_otra_clave_);
          AnotarMemoriaDeLaGpu();
        }
      }
      if (texturas_.size() <= 48) {
        REXLOG_INFO("[nativo] C3: textura {:08X} {}x{} formato {} {} orden {} pitch {} "
                    "swizzle {:03X} signos {:02X}{}; niveles {} (mips en {:08X}, empaquetados desde {})",
                    base, ancho, alto, formato, ((f[0] >> 31) & 0x1) ? "en mosaico" : "lineal",
                    (f[1] >> 6) & 0x3, ((f[0] >> 22) & 0x1FF) << 5, swizzle, (f[0] >> 2) & 0xFF,
                    cubo ? " (cubo)" : volumen ? " (3D)" : "", niveles, dir_mips,
                    nivel_empaquetado == UINT32_MAX ? std::string("ninguno") : std::to_string(nivel_empaquetado));
      }
    }
    ranura = RanuraVista(textura.imagen.imagen, tf.formato, swizzle, tf.swizzle_host, monton);
    ancho_host_out = textura.imagen.ancho;
    alto_host_out = textura.imagen.alto;
    if (textura.fotograma == fotograma_) {
      valido_hasta = std::max<uint64_t>(fotograma_, textura.siguiente ? textura.siguiente - 1 : 0);
      return;
    }
    if (textura.imagen.preparada && fotograma_ < textura.siguiente) {
      valido_hasta = textura.siguiente - 1;
      return;
    }
    textura.fotograma = fotograma_;
    if (textura.huella_trabajo == kTrabajoHuellaPublicado) {
      RecogerHuellas();
    }
    struct CronometroTextura {
      std::chrono::steady_clock::time_point inicio = std::chrono::steady_clock::now();
      ~CronometroTextura() {
        nfsmw::esperas::g_ns_texturas.fetch_add(
            uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - inicio)
                         .count()),
            std::memory_order_relaxed);
      }
    } cronometro_textura;
    if (!volumen) {
      const uint32_t log2_bloque = tf.bytes >= 16 ? 4 : tf.bytes >= 8 ? 3 : tf.bytes >= 4 ? 2
                                                                : tf.bytes >= 2 ? 1 : 0;
      const uint32_t bloques_x_leidos = bloques_x + base_ox;
      const uint32_t bloques_y_leidos = bloques_y + base_oy;
      const uint64_t extension_capa =
          ((f[0] >> 31) & 0x1)
              ? uint64_t(std::max<int64_t>(
                    DesplazamientoMosaico2D(int32_t((bloques_x_leidos - 1) & ~31u),
                                            int32_t((bloques_y_leidos - 1) & ~31u), pitch_bloques,
                                            log2_bloque),
                    0)) +
                    (log2_bloque == 0   ? 0xA00u
                     : log2_bloque == 1 ? 0xC00u
                                        : (0x400u << log2_bloque))
              : uint64_t(std::max(pitch_bloques, bloques_x_leidos)) * tf.bytes * (bloques_y_leidos - 1) +
                    uint64_t(bloques_x_leidos) * tf.bytes;
      const uint64_t inicio_crudo = uint64_t(base) & 0x1FFFFFFF;
      const uint64_t extension = (capas - 1) * zancada_cara + extension_capa;
      if (inicio_crudo + extension <= kMemoriaFisica) {
        if (muestreo_huellas_ < 0) {
          const int32_t cada = REXCVAR_GET(nfsmw_nativo_huellas_muestreo);
          muestreo_huellas_ = cada >= 2 ? std::min<int32_t>(cada, 64) : 0;
          REXLOG_INFO("[nativo] C3: recomprobacion de texturas estables por muestreo (nfsmw_nativo_huellas_muestreo) "
                      "= {}",
                      muestreo_huellas_ ? fmt::format("SI, 1 de cada {} completa; las {} primeras con las dos huellas",
                                                      muestreo_huellas_, kMuestrasAComprobar)
                                        : std::string("no, siempre la huella completa"));
        }
        const uint64_t bytes_completa = extension + extension_mips;
        const uint64_t bytes_de_muestra = BytesMuestra(extension) + BytesMuestra(extension_mips);
        const bool con_muestra = muestreo_huellas_ > 0 && textura.imagen.preparada && textura.intervalo >= 4 &&
                                 bytes_de_muestra * 2 <= bytes_completa;
        const bool muestra_util = con_muestra && textura.intervalo >= 8 && textura.muestra_valida;
        const bool solo_muestra = muestra_util && muestras_comprobadas_ >= kMuestrasAComprobar &&
                                  textura.muestras_seguidas + 1u < uint32_t(muestreo_huellas_);
        const uint64_t bytes_muestra = con_muestra ? bytes_de_muestra : 0;
        const uint64_t bytes_huella = solo_muestra ? bytes_muestra : bytes_completa + bytes_muestra;
        if (fotograma_huellas_ != fotograma_) {
          fotograma_huellas_ = fotograma_;
          bytes_huella_fotograma_ = 0;
        }
        if (presupuesto_huellas_ < 0) {
          presupuesto_huellas_ = std::max(REXCVAR_GET(nfsmw_nativo_huellas_kb_fotograma), 0);
          REXLOG_INFO("[nativo] C3: presupuesto de comprobaciones de texturas = {} KB por fotograma{}",
                      presupuesto_huellas_, presupuesto_huellas_ ? "" : " (sin limite)");
        }
        if (presupuesto_huellas_ && textura.imagen.preparada && textura.intervalo >= 8 &&
            textura.aplazamientos < kAplazamientoMax && bytes_huella_fotograma_ > 0 &&
            bytes_huella_fotograma_ + bytes_huella > uint64_t(presupuesto_huellas_) * 1024) {
          ++textura.aplazamientos;
          textura.siguiente = fotograma_ + 1 + (clave & 1);
          valido_hasta = textura.siguiente - 1;
          nfsmw::esperas::g_huellas_aplazadas.fetch_add(1, std::memory_order_relaxed);
          return;
        }
        textura.aplazamientos = 0;
        bytes_huella_fotograma_ += bytes_huella;
        nfsmw::esperas::g_bytes_huella.fetch_add(bytes_huella, std::memory_order_relaxed);
        const auto inicio_huella_cruda = std::chrono::steady_clock::now();
        const uint8_t* const crudo_base = memoria_->TranslatePhysical(uint32_t(inicio_crudo));
        const uint8_t* const crudo_mips = extension_mips ? memoria_->TranslatePhysical(uint32_t(dir_mips)) : nullptr;
        uint64_t muestra = 0;
        if (con_muestra) {
          muestra = HuellaMuestra(crudo_base, extension, 0);
          if (extension_mips) {
            muestra = HuellaMuestra(crudo_mips, extension_mips, muestra);
          }
          bytes_muestra_ += bytes_muestra;
          InformeMuestreo(inicio_huella_cruda);
        }
        const bool muestra_igual = muestra_util && muestra == textura.huella_muestra;
        if (solo_muestra && muestra_igual) {
          nfsmw::esperas::g_ns_huella_cruda.fetch_add(
              uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() -
                                                                            inicio_huella_cruda)
                           .count()),
              std::memory_order_relaxed);
          ++textura.muestras_seguidas;
          ++muestras_aciertos_;
          bytes_ahorrados_muestra_ += bytes_completa - bytes_muestra;
          textura.intervalo = std::min<uint32_t>(textura.intervalo * 2, 32);
          textura.siguiente = fotograma_ + textura.intervalo + (textura.intervalo == 32 ? (clave >> 7) & 7 : 0);
          valido_hasta = textura.siguiente - 1;
          return;
        }
        if (solo_muestra) {
          ++muestras_distintas_;
          bytes_huella_fotograma_ += bytes_completa;
          nfsmw::esperas::g_bytes_huella.fetch_add(bytes_completa, std::memory_order_relaxed);
        }
        if (!textura.imagen.preparada && huellas_fase_ != kHuellasApagado && !diag_mips_ && mosaico_rapido_ >= 0) {
          std::array<size_t, 16> desplazamientos{};
          std::array<size_t, 16> capa_nivel{};
          size_t bytes_plan = 0;
          for (uint32_t n = 0; n < textura.niveles; ++n) {
            const uint32_t bx_n = (std::max(textura.imagen.ancho >> n, 1u) + tf.bloque - 1) / tf.bloque;
            const uint32_t by_n = (std::max(textura.imagen.alto >> n, 1u) + tf.bloque - 1) / tf.bloque;
            desplazamientos[n] = bytes_plan;
            capa_nivel[n] = size_t(bx_n) * by_n * tf.bytes;
            bytes_plan += capa_nivel[n] * capas;
          }
          const uint32_t bx_base = (textura.imagen.ancho + tf.bloque - 1) / tf.bloque;
          const uint64_t mips_en_copia = (extension + 63) & ~uint64_t(63);
          uint32_t n_lecturas = 0;
          bool plan_ok = true;
          for (uint32_t c = 0; plan_ok && c < (leer_base ? capas : 0u); ++c) {
            plan_ok = PlanearLecturaHuella(lecturas_plan_, n_lecturas, dir_base + c * zancada_cara, mosaico_textura,
                                           pitch_bloques, uint64_t(std::max(pitch_bloques, bloques_x)) * tf.bytes, tf,
                                           base_ox, base_oy, bloques_x, bloques_y, bx_base, capa_nivel[0] * c,
                                           inicio_crudo, extension, 0);
          }
          for (uint32_t n = 1; plan_ok && n < textura.niveles; ++n) {
            const uint32_t s = nivel_empaquetado == 0 ? 0 : std::min(n, nivel_empaquetado);
            uint32_t ox = 0;
            uint32_t oy = 0;
            if (n >= nivel_empaquetado) {
              DesplazamientoEmpaquetado(ancho, alto, tf.bloque, n, ox, oy);
            }
            const uint32_t bx_invitado = (std::max(ancho >> n, 1u) + tf.bloque - 1) / tf.bloque;
            const uint32_t by_invitado = (std::max(alto >> n, 1u) + tf.bloque - 1) / tf.bloque;
            const uint32_t bx_host = (std::max(textura.imagen.ancho >> n, 1u) + tf.bloque - 1) / tf.bloque;
            const uint32_t by_host = (std::max(textura.imagen.alto >> n, 1u) + tf.bloque - 1) / tf.bloque;
            for (uint32_t c = 0; plan_ok && c < capas; ++c) {
              plan_ok = PlanearLecturaHuella(lecturas_plan_, n_lecturas,
                                             dir_mips + regiones[s].desplazamiento + c * regiones[s].zancada,
                                             mosaico_textura, regiones[s].pitch_bloques, regiones[s].fila_bytes, tf,
                                             ox, oy, std::min(bx_invitado, bx_host), std::min(by_invitado, by_host),
                                             bx_host, desplazamientos[n] + capa_nivel[n] * c, dir_mips, extension_mips,
                                             mips_en_copia);
            }
          }
          if (plan_ok && PlanearHuella(textura, clave, n_lecturas, crudo_base, extension, crudo_mips, extension_mips,
                                       tf, (f[1] >> 6) & 0x3, bytes_plan, desplazamientos, base, ancho, alto,
                                       formato, bytes_subida)) {
            return;
          }
        }
        uint64_t huella_cruda = XXH3_64bits(crudo_base, size_t(extension));
        if (extension_mips) {
          huella_cruda = XXH3_64bits_withSeed(crudo_mips, size_t(extension_mips), huella_cruda);
        }
        nfsmw::esperas::g_ns_huella_cruda.fetch_add(
            uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() -
                                                                          inicio_huella_cruda)
                         .count()),
            std::memory_order_relaxed);
        const bool completa_igual = textura.imagen.preparada && huella_cruda == textura.huella_cruda;
        if (muestra_util && !solo_muestra) {
          ++muestras_comprobadas_;
          ++muestras_con_las_dos_;
          if (muestra_igual && !completa_igual) {
            REXLOG_ERROR("[nativo] C3: la MUESTRA de la textura {:08X} {}x{} formato {} ({} KB de base y {} KB de "
                         "mips) no ha visto un cambio que la huella completa si. Se APAGA el muestreo de huellas "
                         "(tras {} recomprobaciones con las dos).",
                         uint32_t(inicio_crudo), ancho, alto, formato, extension >> 10, extension_mips >> 10,
                         muestras_comprobadas_);
            muestreo_huellas_ = 0;
          } else if (muestras_comprobadas_ == kMuestrasAComprobar) {
            REXLOG_INFO("[nativo] C3: muestreo de huellas: {} recomprobaciones con las dos huellas, ningun "
                        "desacuerdo. Sigue el muestreo, con 1 de cada {} completa.",
                        muestras_comprobadas_, muestreo_huellas_);
          }
        }
        if (completa_igual) {
          if (con_muestra && muestreo_huellas_ > 0) {
            textura.huella_muestra = muestra;
            textura.muestra_valida = true;
          }
          textura.muestras_seguidas = 0;
          textura.intervalo = std::min<uint32_t>(textura.intervalo * 2, 32);
          textura.siguiente = fotograma_ + textura.intervalo + (textura.intervalo == 32 ? (clave >> 7) & 7 : 0);
          valido_hasta = textura.siguiente - 1;
          return;
        }
        textura.muestra_valida = false;
        textura.muestras_seguidas = 0;
        textura.huella_cruda = huella_cruda;
        AnotarContenidoTextura(textura, clave);
      }
    }
    const uint32_t bloques_x_host = (textura.imagen.ancho + tf.bloque - 1) / tf.bloque;
    const uint32_t bloques_y_host = (textura.imagen.alto + tf.bloque - 1) / tf.bloque;
    const size_t bytes_capa = size_t(bloques_x_host) * bloques_y_host * tf.bytes;
    std::vector<uint8_t>& datos = temporal_;
    std::array<size_t, 16> bytes_capa_nivel{};
    size_t bytes_datos = 0;
    for (uint32_t n = 0; n < textura.niveles; ++n) {
      const uint32_t bx_host = (std::max(textura.imagen.ancho >> n, 1u) + tf.bloque - 1) / tf.bloque;
      const uint32_t by_host = (std::max(textura.imagen.alto >> n, 1u) + tf.bloque - 1) / tf.bloque;
      textura.desplazamiento_nivel[n] = uint32_t(bytes_datos);
      bytes_capa_nivel[n] = size_t(bx_host) * by_host * tf.bytes;
      bytes_datos += bytes_capa_nivel[n] * capas * (fondo ? fondo : 1);
    }
    datos.assign(bytes_datos, 0);
    const bool mosaico = (f[0] >> 31) & 0x1;
    if (volumen && !LeerVolumen(f, tf, bloques_x, bloques_y, fondo, bloques_x_host,
                                bloques_y_host, pitch_bloques, mosaico, datos)) {
      Avisar(33, "textura fuera de la memoria");
      if (!textura.imagen.preparada) {
        ranura = 0;
      }
      return;
    }
    for (uint32_t c = 0; c < (volumen || !leer_base ? 0u : capas); ++c) {
      const uint64_t direccion = dir_base + c * zancada_cara;
      if (!LeerNivel(direccion, mosaico, pitch_bloques, uint64_t(std::max(pitch_bloques, bloques_x)) * tf.bytes, tf,
                     base_ox, base_oy, bloques_x, bloques_y, bloques_x_host, datos.data() + bytes_capa * c)) {
        Avisar(33, "textura fuera de la memoria");
        if (!textura.imagen.preparada) {
          ranura = 0;
        }
        return;
      }
    }
    for (uint32_t n = 1; n < textura.niveles; ++n) {
      const uint32_t s = nivel_empaquetado == 0 ? 0 : std::min(n, nivel_empaquetado);
      uint32_t ox = 0;
      uint32_t oy = 0;
      if (n >= nivel_empaquetado) {
        DesplazamientoEmpaquetado(ancho, alto, tf.bloque, n, ox, oy);
      }
      const uint32_t bx_invitado = (std::max(ancho >> n, 1u) + tf.bloque - 1) / tf.bloque;
      const uint32_t by_invitado = (std::max(alto >> n, 1u) + tf.bloque - 1) / tf.bloque;
      const uint32_t bx_host = (std::max(textura.imagen.ancho >> n, 1u) + tf.bloque - 1) / tf.bloque;
      const uint32_t by_host = (std::max(textura.imagen.alto >> n, 1u) + tf.bloque - 1) / tf.bloque;
      for (uint32_t c = 0; c < capas; ++c) {
        const uint64_t direccion = dir_mips + regiones[s].desplazamiento + c * regiones[s].zancada;
        if (!LeerNivel(direccion, mosaico, regiones[s].pitch_bloques, regiones[s].fila_bytes, tf, ox, oy,
                       std::min(bx_invitado, bx_host), std::min(by_invitado, by_host), bx_host,
                       datos.data() + textura.desplazamiento_nivel[n] + bytes_capa_nivel[n] * c)) {
          Avisar(39, "nivel de mip fuera de la memoria: se queda a cero");
          break;
        }
      }
    }
    const auto orden = static_cast<xenos::Endian>((f[1] >> 6) & 0x3);
    if (mosaico_rapido_ > 0 && orden != xenos::Endian::kNone && (tf.unidad_orden == 2 || tf.unidad_orden == 4)) {
      ++ordenes_vistos_;
      const bool comprobar = ordenes_vistos_ <= kNivelesAComprobar || ordenes_vistos_ % kComprobarUnaDeCada == 0;
      if (comprobar) {
        comprobacion_mosaico_ = datos;
      }
      CambiarOrdenBytes(datos.data(), datos.size(), tf.unidad_orden, uint32_t(orden));
      if (comprobar) {
        ++ordenes_comprobados_;
        OrdenDeSiempre(comprobacion_mosaico_, tf.unidad_orden, orden);
        if (comprobacion_mosaico_ != datos) {
          REXLOG_ERROR("[nativo] C3: el cambio de orden rapido NO coincide (unidad {}, orden {}, {} bytes). Se "
                       "APAGAN el orden y el desenmosaicado rapidos.",
                       tf.unidad_orden, uint32_t(orden), datos.size());
          datos.swap(comprobacion_mosaico_);
          mosaico_rapido_ = 0;
        } else if (ordenes_comprobados_ == kNivelesAComprobar) {
          REXLOG_INFO("[nativo] C3: cambio de orden rapido: {} texturas comprobadas contra el de siempre, todas "
                      "iguales.",
                      ordenes_comprobados_);
        }
      }
    } else {
      OrdenDeSiempre(datos, tf.unidad_orden, orden);
    }
    if (diag_mips_ && textura.niveles > 1 && leer_base && !volumen) {
      RevisarMips(base, formato, ancho, alto, tf, textura, bytes_capa_nivel, datos);
    }
    const auto inicio_huella_datos = std::chrono::steady_clock::now();
    const uint64_t huella = textura.imagen.preparada ? XXH3_64bits(datos.data(), datos.size()) : 0;
    nfsmw::esperas::g_ns_huella_datos.fetch_add(
        uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() -
                                                                      inicio_huella_datos)
                     .count()),
        std::memory_order_relaxed);
    if (textura.imagen.preparada && huella == textura.huella) {
      textura.intervalo = std::min<uint32_t>(textura.intervalo * 2, 32);
      textura.siguiente = fotograma_ + textura.intervalo;
      valido_hasta = textura.siguiente - 1;
      return;
    }
    if (comparacion_textura_ == &textura) {
      AnotarComparacionHuella(textura, datos);
    }
    textura.intervalo = 1;
    textura.siguiente = fotograma_ + 1;
    textura.huella = huella;
    textura.datos.swap(datos);
    textura.subir = true;
    texturas_a_subir_.push_back(&textura);
    nfsmw::esperas::g_texturas_subidas.fetch_add(1, std::memory_order_relaxed);
    nfsmw::esperas::g_bytes_subidos.fetch_add(textura.datos.size(), std::memory_order_relaxed);
    bytes_subida += (textura.datos.size() + 3) & ~size_t(3);
  }

  static constexpr uint32_t kReutilizarMirarMax = 8;
  static constexpr uint32_t kReutilizarDetalles = 8;

  bool DiagReutilizar() {
    if (diag_reutilizar_ < 0) {
      diag_reutilizar_ = REXCVAR_GET(nfsmw_nativo_diag_reutilizar) ? 1 : 0;
      REXLOG_INFO("[nativo] C3: medida de texturas nuevas con el contenido de otra viva "
                  "(nfsmw_nativo_diag_reutilizar) = {}",
                  diag_reutilizar_ ? "SI (solo cuenta: no cambia nada)" : "no");
    }
    return diag_reutilizar_ > 0;
  }

  static uint64_t ClaveContenido(const Textura& textura) {
    const uint64_t forma[4] = {textura.forma_contenido, (uint64_t(textura.imagen.formato) << 32) | textura.niveles,
                               (uint64_t(textura.imagen.ancho) << 32) | textura.imagen.alto, textura.capas};
    return XXH3_64bits_withSeed(forma, sizeof(forma), textura.huella_cruda) | 1;
  }

  void QuitarContenidoTextura(Textura& textura, uint64_t clave) {
    if (!textura.clave_contenido) {
      return;
    }
    const auto [desde, hasta] = vivas_por_contenido_.equal_range(textura.clave_contenido);
    for (auto it = desde; it != hasta; ++it) {
      if (it->second == clave) {
        vivas_por_contenido_.erase(it);
        break;
      }
    }
    if (vivas_por_contenido_.find(textura.clave_contenido) == vivas_por_contenido_.end() && contenidos_distintos_) {
      --contenidos_distintos_;
    }
    textura.clave_contenido = 0;
  }

  void AnotarContenidoTextura(Textura& textura, uint64_t clave) {
    if (!DiagReutilizar()) {
      return;
    }
    QuitarContenidoTextura(textura, clave);
    const uint64_t contenido = ClaveContenido(textura);
    if (textura.contenido_por_medir) {
      textura.contenido_por_medir = false;
      ++reutilizar_nuevas_;
      reutilizar_bytes_nuevas_ += textura.bytes;
      const Textura* igual = nullptr;
      const Textura* fria = nullptr;
      uint32_t miradas = 0;
      const auto [desde, hasta] = vivas_por_contenido_.equal_range(contenido);
      for (auto it = desde; it != hasta; ++it) {
        if (miradas++ >= kReutilizarMirarMax) {
          ++reutilizar_sin_mirar_;
          break;
        }
        const auto otra = texturas_.find(it->second);
        if (otra == texturas_.end() || &otra->second == &textura) {
          continue;
        }
        const Textura& t = otra->second;
        if (t.clave_contenido != contenido || t.imagen.imagen == VK_NULL_HANDLE || !t.imagen.preparada ||
            t.huella_trabajo) {
          continue;
        }
        igual = &t;
        if (t.fotograma != UINT64_MAX && t.fotograma + kFotogramasSinUsoParaSoltar < fotograma_) {
          fria = &t;
          break;
        }
      }
      if (igual) {
        ++reutilizar_coinciden_;
        reutilizar_bytes_coinciden_ += textura.bytes;
      }
      if (fria) {
        ++reutilizar_frias_;
        reutilizar_bytes_frias_ += textura.bytes;
      }
      if (igual && reutilizar_detalles_ < kReutilizarDetalles) {
        ++reutilizar_detalles_;
        const Textura& t = fria ? *fria : *igual;
        NFSMW_INFORME_ANILLO("[nativo] C3 reutilizar por contenido (build 186, solo medida): la textura nueva {:08X} "
                             "({}x{}, VkFormat {}, {} niveles, {} capas, {} KB) tiene el mismo contenido y forma que "
                             "la {:08X}, {}",
                             textura.direccion, textura.imagen.ancho, textura.imagen.alto,
                             uint32_t(textura.imagen.formato), textura.niveles, textura.capas, textura.bytes >> 10,
                             t.direccion,
                             fria ? fmt::format("sin comprobarse desde hace {} fotogramas", fotograma_ - t.fotograma)
                                  : std::string("que sigue en uso"));
      }
    }
    if (vivas_por_contenido_.find(contenido) == vivas_por_contenido_.end()) {
      ++contenidos_distintos_;
    }
    vivas_por_contenido_.emplace(contenido, clave);
    textura.clave_contenido = contenido;
  }

  void InformeReutilizar() {
    if (diag_reutilizar_ <= 0) {
      return;
    }
    const auto ahora = std::chrono::steady_clock::now();
    if (ahora - informe_reutilizar_ < std::chrono::seconds(10)) {
      return;
    }
    informe_reutilizar_ = ahora;
    if (reutilizar_nuevas_) {
      const uint64_t apuntadas = uint64_t(vivas_por_contenido_.size());
      NFSMW_INFORME_ANILLO(
          "[nativo] C3 reutilizar por contenido (build 186, solo medida), ultimos 10 s: {} texturas nuevas con huella "
          "({:.1f} MB); {} con el mismo contenido y forma que otra viva ({:.1f} MB), {} de ellas con una sin "
          "comprobarse desde hace mas de {} fotogramas ({:.1f} MB); {} con mas de {} iguales sin mirar enteras | en la "
          "cache: {} texturas con huella en {} contenidos distintos ({} repetidas)",
          reutilizar_nuevas_, double(reutilizar_bytes_nuevas_) / 1048576.0, reutilizar_coinciden_,
          double(reutilizar_bytes_coinciden_) / 1048576.0, reutilizar_frias_, kFotogramasSinUsoParaSoltar,
          double(reutilizar_bytes_frias_) / 1048576.0, reutilizar_sin_mirar_, kReutilizarMirarMax, apuntadas,
          contenidos_distintos_, apuntadas - std::min(apuntadas, contenidos_distintos_));
    }
    reutilizar_nuevas_ = 0;
    reutilizar_coinciden_ = 0;
    reutilizar_frias_ = 0;
    reutilizar_sin_mirar_ = 0;
    reutilizar_bytes_nuevas_ = 0;
    reutilizar_bytes_coinciden_ = 0;
    reutilizar_bytes_frias_ = 0;
  }

  void InformeMuestreo(std::chrono::steady_clock::time_point ahora) {
    if (ahora - informe_muestreo_ < std::chrono::seconds(30)) {
      return;
    }
    if (informe_muestreo_ != std::chrono::steady_clock::time_point{}) {
      NFSMW_INFORME_ANILLO("[nativo] C3 muestreo de huellas: {} recomprobaciones resueltas con la muestra ({:.1f} MB leidos y "
                  "{:.1f} MB sin leer), {} con la muestra cambiada y {} con las dos huellas desde la linea anterior; "
                  "{} con las dos desde el principio",
                  muestras_aciertos_, double(bytes_muestra_) / 1048576.0,
                  double(bytes_ahorrados_muestra_) / 1048576.0, muestras_distintas_, muestras_con_las_dos_,
                  muestras_comprobadas_);
    }
    informe_muestreo_ = ahora;
    muestras_aciertos_ = 0;
    muestras_distintas_ = 0;
    muestras_con_las_dos_ = 0;
    bytes_muestra_ = 0;
    bytes_ahorrados_muestra_ = 0;
  }

  void RevisarMips(uint32_t base, uint32_t formato, uint32_t ancho, uint32_t alto, const FormatoTextura& tf,
                   const Textura& textura, const std::array<size_t, 16>& bytes_capa_nivel,
                   const std::vector<uint8_t>& datos) {
    const bool dxt = tf.formato == VK_FORMAT_BC1_RGBA_UNORM_BLOCK || tf.formato == VK_FORMAT_BC2_UNORM_BLOCK ||
                     tf.formato == VK_FORMAT_BC3_UNORM_BLOCK;
    if (!dxt && tf.formato != VK_FORMAT_R8G8B8A8_UNORM) {
      return;
    }
    const auto media = [&](uint32_t n, std::array<double, 3>& rgb) {
      const size_t inicio = textura.desplazamiento_nivel[n];
      const size_t bytes = bytes_capa_nivel[n];
      if (inicio + bytes > datos.size() || bytes < 4u * tf.bytes) {
        return false;
      }
      rgb = {0.0, 0.0, 0.0};
      size_t cuenta = 0;
      for (size_t i = 0; i + tf.bytes <= bytes; i += tf.bytes) {
        const uint8_t* p = datos.data() + inicio + i;
        if (dxt) {
          const uint8_t* color = tf.formato == VK_FORMAT_BC1_RGBA_UNORM_BLOCK ? p : p + 8;
          for (uint32_t k = 0; k < 2; ++k) {
            const uint16_t v = uint16_t(color[2 * k] | (color[2 * k + 1] << 8));
            rgb[0] += ((v >> 11) & 31) * (255.0 / 31.0);
            rgb[1] += ((v >> 5) & 63) * (255.0 / 63.0);
            rgb[2] += (v & 31) * (255.0 / 31.0);
          }
          cuenta += 2;
        } else {
          rgb[0] += p[0];
          rgb[1] += p[1];
          rgb[2] += p[2];
          cuenta += 1;
        }
      }
      for (double& c : rgb) {
        c /= double(cuenta);
      }
      return true;
    };
    std::array<double, 3> base_rgb{};
    if (!media(0, base_rgb)) {
      return;
    }
    ++mips_revisadas_;
    std::string niveles = fmt::format("[0]={:.0f}/{:.0f}/{:.0f}", base_rgb[0], base_rgb[1], base_rgb[2]);
    double peor = 0.0;
    for (uint32_t n = 1; n < textura.niveles; ++n) {
      std::array<double, 3> rgb{};
      if (!media(n, rgb)) {
        break;
      }
      for (uint32_t c = 0; c < 3; ++c) {
        peor = std::max(peor, std::abs(rgb[c] - base_rgb[c]));
      }
      niveles += fmt::format(" [{}]={:.0f}/{:.0f}/{:.0f}", n, rgb[0], rgb[1], rgb[2]);
    }
    if (peor > 32.0) {
      if (++mips_raras_ <= 12) {
        REXLOG_WARN("[nativo] C3 diag mips: textura {:08X} {}x{} formato {} con {} niveles: un nivel se aleja {:.0f} "
                    "de la base; medias RGB {}",
                    base, ancho, alto, formato, textura.niveles, peor, niveles);
      }
    }
    if (mips_revisadas_ % 200 == 0) {
      REXLOG_INFO("[nativo] C3 diag mips: {} texturas revisadas, {} con algun nivel a mas de 32/255 de la base",
                  mips_revisadas_, mips_raras_);
    }
  }

  bool LeerNivel(uint64_t direccion, bool mosaico, uint32_t pitch_bloques, uint64_t fila_bytes,
                 const FormatoTextura& tf, uint32_t ox, uint32_t oy, uint32_t bx, uint32_t by, uint32_t bx_host,
                 uint8_t* destino) {
    if (!bx || !by) {
      return true;
    }
    const uint32_t log2 = tf.bytes >= 16 ? 4 : tf.bytes >= 8 ? 3 : tf.bytes >= 4 ? 2 : tf.bytes >= 2 ? 1 : 0;
    const uint64_t extremo =
        mosaico ? uint64_t(std::max<int64_t>(DesplazamientoMosaico2D(int32_t((ox + bx + 31) & ~31u),
                                                                     int32_t((oy + by + 31) & ~31u),
                                                                     pitch_bloques, log2),
                                             0))
                : fila_bytes * (oy + by - 1) + uint64_t(ox + bx) * tf.bytes;
    if (direccion + extremo > kMemoriaFisica) {
      return false;
    }
    const uint8_t* origen = memoria_->TranslatePhysical(uint32_t(direccion));
    if (!mosaico) {
      for (uint32_t y = 0; y < by; ++y) {
        std::memcpy(destino + size_t(y) * bx_host * tf.bytes,
                    origen + uint64_t(oy + y) * fila_bytes + uint64_t(ox) * tf.bytes, size_t(bx) * tf.bytes);
      }
      return true;
    }
    if (mosaico_rapido_ < 0) {
      mosaico_rapido_ = REXCVAR_GET(nfsmw_nativo_mosaico_rapido) ? 1 : 0;
      REXLOG_INFO("[nativo] C3: desenmosaicado rapido (nfsmw_nativo_mosaico_rapido) = {}",
                  mosaico_rapido_ ? "SI, comprobando los primeros niveles contra el de siempre" : "no");
    }
    if (mosaico_rapido_ && tf.bytes == (1u << log2)) {
      switch (log2) {
        case 0: DesenmosaicarNivel<0>(origen, pitch_bloques, ox, oy, bx, by, bx_host, destino); break;
        case 1: DesenmosaicarNivel<1>(origen, pitch_bloques, ox, oy, bx, by, bx_host, destino); break;
        case 2: DesenmosaicarNivel<2>(origen, pitch_bloques, ox, oy, bx, by, bx_host, destino); break;
        case 3: DesenmosaicarNivel<3>(origen, pitch_bloques, ox, oy, bx, by, bx_host, destino); break;
        default: DesenmosaicarNivel<4>(origen, pitch_bloques, ox, oy, bx, by, bx_host, destino); break;
      }
      ++niveles_vistos_;
      if (niveles_vistos_ <= kNivelesAComprobar || niveles_vistos_ % kComprobarUnaDeCada == 0) {
        ++niveles_comprobados_;
        comprobacion_mosaico_.assign(size_t(by) * bx_host * tf.bytes, 0);
        for (uint32_t y = 0; y < by; ++y) {
          std::memcpy(comprobacion_mosaico_.data() + size_t(y) * bx_host * tf.bytes,
                      destino + size_t(y) * bx_host * tf.bytes, size_t(bx) * tf.bytes);
        }
        LeerNivelMosaicoDeSiempre(origen, pitch_bloques, log2, tf.bytes, ox, oy, bx, by, bx_host, destino);
        bool iguales = true;
        for (uint32_t y = 0; y < by && iguales; ++y) {
          iguales = std::memcmp(comprobacion_mosaico_.data() + size_t(y) * bx_host * tf.bytes,
                                destino + size_t(y) * bx_host * tf.bytes, size_t(bx) * tf.bytes) == 0;
        }
        if (!iguales) {
          REXLOG_ERROR("[nativo] C3: el desenmosaicado rapido NO coincide ({}x{} bloques de {} bytes, pitch {}, "
                       "desde {},{}). Se APAGA y se usa el de siempre.",
                       bx, by, tf.bytes, pitch_bloques, ox, oy);
          mosaico_rapido_ = 0;
        } else if (niveles_comprobados_ == kNivelesAComprobar) {
          REXLOG_INFO("[nativo] C3: desenmosaicado rapido: {} niveles comprobados contra el de siempre, todos "
                      "iguales. Sigue el rapido.",
                      niveles_comprobados_);
        }
      }
      return true;
    }
    LeerNivelMosaicoDeSiempre(origen, pitch_bloques, log2, tf.bytes, ox, oy, bx, by, bx_host, destino);
    return true;
  }

  static void OrdenDeSiempre(std::vector<uint8_t>& datos, uint32_t unidad, xenos::Endian orden) {
    if (unidad == 2 && orden != xenos::Endian::kNone) {
      for (size_t i = 0; i + 1 < datos.size(); i += 2) {
        uint16_t v;
        std::memcpy(&v, datos.data() + i, 2);
        v = xenos::GpuSwap(v, orden);
        std::memcpy(datos.data() + i, &v, 2);
      }
    } else if (unidad == 4 && orden != xenos::Endian::kNone) {
      for (size_t i = 0; i + 3 < datos.size(); i += 4) {
        uint32_t v;
        std::memcpy(&v, datos.data() + i, 4);
        v = xenos::GpuSwap(v, orden);
        std::memcpy(datos.data() + i, &v, 4);
      }
    }
  }

  static void LeerNivelMosaicoDeSiempre(const uint8_t* origen, uint32_t pitch_bloques, uint32_t log2, uint32_t bytes,
                                        uint32_t ox, uint32_t oy, uint32_t bx, uint32_t by, uint32_t bx_host,
                                        uint8_t* destino) {
    for (uint32_t y = 0; y < by; ++y) {
      for (uint32_t x = 0; x < bx; ++x) {
        const int32_t desplazamiento =
            DesplazamientoMosaico2D(int32_t(ox + x), int32_t(oy + y), pitch_bloques, log2);
        std::memcpy(destino + (size_t(y) * bx_host + x) * bytes, origen + desplazamiento, bytes);
      }
    }
  }

  bool LeerVolumen(const uint32_t* f, const FormatoTextura& tf, uint32_t bloques_x,
                   uint32_t bloques_y, uint32_t fondo, uint32_t bloques_x_host,
                   uint32_t bloques_y_host, uint32_t pitch_bloques, bool mosaico,
                   std::vector<uint8_t>& datos) {
    const uint64_t direccion = uint64_t((f[1] >> 12) << 12) & 0x1FFFFFFF;
    const uint32_t log2 = tf.bytes >= 16 ? 4 : tf.bytes >= 8 ? 3 : tf.bytes >= 4 ? 2
                                                             : tf.bytes >= 2 ? 1 : 0;
    const uint64_t fila = uint64_t((pitch_bloques + 31) & ~uint32_t(31)) * tf.bytes;
    const uint64_t corte = fila * ((bloques_y + 31) & ~uint32_t(31));
    const uint64_t extremo =
        mosaico ? uint64_t(std::max<int64_t>(
                      DesplazamientoMosaico3D(int32_t((bloques_x + 31) & ~31u),
                                              int32_t((bloques_y + 31) & ~31u),
                                              int32_t((fondo + 3) & ~3u), pitch_bloques,
                                              bloques_y, log2),
                      0))
                : corte * fondo;
    if (direccion + extremo > kMemoriaFisica) {
      return false;
    }
    const uint8_t* origen = memoria_->TranslatePhysical(uint32_t(direccion));
    const size_t bytes_corte = size_t(bloques_x_host) * bloques_y_host * tf.bytes;
    for (uint32_t z = 0; z < fondo; ++z) {
      for (uint32_t y = 0; y < bloques_y; ++y) {
        for (uint32_t x = 0; x < bloques_x; ++x) {
          const uint64_t desplazamiento =
              mosaico ? uint64_t(DesplazamientoMosaico3D(int32_t(x), int32_t(y), int32_t(z),
                                                         pitch_bloques, bloques_y, log2))
                      : z * corte + y * fila + uint64_t(x) * tf.bytes;
          std::memcpy(datos.data() + bytes_corte * z + (size_t(y) * bloques_x_host + x) * tf.bytes,
                      origen + desplazamiento, tf.bytes);
        }
      }
    }
    return true;
  }

  static VkImageCreateInfo InfoImagenTextura(VkFormat formato, uint32_t ancho, uint32_t alto, uint32_t capas,
                                             uint32_t fondo, uint32_t niveles) {
    VkImageCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    info.imageType = fondo ? VK_IMAGE_TYPE_3D : VK_IMAGE_TYPE_2D;
    info.flags = capas == 6 ? VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT : 0;
    info.format = formato;
    info.extent = {ancho, alto, fondo ? fondo : 1};
    info.mipLevels = std::max(niveles, 1u);
    info.arrayLayers = capas;
    info.samples = VK_SAMPLE_COUNT_1_BIT;
    info.tiling = VK_IMAGE_TILING_OPTIMAL;
    info.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    return info;
  }

  bool CrearTextura(ImagenNativa& imagen, VkFormat formato, uint32_t ancho, uint32_t alto,
                    uint32_t capas = 1, uint32_t fondo = 0, uint32_t niveles = 1, bool emergencia = true) {
    const VkImageCreateInfo info = InfoImagenTextura(formato, ancho, alto, capas, fondo, niveles);
    bool reservada = false;
    if (pool_texturas_.Activo()) {
      VkImage imagen_pool = VK_NULL_HANDLE;
      if (dfn_.vkCreateImage(device_, &info, nullptr, &imagen_pool) == VK_SUCCESS) {
        VkMemoryRequirements req{};
        dfn_.vkGetImageMemoryRequirements(device_, imagen_pool, &req);
        VkDeviceMemory bloque = VK_NULL_HANDLE;
        VkDeviceSize offset = 0;
        uint32_t id_bloque = 0xFFFFFFFFu;
        if (pool_texturas_.Reservar(req, bloque, offset, id_bloque) &&
            dfn_.vkBindImageMemory(device_, imagen_pool, bloque, offset) == VK_SUCCESS) {
          imagen.imagen = imagen_pool;
          imagen.memoria = VK_NULL_HANDLE;
          imagen.pool_bloque = id_bloque;
          reservada = true;
        } else {
          if (id_bloque != 0xFFFFFFFFu) {
            pool_texturas_.Liberar(id_bloque);
          }
          dfn_.vkDestroyImage(device_, imagen_pool, nullptr);
          pool_texturas_.AnotarDedicada();
        }
      }
    }
    if (!reservada) {
      imagen.pool_bloque = 0xFFFFFFFFu;
      reservada = rex::ui::vulkan::util::CreateDedicatedAllocationImage(
          dispositivo_, info, rex::ui::vulkan::util::MemoryPurpose::kDeviceLocal, imagen.imagen,
          imagen.memoria);
    }
    if (reservada && prueba_sin_memoria_cada_ > 0 &&
        ++reservas_de_textura_ % uint64_t(prueba_sin_memoria_cada_) == 0) {
      DestruirImagen(imagen);
      reservada = false;
      REXLOG_INFO("[nativo] C3: prueba, se finge que falta memoria en la reserva {}", reservas_de_textura_);
    }
    if (!reservada) {
      imagen.pool_bloque = 0xFFFFFFFFu;
      if (!emergencia || !SoltarTexturasPorFaltaDeMemoria() ||
          !rex::ui::vulkan::util::CreateDedicatedAllocationImage(
              dispositivo_, info, rex::ui::vulkan::util::MemoryPurpose::kDeviceLocal, imagen.imagen,
              imagen.memoria)) {
        REXLOG_ERROR("[nativo] C3: sin memoria en la GPU para una textura de {}x{} ({} niveles, {} capas) y "
                     "{}; quedan {} texturas y {} MB",
                     ancho, alto, std::max(niveles, 1u), capas,
                     emergencia ? "soltar la cache no ha bastado"
                                : "sin soltar la cache (desde RecogerEnlaces; se recrea en su proxima comprobacion)",
                     texturas_.size(), bytes_texturas_ >> 20);
        return false;
      }
    }
    imagen.ancho = ancho;
    imagen.alto = alto;
    imagen.formato = formato;
    imagen.preparada = false;
    return true;
  }

  bool SubirTextura(Textura& textura) {
    const VkCommandBuffer subida = contexto_->ComandosSubida();
    if (!subida || !textura.subir) {
      return subida != VK_NULL_HANDLE;
    }
    VkDeviceSize offset;
    if (textura.huella_trabajo && textura.huella_trabajo != kTrabajoHuellaPublicado) {
      const size_t bytes = BytesHuellaPlaneada(textura);
      Reservar(bytes, 16, offset);
      PublicarHuella(textura, subida_datos_ + offset, bytes);
    } else {
      Reservar(textura.datos.size(), 16, offset);
      std::memcpy(subida_datos_ + offset, textura.datos.data(), textura.datos.size());
    }
    if (textura.en_vuelo && !AplazarCopia(textura, offset, subida)) {
      RecogerEnlaces(true);
    }
    if (!textura.en_vuelo && textura.imagen.imagen != VK_NULL_HANDLE) {
      if (!textura.imagen.preparada) {
        Barrera(subida, textura.imagen.imagen, textura.capas);
        textura.imagen.preparada = true;
      }
      GrabarCopiaTextura(subida, textura, offset);
    }
    textura.subir = false;
    if (textura.datos.capacity() > temporal_.capacity()) {
      temporal_.swap(textura.datos);
    }
    std::vector<uint8_t>().swap(textura.datos);
    ++subidas_textura_;
    return true;
  }

  void GrabarCopiaTextura(VkCommandBuffer subida, const Textura& textura, VkDeviceSize offset) {
    std::array<VkBufferImageCopy, 16> copias{};
    for (uint32_t n = 0; n < textura.niveles; ++n) {
      VkBufferImageCopy& copia = copias[n];
      copia.bufferOffset = offset + textura.desplazamiento_nivel[n];
      copia.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, n, 0, textura.capas};
      copia.imageExtent = {std::max(textura.imagen.ancho >> n, 1u), std::max(textura.imagen.alto >> n, 1u),
                           textura.fondo ? textura.fondo : 1};
    }
    dfn_.vkCmdCopyBufferToImage(subida, subida_, textura.imagen.imagen, VK_IMAGE_LAYOUT_GENERAL,
                                textura.niveles, copias.data());
  }

  VkResult CrearVistaTextura(VkImage imagen, VkFormat formato, uint32_t swizzle, uint16_t swizzle_host, uint32_t monton,
                             VkImageView& vista) {
    VkImageViewCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    info.image = imagen;
    info.viewType = monton == 2   ? VK_IMAGE_VIEW_TYPE_CUBE
                    : monton == 1 ? VK_IMAGE_VIEW_TYPE_3D
                                  : VK_IMAGE_VIEW_TYPE_2D;
    info.format = formato;
    info.components = MapeoComponentes(swizzle, swizzle_host);
    info.subresourceRange = {EsProfundidad(formato)
                                 ? VkImageAspectFlags(VK_IMAGE_ASPECT_DEPTH_BIT)
                                 : VkImageAspectFlags(VK_IMAGE_ASPECT_COLOR_BIT),
                             0, VK_REMAINING_MIP_LEVELS, 0, monton == 2 ? 6u : 1u};
    return dfn_.vkCreateImageView(device_, &info, nullptr, &vista);
  }

  static uint64_t ClaveVista(VkImage imagen, uint32_t swizzle, uint16_t swizzle_host, uint32_t monton) {
    return XXH3_64bits_withSeed(&imagen, sizeof(imagen),
                                (uint64_t(monton) << 40) | (uint64_t(swizzle) << 16) | swizzle_host);
  }

  uint32_t RanuraVista(VkImage imagen, VkFormat formato, uint32_t swizzle, uint16_t swizzle_host,
                       uint32_t monton = 0) {
    const uint64_t clave = ClaveVista(imagen, swizzle, swizzle_host, monton);
    if (const auto it = vistas_.find(clave); it != vistas_.end()) {
      return it->second.ranura;
    }
    if (!imagenes_en_vuelo_.empty() && imagenes_en_vuelo_.count(imagen)) {
      return RanuraVistaEnVuelo(clave, imagen, formato, swizzle, swizzle_host, monton);
    }
    Vista vista;
    vista.imagen = imagen;
    vista.monton = monton;
    if (CrearVistaTextura(imagen, formato, swizzle, swizzle_host, monton, vista.vista) != VK_SUCCESS) {
      Avisar(34, "no se pudo crear la vista de una textura");
      return 0;
    }
    vista.ranura = ReservarRanura(monton);
    if (!vista.ranura) {
      dfn_.vkDestroyImageView(device_, vista.vista, nullptr);
      Avisar(35, "monton de texturas lleno");
      return 0;
    }
    EscribirImagen(monton, vista.ranura, vista.vista);
    vistas_.emplace(clave, vista);
    vistas_por_imagen_[imagen].push_back(clave);
    return vista.ranura;
  }

  uint32_t RanuraSampler(const uint32_t* f, bool puntual = false) {
    {
      const uint32_t aniso = (f[3] >> 25) & 0x7;
      const int32_t sesgo = int32_t(f[4] << 10) >> 22;
      const uint32_t mip_max = (f[4] >> 6) & 0xF;
      const uint32_t indice_sesgo = uint32_t(sesgo + 512);
      if (!((aniso_vistos_ >> aniso) & 1u) || !sesgos_vistos_[indice_sesgo] || !((mip_max_vistos_ >> mip_max) & 1u)) {
        aniso_vistos_ |= 1u << aniso;
        sesgos_vistos_[indice_sesgo] = true;
        mip_max_vistos_ |= 1u << mip_max;
        REXLOG_INFO("[nativo] C4 filtros pedidos por el juego (valor nuevo): anisotropico {}, sesgo de mip {:.3f}, "
                    "nivel maximo de mip {}, filtros mag/min/mip {}/{}/{}{}",
                    aniso, float(sesgo) / 32.0f, mip_max, (f[3] >> 19) & 0x3, (f[3] >> 21) & 0x3,
                    (f[3] >> 23) & 0x3, puntual ? " (muestreo puntual)" : "");
      }
    }
    uint32_t campo_filtros = (f[3] >> 19) & 0xFFF;
    if (mip_puntual_prueba_ && ((campo_filtros >> 4) & 0x3) == 1) {
      campo_filtros &= ~(0x3u << 4);
    }
    uint32_t campo_mips = (f[4] >> 2) & 0xFF;
    if (diag_mip_minimo_ != 0) {
      const uint32_t minimo = campo_mips & 0xF;
      const uint32_t maximo = (campo_mips >> 4) & 0xF;
      if (maximo > minimo) {
        campo_mips = (campo_mips & 0xF0) | std::min(maximo, minimo + diag_mip_minimo_);
      }
    }
    const uint32_t clave = ((f[0] >> 10) & 0x1FF) | (campo_filtros << 9) |
                           (campo_mips << 21) | ((f[5] & 0x3) << 29) |
                           (puntual ? 0x80000000u : 0u);
    if (const auto it = samplers_.find(clave); it != samplers_.end()) {
      return it->second.second;
    }
    static constexpr VkSamplerAddressMode kModos[8] = {
        VK_SAMPLER_ADDRESS_MODE_REPEAT,          VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT,
        VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,   VK_SAMPLER_ADDRESS_MODE_MIRROR_CLAMP_TO_EDGE,
        VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,   VK_SAMPLER_ADDRESS_MODE_MIRROR_CLAMP_TO_EDGE,
        VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER, VK_SAMPLER_ADDRESS_MODE_MIRROR_CLAMP_TO_EDGE};
    const bool espejo = dispositivo_->properties().samplerMirrorClampToEdge;
    const auto modo = [&](uint32_t valor) {
      const VkSamplerAddressMode m = kModos[valor & 0x7];
      return m == VK_SAMPLER_ADDRESS_MODE_MIRROR_CLAMP_TO_EDGE && !espejo
                 ? VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE
                 : m;
    };
    VkSamplerCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    info.magFilter =
        ((f[3] >> 19) & 0x3) == 1 && !puntual ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    info.minFilter =
        ((f[3] >> 21) & 0x3) == 1 && !puntual ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    const uint32_t mip = (campo_filtros >> 4) & 0x3;
    info.mipmapMode =
        mip == 1 && !puntual ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;
    info.addressModeU = modo(f[0] >> 10);
    info.addressModeV = modo(f[0] >> 13);
    info.addressModeW = modo(f[0] >> 16);
    info.minLod = float(campo_mips & 0xF);
    info.maxLod = mip == 2 ? info.minLod + 0.25f : std::max(info.minLod, float((f[4] >> 6) & 0xF));
    info.borderColor = (f[5] & 0x3) == 1 ? VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE
                                         : VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK;
    {
      static const uint32_t aniso_pedido = uint32_t(std::max(0, int32_t(REXCVAR_GET(nfsmw_nativo_anisotropico))));
      const auto& propiedades = dispositivo_->properties();
      if (aniso_pedido > 1 && propiedades.samplerAnisotropy && info.minFilter == VK_FILTER_LINEAR &&
          info.mipmapMode == VK_SAMPLER_MIPMAP_MODE_LINEAR && info.maxLod > info.minLod) {
        info.anisotropyEnable = VK_TRUE;
        info.maxAnisotropy = std::max(1.0f, std::min(float(aniso_pedido), propiedades.maxSamplerAnisotropy));
        if (!aniso_anotado_) {
          aniso_anotado_ = true;
          REXLOG_INFO("[nativo] C4 filtrado anisotropico {} en los samplers lineales con mips (pedido {}, tope del "
                      "dispositivo {}); los de un solo nivel y los puntuales, sin cambios",
                      info.maxAnisotropy, aniso_pedido, propiedades.maxSamplerAnisotropy);
        }
      }
    }
    VkSampler sampler;
    if (dfn_.vkCreateSampler(device_, &info, nullptr, &sampler) != VK_SUCCESS) {
      Avisar(36, "no se pudo crear un sampler");
      return 0;
    }
    const uint32_t ranura = ReservarRanura(3);
    if (!ranura) {
      dfn_.vkDestroySampler(device_, sampler, nullptr);
      Avisar(37, "monton de samplers lleno");
      return 0;
    }
    EscribirSampler(ranura, sampler);
    samplers_.emplace(clave, std::make_pair(sampler, ranura));
    return ranura;
  }

  uint32_t TijeraDePrueba() {
    const int32_t categoria = REXCVAR_GET(nfsmw_nativo_prueba_tijera);
    if (categoria <= 0) {
      return 0;
    }
    const int32_t alternar = REXCVAR_GET(nfsmw_nativo_prueba_tijera_alternar_s);
    if (alternar <= 0) {
      return uint32_t(categoria);
    }
    const auto segundos = std::chrono::duration_cast<std::chrono::seconds>(
                              std::chrono::steady_clock::now() - inicio_alternancia_ps_)
                              .count();
    const bool con_tijera = (segundos / alternar) % 2 == 1;
    if (con_tijera != alternancia_tijera_anotada_) {
      alternancia_tijera_anotada_ = con_tijera;
      REXLOG_INFO("[nativo] C2 tijera de prueba: {}", con_tijera ? "recortando a 1x1" : "normal");
    }
    return con_tijera ? uint32_t(categoria) : 0;
  }

  void VeredictoVegetacion(const PeticionDibujo& p) {
    vegetacion_calculada_ = false;
    if (!(p.vegetacion_juego & kVegHay)) {
      return;
    }
    const uint32_t* r = p.registros;
    DetalleVegetacion a;
    if (r) {
      a.modo = r[gr::XE_GPU_REG_RB_MODECONTROL];
      a.mascara = r[gr::XE_GPU_REG_RB_COLOR_MASK];
      a.control = r[gr::XE_GPU_REG_RB_COLORCONTROL];
    }
    a.vs = p.vs ? int32_t(p.vs->numero) : -1;
    a.ps = p.ps ? int32_t(p.ps->numero) : -1;
    if (p.ps) {
      a.salidas = p.ps->salidas;
      a.descarta = p.ps->descarta;
    }
    if (r && p.vs && p.ps && (a.modo & 0x7) == uint32_t(xenos::EdramMode::kColorDepth)) {
      bool color = false;
      for (uint32_t i = 0; i < 4; ++i) {
        color = color || (((a.mascara >> (i * 4)) & 0xF) && ((p.ps->salidas >> i) & 0x1));
      }
      const bool prueba_alfa = ((a.control >> 3) & 0x1) && (a.control & 0x7) != 7;
      a.estructura = !color && (prueba_alfa || p.ps->descarta || (p.ps->salidas & 0x10));
    }
    a.ajustes = (cvars_por_fotograma_ ? ps_solo_alfa_fotograma_ : PsSoloAlfa()) && sin_vegetacion_;
    a.oclusion = oclusion_abierta_;
    vegetacion_anillo_ = a.estructura && a.ajustes && !a.oclusion;
    vegetacion_calculada_ = true;
    vegetacion_banderas_ = p.vegetacion_juego;
    vegetacion_detalle_ = a;
    AnotarVegetacionAnillo(p.vegetacion_juego, a);
  }

  bool PsSoloAlfa() {
    const int32_t alternar = REXCVAR_GET(nfsmw_nativo_ps_solo_alfa_alternar_s);
    if (alternar <= 0) {
      return REXCVAR_GET(nfsmw_nativo_ps_solo_alfa);
    }
    const auto segundos = std::chrono::duration_cast<std::chrono::seconds>(
                              std::chrono::steady_clock::now() - inicio_alternancia_ps_)
                              .count();
    const bool solo_alfa = (segundos / alternar) % 2 == 1;
    if (solo_alfa != alternancia_solo_alfa_anotada_) {
      alternancia_solo_alfa_anotada_ = solo_alfa;
      REXLOG_INFO("[nativo] C2 escrituras de color: {}",
                  solo_alfa ? "quitadas en las pasadas sin color" : "todas");
    }
    return solo_alfa;
  }

  bool SinPsSinColor() {
    const int32_t alternar = REXCVAR_GET(nfsmw_nativo_sin_ps_sin_color_alternar_s);
    if (alternar <= 0) {
      return REXCVAR_GET(nfsmw_nativo_sin_ps_sin_color);
    }
    const auto segundos = std::chrono::duration_cast<std::chrono::seconds>(
                              std::chrono::steady_clock::now() - inicio_alternancia_ps_)
                              .count();
    const bool sin_ps = (segundos / alternar) % 2 == 1;
    if (sin_ps != alternancia_ps_anotada_) {
      alternancia_ps_anotada_ = sin_ps;
      REXLOG_INFO("[nativo] C2 etapa de fragmentos: {}",
                  sin_ps ? "quitada en los dibujos sin color" : "siempre montada");
    }
    return sin_ps;
  }

  static void EscribirInvTamano(uint32_t* compartidas, uint32_t registro, uint32_t ancho, uint32_t alto) {
    const float inv[2] = {ancho ? 1.0f / float(ancho) : 0.0f, alto ? 1.0f / float(alto) : 0.0f};
    std::memcpy(compartidas + kPalabraInvTamano + registro * 2, inv, sizeof(inv));
  }

  bool EmpezarPase(const uint32_t* r, const uint64_t claves[5], uint32_t pitch,
                   uint64_t clave_pase) {
    inicio_pase_ = cronometrar_ ? std::chrono::steady_clock::now()
                                : std::chrono::steady_clock::time_point{};
    if (!PrepararVacias()) {
      return false;
    }
    std::array<ImagenNativa*, 5> imagenes{};
    for (uint32_t i = 0; i < 4; ++i) {
      if (claves[i]) {
        imagenes[i] = contexto_->DestinoColor(uint32_t(claves[i] >> 24) & 0xFFF,
                                              uint32_t(claves[i] >> 16) & 0xF, pitch);
        if (!imagenes[i]) {
          return Rechazar(40, "no hay destino de color");
        }
      }
    }
    if (claves[4]) {
      imagenes[4] = contexto_->DestinoProfundidad(uint32_t(claves[4] >> 24) & 0xFFF,
                                                  uint32_t(claves[4] >> 16) & 0x1, pitch);
      if (!imagenes[4]) {
        return Rechazar(41, "no hay destino de profundidad");
      }
    }
    (void)r;
    const auto tras_destinos = cronometrar_ ? std::chrono::steady_clock::now()
                                            : std::chrono::steady_clock::time_point{};
    if (cronometrar_) {
      etapas_ns_[9] += uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
          tras_destinos - inicio_pase_).count());
    }
    uint32_t ancho = UINT32_MAX, alto = UINT32_MAX;
    std::array<VkImageView, 5> vistas{};
    uint32_t formatos[5] = {};
    for (uint32_t i = 0; i < 5; ++i) {
      if (imagenes[i]) {
        ancho = std::min(ancho, imagenes[i]->ancho);
        alto = std::min(alto, imagenes[i]->alto);
        vistas[i] = imagenes[i]->vista;
        formatos[i] = uint32_t(imagenes[i]->formato);
      }
    }
    const bool es_sombras = pitch >= 1600 && formatos[4] && !formatos[0] && !formatos[1] &&
                            !formatos[2] && !formatos[3];
    pase_coches_sombra_ = imagenes[4] != nullptr && contexto_->PaseDeCochesSombra(imagenes[4], es_sombras);
    categoria_pase_ = CategoriaDeDestino(pitch, claves);
    contexto_->MarcarGpu(categoria_pase_);
    const bool sombras_sin_load =
        es_sombras && REXCVAR_GET(nfsmw_nativo_pase_sombras_sin_load);
    const VkRenderPass pase = PaseDe(formatos, sombras_sin_load ? kCargaIgnorar : kCargaLeer);
    if (pase == VK_NULL_HANDLE) {
      return Rechazar(42, "no se pudo crear el render pass");
    }
    const VkFramebuffer framebuffer = FramebufferDe(pase, vistas, ancho, alto);
    if (framebuffer == VK_NULL_HANDLE) {
      return Rechazar(43, "no se pudo crear el framebuffer");
    }
    if (cronometrar_) {
      etapas_ns_[10] += uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
          std::chrono::steady_clock::now() - tras_destinos).count());
    }
    const auto antes_abrir = cronometrar_ ? std::chrono::steady_clock::now()
                                          : std::chrono::steady_clock::time_point{};
    const VkCommandBuffer cmd = contexto_->ComandosTrabajo();
    if (!cmd) {
      return false;
    }
    VkRenderPassBeginInfo inicio{};
    inicio.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
    inicio.renderPass = pase;
    inicio.framebuffer = framebuffer;
    uint32_t alto_pase = alto;
    if (area_util_) {
      const auto it = alto_util_.find(pitch);
      if (it != alto_util_.end() && it->second < alto) {
        alto_pase = it->second;
      }
    }
    inicio.renderArea.extent = {ancho, alto_pase};
    for (const ImagenNativa* imagen : imagenes) {
      if (imagen) {
        contexto_->AnotarAreaDePase(imagen, ancho, alto_pase);
      }
    }
    estadisticas_pase_ = contexto_->EmpezarEstadisticas(categoria_pase_);
    const auto antes_inicio = std::chrono::steady_clock::now();
    dfn_.vkCmdBeginRenderPass(cmd, &inicio, VK_SUBPASS_CONTENTS_INLINE);
    ns_render_pass_ += uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now() - antes_inicio).count());
    if (cronometrar_) {
      etapas_ns_[11] += uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
          std::chrono::steady_clock::now() - antes_abrir).count());
    }
    pase_activo_ = true;
    ++pases_empezados_;
    texels_pases_ += uint64_t(ancho) * alto_pase;
    {
      const uint32_t categoria = CategoriaDeDestino(pitch, claves);
      texels_por_categoria_[categoria] += uint64_t(ancho) * alto_pase;
      ++pases_por_categoria_[categoria];
    }
    pase_comandos_ = cmd;
    dibujos_en_pase_ = 0;
    pase_clave_ = clave_pase;
    std::memcpy(pase_claves_, claves, sizeof(pase_claves_));
    pase_claves_validas_ = true;
    ++pase_serie_;
    pase_generacion_ = contexto_->GeneracionComandos();
    pase_ancho_ = ancho;
    pase_alto_ = alto;
    pase_escala_ = (es_sombras && pitch && ancho && ancho != pitch)
                       ? float(ancho) / float(pitch)
                       : 1.0f;
    std::copy(std::begin(formatos), std::end(formatos), std::begin(pase_formatos_));
    pase_rp_ = pase;
    if (!pipeline_entre_pases_) {
      pipeline_enlazado_ = VK_NULL_HANDLE;
    } else if (pipeline_enlazado_ != VK_NULL_HANDLE) {
      ++pases_con_pipeline_;
    }
    estado_grabado_ = false;
    if (pipeline_enlazado_ == VK_NULL_HANDLE) {
      eds_valido_ = false;
    }
    return true;
  }

  enum : uint32_t { kCargaLeer = 0, kCargaIgnorar = 1, kCargaBorrar = 2 };

  VkRenderPass PaseDe(const uint32_t formatos[5], uint32_t modo_carga = kCargaLeer) {
    const uint64_t clave =
        XXH3_64bits_withSeed(formatos, sizeof(uint32_t) * 5, modo_carga);
    if (const auto it = pases_.find(clave); it != pases_.end()) {
      return it->second;
    }
    const VkRenderPass pase = CrearPase(formatos, modo_carga);
    if (pase == VK_NULL_HANDLE) {
      return VK_NULL_HANDLE;
    }
    pases_.emplace(clave, pase);
    return pase;
  }

  static void IndicesDe16Escalar(const uint8_t* datos, uint32_t cuenta, uint16_t* salida, bool girar, uint32_t& minimo,
                                 uint32_t& maximo) {
    minimo = 0xFFFF;
    maximo = 0;
    if (girar) {
      for (uint32_t i = 0; i < cuenta; ++i) {
        uint16_t crudo;
        std::memcpy(&crudo, datos + size_t(i) * 2, 2);
        const uint16_t v = std::byteswap(crudo);
        salida[i] = v;
        minimo = std::min<uint32_t>(minimo, v);
        maximo = std::max<uint32_t>(maximo, v);
      }
    } else {
      for (uint32_t i = 0; i < cuenta; ++i) {
        uint16_t v;
        std::memcpy(&v, datos + size_t(i) * 2, 2);
        salida[i] = v;
        minimo = std::min<uint32_t>(minimo, v);
        maximo = std::max<uint32_t>(maximo, v);
      }
    }
  }

  static void IndicesDe16Neon(const uint8_t* datos, uint32_t cuenta, uint16_t* salida, bool girar, uint32_t& minimo,
                              uint32_t& maximo) {
#if defined(__aarch64__)
    uint32_t i = 0;
    uint32_t mn = 0xFFFF;
    uint32_t mx = 0;
    if (cuenta >= 16) {
      uint16x8_t min_a = vdupq_n_u16(0xFFFF);
      uint16x8_t min_b = min_a;
      uint16x8_t max_a = vdupq_n_u16(0);
      uint16x8_t max_b = max_a;
      if (girar) {
        for (; i + 16 <= cuenta; i += 16) {
          const uint16x8_t a = vreinterpretq_u16_u8(vrev16q_u8(vld1q_u8(datos + size_t(i) * 2)));
          const uint16x8_t b = vreinterpretq_u16_u8(vrev16q_u8(vld1q_u8(datos + size_t(i) * 2 + 16)));
          vst1q_u16(salida + i, a);
          vst1q_u16(salida + i + 8, b);
          min_a = vminq_u16(min_a, a);
          min_b = vminq_u16(min_b, b);
          max_a = vmaxq_u16(max_a, a);
          max_b = vmaxq_u16(max_b, b);
        }
      } else {
        for (; i + 16 <= cuenta; i += 16) {
          const uint16x8_t a = vreinterpretq_u16_u8(vld1q_u8(datos + size_t(i) * 2));
          const uint16x8_t b = vreinterpretq_u16_u8(vld1q_u8(datos + size_t(i) * 2 + 16));
          vst1q_u16(salida + i, a);
          vst1q_u16(salida + i + 8, b);
          min_a = vminq_u16(min_a, a);
          min_b = vminq_u16(min_b, b);
          max_a = vmaxq_u16(max_a, a);
          max_b = vmaxq_u16(max_b, b);
        }
      }
      mn = vminvq_u16(vminq_u16(min_a, min_b));
      mx = vmaxvq_u16(vmaxq_u16(max_a, max_b));
    }
    for (; i < cuenta; ++i) {
      uint16_t v;
      std::memcpy(&v, datos + size_t(i) * 2, 2);
      if (girar) {
        v = std::byteswap(v);
      }
      salida[i] = v;
      mn = std::min<uint32_t>(mn, v);
      mx = std::max<uint32_t>(mx, v);
    }
    minimo = mn;
    maximo = mx;
#else
    IndicesDe16Escalar(datos, cuenta, salida, girar, minimo, maximo);
#endif
  }

  void IndicesDe16(const uint8_t* datos, uint32_t cuenta, uint16_t* salida, bool girar, uint32_t& minimo,
                   uint32_t& maximo) {
    if (indices_neon_ < 0) {
      indices_neon_ = REXCVAR_GET(nfsmw_nativo_indices_neon) ? 1 : 0;
      REXLOG_INFO("[nativo] C6 indices de 16 bits (build 187): {}",
                  indices_neon_ ? "con NEON; se comprueban los 20.000 primeros dibujos y despues 1 de cada 4.096"
                                : "con el bucle de siempre (nfsmw_nativo_indices_neon = false)");
    }
    if (indices_neon_ == 0) {
      IndicesDe16Escalar(datos, cuenta, salida, girar, minimo, maximo);
      return;
    }
    IndicesDe16Neon(datos, cuenta, salida, girar, minimo, maximo);
    const uint64_t n = ++indices_neon_dibujos_;
    if (n > 20000 && (n & 4095) != 0) {
      return;
    }
    indices_neon_prueba_.resize(cuenta);
    uint32_t mn = 0;
    uint32_t mx = 0;
    IndicesDe16Escalar(datos, cuenta, indices_neon_prueba_.data(), girar, mn, mx);
    ++indices_neon_comprobados_;
    if (mn != minimo || mx != maximo ||
        (cuenta && std::memcmp(indices_neon_prueba_.data(), salida, size_t(cuenta) * 2) != 0)) {
      if (cuenta) {
        std::memcpy(salida, indices_neon_prueba_.data(), size_t(cuenta) * 2);
      }
      minimo = mn;
      maximo = mx;
      indices_neon_ = 0;
      REXLOG_ERROR("[nativo] C6 indices de 16 bits: DIFERENCIA entre NEON y el bucle de siempre ({} indices, {}; minimo "
                   "{} frente a {}, maximo {} frente a {}). Apagado para el resto de la sesion: el bucle de siempre",
                   cuenta, girar ? "girados" : "sin girar", minimo, mn, maximo, mx);
      return;
    }
    if (indices_neon_comprobados_ == 20000) {
      REXLOG_INFO("[nativo] C6 indices de 16 bits (build 187): 20.000 dibujos comprobados contra el bucle de siempre, 0 "
                  "diferencias; sigue comprobando 1 de cada 4.096");
    }
  }

  VkRenderPass CrearPase(const uint32_t formatos[5], uint32_t modo_carga) const {
    std::array<VkAttachmentDescription, 5> adjuntos{};
    std::array<VkAttachmentReference, 4> colores{};
    VkAttachmentReference profundidad{};
    uint32_t n = 0, n_colores = 0;
    for (uint32_t i = 0; i < 5; ++i) {
      if (!formatos[i]) {
        continue;
      }
      VkAttachmentDescription& a = adjuntos[n];
      a.format = VkFormat(formatos[i]);
      a.samples = VK_SAMPLE_COUNT_1_BIT;
      a.loadOp = modo_carga == kCargaIgnorar ? VK_ATTACHMENT_LOAD_OP_DONT_CARE
                 : modo_carga == kCargaBorrar ? VK_ATTACHMENT_LOAD_OP_CLEAR
                                              : VK_ATTACHMENT_LOAD_OP_LOAD;
      a.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
      a.stencilLoadOp = i != 4                       ? VK_ATTACHMENT_LOAD_OP_DONT_CARE
                        : modo_carga == kCargaBorrar ? VK_ATTACHMENT_LOAD_OP_CLEAR
                                                     : VK_ATTACHMENT_LOAD_OP_LOAD;
      a.stencilStoreOp = i == 4 ? VK_ATTACHMENT_STORE_OP_STORE : VK_ATTACHMENT_STORE_OP_DONT_CARE;
      a.initialLayout = VK_IMAGE_LAYOUT_GENERAL;
      a.finalLayout = VK_IMAGE_LAYOUT_GENERAL;
      if (i < 4) {
        colores[n_colores++] = {n, VK_IMAGE_LAYOUT_GENERAL};
      } else {
        profundidad = {n, VK_IMAGE_LAYOUT_GENERAL};
      }
      ++n;
    }
    VkSubpassDescription subpase{};
    subpase.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpase.colorAttachmentCount = n_colores;
    subpase.pColorAttachments = colores.data();
    subpase.pDepthStencilAttachment = formatos[4] ? &profundidad : nullptr;
    VkRenderPassCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
    info.attachmentCount = n;
    info.pAttachments = adjuntos.data();
    info.subpassCount = 1;
    info.pSubpasses = &subpase;
    VkRenderPass pase;
    if (dfn_.vkCreateRenderPass(device_, &info, nullptr, &pase) != VK_SUCCESS) {
      return VK_NULL_HANDLE;
    }
    return pase;
  }

  VkFramebuffer FramebufferDe(VkRenderPass pase, const std::array<VkImageView, 5>& vistas,
                              uint32_t ancho, uint32_t alto) {
    struct Clave {
      VkRenderPass pase;
      std::array<VkImageView, 5> vistas;
      uint32_t ancho, alto;
    } clave{pase, vistas, ancho, alto};
    const uint64_t huella = XXH3_64bits(&clave, sizeof(clave));
    if (const auto it = framebuffers_.find(huella); it != framebuffers_.end()) {
      return it->second;
    }
    std::array<VkImageView, 5> adjuntos{};
    uint32_t n = 0;
    for (VkImageView vista : vistas) {
      if (vista != VK_NULL_HANDLE) {
        adjuntos[n++] = vista;
      }
    }
    VkFramebufferCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
    info.renderPass = pase;
    info.attachmentCount = n;
    info.pAttachments = adjuntos.data();
    info.width = ancho;
    info.height = alto;
    info.layers = 1;
    VkFramebuffer framebuffer;
    if (dfn_.vkCreateFramebuffer(device_, &info, nullptr, &framebuffer) != VK_SUCCESS) {
      return VK_NULL_HANDLE;
    }
    framebuffers_.emplace(huella, framebuffer);
    framebuffers_vistas_[huella] = vistas;
    return framebuffer;
  }

  VkShaderModule ModuloVariante(size_t indice, const uint32_t* spirv, size_t bytes) {
    if (!modulos_variantes_creados_[indice]) {
      modulos_variantes_creados_[indice] = true;
      VkShaderModuleCreateInfo info{};
      info.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
      info.codeSize = bytes;
      info.pCode = spirv;
      if (dfn_.vkCreateShaderModule(device_, &info, nullptr, &modulos_variantes_[indice]) != VK_SUCCESS) {
        modulos_variantes_[indice] = VK_NULL_HANDLE;
      }
    }
    return modulos_variantes_[indice];
  }

  int ResplandorCielo() {
    int modo = nfsmw::ajustes::ResplandorCielo();
    const int32_t alternar = REXCVAR_GET(nfsmw_nativo_resplandor_suave_alternar_s);
    if (alternar > 0) {
      const auto segundos = std::chrono::duration_cast<std::chrono::seconds>(
                                std::chrono::steady_clock::now() - inicio_sombras_)
                                .count();
      modo = int((segundos / alternar) % 3);
    }
    modo = std::clamp(modo, 0, 2);
    if (modo != resplandor_anotado_) {
      resplandor_anotado_ = modo;
      static constexpr const char* kNombres[3] = {"original", "natural", "suave"};
      REXLOG_INFO("[nativo] resplandor del cielo: {} (fotograma {})", kNombres[modo], fotograma_);
    }
    return modo;
  }

  void InformeZTemprana() {
    ++fotogramas_z_;
    const auto ahora = std::chrono::steady_clock::now();
    if (std::chrono::duration_cast<std::chrono::seconds>(ahora - ultimo_informe_z_).count() < 10) {
      return;
    }
    ultimo_informe_z_ = ahora;
    const uint64_t vistos = fotogramas_z_ - fotogramas_z_previos_;
    const double fotogramas = double(vistos ? vistos : 1);
    std::array<uint64_t, kZCuentas> d{};
    uint64_t total = 0;
    for (uint32_t i = 0; i < kZCuentas; ++i) {
      d[i] = cuentas_z_[i] - cuentas_z_previas_[i];
      cuentas_z_previas_[i] = cuentas_z_[i];
      total += d[i];
    }
    fotogramas_z_previos_ = fotogramas_z_;
    InformeCielo(fotogramas);
    if (!total) {
      return;
    }
    const uint64_t tardios = d[kZPuesta] + d[kZEscribeZ] + d[kZEstencil] + d[kZOclusion];
    NFSMW_INFORME_ANILLO(
        "[nativo] C6 Z temprana por fotograma: {:.0f} dibujos la aprovechan, {:.0f} NO se pueden porque "
        "escriben profundidad (esos son el tamano de la pasada previa de C88), {:.0f} por estencil, {:.0f} "
        "dentro de una consulta de oclusion; {:.0f} ya probaban antes. De los que obligaban a sombrear "
        "primero se arregla el {:.0f} %{}",
        double(d[kZPuesta]) / fotogramas, double(d[kZEscribeZ]) / fotogramas,
        double(d[kZEstencil]) / fotogramas, double(d[kZOclusion]) / fotogramas,
        double(d[kZYaTemprano]) / fotogramas,
        tardios ? 100.0 * double(d[kZPuesta]) / double(tardios) : 0.0,
        z_temprana_sin_modulo_ ? fmt::format(" ({} shaders sin modulo parcheado)", z_temprana_sin_modulo_)
                               : std::string());
    if (d[kInvisibleMezcla] || d[kInvisibleAlfa] || d[kInvisibleSoloColor]) {
      NFSMW_INFORME_ANILLO(
          "[nativo] C6 dibujos invisibles por fotograma: {:.1f} con la mezcla que copia el destino, {:.1f} "
          "con la prueba de alfa en NUNCA; {:.1f} se quedan solo con la profundidad",
          double(d[kInvisibleMezcla]) / fotogramas, double(d[kInvisibleAlfa]) / fotogramas,
          double(d[kInvisibleSoloColor]) / fotogramas);
    }
  }

  void InformeCielo(double fotogramas) {
    const uint64_t aplazados = cielo_aplazados_ - cielo_aplazados_previos_;
    const uint64_t vistos = cielo_vistos_ - cielo_vistos_previos_;
    if (!vistos) {
      return;
    }
    std::array<uint64_t, kCieloMotivos> por_motivo{};
    uint64_t emitidos = 0;
    for (uint32_t i = 0; i < kCieloMotivos; ++i) {
      por_motivo[i] = cielo_emitidos_[i] - cielo_emitidos_previos_[i];
      cielo_emitidos_previos_[i] = cielo_emitidos_[i];
      emitidos += por_motivo[i];
    }
    const uint64_t posicion_suma = cielo_posicion_suma_ - cielo_posicion_suma_previa_;
    const uint64_t candidatos = cielo_candidatos_ - cielo_candidatos_previos_;
    cielo_candidatos_previos_ = cielo_candidatos_;
    cielo_vistos_previos_ = cielo_vistos_;
    cielo_aplazados_previos_ = cielo_aplazados_;
    cielo_posicion_suma_previa_ = cielo_posicion_suma_;
    NFSMW_INFORME_ANILLO("[nativo] C6 cielo: {:.2f} detectados por huella y {:.2f} con la geometria del domo "
                "(480 indices y primeros del pase) por fotograma. El segundo tiene que dar 1,00. "
                "GUARDIA: {} ({} fotogramas con domo mirados, {} con exactamente uno, maximo {} en "
                "un fotograma)",
                double(vistos) / fotogramas, double(candidatos) / fotogramas,
                cielo_guardia_ == kCieloAplazando  ? "SUPERADA, aplazando"
                : cielo_guardia_ == kCieloDescartado ? "DESCARTADA, no se aplaza nada"
                                                     : "mirando todavia",
                cielo_guardia_fotogramas_, cielo_guardia_con_uno_, cielo_guardia_max_);
    NFSMW_INFORME_ANILLO(
        "[nativo] C6 cielo aplazado ({}): {:.2f} detectados por fotograma, {:.2f} aplazados de verdad "
        "({} no aplazables en total, {} con otro cielo ya pendiente); emitidos {} al llegar un dibujo "
        "con mezcla, {} al llegar un opaco que no escribe Z, {} al cerrarse el pase, {} por otro cielo; "
        "PERDIDOS {}; posicion media {:.0f} dibujos por delante de el (maximo {})",
        cielo_aplazado_ ? "encendido" : "APAGADO", double(vistos) / fotogramas,
        double(aplazados) / fotogramas, cielo_no_aplazables_, cielo_dos_en_pase_,
        por_motivo[kCieloPorMezcla], por_motivo[kCieloPorSinZ], por_motivo[kCieloPorFinDePase],
        por_motivo[kCieloPorOtroCielo], cielo_perdidos_,
        emitidos ? double(posicion_suma) / double(emitidos) : 0.0, cielo_posicion_max_);
  }

  void CerrarFotogramaDeLaGuardiaDelCielo() {
    const uint32_t en_este = cielo_guardia_en_fotograma_;
    cielo_guardia_en_fotograma_ = 0;
    if (cielo_guardia_ != kCieloMirando) {
      return;
    }
    if (en_este == 0) {
      return;
    }
    cielo_guardia_max_ = std::max(cielo_guardia_max_, en_este);
    if (en_este == 1) {
      ++cielo_guardia_con_uno_;
    }
    if (++cielo_guardia_fotogramas_ < kCieloFotogramasPrueba) {
      return;
    }
    if (cielo_guardia_max_ == 1 && cielo_guardia_con_uno_ >= kCieloFotogramasConUno) {
      cielo_guardia_ = kCieloAplazando;
      REXLOG_INFO("[nativo] C6 cielo: guardia SUPERADA ({} de {} fotogramas con exactamente un domo, "
                  "nunca dos). Se aplaza el cielo a partir de ahora: son 3,4-4,3 ms de GPU sin "
                  "cambiar un pixel",
                  cielo_guardia_con_uno_, cielo_guardia_fotogramas_);
    } else {
      cielo_guardia_ = kCieloDescartado;
      REXLOG_WARN("[nativo] C6 cielo: guardia NO superada (maximo {} domos en un fotograma, {} de {} "
                  "fotogramas con exactamente uno; hacian falta {}). NO se aplaza nada: la imagen "
                  "queda exactamente como estaba",
                  cielo_guardia_max_, cielo_guardia_con_uno_, cielo_guardia_fotogramas_,
                  kCieloFotogramasConUno);
    }
  }

  VkShaderModule ModuloDe(const EntradaShader& entrada) {
    if (const auto it = modulos_.find(&entrada); it != modulos_.end()) {
      return it->second;
    }
    const auto& spirv = entrada.shader->spirv;
    VkShaderModuleCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    info.codeSize = spirv.size() * sizeof(uint32_t);
    info.pCode = spirv.data();
    VkShaderModule modulo = VK_NULL_HANDLE;
    if (dfn_.vkCreateShaderModule(device_, &info, nullptr, &modulo) != VK_SUCCESS) {
      modulo = VK_NULL_HANDLE;
    }
    modulos_.emplace(&entrada, modulo);
    return modulo;
  }

  VkShaderModule ModuloSoloAlfa(const EntradaShader& entrada) {
    if (const auto it = modulos_solo_alfa_.find(&entrada); it != modulos_solo_alfa_.end()) {
      return it->second != VK_NULL_HANDLE ? it->second : ModuloDe(entrada);
    }
    uint32_t quitadas = 0;
    const std::vector<uint32_t> podado = PodarEscriturasDeColor(entrada.shader->spirv, quitadas);
    VkShaderModule modulo = VK_NULL_HANDLE;
    if (!podado.empty()) {
      VkShaderModuleCreateInfo info{};
      info.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
      info.codeSize = podado.size() * sizeof(uint32_t);
      info.pCode = podado.data();
      if (dfn_.vkCreateShaderModule(device_, &info, nullptr, &modulo) != VK_SUCCESS) {
        modulo = VK_NULL_HANDLE;
      }
    }
    REXLOG_INFO("[nativo] C5a: PS n{} sin escrituras de color: {} quitadas, {} palabras de {} ({})",
                entrada.numero, quitadas, podado.size(), entrada.shader->spirv.size(),
                modulo != VK_NULL_HANDLE ? "modulo creado" : "se usa el normal");
    modulos_solo_alfa_.emplace(&entrada, modulo);
    return modulo != VK_NULL_HANDLE ? modulo : ModuloDe(entrada);
  }

  VkShaderModule ModuloZTemprana(const EntradaShader& entrada) {
    if (const auto it = modulos_z_temprana_.find(&entrada); it != modulos_z_temprana_.end()) {
      return it->second != VK_NULL_HANDLE ? it->second : ModuloDe(entrada);
    }
    const char* motivo = "";
    const std::vector<uint32_t> parcheado = ConPruebasTempranas(entrada.shader->spirv, motivo);
    VkShaderModule modulo = VK_NULL_HANDLE;
    if (!parcheado.empty()) {
      VkShaderModuleCreateInfo info{};
      info.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
      info.codeSize = parcheado.size() * sizeof(uint32_t);
      info.pCode = parcheado.data();
      if (dfn_.vkCreateShaderModule(device_, &info, nullptr, &modulo) != VK_SUCCESS) {
        modulo = VK_NULL_HANDLE;
      }
    }
    REXLOG_INFO("[nativo] C6 Z temprana: PS n{} {} ({} kills, {} palabras)", entrada.numero,
                modulo != VK_NULL_HANDLE
                    ? std::string("prueba la profundidad antes de sombrear")
                    : fmt::format("se queda como estaba: {}", motivo),
                entrada.kills, entrada.shader->spirv.size());
    modulos_z_temprana_.emplace(&entrada, modulo);
    if (modulo == VK_NULL_HANDLE) {
      ++z_temprana_sin_modulo_;
    }
    return modulo != VK_NULL_HANDLE ? modulo : ModuloDe(entrada);
  }

  struct EstadoFijoPipeline {
    VkPipelineInputAssemblyStateCreateInfo ensamblado{};
    VkPipelineViewportStateCreateInfo vista{};
    VkPipelineRasterizationStateCreateInfo rasterizado{};
    VkPipelineMultisampleStateCreateInfo muestreo{};
    VkPipelineDepthStencilStateCreateInfo profundidad{};
    std::array<VkPipelineColorBlendAttachmentState, 4> mezclas{};
    uint32_t n_colores = 0;
    VkPipelineColorBlendStateCreateInfo mezcla{};
    EstadoFijoPipeline() = default;
    EstadoFijoPipeline(const EstadoFijoPipeline&) = delete;
    EstadoFijoPipeline& operator=(const EstadoFijoPipeline&) = delete;
  };

  void RellenarEstadoFijo(const ClavePipeline& clave, EstadoFijoPipeline& fijo, bool avisar = true) {
    VkPipelineInputAssemblyStateCreateInfo& ensamblado = fijo.ensamblado;
    ensamblado.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
    ensamblado.topology = VkPrimitiveTopology(clave.topologia);
    ensamblado.primitiveRestartEnable = (clave.rasterizado & 0x8) ? VK_TRUE : VK_FALSE;

    VkPipelineViewportStateCreateInfo& vista = fijo.vista;
    vista.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
    vista.viewportCount = 1;
    vista.scissorCount = 1;

    VkPipelineRasterizationStateCreateInfo& rasterizado = fijo.rasterizado;
    rasterizado.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
    rasterizado.polygonMode = VK_POLYGON_MODE_FILL;
    rasterizado.cullMode = ((clave.rasterizado & 0x1) ? VK_CULL_MODE_FRONT_BIT : 0) |
                           ((clave.rasterizado & 0x2) ? VK_CULL_MODE_BACK_BIT : 0);
    rasterizado.frontFace =
        (clave.rasterizado & 0x4) ? VK_FRONT_FACE_CLOCKWISE : VK_FRONT_FACE_COUNTER_CLOCKWISE;
    rasterizado.lineWidth = 1.0f;
    rasterizado.depthBiasEnable = (clave.rasterizado & 0x10) ? VK_TRUE : VK_FALSE;
    rasterizado.depthClampEnable = REXCVAR_GET(nfsmw_nativo_prueba_depth_clamp) ? VK_TRUE : VK_FALSE;

    VkPipelineMultisampleStateCreateInfo& muestreo = fijo.muestreo;
    muestreo.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
    muestreo.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

    const uint32_t d = clave.profundidad;
    VkPipelineDepthStencilStateCreateInfo& profundidad = fijo.profundidad;
    profundidad.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
    if (clave.formatos[4]) {
      profundidad.depthTestEnable = (d >> 1) & 0x1;
      profundidad.depthWriteEnable = ((d >> 1) & 0x1) && ((d >> 2) & 0x1);
      profundidad.depthCompareOp = VkCompareOp((d >> 4) & 0x7);
      profundidad.stencilTestEnable = d & 0x1;
      profundidad.front.failOp = VkStencilOp((d >> 11) & 0x7);
      profundidad.front.passOp = VkStencilOp((d >> 14) & 0x7);
      profundidad.front.depthFailOp = VkStencilOp((d >> 17) & 0x7);
      profundidad.front.compareOp = VkCompareOp((d >> 8) & 0x7);
      if ((d >> 7) & 0x1) {
        profundidad.back.compareOp = VkCompareOp((d >> 20) & 0x7);
        profundidad.back.failOp = VkStencilOp((d >> 23) & 0x7);
        profundidad.back.passOp = VkStencilOp((d >> 26) & 0x7);
        profundidad.back.depthFailOp = VkStencilOp((d >> 29) & 0x7);
      } else {
        profundidad.back = profundidad.front;
      }
    }

    static constexpr VkBlendFactor kFactores[32] = {
        VK_BLEND_FACTOR_ZERO,
        VK_BLEND_FACTOR_ONE,
        VK_BLEND_FACTOR_ZERO,
        VK_BLEND_FACTOR_ZERO,
        VK_BLEND_FACTOR_SRC_COLOR,
        VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR,
        VK_BLEND_FACTOR_SRC_ALPHA,
        VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,
        VK_BLEND_FACTOR_DST_COLOR,
        VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR,
        VK_BLEND_FACTOR_DST_ALPHA,
        VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA,
        VK_BLEND_FACTOR_CONSTANT_COLOR,
        VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR,
        VK_BLEND_FACTOR_CONSTANT_ALPHA,
        VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA,
        VK_BLEND_FACTOR_SRC_ALPHA_SATURATE,
    };
    const auto operacion = [&](uint32_t op) {
      switch (op) {
        case 1:
          return VK_BLEND_OP_SUBTRACT;
        case 2:
          return VK_BLEND_OP_MIN;
        case 3:
          return VK_BLEND_OP_MAX;
        case 4:
          if (avisar) {
            Avisar(52, "mezcla con resta inversa: se usa resta");
          }
          return VK_BLEND_OP_SUBTRACT;
        default:
          return VK_BLEND_OP_ADD;
      }
    };
    std::array<VkPipelineColorBlendAttachmentState, 4>& mezclas = fijo.mezclas;
    uint32_t& n_colores = fijo.n_colores;
    for (uint32_t i = 0; i < 4; ++i) {
      if (!clave.formatos[i]) {
        continue;
      }
      const uint32_t m = clave.mezcla[i];
      VkPipelineColorBlendAttachmentState& s = mezclas[n_colores++];
      s.colorWriteMask = (clave.mascaras >> (i * 4)) & 0xF;
      const uint32_t fuente = m & 0x1F, op = (m >> 5) & 0x7, destino = (m >> 8) & 0x1F;
      const uint32_t fuente_a = (m >> 16) & 0x1F, op_a = (m >> 21) & 0x7,
                     destino_a = (m >> 24) & 0x1F;
      const bool escribe_rgb = (s.colorWriteMask & 0x7) != 0;
      const bool escribe_alfa = (s.colorWriteMask & 0x8) != 0;
      const bool color_directo = fuente == 1 && destino == 0 && op == 0;
      const bool alfa_directo = fuente_a == 1 && destino_a == 0 && op_a == 0;
      s.blendEnable = (escribe_rgb && !color_directo) || (escribe_alfa && !alfa_directo);
      s.srcColorBlendFactor = kFactores[fuente];
      s.dstColorBlendFactor = kFactores[destino];
      s.colorBlendOp = operacion(op);
      s.srcAlphaBlendFactor = kFactores[fuente_a];
      s.dstAlphaBlendFactor = kFactores[destino_a];
      s.alphaBlendOp = operacion(op_a);
    }
    VkPipelineColorBlendStateCreateInfo& mezcla = fijo.mezcla;
    mezcla.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
    mezcla.attachmentCount = n_colores;
    mezcla.pAttachments = mezclas.data();
  }

  static bool MismaCaraEstencil(const VkStencilOpState& a, const VkStencilOpState& b) {
    return a.failOp == b.failOp && a.passOp == b.passOp && a.depthFailOp == b.depthFailOp && a.compareOp == b.compareOp;
  }

  static const char* DiferenciaEfectiva(const EstadoFijoPipeline& a, const EstadoFijoPipeline& b) {
    if (a.ensamblado.topology != b.ensamblado.topology) {
      return "topology";
    }
    if (a.ensamblado.primitiveRestartEnable != b.ensamblado.primitiveRestartEnable) {
      return "primitiveRestartEnable";
    }
    if (a.vista.viewportCount != b.vista.viewportCount || a.vista.scissorCount != b.vista.scissorCount) {
      return "viewportCount o scissorCount";
    }
    const VkPipelineRasterizationStateCreateInfo& ra = a.rasterizado;
    const VkPipelineRasterizationStateCreateInfo& rb = b.rasterizado;
    if (ra.polygonMode != rb.polygonMode || ra.lineWidth != rb.lineWidth ||
        ra.rasterizerDiscardEnable != rb.rasterizerDiscardEnable || ra.depthClampEnable != rb.depthClampEnable) {
      return "polygonMode, lineWidth, rasterizerDiscardEnable o depthClampEnable";
    }
    if (ra.cullMode != rb.cullMode) {
      return "cullMode";
    }
    if (ra.frontFace != rb.frontFace) {
      return "frontFace";
    }
    if (ra.depthBiasEnable != rb.depthBiasEnable) {
      return "depthBiasEnable";
    }
    if (a.muestreo.rasterizationSamples != b.muestreo.rasterizationSamples) {
      return "rasterizationSamples";
    }
    const VkPipelineDepthStencilStateCreateInfo& pa = a.profundidad;
    const VkPipelineDepthStencilStateCreateInfo& pb = b.profundidad;
    if (pa.depthTestEnable != pb.depthTestEnable) {
      return "depthTestEnable";
    }
    if (pa.depthWriteEnable != pb.depthWriteEnable) {
      return "depthWriteEnable";
    }
    if (pa.depthTestEnable && pa.depthCompareOp != pb.depthCompareOp) {
      return "depthCompareOp";
    }
    if (pa.depthBoundsTestEnable != pb.depthBoundsTestEnable) {
      return "depthBoundsTestEnable";
    }
    if (pa.stencilTestEnable != pb.stencilTestEnable) {
      return "stencilTestEnable";
    }
    if (pa.stencilTestEnable && !MismaCaraEstencil(pa.front, pb.front)) {
      return "front (estencil)";
    }
    if (pa.stencilTestEnable && !MismaCaraEstencil(pa.back, pb.back)) {
      return "back (estencil)";
    }
    if (a.n_colores != b.n_colores || a.mezcla.attachmentCount != b.mezcla.attachmentCount ||
        a.mezcla.logicOpEnable != b.mezcla.logicOpEnable) {
      return "attachmentCount o logicOpEnable";
    }
    for (uint32_t i = 0; i < a.n_colores && i < 4; ++i) {
      const VkPipelineColorBlendAttachmentState& x = a.mezclas[i];
      const VkPipelineColorBlendAttachmentState& y = b.mezclas[i];
      if (x.colorWriteMask != y.colorWriteMask) {
        return "colorWriteMask";
      }
      if (x.blendEnable != y.blendEnable) {
        return "blendEnable";
      }
      if (x.blendEnable && (x.colorWriteMask & 0x7) &&
          (x.srcColorBlendFactor != y.srcColorBlendFactor || x.dstColorBlendFactor != y.dstColorBlendFactor ||
           x.colorBlendOp != y.colorBlendOp)) {
        return "ecuacion de color";
      }
      if (x.blendEnable && (x.colorWriteMask & 0x8) &&
          (x.srcAlphaBlendFactor != y.srcAlphaBlendFactor || x.dstAlphaBlendFactor != y.dstAlphaBlendFactor ||
           x.alphaBlendOp != y.alphaBlendOp)) {
        return "ecuacion de alfa";
      }
    }
    return nullptr;
  }

  static void Canonizar(ClavePipeline& c) {
    constexpr uint32_t kDirecta = 0x00010001u;
    uint32_t mascaras = 0;
    for (uint32_t i = 0; i < 4; ++i) {
      if (!c.formatos[i]) {
        c.mezcla[i] = 0;
        continue;
      }
      const uint32_t mascara = (c.mascaras >> (i * 4)) & 0xF;
      mascaras |= mascara << (i * 4);
      const uint32_t m = c.mezcla[i];
      const bool color_directo = (m & 0x1F) == 1 && ((m >> 8) & 0x1F) == 0 && ((m >> 5) & 0x7) == 0;
      const bool alfa_directo = ((m >> 16) & 0x1F) == 1 && ((m >> 24) & 0x1F) == 0 && ((m >> 21) & 0x7) == 0;
      const bool escribe_rgb = (mascara & 0x7) != 0;
      const bool escribe_alfa = (mascara & 0x8) != 0;
      if (!((escribe_rgb && !color_directo) || (escribe_alfa && !alfa_directo))) {
        c.mezcla[i] = kDirecta;
        continue;
      }
      uint32_t canonica = m;
      if (!escribe_rgb) {
        canonica = (canonica & 0xFFFF0000u) | 0x00000001u;
      }
      if (!escribe_alfa) {
        canonica = (canonica & 0x0000FFFFu) | 0x00010000u;
      }
      c.mezcla[i] = canonica;
    }
    c.mascaras = mascaras;
    uint32_t d = c.formatos[4] ? c.profundidad : 0;
    d &= ~0x8u;
    if (!((d >> 1) & 0x1)) {
      d &= ~0x74u;
    }
    if (!(d & 0x1)) {
      d &= 0x77u;
    } else if (!((d >> 7) & 0x1)) {
      d &= 0x000FFFF7u;
    }
    c.profundidad = d;
  }

  bool ComprobarClaveCanonica(const ClavePipeline& cruda, const ClavePipeline& canonica, uint64_t n) {
    ++canonica_comprobadas_;
    const char* campo = nullptr;
    if (cruda.vs != canonica.vs || cruda.ps != canonica.ps || cruda.entrada != canonica.entrada ||
        cruda.topologia != canonica.topologia || cruda.especializacion != canonica.especializacion ||
        cruda.rasterizado != canonica.rasterizado || cruda.relleno != canonica.relleno ||
        cruda.relleno2 != canonica.relleno2 ||
        std::memcmp(cruda.formatos, canonica.formatos, sizeof(cruda.formatos)) != 0) {
      campo = "shaders, entrada, topologia, especializacion, rasterizado o formatos";
    } else {
      EstadoFijoPipeline a;
      EstadoFijoPipeline b;
      RellenarEstadoFijo(cruda, a);
      RellenarEstadoFijo(canonica, b);
      campo = DiferenciaEfectiva(a, b);
    }
    if (campo) {
      clave_canonica_apagada_ = true;
      clave_canonica_ = false;
      canonica_valida_ = false;
      REXLOG_ERROR("[nativo] C6 clave canonica: DIFERENCIA en {} (comprobacion {}: VS {} PS {}, mezcla {:08X} -> "
                   "{:08X}, mascaras {:04X} -> {:04X}, profundidad {:08X} -> {:08X}). Apagada para el resto de la "
                   "sesion: se busca con la clave de siempre",
                   campo, n, cruda.vs, cruda.ps, cruda.mezcla[0], canonica.mezcla[0], cruda.mascaras,
                   canonica.mascaras, cruda.profundidad, canonica.profundidad);
      return false;
    }
    if (n == kCanonicasAComprobar) {
      NFSMW_INFORME_ANILLO("[nativo] C6 clave canonica: {} claves cambiadas comprobadas campo a campo contra la de "
                           "siempre, 0 diferencias; sigue comprobando 1 de cada 4096",
                           n);
    }
    return true;
  }

  ClavePipeline ClaveDeBusqueda(const ClavePipeline& clave) {
    ClavePipeline c = clave;
    if (clave_canonica_) {
      if (canonica_valida_ && std::memcmp(&clave, &canonica_cruda_, sizeof(clave)) == 0) {
        c = canonica_resultado_;
      } else {
        Canonizar(c);
        if (std::memcmp(&c, &clave, sizeof(c)) != 0) {
          const uint64_t n = ++canonica_cambiadas_;
          if ((n <= kCanonicasAComprobar || (n & 4095) == 0) && !ComprobarClaveCanonica(clave, c, n)) {
            c = clave;
          }
        }
        canonica_cruda_ = clave;
        canonica_resultado_ = c;
        canonica_valida_ = clave_canonica_;
      }
    }
    const uint32_t modo_eds = eds_modo_;
    if (modo_eds & kEds12) {
      c.profundidad = 0;
      c.rasterizado = 0;
      c.topologia = RepresentanteTopologia(c.topologia);
    }
    if (modo_eds & kEds3) {
      std::fill(std::begin(c.mezcla), std::end(c.mezcla), 0u);
      c.mascaras = 0;
    }
    c.relleno2 = modo_eds;
    return c;
  }

  void InformeClaveCanonica() {
    const auto ahora = std::chrono::steady_clock::now();
    if (ahora - canonica_informe_ < std::chrono::seconds(20)) {
      return;
    }
    const bool primera = canonica_informe_ == std::chrono::steady_clock::time_point{};
    canonica_informe_ = ahora;
    const uint64_t cambiadas = canonica_cambiadas_ - canonica_cambiadas_previas_;
    canonica_cambiadas_previas_ = canonica_cambiadas_;
    const uint64_t pipelines = pipelines_.size();
    const uint64_t nuevos = pipelines - std::min<uint64_t>(pipelines, canonica_pipelines_previos_);
    canonica_pipelines_previos_ = pipelines;
    if (primera || (!cambiadas && !nuevos)) {
      return;
    }
    NFSMW_INFORME_ANILLO("[nativo] C6 clave canonica (build 184): {}; {} claves cambiadas en 20 s ({} comprobadas "
                         "desde el principio, {}); {} pipelines en el mapa, {} nuevos en 20 s",
                         clave_canonica_apagada_ ? "APAGADA por la guardia"
                         : clave_canonica_       ? "encendida"
                                                 : "apagada",
                         cambiadas, canonica_comprobadas_,
                         canonica_comprobadas_ >= kCanonicasAComprobar ? "guardia superada" : "comprobando", pipelines,
                         nuevos);
  }

  void InformePipelineEntrePases() {
    const auto ahora = std::chrono::steady_clock::now();
    if (ahora - entre_pases_informe_ < std::chrono::seconds(20)) {
      return;
    }
    const bool primera = entre_pases_informe_ == std::chrono::steady_clock::time_point{};
    entre_pases_informe_ = ahora;
    const uint64_t pases = pases_empezados_ - entre_pases_pases_previos_;
    const uint64_t conservados = pases_con_pipeline_ - entre_pases_conservados_previos_;
    entre_pases_pases_previos_ = pases_empezados_;
    entre_pases_conservados_previos_ = pases_con_pipeline_;
    if (primera || !pases) {
      return;
    }
    NFSMW_INFORME_ANILLO("[nativo] C6 pipeline entre pases (build 184): {}; {} pases empezados en 20 s, {} con un "
                         "pipeline enlazado que se conserva (su primer dibujo no vuelve a enlazar si la clave es la "
                         "misma)",
                         pipeline_entre_pases_ ? "se conserva" : "se olvida, como antes", pases, conservados);
  }

  struct EstadoEds {
    uint32_t cara = 0;
    uint32_t frente = 0;
    uint32_t topologia = 0;
    uint32_t reinicio = 0;
    uint32_t sesgo = 0;
    uint32_t prueba_z = 0;
    uint32_t escribe_z = 0;
    uint32_t funcion_z = 0;
    uint32_t estencil = 0;
    uint32_t delante[4] = {};
    uint32_t detras[4] = {};
    uint32_t n_colores = 0;
    VkBool32 mezcla_activa[4] = {};
    VkColorBlendEquationEXT ecuacion[4] = {};
    VkColorComponentFlags mascara[4] = {};
  };

  static uint32_t RepresentanteTopologia(uint32_t topologia) {
    switch (ClaseTopologia(topologia)) {
      case 1:
        return VK_PRIMITIVE_TOPOLOGY_LINE_LIST;
      case 2:
        return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
      default:
        return topologia;
    }
  }

  static const char* NombreModoEds(uint32_t modo) {
    switch (modo & (kEds12 | kEds3)) {
      case kEds12:
        return "EDS1/EDS2 (fase 1)";
      case kEds3:
        return "EDS3 (fase 2)";
      case kEds12 | kEds3:
        return "EDS1/EDS2 y EDS3 (fases 1 y 2)";
      default:
        return "apagado: todo el estado en el pipeline, como antes";
    }
  }

  void EstadoEdsDe(const ClavePipeline& c, EstadoEds& e, uint32_t modo) {
    e = EstadoEds{};
    if (modo & kEds12) {
      e.cara = ((c.rasterizado & 0x1) ? uint32_t(VK_CULL_MODE_FRONT_BIT) : 0u) |
               ((c.rasterizado & 0x2) ? uint32_t(VK_CULL_MODE_BACK_BIT) : 0u);
      e.frente = (c.rasterizado & 0x4) ? VK_FRONT_FACE_CLOCKWISE : VK_FRONT_FACE_COUNTER_CLOCKWISE;
      e.reinicio = (c.rasterizado & 0x8) ? 1u : 0u;
      e.sesgo = (c.rasterizado & 0x10) ? 1u : 0u;
      e.topologia = c.topologia;
      if (c.formatos[4]) {
        const uint32_t d = c.profundidad;
        e.prueba_z = (d >> 1) & 0x1;
        e.escribe_z = ((d >> 1) & 0x1) & ((d >> 2) & 0x1);
        e.funcion_z = (d >> 4) & 0x7;
        e.estencil = d & 0x1;
        e.delante[0] = (d >> 11) & 0x7;
        e.delante[1] = (d >> 14) & 0x7;
        e.delante[2] = (d >> 17) & 0x7;
        e.delante[3] = (d >> 8) & 0x7;
        if ((d >> 7) & 0x1) {
          e.detras[0] = (d >> 23) & 0x7;
          e.detras[1] = (d >> 26) & 0x7;
          e.detras[2] = (d >> 29) & 0x7;
          e.detras[3] = (d >> 20) & 0x7;
        } else {
          std::memcpy(e.detras, e.delante, sizeof(e.detras));
        }
      }
    }
    if (modo & kEds3) {
      for (uint32_t i = 0; i < 4; ++i) {
        if (!c.formatos[i]) {
          continue;
        }
        const uint32_t a = e.n_colores++;
        const uint32_t m = c.mezcla[i];
        const uint32_t mascara = (c.mascaras >> (i * 4)) & 0xF;
        const uint32_t fuente = m & 0x1F, op = (m >> 5) & 0x7, destino = (m >> 8) & 0x1F;
        const uint32_t fuente_a = (m >> 16) & 0x1F, op_a = (m >> 21) & 0x7, destino_a = (m >> 24) & 0x1F;
        const bool color_directo = fuente == 1 && destino == 0 && op == 0;
        const bool alfa_directo = fuente_a == 1 && destino_a == 0 && op_a == 0;
        e.mascara[a] = mascara;
        e.mezcla_activa[a] =
            (((mascara & 0x7) != 0 && !color_directo) || ((mascara & 0x8) != 0 && !alfa_directo)) ? VK_TRUE : VK_FALSE;
        VkColorBlendEquationEXT& q = e.ecuacion[a];
        q.srcColorBlendFactor = kFactoresMezcla[fuente];
        q.dstColorBlendFactor = kFactoresMezcla[destino];
        q.colorBlendOp = OperacionMezcla(op);
        q.srcAlphaBlendFactor = kFactoresMezcla[fuente_a];
        q.dstAlphaBlendFactor = kFactoresMezcla[destino_a];
        q.alphaBlendOp = OperacionMezcla(op_a);
      }
    }
  }

  void EmitirEstadoDinamico(VkCommandBuffer cmd, const EstadoEds& d, bool todo, uint32_t modo) {
    EstadoEds& g = eds_grabado_;
    eds_llamadas_[kEdsTodo] += todo ? 1 : 0;
    if (modo & kEds12) {
      if (todo || d.cara != g.cara) {
        set_cara_(cmd, VkCullModeFlags(d.cara));
        g.cara = d.cara;
        ++eds_llamadas_[kEdsCara];
      }
      if (todo || d.frente != g.frente) {
        set_frente_(cmd, VkFrontFace(d.frente));
        g.frente = d.frente;
        ++eds_llamadas_[kEdsFrente];
      }
      if (todo || d.topologia != g.topologia) {
        set_topologia_(cmd, VkPrimitiveTopology(d.topologia));
        g.topologia = d.topologia;
        ++eds_llamadas_[kEdsTopologia];
      }
      if (todo || d.reinicio != g.reinicio) {
        set_reinicio_(cmd, VkBool32(d.reinicio));
        g.reinicio = d.reinicio;
        ++eds_llamadas_[kEdsReinicio];
      }
      if (todo || d.sesgo != g.sesgo) {
        set_sesgo_(cmd, VkBool32(d.sesgo));
        g.sesgo = d.sesgo;
        ++eds_llamadas_[kEdsSesgo];
      }
      if (todo || d.prueba_z != g.prueba_z) {
        set_prueba_z_(cmd, VkBool32(d.prueba_z));
        g.prueba_z = d.prueba_z;
        ++eds_llamadas_[kEdsPruebaZ];
      }
      if (todo || d.escribe_z != g.escribe_z) {
        set_escribe_z_(cmd, VkBool32(d.escribe_z));
        g.escribe_z = d.escribe_z;
        ++eds_llamadas_[kEdsEscribeZ];
      }
      if (todo || (d.prueba_z && d.funcion_z != g.funcion_z)) {
        set_funcion_z_(cmd, VkCompareOp(d.funcion_z));
        g.funcion_z = d.funcion_z;
        ++eds_llamadas_[kEdsFuncionZ];
      }
      if (todo || d.estencil != g.estencil) {
        set_estencil_(cmd, VkBool32(d.estencil));
        g.estencil = d.estencil;
        ++eds_llamadas_[kEdsEstencil];
      }
      const bool delante = todo || (d.estencil && std::memcmp(d.delante, g.delante, sizeof(d.delante)) != 0);
      const bool detras = todo || (d.estencil && std::memcmp(d.detras, g.detras, sizeof(d.detras)) != 0);
      if (delante && detras && std::memcmp(d.delante, d.detras, sizeof(d.delante)) == 0) {
        set_estencil_ops_(cmd, VK_STENCIL_FACE_FRONT_AND_BACK, VkStencilOp(d.delante[0]), VkStencilOp(d.delante[1]),
                          VkStencilOp(d.delante[2]), VkCompareOp(d.delante[3]));
        ++eds_llamadas_[kEdsEstencilOps];
      } else {
        if (delante) {
          set_estencil_ops_(cmd, VK_STENCIL_FACE_FRONT_BIT, VkStencilOp(d.delante[0]), VkStencilOp(d.delante[1]),
                            VkStencilOp(d.delante[2]), VkCompareOp(d.delante[3]));
          ++eds_llamadas_[kEdsEstencilOps];
        }
        if (detras) {
          set_estencil_ops_(cmd, VK_STENCIL_FACE_BACK_BIT, VkStencilOp(d.detras[0]), VkStencilOp(d.detras[1]),
                            VkStencilOp(d.detras[2]), VkCompareOp(d.detras[3]));
          ++eds_llamadas_[kEdsEstencilOps];
        }
      }
      if (delante) {
        std::memcpy(g.delante, d.delante, sizeof(g.delante));
      }
      if (detras) {
        std::memcpy(g.detras, d.detras, sizeof(g.detras));
      }
    }
    if (modo & kEds3) {
      const uint32_t n = d.n_colores;
      if (!n) {
        if (todo) {
          g.n_colores = 0;
        }
      } else {
        const bool otro_n = todo || n != g.n_colores;
        bool activa = otro_n;
        bool ecuacion = otro_n;
        bool mascara = otro_n;
        for (uint32_t a = 0; a < n && a < 4; ++a) {
          activa = activa || d.mezcla_activa[a] != g.mezcla_activa[a];
          mascara = mascara || d.mascara[a] != g.mascara[a];
          if (!ecuacion && d.mezcla_activa[a]) {
            const VkColorBlendEquationEXT& x = d.ecuacion[a];
            const VkColorBlendEquationEXT& y = g.ecuacion[a];
            ecuacion = ((d.mascara[a] & 0x7) != 0 &&
                        (x.srcColorBlendFactor != y.srcColorBlendFactor ||
                         x.dstColorBlendFactor != y.dstColorBlendFactor || x.colorBlendOp != y.colorBlendOp)) ||
                       ((d.mascara[a] & 0x8) != 0 &&
                        (x.srcAlphaBlendFactor != y.srcAlphaBlendFactor ||
                         x.dstAlphaBlendFactor != y.dstAlphaBlendFactor || x.alphaBlendOp != y.alphaBlendOp));
          }
        }
        if (activa) {
          set_mezcla_activa_(cmd, 0, n, d.mezcla_activa);
          std::memcpy(g.mezcla_activa, d.mezcla_activa, sizeof(g.mezcla_activa));
          ++eds_llamadas_[kEdsMezclaActiva];
        }
        if (ecuacion) {
          set_ecuacion_(cmd, 0, n, d.ecuacion);
          std::memcpy(g.ecuacion, d.ecuacion, sizeof(g.ecuacion));
          ++eds_llamadas_[kEdsEcuacion];
        }
        if (mascara) {
          set_mascara_(cmd, 0, n, d.mascara);
          std::memcpy(g.mascara, d.mascara, sizeof(g.mascara));
          ++eds_llamadas_[kEdsMascara];
        }
        g.n_colores = n;
      }
    }
  }

  bool ComprobarEstadoDinamico(const ClavePipeline& clave, uint64_t n) {
    ++eds_comprobados_;
    EstadoFijoPipeline fijo;
    RellenarEstadoFijo(clave, fijo);
    const EstadoEds& g = eds_grabado_;
    const char* campo = nullptr;
    uint32_t fijado = 0;
    uint32_t esperado = 0;
    const auto mirar = [&](const char* nombre, uint32_t a, uint32_t b) {
      if (!campo && a != b) {
        campo = nombre;
        fijado = a;
        esperado = b;
      }
    };
    if (eds_modo_ & kEds12) {
      const VkPipelineRasterizationStateCreateInfo& r = fijo.rasterizado;
      const VkPipelineDepthStencilStateCreateInfo& z = fijo.profundidad;
      mirar("cullMode", g.cara, r.cullMode);
      mirar("frontFace", g.frente, r.frontFace);
      mirar("topology", g.topologia, fijo.ensamblado.topology);
      mirar("primitiveRestartEnable", g.reinicio, fijo.ensamblado.primitiveRestartEnable);
      mirar("depthBiasEnable", g.sesgo, r.depthBiasEnable);
      mirar("depthTestEnable", g.prueba_z, z.depthTestEnable);
      mirar("depthWriteEnable", g.escribe_z, z.depthWriteEnable);
      if (z.depthTestEnable) {
        mirar("depthCompareOp", g.funcion_z, z.depthCompareOp);
      }
      mirar("stencilTestEnable", g.estencil, z.stencilTestEnable);
      if (z.stencilTestEnable) {
        mirar("front.failOp", g.delante[0], z.front.failOp);
        mirar("front.passOp", g.delante[1], z.front.passOp);
        mirar("front.depthFailOp", g.delante[2], z.front.depthFailOp);
        mirar("front.compareOp", g.delante[3], z.front.compareOp);
        mirar("back.failOp", g.detras[0], z.back.failOp);
        mirar("back.passOp", g.detras[1], z.back.passOp);
        mirar("back.depthFailOp", g.detras[2], z.back.depthFailOp);
        mirar("back.compareOp", g.detras[3], z.back.compareOp);
      }
    }
    if ((eds_modo_ & kEds3) && fijo.n_colores) {
      mirar("attachmentCount", g.n_colores, fijo.n_colores);
      for (uint32_t a = 0; a < fijo.n_colores && a < 4; ++a) {
        const VkPipelineColorBlendAttachmentState& s = fijo.mezclas[a];
        const VkColorBlendEquationEXT& q = g.ecuacion[a];
        mirar("colorWriteMask", g.mascara[a], s.colorWriteMask);
        mirar("blendEnable", g.mezcla_activa[a], s.blendEnable);
        if (s.blendEnable && (s.colorWriteMask & 0x7)) {
          mirar("srcColorBlendFactor", q.srcColorBlendFactor, s.srcColorBlendFactor);
          mirar("dstColorBlendFactor", q.dstColorBlendFactor, s.dstColorBlendFactor);
          mirar("colorBlendOp", q.colorBlendOp, s.colorBlendOp);
        }
        if (s.blendEnable && (s.colorWriteMask & 0x8)) {
          mirar("srcAlphaBlendFactor", q.srcAlphaBlendFactor, s.srcAlphaBlendFactor);
          mirar("dstAlphaBlendFactor", q.dstAlphaBlendFactor, s.dstAlphaBlendFactor);
          mirar("alphaBlendOp", q.alphaBlendOp, s.alphaBlendOp);
        }
      }
    }
    if (campo) {
      eds_apagado_ = true;
      eds_modo_ = 0;
      eds_valido_ = false;
      pipeline_enlazado_ = VK_NULL_HANDLE;
      REXLOG_ERROR("[nativo] C6 estado dinamico: DIFERENCIA en {} (comprobacion {}: fijado {} y el pipeline de siempre "
                   "llevaria {}; VS {} PS {}, topologia {}, profundidad {:08X}, rasterizado {:02X}, mascaras {:04X}). "
                   "Apagado para el resto de la sesion: vuelven los pipelines con todo el estado fijo",
                   campo, n, fijado, esperado, clave.vs, clave.ps, clave.topologia, clave.profundidad,
                   clave.rasterizado, clave.mascaras);
      return false;
    }
    if (n == kEdsAComprobar) {
      NFSMW_INFORME_ANILLO("[nativo] C6 estado dinamico: {} cambios de clave comprobados contra el estado de su "
                           "pipeline de siempre, 0 diferencias; sigue comprobando 1 de cada 4096",
                           n);
    }
    return true;
  }

  bool FijarEstadoDinamico(VkCommandBuffer cmd, const ClavePipeline& clave) {
    ++eds_dibujos_;
    if (eds_valido_ && std::memcmp(&clave, &eds_clave_, sizeof(clave)) == 0) {
      ++eds_repetidos_;
      return true;
    }
    EstadoEds d;
    EstadoEdsDe(clave, d, eds_modo_);
    EmitirEstadoDinamico(cmd, d, !eds_valido_, eds_modo_);
    eds_clave_ = clave;
    eds_valido_ = true;
    const uint64_t n = ++eds_comprobables_;
    if (n <= kEdsAComprobar || (n & 4095) == 0) {
      return ComprobarEstadoDinamico(clave, n);
    }
    return true;
  }

  void CargarEstadoDinamico() {
    const auto& ifn = dispositivo_->vulkan_instance()->functions();
    const auto pedir = [&](const char* nombre) { return ifn.vkGetDeviceProcAddr(device_, nombre); };
    set_cara_ = reinterpret_cast<PFN_vkCmdSetCullMode>(pedir("vkCmdSetCullMode"));
    set_frente_ = reinterpret_cast<PFN_vkCmdSetFrontFace>(pedir("vkCmdSetFrontFace"));
    set_topologia_ = reinterpret_cast<PFN_vkCmdSetPrimitiveTopology>(pedir("vkCmdSetPrimitiveTopology"));
    set_reinicio_ = reinterpret_cast<PFN_vkCmdSetPrimitiveRestartEnable>(pedir("vkCmdSetPrimitiveRestartEnable"));
    set_sesgo_ = reinterpret_cast<PFN_vkCmdSetDepthBiasEnable>(pedir("vkCmdSetDepthBiasEnable"));
    set_prueba_z_ = reinterpret_cast<PFN_vkCmdSetDepthTestEnable>(pedir("vkCmdSetDepthTestEnable"));
    set_escribe_z_ = reinterpret_cast<PFN_vkCmdSetDepthWriteEnable>(pedir("vkCmdSetDepthWriteEnable"));
    set_funcion_z_ = reinterpret_cast<PFN_vkCmdSetDepthCompareOp>(pedir("vkCmdSetDepthCompareOp"));
    set_estencil_ = reinterpret_cast<PFN_vkCmdSetStencilTestEnable>(pedir("vkCmdSetStencilTestEnable"));
    set_estencil_ops_ = reinterpret_cast<PFN_vkCmdSetStencilOp>(pedir("vkCmdSetStencilOp"));
    const uint32_t api = dispositivo_->properties().apiVersion;
    eds12_disponible_ = api >= VK_MAKE_API_VERSION(0, 1, 3, 0) && set_cara_ && set_frente_ && set_topologia_ &&
                        set_reinicio_ && set_sesgo_ && set_prueba_z_ && set_escribe_z_ && set_funcion_z_ &&
                        set_estencil_ && set_estencil_ops_;
    REXLOG_INFO("[nativo] C6 estado dinamico (build 184): EDS1/EDS2 {} (API del dispositivo {}.{}.{})",
                eds12_disponible_ ? "disponible (nucleo 1.3)" : "NO disponible: la fase 1 no se usa",
                VK_API_VERSION_MAJOR(api), VK_API_VERSION_MINOR(api), VK_API_VERSION_PATCH(api));
#if defined(REX_UI_VULKAN_ESTADO_DINAMICO3)
    set_mezcla_activa_ = reinterpret_cast<PFN_vkCmdSetColorBlendEnableEXT>(pedir("vkCmdSetColorBlendEnableEXT"));
    set_ecuacion_ = reinterpret_cast<PFN_vkCmdSetColorBlendEquationEXT>(pedir("vkCmdSetColorBlendEquationEXT"));
    set_mascara_ = reinterpret_cast<PFN_vkCmdSetColorWriteMaskEXT>(pedir("vkCmdSetColorWriteMaskEXT"));
    const auto& p3 = dispositivo_->properties();
    eds3_disponible_ = dispositivo_->extensions().ext_EXT_extended_dynamic_state3 &&
                       p3.extendedDynamicState3ColorBlendEnable && p3.extendedDynamicState3ColorBlendEquation &&
                       p3.extendedDynamicState3ColorWriteMask && set_mezcla_activa_ && set_ecuacion_ && set_mascara_;
    REXLOG_INFO("[nativo] C6 estado dinamico (build 184): EDS3 (mezcla, ecuacion y mascara de color) {}",
                eds3_disponible_ ? "disponible"
                                 : "NO disponible (el dispositivo no la da o no esta habilitada): la fase 2 no se usa");
#else
    REXLOG_INFO("[nativo] C6 estado dinamico (build 184): EDS3 NO disponible: este SDK no habilita "
                "VK_EXT_extended_dynamic_state3 (falta ui_vulkan_estado_dinamico3.patch); la fase 2 no se usa");
#endif
  }

  void InformeEstadoDinamico() {
    const auto ahora = std::chrono::steady_clock::now();
    if (ahora - eds_informe_ < std::chrono::seconds(20)) {
      return;
    }
    const bool primera = eds_informe_ == std::chrono::steady_clock::time_point{};
    eds_informe_ = ahora;
    const std::array<uint64_t, kEdsN> n = eds_llamadas_;
    eds_llamadas_.fill(0);
    const uint64_t dibujos = eds_dibujos_ - eds_dibujos_previos_;
    const uint64_t repetidos = eds_repetidos_ - eds_repetidos_previos_;
    const uint64_t fotogramas = fotograma_ - eds_fotogramas_previos_;
    eds_dibujos_previos_ = eds_dibujos_;
    eds_repetidos_previos_ = eds_repetidos_;
    eds_fotogramas_previos_ = fotograma_;
    if (primera || !dibujos) {
      return;
    }
    uint64_t llamadas = 0;
    for (size_t k = 0; k < kEdsN; ++k) {
      llamadas += k == kEdsTodo ? 0 : n[k];
    }
    NFSMW_INFORME_ANILLO(
        "[nativo] C6 estado dinamico (build 184): {}; {} dibujos en 20 s ({:.0f} por fotograma; {} repiten la clave "
        "del anterior) y {} vkCmdSet* ({:.3f} por dibujo; {} veces todo: bufer nuevo, cielo o pase que olvida el "
        "pipeline) | cara {}, frente {}, topologia {}, reinicio {}, sesgo {}, prueba Z {}, escritura Z {}, funcion Z "
        "{}, estencil {}, operaciones de estencil {} | mezcla {}, ecuacion {}, mascaras {} | pipelines creados: {} de "
        "siempre, {} EDS1/EDS2, {} EDS3, {} con los dos | guardia: {} comprobados ({})",
        eds_apagado_ ? "APAGADO por la guardia" : NombreModoEds(eds_modo_), dibujos,
        fotogramas ? double(dibujos) / double(fotogramas) : 0.0, repetidos, llamadas,
        double(llamadas) / double(dibujos), n[kEdsTodo], n[kEdsCara], n[kEdsFrente], n[kEdsTopologia],
        n[kEdsReinicio], n[kEdsSesgo], n[kEdsPruebaZ], n[kEdsEscribeZ], n[kEdsFuncionZ], n[kEdsEstencil],
        n[kEdsEstencilOps], n[kEdsMezclaActiva], n[kEdsEcuacion], n[kEdsMascara], pipelines_por_modo_[0],
        pipelines_por_modo_[kEds12], pipelines_por_modo_[kEds3], pipelines_por_modo_[kEds12 | kEds3],
        eds_comprobados_, eds_comprobados_ >= kEdsAComprobar ? "guardia superada" : "comprobando");
  }

  VkBlendOp OperacionMezcla(uint32_t op) {
    switch (op) {
      case 1:
        return VK_BLEND_OP_SUBTRACT;
      case 2:
        return VK_BLEND_OP_MIN;
      case 3:
        return VK_BLEND_OP_MAX;
      case 4:
        Avisar(52, "mezcla con resta inversa: se usa resta");
        return VK_BLEND_OP_SUBTRACT;
      default:
        return VK_BLEND_OP_ADD;
    }
  }

  VkPipeline PipelineDe(const ClavePipeline& clave, const EntradaVertices& entrada,
                        const PeticionDibujo& p) {
    if (ultima_clave_valida_ && std::memcmp(&ultima_clave_, &clave, sizeof(clave)) == 0) {
      return ultima_pipeline_;
    }
    const uint64_t huella = XXH3_64bits(&clave, sizeof(clave));
    CasillaPipeline& casilla = casillas_pipeline_[huella & (kCasillasPipeline - 1)];
    if (pipelines_directa_ && casilla.pipeline != VK_NULL_HANDLE &&
        std::memcmp(&casilla.clave, &clave, sizeof(clave)) == 0) {
      const uint64_t n = ++pipelines_directa_aciertos_;
      if (!(n <= kPipelinesAComprobar || (n & 4095) == 0) ||
          ComprobarCasillaPipeline(huella, clave, casilla.pipeline, n)) {
        ultima_clave_ = clave;
        ultima_pipeline_ = casilla.pipeline;
        ultima_clave_valida_ = true;
        return casilla.pipeline;
      }
    }
    if (pipelines_directa_) {
      ++pipelines_directa_fallos_;
    }
    if (const auto it = pipelines_.find(huella); it != pipelines_.end()) {
      if (std::memcmp(&it->second.first, &clave, sizeof(clave)) == 0) {
        ultima_clave_ = clave;
        ultima_pipeline_ = it->second.second;
        ultima_clave_valida_ = true;
        if (pipelines_directa_) {
          casilla.clave = clave;
          casilla.pipeline = it->second.second;
        }
        return it->second.second;
      }
      Avisar(50, "colision de huellas de pipeline");
      return VK_NULL_HANDLE;
    }
    const VkShaderModule vs = ModuloDe(*p.vs);
    VkShaderModule ps = VK_NULL_HANDLE;
    if (clave.ps && (clave.especializacion & kSpecResplandorNatural)) {
      ps = ModuloVariante(1, kSpirvResplandorEnergia, sizeof(kSpirvResplandorEnergia));
    } else if (clave.ps && (clave.especializacion & kSpecResplandorSuave)) {
      ps = ModuloVariante(2, kSpirvResplandorSuave, sizeof(kSpirvResplandorSuave));
    } else if (clave.ps && (clave.especializacion & kSpecSoloAlfa)) {
      ps = ModuloSoloAlfa(*p.ps);
    } else if (clave.ps && (clave.especializacion & kSpecZTemprana)) {
      ps = ModuloZTemprana(*p.ps);
    } else if (clave.ps) {
      ps = ModuloDe(*p.ps);
    }
    if (vs == VK_NULL_HANDLE || (clave.ps && ps == VK_NULL_HANDLE)) {
      Rechazar(51, "no se pudo crear un modulo de shader");
      return VK_NULL_HANDLE;
    }
    uint32_t n_colores = 0;
    VkPipeline pipeline = VK_NULL_HANDLE;
    const auto inicio_creacion = std::chrono::steady_clock::now();
    if (CrearPipelineVulkan(clave, entrada, vs, ps, pase_rp_, true, pipeline, n_colores) != VK_SUCCESS) {
      Rechazar(53, "no se pudo crear un pipeline");
      pipeline = VK_NULL_HANDLE;
    } else {
      ++pipelines_sin_guardar_;
    }
    const uint64_t ns_creacion = uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                              std::chrono::steady_clock::now() - inicio_creacion)
                                              .count());
    ns_pipelines_ += ns_creacion;
    AnotarPipelineCreado(clave, entrada, p, pipeline, ns_creacion);
    pipelines_.emplace(huella, std::make_pair(clave, pipeline));
    ++pipelines_por_modo_[clave.relleno2 & 3];
    if (pipelines_directa_ && pipeline != VK_NULL_HANDLE) {
      casilla.clave = clave;
      casilla.pipeline = pipeline;
    }
    if (pipelines_.size() <= 64) {
      REXLOG_INFO("[nativo] C6: pipeline {} (VS n{} PS n{}, topologia {}, {} colores, "
                  "profundidad {:08X}, mezcla {:08X}, especializacion {})",
                  pipelines_.size(), p.vs->numero, clave.ps ? int(p.ps->numero) : -1,
                  clave.topologia, n_colores,
                  clave.profundidad, clave.mezcla[0], clave.especializacion);
    }
    return pipeline;
  }

  VkResult CrearPipelineVulkan(const ClavePipeline& clave, const EntradaVertices& entrada, VkShaderModule vs,
                               VkShaderModule ps, VkRenderPass pase, bool avisar, VkPipeline& pipeline,
                               uint32_t& n_colores_salida) {
    const VkSpecializationMapEntry mapa{0, 0, sizeof(uint32_t)};
    const VkSpecializationInfo especializacion{1, &mapa, sizeof(uint32_t), &clave.especializacion};
    VkPipelineShaderStageCreateInfo etapas[2]{};
    for (auto& etapa : etapas) {
      etapa.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
      etapa.pName = "main";
      etapa.pSpecializationInfo = &especializacion;
    }
    etapas[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    etapas[0].module = vs;
    etapas[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    etapas[1].module = ps;

    std::vector<VkVertexInputBindingDescription> enlaces;
    for (uint32_t i = 0; i < entrada.enlaces.size(); ++i) {
      enlaces.push_back({i, entrada.enlaces[i].zancada, VK_VERTEX_INPUT_RATE_VERTEX});
    }
    std::vector<VkVertexInputAttributeDescription> atributos;
    for (const AtributoVertices& a : entrada.atributos) {
      atributos.push_back({a.ubicacion, a.enlace, a.formato, a.offset});
    }
    VkPipelineVertexInputStateCreateInfo vertices{};
    vertices.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
    vertices.vertexBindingDescriptionCount = uint32_t(enlaces.size());
    vertices.pVertexBindingDescriptions = enlaces.data();
    vertices.vertexAttributeDescriptionCount = uint32_t(atributos.size());
    vertices.pVertexAttributeDescriptions = atributos.data();

    EstadoFijoPipeline fijo;
    RellenarEstadoFijo(clave, fijo, avisar);
    const VkPipelineInputAssemblyStateCreateInfo& ensamblado = fijo.ensamblado;
    const VkPipelineViewportStateCreateInfo& vista = fijo.vista;
    const VkPipelineRasterizationStateCreateInfo& rasterizado = fijo.rasterizado;
    const VkPipelineMultisampleStateCreateInfo& muestreo = fijo.muestreo;
    const VkPipelineDepthStencilStateCreateInfo& profundidad = fijo.profundidad;
    const VkPipelineColorBlendStateCreateInfo& mezcla = fijo.mezcla;
    const uint32_t n_colores = fijo.n_colores;

    VkDynamicState dinamicos[24] = {
        VK_DYNAMIC_STATE_VIEWPORT,          VK_DYNAMIC_STATE_SCISSOR,
        VK_DYNAMIC_STATE_BLEND_CONSTANTS,   VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK,
        VK_DYNAMIC_STATE_STENCIL_WRITE_MASK, VK_DYNAMIC_STATE_STENCIL_REFERENCE,
        VK_DYNAMIC_STATE_DEPTH_BIAS};
    uint32_t n_dinamicos = 7;
    if (clave.relleno2 & kEds12) {
      for (const VkDynamicState estado : kDinamicosEds12) {
        dinamicos[n_dinamicos++] = estado;
      }
    }
    if (clave.relleno2 & kEds3) {
      for (const VkDynamicState estado : kDinamicosEds3) {
        dinamicos[n_dinamicos++] = estado;
      }
    }
    VkPipelineDynamicStateCreateInfo dinamico{};
    dinamico.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
    dinamico.dynamicStateCount = n_dinamicos;
    dinamico.pDynamicStates = dinamicos;

    VkGraphicsPipelineCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
    info.stageCount = clave.ps ? 2 : 1;
    info.pStages = etapas;
    info.pVertexInputState = &vertices;
    info.pInputAssemblyState = &ensamblado;
    info.pViewportState = &vista;
    info.pRasterizationState = &rasterizado;
    info.pMultisampleState = &muestreo;
    info.pDepthStencilState = &profundidad;
    info.pColorBlendState = &mezcla;
    info.pDynamicState = &dinamico;
    info.layout = layout_pipeline_;
    info.renderPass = pase;
    info.basePipelineIndex = -1;
    n_colores_salida = n_colores;
    pipeline = VK_NULL_HANDLE;
    return dfn_.vkCreateGraphicsPipelines(device_, cache_pipelines_, 1, &info, nullptr, &pipeline);
  }

  enum : uint8_t { kListaPendiente = 0, kListaPrecalentado = 1, kListaSinShader = 2, kListaFallido = 3,
                   kListaOtroModo = 4 };
  static constexpr uint64_t kNsCompilado = 5000000;
  static constexpr uint64_t kNsLento = 20000000;

  void CargarListaPipelines() {
    const std::filesystem::path ruta = RutaFicheroPipelines();
    std::vector<uint8_t> datos = std::move(lista_leida_);
    lista_leida_ = {};
    if (datos.size() < kCabeceraLista ||
        datos.size() > kCabeceraLista + kMaxRegistrosLista * sizeof(RegistroPipeline)) {
      datos.clear();
    }
    const char* motivo = nullptr;
    uint32_t cabecera[4] = {};
    if (datos.empty()) {
      motivo = "no hay lista: se empieza en esta sesion";
    } else {
      std::memcpy(cabecera, datos.data(), sizeof(cabecera));
      if (cabecera[0] != kMagiaListaPipelines || cabecera[1] != kVersionListaPipelines ||
          cabecera[2] != sizeof(RegistroPipeline) ||
          datos.size() != kCabeceraLista + size_t(cabecera[3]) * sizeof(RegistroPipeline)) {
        motivo = "lista de otra version o danada: se empieza de cero";
      }
    }
    if (!motivo) {
      lista_archivo_.reserve(cabecera[3]);
      for (uint32_t i = 0; i < cabecera[3]; ++i) {
        RegistroPipeline r;
        std::memcpy(&r, datos.data() + kCabeceraLista + size_t(i) * sizeof(RegistroPipeline), sizeof(r));
        if (r.n_atributos > RegistroPipeline::kMaxAtributos || r.n_enlaces > RegistroPipeline::kMaxEnlaces) {
          continue;
        }
        if (indice_lista_.emplace(XXH3_64bits(&r.clave, sizeof(r.clave)), lista_archivo_.size()).second) {
          lista_archivo_.push_back(r);
        }
      }
      escrito_lista_ = std::move(datos);
    }
    estado_lista_.assign(lista_archivo_.size(), kListaPendiente);
    REXLOG_INFO("[nativo] C6 precalentado (build 186): {} pipelines en la lista de {}{}{}", lista_archivo_.size(),
                ruta.string(), motivo ? ": " : "", motivo ? motivo : "");
  }

  std::vector<uint8_t> SerializarListaPipelines() const {
    const size_t hasta = precalentado_hasta_.load(std::memory_order_acquire);
    std::vector<const RegistroPipeline*> registros;
    registros.reserve(lista_archivo_.size() + lista_sesion_.size());
    for (size_t i = 0; i < lista_archivo_.size(); ++i) {
      if (i < hasta && estado_lista_[i] == kListaSinShader) {
        continue;
      }
      registros.push_back(&lista_archivo_[i]);
    }
    for (const RegistroPipeline& r : lista_sesion_) {
      registros.push_back(&r);
    }
    if (registros.size() > kMaxRegistrosLista) {
      registros.erase(registros.begin(), registros.begin() + std::ptrdiff_t(registros.size() - kMaxRegistrosLista));
    }
    std::vector<uint8_t> datos(kCabeceraLista + registros.size() * sizeof(RegistroPipeline));
    const uint32_t cabecera[4] = {kMagiaListaPipelines, kVersionListaPipelines, uint32_t(sizeof(RegistroPipeline)),
                                  uint32_t(registros.size())};
    std::memcpy(datos.data(), cabecera, sizeof(cabecera));
    for (size_t i = 0; i < registros.size(); ++i) {
      std::memcpy(datos.data() + kCabeceraLista + i * sizeof(RegistroPipeline), registros[i], sizeof(RegistroPipeline));
    }
    return datos;
  }

  void AnotarPipelineCreado(const ClavePipeline& clave, const EntradaVertices& entrada, const PeticionDibujo& p,
                            VkPipeline pipeline, uint64_t ns) {
    const uint64_t huella = XXH3_64bits(&clave, sizeof(clave));
    if (const auto it = indice_lista_.find(huella); it != indice_lista_.end()) {
      const size_t j = it->second;
      if (j < lista_archivo_.size() && j < precalentado_hasta_.load(std::memory_order_acquire) &&
          estado_lista_[j] == kListaPrecalentado) {
        ++anillo_precalentados_;
        ns_anillo_precalentados_ += ns;
        if (ns >= kNsLento) {
          ++anillo_precalentados_lentos_;
        }
      } else {
        ++anillo_de_lista_;
        ns_anillo_de_lista_ += ns;
      }
      return;
    }
    ++anillo_nuevos_;
    ns_anillo_nuevos_ += ns;
    if (pipeline == VK_NULL_HANDLE || !p.vs || !p.vs->shader || (clave.ps && (!p.ps || !p.ps->shader)) ||
        entrada.atributos.size() > RegistroPipeline::kMaxAtributos ||
        entrada.enlaces.size() > RegistroPipeline::kMaxEnlaces ||
        lista_archivo_.size() + lista_sesion_.size() >= kMaxRegistrosLista) {
      return;
    }
    RegistroPipeline r;
    r.clave = clave;
    r.huella_vs = p.vs->shader->huella;
    r.huella_ps = clave.ps ? p.ps->shader->huella : 0;
    r.n_atributos = uint32_t(entrada.atributos.size());
    for (uint32_t k = 0; k < r.n_atributos; ++k) {
      const AtributoVertices& a = entrada.atributos[k];
      r.atributos[k] = {a.ubicacion, a.enlace, uint32_t(a.formato), a.offset};
    }
    r.n_enlaces = uint32_t(entrada.enlaces.size());
    for (uint32_t k = 0; k < r.n_enlaces; ++k) {
      r.zancadas[k] = entrada.enlaces[k].zancada;
    }
    indice_lista_.emplace(huella, SIZE_MAX);
    lista_sesion_.push_back(r);
    ++lista_sin_guardar_;
    ++anillo_a_lista_;
  }

  void IntentarPrecalentar() {
    if (precalentado_decidido_) {
      return;
    }
    if (lista_archivo_.empty() || cache_pipelines_ == VK_NULL_HANDLE ||
        !REXCVAR_GET(nfsmw_nativo_pipelines_precalentar)) {
      precalentado_decidido_ = true;
      if (!lista_archivo_.empty()) {
        REXLOG_INFO("[nativo] C6 precalentado (build 186): no se precalienta ({})",
                    cache_pipelines_ == VK_NULL_HANDLE ? "sin cache de pipelines"
                                                       : "nfsmw_nativo_pipelines_precalentar = false");
      }
      return;
    }
    const ShadersNativos* biblioteca = BibliotecaActiva();
    if (!biblioteca || !biblioteca->cargada() || layout_pipeline_ == VK_NULL_HANDLE) {
      return;
    }
    precalentado_decidido_ = true;
    biblioteca_precalentado_ = biblioteca;
    precalentado_eds_ = eds_modo_;
    precalentado_inicio_ = std::chrono::steady_clock::now();
    try {
      precalentado_hilo_ = std::thread([this] { BuclePrecalentado(); });
      REXLOG_INFO("[nativo] C6 precalentado (build 186): hilo creado para {} pipelines de la lista",
                  lista_archivo_.size());
    } catch (const std::system_error& error) {
      REXLOG_WARN("[nativo] C6 precalentado (build 186): no se pudo crear el hilo ({}); sin precalentar", error.what());
    }
  }

  void BuclePrecalentado() {
    rex::thread::set_current_thread_name("NFSMW precalentado de pipelines");
    int32_t prioridad = -1;
#if REX_PLATFORM_SWITCH
    for (const int32_t candidata : {0x3F, 0x3E, 0x3D, 0x3C, 0x3B}) {
      if (RexSwitchSetCurrentThreadPriorityOk(int(candidata))) {
        prioridad = candidata;
        break;
      }
    }
    if (prioridad < 0) {
      REXLOG_WARN("[nativo] C6 precalentado (build 186): el sistema no acepta ninguna prioridad de 0x3B a 0x3F: sin "
                  "precalentar");
      precalentado_terminado_.store(true, std::memory_order_release);
      return;
    }
#endif
    precalentado_prioridad_.store(prioridad, std::memory_order_relaxed);
    const ShadersNativos& biblioteca = *biblioteca_precalentado_;
    std::unordered_map<uint64_t, VkShaderModule> modulos;
    std::unordered_map<uint64_t, VkRenderPass> pases;
    const auto crear = [&](const uint32_t* spirv, size_t bytes) {
      VkShaderModuleCreateInfo info{};
      info.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
      info.codeSize = bytes;
      info.pCode = spirv;
      VkShaderModule modulo = VK_NULL_HANDLE;
      if (dfn_.vkCreateShaderModule(device_, &info, nullptr, &modulo) != VK_SUCCESS) {
        modulo = VK_NULL_HANDLE;
      }
      return modulo;
    };
    const auto normal = [&](const EntradaShader& e) {
      auto it = modulos.find(e.numero);
      if (it == modulos.end()) {
        it = modulos.emplace(e.numero, crear(e.shader->spirv.data(), e.shader->spirv.size() * sizeof(uint32_t))).first;
      }
      return it->second;
    };
    const auto pixel = [&](const ClavePipeline& clave, const EntradaShader& e) {
      const uint32_t spec = clave.especializacion;
      const uint32_t variante = (spec & kSpecResplandorNatural) ? 1
                                : (spec & kSpecResplandorSuave) ? 2
                                : (spec & kSpecSoloAlfa)        ? 3
                                : (spec & kSpecZTemprana)       ? 4
                                                                : 0;
      if (variante == 0) {
        return normal(e);
      }
      const uint64_t clave_modulo = (uint64_t(variante) << 32) | (variante <= 2 ? 0xFFFFFFFFull : uint64_t(e.numero));
      auto it = modulos.find(clave_modulo);
      if (it == modulos.end()) {
        VkShaderModule modulo = VK_NULL_HANDLE;
        if (variante == 1) {
          modulo = crear(kSpirvResplandorEnergia, sizeof(kSpirvResplandorEnergia));
        } else if (variante == 2) {
          modulo = crear(kSpirvResplandorSuave, sizeof(kSpirvResplandorSuave));
        } else if (variante == 3) {
          uint32_t quitadas = 0;
          const std::vector<uint32_t> podado = PodarEscriturasDeColor(e.shader->spirv, quitadas);
          if (!podado.empty()) {
            modulo = crear(podado.data(), podado.size() * sizeof(uint32_t));
          }
        } else {
          const char* motivo = "";
          const std::vector<uint32_t> parcheado = ConPruebasTempranas(e.shader->spirv, motivo);
          if (!parcheado.empty()) {
            modulo = crear(parcheado.data(), parcheado.size() * sizeof(uint32_t));
          }
        }
        it = modulos.emplace(clave_modulo, modulo).first;
      }
      if (it->second != VK_NULL_HANDLE || variante <= 2) {
        return it->second;
      }
      return normal(e);
    };
    uint32_t hechos = 0, compilados = 0, sin_shader = 0, otro_modo = 0, fallidos = 0;
    uint64_t ns_compilados = 0;
    const size_t n = lista_archivo_.size();
    for (size_t i = 0; i < n; ++i) {
      if (precalentado_parar_.load(std::memory_order_relaxed)) {
        break;
      }
      const RegistroPipeline& r = lista_archivo_[i];
      uint8_t estado = kListaFallido;
      const EntradaShader* vs = r.clave.vs ? biblioteca.PorNumero(r.clave.vs - 1) : nullptr;
      const EntradaShader* ps = r.clave.ps ? biblioteca.PorNumero(r.clave.ps - 1) : nullptr;
      if (!vs || !vs->vertices || !vs->shader || vs->shader->huella != r.huella_vs ||
          (r.clave.ps && (!ps || ps->vertices || !ps->shader || ps->shader->huella != r.huella_ps))) {
        estado = kListaSinShader;
        ++sin_shader;
      } else if (r.clave.relleno2 != precalentado_eds_) {
        estado = kListaOtroModo;
        ++otro_modo;
      } else {
        const VkShaderModule modulo_vs = normal(*vs);
        const VkShaderModule modulo_ps = r.clave.ps ? pixel(r.clave, *ps) : VK_NULL_HANDLE;
        const uint64_t clave_pase = XXH3_64bits(r.clave.formatos, sizeof(r.clave.formatos));
        auto it_pase = pases.find(clave_pase);
        if (it_pase == pases.end()) {
          it_pase = pases.emplace(clave_pase, CrearPase(r.clave.formatos, kCargaLeer)).first;
        }
        EntradaVertices entrada;
        for (uint32_t k = 0; k < r.n_atributos; ++k) {
          const AtributoRegistro& a = r.atributos[k];
          entrada.atributos.push_back({a.ubicacion, a.enlace, VkFormat(a.formato), a.offset});
        }
        for (uint32_t k = 0; k < r.n_enlaces; ++k) {
          entrada.enlaces.push_back({0, r.zancadas[k]});
        }
        if (modulo_vs != VK_NULL_HANDLE && (!r.clave.ps || modulo_ps != VK_NULL_HANDLE) &&
            it_pase->second != VK_NULL_HANDLE) {
          VkPipeline pipeline = VK_NULL_HANDLE;
          uint32_t n_colores = 0;
          const auto t0 = std::chrono::steady_clock::now();
          const VkResult resultado =
              CrearPipelineVulkan(r.clave, entrada, modulo_vs, modulo_ps, it_pase->second, false, pipeline, n_colores);
          const uint64_t ns = uint64_t(
              std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count());
          if (resultado == VK_SUCCESS && pipeline != VK_NULL_HANDLE) {
            dfn_.vkDestroyPipeline(device_, pipeline, nullptr);
            estado = kListaPrecalentado;
            ++hechos;
            if (ns >= kNsCompilado) {
              ++compilados;
              ns_compilados += ns;
            }
          } else {
            ++fallidos;
          }
        } else {
          ++fallidos;
        }
      }
      estado_lista_[i] = estado;
      precalentado_hechos_.store(hechos, std::memory_order_relaxed);
      precalentado_compilados_.store(compilados, std::memory_order_relaxed);
      precalentado_ns_compilados_.store(ns_compilados, std::memory_order_relaxed);
      precalentado_sin_shader_.store(sin_shader, std::memory_order_relaxed);
      precalentado_otro_modo_.store(otro_modo, std::memory_order_relaxed);
      precalentado_fallidos_.store(fallidos, std::memory_order_relaxed);
      precalentado_hasta_.store(i + 1, std::memory_order_release);
    }
    for (const auto& [clave, modulo] : modulos) {
      if (modulo != VK_NULL_HANDLE) {
        dfn_.vkDestroyShaderModule(device_, modulo, nullptr);
      }
    }
    for (const auto& [clave, pase] : pases) {
      if (pase != VK_NULL_HANDLE) {
        dfn_.vkDestroyRenderPass(device_, pase, nullptr);
      }
    }
    const double segundos =
        std::chrono::duration<double>(std::chrono::steady_clock::now() - precalentado_inicio_).count();
    REXLOG_INFO("[nativo] C6 precalentado (build 186): {} en {:.1f} s, prioridad {:#x}: {} de {} pipelines "
                "precalentados, {} compilados de verdad ({:.0f} ms, {:.1f} ms cada uno; el resto ya estaba en la cache), "
                "{} saltados porque la biblioteca ya no tiene sus shaders, {} de otro modo de estado dinamico y {} "
                "fallidos",
                precalentado_parar_.load(std::memory_order_relaxed) ? "parado" : "terminado", segundos, prioridad,
                hechos, n, compilados, double(ns_compilados) / 1e6,
                compilados ? double(ns_compilados) / 1e6 / double(compilados) : 0.0, sin_shader, otro_modo, fallidos);
    precalentado_terminado_.store(true, std::memory_order_release);
  }

  void InformePrecalentado(std::chrono::steady_clock::time_point ahora) {
    if (ahora - precalentado_informe_ < std::chrono::seconds(10)) {
      return;
    }
    precalentado_informe_ = ahora;
    if (!precalentado_diferencia_ && anillo_precalentados_ >= 8 &&
        anillo_precalentados_lentos_ * 2 >= anillo_precalentados_) {
      precalentado_diferencia_ = true;
      precalentado_parar_.store(true, std::memory_order_relaxed);
      REXLOG_ERROR("[nativo] C6 precalentado (build 186): DIFERENCIA: de {} pipelines que el anillo pidio ya "
                   "precalentados, {} tardaron como uno compilado (20 ms o mas): lo que precalienta el hilo no es lo "
                   "que pide el anillo. Se para el hilo; no cambia nada mas",
                   anillo_precalentados_, anillo_precalentados_lentos_);
    }
    const size_t hasta = precalentado_hasta_.load(std::memory_order_acquire);
    const bool terminado = precalentado_terminado_.load(std::memory_order_acquire);
    const uint64_t cambios = uint64_t(hasta) + anillo_precalentados_ + anillo_de_lista_ + anillo_nuevos_ +
                             (terminado ? 1 : 0) + (precalentado_decidido_ ? 1 : 0);
    if (cambios == precalentado_cambios_previos_) {
      return;
    }
    precalentado_cambios_previos_ = cambios;
    const auto media = [](uint64_t ns, uint64_t k) { return k ? double(ns) / double(k) / 1e6 : 0.0; };
    const uint32_t compilados = precalentado_compilados_.load(std::memory_order_relaxed);
    NFSMW_INFORME_ANILLO(
        "[nativo] C6 precalentado de pipelines (build 186): lista de {}; hilo {} (prioridad {:#x}): {} recorridos, {} "
        "precalentados, {} compilados de verdad ({:.0f} ms), {} sin sus shaders, {} de otro modo, {} fallidos | el "
        "anillo creo {} de la lista ya precalentados ({:.1f} ms de media, {} lentos), {} de la lista sin precalentar "
        "({:.1f} ms de media) y {} nuevos ({:.1f} ms de media; {} a la lista)",
        lista_archivo_.size(),
        !precalentado_hilo_.joinable() ? (precalentado_decidido_ ? "sin lanzar" : "esperando a la biblioteca")
        : terminado                    ? (precalentado_parar_.load(std::memory_order_relaxed) ? "parado" : "terminado")
                                       : "en marcha",
        uint32_t(precalentado_prioridad_.load(std::memory_order_relaxed)), hasta,
        precalentado_hechos_.load(std::memory_order_relaxed), compilados,
        double(precalentado_ns_compilados_.load(std::memory_order_relaxed)) / 1e6,
        precalentado_sin_shader_.load(std::memory_order_relaxed), precalentado_otro_modo_.load(std::memory_order_relaxed),
        precalentado_fallidos_.load(std::memory_order_relaxed), anillo_precalentados_,
        media(ns_anillo_precalentados_, anillo_precalentados_), anillo_precalentados_lentos_, anillo_de_lista_,
        media(ns_anillo_de_lista_, anillo_de_lista_), anillo_nuevos_, media(ns_anillo_nuevos_, anillo_nuevos_),
        anillo_a_lista_);
  }

  void PararPrecalentado() {
    precalentado_parar_.store(true, std::memory_order_relaxed);
    if (precalentado_hilo_.joinable()) {
      precalentado_hilo_.join();
    }
  }

  void DestruirImagen(ImagenNativa& imagen) {
    if (imagen.vista != VK_NULL_HANDLE) dfn_.vkDestroyImageView(device_, imagen.vista, nullptr);
    if (imagen.imagen != VK_NULL_HANDLE) dfn_.vkDestroyImage(device_, imagen.imagen, nullptr);
    if (imagen.pool_bloque != 0xFFFFFFFFu) pool_texturas_.Liberar(imagen.pool_bloque);
    if (imagen.memoria != VK_NULL_HANDLE) dfn_.vkFreeMemory(device_, imagen.memoria, nullptr);
    imagen = ImagenNativa{};
  }

  struct Monton {
    uint32_t capacidad = 0;
    uint32_t siguiente = 1;
    std::vector<uint32_t> libres;
  };

  const VulkanDevice* dispositivo_;
  const VulkanDevice::Functions& dfn_;
  VkDevice device_;
  rex::memory::Memory* memoria_;
  ContextoDestinos* contexto_;
  FnDireccionBufer direccion_bufer_ = nullptr;
  FnCopiarImagen copiar_imagen_ = nullptr;

  VkBuffer subida_ = VK_NULL_HANDLE;
  VkDeviceMemory subida_memoria_ = VK_NULL_HANDLE;
  uint32_t subida_tipo_ = UINT32_MAX;
  VkDeviceSize subida_tamano_real_ = 0;
  uint8_t* subida_datos_ = nullptr;
  VkDeviceAddress subida_direccion_ = 0;
  VkDeviceSize subida_usado_ = 0;
  bool subida_coherente_ = false;
  uint64_t epoca_subida_ = 0;
  uint64_t fotograma_ = 0;
  static constexpr uint32_t kNivelesAComprobar = 200;
  static constexpr uint32_t kComprobarUnaDeCada = 64;
  uint64_t niveles_vistos_ = 0;
  uint64_t ordenes_vistos_ = 0;
  int mosaico_rapido_ = -1;
  uint32_t niveles_comprobados_ = 0;
  uint32_t ordenes_comprobados_ = 0;
  std::vector<uint8_t> comprobacion_mosaico_;
  static constexpr uint32_t kAplazamientoMax = 8;
  int32_t presupuesto_huellas_ = -1;
  uint64_t fotograma_huellas_ = UINT64_MAX;
  uint64_t bytes_huella_fotograma_ = 0;
  static constexpr uint64_t kMuestrasAComprobar = 3000;
  int32_t muestreo_huellas_ = -1;
  uint64_t muestras_comprobadas_ = 0;
  uint64_t muestras_con_las_dos_ = 0;
  uint64_t muestras_aciertos_ = 0;
  uint64_t muestras_distintas_ = 0;
  uint64_t bytes_muestra_ = 0;
  uint64_t bytes_ahorrados_muestra_ = 0;
  std::chrono::steady_clock::time_point informe_muestreo_{};
  const bool copias_activas_ = REXCVAR_GET(nfsmw_nativo_subidas_hilo);
  std::array<TrabajoCopia, 8192> copias_{};
  std::atomic<size_t> copias_escritas_{0};
  std::atomic<size_t> copias_hechas_{0};
  bool copias_durmiendo_ = false;
  bool copias_esperando_ = false;
  std::mutex copias_mutex_;
  std::condition_variable copias_cv_;
  std::condition_variable copias_hechas_cv_;
  bool copias_parar_ = false;
  std::thread copias_hilo_;
  uint64_t copias_en_linea_ = 0;
  uint64_t esperas_copias_ = 0;
  uint64_t ns_esperando_copias_ = 0;
  std::atomic<size_t> copias_progreso_{0};
  std::thread::id copias_productor_;
  bool copias_otro_hilo_avisado_ = false;
  const bool copias_ayuda_pedida_ = REXCVAR_GET(nfsmw_nativo_subidas_ayuda);
  int32_t copias_fase_ = 0;
  bool copias_sin_hilo_ = false;
  std::atomic<size_t> copias_tomadas_{0};
  std::mutex copias_trozo_mutex_;
  std::array<std::atomic<uint32_t>, 8192> copias_marcas_{};
  std::atomic<uint64_t> copias_hilo_n_{0};
  std::atomic<uint64_t> copias_hilo_bytes_{0};
  size_t copias_verificadas_ = 0;
  uint64_t copias_comprobadas_ = 0;
  uint64_t copias_esperas_mirando_ = 0;
  uint64_t copias_ayudadas_ = 0;
  uint64_t copias_bytes_ayudados_ = 0;
  uint64_t copias_ns_ayudando_ = 0;
  uint64_t copias_diferencias_ = 0;
  struct InformeCopiasCifras {
    uint64_t encoladas = 0, bytes_encolados = 0, en_linea = 0, bytes_en_linea = 0;
    uint64_t ayudadas = 0, bytes_ayudados = 0, ns_ayudando = 0, esperas_con_ayuda = 0;
    uint64_t esperas = 0, sin_tomar = 0, esperas_trozo = 0, ns_trozo = 0, ns_trozo_peor = 0;
    uint64_t esperas_enteras = 0, ns_espera = 0, ns_espera_peor = 0, comprobadas = 0;
  };
  InformeCopiasCifras copias_inf_{};
  std::chrono::steady_clock::time_point copias_informe_{};
  uint64_t copias_hilo_n_previo_ = 0;
  uint64_t copias_hilo_bytes_previo_ = 0;
  struct BuferSubida {
    VkBuffer bufer = VK_NULL_HANDLE;
    VkDeviceMemory memoria = VK_NULL_HANDLE;
    VkDeviceSize tamano_real = 0;
    uint8_t* datos = nullptr;
    VkDeviceAddress direccion = 0;
  };
  std::array<BuferSubida, kRanurasDeTrabajo> subidas_{};
  std::array<BuferSubida, kRanurasDeTrabajo> compartidas_bufs_{};
  bool compartidas_aparte_ = false;
  bool compartidas_coherente_ = true;
  uint32_t compartidas_tipo_ = 0;
  uint8_t* compartidas_datos_ = nullptr;
  VkDeviceMemory compartidas_memoria_ = VK_NULL_HANDLE;
  VkDeviceSize compartidas_tamano_real_ = 0;
  VkDeviceSize compartidas_usado_ = 0;
  uint64_t compartidas_bytes_publicados_ = 0;

  std::array<VkDescriptorSetLayout, 4> layouts_{};
  VkDescriptorPool pool_ = VK_NULL_HANDLE;
  std::array<VkDescriptorSet, 4> sets_{};
  VkPipelineLayout layout_pipeline_ = VK_NULL_HANDLE;
  bool usar_ubo_ = false;
  VkDeviceSize alineacion_ubo_ = 256;
  VkDescriptorSetLayout layout_ubo_ = VK_NULL_HANDLE;
  VkDescriptorPool pool_ubo_ = VK_NULL_HANDLE;
  std::array<VkDescriptorSet, kRanurasDeTrabajo> sets_ubo_{};
  uint32_t ranura_actual_ = 0;
  bool ubo_enlazado_ = false;
  uint32_t ranura_ubo_enlazada_ = UINT32_MAX;
  std::array<uint32_t, 3> offsets_ubo_enlazados_{};
  std::array<uint64_t, 8> set4_cambios_{};
  uint64_t set4_primeros_ = 0;
  uint64_t set4_dibujos_ = 0;
  std::array<uint64_t, 3> resubidas_vs_{};
  std::array<uint64_t, 3> resubidas_ps_{};
  std::chrono::steady_clock::time_point set4_informe_{};
  std::chrono::steady_clock::time_point set4_inicio_alternancia_ = std::chrono::steady_clock::now();
  bool set4_pedido_ = true;
  bool set4_pedido_anotado_ = false;
#if REX_PLATFORM_SWITCH
  bool set4_diferencia_avisada_ = false;
  uint64_t set4_nvk_previo_[9] = {};
#endif
  bool nvk_precarga_app_ = false;
  bool nvk_dibujo_anotado_ = false;
  bool nvk_mejoras_pedidas_ = true;
  bool nvk_apagado_avisado_[5] = {};
  std::chrono::steady_clock::time_point nvk_dibujo_inicio_ = std::chrono::steady_clock::now();
  std::chrono::steady_clock::time_point nvk_informe_{};
  uint64_t nvk_partes_previas_[16][2] = {};
  uint64_t nvk_cuentas_previas_[13] = {};
  uint64_t nvk_mejoras_previas_[5][4] = {};
  int32_t alternar_ubo_s_ = 0;
  uint64_t envios_ = 0;
  uint64_t envios_ubo_ = 0;
  std::chrono::steady_clock::time_point inicio_ubo_ = std::chrono::steady_clock::now();
  std::array<Monton, 4> montones_{};
  std::array<ImagenNativa, 3> vacias_{};
  VkSampler sampler_vacio_ = VK_NULL_HANDLE;
  bool vacias_preparadas_ = false;

  std::unordered_map<const EntradaShader*, VkShaderModule> modulos_;
  std::array<VkShaderModule, 3> modulos_variantes_{};
  std::array<bool, 3> modulos_variantes_creados_{};
  int resplandor_anotado_ = 0;
  std::unordered_map<uint64_t, std::pair<ClavePipeline, VkPipeline>> pipelines_;
  ClavePipeline ultima_clave_{};
  VkPipeline ultima_pipeline_ = VK_NULL_HANDLE;
  bool ultima_clave_valida_ = false;
  struct CasillaPipeline {
    ClavePipeline clave{};
    VkPipeline pipeline = VK_NULL_HANDLE;
  };
  static constexpr size_t kCasillasPipeline = 256;
  std::array<CasillaPipeline, kCasillasPipeline> casillas_pipeline_{};
  bool pipelines_directa_ = true;
  bool pipelines_directa_apagada_ = false;
  uint64_t pipelines_directa_aciertos_ = 0;
  uint64_t pipelines_directa_fallos_ = 0;
  uint64_t pipelines_directa_comprobadas_ = 0;
  uint64_t pipelines_directa_aciertos_previos_ = 0;
  uint64_t pipelines_directa_fallos_previos_ = 0;
  std::chrono::steady_clock::time_point pipelines_directa_informe_{};
  static constexpr uint64_t kPipelinesAComprobar = 200000;
  enum : uint32_t {
    kCambioEnlaces = 0,
    kCambioTrasPase,
    kCambioPrimero,
    kCambioIdentica,
    kCambioShaders,
    kCambioEntrada,
    kCambioFormatos,
    kCambioSpecAlfa,
    kCambioSpecZTemprana,
    kCambioSpecOtra,
    kCambioSinEfecto,
    kCambioSinEfectoTrasPase,
    kCambioSoloEstado,
    kCambioEstadoTrasPase,
    kCambioEds12,
    kCambioEds12TrasPase,
    kCampoTopologia,
    kCampoClaseTopologia,
    kCampoMezcla,
    kCampoMascaras,
    kCampoZ,
    kCampoEstencil,
    kCampoCara,
    kCampoReinicio,
    kCampoSesgo,
    kCambiosN
  };
  std::array<uint64_t, kCambiosN> cambios_pipeline_{};
  ClavePipeline clave_enlazada_{};
  bool clave_enlazada_valida_ = false;
  bool contar_cambios_pipeline_ = true;
  uint64_t cambios_dibujos_previos_ = 0;
  uint64_t cambios_fotogramas_previos_ = 0;
  std::chrono::steady_clock::time_point cambios_informe_{};
  static constexpr uint64_t kCanonicasAComprobar = 200000;
  bool clave_canonica_ = true;
  bool clave_canonica_apagada_ = false;
  bool canonica_valida_ = false;
  ClavePipeline canonica_cruda_{};
  ClavePipeline canonica_resultado_{};
  uint64_t canonica_cambiadas_ = 0;
  uint64_t canonica_comprobadas_ = 0;
  uint64_t canonica_cambiadas_previas_ = 0;
  uint64_t canonica_pipelines_previos_ = 0;
  std::chrono::steady_clock::time_point canonica_informe_{};
  bool pipeline_entre_pases_ = true;
  bool pipeline_entre_pases_anotado_ = false;
  uint64_t pases_con_pipeline_ = 0;
  uint64_t entre_pases_pases_previos_ = 0;
  uint64_t entre_pases_conservados_previos_ = 0;
  std::chrono::steady_clock::time_point entre_pases_informe_{};
  enum : uint32_t { kEds12 = 1, kEds3 = 2 };
  static constexpr VkDynamicState kDinamicosEds12[10] = {
      VK_DYNAMIC_STATE_CULL_MODE,           VK_DYNAMIC_STATE_FRONT_FACE,
      VK_DYNAMIC_STATE_PRIMITIVE_TOPOLOGY,  VK_DYNAMIC_STATE_PRIMITIVE_RESTART_ENABLE,
      VK_DYNAMIC_STATE_DEPTH_BIAS_ENABLE,   VK_DYNAMIC_STATE_DEPTH_TEST_ENABLE,
      VK_DYNAMIC_STATE_DEPTH_WRITE_ENABLE,  VK_DYNAMIC_STATE_DEPTH_COMPARE_OP,
      VK_DYNAMIC_STATE_STENCIL_TEST_ENABLE, VK_DYNAMIC_STATE_STENCIL_OP};
  static constexpr uint64_t kEdsAComprobar = 200000;
  enum : uint32_t {
    kEdsCara = 0,
    kEdsFrente,
    kEdsTopologia,
    kEdsReinicio,
    kEdsSesgo,
    kEdsPruebaZ,
    kEdsEscribeZ,
    kEdsFuncionZ,
    kEdsEstencil,
    kEdsEstencilOps,
    kEdsMezclaActiva,
    kEdsEcuacion,
    kEdsMascara,
    kEdsTodo,
    kEdsN
  };
  PFN_vkCmdSetCullMode set_cara_ = nullptr;
  PFN_vkCmdSetFrontFace set_frente_ = nullptr;
  PFN_vkCmdSetPrimitiveTopology set_topologia_ = nullptr;
  PFN_vkCmdSetPrimitiveRestartEnable set_reinicio_ = nullptr;
  PFN_vkCmdSetDepthBiasEnable set_sesgo_ = nullptr;
  PFN_vkCmdSetDepthTestEnable set_prueba_z_ = nullptr;
  PFN_vkCmdSetDepthWriteEnable set_escribe_z_ = nullptr;
  PFN_vkCmdSetDepthCompareOp set_funcion_z_ = nullptr;
  PFN_vkCmdSetStencilTestEnable set_estencil_ = nullptr;
  PFN_vkCmdSetStencilOp set_estencil_ops_ = nullptr;
  bool eds12_disponible_ = false;
  bool eds_apagado_ = false;
  bool eds_modo_anotado_ = false;
  uint32_t eds_modo_ = 0;
  bool eds_valido_ = false;
  EstadoEds eds_grabado_{};
  ClavePipeline eds_clave_{};
  uint64_t eds_dibujos_ = 0;
  uint64_t eds_repetidos_ = 0;
  uint64_t eds_comprobables_ = 0;
  uint64_t eds_comprobados_ = 0;
  uint64_t eds_dibujos_previos_ = 0;
  uint64_t eds_repetidos_previos_ = 0;
  uint64_t eds_fotogramas_previos_ = 0;
  std::array<uint64_t, kEdsN> eds_llamadas_{};
  std::array<uint64_t, 4> pipelines_por_modo_{};
  std::chrono::steady_clock::time_point eds_informe_{};
  static constexpr VkDynamicState kDinamicosEds3[3] = {VK_DYNAMIC_STATE_COLOR_BLEND_ENABLE_EXT,
                                                       VK_DYNAMIC_STATE_COLOR_BLEND_EQUATION_EXT,
                                                       VK_DYNAMIC_STATE_COLOR_WRITE_MASK_EXT};
  static constexpr VkBlendFactor kFactoresMezcla[32] = {
      VK_BLEND_FACTOR_ZERO,
      VK_BLEND_FACTOR_ONE,
      VK_BLEND_FACTOR_ZERO,
      VK_BLEND_FACTOR_ZERO,
      VK_BLEND_FACTOR_SRC_COLOR,
      VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR,
      VK_BLEND_FACTOR_SRC_ALPHA,
      VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,
      VK_BLEND_FACTOR_DST_COLOR,
      VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR,
      VK_BLEND_FACTOR_DST_ALPHA,
      VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA,
      VK_BLEND_FACTOR_CONSTANT_COLOR,
      VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR,
      VK_BLEND_FACTOR_CONSTANT_ALPHA,
      VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA,
      VK_BLEND_FACTOR_SRC_ALPHA_SATURATE,
  };
  PFN_vkCmdSetColorBlendEnableEXT set_mezcla_activa_ = nullptr;
  PFN_vkCmdSetColorBlendEquationEXT set_ecuacion_ = nullptr;
  PFN_vkCmdSetColorWriteMaskEXT set_mascara_ = nullptr;
  bool eds3_disponible_ = false;
  std::unordered_map<uint64_t, VkRenderPass> pases_;
  std::unordered_map<uint64_t, VkFramebuffer> framebuffers_;
  std::unordered_map<uint64_t, std::array<VkImageView, 5>> framebuffers_vistas_;
  std::vector<VkFramebuffer> fb_retirados_;
  bool fb_retirar_ = false;
  uint64_t fb_vistas_olvidadas_ = 0;
  uint64_t fb_olvidados_ = 0;
  std::unordered_map<uint64_t, Textura> texturas_;
  std::unordered_multimap<uint64_t, uint64_t> vivas_por_contenido_;
  uint64_t contenidos_distintos_ = 0;
  int32_t diag_reutilizar_ = -1;
  uint64_t reutilizar_nuevas_ = 0;
  uint64_t reutilizar_coinciden_ = 0;
  uint64_t reutilizar_frias_ = 0;
  uint64_t reutilizar_sin_mirar_ = 0;
  uint64_t reutilizar_bytes_nuevas_ = 0;
  uint64_t reutilizar_bytes_coinciden_ = 0;
  uint64_t reutilizar_bytes_frias_ = 0;
  uint32_t reutilizar_detalles_ = 0;
  std::chrono::steady_clock::time_point informe_reutilizar_{};
  std::unordered_map<uint64_t, Vista> vistas_;
  std::unordered_map<VkImage, std::vector<uint64_t>> vistas_por_imagen_;
  std::unordered_map<uint32_t, std::pair<VkSampler, uint32_t>> samplers_;
  uint32_t aniso_vistos_ = 0;
  bool aniso_anotado_ = false;
  uint32_t diag_mip_minimo_ = 0;
  int32_t sombras_sesgo_constante_ = 0;
  int32_t sombras_sesgo_pendiente_ = 0;
  bool sombras_sesgo_anotado_ = false;
  uint32_t mip_max_vistos_ = 0;
  std::array<bool, 1024> sesgos_vistos_{};
  std::vector<Textura*> texturas_a_subir_;
  std::vector<uint8_t> temporal_;
  std::vector<uint32_t, SinInicializar<uint32_t>> indices_;
  std::vector<uint32_t, SinInicializar<uint32_t>> convertidos_;
  std::vector<uint16_t, SinInicializar<uint16_t>> indices16_;
  int32_t indices_neon_ = -1;
  uint64_t indices_neon_dibujos_ = 0;
  uint64_t indices_neon_comprobados_ = 0;
  std::vector<uint16_t, SinInicializar<uint16_t>> indices_neon_prueba_;
  bool estado_grabado_ = false;
  uint64_t push_grabado_[3] = {};
  VkViewport viewport_grabado_{};
  VkRect2D tijera_grabada_{};
  float mezcla_grabada_[4] = {};
  float sesgo_grabado_[2] = {};
  float sesgo_avisado_[2] = {};
  uint32_t avisos_sesgo_ = 0;
  std::string omitir_texto_;
  std::unordered_set<uint32_t> omitir_ps_;
  uint32_t stencil_grabado_[2] = {};
  bool stencil_grabado_valido_ = false;
  VkIndexType tipo_indices_grabado_ = VK_INDEX_TYPE_MAX_ENUM;
  uint32_t compartidas_previas_[kPalabrasCompartidas] = {};
  uint64_t compartidas_miradas_ = 0;
  uint64_t compartidas_cambiadas_ = 0;
  VkDeviceSize compartidas_offset_ = 0;
  uint64_t compartidas_epoca_ = UINT64_MAX;

  EntradaVertices entrada_;
  const EntradaVertices* entrada_actual_ = &entrada_;
  std::unordered_map<uint64_t, EntradaVertices> entradas_cache_;
  uint64_t entradas_cache_aciertos_ = 0;
  const EntradaShader* entrada_vs_ = nullptr;
  uint64_t entrada_generacion_ = UINT64_MAX;
  bool entrada_valida_ = false;

  uint64_t constantes_vs_generacion_ = UINT64_MAX;
  uint64_t constantes_vs_epoca_ = UINT64_MAX;
  VkDeviceSize constantes_vs_offset_ = 0;
  uint64_t constantes_ps_generacion_ = UINT64_MAX;
  uint64_t constantes_ps_epoca_ = UINT64_MAX;
  VkDeviceSize constantes_ps_offset_ = 0;
  uint32_t constantes_vs_bytes_ = 0;
  uint32_t constantes_ps_bytes_ = 0;

  bool pase_activo_ = false;
  bool oclusion_abierta_ = false;
  static constexpr uint64_t kTestigoCada = 32;
  bool medir_visibilidad_ = false;
  bool testigo_pendiente_ = false;
  uint64_t testigo_siguiente_ = 0;
  uint32_t consulta_oclusion_ = UINT32_MAX;
  uint32_t categoria_pase_ = kGpuOtros;
  bool enviado_tras_sombras_ = false;
  std::string diag_omitir_ps_texto_;
  bool diag_vertices_repetidos_ = false;
  bool diag_estadisticas_dibujo_ = false;
  uint32_t tijera_prueba_ = 0;
  std::array<VkBuffer, 16> bufers_vertices_{};
  std::unordered_map<uint32_t, uint32_t> alto_util_;
  bool area_util_ = true;
  bool encuadre_cache_ = true;
  bool encuadre_cache_apagada_ = false;
  bool encuadre_valido_ = false;
  uint64_t encuadre_generacion_ = 0;
  uint64_t encuadre_pase_serie_ = 0;
  uint64_t pase_serie_ = 0;
  VkViewport encuadre_viewport_{};
  VkRect2D encuadre_tijera_{};
  float encuadre_ndc_[4] = {};
  uint32_t encuadre_vacio_ = 0;
  uint64_t encuadre_aciertos_ = 0;
  uint64_t encuadre_comprobados_ = 0;
  uint64_t encuadre_aciertos_informe_ = 0;
  uint64_t encuadre_calculos_informe_ = 0;
  static constexpr uint64_t kEncuadresAComprobar = 200000;
  bool alto_util_memo_activo_ = true;
  bool alto_util_memo_apagado_ = false;
  uint32_t* alto_util_memo_ = nullptr;
  uint32_t alto_util_memo_pitch_ = 0;
  uint64_t alto_util_memo_aciertos_ = 0;
  uint64_t alto_util_memo_aciertos_previos_ = 0;
  static constexpr uint64_t kAltoUtilAComprobar = 200000;
  bool clave_pase_rapida_ = true;
  bool clave_pase_rapida_apagada_ = false;
  uint64_t pase_claves_[5] = {};
  bool pase_claves_validas_ = false;
  uint64_t claves_pase_rapidas_ = 0;
  uint64_t claves_pase_rapidas_previas_ = 0;
  static constexpr uint64_t kClavesPaseAComprobar = 200000;
  bool cvars_por_fotograma_ = true;
  bool ps_solo_alfa_fotograma_ = true;
  bool sin_ps_sin_color_fotograma_ = true;
  std::chrono::steady_clock::time_point minucias_informe_{};
  bool sin_vegetacion_ = false;
  uint64_t dibujos_vegetacion_pronto_ = 0;
  bool vegetacion_calculada_ = false;
  bool vegetacion_anillo_ = false;
  uint16_t vegetacion_banderas_ = 0;
  DetalleVegetacion vegetacion_detalle_;
  enum : uint32_t {
    kCieloPorMezcla = 0,
    kCieloPorSinZ,
    kCieloPorFinDePase,
    kCieloPorOtroCielo,
    kCieloMotivos
  };
  struct CieloAplazado {
    VkPipeline pipeline = VK_NULL_HANDLE;
    VkBuffer bufer = VK_NULL_HANDLE;
    bool usa_ubo = false;
    uint64_t push[3] = {};
    std::array<uint32_t, 3> offsets_ubo{};
    uint32_t ranura_ubo = 0;
    VkViewport viewport{};
    VkRect2D tijera{};
    float mezcla[4] = {};
    float sesgo[2] = {};
    bool con_estencil = false;
    uint32_t stencil[2] = {};
    uint32_t n_enlaces = 0;
    std::array<VkDeviceSize, 16> offsets_vertices{};
    bool con_indices = false;
    bool indices_de_16 = false;
    uint32_t indices = 0;
    uint32_t primer_indice = 0;
    uint32_t vmin = 0;
    uint32_t cuenta = 0;
    uint32_t ps_mas_uno = 0;
    uint32_t categoria = 0;
    uint64_t dibujos_al_aplazar = 0;
    uint32_t eds_modo = 0;
    EstadoEds eds{};
  };
  CieloAplazado cielo_{};
  bool cielo_pendiente_ = false;
  bool cielo_aplazado_ = true;
  bool cielo_anotado_ = false;
  uint64_t dibujos_en_pase_ = 0;
  uint64_t cielo_vistos_ = 0;
  uint64_t cielo_vistos_previos_ = 0;
  uint64_t cielo_candidatos_ = 0;
  uint64_t cielo_candidatos_previos_ = 0;
  enum : uint32_t { kCieloMirando = 0, kCieloAplazando = 1, kCieloDescartado = 2 };
  uint32_t cielo_guardia_ = kCieloMirando;
  uint32_t cielo_guardia_fotogramas_ = 0;
  uint32_t cielo_guardia_con_uno_ = 0;
  uint32_t cielo_guardia_en_fotograma_ = 0;
  uint32_t cielo_guardia_max_ = 0;
  uint64_t cielo_aplazados_ = 0;
  uint64_t cielo_aplazados_previos_ = 0;
  uint64_t cielo_no_aplazables_ = 0;
  uint64_t cielo_dos_en_pase_ = 0;
  uint64_t cielo_perdidos_ = 0;
  std::array<uint64_t, kCieloMotivos> cielo_emitidos_{};
  std::array<uint64_t, kCieloMotivos> cielo_emitidos_previos_{};
  uint64_t cielo_posicion_suma_ = 0;
  uint64_t cielo_posicion_suma_previa_ = 0;
  uint64_t cielo_posicion_max_ = 0;
  std::array<VkDeviceSize, 16> offsets_grabados_{};
  uint32_t enlaces_grabados_ = 0;
  uint64_t enlaces_ahorrados_ = 0;
  bool vertices_base_cero_ = true;
  bool vertices_base_cero_apagado_ = false;
  uint64_t base_cero_comprobados_ = 0;
  uint64_t base_cero_dibujos_ = 0;
  uint64_t base_cero_total_ = 0;
  uint64_t base_cero_varios_enlaces_ = 0;
  uint64_t base_cero_desalineados_ = 0;
  uint64_t base_cero_enlaces_grabados_ = 0;
  std::chrono::steady_clock::time_point base_cero_informe_{};
  static constexpr uint64_t kBaseCeroAComprobar = 200000;
  std::array<uint64_t, 19> sub_ns_{};
  std::array<uint64_t, 19> sub_n_{};
  uint64_t sub_muestras_ = 0;
  std::chrono::steady_clock::time_point sub_siguiente_{};
  uint64_t envios_tras_sombras_ = 0;
  uint32_t estadisticas_pase_ = UINT32_MAX;
  uint32_t avisos_oclusion_dibujo_ = 0;
  std::chrono::steady_clock::time_point ultimo_aviso_oclusion_dibujo_{};
  VkCommandBuffer pase_comandos_ = VK_NULL_HANDLE;
  uint64_t pase_clave_ = 0;
  uint64_t pase_generacion_ = UINT64_MAX;
  uint32_t pase_ancho_ = 0;
  uint32_t pase_alto_ = 0;
  float pase_escala_ = 1.0f;
  uint64_t borrados_profundidad_en_pase_ = 0;
  std::chrono::steady_clock::time_point inicio_pase_{};
  uint32_t pase_formatos_[5] = {};
  VkRenderPass pase_rp_ = VK_NULL_HANDLE;
  uint64_t grabacion_generacion_ = UINT64_MAX;
  VkPipeline pipeline_enlazado_ = VK_NULL_HANDLE;
  bool sets_enlazados_ = false;

  uint32_t diagnosticos_ = 0;
  std::unordered_set<uint32_t> avisados_vs_;
  uint32_t avisos_indices_ = 0;
  uint32_t avisos_swizzle_ = 0;
  std::unordered_set<uint64_t> diagnosticados_;
  uint64_t dibujados_ = 0;
  uint64_t dibujados_cronometrados_ = 0;
  uint32_t cronometro_contador_ = 0;
  bool cronometrar_ = false;
  uint64_t cubos_refrescados_ = 0;
  uint64_t cubos_refrescados_previos_ = 0;
  uint64_t fotograma_informe_cubos_ = 0;
  std::chrono::steady_clock::time_point informe_cubos_{};
  uint64_t rechazados_ = 0;
  std::array<uint64_t, kEtapasDibujo> etapas_ns_{};
  std::unordered_map<uint32_t, uint64_t> causas_;
  uint32_t ultima_causa_ = 0;
  uint32_t entrada_causa_ = 0;
  uint64_t subidas_textura_ = 0;
  uint64_t megas_bytes_ = 0;
  uint64_t bytes_texturas_ = 0;
  int32_t texturas_mb_max_ = 0;
  PoolTexturas pool_texturas_;
  struct PeticionEnlace {
    VkImage imagen = VK_NULL_HANDLE;
    VkDeviceMemory memoria = VK_NULL_HANDLE;
    VkDeviceSize offset = 0;
    VkResult resultado = VK_NOT_READY;
    uint64_t ns = 0;
  };
  struct TexturaEnVuelo {
    Textura* textura = nullptr;
    uint64_t ticket = 0;
    VkImage imagen = VK_NULL_HANDLE;
    VkResult resultado = VK_NOT_READY;
    VkFormat formato = VK_FORMAT_UNDEFINED;
    uint32_t ancho = 0;
    uint32_t alto = 0;
    uint32_t capas = 1;
    uint32_t fondo = 0;
    uint32_t niveles = 1;
    bool copia = false;
    VkDeviceSize copia_offset = 0;
    uint64_t copia_epoca = 0;
    VkCommandBuffer copia_comandos = VK_NULL_HANDLE;
  };
  struct VistaEnVuelo {
    uint64_t clave = 0;
    VkImage imagen = VK_NULL_HANDLE;
    VkFormat formato = VK_FORMAT_UNDEFINED;
    uint32_t swizzle = 0;
    uint16_t swizzle_host = 0;
    uint32_t monton = 0;
    uint32_t ranura = 0;
  };
  static constexpr uint64_t kColaEnlaces = 256;
  static constexpr uint64_t kEnlacesAComprobar = 64;
  static constexpr int32_t kEnlacesSinDecidir = -1;
  static constexpr int32_t kEnlacesApagado = 0;
  static constexpr int32_t kEnlacesMirando = 1;
  static constexpr int32_t kEnlacesAplicando = 2;
  std::array<PeticionEnlace, kColaEnlaces> cola_enlaces_{};
  std::mutex enlaces_mutex_;
  std::condition_variable enlaces_cv_;
  std::condition_variable enlaces_hechos_cv_;
  uint64_t enlaces_pedidos_ = 0;
  uint64_t enlaces_hechos_ = 0;
  uint64_t enlaces_recogidos_ = 0;
  bool enlaces_durmiendo_ = false;
  bool enlaces_esperando_ = false;
  bool enlaces_parar_ = false;
  bool enlaces_prioridad_ok_ = true;
  uint64_t ns_enlaces_hilo_ = 0;
  uint64_t ns_enlace_peor_ = 0;
  uint64_t enlaces_cola_llena_ = 0;
  std::thread enlaces_hilo_;
  int32_t enlaces_prioridad_ = 0x2D;
  int32_t enlaces_fase_ = kEnlacesSinDecidir;
  bool enlaces_atascado_ = false;
  bool midiendo_creacion_ = false;
  bool recogiendo_enlaces_ = false;
  std::vector<TexturaEnVuelo> en_vuelo_;
  std::vector<VistaEnVuelo> vistas_en_vuelo_;
  std::unordered_set<VkImage> imagenes_en_vuelo_;
  uint64_t enlaces_comprobados_ = 0;
  uint64_t enlaces_hilo_total_ = 0;
  uint64_t enlaces_fallidos_ = 0;
  uint64_t vistas_aplazadas_ = 0;
  uint64_t copias_aplazadas_ = 0;
  uint64_t ranuras_perdidas_ = 0;
  uint64_t ns_espera_enlaces_total_ = 0;
  std::chrono::steady_clock::time_point informe_enlaces_{};
  uint64_t enlaces_hilo_informe_ = 0;
  uint64_t esperas_enlaces_informe_ = 0;
  uint64_t ns_espera_enlaces_informe_ = 0;
  uint64_t ns_espera_enlaces_peor_ = 0;
  uint64_t ns_crear_informe_ = 0;
  uint64_t creadas_informe_previas_ = 0;
  uint64_t vistas_aplazadas_informe_ = 0;
  uint64_t copias_aplazadas_informe_ = 0;
  uint64_t ns_enlaces_hilo_previo_ = 0;
  uint64_t cola_llena_previa_ = 0;
  uint32_t informes_sin_compensar_ = 0;
  std::array<TrabajoHuella, kColaHuellas> cola_huellas_{};
  std::mutex huellas_mutex_;
  std::condition_variable huellas_cv_;
  std::condition_variable huellas_hechos_cv_;
  uint64_t huellas_publicados_ = 0;
  uint64_t huellas_tomados_ = 0;
  uint64_t huellas_hechos_ = 0;
  bool huellas_durmiendo_ = false;
  bool huellas_esperando_ = false;
  bool huellas_parar_ = false;
  bool huellas_prioridad_ok_ = true;
  bool huellas_nucleo_ok_ = true;
  int huellas_nucleo_real_ = -1;
  std::thread huellas_hilo_;
  int32_t huellas_prioridad_ = 0x2E;
  int32_t huellas_nucleo_pedido_ = -2;
  int32_t huellas_nucleo_ = -1;
  std::unique_ptr<uint8_t[]> instantaneas_;
  std::unique_ptr<LecturaHuella[]> lecturas_huella_;
  uint64_t instantaneas_bytes_ = 0;
  int32_t huellas_fase_ = kHuellasSinDecidir;
  uint64_t huellas_recogidos_ = 0;
  uint64_t instantaneas_usado_ = 0;
  uint32_t lecturas_usadas_ = 0;
  std::array<LecturaHuella, kLecturasPorTextura> lecturas_plan_{};
  std::vector<TrabajoHuella> huellas_planeadas_;
  uint64_t huellas_planeadas_pendientes_ = 0;
  std::vector<TrabajoHuella> huellas_recogidas_;
  std::array<ComparacionHuella, kColaHuellas> comparaciones_huella_{};
  const Textura* comparacion_textura_ = nullptr;
  uint64_t comparacion_secuencia_ = 0;
  std::vector<uint8_t> huellas_datos_anillo_;
  std::vector<uint8_t> huellas_comprobacion_anillo_;
  bool huellas_rapido_apagado_anillo_ = false;
  bool huellas_sin_hilo_ = false;
  bool huellas_atascado_ = false;
  bool huellas_sospechosas_ = false;
  bool recogiendo_huellas_ = false;
  uint64_t huellas_comparaciones_planeadas_ = 0;
  uint64_t huellas_nuevas_aplicando_ = 0;
  uint64_t huellas_hilo_total_ = 0;
  uint64_t huellas_anillo_total_ = 0;
  uint64_t huellas_comparadas_ = 0;
  uint64_t huellas_sin_comparar_ = 0;
  uint64_t huellas_descartadas_ = 0;
  uint64_t huellas_resubidas_ = 0;
  std::chrono::steady_clock::time_point informe_huellas_{};
  uint64_t huellas_planeadas_informe_ = 0;
  uint64_t huellas_comparacion_informe_ = 0;
  uint64_t huellas_hilo_informe_ = 0;
  uint64_t huellas_anillo_informe_ = 0;
  uint64_t ns_huellas_hilo_informe_ = 0;
  uint64_t ns_huella_cruda_hilo_informe_ = 0;
  uint64_t ns_huellas_anillo_informe_ = 0;
  uint64_t ns_instantaneas_informe_ = 0;
  uint64_t bytes_instantaneas_informe_ = 0;
  uint64_t ns_espera_huellas_informe_ = 0;
  uint64_t ns_espera_huellas_peor_ = 0;
  uint64_t esperas_huellas_informe_ = 0;
  uint64_t huellas_sin_sitio_informe_ = 0;
  uint32_t informes_sin_compensar_huellas_ = 0;
  int32_t prueba_sin_memoria_cada_ = 0;
  uint64_t reservas_de_textura_ = 0;
  bool soltando_por_falta_de_memoria_ = false;
  uint64_t soltadas_poco_a_poco_ = 0;
  uint64_t aviso_goteo_ = 0;
  uint64_t intento_expulsion_ = 0;
  uint64_t texturas_soltadas_ = 0;
  uint64_t texturas_creadas_ = 0;
  uint64_t creadas_en_direccion_vista_ = 0;
  uint64_t creadas_misma_forma_otra_clave_ = 0;
  std::unordered_map<uint32_t, uint32_t> creadas_por_direccion_;
  std::unordered_map<uint64_t, uint64_t> clave_por_forma_;
  std::unordered_map<uint64_t, std::array<uint32_t, 5>> palabras_por_forma_;
  uint64_t claves_incoherentes_ = 0;
  uint32_t avisos_otra_clave_ = 0;
  uint64_t pases_empezados_ = 0;
  uint64_t envios_llenos_ = 0;
  uint64_t ns_envios_llenos_ = 0;
  uint64_t bytes_vertices_ = 0;
  uint64_t bytes_indices_subidos_ = 0;
  uint64_t samplers_preparados_ = 0;
  uint64_t samplers_cache_ = 0;
  uint64_t ns_pases_ = 0;
  uint64_t ns_vertices_ = 0;
  uint64_t entradas_calculadas_ = 0;
  uint64_t ns_entradas_ = 0;
  uint64_t entradas_reutilizadas_ = 0;
  uint64_t pases_por_generacion_ = 0;
  uint64_t pases_por_destino_ = 0;
  uint64_t pases_reanudados_ = 0;
  uint64_t texels_pases_ = 0;
  std::array<uint64_t, kGpuCategorias> texels_por_categoria_{};
  std::array<uint64_t, kGpuCategorias> dibujos_por_categoria_{};
  std::chrono::steady_clock::time_point inicio_alternancia_ps_ = std::chrono::steady_clock::now();
  bool alternancia_ps_anotada_ = false;
  bool alternancia_solo_alfa_anotada_ = false;
  bool inv_tamano_tex_ = false;
  bool pcf_barato_ = false;
  bool pase_coches_sombra_ = false;
  bool sin_desenfoque_fotograma_ = true;
  bool mip_puntual_prueba_ = false;
  DedupeVertices dedupe_;
  bool dedupe_activo_ = true;
  uint32_t dedupe_sinc_vista_ = 0;
  std::set<uint64_t> avisos_invtam_resuelta_;
  bool alternancia_tijera_anotada_ = false;
  std::unordered_map<const EntradaShader*, VkShaderModule> modulos_solo_alfa_;
  std::unordered_map<const EntradaShader*, VkShaderModule> modulos_z_temprana_;
  uint64_t dibujos_ps_inutil_ = 0;
  uint64_t dibujos_ps_necesario_ = 0;
  uint64_t sombras_alfa_activa_ = 0;
  uint64_t escena_con_descarte_ = 0;
  uint64_t escena_sin_descarte_ = 0;
  enum : uint32_t {
    kZPuesta = 0,
    kZEscribeZ,
    kZEstencil,
    kZOclusion,
    kZYaTemprano,
    kInvisibleMezcla,
    kInvisibleAlfa,
    kInvisibleSoloColor,
    kZCuentas
  };
  std::array<uint64_t, kZCuentas> cuentas_z_{};
  std::array<uint64_t, kZCuentas> cuentas_z_previas_{};
  uint64_t z_temprana_sin_modulo_ = 0;
  uint64_t fotogramas_z_ = 0;
  uint64_t fotogramas_z_previos_ = 0;
  std::chrono::steady_clock::time_point ultimo_informe_z_ = std::chrono::steady_clock::now();
  std::chrono::steady_clock::time_point inicio_alternancia_z_ = std::chrono::steady_clock::now();
  bool z_temprana_ = true;
  bool alternancia_z_anotada_ = false;
  bool saltar_invisibles_ = true;
  uint64_t sombras_alfa_apagada_ = 0;
  std::array<uint64_t, kGpuCategorias> triangulos_por_categoria_{};
  std::array<uint64_t, kGpuCategorias> pases_por_categoria_{};
  uint64_t ns_render_pass_ = 0;
  std::chrono::steady_clock::time_point inicio_sombras_ = std::chrono::steady_clock::now();
  bool sombras_omitidas_ = false;
  struct VerticesVistos {
    uint64_t fotograma = UINT64_MAX;
    uint64_t huella = 0;
  };
  std::unordered_map<uint64_t, VerticesVistos> vertices_vistos_;
  uint64_t bytes_repetidos_fotograma_ = 0;
  uint64_t bytes_iguales_anterior_ = 0;
  uint64_t ns_hash_vertices_ = 0;
  struct CacheSampler {
    std::array<uint32_t, 6> fetch{};
    uint64_t fotograma = UINT64_MAX;
    uint64_t generacion = 0;
    uint32_t ranura = 0;
    uint32_t monton = 0;
    uint32_t sampler = 0;
    uint64_t valido_hasta = 0;
    uint32_t ancho = 0;
    uint32_t alto = 0;
  };
  bool cache_entre_fotogramas_ = true;
  bool mipmaps_ = true;
  bool diag_mips_ = false;
  uint64_t mips_revisadas_ = 0;
  uint64_t mips_raras_ = 0;
  uint64_t niveles_mip_subidos_ = 0;
  std::array<CacheSampler, 16> cache_samplers_{};
  std::array<CacheSampler, 4096> cache_fetch_{};
  uint64_t samplers_cache_fetch_ = 0;
  uint64_t fetch_fallos_choque_ = 0;
  uint64_t fetch_fallos_vacia_ = 0;
  uint64_t fetch_fallos_generacion_ = 0;
  uint64_t fetch_fallos_caducada_ = 0;
  std::array<uint64_t, 6> fetch_informe_previos_{};
  std::chrono::steady_clock::time_point fetch_informe_{};
  uint64_t generacion_texturas_ = 0;
  using FnCrearCachePipelines = VkResult(VKAPI_PTR*)(VkDevice, const VkPipelineCacheCreateInfo*,
                                                     const VkAllocationCallbacks*,
                                                     VkPipelineCache*);
  using FnDatosCachePipelines = VkResult(VKAPI_PTR*)(VkDevice, VkPipelineCache, size_t*, void*);
  using FnDestruirCachePipelines = void(VKAPI_PTR*)(VkDevice, VkPipelineCache,
                                                    const VkAllocationCallbacks*);
  FnDatosCachePipelines datos_cache_ = nullptr;
  FnDestruirCachePipelines destruir_cache_ = nullptr;
  VkPipelineCache cache_pipelines_ = VK_NULL_HANDLE;
  uint32_t pipelines_sin_guardar_ = 0;
  uint32_t guardados_cache_ = 0;
  size_t bytes_cache_guardados_ = 0;
  std::chrono::steady_clock::time_point cache_guardada_{};
  std::thread escritor_cache_;
  std::mutex escritor_mutex_;
  std::condition_variable escritor_aviso_;
  std::vector<uint8_t> escritor_datos_;
  bool escritor_pendiente_ = false;
  bool escritor_parar_ = false;
  std::vector<uint8_t> escrito_cache_;
  std::vector<uint8_t> escrito_lista_;
  std::vector<uint8_t> lista_leida_;
  bool ficheros_viejos_ = false;
  uint64_t ns_pipelines_ = 0;
  std::unordered_set<uint32_t> avisados_;
  std::vector<RegistroPipeline> lista_archivo_;
  std::vector<uint8_t> estado_lista_;
  std::unordered_map<uint64_t, size_t> indice_lista_;
  std::vector<RegistroPipeline> lista_sesion_;
  uint32_t lista_sin_guardar_ = 0;
  std::vector<uint8_t> escritor_lista_;
  std::thread precalentado_hilo_;
  const ShadersNativos* biblioteca_precalentado_ = nullptr;
  uint32_t precalentado_eds_ = 0;
  bool precalentado_decidido_ = false;
  bool precalentado_diferencia_ = false;
  std::chrono::steady_clock::time_point precalentado_inicio_{};
  std::chrono::steady_clock::time_point precalentado_informe_{};
  uint64_t precalentado_cambios_previos_ = 0;
  std::atomic<bool> precalentado_parar_{false};
  std::atomic<bool> precalentado_terminado_{false};
  std::atomic<size_t> precalentado_hasta_{0};
  std::atomic<uint32_t> precalentado_hechos_{0};
  std::atomic<uint32_t> precalentado_compilados_{0};
  std::atomic<uint64_t> precalentado_ns_compilados_{0};
  std::atomic<uint32_t> precalentado_sin_shader_{0};
  std::atomic<uint32_t> precalentado_otro_modo_{0};
  std::atomic<uint32_t> precalentado_fallidos_{0};
  std::atomic<int32_t> precalentado_prioridad_{-1};
  uint32_t precalentado_contados_ = 0;
  uint64_t anillo_precalentados_ = 0, anillo_precalentados_lentos_ = 0, ns_anillo_precalentados_ = 0;
  uint64_t anillo_de_lista_ = 0, ns_anillo_de_lista_ = 0;
  uint64_t anillo_nuevos_ = 0, ns_anillo_nuevos_ = 0, anillo_a_lista_ = 0;
};

}

std::unique_ptr<DibujosVulkan> DibujosVulkan::Crear(const VulkanDevice* dispositivo,
                                                    rex::memory::Memory* memoria,
                                                    ContextoDestinos* contexto) {
  if (!dispositivo || !memoria || !contexto) {
    return nullptr;
  }
  auto dibujos = std::make_unique<DibujosVulkanImpl>(dispositivo, memoria, contexto);
  if (!dibujos->Inicializar()) {
    REXLOG_ERROR("[nativo] C6: no se pudieron preparar los dibujos nativos");
    return nullptr;
  }
  REXLOG_INFO("[nativo] C6: dibujos nativos preparados");
  return dibujos;
}

}
