#include "mods/service.hpp"
#include "mods/svc/hook.hpp"
#include "mods/svc/log.hpp"
#include "mods/svc/resource.h"

// Game & JSystem includes
#include "d/actor/d_a_alink.h"
#include "d/d_com_inf_game.h"
#include "m_Do/m_Do_ext.h"
#include "m_Do/m_Do_mtx.h"
#include "m_Do/m_Do_controller_pad.h"
#include "JSystem/JKernel/JKRHeap.h"
#include "JSystem/JKernel/JKRExpHeap.h"
#include "JSystem/J3DGraphLoader/J3DModelLoader.h"
#include "JSystem/J3DGraphLoader/J3DAnmLoader.h"
#include "JSystem/J3DGraphAnimator/J3DModel.h"
#include "JSystem/J3DGraphAnimator/J3DAnimation.h"
#include <cstring>
#include <cstdio>

DEFINE_MOD();

IMPORT_SERVICE(LogService, svc_log);
IMPORT_SERVICE(HookService, svc_hook);
IMPORT_SERVICE(ResourceService, svc_resource);

DEFINE_HOOK(&daAlink_c::execute, LinkExecute);
DEFINE_HOOK(&daAlink_c::draw, LinkDraw);

static const float SUSANOO_SCALE = 7.0f;
static const int HOLD_A_FRAMES_REQUIRED = 60;

static bool g_susanooActive = false;
static int g_holdACounter = 0;
static bool g_toggledThisHold = false;
static bool g_resLoaded = false;
static bool g_loggedError = false;

// Buffers alinhados em 32 bytes na memória do jogo (exigência do GX/J3D)
static void* g_alignedSusanooData = nullptr;
static void* g_alignedSwordData = nullptr;
static void* g_alignedBckData = nullptr;

static J3DModel* g_susanooModel = nullptr;
static J3DModel* g_swordLeftModel = nullptr;
static J3DModel* g_swordRightModel = nullptr;
static mDoExt_bckAnm* g_floatAnm = nullptr;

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

static void* loadAlignedFromBundle(const char* filename) {
    const char* prefixes[] = {"Object/", "object/", "res/Object/", "res/object/", ""};
    char fullPath[128];

    for (const char* prefix : prefixes) {
        std::snprintf(fullPath, sizeof(fullPath), "%s%s", prefix, filename);
        if (svc_resource->file_exists(mod_ctx, fullPath)) {
            ResourceBuffer tempBuf = RESOURCE_BUFFER_INIT;
            ModResult res = svc_resource->load(mod_ctx, fullPath, &tempBuf);
            if (res == MOD_OK && tempBuf.data != nullptr && tempBuf.size > 0) {
                // Aloca no GameHeap com alinhamento obrigatório de 32 bytes
                void* alignedMem = JKRHeap::alloc(tempBuf.size, 32, (JKRHeap*)mDoExt_getGameHeap());
                if (alignedMem) {
                    std::memcpy(alignedMem, tempBuf.data, tempBuf.size);
                    mods::log::info("Susanoo: Carregado e alinhado {} ({} bytes)", fullPath, tempBuf.size);
                }
                svc_resource->free(mod_ctx, &tempBuf);
                return alignedMem;
            }
        }
    }

    mods::log::error("Susanoo ERRO: Nao encontrou '{}' dentro do .dusk!", filename);
    return nullptr;
}

