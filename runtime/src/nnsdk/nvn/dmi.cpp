// Direct Memory Import (dmi.h).
//
// El protocolo de libadrenotools es importar -> vkAllocateMemory del tamaño importado -> validar:
// al importar se registra el rango en el hook (ioctl GPUOBJ_IMPORT de KGSL) y la siguiente reserva
// Vulkan cuyo tamaño y flags coincidan lo consume (el hook sustituye la reserva del driver por la
// memoria importada y marca el mapping); la validación comprueba que la marca está, es decir, que la
// reserva devuelta cubre de verdad la memoria del juego y no es una reserva normal que pasó de largo.
//
// Hay un solo mapping compartido por todo el proceso, así que la secuencia importar -> reservar ->
// validar va serializada con un mutex: dos importaciones a la vez se lo pisarían.
#include "nnsdk/nvn/dmi.h"

#include <cstdint>
#include <mutex>

#include "adrenotools/driver.h"
#include "nnsdk/nvn/nvn.h"

namespace nvn {
namespace {

void* g_handle = nullptr;  // el de libadrenotools (lo pone driver::load vía dmi_set_handle)
VkDevice g_device = VK_NULL_HANDLE;
uint32_t g_type = UINT32_MAX;  // tipo de memoria de las reservas importadas
bool g_ready = false;
std::mutex g_mutex;  // serializa importar -> reservar -> validar (un solo mapping compartido)

}  // namespace

void dmi_set_handle(void* handle) { g_handle = handle; }

void dmi_init(VkDevice device, const VkPhysicalDeviceMemoryProperties& memory) {
    g_device = device;
    if (!g_handle) return;  // sin interruptor dmi o con el driver del usuario: nada que hacer
    if (!adrenotools_validate_gpu_mapping(g_handle)) {
        NVN_LOG("DMI: el hook de importación no se instaló en el driver; no disponible\n");
        return;
    }
    // El tipo que el hook sabe sustituir: local de dispositivo, visible y coherente; con caché de la
    // CPU a poder ser (sin ella las lecturas de la CPU son mucho más lentas), y si no hay ninguno con
    // caché, el primero que cumpla lo demás.
    uint32_t fallback = UINT32_MAX;
    for (uint32_t k = 0; k < memory.memoryTypeCount; k++) {
        const VkMemoryPropertyFlags f = memory.memoryTypes[k].propertyFlags;
        if (!(f & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) || !(f & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) ||
            !(f & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT))
            continue;
        if (f & VK_MEMORY_PROPERTY_HOST_CACHED_BIT) {
            g_type = k;
            break;
        }
        if (fallback == UINT32_MAX) fallback = k;
    }
    if (g_type == UINT32_MAX) g_type = fallback;
    if (g_type == UINT32_MAX) {
        NVN_LOG("DMI: ningún tipo de memoria local+visible+coherente; no disponible\n");
        return;
    }
    g_ready = true;
    NVN_LOG("DMI: importación disponible (tipo de memoria %u%s)\n", g_type,
            (memory.memoryTypes[g_type].propertyFlags & VK_MEMORY_PROPERTY_HOST_CACHED_BIT) ? ", con caché de CPU"
                                                                                            : ", sin caché de CPU");
}

bool dmi_available() { return g_ready; }

uint32_t dmi_memory_type() { return g_type; }

bool dmi_import(void* host_ptr, VkDeviceSize size, VkDeviceMemory* out) {
    if (!g_ready || !host_ptr || !size) return false;
    std::lock_guard lock(g_mutex);
    if (!adrenotools_import_user_mem(g_handle, host_ptr, size)) return false;
    VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    ai.allocationSize = size;
    ai.memoryTypeIndex = g_type;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    if (vkAllocateMemory(g_device, &ai, nullptr, &memory) != VK_SUCCESS) return false;
    if (!adrenotools_validate_gpu_mapping(g_handle)) {
        // La reserva no consumió la importación: es memoria normal y no cubre la del juego; se suelta.
        // (El mapping queda armado en el hook hasta que la próxima importación lo sobrescriba.)
        vkFreeMemory(g_device, memory, nullptr);
        return false;
    }
    *out = memory;
    return true;
}

void dmi_free(VkDeviceMemory memory) {
    if (memory) vkFreeMemory(g_device, memory, nullptr);
}

}  // namespace nvn
