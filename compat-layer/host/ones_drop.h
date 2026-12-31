#pragma once
// .554: endpoint host para soltar lo que el host retiene tras el menu.
// Implementado en swapchain.cpp (mismo TU que d3d12_trace.h/OneSDiagnosticDevice).
#include <string>

namespace trt_one_s {
// Devuelve JSON con el estado de retencion host y, si drop=true, ejecuta el
// drop (caches de dedupe/recibos, tags de diagnostico, registros lazy muertos).
std::string host_menu_stats(bool drop);
}
