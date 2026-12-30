#include "mods/service.hpp"
#include "mods/svc/hook.hpp"
#include "mods/svc/log.hpp"

// Game includes (Twilight Princess / Dusklight SDK v2.0.2)
#include "d/actor/d_a_alink.h"
#include "d/d_com_inf_game.h"
#include "d/d_cc_d.h"
#include "d/d_item.h"
#include "d/d_item_data.h"
#include "d/d_camera.h"
#include "d/d_attention.h"
#include "f_op/f_op_actor_mng.h"
#include "m_Do/m_Do_controller_pad.h"
#include "m_Do/m_Do_ext.h"
#include "m_Do/m_Do_dvd_thread.h"
#include "JSystem/J3DGraphAnimator/J3DModel.h"
#include "JSystem/J3DGraphBase/J3DMaterial.h"
#include "JSystem/J3DGraphLoader/J3DModelLoader.h"
#include "JSystem/J3DGraphLoader/J3DAnmLoader.h"
#include <cstdio>
#include <cstdlib>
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
// ESTADOS E CONFIGURAÇÕES DO SUSANOO
// ==========================================
enum CombatStyle {
    STYLE_PUPPET_ZELDA = 0,
    STYLE_DEATH_SWORD  = 1
};

static bool g_isTransformed = false;
static bool g_isFlying = false;
static CombatStyle g_currentStyle = STYLE_PUPPET_ZELDA;

// Contadores (30 FPS no TP: 0.75s = 23 frames | 0.5s = 15 frames | 1.0s = 30 frames)
static int g_hitCounter = 0;
static int g_lastDamageTimer = 0;
static int g_aHoldFrames = 0;
static int g_bHoldFrames = 0;
static bool g_bActionFired = false;

// Visual: 60% de opacidade e Presets de Cor (D-Pad Direita)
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

// Modelos, Animações e Ossos
static J3DModel* g_susanooModel = nullptr;
static J3DModel* g_swordModel = nullptr;
static mDoExt_bckAnm g_parnoarBck;
static bool g_resourcesLoaded = false;

static int g_jntHead = -1;
static int g_jntHandL = -1;
static int g_jntHandR = -1;
static int g_jntWeaponL = -1;
static int g_jntBackbone2 = -1;

// Hitboxes nos ossos do Susanoo
static dCcD_Sph g_boneHitboxes[5];
static bool g_hitboxActive = false;

// Itens novos no inventário
static constexpr u8 ITEM_SUSANOO_SOUL = 0x22;
static constexpr u8 ITEM_STYLE_PZ     = 0x23;
static constexpr u8 ITEM_STYLE_DS     = 0x24;

// ==========================================
// CARREGAMENTO DIRETO NA RAM (DISCO + VFS)
// ==========================================
static void* ReadRawFileFromDisk(const char* filepath) {
    std::FILE* f = std::fopen(filepath, "rb");
    if (!f) return nullptr;

    std::fseek(f, 0, SEEK_END);
    long size = std::ftell(f);
    std::fseek(f, 0, SEEK_SET);

    if (size <= 0) {
        std::fclose(f);
        return nullptr;
    }

    // Aloca alinhado em 32 bytes para o motor gráfico J3D/GX
    void* buffer = std::malloc(static_cast<size_t>(size) + 64);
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

    // 1. Tenta leitura direta do disco (pasta susanoo_res/ ao lado do Dusklight.exe)
    for (const char* prefix : diskPrefixes) {
        std::snprintf(fullPath, sizeof(fullPath), "%s%s", prefix, filename);
        if (void* ptr = ReadRawFileFromDisk(fullPath)) {
            return ptr;
        }
    }

    // 2. Fallback para o sistema de DVD virtual do jogo
    mDoDvdThd_toMainRam_c* dvdCmd = mDoDvdThd_toMainRam_c::create(filename, 0, nullptr);
    if (dvdCmd) {
        while (!dvdCmd->sync()) {}
        void* ptr = dvdCmd->getMemAddress();
        delete dvdCmd;
        if (ptr != nullptr) return ptr;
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
            return (int)i;
        }
    }
    return -1;
}

