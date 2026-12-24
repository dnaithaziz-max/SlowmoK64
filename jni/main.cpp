#include <mod/amlmod.h>
#include <mod/logger.h>
#define STB_IMAGE_IMPLEMENTATION
#include "stb_image.h"
#include <dlfcn.h>
#include <atomic>
#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <pthread.h>
#include <string>
#include <strings.h>
#include <unistd.h>

MYMOD(net.custom.kissslowmo, KissSlowMo, 1.0, Custom)

constexpr float kBtnNormX      = 0.855f;
constexpr float kBtnNormY      = 0.425f;
constexpr float kBtnRadiusNorm = 0.068f;
constexpr float kSlowMoScale   = 0.35f;

struct CRect { float left, bottom, right, top; };
struct CRGBA { uint8_t r, g, b, a; };
struct RwRaster;
struct RwTexture;
struct CSprite2d { RwTexture* m_pTexture; };

using RwRasterCreateFn = RwRaster* (*)(int, int, int, int);
using RwRasterLockFn = uint8_t* (*)(RwRaster*, uint8_t, int);
using RwRasterUnlockFn = void (*)(RwRaster*);
using RwTextureCreateFn = RwTexture* (*)(RwRaster*);

float*     pfTimeScale   = nullptr;
bool*      pbUserPause   = nullptr;
bool*      pbCodePause   = nullptr;
void*      (*FindPlayerPed)(int playerId)       = nullptr;
int        (*OS_ScreenGetWidth)()               = nullptr;
int        (*OS_ScreenGetHeight)()              = nullptr;
RwTexture* (*RwTextureRead)(const char* name, const char* maskName) = nullptr;
void*      (*TextureDatabaseRuntime_GetDatabase)(const char* name) = nullptr;
RwTexture* (*TextureDatabaseRuntime_GetTexture)(void* self, const char* name) = nullptr;
void       (*CSprite2d_Draw)(CSprite2d* self, const CRect& rect, const CRGBA& color) = nullptr;
void       (*CSprite2d_DrawFloats)(CSprite2d* self, float x1, float y1, float x2, float y2, const CRGBA& color) = nullptr;
void       (*CSprite2d_DrawRect)(const CRect& rect, const CRGBA& color) = nullptr;
RwRasterCreateFn  RwRasterCreate  = nullptr;
RwRasterLockFn    RwRasterLock    = nullptr;
RwRasterUnlockFn  RwRasterUnlock = nullptr;
RwTextureCreateFn RwTextureCreate = nullptr;

CSprite2d  g_KissSprite      { nullptr };
bool       g_bFallbackTried  = false;
bool       g_bSlowMo         = false;
bool       g_bDrawnThisFrame = false;
int        g_nButtonFingerId = -1;
FILE*      g_DebugLogs[2] = { nullptr, nullptr };
std::mutex g_DebugLogMutex;
std::atomic<bool> g_bInitialized{false};

inline std::string JoinPath(const char* directory, const char* filename);

void DebugLog(const char* format, ...) {
    char message[1024];
    va_list args;
    va_start(args, format);
    std::vsnprintf(message, sizeof(message), format, args);
    va_end(args);

    std::lock_guard<std::mutex> lock(g_DebugLogMutex);
    bool wroteLog = false;
    for (FILE* log : g_DebugLogs) {
        if (!log) continue;
        std::fprintf(log, "%s\n", message);
        std::fflush(log);
        wroteLog = true;
    }
    if (!wroteLog && logger) {
        logger->Info("%s", message);
    }
}

void OpenDebugLog() {
    constexpr const char* kExternalLogPath = "/sdcard/KissSlowMo.log";
    std::string dataLogPath;
    bool externalOpened;
    bool dataPathOpened;
    {
        std::lock_guard<std::mutex> lock(g_DebugLogMutex);
        if (!g_DebugLogs[0]) g_DebugLogs[0] = std::fopen(kExternalLogPath, "a");
        const char* amlDataPath = aml ? aml->GetDataPath() : nullptr;
        if (amlDataPath && amlDataPath[0]) {
            dataLogPath = std::string(amlDataPath) + "/KissSlowMo.log";
            if (dataLogPath != kExternalLogPath && !g_DebugLogs[1])
                g_DebugLogs[1] = std::fopen(dataLogPath.c_str(), "a");
        }
        externalOpened = g_DebugLogs[0] != nullptr;
        dataPathOpened = g_DebugLogs[1] != nullptr;
    }
    DebugLog("KissSlowMo startup; log paths: %s and %s",
             externalOpened ? kExternalLogPath : "external unavailable",
             dataPathOpened ? dataLogPath.c_str() : "AML data path unavailable");
}

