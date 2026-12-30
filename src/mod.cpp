#include "mods/service.hpp"
#include "mods/svc/hook.hpp"
#include "mods/svc/log.hpp"

// Game includes (Twilight Princess / Dusklight SDK v2.0.2)
#include "d/actor/d_a_alink.h"
#include "d/d_com_inf_game.h"
#include "d/d_cc_d.h"
#include "d/d_camera.h"
#include "f_op/f_op_actor_mng.h"
#include "m_Do/m_Do_controller_pad.h"
#include "m_Do/m_Do_ext.h"
#include "JSystem/JKernel/JKRHeap.h"
#include "JSystem/JKernel/JKRExpHeap.h"
#include "JSystem/J3DGraphAnimator/J3DModel.h"
#include "JSystem/J3DGraphBase/J3DMaterial.h"
#include "JSystem/J3DGraphLoader/J3DModelLoader.h"
#include "JSystem/J3DGraphLoader/J3DAnmLoader.h"
#include <cstdio>
#include <cstring>

DEFINE_MOD();

IMPORT_SERVICE(LogService, svc_log);
IMPORT_SERVICE(HookService, svc_hook);

// ==========================================
// HOOKS DO JOGO
// ==========================================
DEFINE_HOOK(&daAlink_c::execute, LinkExecute);
DEFINE_HOOK(&daAlink_c::draw, LinkDraw);

// ==========================================
// GRAVADOR INSTANTÂNEO DE DIAGNÓSTICO
// ==========================================
static void TraceCrashStep(const char* step) {
    std::FILE* f = std::fopen("susanoo_debug.txt", "a");
    if (f) {
        std::fprintf(f, "%s\n", step);
        std::fflush(f);
        std::fclose(f);
    }
}

// ==========================================
// ESTADOS E CONFIGURAÇÕES DO SUSANOO
// ==========================================
enum CombatStyle {
    STYLE_PUPPET_ZELDA = 0,
    STYLE_DEATH_SWORD  = 1
};

static bool g_isTransformed = false;
static bool g_isFlying = false;
static CombatStyle g_currentStyle = STYLE_PUPPET_ZELDA;

static int g_hitCounter = 0;
static int g_lastDamageTimer = 0;
static int g_transformHoldFrames = 0;
static bool g_transformToggledThisHold = false;
static int g_aHoldFrames = 0;
static int g_bHoldFrames = 0;
static bool g_bActionFired = false;

static int g_colorIndex = 0;
static const float g_colorPresets[6][3] = {
    { 0.25f, 0.65f, 1.00f }, // 0: Azul Espectral
    { 0.65f, 0.20f, 1.00f }, // 1: Roxo Susanoo
    { 1.00f, 0.80f, 0.15f }, // 2: Dourado
    { 0.20f, 1.00f, 0.50f }, // 3: Verde Alma
    { 1.00f, 0.20f, 0.25f }, // 4: Vermelho Carmesim
    { 0.95f, 0.95f, 1.00f }  // 5: Branco Fantasma
};

static float g_currentAlpha = 0.0f;
static constexpr float TARGET_ALPHA = 0.60f;
static constexpr float SUSANOO_SCALE = 7.0f;

static J3DModel* g_susanooModel = nullptr;
static J3DModel* g_swordModel = nullptr;
static mDoExt_bckAnm g_parnoarBck;
static bool g_bckLoaded = false;
static bool g_resourcesLoaded = false;
static bool g_firstDrawLogged = false;

static int g_jntHead = -1;
static int g_jntHandL = -1;
static int g_jntHandR = -1;
static int g_jntWeaponL = -1;
static int g_jntBackbone2 = -1;

static dCcD_Stts g_hitboxStts;
static dCcD_Sph g_boneHitboxes[5];
static bool g_hitboxesInitialized = false;
static bool g_hitboxActive = false;

// ==========================================
// CARREGAMENTO NA HEAP OFICIAL DO JOGO
// ==========================================
static void* ReadFileToGameHeap(const char* filepath) {
    std::FILE* f = std::fopen(filepath, "rb");
    if (!f) return nullptr;

    std::fseek(f, 0, SEEK_END);
    long size = std::ftell(f);
    std::fseek(f, 0, SEEK_SET);

    if (size <= 0) {
        std::fclose(f);
        return nullptr;
    }

    void* buffer = JKRHeap::alloc(static_cast<u32>(size), 32, mDoExt_getGameHeap());
    if (buffer) {
        std::fread(buffer, 1, static_cast<size_t>(size), f);
    }
    std::fclose(f);
    return buffer;
}

