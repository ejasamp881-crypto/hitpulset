// HitPulse untuk GTA SA Android (AML). Port dari HitPulse.lua oleh pathtohell.
#include <mod/amlmod.h>
#include <android/log.h>
#include <dlfcn.h>
#include <time.h>
#include <stdint.h>
#include <algorithm>
#include <unordered_map>
#include <vector>

MYMOD(net.pathtohell.hitpulse, HitPulse, 1.0, pathtohell)

#define LOG(...) __android_log_print(ANDROID_LOG_INFO, "HitPulse", __VA_ARGS__)

// Konfigurasi (sama dengan versi Lua)
static const uint32_t COLOR = 0xFF0000;
static const float FADE_IN = 0.05f, FADE_OUT = 0.25f;
static const float MAX_STACK = 2.2f, STACK_BOOST = 0.55f;

// Struktur RenderWare; ukuran pointer otomatis menyesuaikan 32/64 bit
struct RwObject   { uint8_t type, subType, flags, privateFlags; void* parent; };
struct RwLink     { void* next; void* prev; };
struct RpGeometry { RwObject object; uint32_t flags; };
struct RpAtomic   { RwObject object; RwLink lFrame; void* sync; RpGeometry* geometry; };
struct RwRGBA     { uint8_t r, g, b, a; };
struct RpMaterial { void* texture; RwRGBA color; };

// Offset CEntity::m_pRwObject
#ifdef __aarch64__
static const uintptr_t OFS_RWOBJECT = 0x20;
#else
static const uintptr_t OFS_RWOBJECT = 0x18;
#endif
static const uint8_t  RW_CLUMP = 2;
static const uint32_t GEOM_MODULATE = 0x40;

typedef RpAtomic*   (*AtomicCB)(RpAtomic*, void*);
typedef RpMaterial* (*MaterialCB)(RpMaterial*, void*);
static void* (*ForAllAtomics)(void*, AtomicCB, void*);
static void* (*ForAllMaterials)(RpGeometry*, MaterialCB, void*);
static void* (*FindPlayerPed)(int);

struct Pulse { double time; float intensity; };
static std::unordered_map<void*, Pulse> pulses;
static std::vector<std::pair<RpMaterial*, RwRGBA>> savedColors;
static std::vector<std::pair<RpGeometry*, uint32_t>> savedFlags;

static double Now()
{
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec * 1e-9;
}

static float Smooth(float t) { return t * t * (3.0f - 2.0f * t); }

static float Intensity(void* ped)
{
    auto it = pulses.find(ped);
    if (it == pulses.end()) return 0.0f;

    float elapsed = (float)(Now() - it->second.time);
    float power = it->second.intensity;
    if (elapsed >= FADE_IN + FADE_OUT) { pulses.erase(it); return 0.0f; }
    if (elapsed < FADE_IN) return power * Smooth(elapsed / FADE_IN);
    return power * Smooth(1.0f - (elapsed - FADE_IN) / FADE_OUT);
}

static void AddPulse(void* ped)
{
    double now = Now();
    auto it = pulses.find(ped);
    if (it == pulses.end()) { pulses[ped] = {now, 1.0f}; return; }

    float remaining = std::max(0.0f, 1.0f - (float)(now - it->second.time) / (FADE_IN + FADE_OUT));
    it->second.intensity = std::min(MAX_STACK, it->second.intensity * remaining + STACK_BOOST);
    it->second.time = now;
}

static RpMaterial* TintMaterial(RpMaterial* mat, void* data)
{
    float s = *(float*)data;
    savedColors.push_back({mat, mat->color});
    // Campur warna asli menuju COLOR sebesar s
    auto mix = [s](uint8_t from, uint8_t to) { return (uint8_t)(from + (to - from) * s); };
    mat->color.r = mix(mat->color.r, (COLOR >> 16) & 0xFF);
    mat->color.g = mix(mat->color.g, (COLOR >> 8) & 0xFF);
    mat->color.b = mix(mat->color.b, COLOR & 0xFF);
    return mat;
}

static RpAtomic* TintAtomic(RpAtomic* atomic, void* data)
{
    RpGeometry* geo = atomic->geometry;
    if (!geo) return atomic;
    savedFlags.push_back({geo, geo->flags});
    geo->flags |= GEOM_MODULATE;
    ForAllMaterials(geo, TintMaterial, data);
    return atomic;
}

static void (*PedRender_orig)(void*);
static void PedRender_hook(void* ped)
{
    float s = std::min(1.0f, Intensity(ped));
    RwObject* obj = *(RwObject**)((uintptr_t)ped + OFS_RWOBJECT);
    if (s < 0.005f || !obj || obj->type != RW_CLUMP) { PedRender_orig(ped); return; }

    savedColors.clear();
    savedFlags.clear();
    ForAllAtomics(obj, TintAtomic, &s);

    PedRender_orig(ped);

    // Kembalikan dari belakang, aman untuk material/geometry yang dipakai bersama
    for (auto it = savedColors.rbegin(); it != savedColors.rend(); ++it) it->first->color = it->second;
    for (auto it = savedFlags.rbegin(); it != savedFlags.rend(); ++it) it->first->flags = it->second;
}

// CPedDamageResponseCalculator: field pertama adalah entity penyerang
static void (*Damage_orig)(void*, void*, void*, bool);
static void Damage_hook(void* calc, void* ped, void* response, bool speak)
{
    void* damager = *(void**)calc;
    void* player = FindPlayerPed(-1);
    if (ped && player && damager == player && ped != player) AddPulse(ped);
    Damage_orig(calc, ped, response, speak);
}

ON_MOD_LOAD()
{
    void* game = dlopen("libGTASA.so", RTLD_NOW);
    if (!game) { LOG("libGTASA.so tidak ditemukan"); return; }

    void* render = dlsym(game, "_ZN4CPed6RenderEv");
    void* damage = dlsym(game, "_ZN28CPedDamageResponseCalculator21ComputeDamageResponseEP4CPedR18CPedDamageResponseb");
    *(void**)&FindPlayerPed   = dlsym(game, "_Z13FindPlayerPedi");
    *(void**)&ForAllAtomics   = dlsym(game, "_Z18RpClumpForAllAtomicsP7RpClumpPFP8RpAtomicS2_PvES3_");
    *(void**)&ForAllMaterials = dlsym(game, "_Z25RpGeometryForAllMaterialsP10RpGeometryPFP10RpMaterialS2_PvES3_");

    if (!render || !damage || !FindPlayerPed || !ForAllAtomics || !ForAllMaterials)
    {
        LOG("Simbol tidak lengkap, plugin tidak diaktifkan");
        return;
    }

    aml->Hook(render, (void*)PedRender_hook, (void**)&PedRender_orig);
    aml->Hook(damage, (void*)Damage_hook, (void**)&Damage_orig);
    LOG("HitPulse aktif");
}