void LogResolvedSymbol(const char* name, uintptr_t address) {
    DebugLog("symbol %-20s = %p", name, reinterpret_cast<void*>(address));
}

bool InstallHook(uintptr_t address, void* hookFunction, void** originalFunction,
                 const char* name) {
    if (!address) {
        DebugLog("hook   %-20s skipped: symbol missing", name);
        return false;
    }
    bool installed = aml->Hook(reinterpret_cast<void*>(address), hookFunction, originalFunction);
    DebugLog("hook   %-20s at %p: %s", name, reinterpret_cast<void*>(address),
             installed ? "installed" : "FAILED");
    return installed;
}

inline std::string JoinPath(const char* directory, const char* filename) {
    if (!directory || !directory[0]) return filename;
    std::string path(directory);
    if (path.back() != '/') path += '/';
    path += filename;
    return path;
}

RwTexture* LoadPngAtPath(const std::string& path) {
    if (!RwRasterCreate || !RwRasterLock || !RwRasterUnlock || !RwTextureCreate)
        return nullptr;

    int width = 0;
    int height = 0;
    int sourceChannels = 0;
    stbi_uc* pixels = stbi_load(path.c_str(), &width, &height, &sourceChannels, 4);
    if (!pixels) return nullptr;

    RwRaster* raster = RwRasterCreate(width, height, 32, 0x504);
    if (!raster) {
        stbi_image_free(pixels);
        return nullptr;
    }

    uint8_t* rasterPixels = RwRasterLock(raster, 0, 2);
    if (!rasterPixels) {
        stbi_image_free(pixels);
        return nullptr;
    }
    std::memcpy(rasterPixels, pixels, static_cast<size_t>(width) * height * 4);
    RwRasterUnlock(raster);
    stbi_image_free(pixels);
    return RwTextureCreate(raster);
}

RwTexture* LoadCustomPngTexture() {
    const char* roots[] = { aml->GetDataPath(), aml->GetConfigPath() };
    const char* names[] = { "KissSlowMo.png", "KissSlowMo.PNG" };
    for (const char* root : roots) {
        for (const char* name : names) {
            std::string path = JoinPath(root, name);
            if (RwTexture* texture = LoadPngAtPath(path)) {
                logger->Info("Loaded custom HUD texture from '%s'.", path.c_str());
                return texture;
            }
            if (root && root[0]) {
                path = JoinPath(root, "../mods/");
                path += name;
                if (RwTexture* texture = LoadPngAtPath(path)) {
                    logger->Info("Loaded custom HUD texture from '%s'.", path.c_str());
                    return texture;
                }
            }
        }
    }
    for (const char* name : names) {
        std::string path = JoinPath("../mods", name);
        if (RwTexture* texture = LoadPngAtPath(path)) {
            logger->Info("Loaded custom HUD texture from '%s'.", path.c_str());
            return texture;
        }
    }
    logger->Info("No custom KissSlowMo.png found; using the built-in HUD texture.");
    return nullptr;
}

inline bool IsGameplayActive() {
    if (pbUserPause && *pbUserPause) return false;
    if (pbCodePause && *pbCodePause) return false;
    if (FindPlayerPed && !FindPlayerPed(-1)) return false;
    return true;
}

inline void GetButtonScreenBounds(float& outCx, float& outCy, float& outRadius) {
    int w = OS_ScreenGetWidth  ? OS_ScreenGetWidth()  : 1920;
    int h = OS_ScreenGetHeight ? OS_ScreenGetHeight() : 1080;
    if (w <= 0) w = 1920;
    if (h <= 0) h = 1080;
    outCx     = kBtnNormX * static_cast<float>(w);
    outCy     = kBtnNormY * static_cast<float>(h);
    outRadius = kBtnRadiusNorm * static_cast<float>(h);
}

