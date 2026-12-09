// nn::fs sobre carpetas de la Flip. Cada punto de montaje del juego ("rom:", "save:"…) se
// traduce a una carpeta bajo NIER_DATA (por defecto /sdcard/NieR):
//   rom:   -> romfs/      (RomFS del juego con el update aplicado; solo lectura)
//   aoc:   -> aoc/<n>/    (DLC; solo lectura)
// salvo que <datos>/rutas.txt diga otra cosa para rom: y aoc: (rutas.h).
//   save:  -> save/       (partidas)
//   cache: -> cache/      (cache storage de la aplicación)
//
// La partida guardada de la consola es transaccional (nada cambia hasta CommitSaveData); aquí se escribe en los
// archivos de verdad, y un cierre a mitad de un guardado dejaría el archivo a medias. Por eso, antes de tocar
// por primera vez un archivo de la partida desde el último commit, se copia tal como estaba a save.bak/: ahí
// queda siempre la última versión confirmada de lo que se esté modificando (se restaura a mano).

#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <vector>

#include "nnsdk/rutas.h"
#include "nnsdk/watch.h"
#include "nnsdk/nvn/flags.h"
#include "nnsdk/types.h"

namespace nn {
struct ApplicationId {
    uint64_t value;
};
namespace account {
struct Uid {
    uint64_t data[2];
};
}  // namespace account

namespace fs {

struct FileHandle {
    void* handle;
};
struct DirectoryHandle {
    void* handle;
};
struct DirectoryEntry {
    char name[769];
    char reserved0[3];
    int8_t type;
    char reserved1[3];
    int64_t size;
};
struct WriteOption {
    int flags;
};
struct ReadOption {
    int flags;
};
// El juego monta rom: con un FsContext propio (main+0x236eb88) para recibir el error en vez de abortar: un
// puntero a su función de decisión. Aquí ningún error aborta; solo se guarda cuál está puesto en cada hilo.
struct FsContext {
    void* handler;
};
enum DirectoryEntryType { DirectoryEntryType_Directory = 0, DirectoryEntryType_File = 1 };

}  // namespace fs
}  // namespace nn

using namespace nn;
using namespace nn::fs;

