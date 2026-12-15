/*
        Copyright 2021 devMiyax(smiyaxdev@gmail.com)

This file is part of YabaSanshiro.

        YabaSanshiro is free software; you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation; either version 2 of the License, or
(at your option) any later version.

YabaSanshiro is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

        You should have received a copy of the GNU General Public License
along with YabaSanshiro; if not, write to the Free Software
Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA 02110-1301  USA
*/

#include "VdpPipelineFactory.h"
#include "VdpPipeline.h"
#include "VIDVulkan.h"
#include "../libretro/log.h"


VdpPipelineFactory::VdpPipelineFactory() {

}

VdpPipelineFactory::~VdpPipelineFactory() {
  for (size_t i = 0; i < garbageCollction.size(); i++) {
    delete garbageCollction[i];
  }
  garbageCollction.clear();

#ifdef __LIBRETRO__
  /* The shared entries own the real pipelines; the objects above only borrowed
     them, so releasing the factory's reference is what destroys them. */
  for (auto & entry : sharedPipelines) {
    VdpPipelineSharedRelease(entry.second);
  }
  sharedPipelines.clear();
#endif
}


void VdpPipelineFactory::dumpAllShaderTexts(VIDVulkan * vulkan,
                                           TextureManager * tm,
                                           VertexManager * vm) {
  int count = 0;
  int fallback = 0;
  const bool saved_text_only = text_only;
  text_only = true;
  for (int i = PG_NORMAL; i < PG_MAX; i++) {
    if (getenv("YAB_VK_AOT_DEBUG")) fprintf(stderr, "aot-enum id=%d\n", i);
    VdpPipeline * p = getPipeline((YglPipelineId)i, vulkan, tm, vm);
    if (p == NULL) continue;
    count++;
    if (p->generic_fallback) {
      fallback++;
      LOG_INFO("aot-enum: pipeline id %d has no dedicated class (generic shader)", i);
    }
    p->dumpShaderTexts();
  }
  text_only = saved_text_only;
  LOG_INFO("aot-enum: %d pipeline id(s), %d generic fallback(s)", count, fallback);
}