static void InitSusanooResources() {
    if (g_resourcesLoaded) return;

    // 1. Registra os itens novos e coloca no SLOT_19 (visível na roda do inventário)
    if (!dComIfGs_isItemFirstBit(ITEM_SUSANOO_SOUL)) {
        dComIfGs_onItemFirstBit(ITEM_SUSANOO_SOUL);
        dItem_data::item_resource[ITEM_SUSANOO_SOUL] = dItem_data::item_resource[0x3E];
        dItem_data::item_resource[ITEM_STYLE_PZ]     = dItem_data::item_resource[0x3E];
        dItem_data::item_resource[ITEM_STYLE_DS]     = dItem_data::item_resource[0x3E];
        dComIfGs_setItem(SLOT_19, ITEM_SUSANOO_SOUL);
    }

    // 2. Carrega susanoo.bmd, parnoar.bck e al_swm.bmd
    void* bmdData = LoadModFileToRam("susanoo.bmd");
    void* bckData = LoadModFileToRam("parnoar.bck");
    void* swdData = LoadModFileToRam("al_swm.bmd");

    if (!bmdData) {
        mods::log::error("Coloque susanoo.bmd, parnoar.bck e al_swm.bmd na pasta 'susanoo_res/' ao lado do Dusklight.exe!");
        g_resourcesLoaded = true;
        return;
    }

    J3DModelData* modelData = J3DModelLoaderDataBase::load(bmdData, 0x11000084);
    if (modelData) {
        g_susanooModel = mDoExt_J3DModel__create(modelData, 0x80000, 0x11000084);
        g_jntHead      = FindJointIndex(modelData, "head");
        g_jntHandL     = FindJointIndex(modelData, "handL");
        g_jntHandR     = FindJointIndex(modelData, "handR");
        g_jntWeaponL   = FindJointIndex(modelData, "weaponL");
        g_jntBackbone2 = FindJointIndex(modelData, "backbone2");

        if (bckData) {
            J3DAnmTransform* anmTrans = (J3DAnmTransform*)J3DAnmLoaderDataBase::load(bckData);
            if (anmTrans) {
                g_parnoarBck.init(anmTrans, TRUE, J3DFrameCtrl::EMode_LOOP, 1.0f, 0, -1, false);
            }
        }
    }

    if (swdData) {
        J3DModelData* swordData = J3DModelLoaderDataBase::load(swdData, 0x11000084);
        if (swordData) {
            g_swordModel = mDoExt_J3DModel__create(swordData, 0x80000, 0x11000084);
        }
    }

    g_resourcesLoaded = true;
    mods::log::info("Recursos do Susanoo carregados com sucesso!");
}

// ==========================================
// ATIVAÇÃO / DESATIVAÇÃO (TELEPORTE DA MIDNA)
// ==========================================
static void ToggleTransformation(daAlink_c* link, bool enable) {
    if (g_isTransformed == enable) return;

    g_isTransformed = enable;
    g_isFlying = false;
    g_hitCounter = 0;
    g_aHoldFrames = 0;
    g_bHoldFrames = 0;
    g_hitboxActive = false;

    mDoAud_seStart(0x00010075, &link->current.pos, 0, 0);
    cXyz effectScale(SUSANOO_SCALE * 0.5f, SUSANOO_SCALE * 0.5f, SUSANOO_SCALE * 0.5f);
    dComIfGp_particle_set(0x8615, &link->current.pos, &link->shape_angle, &effectScale);

    if (g_isTransformed) {
        dComIfGs_setItem(SLOT_18, ITEM_STYLE_PZ);
        dComIfGs_setItem(SLOT_20, ITEM_STYLE_DS);
    } else {
        dComIfGs_setItem(SLOT_18, dItemNo_NONE_e);
        dComIfGs_setItem(SLOT_20, dItemNo_NONE_e);
        link->gravity = -3.4f;
    }
}