namespace {

// Códigos de nn::fs (módulo 2): PathNotFound, PathAlreadyExists, DirectoryNotEmpty, TargetNotFound,
// WriteNotPermitted (escribir en un archivo sin modo escritura o en un montaje de solo lectura).
constexpr Result kPathNotFound{0x202}, kPathAlreadyExists{0x402}, kDirectoryNotEmpty{0x1002},
    kTargetNotFound{0x7D402}, kWriteNotPermitted{2 | 6203 << 9};
constexpr int kOpenWrite = 2, kOpenAppend = 4;
constexpr int kDirOpenDirs = 1, kDirOpenFiles = 2;
constexpr int kWriteFlush = 1;
// Xenoblade Chronicles 3 2.2.0 (010074F013262000) y el tamaño de su partida según su control.nacp.
constexpr uint64_t kProgramId = 0x010074F013262000;
constexpr int64_t kSaveSize = 0x1400000, kSaveJournalSize = 0xA00000;  // 20 MB + 10 MB de journal

struct Mount {
    std::string dir;
    bool read_only = false;
    bool journaled = false;  // la partida: copia de lo confirmado antes de cambiarlo
};

std::mutex g_mounts_m;
std::map<std::string, Mount> g_mounts;
int g_logged_opens = 0;

std::mutex g_save_m;
int64_t g_save_size = kSaveSize, g_save_journal = kSaveJournalSize;  // lo que haya pedido ExtendSaveData
std::set<std::string> g_backed_up;  // archivos de la partida ya copiados en este ciclo de commit

thread_local const FsContext* t_context = nullptr;
const FsContext g_default_context{};

struct File {
    int fd;
    int mode;
    std::string path;  // DEPURACIÓN: para traza_fs
};
struct Directory {
    std::vector<DirectoryEntry> entries;
    size_t next = 0;
};

std::string data_dir() {
    const char* env = getenv("NIER_DATA");
    return env ? env : "/sdcard/NieR";
}

Result from_errno() {
    if (errno == ENOENT || errno == ENOTDIR) return kPathNotFound;
    if (errno == EEXIST) return kPathAlreadyExists;
    if (errno == ENOTEMPTY) return kDirectoryNotEmpty;
    return kTargetNotFound;
}

void mount(const char* name, const std::string& dir, bool read_only = false, bool journaled = false) {
    mkdir(dir.c_str(), 0775);
    std::lock_guard lock(g_mounts_m);
    g_mounts[name] = Mount{dir, read_only, journaled};
    printf("[fs] %s: -> %s%s\n", name, dir.c_str(), read_only ? " (solo lectura)" : "");
}

// Mods, as LayeredFS does on a Switch (as the MH Rise port's): <datos>/mods/<any name>/romfs/... holds files that take
// the place of the game's: MH Stories 2's .arc archives under nativeNXx64/ (or are added to it). Several mods: the first
// by folder name wins for a file both have. A folder whose name starts with '.' or '#' is switched off. Read once, when
// the romfs is first used: added or switched mods count from the next start.
const std::vector<std::string>& mod_roots() {
    static const std::vector<std::string> roots = [] {
        std::vector<std::string> r;
        const std::string dir = data_dir() + "/mods";
        if (DIR* d = opendir(dir.c_str())) {
            while (const dirent* e = readdir(d)) {
                if (e->d_name[0] == '.' || e->d_name[0] == '#') continue;
                // <mod>/romfs/..., or a PC mod's folder copied in as it is (GOD EATER 3: <mod>/resource/...)
                const std::string mod = dir + "/" + e->d_name;
                struct stat st;
                if (stat((mod + "/romfs").c_str(), &st) == 0 && S_ISDIR(st.st_mode)) r.push_back(mod + "/romfs");
                else if (stat((mod + "/resource").c_str(), &st) == 0 && S_ISDIR(st.st_mode)) r.push_back(mod);
            }
            closedir(d);
        }
        std::sort(r.begin(), r.end());
        for (const std::string& m : r) printf("[fs] mod: %s\n", m.c_str());
        return r;
    }();
    return roots;
}

// GOD EATER 3's boot_config.ini (rom:/resource/common/, read once as the game starts): the settings menu's switches
// for it change values of its [SWITCH] section in a copy made in the data folder, from the romfs' file (or a mod's):
// ge3_no_soft_particles → EffectUseSoftParticle 0, as the "GE3 60FPS rev1" mod does (particles stop fading where they
// meet the scene: cheaper, harder edges on smoke and sparks). With none set, the game reads its own file.
static std::string ge3_boot_config(const std::string& source) {
    struct Change {
        const char* flag;
        const char* key;
        const char* value;
    };
    static constexpr Change kChanges[] = {{"ge3_no_soft_particles", "EffectUseSoftParticle", "0"}};
    std::vector<const Change*> on;
    for (const Change& c : kChanges)
        if (nnsdk::ini::on(c.flag)) on.push_back(&c);
    if (on.empty()) return source;
    FILE* in = fopen(source.c_str(), "rb");
    if (!in) return source;
    std::string text;
    char buf[4096];
    for (size_t n; (n = fread(buf, 1, sizeof buf, in)) > 0;) text.append(buf, n);
    fclose(in);
    std::string out, section;
    int changed = 0;
    for (size_t at = 0; at < text.size();) {
        size_t end = text.find('\n', at);
        end = end == std::string::npos ? text.size() : end + 1;
        std::string line = text.substr(at, end - at);
        at = end;
        size_t eol = line.find_first_of("\r\n");
        const std::string body = line.substr(0, eol), tail = eol == std::string::npos ? "" : line.substr(eol);
        if (!body.empty() && body[0] == '[') {
            section = body.substr(0, body.find(']') + 1);
        } else if (section == "[SWITCH]") {
            const size_t key_end = body.find_first_of(" \t");
            const std::string key = body.substr(0, key_end);
            for (const Change* c : on)
                if (key == c->key && key_end != std::string::npos) {
                    const size_t value_at = body.find_first_not_of(" \t", key_end);
                    line = body.substr(0, value_at == std::string::npos ? body.size() : value_at) + c->value + tail;
                    changed++;
                }
        }
        out += line;
    }
    const std::string copy = data_dir() + "/boot_config.ini";
    FILE* f = fopen((copy + ".tmp").c_str(), "wb");
    if (!f) return source;
    const bool ok = fwrite(out.data(), 1, out.size(), f) == out.size();
    if (fclose(f) != 0 || !ok || rename((copy + ".tmp").c_str(), copy.c_str()) != 0) return source;
    printf("[fs] boot_config.ini: %d value(s) changed by the settings (%s)\n", changed, copy.c_str());
    return copy;
}

// "rom:/data/a.dat" -> "<carpeta de rom>/data/a.dat" y su punto de montaje (or a mod's copy of it, for the game's romfs:
// MH Stories 2 mounts it as app:). Vacío si el punto de montaje no existe. Un nombre sin ':' es el punto de montaje entero
// ("save" en CommitSaveData).
std::string host_path(const char* path, Mount* out = nullptr) {
    const char* colon = strchr(path, ':');
    std::string name = colon ? std::string(path, colon - path) : path;
    const char* rest = colon ? colon + 1 : "";
    while (*rest == '/') rest++;
    // "rom:/rom:/x" (GOD EATER 3 puts its romfs' name before a path that already has it: a mod's file, see
    // nnsdk_mod_redirect) is rom:/x
    if (colon && strncmp(rest, name.c_str(), name.size()) == 0 && rest[name.size()] == ':') {
        rest += name.size() + 1;
        while (*rest == '/') rest++;
    }
    Mount m;
    {
        std::lock_guard lock(g_mounts_m);
        auto it = g_mounts.find(name);
        if (it == g_mounts.end()) return {};
        m = it->second;
    }
    if (out) *out = m;
    const bool boot_config = m.read_only && m.dir == rutas::get().romfs && strcmp(rest, "resource/common/boot_config.ini") == 0;
    if (*rest && m.read_only && m.dir == rutas::get().romfs)
        for (const std::string& root : mod_roots()) {
            const std::string modded = root + "/" + rest;
            struct stat st;
            if (stat(modded.c_str(), &st) == 0 && S_ISREG(st.st_mode)) {
                static std::atomic<int> logged{0};
                if (logged++ < 64) printf("[fs] mod file: %s\n", modded.c_str());
                return boot_config ? ge3_boot_config(modded) : modded;
            }
        }
    return boot_config ? ge3_boot_config(m.dir + "/" + rest) : m.dir + "/" + rest;
}

// La carpeta de la partida. DEPURACIÓN: si al abrir el juego existe <datos>/save_prueba, se usa esa (y save_prueba.bak) y
// la del jugador no se toca: las pruebas automáticas que juegan cargan ahí una copia y el autoguardado va a esa copia.
// Se mira una vez por proceso.
std::string save_dir() {
    static const std::string dir = [] {
        const std::string test = data_dir() + "/save_prueba";
        struct stat st;
        const bool use_test = stat(test.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
        if (use_test) printf("[fs] PARTIDA DE PRUEBA: %s (la del jugador, en save/, no se toca)\n", test.c_str());
        return use_test ? test : data_dir() + "/save";
    }();
    return dir;
}
std::string backup_dir() { return save_dir() + ".bak"; }

// Copia a save.bak/ la versión confirmada de un archivo de la partida antes de que el juego lo cambie (abrirlo
// para escribir o borrarlo; RenameFile no pisa destinos). Una vez por archivo y ciclo de commit. Si el juego se cerró
// a mitad de un ciclo (queda la marca .pendiente), las copias que ya hay son las buenas: no se pisan con el
// archivo quizá a medias. La copia se escribe aparte y se renombra: nunca queda una copia a medias.
void backup(const Mount& m, const std::string& host) {
    if (!m.journaled) return;
    std::lock_guard lock(g_save_m);
    if (!g_backed_up.insert(host).second) return;
    struct stat st;
    if (stat(host.c_str(), &st) != 0 || !S_ISREG(st.st_mode)) return;
    std::string rel = host.substr(m.dir.size() + 1), bak = backup_dir();
    mkdir(bak.c_str(), 0775);
    std::string marker = bak + "/.pendiente", dst = bak + "/" + rel;
    if (access(marker.c_str(), F_OK) == 0 && access(dst.c_str(), F_OK) == 0) return;
    for (size_t slash = rel.find('/'); slash != std::string::npos; slash = rel.find('/', slash + 1))
        mkdir((bak + "/" + rel.substr(0, slash)).c_str(), 0775);
    int in = open(host.c_str(), O_RDONLY | O_CLOEXEC);
    int out = open((dst + ".tmp").c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0664);
    bool ok = in >= 0 && out >= 0;
    std::vector<char> buf(1 << 20);
    for (ssize_t n; ok && (n = read(in, buf.data(), buf.size())) != 0;)
        ok = n > 0 && write(out, buf.data(), n) == n;
    ok = ok && fsync(out) == 0;
    if (in >= 0) close(in);
    if (out >= 0) close(out);
    if (ok && rename((dst + ".tmp").c_str(), dst.c_str()) == 0) {
        close(open(marker.c_str(), O_WRONLY | O_CREAT | O_CLOEXEC, 0664));
        printf("[fs] copia de seguridad de %s (%lld bytes)\n", rel.c_str(), static_cast<long long>(st.st_size));
    } else {
        printf("[fs] no se pudo copiar %s a save.bak: %s\n", rel.c_str(), strerror(errno));
        unlink((dst + ".tmp").c_str());
    }
}

void log_open(const char* path, bool ok) {
    if (!ok)
        printf("[fs] no existe: %s\n", path);
    else if (g_logged_opens++ < 40 || strstr(path, "Amplify") || strstr(path, "vtc2"))
        printf("[fs] abre %s\n", path);
}

}  // namespace

namespace nn::fs {

void SetAllocator(void* (*)(size_t), void (*)(void*, size_t)) {}

Result QueryMountRomCacheSize(size_t* out) {
    *out = 0;
    return ResultSuccess;
}
Result QueryMountAddOnContentCacheSize(size_t* out, int) {
    *out = 0;
    return ResultSuccess;
}

Result MountRom(const char* name, void*, size_t) {
    mount(name, rutas::get().romfs, true);
    return ResultSuccess;
}
Result MountRom(const char* name) { return MountRom(name, nullptr, 0); }
Result MountAddOnContent(const char* name, int index, void*, size_t) {
    const auto& aoc = rutas::get().aoc;
    if (const auto it = aoc.find(index); it != aoc.end()) {
        mount(name, it->second, true);
    } else {
        mkdir((data_dir() + "/aoc").c_str(), 0775);
        mount(name, data_dir() + "/aoc/" + std::to_string(index), true);
    }
    return ResultSuccess;
}
// Cache storage y temporary storage: existen solo si el control.nacp del juego los declara, y el de Final Fantasy
// Resonance no declara ninguno (CacheStorageSize, CacheStorageDataAndJournalSizeMax y TemporaryStorageSize a 0). En la
// consola montarlos o crearlos falla y Unreal sigue sin ellos (su arranque los prueba: main+0x6340 "cache",
// main+0x6450 "temp", y la lista por índices en main+0x6520): aquí igual, para que el motor vaya por el mismo camino
// que en la consola.
struct CacheStorageListHandle {
    void* handle;
};
struct CacheStorageInfo {
    int32_t index;
};
Result MountCacheStorage(const char* name) {
    printf("[fs] MountCacheStorage(%s): el juego no declara cache storage\n", name);
    return kTargetNotFound;
}
Result MountCacheStorage(const char* name, int index) {
    printf("[fs] MountCacheStorage(%s, %d): el juego no declara cache storage\n", name, index);
    return kTargetNotFound;
}
Result MountTemporaryStorage(const char* name) {
    printf("[fs] MountTemporaryStorage(%s): el juego no declara temporary storage\n", name);
    return kTargetNotFound;
}
Result CreateCacheStorage(int index, int64_t size, int64_t journal) {
    printf("[fs] CreateCacheStorage(%d, %lld, %lld): el juego no declara cache storage\n", index,
           static_cast<long long>(size), static_cast<long long>(journal));
    return kTargetNotFound;
}
Result DeleteCacheStorage(int) { return kTargetNotFound; }
Result GetCacheStorageSize(int64_t* size, int64_t* journal, int) {
    if (size) *size = 0;
    if (journal) *journal = 0;
    return kTargetNotFound;
}
// La lista de los que hay: ninguno.
Result OpenCacheStorageList(CacheStorageListHandle* out) {
    static char list;
    out->handle = &list;
    return ResultSuccess;
}
Result ReadCacheStorageList(int* count, CacheStorageInfo*, CacheStorageListHandle, int) {
    *count = 0;
    return ResultSuccess;
}
void CloseCacheStorageList(CacheStorageListHandle) {}

// RAM disk (Unity 2022 monta uno para temporales). Aquí es una carpeta que se vacía al montar, como un RAM disk
// recién creado. El buffer no se usa: se pide poco para no gastarle memoria al juego.
size_t GetRamDiskBufferSize(size_t size) {
    printf("[fs] GetRamDiskBufferSize(%zu KB): 64 KB (va a una carpeta)\n", size / 1024);
    return 64 * 1024;
}
Result MountRamDisk(const char* name, void*, size_t) {
    const std::string dir = data_dir() + "/ramdisk";
    mkdir(dir.c_str(), 0775);
    const std::string sub = dir + "/" + name;
    std::function<void(const std::string&)> vaciar = [&](const std::string& d) {
        if (DIR* dp = opendir(d.c_str())) {
            while (dirent* e = readdir(dp)) {
                if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
                const std::string p = d + "/" + e->d_name;
                if (e->d_type == DT_DIR) {
                    vaciar(p);
                    rmdir(p.c_str());
                } else {
                    unlink(p.c_str());
                }
            }
            closedir(dp);
        }
    };
    vaciar(sub);
    mount(name, sub);
    return ResultSuccess;
}

// La partida es una carpeta: existe en cuanto EnsureSaveData la crea (MH Rise mira IsSaveDataExisting y, si no
// existe, la crea antes de montarla: main+0x796b1a4).
Result EnsureSaveData(const account::Uid&) {
    mkdir(data_dir().c_str(), 0775);
    mkdir(save_dir().c_str(), 0775);
    return ResultSuccess;
}
bool IsSaveDataExisting(const account::Uid&) {
    struct stat st;
    return stat(save_dir().c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}
// MH Rise busca también las partidas de otros juegos suyos (bonificaciones): aquí no hay ninguna.
bool IsSaveDataExisting(ApplicationId app, const account::Uid& uid) {
    return app.value == kProgramId && IsSaveDataExisting(uid);
}
Result MountSaveData(const char* name, const account::Uid& uid) {
    EnsureSaveData(uid);
    mount(name, save_dir(), false, true);
    return ResultSuccess;
}
Result MountSaveDataReadOnly(const char* name, ApplicationId app, const account::Uid& uid) {
    if (app.value != kProgramId || !IsSaveDataExisting(uid)) return kTargetNotFound;
    mount(name, save_dir(), true);
    return ResultSuccess;
}

// El tamaño de la partida solo crece (el juego lo amplía si lo que va a escribir no cabe: main+0x796a454).
Result GetSaveDataSize(int64_t* size, int64_t* journal, const account::Uid&) {
    std::lock_guard lock(g_save_m);
    *size = g_save_size;
    *journal = g_save_journal;
    return ResultSuccess;
}
// SDK 12 (Xenoblade 3): el máximo al que se puede ampliar. Su control.nacp no declara máximos (0): el tamaño de
// siempre.
Result GetSaveDataSizeMax(int64_t* size, int64_t* journal) {
    std::lock_guard lock(g_save_m);
    *size = std::max(g_save_size, kSaveSize);
    *journal = std::max(g_save_journal, kSaveJournalSize);
    return ResultSuccess;
}
Result ExtendSaveData(const account::Uid&, int64_t size, int64_t journal) {
    std::lock_guard lock(g_save_m);
    printf("[fs] amplía la partida a %lld + %lld bytes\n", static_cast<long long>(size),
           static_cast<long long>(journal));
    g_save_size = std::max(g_save_size, size);
    g_save_journal = std::max(g_save_journal, journal);
    return ResultSuccess;
}

// El espacio libre real de la tarjeta; en la partida, como mucho su tamaño (el juego calcula lo ocupado como
// tamaño - libre).
Result GetFreeSpaceSize(int64_t* out, const char* path) {
    Mount m;
    std::string p = host_path(path, &m);
    struct statvfs st;
    if (p.empty() || statvfs(p.c_str(), &st) != 0) return kPathNotFound;
    *out = static_cast<int64_t>(st.f_bavail) * st.f_frsize;
    if (m.journaled) {
        std::lock_guard lock(g_save_m);
        *out = std::min(*out, g_save_size);
    }
    return ResultSuccess;
}

// Confirma lo escrito: a disco, y el próximo cambio vuelve a copiar la versión (nueva) confirmada.
Result Commit(const char* name) {
    printf("[fs] commit %s\n", name);
    sync();
    Mount m;
    if (!host_path(name, &m).empty() && m.journaled) {
        std::lock_guard lock(g_save_m);
        g_backed_up.clear();
        unlink((backup_dir() + "/.pendiente").c_str());
    }
    return ResultSuccess;
}
Result CommitSaveData(const char* name) { return Commit(name); }
void Unmount(const char* name) {
    std::lock_guard lock(g_mounts_m);
    g_mounts.erase(name);
}

const FsContext* GetCurrentThreadFsContext() { return t_context ? t_context : &g_default_context; }
void SetCurrentThreadFsContext(const FsContext* context) { t_context = context; }

Result OpenFile(FileHandle* out, const char* path, int mode) {
    Mount m;
    std::string p = host_path(path, &m);
    bool writing = mode & (kOpenWrite | kOpenAppend);
    if (writing && m.read_only) return kWriteNotPermitted;
    if (writing && !p.empty()) backup(m, p);
    int fd = p.empty() ? -1 : open(p.c_str(), (writing ? O_RDWR : O_RDONLY) | O_CLOEXEC);
    log_open(path, fd >= 0);
    if (fd < 0) return p.empty() ? kPathNotFound : from_errno();
    out->handle = new File{fd, mode, path};
    return ResultSuccess;
}
void CloseFile(FileHandle h) {
    auto* f = static_cast<File*>(h.handle);
    close(f->fd);
    delete f;
}
// Los pak de rom: se leen a trozos al azar: pread directo, repetido si el kernel devuelve menos (señal o FUSE).
Result ReadFile(size_t* out, FileHandle h, int64_t offset, void* buffer, size_t size) {
    timespec t0;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    size_t done = 0;
    int fd = static_cast<File*>(h.handle)->fd;
    nnsdk::watch::before_kernel_write(buffer, size);  // pread en memoria vigilada daría EFAULT
    while (done < size) {
        ssize_t n = pread(fd, static_cast<char*>(buffer) + done, size - done, offset + done);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) {
            static int logged = 0;
            if (nvn::first_times(logged, 16))
                printf("[fs] ReadFile: pread de %zu bytes en %p falló: %s\n", size - done, static_cast<char*>(buffer) + done,
                       strerror(errno));
            return from_errno();
        }
        if (n == 0) break;  // fin del archivo
        done += n;
    }
    if (out) *out = done;
    // DEPURACIÓN: <datos>/traza_fs registra las primeras lecturas (ruta, offset, tamaño, leído y un hash del
    // contenido) para compararlas con el archivo de verdad en el Mac.
    static std::atomic<int> traced{0};
    if (NVN_FLAG("traza_fs") && nvn::first_times(traced, 3000)) {
        uint64_t hash = 1469598103934665603ull;
        for (size_t k = 0; k < done; k++) hash = (hash ^ static_cast<uint8_t*>(buffer)[k]) * 1099511628211ull;
        timespec t1;
        clock_gettime(CLOCK_MONOTONIC, &t1);
        const long us = (t1.tv_sec - t0.tv_sec) * 1'000'000 + (t1.tv_nsec - t0.tv_nsec) / 1000;
        printf("[fs] lee %s @%#llx +%#zx -> %#zx hash %016llx en %ld us\n", static_cast<File*>(h.handle)->path.c_str(),
               static_cast<unsigned long long>(offset), size, done, static_cast<unsigned long long>(hash), us);
    }
    return ResultSuccess;
}
Result ReadFile(FileHandle h, int64_t offset, void* buffer, size_t size) {
    return ReadFile(nullptr, h, offset, buffer, size);
}
Result WriteFile(FileHandle h, int64_t offset, const void* buffer, size_t size, const WriteOption& option) {
    auto* f = static_cast<File*>(h.handle);
    if (!(f->mode & (kOpenWrite | kOpenAppend))) return kWriteNotPermitted;
    size_t done = 0;
    while (done < size) {
        ssize_t n = pwrite(f->fd, static_cast<const char*>(buffer) + done, size - done, offset + done);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return from_errno();
        done += n;
    }
    if (option.flags & kWriteFlush) fsync(f->fd);
    return ResultSuccess;
}
Result FlushFile(FileHandle h) {
    fsync(static_cast<File*>(h.handle)->fd);
    return ResultSuccess;
}
Result GetFileSize(int64_t* out, FileHandle h) {
    struct stat st;
    if (fstat(static_cast<File*>(h.handle)->fd, &st) != 0) return from_errno();
    *out = st.st_size;
    return ResultSuccess;
}
Result SetFileSize(FileHandle h, int64_t size) {
    auto* f = static_cast<File*>(h.handle);
    if (!(f->mode & (kOpenWrite | kOpenAppend))) return kWriteNotPermitted;
    return ftruncate(f->fd, size) == 0 ? ResultSuccess : from_errno();
}

Result CreateFile(const char* path, int64_t size) {
    Mount m;
    std::string p = host_path(path, &m);
    if (m.read_only) return kWriteNotPermitted;
    printf("[fs] crea %s (%lld bytes)\n", path, static_cast<long long>(size));
    int fd = p.empty() ? -1 : open(p.c_str(), O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC, 0664);
    if (fd < 0) return p.empty() ? kPathNotFound : from_errno();
    int ok = ftruncate(fd, size);
    close(fd);
    return ok == 0 ? ResultSuccess : from_errno();
}
Result DeleteFile(const char* path) {
    Mount m;
    std::string p = host_path(path, &m);
    if (m.read_only) return kWriteNotPermitted;
    if (p.empty()) return kPathNotFound;
    printf("[fs] borra %s\n", path);
    backup(m, p);
    return unlink(p.c_str()) == 0 ? ResultSuccess : from_errno();
}
Result RenameFile(const char* from, const char* to) {
    Mount m;
    std::string a = host_path(from, &m), b = host_path(to);
    if (m.read_only) return kWriteNotPermitted;
    if (a.empty() || b.empty()) return kPathNotFound;
    // Nintendo no pisa un destino que exista (rename sí): PathAlreadyExists.
    if (access(b.c_str(), F_OK) == 0) return kPathAlreadyExists;
    return rename(a.c_str(), b.c_str()) == 0 ? ResultSuccess : from_errno();
}
Result GetEntryType(DirectoryEntryType* out, const char* path) {
    std::string p = host_path(path);
    struct stat st;
    if (p.empty() || stat(p.c_str(), &st) != 0) return kPathNotFound;
    *out = S_ISDIR(st.st_mode) ? DirectoryEntryType_Directory : DirectoryEntryType_File;
    return ResultSuccess;
}

Result CreateDirectory(const char* path) {
    Mount m;
    std::string p = host_path(path, &m);
    if (m.read_only) return kWriteNotPermitted;
    if (p.empty()) return kPathNotFound;
    return mkdir(p.c_str(), 0775) == 0 ? ResultSuccess : from_errno();
}
// Solo una carpeta vacía, como en la consola (lo recursivo es otra función, que el juego no usa).
Result DeleteDirectory(const char* path) {
    Mount m;
    std::string p = host_path(path, &m);
    if (m.read_only) return kWriteNotPermitted;
    if (p.empty()) return kPathNotFound;
    return rmdir(p.c_str()) == 0 ? ResultSuccess : from_errno();
}

Result OpenDirectory(DirectoryHandle* out, const char* path, int mode) {
    std::string p = host_path(path);
    DIR* d = p.empty() ? nullptr : opendir(p.c_str());
    if (!d) {
        printf("[fs] no existe la carpeta: %s\n", path);
        return kPathNotFound;
    }
    auto* dir = new Directory;
    while (dirent* e = readdir(d)) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        struct stat st;
        if (stat((p + "/" + e->d_name).c_str(), &st) != 0) continue;
        bool is_dir = S_ISDIR(st.st_mode);
        if (!(mode & (is_dir ? kDirOpenDirs : kDirOpenFiles))) continue;
        DirectoryEntry entry{};
        snprintf(entry.name, sizeof entry.name, "%s", e->d_name);
        entry.type = is_dir ? DirectoryEntryType_Directory : DirectoryEntryType_File;
        entry.size = is_dir ? 0 : st.st_size;
        dir->entries.push_back(entry);
    }
    closedir(d);
    out->handle = dir;
    return ResultSuccess;
}
void CloseDirectory(DirectoryHandle h) { delete static_cast<Directory*>(h.handle); }
Result GetDirectoryEntryCount(int64_t* out, DirectoryHandle h) {
    *out = static_cast<Directory*>(h.handle)->entries.size();
    return ResultSuccess;
}
Result ReadDirectory(int64_t* out, DirectoryEntry* entries, DirectoryHandle h, int64_t max) {
    auto* dir = static_cast<Directory*>(h.handle);
    int64_t n = 0;
    while (n < max && dir->next < dir->entries.size()) entries[n++] = dir->entries[dir->next++];
    *out = n;
    return ResultSuccess;
}


// --- Lo que añade Disco Elysium (Unity) ---

bool IsMounted(const char* name) {
    std::lock_guard lock(g_mounts_m);
    return name && g_mounts.count(name);
}
Result EnableGlobalFileDataCache(void*, size_t) { return ResultSuccess; }
void DisableGlobalFileDataCache() {}
Result ReadFile(FileHandle h, int64_t offset, void* buffer, size_t size, const ReadOption&) {
    return ReadFile(h, offset, buffer, size);
}
Result ReadFile(size_t* out, FileHandle h, int64_t offset, void* buffer, size_t size, const ReadOption&) {
    return ReadFile(out, h, offset, buffer, size);
}
int GetFileOpenMode(FileHandle h) { return static_cast<File*>(h.handle)->mode; }
Result Commit(const char* const* names, int count) {
    for (int k = 0; k < count; k++)
        if (Result r = Commit(names[k]); r.value) return r;
    return ResultSuccess;
}

namespace {

// Borra lo que hay dentro de dir (y dir también si also_dir). Cada archivo pasa antes por backup, como DeleteFile.
Result remove_tree(const char* path, bool also_dir) {
    Mount m;
    const std::string root = host_path(path, &m);
    if (m.read_only) return kWriteNotPermitted;
    if (root.empty()) return kPathNotFound;
    printf("[fs] borra el árbol %s%s\n", path, also_dir ? "" : " (solo el contenido)");
    std::function<bool(const std::string&)> clean = [&](const std::string& dir) {
        DIR* d = opendir(dir.c_str());
        if (!d) return false;
        while (const dirent* e = readdir(d)) {
            if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
            const std::string p = dir + "/" + e->d_name;
            struct stat st;
            if (lstat(p.c_str(), &st) != 0) continue;
            if (S_ISDIR(st.st_mode)) {
                clean(p);
                rmdir(p.c_str());
            } else {
                backup(m, p);
                unlink(p.c_str());
            }
        }
        closedir(d);
        return true;
    };
    if (!clean(root)) return from_errno();
    if (also_dir && rmdir(root.c_str()) != 0) return from_errno();
    return ResultSuccess;
}

}  // namespace

Result DeleteDirectoryRecursively(const char* path) { return remove_tree(path, true); }
Result CleanDirectoryRecursively(const char* path) { return remove_tree(path, false); }
Result RenameDirectory(const char* from, const char* to) {
    Mount m;
    std::string a = host_path(from, &m), b = host_path(to);
    if (m.read_only) return kWriteNotPermitted;
    if (a.empty() || b.empty()) return kPathNotFound;
    if (access(b.c_str(), F_OK) == 0) return kPathAlreadyExists;
    return rename(a.c_str(), b.c_str()) == 0 ? ResultSuccess : from_errno();
}

}  // namespace nn::fs