static void* LoadModFileToRam(const char* filename) {
    const char* diskPrefixes[] = {
        "susanoo_res/",
        "mods/susanoo_res/",
        "res/",
        "./"
    };
    char fullPath[256];

    for (const char* prefix : diskPrefixes) {
        std::snprintf(fullPath, sizeof(fullPath), "%s%s", prefix, filename);
        if (void* ptr = ReadFileToGameHeap(fullPath)) {
            return ptr;
        }
    }
    return nullptr;
}

static int FindJointIndex(J3DModelData* modelData, const char* jointName) {
    if (!modelData || !modelData->getJointName()) return -1;
    JUTNameTab* nameTab = modelData->getJointName();
    u16 jointCount = modelData->getJointNum();
    for (u16 i = 0; i < jointCount; i++) {
        const char* name = nameTab->getName(i);
        if (name && std::strcmp(name, jointName) == 0) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

static void InitSusanooResources(daAlink_c* link) {
    if (g_resourcesLoaded) return;

    std::FILE* clearFile = std::fopen("susanoo_debug.txt", "w");
    if (clearFile) std::fclose(clearFile);

    TraceCrashStep("1. Iniciando carregamento dos arquivos...");

    void* bmdData = LoadModFileToRam("susanoo.bmd");
    void* bckData = LoadModFileToRam("parnoar.bck");
    void* swdData = LoadModFileToRam("al_swm.bmd");

    if (!bmdData) {
        TraceCrashStep("ERRO: susanoo.bmd nao encontrado.");
        g_resourcesLoaded = true;
        return;
    }

    JKRHeap* oldHeap = mDoExt_setCurrentHeap(mDoExt_getGameHeap());

    TraceCrashStep("2. Lendo susanoo.bmd via J3DModelLoaderDataBase...");
    J3DModelData* modelData = J3DModelLoaderDataBase::load(bmdData, 0x00000000);
    if (modelData) {
        TraceCrashStep("3. Criando J3DModel do Susanoo...");
        g_susanooModel = mDoExt_J3DModel__create(modelData, 0x00000000, 0x00000000);

        g_jntHead      = FindJointIndex(modelData, "head");
        g_jntHandL     = FindJointIndex(modelData, "handL");
        g_jntHandR     = FindJointIndex(modelData, "handR");
        g_jntWeaponL   = FindJointIndex(modelData, "weaponL");
        g_jntBackbone2 = FindJointIndex(modelData, "backbone2");

        if (bckData) {
            TraceCrashStep("4. Lendo animacao parnoar.bck...");
            J3DAnmTransform* anmTrans = static_cast<J3DAnmTransform*>(J3DAnmLoaderDataBase::load(bckData));
            if (anmTrans) {
                g_bckLoaded = g_parnoarBck.init(anmTrans, TRUE, J3DFrameCtrl::EMode_LOOP, 1.0f, 0, -1, false);
            }
        }
    }

    if (swdData) {
        TraceCrashStep("5. Lendo espada al_swm.bmd...");
        J3DModelData* swordData = J3DModelLoaderDataBase::load(swdData, 0x00000000);
        if (swordData) {
            g_swordModel = mDoExt_J3DModel__create(swordData, 0x00000000, 0x00000000);
        }
    }

    TraceCrashStep("6. Inicializando hitboxes...");
    g_hitboxStts.Init(0xFF, 0xFF, link);
    for (int i = 0; i < 5; i++) {
        g_boneHitboxes[i].SetStts(&g_hitboxStts);
        g_boneHitboxes[i].SetAtType(AT_TYPE_NORMAL_SWORD);
        g_boneHitboxes[i].SetAtAtp(4);
        g_boneHitboxes[i].SetAtSpl(dCcG_At_Spl_UNK_0);
        g_boneHitboxes[i].SetAtSe(0);
    }
    g_hitboxesInitialized = true;

    mDoExt_setCurrentHeap(oldHeap);
    g_resourcesLoaded = true;
    TraceCrashStep("7. Carregamento concluido! Segure A por 2s para ativar.");
    mods::log::info("Susanoo pronto! Segure A por 2 segundos (sem mira e sem segurar nada).");
}

// ==========================================
// ATIVAÇÃO / DESATIVAÇÃO: SEGURAR A POR 2 SEGUNDOS
// ==========================================
static void ToggleTransformation(daAlink_c* link, bool enable) {
    if (g_isTransformed == enable) return;

    g_isTransformed = enable;
    g_isFlying = false;
    g_hitCounter = 0;
    g_aHoldFrames = 0;
    g_bHoldFrames = 0;
    g_hitboxActive = false;
    g_firstDrawLogged = false;

    if (g_isTransformed) {
        TraceCrashStep("8. Susanoo ATIVADO ao segurar A!");
        mods::log::info("Susanoo ATIVADO!");
    } else {
        link->gravity = -3.4f;
        TraceCrashStep("8. Susanoo DESATIVADO ao segurar A!");
        mods::log::info("Susanoo DESATIVADO!");
    }
}

static void CheckTransformationShortcuts(daAlink_c* link) {
    u32 trig = mDoCPd_c::getTrig(PAD_1);
    u32 hold = mDoCPd_c::getHold(PAD_1);

    bool hasLockOn = (link->mTargetedActor != nullptr) || ((hold & PAD_TRIGGER_L) != 0);
    bool isHoldingSomething = (link->mGrabItemAcKeep.getActor() != nullptr);
    bool inEvent = dComIfGp_event_runCheck();

    if (mDoCPd_c::getHoldA(PAD_1) && !hasLockOn && !isHoldingSomething && !inEvent) {
        g_transformHoldFrames++;
        if (g_transformHoldFrames >= 60 && !g_transformToggledThisHold) {
            g_transformToggledThisHold = true;
            ToggleTransformation(link, !g_isTransformed);
            return;
        }
    } else {
        g_transformHoldFrames = 0;
        g_transformToggledThisHold = false;
    }

    if (g_isTransformed && (hold & PAD_TRIGGER_R) && (trig & PAD_BUTTON_LEFT)) {
        g_currentStyle = (g_currentStyle == STYLE_PUPPET_ZELDA) ? STYLE_DEATH_SWORD : STYLE_PUPPET_ZELDA;
        mods::log::info("Estilo alternado!");
    }
}

// ==========================================
// GOLPES DOS ESTILOS
// ==========================================
static void CastPuppetZeldaTriangle(daAlink_c* link) {
    cXyz targetPos = link->current.pos;
    fopAc_ac_c* target = link->mTargetedActor;
    if (target != nullptr) {
        targetPos = target->current.pos;
    } else {
        targetPos.x += cM_ssin(link->shape_angle.y) * 600.0f;
        targetPos.z += cM_scos(link->shape_angle.y) * 600.0f;
    }
    fopAcM_create(0x011A, 0x00000002, &targetPos, fopAcM_GetRoomNo(link), &link->shape_angle, nullptr, -1);
}

static void CastPuppetZeldaOrb(daAlink_c* link) {
    cXyz spawnPos = link->current.pos;
    if (g_susanooModel && g_jntHandL >= 0) {
        MtxP mtx = g_susanooModel->getAnmMtx(g_jntHandL);
        if (mtx != nullptr) {
            spawnPos.set(mtx[0][3], mtx[1][3], mtx[2][3]);
        }
    }
    fopAcM_create(0x011A, 0x00000001, &spawnPos, fopAcM_GetRoomNo(link), &link->shape_angle, nullptr, -1);
}

static void ExecuteDeathSwordDash(daAlink_c* link) {
    fopAc_ac_c* target = link->mTargetedActor;
    if (target != nullptr) {
s16 angleY = cLib_targetAngleY(&link->current.pos, &target->current.pos);
link->shape_angle.y = angleY;
link->current.angle.y = angleY;
if (g_isFlying) {
float dy = target->current.pos.y - link->current.pos.y;
float distXZ = link->current.pos.absXZ(target->current.pos);
if (distXZ > 10.0f) {
link->speed.y = (dy / distXZ) * 55.0f;
}
}
}
link->mNormalSpeed = 60.0f;
g_hitboxActive = true;
}
static void CastDeathSwordOrbs(daAlink_c* link) {
cXyz basePos = link->current.pos;
if (g_susanooModel && g_jntWeaponL >= 0) {
MtxP mtx = g_susanooModel->getAnmMtx(g_jntWeaponL);
if (mtx != nullptr) {
basePos.set(mtx[0][3], mtx[1][3], mtx[2][3]);
}
}
for (int side = -1; side <= 1; side += 2) {
csXyz angle = link->shape_angle;
angle.y += static_cast(side * 0x0700);
fopAcM_create(0x0124, 0x00000001, &basePos, fopAcM_GetRoomNo(link), &angle, nullptr, -1);
}
}
// ==========================================
// VOO LIVRE E CONTROLES
// ==========================================
static void UpdateFlightAndControls(daAlink_c* link) {
u32 trig = mDoCPd_c::getTrig(PAD_1);
u32 hold = mDoCPd_c::getHold(PAD_1);
if (trig & PAD_BUTTON_RIGHT) {
g_colorIndex = (g_colorIndex + 1) % 6;
}
if (mDoCPd_c::getHoldA(PAD_1)) {
g_aHoldFrames++;
if (g_aHoldFrames == 23 && !g_isFlying) {
g_isFlying = true;
link->speed.y = 48.0f;
}
} else {
g_aHoldFrames = 0;
}
if (g_isFlying) {
link->gravity = 0.0f;
if (g_bckLoaded) {
g_parnoarBck.play();
}
if (!(hold & PAD_TRIGGER_R) && (hold & PAD_BUTTON_LEFT)) {
link->speed.y = 30.0f;
} else if (hold & PAD_BUTTON_DOWN) {
link->speed.y = -30.0f;
} else {
link->speed.y = 0.0f;
}
float stickX = mDoCPd_c::getStickX(PAD_1);
float stickY = mDoCPd_c::getStickY(PAD_1);
float stickMag = mDoCPd_c::getStickValue(PAD_1);
if (stickMag > 0.1f) {
s16 camAngleY = fopCamM_GetAngleY(dComIfGp_getCamera(0));
s16 moveAngle = camAngleY + cM_atan2s(-stickX, -stickY);
link->shape_angle.y = moveAngle;
link->current.angle.y = moveAngle;
link->mNormalSpeed = stickMag * 38.0f;
} else {
link->mNormalSpeed = 0.0f;
}
if (link->mLinkAcch.ChkGroundHit() && link->speed.y <= 0.0f) {
g_isFlying = false;
link->gravity = -3.4f;
}
}
if (mDoCPd_c::getHoldB(PAD_1)) {
g_bHoldFrames++;
if (g_currentStyle == STYLE_PUPPET_ZELDA && g_bHoldFrames == 30 && !g_bActionFired) {
CastPuppetZeldaOrb(link);
g_bActionFired = true;
} else if (g_currentStyle == STYLE_DEATH_SWORD && g_bHoldFrames == 15 && !g_bActionFired) {
CastDeathSwordOrbs(link);
g_bActionFired = true;
}
} else {
if (g_bHoldFrames > 0 && !g_bActionFired) {
if (g_currentStyle == STYLE_PUPPET_ZELDA) {
CastPuppetZeldaTriangle(link);
} else if (g_currentStyle == STYLE_DEATH_SWORD) {
ExecuteDeathSwordDash(link);
}
}
g_bHoldFrames = 0;
g_bActionFired = false;
}
}
// ==========================================
// ATUALIZAÇÃO DOS OSSOS E MATRIZES
// ==========================================
static void UpdateSusanooModelAndHitboxes(daAlink_c* link) {
if (!g_susanooModel) return;
float target = g_isTransformed ? TARGET_ALPHA : 0.0f;
cLib_addCalc(&g_currentAlpha, target, 0.25f, 0.08f, 0.01f);
if (g_currentAlpha <= 0.01f) return;
if (!g_firstDrawLogged) TraceCrashStep("9. Calculando matrizes e ossos do Susanoo...");
cXyz scale(SUSANOO_SCALE, SUSANOO_SCALE, SUSANOO_SCALE);
g_susanooModel->setBaseScale(scale);
cXyz basePos = link->current.pos;
basePos.y -= (185.0f * SUSANOO_SCALE) - 90.0f;
mDoMtx_stack_c::transS(basePos);
mDoMtx_stack_c::YrotM(link->shape_angle.y);
g_susanooModel->setBaseTRMtx(mDoMtx_stack_c::get());
if (g_isFlying && g_bckLoaded) {
g_parnoarBck.entry(g_susanooModel->getModelData());
}
g_susanooModel->calc();
if (g_swordModel && g_jntWeaponL >= 0) {
MtxP weaponMtx = g_susanooModel->getAnmMtx(g_jntWeaponL);
if (weaponMtx != nullptr) {
g_swordModel->setBaseScale(scale);
g_swordModel->setBaseTRMtx(weaponMtx);
g_swordModel->calc();
}
}
int boneIndices[5] = { g_jntHead, g_jntHandL, g_jntHandR, g_jntWeaponL, g_jntBackbone2 };
float boneRadii[5] = { 110.0f, 95.0f, 95.0f, 180.0f, 160.0f };
if (g_hitboxesInitialized && (g_hitboxActive || link->checkCutAction())) {
for (int i = 0; i < 5; i++) {
if (boneIndices[i] >= 0) {
MtxP mtx = g_susanooModel->getAnmMtx(boneIndices[i]);
if (mtx != nullptr) {
cXyz jointWorldPos(mtx[0][3], mtx[1][3], mtx[2][3]);
g_boneHitboxes[i].SetC(jointWorldPos);
g_boneHitboxes[i].SetR(boneRadii[i]);
dComIfG_Ccsp()->Set(&g_boneHitboxes[i]);
}
}
}
}
}
// ==========================================
// RENDERIZAÇÃO SEGURA
// ==========================================
static void DrawGhostModel(J3DModel* model) {
if (!model || g_currentAlpha <= 0.01f) return;
j3dSys.setViewMtx(dComIfGd_getViewRotMtx());
mDoExt_modelUpdateDL(model);
}
// ==========================================
// HOOKS PRINCIPAIS DO JOGO
// ==========================================
static void on_link_execute_post(ModContext*, void* args, void*, void*) {
daAlink_c* link = mods::arg_ref<daAlink_c*>(args, 0);
if (!link) return;
InitSusanooResources(link);
CheckTransformationShortcuts(link);
if (g_isTransformed) {
if (link->mDamageTimer > 0 && g_lastDamageTimer == 0) {
g_hitCounter++;
if (g_hitCounter >= 60) {
ToggleTransformation(link, false);
}
}
g_lastDamageTimer = link->mDamageTimer;
UpdateFlightAndControls(link);
} else {
g_lastDamageTimer = 0;
}
UpdateSusanooModelAndHitboxes(link);
}
static void on_link_draw_post(ModContext*, void*, void*, void*) {
if (g_currentAlpha > 0.01f) {
if (!g_firstDrawLogged) TraceCrashStep("10. Chamando dComIfGd_setList e DrawGhostModel(susanoo)...");
dComIfGd_setList();
DrawGhostModel(g_susanooModel);
if (!g_firstDrawLogged) TraceCrashStep("11. Chamando DrawGhostModel(espada)...");
DrawGhostModel(g_swordModel);
if (!g_firstDrawLogged) {
TraceCrashStep("12. SUCESSO TOTAL NO DESENHO!");
g_firstDrawLogged = true;
}
}
}
// ==========================================
// INICIALIZAÇÃO DO MOD
// ==========================================
extern "C" {
MOD_EXPORT ModResult mod_initialize(ModError*) {
mods::hook::add_post<LinkExecute>(on_link_execute_post);
    mods::hook::add_post<LinkDraw>(on_link_draw_post);
mods::log::info("Armadura Espiritual de Almas (Susanoo) inicializada!");
return MOD_OK;
}
MOD_EXPORT ModResult mod_update(ModError*) {
return MOD_OK;
}
MOD_EXPORT ModResult mod_shutdown(ModError*) {
return MOD_OK;
}
}