inline bool IsInsideButton(float x, float y) {
    float cx, cy, r;
    GetButtonScreenBounds(cx, cy, r);
    float dx = x - cx;
    float dy = y - cy;
    return (dx * dx + dy * dy) <= (r * r);
}

inline void DrawKissButton() {
    if (!IsGameplayActive()) return;
    if (!g_KissSprite.m_pTexture && !g_bFallbackTried && RwTextureRead) {
        g_bFallbackTried = true;
        g_KissSprite.m_pTexture = RwTextureRead("kiss", nullptr);
        if (!g_KissSprite.m_pTexture)
            g_KissSprite.m_pTexture = RwTextureRead("hud_kiss", nullptr);
        DebugLog("built-in HUD texture fallback: %s",
                 g_KissSprite.m_pTexture ? "loaded" : "unavailable");
    }
    float cx, cy, r;
    GetButtonScreenBounds(cx, cy, r);
    CRect rect { cx - r, cy + r, cx + r, cy - r };
    CRGBA color = g_bSlowMo ? CRGBA { 90, 225, 255, 250 } : CRGBA { 255, 255, 255, 225 };
    if (g_KissSprite.m_pTexture) {
        if (CSprite2d_Draw) {
            CSprite2d_Draw(&g_KissSprite, rect, color);
            return;
        }
        if (CSprite2d_DrawFloats) {
            CSprite2d_DrawFloats(&g_KissSprite, rect.left, rect.bottom, rect.right, rect.top, color);
            return;
        }
    }
    if (CSprite2d_DrawRect) {
        CSprite2d_DrawRect(rect, color);
    }
}

inline void DrawKissButtonOnce() {
    if (g_bDrawnThisFrame) return;
    g_bDrawnThisFrame = true;
    DrawKissButton();
}

DECL_HOOK(RwTexture*, TexDB_GetTexture, void* self, const char* name) {
    RwTexture* tex = TexDB_GetTexture(self, name);
    if (tex && name && !g_KissSprite.m_pTexture) {
        if (strcasecmp(name, "kiss") == 0 || strcasecmp(name, "hud_kiss") == 0) {
            g_KissSprite.m_pTexture = tex;
            logger->Info("Captured HUD texture '%s' (%p) during TexDB load.", name, tex);
        }
    }
    return tex;
}

DECL_HOOKv(TouchInterface_Update, void* self) {
    TouchInterface_Update(self);
    g_bDrawnThisFrame = false;
    if (!pfTimeScale) return;
    *pfTimeScale = g_bSlowMo && IsGameplayActive() ? kSlowMoScale : 1.0f;
}

DECL_HOOKv(TouchInterface_DrawAllBool, void* self, bool bDrawAll) {
    TouchInterface_DrawAllBool(self, bDrawAll);
    DrawKissButtonOnce();
}

DECL_HOOKv(TouchInterface_DrawAllVoid, void* self) {
    TouchInterface_DrawAllVoid(self);
    DrawKissButtonOnce();
}

DECL_HOOKv(Hud_Draw, void* self) {
    Hud_Draw(self);
    DrawKissButtonOnce();
}

DECL_HOOKv(AND_TouchEvent, int action, int fingerId, int x, int y) {
    if (!IsGameplayActive()) {
        g_nButtonFingerId = -1;
        AND_TouchEvent(action, fingerId, x, y);
        return;
    }
    int maskedAction = action & 0xFF;
    float fx = static_cast<float>(x);
    float fy = static_cast<float>(y);
    if (maskedAction == 0 || maskedAction == 5) {
        if (IsInsideButton(fx, fy)) {
            g_nButtonFingerId = fingerId;
            g_bSlowMo = !g_bSlowMo;
            return;
        }
    } else if (maskedAction == 3) {
        g_nButtonFingerId = -1;
    } else if (fingerId == g_nButtonFingerId) {
        if (maskedAction == 1 || maskedAction == 6) g_nButtonFingerId = -1;
        return;
    }
    AND_TouchEvent(action, fingerId, x, y);
}