// Verifica uso dos itens no inventário (X/Y) ou atalho L + D-Pad Cima
static void CheckCustomInventoryItems(daAlink_c* link) {
    u32 trig = mDoCPd_c::getTrig(PAD_1);
    u32 hold = mDoCPd_c::getHold(PAD_1);

    // Atalho rápido: Segurar L + D-Pad Cima ativa/desativa instantaneamente
    if ((hold & PAD_TRIGGER_L) && (trig & PAD_BUTTON_UP)) {
        ToggleTransformation(link, !g_isTransformed);
        return;
    }

    int equipIdx = -1;
    if (trig & PAD_BUTTON_X) equipIdx = 0;
    else if (trig & PAD_BUTTON_Y) equipIdx = 1;

    if (equipIdx < 0) return;

    u8 equippedItem = dComIfGs_getSelectItemIndex(equipIdx);
    if (equippedItem == ITEM_SUSANOO_SOUL) {
        ToggleTransformation(link, !g_isTransformed);
    } else if (equippedItem == ITEM_STYLE_PZ && g_isTransformed) {
        g_currentStyle = STYLE_PUPPET_ZELDA;
        mDoAud_seStart(0x00000003, nullptr, 0, 0);
    } else if (equippedItem == ITEM_STYLE_DS && g_isTransformed) {
        g_currentStyle = STYLE_DEATH_SWORD;
        mDoAud_seStart(0x00000003, nullptr, 0, 0);
    }
}

// ==========================================
// GOLPES DOS ESTILOS (PUPPET ZELDA & DEATH SWORD)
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
    mDoAud_seStart(0x00030250, &targetPos, 0, 0);
}

