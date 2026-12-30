#include "mods/service.hpp"
#include "mods/svc/hook.hpp"
#include "mods/svc/log.hpp"
#include "mods/svc/imgui.hpp"
#include "mods/svc/res.hpp"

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
#include "JSystem/J3DGraphAnimator/J3DModel.h"
#include "JSystem/J3DGraphBase/J3DMaterial.h"
#include "imgui.h"
#include <cstring>

DEFINE_MOD();

IMPORT_SERVICE(LogService, svc_log);
IMPORT_SERVICE(HookService, svc_hook);
IMPORT_SERVICE(ImGuiService, svc_imgui);
IMPORT_SERVICE(ResService, svc_res);

// ==========================================
// HOOKS DO JOGO
// ==========================================
DEFINE_HOOK(daAlink_c__execute, LinkExecute);
DEFINE_HOOK(daAlink_c__draw, LinkDraw);
DEFINE_HOOK(daAlink_c__checkItemSet, CheckItemSet);
DEFINE_HOOK(dAttention_c__run, AttentionRun);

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
static u32 g_lastDamageTimer = 0;
static int g_aHoldFrames = 0;
static int g_bHoldFrames = 0;
static bool g_bActionFired = false;

// Visual: 60% de opacidade (Alpha = 0.60f -> 153/255) e Cor Customizável
static float g_ghostColor[3] = { 0.25f, 0.65f, 1.0f };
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

// Item novo no inventário (slot livre reservado sem substituir itens originais)
static constexpr u8 ITEM_SUSANOO_SOUL = 0x22;
static constexpr u8 ITEM_STYLE_PZ     = 0x23;
static constexpr u8 ITEM_STYLE_DS     = 0x24;

