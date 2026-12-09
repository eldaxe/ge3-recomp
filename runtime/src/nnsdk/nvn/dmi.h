#pragma once
// Direct Memory Import (DMI): importar páginas de la memoria del juego a la GPU con libadrenotools
// (ioctls de KGSL: solo el driver propietario de Qualcomm) para que un VkBuffer apunte a esa memoria
// en vez de a una copia en un staging. Aquí está la base (abrir el driver con el hook, validar y
// importar); quién la usa y con qué rangos lo decide el ejecutor.
//
// Sin el interruptor <datos>/dmi el driver del sistema se abre como siempre (dlopen, driver.cpp) y
// nada de esto se activa: dmi_init no encuentra handle y dmi_available queda en false.

#include <cstdint>

#include "nnsdk/nvn/vk.h"  // define la plataforma antes de vulkan.h

namespace nvn {

// Lo llama driver.cpp al abrir el driver del sistema con GPU_MAPPING_IMPORT (nullptr: sin importación)
void dmi_set_handle(void* handle);
// Tras crear el dispositivo: valida el hook de importación y elige el tipo de memoria de las reservas
// importadas. Deja constancia en el log de si la importación quedó disponible y con qué tipo.
void dmi_init(VkDevice device, const VkPhysicalDeviceMemoryProperties& memory);
// true si la importación está disponible (hook instalado y tipo de memoria válido)
bool dmi_available();
// El tipo de memoria de las reservas importadas (UINT32_MAX si no está disponible): quien cree un
// VkBuffer para enlazarlo a una importación comprueba que el tipo está en sus memoryTypeBits.
uint32_t dmi_memory_type();
// Importa [host_ptr, host_ptr + size) (host_ptr y size alineados a página) y devuelve en `out` la
// VkDeviceMemory que lo cubre; el llamante crea su VkBuffer y lo enlaza a ella con vkBindBufferMemory.
// false si algo falla (la reserva no consumió la importación, p. ej.), sin tocar `out`.
bool dmi_import(void* host_ptr, VkDeviceSize size, VkDeviceMemory* out);
// Libera una memoria de dmi_import (al liberarla, el hook suelta el objeto KGSL importado).
void dmi_free(VkDeviceMemory memory);

}  // namespace nvn