ON_MOD_PRELOAD() { logger->SetTag("KissSlowMo"); }

void InitPluginOnce() {
    OpenDebugLog();
    DebugLog("InitPluginOnce invoked");
    if (g_bInitialized.load()) {
        DebugLog("mod hook setup already attempted; skipping duplicate entry");
        return;
    }
    if (!aml) {
        DebugLog("AML interface not available yet; waiting for another setup attempt");
        return;
    }
    void* hGTASA = aml->GetLibHandle("libGTASA.so");
    DebugLog("library libGTASA.so handle = %p", hGTASA);
    if (!hGTASA) {
        DebugLog("libGTASA.so handle not available yet");
        return;
    }
    bool expected = false;
    if (!g_bInitialized.compare_exchange_strong(expected, true)) {
        DebugLog("another entry point already started mod hook setup");
        return;
    }

    DebugLog("mod hook setup started; package-specific game gating is disabled");
    uintptr_t symTimeScale      = aml->GetSym(hGTASA, "_ZN6CTimer12ms_fTimeScaleE");
    uintptr_t symUserPause      = aml->GetSym(hGTASA, "_ZN6CTimer11m_UserPauseE");
    uintptr_t symCodePause      = aml->GetSym(hGTASA, "_ZN6CTimer11m_CodePauseE");
    uintptr_t symFindPlayerPed  = aml->GetSym(hGTASA, "_Z13FindPlayerPedi");
    uintptr_t symScreenWidth    = aml->GetSym(hGTASA, "_Z17OS_ScreenGetWidthv");
    uintptr_t symScreenHeight   = aml->GetSym(hGTASA, "_Z18OS_ScreenGetHeightv");
    uintptr_t symTextureRead    = aml->GetSym(hGTASA, "_Z13RwTextureReadPKcS0_");
    uintptr_t symGetDatabase   = aml->GetSym(hGTASA, "_ZN22TextureDatabaseRuntime11GetDatabaseEPKc");
    uintptr_t symTexGet        = aml->GetSym(hGTASA, "_ZN22TextureDatabaseRuntime10GetTextureEPKc");
    uintptr_t symSpriteDraw     = aml->GetSym(hGTASA, "_ZN9CSprite2d4DrawERK5CRectRK5CRGBA");
    uintptr_t symSpriteDrawFlt  = aml->GetSym(hGTASA, "_ZN9CSprite2d4DrawEffffRK5CRGBA");
    uintptr_t symSpriteDrawRect = aml->GetSym(hGTASA, "_ZN9CSprite2d8DrawRectERK5CRectRK5CRGBA");
    LogResolvedSymbol("CTimer::ms_fTimeScale", symTimeScale);
    LogResolvedSymbol("CTimer::m_UserPause", symUserPause);
    LogResolvedSymbol("CTimer::m_CodePause", symCodePause);
    LogResolvedSymbol("FindPlayerPed", symFindPlayerPed);
    LogResolvedSymbol("OS_ScreenGetWidth", symScreenWidth);
    LogResolvedSymbol("OS_ScreenGetHeight", symScreenHeight);
    LogResolvedSymbol("RwTextureRead", symTextureRead);
    LogResolvedSymbol("TextureDatabaseRuntime::GetDatabase", symGetDatabase);
    LogResolvedSymbol("TextureDatabaseRuntime::GetTexture", symTexGet);
    LogResolvedSymbol("CSprite2d::Draw", symSpriteDraw);
    LogResolvedSymbol("CSprite2d::DrawFloats", symSpriteDrawFlt);
    LogResolvedSymbol("CSprite2d::DrawRect", symSpriteDrawRect);
    pfTimeScale          = reinterpret_cast<float*>(symTimeScale);
    pbUserPause          = reinterpret_cast<bool*>(symUserPause);
    pbCodePause          = reinterpret_cast<bool*>(symCodePause);
    FindPlayerPed        = reinterpret_cast<void*(*)(int)>(symFindPlayerPed);
    OS_ScreenGetWidth    = reinterpret_cast<int(*)()>(symScreenWidth);
    OS_ScreenGetHeight   = reinterpret_cast<int(*)()>(symScreenHeight);
    RwTextureRead        = reinterpret_cast<RwTexture*(*)(const char*, const char*)>(symTextureRead);
    TextureDatabaseRuntime_GetDatabase =
        reinterpret_cast<void*(*)(const char*)>(symGetDatabase);
    TextureDatabaseRuntime_GetTexture =
        reinterpret_cast<RwTexture*(*)(void*, const char*)>(symTexGet);
    CSprite2d_Draw       = reinterpret_cast<void(*)(CSprite2d*, const CRect&, const CRGBA&)>(symSpriteDraw);
    CSprite2d_DrawFloats = reinterpret_cast<void(*)(CSprite2d*, float, float, float, float, const CRGBA&)>(symSpriteDrawFlt);
    CSprite2d_DrawRect   = reinterpret_cast<void(*)(const CRect&, const CRGBA&)>(symSpriteDrawRect);
    uintptr_t symRasterCreate  = aml->GetSym(hGTASA, "_Z14RwRasterCreateiiii");
    uintptr_t symRasterLock    = aml->GetSym(hGTASA, "_Z12RwRasterLockP8RwRasterhi");
    uintptr_t symRasterUnlock  = aml->GetSym(hGTASA, "_Z14RwRasterUnlockP8RwRaster");
    uintptr_t symTextureCreate = aml->GetSym(hGTASA, "_Z15RwTextureCreateP8RwRaster");
    LogResolvedSymbol("RwRasterCreate", symRasterCreate);
    LogResolvedSymbol("RwRasterLock", symRasterLock);
    LogResolvedSymbol("RwRasterUnlock", symRasterUnlock);
    LogResolvedSymbol("RwTextureCreate", symTextureCreate);
    RwRasterCreate  = reinterpret_cast<RwRasterCreateFn>(symRasterCreate);
    RwRasterLock    = reinterpret_cast<RwRasterLockFn>(symRasterLock);
    RwRasterUnlock  = reinterpret_cast<RwRasterUnlockFn>(symRasterUnlock);
    RwTextureCreate = reinterpret_cast<RwTextureCreateFn>(symTextureCreate);

    uintptr_t symUpdate      = aml->GetSym(hGTASA, "_ZN15CTouchInterface6UpdateEv");
    uintptr_t symDrawAllBool = aml->GetSym(hGTASA, "_ZN15CTouchInterface7DrawAllEb");
    uintptr_t symDrawAllVoid = aml->GetSym(hGTASA, "_ZN15CTouchInterface7DrawAllEv");
    uintptr_t symTouch       = aml->GetSym(hGTASA, "_Z14AND_TouchEventiiii");
    uintptr_t symHudDraw     = aml->GetSym(hGTASA, "_ZN4CHud4DrawEv");
    LogResolvedSymbol("CTouchInterface::Update", symUpdate);
    LogResolvedSymbol("CTouchInterface::DrawAll(bool)", symDrawAllBool);
    LogResolvedSymbol("CTouchInterface::DrawAll()", symDrawAllVoid);
    LogResolvedSymbol("AND_TouchEvent", symTouch);
    LogResolvedSymbol("CHud::Draw", symHudDraw);

    if (!pfTimeScale || !symUpdate || (!symDrawAllBool && !symDrawAllVoid) || !symTouch || !symHudDraw) {
        DebugLog("ERROR: one or more critical time, touch, or HUD symbols are missing");
        logger->Error("Missing critical v2.10 symbols!");
        return;
    }
    g_KissSprite.m_pTexture = LoadCustomPngTexture();
    if (!g_KissSprite.m_pTexture && TextureDatabaseRuntime_GetDatabase &&
        TextureDatabaseRuntime_GetTexture) {
        void* mobileDatabase = TextureDatabaseRuntime_GetDatabase("mobile");
        DebugLog("TextureDatabaseRuntime::GetDatabase(\"mobile\") = %p", mobileDatabase);
        if (mobileDatabase)
            g_KissSprite.m_pTexture =
                TextureDatabaseRuntime_GetTexture(mobileDatabase, "kiss");
    }
    if (!g_KissSprite.m_pTexture && RwTextureRead) {
        g_bFallbackTried = true;
        g_KissSprite.m_pTexture = RwTextureRead("kiss", nullptr);
        if (!g_KissSprite.m_pTexture)
            g_KissSprite.m_pTexture = RwTextureRead("hud_kiss", nullptr);
        DebugLog("built-in RwTextureRead fallback: %s",
                 g_KissSprite.m_pTexture ? "loaded" : "unavailable");
    }

    bool texGetHooked = symTexGet &&
        InstallHook(symTexGet, reinterpret_cast<void*>(&HookOf_TexDB_GetTexture),
                    reinterpret_cast<void**>(&TexDB_GetTexture), "TexDB_GetTexture");
    if (!symTexGet) DebugLog("hook   TexDB_GetTexture skipped: symbol missing");
    bool updateHooked =
        InstallHook(symUpdate, reinterpret_cast<void*>(&HookOf_TouchInterface_Update),
                    reinterpret_cast<void**>(&TouchInterface_Update), "TouchInterface_Update");
    bool drawAllHooked = false;
    if (symDrawAllBool) {
        drawAllHooked =
            InstallHook(symDrawAllBool, reinterpret_cast<void*>(&HookOf_TouchInterface_DrawAllBool),
                        reinterpret_cast<void**>(&TouchInterface_DrawAllBool), "TouchInterface_DrawAll(bool)");
    } else if (symDrawAllVoid) {
        drawAllHooked =
            InstallHook(symDrawAllVoid, reinterpret_cast<void*>(&HookOf_TouchInterface_DrawAllVoid),
                        reinterpret_cast<void**>(&TouchInterface_DrawAllVoid), "TouchInterface_DrawAll()");
    }
    bool hudHooked =
        InstallHook(symHudDraw, reinterpret_cast<void*>(&HookOf_Hud_Draw),
                    reinterpret_cast<void**>(&Hud_Draw), "CHud::Draw");
    bool touchHooked =
        InstallHook(symTouch, reinterpret_cast<void*>(&HookOf_AND_TouchEvent),
                    reinterpret_cast<void**>(&AND_TouchEvent), "AND_TouchEvent");

    DebugLog("hook summary: texture=%s update=%s drawAll=%s hud=%s touch=%s",
             texGetHooked ? "yes" : "no", updateHooked ? "yes" : "no",
             drawAllHooked ? "yes" : "no", hudHooked ? "yes" : "no",
             touchHooked ? "yes" : "no");
    if (!updateHooked || !drawAllHooked || !hudHooked || !touchHooked) {
        DebugLog("ERROR: one or more required hooks failed");
        logger->Error("One or more critical KissSlowMo hooks failed!");
        return;
    }
    DebugLog("KissSlowMo initialized successfully for GTA SA Mobile v2.10 arm64-v8a");
    logger->Info("KissSlowMo v1.0 (arm64-v8a) initialized successfully!");
}

