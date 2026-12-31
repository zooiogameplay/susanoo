#include "mods/service.hpp"
#include "mods/svc/hook.hpp"
#include "mods/svc/log.hpp"

// Game & JSystem includes
#include "d/actor/d_a_alink.h"
#include "d/d_com_inf_game.h"
#include "m_Do/m_Do_ext.h"
#include "m_Do/m_Do_mtx.h"
#include "m_Do/m_Do_controller_pad.h"
#include "JSystem/J3DGraphAnimator/J3DModel.h"
#include "JSystem/J3DGraphAnimator/J3DAnimation.h"
#include <cstring>

DEFINE_MOD();

IMPORT_SERVICE(LogService, svc_log);
IMPORT_SERVICE(HookService, svc_hook);

// Hooks nas funções de atualização e renderização do Link
DEFINE_HOOK(&daAlink_c::execute, LinkExecute);
DEFINE_HOOK(&daAlink_c::draw, LinkDraw);

// Nomes exatos dos arquivos dentro de res/Object/Susanoo.arc
static const char* ARC_NAME = "Susanoo";
static const char* SUSANOO_BMD = "susanoo.bmd";
static const char* SWORD_BMD = "al_swm.bmd";
static const char* FLOAT_BCK = "parnoar.bck";

// Escala 7x conforme solicitado
static const float SUSANOO_SCALE = 7.0f;

// 2 segundos a 30 FPS = 60 frames
static const int HOLD_A_FRAMES_REQUIRED = 60;

// Estado do Susanoo
static bool g_susanooActive = false;
static int g_holdACounter = 0;
static bool g_toggledThisHold = false;
static bool g_resLoaded = false;
static bool g_resRequested = false;
static bool g_loggedError = false;
static int g_loadTimer = 0;

static J3DModel* g_susanooModel = nullptr;
static J3DModel* g_swordLeftModel = nullptr;
static J3DModel* g_swordRightModel = nullptr;
static mDoExt_bckAnm* g_floatAnm = nullptr;

// Índices dos ossos (joints)
static u16 g_headJointIdx = 0xFFFF;
static u16 g_weaponLJointIdx = 0xFFFF;
static u16 g_weaponRJointIdx = 0xFFFF;

static u16 findJointIndex(J3DModelData* modelData, const char* jointName) {
    if (!modelData || !modelData->getJointTree().getJointName()) return 0xFFFF;
    JUTNameTab* nameTab = modelData->getJointTree().getJointName();
    for (u16 i = 0; i < modelData->getJointNum(); i++) {
        if (std::strcmp(nameTab->getName(i), jointName) == 0) {
            return i;
        }
    }
    return 0xFFFF;
}

static bool initSusanooResources() {
    if (g_susanooModel != nullptr) return true;

    // 1. Solicita o carregamento do Susanoo.arc na fila do jogo uma vez
    if (!g_resRequested) {
        int setRes = dComIfG_setObjectRes(ARC_NAME, (u8)0, nullptr);
        mods::log::info("Susanoo: Solicitado setObjectRes (retorno={})", setRes);
        g_resRequested = true;
    }

    // 2. Sincroniza e verifica se o .arc já terminou de carregar na memória
    int syncPhase = dComIfG_syncObjectRes(ARC_NAME);
    if (syncPhase != 0) {
        g_loadTimer++;
        if (g_loadTimer == 60 && !g_loggedError) {
            mods::log::error("Susanoo ERRO: Nao achou res/Object/Susanoo.arc! (syncPhase={})", syncPhase);
            g_loggedError = true;
        }
        return false;
    }

    J3DModelData* susanooData = (J3DModelData*)dComIfG_getObjectRes(ARC_NAME, SUSANOO_BMD);
    J3DModelData* swordData = (J3DModelData*)dComIfG_getObjectRes(ARC_NAME, SWORD_BMD);
    J3DAnmTransform* bckData = (J3DAnmTransform*)dComIfG_getObjectRes(ARC_NAME, FLOAT_BCK);

    if (!susanooData || !swordData || !bckData) {
        if (!g_loggedError) {
            if (!susanooData) mods::log::error("Susanoo ERRO: susanoo.bmd nao encontrado dentro do Susanoo.arc!");
            if (!swordData) mods::log::error("Susanoo ERRO: al_swm.bmd nao encontrado dentro do Susanoo.arc!");
            if (!bckData) mods::log::error("Susanoo ERRO: parnoar.bck nao encontrado dentro do Susanoo.arc!");
            g_loggedError = true;
        }
        return false;
    }

    g_susanooModel = mDoExt_J3DModel__create(susanooData, 0x80000, 0x11000084);
    g_swordLeftModel = mDoExt_J3DModel__create(swordData, 0x80000, 0x11000084);
    g_swordRightModel = mDoExt_J3DModel__create(swordData, 0x80000, 0x11000084);

    if (!g_susanooModel || !g_swordLeftModel || !g_swordRightModel) {
        if (!g_loggedError) {
            mods::log::error("Susanoo ERRO: Falha ao criar J3DModel na memoria!");
            g_loggedError = true;
        }
        return false;
    }

    g_floatAnm = new mDoExt_bckAnm();
    g_floatAnm->init(bckData, TRUE, J3DFrameCtrl::EMode_LOOP, 1.0f, 0, -1, false);

    g_headJointIdx = findJointIndex(susanooData, "head");
    g_weaponLJointIdx = findJointIndex(susanooData, "weaponL");
    g_weaponRJointIdx = findJointIndex(susanooData, "weaponR");

    g_resLoaded = true;
    mods::log::info("Susanoo: Todos os modelos e animacoes carregados com sucesso!");
    return true;
}

