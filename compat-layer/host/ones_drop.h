#pragma once
// .554: endpoint host para soltar lo que el host retiene tras el menu.
// Implementado en swapchain.cpp (mismo TU que d3d12_trace.h/OneSDiagnosticDevice).
// .560: auditoria H1/H2/H3 (censo PSOs, drop GPU manual, histograma committed).
#include <string>

namespace trt_one_s {
// Devuelve JSON con el estado de retencion host y, si drop=true, ejecuta el
// drop (caches de dedupe/recibos, tags de diagnostico, registros lazy muertos).
std::string host_menu_stats(bool drop);

// .560: priv actual del proceso (MiB, K32GetProcessMemoryInfo).
unsigned long long priv_mib();
// Copia el censo PSO/committed a trt_one_s::gpu (campos audit_*) para one-diag.
void audit_publish();
// Censo de PSOs vivos por clase (JSON).
std::string audit_pso_json();
// Suelta los PSOs reales no bindeados en los ultimos ttl_s segundos.
std::string audit_pso_free(unsigned ttl_s);
// Histograma de recursos committed vivos (H3) en texto.
std::string audit_comm_text();
// H2 prueba de humo: mark=true fija el corte "pre-CONTINUE" (sin tocar nada);
// mark=false suelta los n recursos committed DEFAULT mas grandes elegibles
// (solo los de alloc >= min_mb MiB).
// .569: gates configurables: idle_ms (default 20000), min_age_ms (por nacimiento),
// max_mb (tope de tamano, 0=sin tope) y force (ignora mark/edad/idle).
std::string audit_drop_gpu(bool mark, unsigned n, unsigned min_mb = 0,
                           unsigned idle_ms = 20000, unsigned min_age_ms = 0,
                           bool force = false, unsigned max_mb = 0);
// .569: auto-drop de emergencia (drop_gpu_auto_mb/target_mb/age_ms). Si priv < auto_mb
// no hace nada; si lo supera suelta los mayores con age>=age_ms e idle>=age_ms
// hasta bajar de target_mb (tope 256 por pasada). Devuelve "" si no disparo.
std::string audit_drop_gpu_auto(unsigned auto_mb, unsigned target_mb, unsigned age_ms = 500);
}  // namespace trt_one_s