// GOD EATER 3 keeps its files in PK archives, found by a hash of the path, so a loose file in a mod's romfs/ is never
// asked for by its own path. loader/ge3_mods.cpp sends every path the game opens (main+0x10607c0 and +0x1061a20, after
// they're made "resource/..." with '/' and the language) through nnsdk_mod_redirect first: one a mod has becomes
// "rom:/<the mod's path>", which isn't in any archive, so the game opens it from the romfs as a file of its own
// (as its own test/ folder does, main+0x1062030) and host_path takes it from the mod. Case doesn't count (PC mods come
// from Windows); the first mod by folder name wins for a file two have. Read once (from the next start, as host_path).
namespace {

struct ModIndex {
    std::map<std::string, std::string> files;  // lower-case "resource/..." -> the mod's own spelling
    std::map<uint32_t, std::string> by_hash;    // resource/pkhash/<8 hex digits>[.ext]: the archive entry it replaces
    size_t pc_only = 0;                         // resource/target/win/...: the PC's formats, not the Switch's
};

// The archives' key for a path (the .pkh files hold only these): CRC-32 with the polynomial 0x04C11DB7, not reflected,
// starting at ~0 and inverted at the end (CRC-32/BZIP2), over the path the game asks for (main+0x1060884, table at
// main+0x187dfd8), as nnsdk_mod_redirect gets it.
uint32_t archive_hash(const char* path) {
    static const auto table = [] {
        std::array<uint32_t, 256> t{};
        for (uint32_t i = 0; i < 256; i++) {
            uint32_t c = i << 24;
            for (int k = 0; k < 8; k++) c = c & 0x80000000u ? (c << 1) ^ 0x04C11DB7u : c << 1;
            t[i] = c;
        }
        return t;
    }();
    uint32_t c = 0xFFFFFFFFu;
    for (const unsigned char* p = reinterpret_cast<const unsigned char*>(path); *p; p++)
        c = table[(c >> 24) ^ *p] ^ (c << 8);
    return ~c;
}

std::string lower(std::string s) {
    for (char& c : s) c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
    return s;
}

void index_tree(const std::string& root, const std::string& rel, ModIndex& index) {
    DIR* d = opendir((root + "/" + rel).c_str());
    if (!d) return;
    while (const dirent* e = readdir(d)) {
        if (e->d_name[0] == '.') continue;
        const std::string r = rel + "/" + e->d_name;
        struct stat st;
        if (stat((root + "/" + r).c_str(), &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) {
            index_tree(root, r, index);
        } else if (S_ISREG(st.st_mode)) {
            const std::string key = lower(r);
            // A file named by the archive entry it replaces, for files whose path isn't known (GOD EATER 3's .pkh
            // index has only hashes): resource/pkhash/0123abcd.u16
            static constexpr char kHashDir[] = "resource/pkhash/";
            if (key.rfind(kHashDir, 0) == 0 && key.find('/', sizeof kHashDir - 1) == std::string::npos) {
                const std::string name = key.substr(sizeof kHashDir - 1);
                char* end = nullptr;
                const unsigned long h = strtoul(name.substr(0, 8).c_str(), &end, 16);
                if (name.size() >= 8 && end && *end == 0 && (name.size() == 8 || name[8] == '.'))
                    index.by_hash.emplace(static_cast<uint32_t>(h), r);
                continue;
            }
            if (key.rfind("resource/target/win/", 0) == 0) index.pc_only++;
            else index.files.emplace(key, r);
        }
    }
    closedir(d);
}

const ModIndex& mod_index() {
    static const ModIndex index = [] {
        ModIndex i;
        for (const std::string& root : mod_roots()) index_tree(root, "resource", i);
        if (!i.by_hash.empty()) printf("[mods] %zu archive entr(y/ies) replaced by hash (resource/pkhash/)\n", i.by_hash.size());
        if (!i.files.empty() || i.pc_only)
            printf("[mods] %zu file(s) the game will take from mods%s\n", i.files.size(),
                   i.pc_only ? (", " + std::to_string(i.pc_only) +
                                " left out (resource/target/win/: PC textures and models, not the Switch's)").c_str()
                             : "");
        return i;
    }();
    return index;
}

}  // namespace

extern "C" __attribute__((visibility("default"))) size_t nnsdk_mod_file_count() {
    return mod_index().files.size() + mod_index().by_hash.size();
}

// path: the game's 256-byte buffer, "resource/..."
extern "C" __attribute__((visibility("default"))) void nnsdk_mod_redirect(char* path) {
    const ModIndex& index = mod_index();
    if (index.files.empty() && index.by_hash.empty()) return;
    const std::string* from = nullptr;
    if (!index.files.empty() && strncmp(path, "resource/", 9) == 0) {
        auto it = index.files.find(lower(path));
        if (it != index.files.end()) from = &it->second;
    }
    if (!from && !index.by_hash.empty()) {
        auto it = index.by_hash.find(archive_hash(path));
        if (it != index.by_hash.end()) from = &it->second;
    }
    if (!from || from->size() + 5 >= 256) return;
    static std::atomic<int> logged{0};
    if (logged++ < 64) printf("[mods] %s from a mod (%s)\n", path, from->c_str());
    memcpy(path, "rom:/", 5);
    memcpy(path + 5, from->c_str(), from->size() + 1);
}

namespace nnsdk {

// Para libc_file.cpp: la libc del juego también abre rutas "montaje:/..." (librerías de terceros).
std::string fs_host_path(const char* path) { return host_path(path); }

}  // namespace nnsdk