VdpPipeline * VdpPipelineFactory::getPipeline(
  YglPipelineId id,
  VIDVulkan * vulkan,
  TextureManager * tm,
  VertexManager * vm
) {

  VdpPipeline * current = nullptr;

#ifdef __LIBRETRO__
  /* The build-time text collector calls this with no renderer: it only needs
     the constructors' shader strings, so the device is left unset. */
  if (vulkan != nullptr && vk_device == VK_NULL_HANDLE) {
    vk_device = vulkan->getDevice();   /* the shared-entry destructor needs it */
  }
#endif

  current = findInGarbage(id);
  if (current != NULL) {
    return current;
  }

  switch (id) {
  case PG_VDP2_NORMAL_CRAM:
    current = new VdpPipelineCram(vulkan, tm, vm);
    break;
  case PG_NORMAL:
    current = new VdpPipeline(vulkan, tm, vm);
    break;
  case PG_VFP1_GOURAUDSAHDING:
    current = new Vdp1GroundShading(vulkan, tm, vm);
    break;
  case PG_VFP1_GOURAUDSAHDING_CLIP_INSIDE:
    current = new Vdp1GroundShadingClipInside(vulkan, tm, vm);
    break;
  case PG_VFP1_GOURAUDSAHDING_CLIP_OUTSIDE:
    current = new Vdp1GroundShadingClipOutside(vulkan, tm, vm);
    break;
  case PG_VFP1_GOURAUDSAHDING_SPD:
    current = new Vdp1GroundShadingSpd(vulkan, tm, vm);
    break;
  case PG_VFP1_GOURAUDSAHDING_SPD_CLIP_INSIDE:
    current = new Vdp1GroundShadingSpdClipInside(vulkan, tm, vm);
    break;
  case PG_VFP1_GOURAUDSAHDING_SPD_CLIP_OUTSIDE:
    current = new Vdp1GroundShadingSpdClipOutside(vulkan, tm, vm);
    break;
  case PG_VDP2_RBG_CRAM_LINE:
    current = new VdpRbgCramLinePipeline(vulkan, tm, vm);
    break;
  case PG_VFP1_GOURAUDSAHDING_HALFTRANS:
    current = new VDP1GlowShadingAndHalfTransOperation(vulkan, tm, vm);
    break;
  case PG_VFP1_GOURAUDSAHDING_HALFTRANS_CLIP_INSIDE:
    current = new VDP1GlowShadingAndHalfTransOperationClipInside(vulkan, tm, vm);
    break;
  case PG_VFP1_GOURAUDSAHDING_HALFTRANS_CLIP_OUTSIDE:
    current = new VDP1GlowShadingAndHalfTransOperationClipOutside(vulkan, tm, vm);
    break;
  case PG_VFP1_MESH:
    current = new VDP1Mesh(vulkan, tm, vm);
    break;
  case PG_VFP1_MESH_CLIP_INSIDE:
    current = new VDP1MeshClipInside(vulkan, tm, vm);
    break;
  case PG_VFP1_MESH_CLIP_OUTSIDE:
    current = new VDP1MeshClipOutside(vulkan, tm, vm);
    break;
  case PG_VFP1_HALF_LUMINANCE:
    current = new VDP1HalfLuminance(vulkan, tm, vm);
    break;
  case PG_VFP1_HALF_LUMINANCE_INSIDE:
    current = new VDP1HalfLuminanceClipInside(vulkan, tm, vm);
    break;
  case PG_VFP1_HALF_LUMINANCE_OUTSIDE:
    current = new VDP1HalfLuminanceClipOutside(vulkan, tm, vm);
    break;
  case PG_VFP1_SHADOW:
    current = new VDP1Shadow(vulkan, tm, vm);
    break;
  case PG_VFP1_SHADOW_CLIP_INSIDE:
    current = new VDP1ShadowClipInside(vulkan, tm, vm);
    break;
  case PG_VFP1_SHADOW_CLIP_OUTSIDE:
    current = new VDP1ShadowClipOutsize(vulkan, tm, vm);
    break;
  case PG_VDP2_ADDBLEND:
    current = new VdpPipelineAdd(vulkan, tm, vm);
    break;
  case PG_VDP2_ADDCOLOR_CRAM:
    current = new VdpPipelineCramAdd(vulkan, tm, vm);
    break;
  case PG_LINECOLOR_INSERT:
    current = new VdpLineCol(vulkan, tm, vm);
    break;
  case PG_LINECOLOR_INSERT_CRAM:
    current = new VdpCramLine(vulkan, tm, vm);
    break;
  case PG_VDP2_MOSAIC:
    current = new VdpPipelineMosaic(vulkan, tm, vm);
    break;
  case PG_VDP2_BLUR:
    current = new VdpPipelineBlur(vulkan, tm, vm);
    break;
  case PG_VDP1_SYSTEM_CLIP:
    current = new VDP1SystemClip(vulkan, tm, vm);
    break;
  case PG_VDP1_USER_CLIP:
    current = new VDP1UserClip(vulkan, tm, vm);
    break;
  case PG_NORMAL_DSTALPHA:
    current = new VdpPipelineDst(vulkan, tm, vm);
    break;
  case PG_VDP2_NORMAL_CRAM_DSTALPHA:
    current = new VdpPipelineCramDst(vulkan, tm, vm);
    break;
  case PG_VDP2_NOBLEND:
    current = new VdpPipelineNoblend(vulkan, tm, vm);
    break;
  case PG_VDP2_NOBLEND_CRAM:
    current = new VdpPipelineCramNoblend(vulkan, tm, vm);
    break;
  case PG_VDP2_NORMAL_CRAM_SPECIAL_PRIORITY_COLOROFFSET:
    current = new VdpPipelineSpecialPriorityColorOffset(vulkan, tm, vm);
    break;
  case PG_VDP2_PER_LINE_ALPHA_DST:
    current = new VdpPipelinePerLineDst(vulkan, tm, vm);
    break;
  case PG_VDP2_PER_LINE_ALPHA:
    current = new VdpPipelinePerLine(vulkan, tm, vm);
    break;
  default:
    /* An id with no dedicated class.  dumpAllShaderTexts() walks every enum
       value on purpose, so only a real caller is worth reporting: the generic
       object renders with the plain program, and for some of these ids the GL
       renderer has a shader this path does not (line-colour destination alpha,
       the palette mosaic variant), so a hit is a picture difference to look at,
       not noise.  Release builds keep going with the generic program;
       assertion-enabled builds still stop here. */
    if (!text_only) {
      static bool warned[PG_MAX] = { false };
      const int id_number = (int)id;
      if (id_number > 0 && id_number < PG_MAX && !warned[id_number]) {
        warned[id_number] = true;
        LOG_WARN("vk: pipeline id %d has no dedicated class; using the generic shader",
                 id_number);
      }
      assert(0);
    }
    current = new VdpPipeline(vulkan, tm, vm);
    current->generic_fallback = true;
    /* The generic object comes out of its constructor labelled PG_NORMAL, but it
       is filed under the id that was asked for.  Filing it under PG_NORMAL (what
       the mismatched field used to do) left a NORMAL object in the pool for an
       id nobody can request again, and handed that object to whatever asked for
       PG_NORMAL next. */
    current->prgid = id;
    break;
  }

  current->setRenderPass(this->renderPass);
#ifdef __LIBRETRO__
  /* One compiled pipeline per id, shared by every object that switches to it.
     The standalone renderer keeps its original one-pipeline-per-object path:
     this is a port-side optimisation for the low-end target, not a behaviour
     change the desktop front ends asked for. */
  current->setShared(getShared(id));
#endif
  if (!text_only) current->createGraphicsPipeline();
  return current;
}