// ==========================================
// BUSCA AUTOMÁTICA DOS ÍNDICES DOS OSSOS
// ==========================================
static int FindJointIndex(J3DModelData* modelData, const char* jointName) {
    if (!modelData || !modelData->getJointName()) return -1;
    JUTNameTab* nameTab = modelData->getJointName();
    for (u16 i = 0; i < nameTab->getNum(); i++) {
        if (std::strcmp(nameTab->getName(i), jointName) == 0) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

static void InitSusanooResources() {
    if (g_resourcesLoaded) return;

    void* bmdData = mods::res::load("susanoo.bmd");
    void* bckData = mods::res::load("parnoar.bck");
    void* swdData = mods::res::load("Greatsword (original).dusk");

    if (!bmdData) {
        mods::log::error("Falha ao carregar susanoo.bmd da pasta res/");
        return;
    }

    J3DModelData* modelData = mDoExt_J3DModelData__create((J3DModelData*)bmdData, 0x80000, 0x11000084);
    if (modelData) {
        g_susanooModel = mDoExt_J3DModel__create(modelData, 0x80000, 0x11000084);
        g_jntHead      = FindJointIndex(modelData, "head");
        g_jntHandL     = FindJointIndex(modelData, "handL");
        g_jntHandR     = FindJointIndex(modelData, "handR");
        g_jntWeaponL   = FindJointIndex(modelData, "weaponL");
        g_jntBackbone2 = FindJointIndex(modelData, "backbone2");

        if (bckData) {
            g_parnoarBck.init((J3DAnmTransform*)bckData, TRUE, J3DFrameCtrl::EMode_LOOP, 1.0f, 0, -1, false);
        }
    }

    if (swdData) {
        J3DModelData* swordData = mDoExt_J3DModelData__create((J3DModelData*)swdData, 0x80000, 0x11000084);
        if (swordData) {
            g_swordModel = mDoExt_J3DModel__create(swordData, 0x80000, 0x11000084);
        }
    }

    // Garante que o item de ativação esteja disponível no inventário sem apagar itens existentes
    if (!dComIfGs_isItemFirstBit(ITEM_SUSANOO_SOUL)) {
        dComIfGs_onItemFirstBit(ITEM_SUSANOO_SOUL);
        dComIfGs_setItem(SLOT_21, ITEM_SUSANOO_SOUL);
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

    // Efeito sonoro e partículas de teleporte da Midna (Twili Warp)
    mDoAud_seStart(Z2SE_AL_WARP_IN, &link->current.pos, 0, 0);
    cXyz effectScale(SUSANOO_SCALE * 0.5f, SUSANOO_SCALE * 0.5f, SUSANOO_SCALE * 0.5f);
    dComIfGp_particle_set(0x8615, &link->current.pos, &link->shape_angle, &effectScale);

    // Libera ou oculta os itens de troca rápida de estilo no inventário
    if (g_isTransformed) {
        dComIfGs_setItem(SLOT_22, ITEM_STYLE_PZ);
        dComIfGs_setItem(SLOT_23, ITEM_STYLE_DS);
    } else {
        dComIfGs_setItem(SLOT_22, dItemNo_NONE_e);
        dComIfGs_setItem(SLOT_23, dItemNo_NONE_e);
        link->mGravity = -3.4f; // Restaura gravidade padrão
    }
}

// ==========================================
// GOLPES DOS ESTILOS (PUPPET ZELDA & DEATH SWORD)
// ==========================================
static void CastPuppetZeldaTriangle(daAlink_c* link) {
    cXyz targetPos = link->current.pos;
    if (link->getAttnActorP() != nullptr) {
        targetPos = link->getAttnActorP()->current.pos;
    } else {
        targetPos.x += cM_ssin(link->shape_angle.y) * 600.0f;
        targetPos.z += cM_scos(link->shape_angle.y) * 600.0f;
    }
    // Invoca o triângulo mágico no chão na posição do inimigo/frente
    fopAcM_create(0x011A, 0x00000002, &targetPos, fopAcM_GetRoomNo(link), &link->shape_angle, nullptr, -1);
    mDoAud_seStart(Z2SE_EN_PZ_MAGIC_CHARGE, &targetPos, 0, 0);
}

static void CastPuppetZeldaOrb(daAlink_c* link) {
    cXyz spawnPos = link->current.pos;
    if (g_susanooModel && g_jntHandL >= 0) {
        MtxP mtx = g_susanooModel->getAnmMtx(g_jntHandL);
        spawnPos.set(mtx[0][3], mtx[1][3], mtx[2][3]);
    }
    // Lança esfera de magia à distância da Puppet Zelda
    fopAcM_create(0x011A, 0x00000001, &spawnPos, fopAcM_GetRoomNo(link), &link->shape_angle, nullptr, -1);
}

static void ExecuteDeathSwordDash(daAlink_c* link) {
    fopAc_ac_c* target = link->getAttnActorP();
    if (target != nullptr) {
        s16 angleY = cLib_targetAngleY(&link->current.pos, &target->current.pos);
        link->shape_angle.y = angleY;
        link->current.angle.y = angleY;

        // Se estiver voando, ajusta também a inclinação vertical em direção ao alvo
        if (g_isFlying) {
            float dy = target->current.pos.y - link->current.pos.y;
            float distXZ = link->current.pos.absXZ(target->current.pos);
            if (distXZ > 10.0f) {
                link->speed.y = (dy / distXZ) * 55.0f;
            }
        }
    }
    link->setForwardSpeed(60.0f);
    g_hitboxActive = true;
    mDoAud_seStart(Z2SE_EN_MD_DASH, &link->current.pos, 0, 0);
}

static void CastDeathSwordOrbs(daAlink_c* link) {
    cXyz basePos = link->current.pos;
    if (g_susanooModel && g_jntWeaponL >= 0) {
        MtxP mtx = g_susanooModel->getAnmMtx(g_jntWeaponL);
        basePos.set(mtx[0][3], mtx[1][3], mtx[2][3]);
    }

    // Lança as 2 bolas de magia características do Death Sword
    for (int side = -1; side <= 1; side += 2) {
        csXyz angle = link->shape_angle;
        angle.y += side * 0x0700;
        fopAcM_create(0x0124, 0x00000001, &basePos, fopAcM_GetRoomNo(link), &angle, nullptr, -1);
    }
}

// ==========================================
// VOO LIVRE (A POR 0.75s) E ALTITUDE NO D-PAD
// ==========================================
static void UpdateFlightAndControls(daAlink_c* link) {
    // 1. Segurar A por 0.75 segundos (23 frames) inicia o voo
    if (mDoCPd_c::getHoldA(PAD_1)) {
        g_aHoldFrames++;
        if (g_aHoldFrames == 23 && !g_isFlying) {
            g_isFlying = true;
            link->speed.y = 48.0f; // Impulso inicial para o ar
            mDoAud_seStart(Z2SE_EN_DF_WING, &link->current.pos, 0, 0);
        }
    } else {
        g_aHoldFrames = 0;
    }

    // 2. Comportamento enquanto está voando
    if (g_isFlying) {
        link->mGravity = 0.0f; // Anula gravidade para flutuar parado no ar
        g_parnoarBck.play();   // Roda animação parnoar.bck nas asas

        // Controle vertical exclusivo pelo D-Pad Esquerda (Subir) e D-Pad Baixo (Descer)
        u32 padHold = mDoCPd_c::getHold(PAD_1);
        if (padHold & PAD_BUTTON_LEFT) {
            link->speed.y = 30.0f;  // Sobe
        } else if (padHold & PAD_BUTTON_DOWN) {
            link->speed.y = -30.0f; // Desce
        } else {
            link->speed.y = 0.0f;   // Flutua parado na altura atual
        }

        // Bloqueia D-Pad padrão do jogo (Mapa e Midna) enquanto estiver voando
        mDoCPd_c::getPad(PAD_1)->mButton &= ~(PAD_BUTTON_LEFT | PAD_BUTTON_DOWN);
        mDoCPd_c::getPad(PAD_1)->mTrig   &= ~(PAD_BUTTON_LEFT | PAD_BUTTON_DOWN);

        // Movimentação 360 graus livre no analógico
        float stickX = mDoCPd_c::getStickX(PAD_1);
        float stickY = mDoCPd_c::getStickY(PAD_1);
float stickMag = mDoCPd_c::getStickValue(PAD_1);
if (stickMag > 0.1f) {
s16 camAngleY = dCam_getBody()->mAngle.y;
s16 moveAngle = camAngleY + cM_atan2s(-stickX, -stickY);
link->shape_angle.y = moveAngle;
link->current.angle.y = moveAngle;
link->setForwardSpeed(stickMag * 38.0f);
} else {
link->setForwardSpeed(0.0f);
}
// Se encostar no chão, pousa suavemente
if (link->mAcch.ChkGroundHit() && link->speed.y <= 0.0f) {
g_isFlying = false;
link->mGravity = -3.4f;
}
}
// 3. Processamento do Botão B (Toque Rápido vs Segurar 0.5s / 1.0s)
if (mDoCPd_c::getHoldB(PAD_1)) {
g_bHoldFrames++;
if (g_currentStyle == STYLE_PUPPET_ZELDA && g_bHoldFrames == 30 && !g_bActionFired) {
CastPuppetZeldaOrb(link); // Segurou 1.0s -> Magia à distância
g_bActionFired = true;
} else if (g_currentStyle == STYLE_DEATH_SWORD && g_bHoldFrames == 15 && !g_bActionFired) {
CastDeathSwordOrbs(link); // Segurou 0.5s -> 2 Bolas de magia
g_bActionFired = true;
}
} else {
if (g_bHoldFrames > 0 && !g_bActionFired) {
if (g_currentStyle == STYLE_PUPPET_ZELDA) {
CastPuppetZeldaTriangle(link); // Toque rápido -> Triângulo no chão
} else if (g_currentStyle == STYLE_DEATH_SWORD) {
ExecuteDeathSwordDash(link);   // Toque rápido -> Investida teleguiada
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
// Fade-in / Fade-out suave até 60% de opacidade
float target = g_isTransformed ? TARGET_ALPHA : 0.0f;
cLib_addCalc(&g_currentAlpha, target, 0.25f, 0.08f, 0.01f);
if (g_currentAlpha <= 0.01f) return;
// Escala 7x do modelo gigante
cXyz scale(SUSANOO_SCALE, SUSANOO_SCALE, SUSANOO_SCALE);
g_susanooModel->setBaseScale(scale);
// Desloca a base do gigante para baixo para que o osso 'head' envolva o Link
// Altura aproximada da cabeça do Darknut em escala 1x (~185.0f) * 7.0f
cXyz basePos = link->current.pos;
basePos.y -= (185.0f * SUSANOO_SCALE) - 90.0f;
mDoMtx_stack_c::transS(basePos);
mDoMtx_stack_c::YrotM(link->shape_angle.y);
g_susanooModel->setBaseTRMtx(mDoMtx_stack_c::get());
// Copia poses do Link e aplica parnoar.bck nas asas quando voando
if (g_isFlying) {
g_parnoarBck.entry(g_susanooModel->getModelData());
}
g_susanooModel->calc();
// Sincroniza a espada gigante (Greatsword) no osso weaponL
if (g_swordModel && g_jntWeaponL >= 0) {
g_swordModel->setBaseScale(scale);
g_swordModel->setBaseTRMtx(g_susanooModel->getAnmMtx(g_jntWeaponL));
g_swordModel->calc();
}
// Atualiza Hitboxes presas diretamente nos 5 ossos especificados
int boneIndices[5] = { g_jntHead, g_jntHandL, g_jntHandR, g_jntWeaponL, g_jntBackbone2 };
float boneRadii[5] = { 110.0f, 95.0f, 95.0f, 180.0f, 160.0f };
if (g_hitboxActive || link->checkCutType()) {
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
tevColor.r = static_cast(g_ghostColor[0] * 255.0f);
tevColor.g = static_cast(g_ghostColor[1] * 255.0f);
tevColor.b = static_cast(g_ghostColor[2] * 255.0f);
tevColor.a = static_cast(g_currentAlpha * 255.0f);
for (u16 i = 0; i < modelData->getMaterialNum(); i++) {
J3DMaterial* mat = modelData->getMaterialNodePointer(i);
mat->getTevBlock()->setTevColor(0, tevColor);
}
mDoExt_modelUpdateDL(model);
}
// ==========================================
// HOOKS PRINCIPAIS DO JOGO
// ==========================================
static HookAction on_link_execute_post(ModContext*, void* args, void*, void*) {
daAlink_c* link = mods::arg_val<daAlink_c*>(args, 0);
if (!link) return HOOK_CONTINUE;
InitSusanooResources();
if (g_isTransformed) {
// Contagem por HITS sofridos (não por valor de dano)
if (link->mDamageTimer > 0 && g_lastDamageTimer == 0) {
g_hitCounter++;
if (g_hitCounter >= 60) {
ToggleTransformation(link, false); // Desativa ao atingir 60 hits
}
}
g_lastDamageTimer = link->mDamageTimer;
// Afasta a câmera para enquadrar o gigante de 7x
dCam_getBody()->mDistance = 1450.0f;
UpdateFlightAndControls(link);
} else {
g_lastDamageTimer = 0;
}
UpdateSusanooModelAndHitboxes(link);
return HOOK_CONTINUE;
}
static HookAction on_link_draw_post(ModContext*, void*, void*, void*) {
if (g_currentAlpha > 0.01f) {
DrawGhostModel(g_susanooModel);
DrawGhostModel(g_swordModel);
}
return HOOK_CONTINUE;
}
// Intercepta o uso dos novos itens do inventário (Ativar/Desativar e Troca de Estilo)
static HookAction on_check_item_set_pre(ModContext*, void* args, void*, void*) {
daAlink_c* link = mods::arg_val<daAlink_c*>(args, 0);
u8 itemNo = mods::arg_val(args, 1);
if (itemNo == ITEM_SUSANOO_SOUL) {
ToggleTransformation(link, !g_isTransformed);
return HOOK_SKIP;
}
if (itemNo == ITEM_STYLE_PZ && g_isTransformed) {
g_currentStyle = STYLE_PUPPET_ZELDA;
return HOOK_SKIP;
}
if (itemNo == ITEM_STYLE_DS && g_isTransformed) {
g_currentStyle = STYLE_DEATH_SWORD;
return HOOK_SKIP;
}
return HOOK_CONTINUE;
}
// Aumenta drasticamente o alcance da mira Z-Targeting (L) enquanto transformado
static HookAction on_attention_run_pre(ModContext*, void* args, void*, void*) {
if (g_isTransformed) {
dAttention_c* attn = mods::arg_val<dAttention_c*>(args, 0);
if (attn) {
attn->mMaxDist = 12000.0f; // Alcance estendido para mirar de longe no ar
}
}
return HOOK_CONTINUE;
}
// ==========================================
// ABA NO MENU DO DUSKLIGHT (BOTÃO SELECT)
// ==========================================
static void on_imgui_render() {
if (ImGui::BeginTabItem("Armadura Espiritual")) {
ImGui::Text("Estado: %s", g_isTransformed ? "ATIVA (Susanoo 7x)" : "Desativada");
ImGui::Text("Hits Sofridos: %d / 60", g_hitCounter);
ImGui::Text("Modo de Voo: %s", g_isFlying ? "VOANDO (D-Pad Esq/Baixo)" : "No Chao (Segure A 0.75s)");
ImGui::Separator();
ImGui::ColorEdit3("Cor da Armadura (RGB)", g_ghostColor);
ImGui::Text("Opacidade Fixa: 60%%");
ImGui::Separator();
ImGui::Text("Estilo de Combate Ativo:");
if (ImGui::RadioButton("Puppet Zelda (B: Triangulo | Segurar 1s: Magia)", g_currentStyle == STYLE_PUPPET_ZELDA)) {
g_currentStyle = STYLE_PUPPET_ZELDA;
}
if (ImGui::RadioButton("Death Sword (B: Investida | Segurar 0.5s: 2 Orbes)", g_currentStyle == STYLE_DEATH_SWORD)) {
g_currentStyle = STYLE_DEATH_SWORD;
}
if (ImGui::Button(g_isTransformed ? "Desativar Susanoo" : "Invocar Susanoo")) {
if (daAlink_c* link = dComIfGp_getLinkPlayer()) {
ToggleTransformation(link, !g_isTransformed);
}
}
ImGui::EndTabItem();
}
}
// ==========================================
// INICIALIZAÇÃO DO MOD
// ==========================================
extern "C" {
MOD_EXPORT ModResult mod_initialize(ModError*) {
mods::hook::add_post(on_link_execute_post);
mods::hook::add_post(on_link_draw_post);
mods::hook::add_pre(on_check_item_set_pre);
mods::hook::add_pre(on_attention_run_pre);
mods::imgui::register_tab(on_imgui_render);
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