static void CastPuppetZeldaOrb(daAlink_c* link) {
    cXyz spawnPos = link->current.pos;
    if (g_susanooModel && g_jntHandL >= 0) {
        MtxP mtx = g_susanooModel->getAnmMtx(g_jntHandL);
        spawnPos.set(mtx[0][3], mtx[1][3], mtx[2][3]);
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
mDoAud_seStart(0x00030180, &link->current.pos, 0, 0);
}
static void CastDeathSwordOrbs(daAlink_c* link) {
cXyz basePos = link->current.pos;
if (g_susanooModel && g_jntWeaponL >= 0) {
MtxP mtx = g_susanooModel->getAnmMtx(g_jntWeaponL);
basePos.set(mtx[0][3], mtx[1][3], mtx[2][3]);
}
for (int side = -1; side <= 1; side += 2) {
csXyz angle = link->shape_angle;
angle.y += (s16)(side * 0x0700);
fopAcM_create(0x0124, 0x00000001, &basePos, fopAcM_GetRoomNo(link), &angle, nullptr, -1);
}
}
// ==========================================
// VOO LIVRE (A POR 0.75s), ALTITUDE NO D-PAD E COR
// ==========================================
static void UpdateFlightAndControls(daAlink_c* link) {
if (mDoCPd_c::getTrig(PAD_1) & PAD_BUTTON_RIGHT) {
g_colorIndex = (g_colorIndex + 1) % 6;
mDoAud_seStart(0x00000002, nullptr, 0, 0);
}
if (mDoCPd_c::getHoldA(PAD_1)) {
g_aHoldFrames++;
if (g_aHoldFrames == 23 && !g_isFlying) {
g_isFlying = true;
link->speed.y = 48.0f;
mDoAud_seStart(0x00030120, &link->current.pos, 0, 0);
}
} else {
g_aHoldFrames = 0;
}
if (g_isFlying) {
link->gravity = 0.0f;
g_parnoarBck.play();
u32 padHold = mDoCPd_c::getHold(PAD_1);
if (padHold & PAD_BUTTON_LEFT) {
link->speed.y = 30.0f;
} else if (padHold & PAD_BUTTON_DOWN) {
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
// ATUALIZAÇÃO DOS OSSOS, HITBOXES E LINK NA CABEÇA
// ==========================================
static void UpdateSusanooModelAndHitboxes(daAlink_c* link) {
if (!g_susanooModel) return;
float target = g_isTransformed ? TARGET_ALPHA : 0.0f;
cLib_addCalc(&g_currentAlpha, target, 0.25f, 0.08f, 0.01f);
if (g_currentAlpha <= 0.01f) return;
cXyz scale(SUSANOO_SCALE, SUSANOO_SCALE, SUSANOO_SCALE);
g_susanooModel->setBaseScale(scale);
cXyz basePos = link->current.pos;
basePos.y -= (185.0f * SUSANOO_SCALE) - 90.0f;
mDoMtx_stack_c::transS(basePos);
mDoMtx_stack_c::YrotM(link->shape_angle.y);
g_susanooModel->setBaseTRMtx(mDoMtx_stack_c::get());
if (g_isFlying) {
g_parnoarBck.entry(g_susanooModel->getModelData());
}
g_susanooModel->calc();
if (g_swordModel && g_jntWeaponL >= 0) {
g_swordModel->setBaseScale(scale);
g_swordModel->setBaseTRMtx(g_susanooModel->getAnmMtx(g_jntWeaponL));
g_swordModel->calc();
}
int boneIndices[5] = { g_jntHead, g_jntHandL, g_jntHandR, g_jntWeaponL, g_jntBackbone2 };
float boneRadii[5] = { 110.0f, 95.0f, 95.0f, 180.0f, 160.0f };
if (g_hitboxActive || link->checkCutAction()) {
for (int i = 0; i < 5; i++) {
if (boneIndices[i] >= 0) {
MtxP mtx = g_susanooModel->getAnmMtx(boneIndices[i]);
cXyz jointWorldPos(mtx[0][3], mtx[1][3], mtx[2][3]);
g_boneHitboxes[i].SetC(jointWorldPos);
g_boneHitboxes[i].SetR(boneRadii[i]);
dComIfG_Ccsp()->Set(&g_boneHitboxes[i]);
}
}
}
}
// ==========================================
// RENDERIZAÇÃO COM COR CUSTOMIZÁVEL E 60% OPACIDADE
// ==========================================
static void DrawGhostModel(J3DModel* model) {
if (!model || g_currentAlpha <= 0.01f) return;
J3DModelData* modelData = model->getModelData();
GXColorS10 tevColor;
tevColor.r = (s16)(g_colorPresets[g_colorIndex][0] * 255.0f);
tevColor.g = (s16)(g_colorPresets[g_colorIndex][1] * 255.0f);
tevColor.b = (s16)(g_colorPresets[g_colorIndex][2] * 255.0f);
tevColor.a = (s16)(g_currentAlpha * 255.0f);
for (u16 i = 0; i < modelData->getMaterialNum(); i++) {
J3DMaterial* mat = modelData->getMaterialNodePointer(i);
mat->getTevBlock()->setTevColor(0, tevColor);
}
mDoExt_modelUpdateDL(model);
}
// ==========================================
// HOOKS PRINCIPAIS DO JOGO
// ==========================================
static void on_link_execute_post(ModContext*, void* args, void*, void*) {
daAlink_c* link = mods::arg_ref<daAlink_c*>(args, 0);
if (!link) return;
InitSusanooResources();
CheckCustomInventoryItems(link);
if (g_isTransformed) {
if (link->mDamageTimer > 0 && g_lastDamageTimer == 0) {
g_hitCounter++;
if (g_hitCounter >= 60) {
ToggleTransformation(link, false);
}
}
g_lastDamageTimer = link->mDamageTimer;
if (dAttention_c* attn = dComIfGp_getAttention()) {
for (int i = 0; i < 8; i++) {
auto& tbl = attn->getDistTable(i);
tbl.mDistMax = 12000.0f;
tbl.mDistMaxRelease = 14000.0f;
}
}
UpdateFlightAndControls(link);
} else {
g_lastDamageTimer = 0;
}
UpdateSusanooModelAndHitboxes(link);
}
static void on_link_draw_post(ModContext*, void*, void*, void*) {
if (g_currentAlpha > 0.01f) {
DrawGhostModel(g_susanooModel);
DrawGhostModel(g_swordModel);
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