VdpPipelineShared * VdpPipelineFactory::getShared(YglPipelineId id) {
  auto it = sharedPipelines.find((int)id);
  if (it != sharedPipelines.end()) {
    return it->second;
  }
  VdpPipelineShared * s = new VdpPipelineShared();
  s->refs = 1;             /* the map entry itself */
  s->device = vk_device;
  sharedPipelines[(int)id] = s;
  return s;
}

void VdpPipelineFactory::garbage(VdpPipeline * p) {

  for (int i = 0; i < garbageCollction.size(); i++) {
    if (garbageCollction[i] == p) {
      return;
    }
  }

  /* Keeps the storage: the object is pooled per id and re-filled next field. */
  p->clearQuads();
  garbageCollction.push_back(p);
}

VdpPipeline * VdpPipelineFactory::findInGarbage(YglPipelineId id) {

  VdpPipeline * p;
  int removeIndex = -1;
  for (int i = 0; i < garbageCollction.size(); i++) {
    if (garbageCollction[i]->prgid == id) {
      p = garbageCollction[i];
      removeIndex = i;
      break;
    }
  }

  if (removeIndex != -1) {
    garbageCollction.erase(garbageCollction.begin() + removeIndex);
    return p;
  }
  return NULL;
}

void VdpPipelineFactory::dicardAllPielines() {
  /* This is a one-shot event (a polygon-mode or render-pass change; the caller
     clears its flag right after).  It used to run every VDP1 frame, because the
     caller's flag was never cleared, which is why everything dropped here was
     leaked on purpose.  Free it now: a submitted command buffer may still
     reference the pipelines, and the core's submissions carry no fence, so wait
     for the device -- through the front end's helper, i.e. under lock_queue --
     before the first destroy. */
  LOG_DEBUG("vkp: discard %u object(s) + %u shared",
            (unsigned)garbageCollction.size(), (unsigned)sharedPipelines.size());
#ifdef __LIBRETRO__
  /* Nothing to free: the two discards at init get here before the first
     pipeline exists. */
  if (vk_device != VK_NULL_HANDLE &&
      (!garbageCollction.empty() || !sharedPipelines.empty())) {
    yabLibretroVkDeviceWaitIdle(vk_device);
  }
  for (size_t i = 0; i < garbageCollction.size(); i++) {
    /* Per-object state only (uniform buffer, descriptor pool); the shared entry
       is released and dies with its last borrower. */
    delete garbageCollction[i];
  }
  garbageCollction.clear();
  /* Drop the factory's own reference to each entry: an entry still borrowed by
     an object outside this factory (a VDP2 layer object that outlives a polygon
     mode change) stays alive until that object is released. */
  for (auto & entry : sharedPipelines) {
    VdpPipelineSharedRelease(entry.second);
  }
  sharedPipelines.clear();
#else
  garbageCollction.clear();
#endif
}
