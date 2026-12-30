#include <dusklight/mod.hpp>
#include <d/actor/d_a_alink.h>
#include <d/d_com_inf_game.h>
#include <m_Do/m_Do_ext.h>
#include <m_Do/m_Do_mtx.h>
#include <m_Do/m_Do_controller_pad.h>
#include <JSystem/J3DGraphAnimator/J3DModel.h>
#include <JSystem/J3DGraphAnimator/J3DAnimation.h>
#include <cstring>

// Nomes exatos dos arquivos dentro de res/Object/Susanoo.arc
static const char* ARC_NAME = "Susanoo";
static const char* SUSANOO_BMD = "susanoo.bmd";
static const char* SWORD_BMD = "al_swm.bmd";
static const char* FLOAT_BCK = "parnoar.bck";

// Escala 7x conforme solicitado
static const float SUSANOO_SCALE = 7.0f;

// Variáveis de estado do mod
static bool g_susanooActive = false;
static int g_toggleCooldown = 0;
static bool g_resLoaded = false;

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

    int phase = dComIfG_setObjectRes(ARC_NAME, (u8)0, nullptr);
    if (phase != cPhs_COMPLEATE_e) {
        return false;
    }

    J3DModelData* susanooData = (J3DModelData*)dComIfG_getObjectRes(ARC_NAME, SUSANOO_BMD);
    J3DModelData* swordData = (J3DModelData*)dComIfG_getObjectRes(ARC_NAME, SWORD_BMD);
    J3DAnmTransform* bckData = (J3DAnmTransform*)dComIfG_getObjectRes(ARC_NAME, FLOAT_BCK);

    if (!susanooData || !swordData || !bckData) {
        return false;
    }

    g_susanooModel = mDoExt_J3DModel__create(susanooData, 0x80000, 0x11000084);
    g_swordLeftModel = mDoExt_J3DModel__create(swordData, 0x80000, 0x11000084);
    g_swordRightModel = mDoExt_J3DModel__create(swordData, 0x80000, 0x11000084);

    if (!g_susanooModel || !g_swordLeftModel || !g_swordRightModel) {
        return false;
    }

    g_floatAnm = new mDoExt_bckAnm();
    g_floatAnm->init(bckData, TRUE, J3DFrameCtrl::EMode_LOOP, 1.0f, 0, -1, false);

    g_headJointIdx = findJointIndex(susanooData, "head");
    g_weaponLJointIdx = findJointIndex(susanooData, "weaponL");
    g_weaponRJointIdx = findJointIndex(susanooData, "weaponR");

    g_resLoaded = true;
    return true;
}

DUSKLIGHT_HOOK(int, daAlink_execute, daAlink_c* link) {
    int ret = original(link);
    if (!link) return ret;

    if (g_toggleCooldown > 0) {
        g_toggleCooldown--;
    }

    u32 heldButtons = mDoCPd_c::getHold(PAD_1);
    u32 trigButtons = mDoCPd_c::getTrig(PAD_1);
    u32 allButtons = heldButtons | trigButtons;

    // RT no controle de Xbox equivale ao botão R do GameCube (CButton::R)
    bool holdingRT = (allButtons & CButton::R) != 0;
    bool pressedCLeft = (allButtons & CButton::C_LEFT) != 0;

    if (holdingRT && pressedCLeft && g_toggleCooldown == 0) {
        g_susanooActive = !g_susanooActive;
        g_toggleCooldown = 30;
    }

    if (!g_susanooActive) {
        return ret;
    }

    if (!initSusanooResources()) {
        return ret;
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

    return ret;
}

DUSKLIGHT_HOOK(int, daAlink_draw, daAlink_c* link) {
    int ret = original(link);

    if (g_susanooActive && g_resLoaded && g_susanooModel) {
        mDoExt_modelUpdateDL(g_susanooModel);

        if (g_swordLeftModel && g_weaponLJointIdx != 0xFFFF) {
            mDoExt_modelUpdateDL(g_swordLeftModel);
        }
        if (g_swordRightModel && g_weaponRJointIdx != 0xFFFF) {
            mDoExt_modelUpdateDL(g_swordRightModel);
        }
    }

    return ret;
}

DUSKLIGHT_MOD_INIT() {
    DUSKLIGHT_INSTALL_HOOK(daAlink_c::execute, daAlink_execute);
    DUSKLIGHT_INSTALL_HOOK(daAlink_c::draw, daAlink_draw);
}
