#include <mod/amlmod.h>
#include <mod/logger.h>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <strings.h>

MYMOD(net.custom.kissslowmo, KissSlowMo, 1.0, Custom)

constexpr float kBtnNormX      = 0.855f;
constexpr float kBtnNormY      = 0.425f;
constexpr float kBtnRadiusNorm = 0.068f;
constexpr float kSlowMoScale   = 0.35f;

struct CRect { float left, bottom, right, top; };
struct CRGBA { uint8_t r, g, b, a; };
struct RwTexture;
struct CSprite2d { RwTexture* m_pTexture; };

float*     pfTimeScale   = nullptr;
bool*      pbUserPause   = nullptr;
bool*      pbCodePause   = nullptr;
void*      (*FindPlayerPed)(int playerId)       = nullptr;
int        (*OS_ScreenGetWidth)()               = nullptr;
int        (*OS_ScreenGetHeight)()              = nullptr;
RwTexture* (*RwTextureRead)(const char* name, const char* maskName) = nullptr;
void       (*CSprite2d_Draw)(CSprite2d* self, const CRect& rect, const CRGBA& color) = nullptr;
void       (*CSprite2d_DrawFloats)(CSprite2d* self, float x1, float y1, float x2, float y2, const CRGBA& color) = nullptr;
void       (*CSprite2d_DrawRect)(const CRect& rect, const CRGBA& color) = nullptr;

CSprite2d  g_KissSprite      { nullptr };
bool       g_bFallbackTried  = false;
bool       g_bSlowMo         = false;
int        g_nButtonFingerId = -1;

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
    }
    float cx, cy, r;
    GetButtonScreenBounds(cx, cy, r);
    CRect rect { cx - r, cy + r, cx + r, cy - r };
    CRGBA color = g_bSlowMo ? CRGBA { 90, 225, 255, 250 } : CRGBA { 255, 255, 255, 225 };
    if (g_KissSprite.m_pTexture) {
        if (CSprite2d_Draw) CSprite2d_Draw(&g_KissSprite, rect, color);
        else if (CSprite2d_DrawFloats) CSprite2d_DrawFloats(&g_KissSprite, rect.left, rect.bottom, rect.right, rect.top, color);
    } else if (CSprite2d_DrawRect) {
        CSprite2d_DrawRect(rect, color);
    }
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
    if (!pfTimeScale) return;
    if (IsGameplayActive()) *pfTimeScale = g_bSlowMo ? kSlowMoScale : 1.0f;
    else if (g_bSlowMo) *pfTimeScale = 1.0f;
}

DECL_HOOKv(TouchInterface_DrawAllBool, void* self, bool bDrawAll) {
    TouchInterface_DrawAllBool(self, bDrawAll);
    DrawKissButton();
}

DECL_HOOKv(TouchInterface_DrawAllVoid, void* self) {
    TouchInterface_DrawAllVoid(self);
    DrawKissButton();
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

ON_MOD_LOAD() {
    void* hGTASA = aml->GetLibHandle("libGTASA.so");
    if (!hGTASA) { logger->Error("libGTASA.so handle not found!"); return; }
    pfTimeScale          = reinterpret_cast<float*>(aml->GetSym(hGTASA, "_ZN6CTimer12ms_fTimeScaleE"));
    pbUserPause          = reinterpret_cast<bool*>(aml->GetSym(hGTASA, "_ZN6CTimer11m_UserPauseE"));
    pbCodePause          = reinterpret_cast<bool*>(aml->GetSym(hGTASA, "_ZN6CTimer11m_CodePauseE"));
    FindPlayerPed        = reinterpret_cast<void*(*)(int)>(aml->GetSym(hGTASA, "_Z13FindPlayerPedi"));
    OS_ScreenGetWidth    = reinterpret_cast<int(*)()>(aml->GetSym(hGTASA, "_Z17OS_ScreenGetWidthv"));
    OS_ScreenGetHeight   = reinterpret_cast<int(*)()>(aml->GetSym(hGTASA, "_Z18OS_ScreenGetHeightv"));
    RwTextureRead        = reinterpret_cast<RwTexture*(*)(const char*, const char*)>(aml->GetSym(hGTASA, "_Z13RwTextureReadPKcS0_"));
    CSprite2d_Draw       = reinterpret_cast<void(*)(CSprite2d*, const CRect&, const CRGBA&)>(aml->GetSym(hGTASA, "_ZN9CSprite2d4DrawERK5CRectRK5CRGBA"));
    CSprite2d_DrawFloats = reinterpret_cast<void(*)(CSprite2d*, float, float, float, float, const CRGBA&)>(aml->GetSym(hGTASA, "_ZN9CSprite2d4DrawEffffRK5CRGBA"));
    CSprite2d_DrawRect   = reinterpret_cast<void(*)(const CRect&, const CRGBA&)>(aml->GetSym(hGTASA, "_ZN9CSprite2d8DrawRectERK5CRectRK5CRGBA"));

    uintptr_t symTexGet      = aml->GetSym(hGTASA, "_ZN22TextureDatabaseRuntime10GetTextureEPKc");
    uintptr_t symUpdate      = aml->GetSym(hGTASA, "_ZN15CTouchInterface6UpdateEv");
    uintptr_t symDrawAllBool = aml->GetSym(hGTASA, "_ZN15CTouchInterface7DrawAllEb");
    uintptr_t symDrawAllVoid = aml->GetSym(hGTASA, "_ZN15CTouchInterface7DrawAllEv");
    uintptr_t symTouch       = aml->GetSym(hGTASA, "_Z14AND_TouchEventiiii");

    if (!pfTimeScale || !symUpdate || (!symDrawAllBool && !symDrawAllVoid) || !symTouch) {
        logger->Error("Missing critical v2.10 symbols!");
        return;
    }
    if (symTexGet) HOOK(TexDB_GetTexture, symTexGet);
    HOOK(TouchInterface_Update, symUpdate);
    if (symDrawAllBool) HOOK(TouchInterface_DrawAllBool, symDrawAllBool);
    else HOOK(TouchInterface_DrawAllVoid, symDrawAllVoid);
    HOOK(AND_TouchEvent, symTouch);
    logger->Info("KissSlowMo v1.0 (arm64-v8a) initialized successfully!");
}