static void on_link_execute_post(ModContext*, void* args, void*, void*) {
    daAlink_c* link = mods::arg_ref<daAlink_c*>(args, 0);
    if (!link) return;

    bool holdingA = ((mDoCPd_c::getHold(PAD_1) | mDoCPd_c::getHold(PAD_2)) & PAD_BUTTON_A) != 0;

    if (holdingA) {
        if (g_holdACounter < HOLD_A_FRAMES_REQUIRED) {
            g_holdACounter++;
        }
        if (g_holdACounter >= HOLD_A_FRAMES_REQUIRED && !g_toggledThisHold) {
            g_susanooActive = !g_susanooActive;
            g_toggledThisHold = true;
            g_loggedError = false;
            g_loadTimer = 0;
            if (g_susanooActive) {
                mods::log::info("Susanoo: ATIVADO! Carregando arquivos...");
            } else {
                mods::log::info("Susanoo: DESATIVADO!");
            }
        }
    } else {
        g_holdACounter = 0;
        g_toggledThisHold = false;
    }

    if (!g_susanooActive) {
        return;
    }

    if (!initSusanooResources()) {
        return;
    }

    // 1. Roda a animação parado no ar (parnoar.bck)
    if (g_floatAnm) {
        g_floatAnm->play();
        g_floatAnm->entry(g_susanooModel->getModelData());
    }

    // 2. Posiciona e escala o Susanoo em 7x o tamanho do Link
    cXyz scale(SUSANOO_SCALE, SUSANOO_SCALE, SUSANOO_SCALE);
    g_susanooModel->setBaseScale(scale);

    mDoMtx_stack_c::transS(link->current.pos);
    mDoMtx_stack_c::ZXYrotM(link->shape_angle);
    g_susanooModel->setBaseTRMtx(mDoMtx_stack_c::get());

    g_susanooModel->calc();

    // 3. Fixa o Link no osso da cabeça ("head")
    if (g_headJointIdx != 0xFFFF) {
        MtxP headMtx = g_susanooModel->getAnmMtx(g_headJointIdx);
        cXyz headPos(headMtx[0][3], headMtx[1][3], headMtx[2][3]);

        if (link->mpLinkModel) {
            mDoMtx_stack_c::transS(headPos);
            mDoMtx_stack_c::ZXYrotM(link->shape_angle);
            link->mpLinkModel->setBaseTRMtx(mDoMtx_stack_c::get());
        }
    }

    // 4. Prende a espada esquerda no osso "weaponL"
    if (g_weaponLJointIdx != 0xFFFF && g_swordLeftModel) {
        MtxP leftHandMtx = g_susanooModel->getAnmMtx(g_weaponLJointIdx);
        g_swordLeftModel->setBaseScale(scale);
        g_swordLeftModel->setBaseTRMtx(leftHandMtx);
        g_swordLeftModel->calc();
    }

    // 5. Prende a espada direita no osso "weaponR"
    if (g_weaponRJointIdx != 0xFFFF && g_swordRightModel) {
        MtxP rightHandMtx = g_susanooModel->getAnmMtx(g_weaponRJointIdx);
        g_swordRightModel->setBaseScale(scale);
        g_swordRightModel->setBaseTRMtx(rightHandMtx);
        g_swordRightModel->calc();
    }
}

static void on_link_draw_post(ModContext*, void*, void*, void*) {
    if (g_susanooActive && g_resLoaded && g_susanooModel) {
        mDoExt_modelUpdateDL(g_susanooModel);

        if (g_swordLeftModel && g_weaponLJointIdx != 0xFFFF) {
            mDoExt_modelUpdateDL(g_swordLeftModel);
        }
        if (g_swordRightModel && g_weaponRJointIdx != 0xFFFF) {
            mDoExt_modelUpdateDL(g_swordRightModel);
        }
    }
}

extern "C" {
MOD_EXPORT ModResult mod_initialize(ModError*) {
    mods::log::info("Susanoo: Iniciando mod_initialize...");

    ModResult resExec = mods::hook::add_post<LinkExecute>(on_link_execute_post);
    if (resExec != MOD_OK) {
        mods::log::error("Susanoo: falha ao instalar hook em daAlink_c::execute");
        return resExec;
    }

    ModResult resDraw = mods::hook::add_post<LinkDraw>(on_link_draw_post);
    if (resDraw != MOD_OK) {
        mods::log::error("Susanoo: falha ao instalar hook em daAlink_c::draw");
        return resDraw;
    }

    mods::log::info("Susanoo mod inicializado com sucesso!");
    return MOD_OK;
}

MOD_EXPORT ModResult mod_update(ModError*) {
    return MOD_OK;
}

MOD_EXPORT ModResult mod_shutdown(ModError*) {
    g_susanooModel = nullptr;
    g_swordLeftModel = nullptr;
    g_swordRightModel = nullptr;
    if (g_floatAnm) {
        delete g_floatAnm;
        g_floatAnm = nullptr;
    }
    g_resLoaded = false;
    g_resRequested = false;
    return MOD_OK;
}
}