static bool initSusanooResources() {
    if (g_susanooModel != nullptr) return true;

    mods::log::info("Susanoo: Passo 1 - Lendo arquivos alinhados...");
    if (!g_alignedSusanooData) g_alignedSusanooData = loadAlignedFromBundle("susanoo.bmd");
    if (!g_alignedSwordData) g_alignedSwordData = loadAlignedFromBundle("al_swm.bmd");
    if (!g_alignedBckData) g_alignedBckData = loadAlignedFromBundle("parnoar.bck");

    if (!g_alignedSusanooData || !g_alignedSwordData || !g_alignedBckData) {
        g_loggedError = true;
        return false;
    }

    // Troca temporariamente para o GameHeap (que tem espaço de sobra para modelos grandes)
    JKRHeap* prevHeap = mDoExt_setCurrentHeap((JKRHeap*)mDoExt_getGameHeap());

    mods::log::info("Susanoo: Passo 2 - Carregando susanoo.bmd via J3DModelLoader...");
    J3DModelData* susanooData = J3DModelLoaderDataBase::load(g_alignedSusanooData, 0x240000);

    mods::log::info("Susanoo: Passo 3 - Carregando al_swm.bmd via J3DModelLoader...");
    J3DModelData* swordData = J3DModelLoaderDataBase::load(g_alignedSwordData, 0x240000);

    mods::log::info("Susanoo: Passo 4 - Carregando parnoar.bck via J3DAnmLoader...");
    J3DAnmTransform* bckData = (J3DAnmTransform*)J3DAnmLoaderDataBase::load(g_alignedBckData);

    if (!susanooData || !swordData || !bckData) {
        mDoExt_setCurrentHeap(prevHeap);
        mods::log::error("Susanoo ERRO: J3DLoader retornou nulo!");
        g_loggedError = true;
        return false;
    }

    mods::log::info("Susanoo: Passo 5 - Criando instancias J3DModel...");
    g_susanooModel = mDoExt_J3DModel__create(susanooData, 0x80000, 0x11000084);
    g_swordLeftModel = mDoExt_J3DModel__create(swordData, 0x80000, 0x11000084);
    g_swordRightModel = mDoExt_J3DModel__create(swordData, 0x80000, 0x11000084);

    if (!g_susanooModel || !g_swordLeftModel || !g_swordRightModel) {
        mDoExt_setCurrentHeap(prevHeap);
        mods::log::error("Susanoo ERRO: Falha ao criar J3DModel!");
        g_loggedError = true;
        return false;
    }

    mods::log::info("Susanoo: Passo 6 - Inicializando animacao parnoar.bck...");
    g_floatAnm = new mDoExt_bckAnm();
    g_floatAnm->init(bckData, TRUE, J3DFrameCtrl::EMode_LOOP, 1.0f, 0, -1, false);

    mDoExt_setCurrentHeap(prevHeap);

    g_headJointIdx = findJointIndex(susanooData, "head");
    g_weaponLJointIdx = findJointIndex(susanooData, "weaponL");
    g_weaponRJointIdx = findJointIndex(susanooData, "weaponR");

    mods::log::info("Susanoo: Ossos encontrados -> head={}, weaponL={}, weaponR={}",
        g_headJointIdx, g_weaponLJointIdx, g_weaponRJointIdx);

    g_resLoaded = true;
    mods::log::info("Susanoo: PRONTO! Renderizando na tela!");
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
            if (g_susanooActive) {
                mods::log::info("Susanoo: ATIVADO!");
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

    if (g_floatAnm) {
        g_floatAnm->play();
        g_floatAnm->entry(g_susanooModel->getModelData());
    }

    cXyz scale(SUSANOO_SCALE, SUSANOO_SCALE, SUSANOO_SCALE);
    g_susanooModel->setBaseScale(scale);

    mDoMtx_stack_c::transS(link->current.pos);
    mDoMtx_stack_c::ZXYrotM(link->shape_angle);
    g_susanooModel->setBaseTRMtx(mDoMtx_stack_c::get());

    g_susanooModel->calc();

    if (g_headJointIdx != 0xFFFF) {
        MtxP headMtx = g_susanooModel->getAnmMtx(g_headJointIdx);
        cXyz headPos(headMtx[0][3], headMtx[1][3], headMtx[2][3]);

        if (link->mpLinkModel) {
            mDoMtx_stack_c::transS(headPos);
            mDoMtx_stack_c::ZXYrotM(link->shape_angle);
            link->mpLinkModel->setBaseTRMtx(mDoMtx_stack_c::get());
        }
    }

    if (g_weaponLJointIdx != 0xFFFF && g_swordLeftModel) {
        MtxP leftHandMtx = g_susanooModel->getAnmMtx(g_weaponLJointIdx);
        g_swordLeftModel->setBaseScale(scale);
        g_swordLeftModel->setBaseTRMtx(leftHandMtx);
        g_swordLeftModel->calc();
    }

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
    if (g_alignedSusanooData) { JKRHeap::free(g_alignedSusanooData, nullptr); g_alignedSusanooData = nullptr; }
    if (g_alignedSwordData) { JKRHeap::free(g_alignedSwordData, nullptr); g_alignedSwordData = nullptr; }
    if (g_alignedBckData) { JKRHeap::free(g_alignedBckData, nullptr); g_alignedBckData = nullptr; }
    g_resLoaded = false;
    return MOD_OK;
}
}