ON_MOD_LOAD() {
    InitPluginOnce();
}

void* AmlFallbackThread(void*) {
    OpenDebugLog();
    DebugLog("constructor fallback thread started");
    for (int attempt = 0; attempt < 25 && !g_bInitialized.load(); ++attempt) {
        void* gameLibrary = dlopen("libGTASA.so", RTLD_NOLOAD | RTLD_NOW);
        if (gameLibrary) {
            DebugLog("constructor fallback found libGTASA.so on attempt %d", attempt + 1);
            dlclose(gameLibrary);
            if (!g_bInitialized.load() && aml) InitPluginOnce();
            if (g_bInitialized.load()) break;
        }
        if (!g_bInitialized.load()) usleep(200000);
    }
    if (!g_bInitialized.load())
        DebugLog("constructor fallback finished without initializing the plugin");
    DebugLog("constructor fallback thread exiting");
    return nullptr;
}

__attribute__((constructor)) static void StartAmlFallbackThread() {
    pthread_t thread;
    int result = pthread_create(&thread, nullptr, AmlFallbackThread, nullptr);
    if (result != 0) {
        DebugLog("failed to start constructor fallback thread: %d", result);
        return;
    }
    result = pthread_detach(thread);
    DebugLog("constructor fallback thread %s", result == 0 ? "detached" : "detach failed");
}
