/*  YabaSanshiro -- the GLSL texts the Vulkan renderer compiles.

    This translation unit holds every shader text the renderer can ask for, and
    nothing else: no Vulkan and no GL header is included, so the build-time
    corpus generator can link it on the host and produce the prebuilt shader
    table on a machine with neither a GPU nor a driver (see
    vulkan/aotgen/collect_vk_shader_texts.cpp).

    The constructors in VdpPipeline.cpp/FramebufferRenderer.cpp/Vdp1Renderer.cpp
    and the RBG generator take their sources from here, so a text exists once:
    a change in this file is what the renderer compiles and what the table
    generator compiles into the core, by construction.

    Each accessor returns a reference to a function-local static string: the
    texts are constant, built the first time a program asks for one.
*/

#include "VkShaderTexts.h"

#include <cstdio>
#include <cstring>

/* ------------------------------------------------------------------ */
/* VDP2 rotation-background compute shader texts (RBG generator).  The
   fragments and the base arrays are shared by the GL compute path and the
   Vulkan one; they live here so the build-time collector can compose the
   cross product without linking either renderer. */
extern "C" {

extern const char prg_generate_rbg_base[] =
#if defined(_OGLES3_)
"#version 310 es \n"
"precision highp float; \n"
"precision highp int;\n"
"precision highp image2D;\n"
#else
"#version 430 \n"
#endif
"#pragma optionNV(inline all)\n"
"layout(local_size_x = %d, local_size_y = %d, local_size_z = 1) in;\n"
"layout(rgba8, binding = 0)  uniform writeonly image2D outSurface;\n"
"layout(std430, binding = 1) readonly buffer VDP2 { uint vram[]; };\n"
"struct vdp2rotationparameter_struct{ \n"
" uint PlaneAddrv[16];\n"
" float Xst;\n"
" float Yst;\n"
" float Zst;\n"
" float deltaXst;\n"
" float deltaYst;\n"
" float deltaX;\n"
" float deltaY;\n"
" float A;\n"
" float B;\n"
" float C;\n"
" float D;\n"
" float E;\n"
" float F;\n"
" float Px;\n"
" float Py;\n"
" float Pz;\n"
" float Cx;\n"
" float Cy;\n"
" float Cz;\n"
" float Mx;\n"
" float My;\n"
" float kx;\n"
" float ky;\n"
" float KAst;\n"
" float deltaKAst;\n"
" float deltaKAx;\n"
" uint coeftbladdr;\n"
" int coefenab;\n"
" int coefmode;\n"
" int coefdatasize;\n"
" int use_coef_for_linecolor;\n"
" float Xp;\n"
" float Yp;\n"
" float dX;\n"
" float dY;\n"
" int screenover;\n"
" int msb;\n"
" uint charaddr;\n"
" int planew, planew_bits, planeh, planeh_bits;\n"
" int MaxH, MaxV;\n"
" float Xsp;\n"
" float Ysp;\n"
" float dx;\n"
" float dy;\n"
" float lkx;\n"
" float lky;\n"
" int KtablV;\n"
" int ShiftPaneX;\n"
" int ShiftPaneY;\n"
" int MskH;\n"
" int MskV;\n"
" uint lineaddr;\n"
" int k_mem_type;\n"
" uint over_pattern_name;\n"
" int linecoefenab;\n"
"};\n"
"layout(std430, binding = 2) readonly buffer vdp2Param { \n"
"  vdp2rotationparameter_struct para[2];\n"
"};\n"
"layout(std140, binding = 3) uniform  RBGDrawInfo { \n"
"  float hres_scale; \n"
"  float vres_scale; \n"
"  int cellw_; \n"
"  int cellh_; \n"
"  uint paladdr_; \n"
"  int pagesize; \n"
"  int patternshift; \n"
"  int planew; \n"
"  int pagewh; \n"
"  int patterndatasize; \n"
"  uint supplementdata; \n"
"  int auxmode; \n"
"  int patternwh;\n"
"  uint coloroffset;\n"
"  int transparencyenable;\n"
"  int specialcolormode;\n"
"  int specialcolorfunction;\n"
"  uint specialcode;\n"
"  int colornumber;\n"
"  int window_area_mode;"
"  float alpha_;"
"  int cram_shift;"
"  int hires_shift;"
"  int specialprimode;"
"  uint priority;"
"};\n"
" struct vdp2WindowInfo\n"
"{\n"
"  int WinShowLine;\n"
"  int WinHStart;\n"
"  int WinHEnd;\n"
"};\n"
"layout(std430, binding = 4) readonly buffer windowinfo { \n"
"  vdp2WindowInfo pWinInfo[];\n"
"};\n"
"layout(std430, binding = 5) readonly buffer VDP2C { uint cram[]; };\n"
" int GetKValue( int paramid, float posx, float posy, out float ky, out uint lineaddr ){ \n"
"  uint kdata;\n"
"  int kindex = int( ceil(para[paramid].deltaKAst*posy+(para[paramid].deltaKAx*posx)) ); \n"
"  if (para[paramid].coefdatasize == 2) { \n"
"    uint addr = ( uint( int(para[paramid].coeftbladdr) + (kindex<<1)) &0x7FFFFu); "
"    if( para[paramid].k_mem_type == 0) { \n"
"	     kdata = vram[ addr>>2 ]; \n"
"      if( (addr & 0x02u) != 0u ) { kdata >>= 16; } \n"
"      kdata = (((kdata) >> 8 & 0xFFu) | ((kdata) & 0xFFu) << 8);\n"
"    }else{\n"
"      kdata = cram[ ((0x800u + (addr&0x7FFu))>>2)  ]; \n"
"      if( (addr & 0x02u) != 0u ) { kdata >>= 16; } \n"
"    }\n"
"    if ( (kdata & 0x8000u) != 0u) { return -1; }\n"
"	   if((kdata&0x4000u)!=0u) ky=float( int(kdata&0x7FFFu)| int(0xFFFF8000u) )/1024.0; else ky=float(kdata&0x7FFFu)/1024.0;\n"
"  }else{\n"
"    uint addr = ( uint( int(para[paramid].coeftbladdr) + (kindex<<2))&0x7FFFFu);"
"    if( para[paramid].k_mem_type == 0) { \n"
"	     kdata = vram[ addr>>2 ]; \n"
"      kdata = ((kdata&0xFF000000u) >> 24 | ((kdata) >> 8 & 0xFF00u) | ((kdata) & 0xFF00u) << 8 | (kdata&0x000000FFu) << 24);\n"
"    }else{\n"
"      kdata = cram[ ((0x800u + (addr&0x7FFu) )>>2) ]; \n"
"      kdata = ((kdata&0xFFFF0000u)>>16|(kdata&0x0000FFFFu)<<16);\n"
"    }\n"
"	 if( para[paramid].linecoefenab != 0) lineaddr = (kdata >> 24) & 0x7Fu; else lineaddr = 0u;\n"
"	 if((kdata&0x80000000u)!=0u){ return -1;}\n"
"	 if((kdata&0x00800000u)!=0u) ky=float( int(kdata&0x00FFFFFFu)| int(0xFF800000u) )/65536.0; else ky=float(kdata&0x00FFFFFFu)/65536.0;\n"
"  }\n"
"  return 0;"
" }\n"

" bool isWindowInside(int posx, int posy) {\n"
" posy <<= hires_shift;"
"	if (window_area_mode == 0) {\n"
"		if (pWinInfo[posy].WinShowLine == 0) {\n"
"			return true;\n"
"		}\n"
"		else {\n"
"			if (posx < pWinInfo[posy].WinHStart || posx >= pWinInfo[posy].WinHEnd) {\n"
"				return true;\n"
"			}\n"
"			else {\n"
"				return false;\n"
"			}\n"
"		}\n"
"	}\n"
"	else {\n"
"		if (pWinInfo[posy].WinShowLine == 0) {\n"
"			return false;\n"
"		}\n"
"		else {\n"
"			if (posx < pWinInfo[posy].WinHStart || posx >= pWinInfo[posy].WinHEnd) {\n"
"				return false;\n"
"			}\n"
"			else {\n"
"				return true;\n"
"			}\n"
"		}\n"
"	}\n"
"	return true;\n"
"}\n"

"uint get_cram_msb(uint colorindex) { \n"
"	uint colorval = 0u; \n"
"	colorindex = (colorindex << cram_shift) & 0xFFFu; \n"
"	colorval = cram[colorindex >> 2]; \n"
"	if ((colorindex & 0x02u) != 0u) { colorval >>= 16; } \n"
"	return (colorval & 0x8000u); \n"
"}\n"


"int PixelIsSpecialPriority( uint specialcode, uint dot ) { \n"
"  dot &= 0xfu; \n"
"  if ( (specialcode & 0x01u) != 0u && (dot == 0u || dot == 1u) ){ return 1;} \n"
"  if ( (specialcode & 0x02u) != 0u && (dot == 2u || dot == 3u) ){ return 1;} \n"
"  if ( (specialcode & 0x04u) != 0u && (dot == 4u || dot == 5u) ){ return 1;} \n"
"  if ( (specialcode & 0x08u) != 0u && (dot == 6u || dot == 7u) ){ return 1;} \n"
"  if ( (specialcode & 0x10u) != 0u && (dot == 8u || dot == 9u) ){ return 1;} \n"
"  if ( (specialcode & 0x20u) != 0u && (dot == 0xau || dot == 0xbu) ){ return 1;} \n"
"  if ( (specialcode & 0x40u) != 0u && (dot == 0xcu || dot == 0xdu) ){ return 1;} \n"
"  if ( (specialcode & 0x80u) != 0u && (dot == 0xeu || dot == 0xfu) ){ return 1;} \n"
"  return 0; \n"
"} \n"


//----------------------------------------------------------------------
// Main
//----------------------------------------------------------------------
"void main(){ \n"
"  int x, y;\n"
"  int paramid = 0;\n"
"  int cellw;\n"
"  uint paladdr; \n"
"  uint charaddr; \n"
"  uint lineaddr = 0u; \n"
"  float ky; \n"
"  uint kdata;\n"
"  uint patternname = 0xFFFFFFFFu;\n"
"  uint specialfunction_in = 0u;\n"
"  uint specialcolorfunction_in = 0u;\n"
"  ivec2 texel = ivec2(gl_GlobalInvocationID.xy);\n"
"  ivec2 size = imageSize(outSurface);\n"
"  if (texel.x >= size.x || texel.y >= size.y ) return;\n"
"  float posx = float(texel.x) * hres_scale;\n"
"  float posy = float(texel.y) * vres_scale;\n"
"  specialfunction_in = (supplementdata >> 9) & 0x1u; \n"
"  specialcolorfunction_in = (supplementdata >> 8) & 0x1u; \n";

// Room for the local_size substitutions.
char prg_generate_rbg[ sizeof(prg_generate_rbg_base) + 256 ] = {};

extern const char prg_rbg_rpmd0_2w[] =
"  paramid = 0; \n"
"  ky = para[paramid].ky; \n"
"  lineaddr = para[paramid].lineaddr; \n"
"  if( para[paramid].coefenab != 0 ){ \n"
"   if( GetKValue(paramid,posx,posy,ky,lineaddr ) == -1 ) { imageStore(outSurface,texel,vec4(0.0)); return;} \n"
"  }\n";

extern const char prg_rbg_rpmd1_2w[] =
"  paramid = 1; \n"
"  ky = para[paramid].ky; \n"
"  lineaddr = para[paramid].lineaddr; \n"
"  if( para[paramid].coefenab != 0 ){ \n"
"   if( GetKValue(paramid,posx,posy,ky,lineaddr ) == -1 ) { imageStore(outSurface,texel,vec4(0.0)); return;} \n"
"  }\n";


extern const char prg_rbg_rpmd2_2w[] =
"  paramid = 0; \n"
"  ky = para[paramid].ky; \n"
"  lineaddr = para[paramid].lineaddr; \n"
"  if( para[paramid].coefenab != 0 ){ \n"
"    if( GetKValue(paramid,posx,posy,ky,lineaddr ) == -1 ) { \n"
"      paramid=1;\n"
"      if( para[paramid].coefenab != 0 ){ \n"
"        if( GetKValue(paramid,posx,posy,ky,lineaddr ) == -1 ) { imageStore(outSurface,texel,vec4(0.0)); return;} \n"
"      }else{ \n"
"        ky = para[paramid].ky; \n"
"      }\n"
"    }\n"
"  }\n";


extern const char prg_get_param_mode03[] =
"  if( isWindowInside( int(posx), int(posy)) ) { "
"    paramid = 0; \n"
"    if( para[paramid].coefenab != 0 ){ \n"
"      if( GetKValue(paramid,posx,posy,ky,lineaddr ) == -1 ) { \n"
"        paramid=1;\n"
"        if( para[paramid].coefenab != 0 ){ \n"
"          if( GetKValue(paramid,posx,posy,ky,lineaddr ) == -1 ) { imageStore(outSurface,texel,vec4(0.0)); return;} \n"
"        }else{ \n"
"          ky = para[paramid].ky; \n"
"          lineaddr = para[paramid].lineaddr; \n"
"        }\n"
"      }\n"
"    }else{\n"
"      ky = para[paramid].ky; \n"
"      lineaddr = para[paramid].lineaddr; \n"
"    }\n"
"  }else{\n"
"    paramid = 1; \n"
"    if( para[paramid].coefenab != 0 ){ \n"
"      if( GetKValue(paramid,posx,posy,ky,lineaddr ) == -1 ) { \n"
"        paramid=0;\n"
"        if( para[paramid].coefenab != 0 ){ \n"
"          if( GetKValue(paramid,posx,posy,ky,lineaddr ) == -1 ) { imageStore(outSurface,texel,vec4(0.0)); return;} \n"
"        }else{ \n"
"          ky = para[paramid].ky; \n"
"          lineaddr = para[paramid].lineaddr; \n"
"        }\n"
"      }\n"
"    }else{\n"
"      ky = para[paramid].ky; \n"
"      lineaddr = para[paramid].lineaddr; \n"
"    }\n"
" }\n";


extern const char prg_rbg_xy[] =
"  float Xsp = para[paramid].A * ((para[paramid].Xst + para[paramid].deltaXst * posy) - para[paramid].Px) +\n"
"  para[paramid].B * ((para[paramid].Yst + para[paramid].deltaYst * posy) - para[paramid].Py) +\n"
"  para[paramid].C * (para[paramid].Zst - para[paramid].Pz);\n"
"  float Ysp = para[paramid].D * ((para[paramid].Xst + para[paramid].deltaXst *posy) - para[paramid].Px) +\n"
"  para[paramid].E * ((para[paramid].Yst + para[paramid].deltaYst * posy) - para[paramid].Py) +\n"
"  para[paramid].F * (para[paramid].Zst - para[paramid].Pz);\n"
"  float fh = (ky * (Xsp + para[paramid].dx * posx) + para[paramid].Xp);\n"
"  float fv = (ky * (Ysp + para[paramid].dy * posx) + para[paramid].Yp);\n";

extern const char prg_rbg_get_bitmap[] =
"  cellw = cellw_;\n"
"  charaddr = para[paramid].charaddr;\n"
"  paladdr = paladdr_;\n"
"  switch( para[paramid].screenover){ \n "
"  case 0: // OVERMODE_REPEAT \n"
"  case 1: // OVERMODE_SELPATNAME \n"
"    x = int(fh) & (cellw-1);\n"
"    y = int(fv) & (cellh_-1);\n"
"    break;\n"
"  case 2: // OVERMODE_TRANSE \n"
"    if ((fh < 0.0) || (fh > float(cellw_)) || (fv < 0.0) || (fv > float(cellh_)) ) {\n"
"      imageStore(outSurface,texel,vec4(0.0));\n"
"      return; \n"
"    }\n"
"    x = int(fh);\n"
"    y = int(fv);\n"
"    break;\n"
"  case 3: // OVERMODE_512 \n"
"    if ((fh < 0.0) || (fh > 512.0) || (fv < 0.0) || (fv > 512.0)) {\n"
"      imageStore(outSurface,texel,vec4(0.0));\n"
"      return; \n"
"    }\n"
"    x = int(fh);\n"
"    y = int(fv);\n"
"    break;\n"
"  }\n";

extern const char prg_rbg_overmode_repeat[] =
"  switch( para[paramid].screenover){ \n "
"  case 0: // OVERMODE_REPEAT \n"
"    x = int(fh) & (para[paramid].MaxH-1);\n"
"    y = int(fv) & (para[paramid].MaxV-1);\n"
"    break;\n"
"  case 1: // OVERMODE_SELPATNAME \n"
"    if ((fh < 0.0) || (fh > float(para[paramid].MaxH)) || (fv < 0.0) || (fv > float(para[paramid].MaxV)) ) {\n"
"        patternname = para[paramid].over_pattern_name;\n"
"    }"
"    x = int(fh);\n"
"    y = int(fv);\n"
"    break;\n"
"  case 2: // OVERMODE_TRANSE \n"
"    if ((fh < 0.0) || (fh > float(para[paramid].MaxH) ) || (fv < 0.0) || (fv > float(para[paramid].MaxV)) ) {\n"
"      imageStore(outSurface,texel,vec4(0.0));\n"
"      return; \n"
"    }\n"
"    x = int(fh);\n"
"    y = int(fv);\n"
"    break;\n"
"  case 3: // OVERMODE_512 \n"
"    if ((fh < 0.0) || (fh > 512.0) || (fv < 0.0) || (fv > 512.0)) {\n"
"      imageStore(outSurface,texel,vec4(0.0));\n"
"      return; \n"
"    }\n"
"    x = int(fh);\n"
"    y = int(fv);\n"
"    break;\n"
"   }\n";


extern const char prg_rbg_get_patternaddr[] =
"  int planenum = (x >> para[paramid].ShiftPaneX) + ((y >> para[paramid].ShiftPaneY) << 2);\n"
"  x &= (para[paramid].MskH);\n"
"  y &= (para[paramid].MskV);\n"
"  uint addr = para[paramid].PlaneAddrv[planenum];\n"
"  addr += uint( (((y >> 9) * pagesize * planew) + \n"
"  ((x >> 9) * pagesize) + \n"
"  (((y & 511) >> patternshift) * pagewh) + \n"
"  ((x & 511) >> patternshift)) << patterndatasize ); \n"
"  addr &= 0x7FFFFu;\n";

extern const char prg_rbg_get_pattern_data_1w[] =
"  if( patternname == 0xFFFFFFFFu){\n"
"    patternname = vram[addr>>2]; \n" // WORD mode( patterndatasize == 1 )
"    if( (addr & 0x02u) != 0u ) { patternname >>= 16; } \n"
"    patternname = (((patternname >> 8) & 0xFFu) | ((patternname) & 0xFFu) << 8);\n"
"  }\n"
"  if(colornumber==0) paladdr = ((patternname & 0xF000u) >> 12) | ((supplementdata & 0xE0u) >> 1); else paladdr = (patternname & 0x7000u) >> 8;\n" // not in 16 colors
"  uint flipfunction;\n"
"  switch (auxmode)\n"
"  {\n"
"  case 0: \n"
"    flipfunction = (patternname & 0xC00u) >> 10;\n"
"    switch (patternwh)\n"
"    {\n"
"    case 1:\n"
"      charaddr = (patternname & 0x3FFu) | ((supplementdata & 0x1Fu) << 10);\n"
"      break;\n"
"    case 2:\n"
"      charaddr = ((patternname & 0x3FFu) << 2) | (supplementdata & 0x3u) | ((supplementdata & 0x1Cu) << 10);\n"
"      break;\n"
"    }\n"
"    break;\n"
"  case 1:\n"
"    flipfunction = 0u;\n"
"    switch (patternwh)\n"
"    {\n"
"    case 1:\n"
"      charaddr = (patternname & 0xFFFu) | ((supplementdata & 0x1Cu) << 10);\n"
"      break;\n"
"    case 2:\n"
"      charaddr = ((patternname & 0xFFFu) << 2) | (supplementdata & 0x3u) | ((supplementdata & 0x10u) << 10);\n"
"      break;\n"
"    }\n"
"    break;\n"
"  }\n"
"  charaddr &= 0x3FFFu;\n"
"  charaddr *= 0x20u;\n";

extern const char prg_rbg_get_pattern_data_2w[] =
"  patternname = vram[addr>>2]; \n"
"  uint tmp1 = patternname & 0x7FFFu; \n"
"  charaddr = patternname >> 16; \n"
"  charaddr = (((charaddr >> 8) & 0xFFu) | ((charaddr) & 0xFFu) << 8);\n"
"  tmp1 = (((tmp1 >> 8) & 0xFFu) | ((tmp1) & 0xFFu) << 8);\n"
"  uint flipfunction = (tmp1 & 0xC000u) >> 14;\n"
"  if(colornumber==0) paladdr = tmp1 & 0x7Fu; else paladdr = tmp1 & 0x70u;\n" // not in 16 colors
"  specialfunction_in = (tmp1 & 0x2000u) >> 13;\n"
"  specialcolorfunction_in = (tmp1 & 0x1000u) >> 12;\n"
"  charaddr &= 0x3FFFu;\n"
"  charaddr *= 0x20u;\n";

extern const char prg_rbg_get_charaddr[] =
"  cellw = 8; \n"
"  if (patternwh == 1) { \n" // Figure out which pixel in the tile we want
"    x &= 0x07;\n"
"    y &= 0x07;\n"
"    if ( (flipfunction & 0x2u) != 0u ) y = 7 - y;\n"
"    if ( (flipfunction & 0x1u) != 0u ) x = 7 - x;\n"
"  }else{\n"
"    if (flipfunction != 0u) { \n"
"      y &= 16 - 1;\n"
"      if ( (flipfunction & 0x2u) != 0u ) {\n"
"        if ( (y & 8) == 0 ) {\n"
"          y = 8 - 1 - y + 16;\n"
"        }else{ \n"
"          y = 16 - 1 - y;\n"
"        }\n"
"      } else if ( (y & 8) != 0 ) { \n"
"        y += 8; \n"
"      }\n"
"      if ((flipfunction & 0x1u) != 0u ) {\n"
"        if ( (x & 8) == 0 ) y += 8;\n"
"        x &= 8 - 1;\n"
"        x = 8 - 1 - x;\n"
"      } else if ( (x & 8) != 0 ) {\n"
"        y += 8;\n"
"        x &= 8 - 1;\n"
"      } else {\n"
"        x &= 8 - 1;\n"
"      }\n"
"    }else{\n"
"      y &= 16 - 1;\n"
"      if ( (y & 8) != 0 ) y += 8;\n"
"      if ( (x & 8) != 0 ) y += 8;\n"
"      x &= 8 - 1;\n"
"    }\n"
"  }\n";


// 4 BPP
extern const char prg_rbg_getcolor_4bpp[] =
"  uint dot = 0u;\n"
"  uint cramindex = 0u;\n"
"  float alpha = alpha_;\n"
"  uint dotaddr = ((charaddr + uint(((y * cellw) + x) >> 1)) & 0x7FFFFu);\n"
"  dot = vram[ dotaddr >> 2];\n"
"  if( (dotaddr & 0x3u) == 0u ) dot >>= 0;\n"
"  else if( (dotaddr & 0x3u) == 1u ) dot >>= 8;\n"
"  else if( (dotaddr & 0x3u) == 2u ) dot >>= 16;\n"
"  else if( (dotaddr & 0x3u) == 3u ) dot >>= 24;\n"
"  if ( (x & 0x1) == 0 ) dot >>= 4;\n"
"  if ( (dot & 0xFu) == 0u && transparencyenable != 0 ) { \n"
"    cramindex = 0u; \n"
"    alpha = 0.0;\n"
"  } else {\n"
"    cramindex = (coloroffset + ((paladdr << 4) | (dot & 0xFu)));\n"
"    if (specialprimode == 2) { \n"
"      uint spriority = priority & 0xEu; \n"
"      if ( (specialfunction_in & 0x01u) != 0u ) { \n"
"        if( PixelIsSpecialPriority(specialcode, dot ) == 1 ){ \n"
"          spriority |= 0x1u; \n"
"        }\n"
"      }\n"
"      cramindex |= spriority << 16; \n"
"    }\n"
// Special priority mode 1 (per tile, bit taken from the pattern word): the
// priority goes into bits 16-23 as for mode 2 and is only evaluated when the
// special-priority shader is selected.
"    else if (specialprimode == 1) { \n"
"      cramindex |= ((priority & 0xEu) | (specialfunction_in & 0x1u)) << 16; \n"
"    }\n"
"    switch (specialcolormode)\n"
"    {\n"
"    case 1:\n"
"      if (specialcolorfunction == 0) { alpha = 1.0; } break;\n"
"    case 2:\n"
"      if (specialcolorfunction == 0) { alpha = 1.0; }\n"
"      else { if ((specialcode & (1u << ((dot & 0xFu) >> 1))) == 0u) { alpha = 1.0; } } \n"
"      break; \n"
"    case 3:\n"
"	   if (get_cram_msb(cramindex) == 0u) { alpha = 1.0; }\n"
"	   break;\n"
"    }\n"
"  }\n";


// 8BPP
extern const char prg_rbg_getcolor_8bpp[] =
"  uint dot = 0u;\n"
"  uint cramindex = 0u;\n"
"  float alpha = alpha_;\n"
"  uint dotaddr = charaddr + uint((y*cellw)+x);\n"
"  dot = vram[ dotaddr >> 2];\n"
"  if( (dotaddr & 0x3u) == 0u ) dot >>= 0;\n"
"  else if( (dotaddr & 0x3u) == 1u ) dot >>= 8;\n"
"  else if( (dotaddr & 0x3u) == 2u ) dot >>= 16;\n"
"  else if( (dotaddr & 0x3u) == 3u ) dot >>= 24;\n"
"  dot = dot & 0xFFu; \n"
"  if ( dot == 0u && transparencyenable != 0 ) { \n"
"    cramindex = 0u; \n"
"    alpha = 0.0;\n"
"  } else {\n"
"    cramindex = (coloroffset + ((paladdr << 4) | dot));\n"
"    if (specialprimode == 2) { \n"
"      uint spriority = priority & 0xEu; \n"
"      if ( (specialfunction_in & 0x01u) != 0u) { \n"
"        if( PixelIsSpecialPriority(specialcode, dot ) == 1 ){ \n"
"          spriority |= 0x1u; \n"
"        }\n"
"      }\n"
"      cramindex |= spriority << 16; \n"
"    }\n"
// Special priority mode 1 (per tile, bit taken from the pattern word): the
// priority goes into bits 16-23 as for mode 2 and is only evaluated when the
// special-priority shader is selected.
"    else if (specialprimode == 1) { \n"
"      cramindex |= ((priority & 0xEu) | (specialfunction_in & 0x1u)) << 16; \n"
"    }\n"
"    switch (specialcolormode)\n"
"    {\n"
"    case 1:\n"
"      if (specialcolorfunction == 0) { alpha = 1.0; } break;\n"
"    case 2:\n"
"      if (specialcolorfunction == 0) { alpha = 1.0; }\n"
"      else { if ((specialcode & (1u << ((dot & 0xFu) >> 1))) == 0u) { alpha = 1.0; } } \n"
"      break; \n"
"    case 3:\n"
"	   if (get_cram_msb(cramindex) == 0u) { alpha = 1.0; }\n"
"	   break;\n"
"    }\n"
"  }\n";


extern const char prg_rbg_getcolor_16bpp_palette[] =
"  uint dot = 0u;\n"
"  uint cramindex = 0u;\n"
"  float alpha = alpha_;\n"
"  uint dotaddr = charaddr + uint((y*cellw)+x) * 2u;\n"
"  dot = vram[dotaddr>>2]; \n"
"  if( (dotaddr & 0x02u) != 0u ) { dot >>= 16; } \n"
"  dot = (((dot) >> 8 & 0xFF) | ((dot) & 0xFF) << 8);\n"
"  if ( dot == 0 && transparencyenable != 0 ) { \n"
"    cramindex = 0u; \n"
"    alpha = 0.0;\n"
"  } else {\n"
"    cramindex = (coloroffset + dot);\n"
"    if (specialprimode == 1) { cramindex |= ((priority & 0xEu) | (specialfunction_in & 0x1u)) << 16; }\n"
"  }\n";

extern const char prg_rbg_getcolor_16bpp_rbg[] =
"  uint dot = 0u;\n"
"  uint cramindex = 0u;\n"
"  float alpha = alpha_;\n"
"  uint dotaddr = charaddr + uint((y*cellw)+x) * 2u;\n"
"  dot = vram[dotaddr>>2]; \n"
"  if( (dotaddr & 0x02u) != 0u ) { dot >>= 16; } \n"
"  dot = (((dot >> 8) & 0xFFu) | ((dot) & 0xFFu) << 8);\n"
"  if ( (dot&0x8000u) == 0u && transparencyenable != 0 ) { \n"
"    cramindex = 0u; \n"
"    alpha = 0.0;\n"
"  } else {\n"
"    cramindex = (dot & 0x1Fu) << 3 | (dot & 0x3E0u) << 6 | (dot & 0x7C00u) << 9;\n"
"  }\n";


extern const char prg_rbg_getcolor_32bpp_rbg[] =
"  uint dot = 0u;\n"
"  uint cramindex = 0u;\n"
"  float alpha = alpha_;\n"
"  uint dotaddr = charaddr + uint((y*cellw)+x) * 4u;\n"
"  dot = vram[dotaddr>>2]; \n"
"  dot = ((dot&0xFF000000u) >> 24 | ((dot >> 8) & 0xFF00u) | ((dot) & 0xFF00u) << 8 | (dot&0x000000FFu) << 24);\n"
"  if ( (dot&0x80000000u) == 0u && transparencyenable != 0 ) { \n"
"    cramindex = 0u; \n"
"    alpha = 0.0;\n"
"  } else {\n"
"    cramindex = dot & 0x00FFFFFFu;\n"
"  }\n";


extern const char prg_generate_rbg_end[] =
"  imageStore(outSurface,texel,vec4( float(cramindex&0xFFu)/255.0, float((cramindex>>8) &0xFFu)/255.0, float((cramindex>>16) &0xFFu)/255.0, alpha));\n"
"}\n";

extern const char prg_generate_rbg_line_end[] =
"  cramindex |= 0x8000u;\n"
"  uint line_color = 0u;\n"
"  if( lineaddr != 0xFFFFFFFFu && lineaddr != 0u ) line_color = ((lineaddr & 0x7Fu) | 0x80u);"
"  imageStore(outSurface,texel,vec4( float(cramindex&0xFFu)/255.0, float((cramindex>>8)&0xFFu)/255.0, float((line_color)&0xFFu)/255.0, alpha));\n"
"}\n";




const char * a_prg_rbg_0_2w_bitmap[] = {
  prg_generate_rbg,
  prg_rbg_rpmd0_2w,
  prg_rbg_xy,
  prg_rbg_get_bitmap,
  prg_rbg_getcolor_8bpp,
  prg_generate_rbg_end
};

const char * a_prg_rbg_0_2w_p1_4bpp[] = {
  prg_generate_rbg,
  prg_rbg_rpmd0_2w,
  prg_rbg_xy,
  prg_rbg_overmode_repeat,
  prg_rbg_get_patternaddr,
  prg_rbg_get_pattern_data_1w,
  prg_rbg_get_charaddr,
  prg_rbg_getcolor_4bpp,
  prg_generate_rbg_end };

const char * a_prg_rbg_0_2w_p2_4bpp[] = {
  prg_generate_rbg,
  prg_rbg_rpmd0_2w,
  prg_rbg_xy,
  prg_rbg_overmode_repeat,
  prg_rbg_get_patternaddr,
  prg_rbg_get_pattern_data_2w,
  prg_rbg_get_charaddr,
  prg_rbg_getcolor_4bpp,
  prg_generate_rbg_end };

const char * a_prg_rbg_0_2w_p1_8bpp[] = {
  prg_generate_rbg,
  prg_rbg_rpmd0_2w,
  prg_rbg_xy,
  prg_rbg_overmode_repeat,
  prg_rbg_get_patternaddr,
  prg_rbg_get_pattern_data_1w,
  prg_rbg_get_charaddr,
  prg_rbg_getcolor_8bpp,
  prg_generate_rbg_end };

const char * a_prg_rbg_0_2w_p2_8bpp[] = {
  prg_generate_rbg,
  prg_rbg_rpmd0_2w,
  prg_rbg_xy,
  prg_rbg_overmode_repeat,
  prg_rbg_get_patternaddr,
  prg_rbg_get_pattern_data_2w,
  prg_rbg_get_charaddr,
  prg_rbg_getcolor_8bpp,
  prg_generate_rbg_end };

//--------------------------------------------------
// RPMD 1
const char * a_prg_rbg_1_2w_bitmap[] = {
  prg_generate_rbg,
  prg_rbg_rpmd1_2w,
  prg_rbg_xy,
  prg_rbg_get_bitmap,
  prg_rbg_getcolor_8bpp,
  prg_generate_rbg_end
};

const char * a_prg_rbg_1_2w_p1_4bpp[] = {
  prg_generate_rbg,
  prg_rbg_rpmd1_2w,
  prg_rbg_xy,
  prg_rbg_overmode_repeat,
  prg_rbg_get_patternaddr,
  prg_rbg_get_pattern_data_1w,
  prg_rbg_get_charaddr,
  prg_rbg_getcolor_4bpp,
  prg_generate_rbg_end };

const char * a_prg_rbg_1_2w_p2_4bpp[] = {
  prg_generate_rbg,
  prg_rbg_rpmd1_2w,
  prg_rbg_xy,
  prg_rbg_overmode_repeat,
  prg_rbg_get_patternaddr,
  prg_rbg_get_pattern_data_2w,
  prg_rbg_get_charaddr,
  prg_rbg_getcolor_4bpp,
  prg_generate_rbg_end };

const char * a_prg_rbg_1_2w_p1_8bpp[] = {
  prg_generate_rbg,
  prg_rbg_rpmd1_2w,
  prg_rbg_xy,
  prg_rbg_overmode_repeat,
  prg_rbg_get_patternaddr,
  prg_rbg_get_pattern_data_1w,
  prg_rbg_get_charaddr,
  prg_rbg_getcolor_8bpp,
  prg_generate_rbg_end };

const char * a_prg_rbg_1_2w_p2_8bpp[] = {
  prg_generate_rbg,
  prg_rbg_rpmd1_2w,
  prg_rbg_xy,
  prg_rbg_overmode_repeat,
  prg_rbg_get_patternaddr,
  prg_rbg_get_pattern_data_2w,
  prg_rbg_get_charaddr,
  prg_rbg_getcolor_8bpp,
  prg_generate_rbg_end };


//--------------------------------------------------
// RPMD 2
const char * a_prg_rbg_2_2w_bitmap[] = {
  prg_generate_rbg,
  prg_rbg_rpmd2_2w,
  prg_rbg_xy,
  prg_rbg_get_bitmap,
  prg_rbg_getcolor_8bpp,
  prg_generate_rbg_end
};

const char * a_prg_rbg_2_2w_p1_4bpp[] = {
  prg_generate_rbg,
  prg_rbg_rpmd2_2w,
  prg_rbg_xy,
  prg_rbg_overmode_repeat,
  prg_rbg_get_patternaddr,
  prg_rbg_get_pattern_data_1w,
  prg_rbg_get_charaddr,
  prg_rbg_getcolor_4bpp,
  prg_generate_rbg_end };

const char * a_prg_rbg_2_2w_p2_4bpp[] = {
  prg_generate_rbg,
  prg_rbg_rpmd2_2w,
  prg_rbg_xy,
  prg_rbg_overmode_repeat,
  prg_rbg_get_patternaddr,
  prg_rbg_get_pattern_data_2w,
  prg_rbg_get_charaddr,
  prg_rbg_getcolor_4bpp,
  prg_generate_rbg_end };

const char * a_prg_rbg_2_2w_p1_8bpp[] = {
  prg_generate_rbg,
  prg_rbg_rpmd2_2w,
  prg_rbg_xy,
  prg_rbg_overmode_repeat,
  prg_rbg_get_patternaddr,
  prg_rbg_get_pattern_data_1w,
  prg_rbg_get_charaddr,
  prg_rbg_getcolor_8bpp,
  prg_generate_rbg_end };

const char * a_prg_rbg_2_2w_p2_8bpp[] = {
  prg_generate_rbg,
  prg_rbg_rpmd2_2w,
  prg_rbg_xy,
  prg_rbg_overmode_repeat,
  prg_rbg_get_patternaddr,
  prg_rbg_get_pattern_data_2w,
  prg_rbg_get_charaddr,
  prg_rbg_getcolor_8bpp,
  prg_generate_rbg_end };

//--------------------------------------------------
// RPMD 3
const char * a_prg_rbg_3_2w_bitmap[] = {
  prg_generate_rbg,
  prg_get_param_mode03,
  prg_rbg_xy,
  prg_rbg_get_bitmap,
  prg_rbg_getcolor_8bpp,
  prg_generate_rbg_end
};

const char * a_prg_rbg_3_2w_p1_4bpp[] = {
  prg_generate_rbg,
  prg_get_param_mode03,
  prg_rbg_xy,
  prg_rbg_overmode_repeat,
  prg_rbg_get_patternaddr,
  prg_rbg_get_pattern_data_1w,
  prg_rbg_get_charaddr,
  prg_rbg_getcolor_4bpp,
  prg_generate_rbg_end };

const char * a_prg_rbg_3_2w_p2_4bpp[] = {
  prg_generate_rbg,
  prg_get_param_mode03,
  prg_rbg_xy,
  prg_rbg_overmode_repeat,
  prg_rbg_get_patternaddr,
  prg_rbg_get_pattern_data_2w,
  prg_rbg_get_charaddr,
  prg_rbg_getcolor_4bpp,
  prg_generate_rbg_end };

const char * a_prg_rbg_3_2w_p1_8bpp[] = {
  prg_generate_rbg,
  prg_get_param_mode03,
  prg_rbg_xy,
  prg_rbg_overmode_repeat,
  prg_rbg_get_patternaddr,
  prg_rbg_get_pattern_data_1w,
  prg_rbg_get_charaddr,
  prg_rbg_getcolor_8bpp,
  prg_generate_rbg_end };

const char * a_prg_rbg_3_2w_p2_8bpp[] = {
  prg_generate_rbg,
  prg_get_param_mode03,
  prg_rbg_xy,
  prg_rbg_overmode_repeat,
  prg_rbg_get_patternaddr,
  prg_rbg_get_pattern_data_2w,
  prg_rbg_get_charaddr,
  prg_rbg_getcolor_8bpp,
  prg_generate_rbg_end };



}

extern "C" {

extern const char Yglprg_vdp2_drawfb_cram_vulkan_f[] =
#if defined(_OGLES3_)
"#version 310 es \n"
"precision highp sampler2D; \n"
"precision highp float;\n"
#else
"#version 430 \n"
#endif
"layout(binding = 0) uniform vdp2regs { \n"
" mat4 matrix; \n"
" float u_pri[8]; \n"
" float u_alpha[8]; \n"
" vec4 u_coloroffset;\n"
" float u_cctl; \n"
" float u_emu_height; \n"
" float u_vheight; \n"
" int u_color_ram_offset; \n"
" float u_viewport_offset; \n"
" int u_sprite_window; \n"
" float u_from;\n"
" float u_to;\n"
"}; \n"
"layout(binding = 1) uniform highp sampler2D s_vdp1FrameBuffer;\n"
"layout(binding = 2) uniform sampler2D s_color; \n"
"layout(binding = 3) uniform sampler2D s_line; \n"
"layout(location = 0) in vec2 v_texcoord;\n"
"layout(location = 0) out vec4 fragColor;\n"
"void main()\n"
"{\n"
"  vec2 addr = v_texcoord;\n"
"  highp vec4 fbColor = texture(s_vdp1FrameBuffer,addr);\n"
"  int additional = int(round(fbColor.a * 255.0));\n"
"  if( (additional & 0x80) == 0 ){ discard; } // show? \n"
"  int prinumber = (additional&0x07);\n"
"  highp float depth = u_pri[ prinumber ];\n"
"  if( depth < u_from || depth > u_to ){ discard; } \n"
"  vec4 txcol=vec4(0.0,0.0,0.0,1.0);\n"
"  if( (additional & 0x40) != 0 ){  // index color? \n"
"    if( fbColor.b != 0.0 ) {discard;} // draw shadow last path \n"
"    int colindex = ( int(round(fbColor.g*65280.0)) | int(round(fbColor.r*255.0))); \n"
"    if( colindex == 0 ){ if( u_sprite_window != 0 || prinumber == 0) { discard;} } // hard/vdp1/hon/p02_11.htm 0 data is ignoerd \n"
"    colindex = colindex + u_color_ram_offset; \n"
"    txcol = texelFetch( s_color,  ivec2( colindex ,0 )  , 0 );\n"
"    fragColor = txcol;\n"
"  }else{ // direct color \n"
"    if(u_sprite_window == 0 ){ \n"
"       fragColor = fbColor;\n"
"    }else{\n"
"       if( fbColor.r == 0.0 && fbColor.g == 0.0 && fbColor.b == 0.0 ){ discard; }else{ fragColor = fbColor; }  \n"
"    }"
"  } \n"
"  fragColor += u_coloroffset;  \n";

extern const char Yglprg_vdp2_drawfb_hblank_vulkan_f[] =
#if defined(_OGLES3_)
"#version 310 es \n"
"precision highp sampler2D; \n"
"precision highp float;\n"
#else
"#version 430 \n"
#endif
"layout(binding = 0) uniform vdp2regs { \n"
" mat4 matrix; \n"
" float u_pri[8]; \n"
" float u_alpha[8]; \n"
" vec4 u_coloroffset;\n"
" float u_cctl; \n"
" float u_emu_height; \n"
" float u_vheight; \n"
" int u_color_ram_offset; \n"
" float u_viewport_offset; \n"
" int u_sprite_window; \n"
" float u_from;\n"
" float u_to;\n"
"}; \n"
"layout(binding = 1) uniform highp sampler2D s_vdp1FrameBuffer;\n"
"layout(binding = 2) uniform sampler2D s_color; \n"
"layout(binding = 3) uniform sampler2D s_line; \n"
"layout(location = 0) in vec2 v_texcoord;\n"
"layout(location = 0) out vec4 fragColor;\n"
"void main()\n"
"{\n"
"  ivec2 linepos; \n "
"  linepos.y = 0; \n "
"  linepos.x = int((gl_FragCoord.y-u_viewport_offset) * u_emu_height);\n"
"  vec4 linetex = texelFetch( s_line, linepos,0 ); "
"  vec2 addr = v_texcoord;\n"
"  highp vec4 fbColor = texture(s_vdp1FrameBuffer,addr);\n"
"  int additional = int(round(fbColor.a * 255.0));\n"
"  if( (additional & 0x80) == 0 ){ discard; } // show? \n"
"  highp vec4 linepri = texelFetch( s_line, ivec2(linepos.x,1+(additional&0x07)) ,0 ); \n"
"  if( linepri.a == 0.0 ) discard; \n"
"  highp float depth = ((linepri.a*255.0)/10.0)+0.05 ;\n"
"  if( depth < u_from || depth > u_to ){ discard; } \n"
"  vec4 txcol=vec4(0.0,0.0,0.0,1.0);\n"
"  if( (additional & 0x40) != 0 ){  // index color? \n"
"    if( fbColor.b != 0.0 ) {discard;} // draw shadow last path \n"
"    int colindex = ( int(round(fbColor.g*65280.0)) | int(round(fbColor.r*255.0))); \n"
"    if( colindex == 0 ){ if( u_sprite_window != 0 || (additional&0x07) == 0 ) { discard;} } // hard/vdp1/hon/p02_11.htm 0 data is ignoerd \n"
"    colindex = colindex + u_color_ram_offset; \n"
"    txcol = texelFetch( s_color,  ivec2( colindex ,0 )  , 0 );\n"
"    fragColor = txcol;\n"
"  }else{ // direct color \n"
"    if(u_sprite_window == 0 ){ \n"
"       fragColor = fbColor;\n"
"    }else{\n"
"       if( fbColor.r == 0.0 && fbColor.g == 0.0 && fbColor.b == 0.0 ){ discard; }else{ fragColor = fbColor; }  \n"
"    }"
"  } \n"
"  fragColor.r += (linetex.r-0.5)*2.0;      \n"
"  fragColor.g += (linetex.g-0.5)*2.0;      \n"
"  fragColor.b += (linetex.b-0.5)*2.0;      \n";

extern const char Yglprg_vdp2_drawfb_cram_eiploge_vulkan_f[] =
"  gl_FragDepth = depth;\n"
"}\n";

extern const char Yglprg_vdp2_drawfb_cram_no_color_col_f[]    = " fragColor.a = 1.0; \n";

extern const char Yglprg_vdp2_drawfb_cram_destalpha_col_f[] = " fragColor.a = u_alpha[((additional>>3)&0x07)]; \n";

extern const char Yglprg_vdp2_drawfb_cram_less_color_col_f[]  = " if( depth <= u_cctl ){ fragColor.a = u_alpha[((additional>>3)&0x07)]; }else{ fragColor.a = 1.0; } \n ";

extern const char Yglprg_vdp2_drawfb_cram_equal_color_col_f[] = " if( depth == u_cctl ){ fragColor.a = u_alpha[((additional>>3)&0x07)]; }else{ fragColor.a = 1.0; } \n ";

extern const char Yglprg_vdp2_drawfb_cram_more_color_col_f[]  = " if( depth >= u_cctl ){ fragColor.a = u_alpha[((additional>>3)&0x07)]; }else{ fragColor.a = 1.0; } \n ";

extern const char Yglprg_vdp2_drawfb_cram_msb_color_col_f[]   = " if( txcol.a != 0.0 ){ fragColor.a = u_alpha[((additional>>3)&0x07)]; }else{ fragColor.a = 1.0; } \n ";

extern const char Yglprg_vdp2_drawfb_cram_less_color_add_f[]  = " if( depth <= u_cctl ){ fragColor.a = 1.0; }else{ fragColor.a = 0.0; } \n ";

extern const char Yglprg_vdp2_drawfb_cram_equal_color_add_f[] = " if( depth == u_cctl ){ fragColor.a = 1.0; }else{ fragColor.a = 0.0; } \n ";

extern const char Yglprg_vdp2_drawfb_cram_more_color_add_f[]  = " if( depth >= u_cctl ){ fragColor.a = 1.0; }else{ fragColor.a = 0.0; } \n ";

extern const char Yglprg_vdp2_drawfb_cram_msb_color_add_f[]   = " if( txcol.a != 0.0 ){ fragColor.a = 1.0; }else{ fragColor.a = 0.0; } \n ";

extern const char Yglprg_vdp2_drawfb_cram_less_color_col_hblank_f[] = 
" if( depth <= u_cctl ){ \n" 
"  vec4 linealpha = texelFetch( s_line,  ivec2(linepos.x,(1+8+((additional>>3)&0x07))) , 0 ); "
"  fragColor.a = linealpha.a; \n"
"}else{ fragColor.a = 1.0; } \n ";

extern const char Yglprg_vdp2_drawfb_cram_equal_color_col_hblank_f[] =
" if( depth == u_cctl ){ \n"
"  vec4 linealpha = texelFetch( s_line, ivec2(linepos.x,(1+8+((additional>>3)&0x07))) , 0 ); \n"
"  fragColor.a = linealpha.a; \n"
"}else{ fragColor.a = 1.0; } \n ";

extern const char Yglprg_vdp2_drawfb_cram_more_color_col_hblank_f[] =
" if( depth >= u_cctl ){ \n"
"  vec4 linealpha = texelFetch( s_line,  ivec2(linepos.x,(1+8+((additional>>3)&0x07))) , 0 ); "
"  fragColor.a = linealpha.a; \n"
"}else{ fragColor.a = 1.0; } \n ";

extern const char Yglprg_vdp2_drawfb_cram_msb_color_col_hblank_f[] =
" if( txcol.a != 0.0 ){ \n"
"  vec4 linealpha = texelFetch( s_line,  ivec2(linepos.x,(1+8+((additional>>3)&0x07))) , 0 ); "
"  fragColor.a = linealpha.a; \n"
"}else{ fragColor.a = 1.0; } \n ";

extern const char Yglprg_vdp2_drawfb_cram_destalpha_col_hblank_f[] =
"  vec4 linealpha = texelFetch( s_line,  ivec2(linepos.x,(1+8+((additional>>3)&0x07))) , 0 ); "
"  fragColor.a = linealpha.a; \n";

extern const char Yglprg_vdp2_drawfb_line_blend_fv[] =
"  ivec2 linepos; \n "
"  linepos.y = 0; \n "
"  linepos.x = int(( gl_FragCoord.y-u_viewport_offset ) * u_emu_height);\n"
"  vec4 lncol = texelFetch( s_line, linepos,0 );\n"
"  fragColor = (fragColor*fragColor.a) + lncol*(1.0-fragColor.a); \n";

extern const char Yglprg_vdp2_drawfb_line_add_fv[] =
"  ivec2 linepos; \n "
"  linepos.y = 0; \n "
"  linepos.x = int((gl_FragCoord.y-u_viewport_offset) * u_emu_height);\n"
"  vec4 lncol = texelFetch( s_line, linepos,0 );\n"
"  fragColor =  fragColor + lncol * fragColor.a ;  \n";

extern const char Yglprg_vdp2_drawfb_cram_less_line_dest_alpha_fv[] =
"  ivec2 linepos; \n "
"  linepos.y = 0; \n "
"  linepos.x = int((gl_FragCoord.y-u_viewport_offset) * u_emu_height);\n"
"  vec4 lncol = texelFetch( s_line, linepos,0 );      \n"
"  if( depth <= u_cctl ){ fragColor = (fragColor*(1.0-lncol.a)) + lncol*lncol.a; } \n";

extern const char Yglprg_vdp2_drawfb_cram_equal_line_dest_alpha_fv[] =
"  ivec2 linepos; \n "
"  linepos.y = 0; \n "
"  linepos.x = int((gl_FragCoord.y-u_viewport_offset) * u_emu_height);\n"
"  vec4 lncol = texelFetch( s_line, linepos,0 );      \n"
"  if( depth == u_cctl ){ fragColor = (lncol*lncol.a) + fragColor*(1.0-lncol.a); } \n";

extern const char Yglprg_vdp2_drawfb_cram_more_line_dest_alpha_fv[] =
"  ivec2 linepos; \n "
"  linepos.y = 0; \n "
"  linepos.x = int((gl_FragCoord.y-u_viewport_offset) * u_emu_height);\n"
"  vec4 lncol = texelFetch( s_line, linepos,0 );      \n"
"  if( depth >= u_cctl ){ fragColor =(fragColor*(1.0-lncol.a)) + lncol*lncol.a; } \n";

extern const char Yglprg_vdp2_drawfb_cram_msb_line_dest_alpha_fv[] =
"  ivec2 linepos; \n "
"  linepos.y = 0; \n "
"  linepos.x = int((gl_FragCoord.y-u_viewport_offset) * u_emu_height);\n"
"  vec4 lncol = texelFetch( s_line, linepos,0 );      \n"
"  if( txcol.a != 0.0 ){ fragColor = (fragColor*(1.0-lncol.a)) + lncol*lncol.a; }\n";

}


namespace VkShaderTexts {

const std::string & vdp2Uniform() {
  static const std::string text =
R"u(
  layout(binding = 0) uniform UniformBufferObject {
    mat4 mvp;
    vec4 u_color_offset;
    int u_blendmode;
    int offsetx;
    int offsety;
    int windowWidth;
    int windowHeight;
    int winmask;
    int winflag;
    int winmode;
    float u_emu_height;
    float u_vheight;
    float u_viewport_offset;
    float u_tw;
    float u_th;
    int u_mosaic_x;
    int u_mosaic_y;
    int specialPriority;
    int u_specialColorFunc;
  };
  )u";
  return text;
}

const std::string & pipelineVertex() {
  static const std::string text =
vdp2Uniform() + R"s(
  layout(location = 0) in vec4 a_position;
  layout(location = 1) in vec4 a_color;
  layout(location = 2) in vec4 a_texcoord;

  layout(location = 0) out vec4 fragTexCoord;

  void main() {
    gl_Position = mvp * a_position;
    fragTexCoord = a_texcoord;
  }
  )s";
  return text;
}

const std::string & fragFuncCheckWindow() {
  static const std::string text =
R"S(
  void checkWindow() {
    if( winmode != -1 ){
      vec2 winaddr = vec2( (gl_FragCoord.x-float(offsetx)) /float(windowWidth), (gl_FragCoord.y-float(offsety)) /float(windowHeight));
      vec4 wintexture = texture(windowSampler,winaddr);
      int winvalue = int(wintexture.r * 255.0);

        // and
        if( winmode == 0 ){ 
            if( (winvalue & winmask) != winflag ){
                discard;
            }
        // or
        }else{
            if( (winvalue & winmask) == winflag ){
                discard;
            }
        }
    }
  }
  )S";
  return text;
}

const std::string & pipelineFrag() {
  static const std::string text =
vdp2Uniform() + R"s(
  layout(location = 0) in vec4 fragTexCoord;
  layout(binding = 1) uniform highp sampler2D texSampler;
  layout(location = 0) out vec4 outColor;
  layout(binding = 4) uniform highp sampler2D windowSampler;
  )s" +
    fragFuncCheckWindow()
    + R"s(
  void main() {
    checkWindow();
    ivec2 addr;
    addr.x = int(fragTexCoord.x);
    addr.y = int(fragTexCoord.y);
    vec4 txcol = texelFetch(texSampler, addr, 0);
    /* No discard for a==0: the GLES renderer's VDP1 sprite program has exactly
       that line commented out (yglshaderes.c, Yglprg_vpd1_normal_f:
       "/*if( FragColor.a == 0.0 ) discard;*\/") and leaves transparent texels
       to the blend factor.  Measured on this device the discard costs nothing,
       so this is alignment, not an optimisation. */
    outColor = txcol + u_color_offset;
  }
  )s";
  return text;
}

const std::string & vdp1SystemClipVertex() {
  static const std::string text =
R"s(
    layout(binding = 0) uniform UniformBufferObject {
       mat4 u_mvpMatrix;
       vec2 u_texsize;
       int u_fbowidth;
       int u_fbohegiht;
    } ubo;

    layout (location = 0) in vec4 a_position;
    layout (location = 1) in vec4 a_grcolor;
    layout (location = 2) in vec4 a_texcoord;

    void main() {
      vec4 pos = vec4( a_position.x, a_position.y, 0.0, 1.0);
      gl_Position = ubo.u_mvpMatrix * a_position;
    }
  )s";
  return text;
}

const std::string & vdp1SystemClipFrag() {
  static const std::string text =
R"s(
  layout(location = 0) out vec4 outColor;

  void main() {
    outColor = vec4(1.0);
  }
  )s";
  return text;
}

const std::string & lineBaseFrag() {
  static const std::string text =
vdp2Uniform() + R"S(
    layout(location = 0) in highp vec4 v_texcoord;
    layout(binding = 1) uniform highp sampler2D s_texture;
    layout(binding = 2) uniform highp sampler2D s_color;
    layout(binding = 3) uniform highp sampler2D s_line;
    layout(binding = 4) uniform highp sampler2D windowSampler;
    layout(location = 0) out vec4 fragColor;

    )S" + fragFuncCheckWindow()

    + R"s(  void main() {
      checkWindow();
      ivec2 addr;
      addr.x = int(v_texcoord.x);
      addr.y = int(v_texcoord.y);
      ivec2 linepos;
      linepos.y = 0;
      linepos.x = int( (gl_FragCoord.y-u_viewport_offset) * u_emu_height);
      vec4 txcol = texelFetch( s_texture, addr,0 );
      vec4 lncol = texelFetch( s_line, linepos,0 );
      if(txcol.a > 0.0){
  )s";
  return text;
}

static const std::string & lineColSuffix() {
  static const std::string text =
R"s(
        fragColor = txcol+u_color_offset+lncol;
        fragColor.a = 1.0;
        //if( specialPriority == 2 ){ gl_FragDepth = txcol.b*255.0/10.0; }else{ gl_FragDepth = gl_FragCoord.z; }
      }else{
        discard;
      }
    }
  )s";
  return text;
}

static const std::string & cramLineSuffix() {
  static const std::string text =
R"s(
        vec4 txcolc = texelFetch( s_color,  ivec2( ( int(round(txcol.g*65280.0)) | int(round(txcol.r*255.0)) ) ,0 )  , 0 );
        fragColor = txcolc+u_color_offset+lncol;
        fragColor.a = 1.0;
        //if( specialPriority == 2 ){ gl_FragDepth = txcol.b*255.0/10.0; }else{ gl_FragDepth = gl_FragCoord.z; }
      }else{
        discard;
      }
    }
  )s";
  return text;
}

const std::string & mosaicFrag() {
  static const std::string text =
vdp2Uniform() + R"S(
    layout(location = 0) in vec4 v_texcoord;
    layout(binding = 1) uniform highp sampler2D s_texture;
    layout(binding = 4) uniform highp sampler2D windowSampler;
    layout(location = 0) out vec4 fragColor;
  )S" +
    fragFuncCheckWindow()
    + R"s(
  void main() {
    //checkWindow();
    ivec2 addr;
    addr.x = int(u_tw * v_texcoord.x);
    /* GLES (mosaic_blit_f) picks the block in its bottom-up target
       (addr.y = u_th - u_th * v.y, then addr.y / size * size).  The target here
       has its first texel row at the top, so flip, quantise, flip back. */
    addr.y = int(u_th) - int(u_th * v_texcoord.y);
    addr.x = addr.x / u_mosaic_x * u_mosaic_x;
    addr.y = addr.y / u_mosaic_y * u_mosaic_y;
    addr.y = int(u_th) - 1 - addr.y;
    vec4 txcol = texelFetch( s_texture, addr,0 ) ;
    if(txcol.a > 0.0)
      fragColor = txcol;
    else
      discard;
    }
  )s";
  return text;
}

const std::string & perLineFrag() {
  static const std::string text =
vdp2Uniform() + R"S(
    layout(location = 0) in vec4 v_texcoord;
    layout(binding = 1) uniform highp sampler2D s_texture;
    layout(binding = 3) uniform highp sampler2D s_line;
    layout(binding = 4) uniform highp sampler2D windowSampler;
    layout(location = 0) out vec4 fragColor;
  )S" +
    fragFuncCheckWindow()
    + R"s(
  void main() {
    checkWindow();
    ivec2 addr;
    addr.x = int(u_tw * v_texcoord.x);
    /* GLES reads the bottom-up row u_th - u_th * v.y, which is this row - 1.
       The line table is indexed by the same v.y without any flip. */
    addr.y = int(u_th * v_texcoord.y) - 1;
    vec4 txcol = texelFetch( s_texture, addr,0 ) ;
    if(txcol.a > 0.0){
      addr.x = int(u_th * v_texcoord.y);
      addr.y = 0;
      if(u_specialColorFunc == 0 ) {
          txcol.a = texelFetch( s_line, addr,0 ).a;
      }else{
         if( txcol.a != 1.0 ) txcol.a = texelFetch( s_line, addr,0 ).a;
      }
      txcol.r += (texelFetch( s_line, addr,0 ).r-0.5)*2.0;
      txcol.g += (texelFetch( s_line, addr,0 ).g-0.5)*2.0;
      txcol.b += (texelFetch( s_line, addr,0 ).b-0.5)*2.0;
      if( txcol.a > 0.0 )
        fragColor = txcol;
      else
         discard;
    }else{
      discard;
    }
    //if( specialPriority == 2 ){ gl_FragDepth = txindex.b*255.0/10.0; }else{ gl_FragDepth = gl_FragCoord.z; }
   }
  )s";
  return text;
}

/* GLES blur_blit_f: a horizontal three-tap filter over the target -- the centre
   texel at 2/4 and the two to its left at 1/4 each -- with the alpha taken from
   the centre texel and the fragment dropped where that alpha is zero.  Every
   blit shader here reads the target's own rows; GLES's "u_th - u_th * v.y" is
   the bottom-up spelling of row (u_th * v.y) - 1, which is what these use. */
const std::string & blurFrag() {
  static const std::string text =
vdp2Uniform() + R"S(
    layout(location = 0) in vec4 v_texcoord;
    layout(binding = 1) uniform highp sampler2D s_texture;
    layout(location = 0) out vec4 fragColor;
  )S" +
    R"s(
  void main() {
    ivec2 addr;
    addr.x = int(u_tw * v_texcoord.x);
    /* GLES reads the bottom-up row u_th - u_th * v.y, which is this row - 1. */
    addr.y = int(u_th * v_texcoord.y) - 1;
    vec4 txcol = texelFetch( s_texture, addr, 0 );
    txcol.r = txcol.r / 4.0 * 2.0;
    txcol.g = txcol.g / 4.0 * 2.0;
    txcol.b = txcol.b / 4.0 * 2.0;
    addr.x -= 1;
    vec4 txcoll = texelFetch( s_texture, addr, 0 );
    txcoll.r = txcoll.r / 4.0;
    txcoll.g = txcoll.g / 4.0;
    txcoll.b = txcoll.b / 4.0;
    addr.x -= 1;
    vec4 txcolll = texelFetch( s_texture, addr, 0 );
    txcolll.r = txcolll.r / 4.0;
    txcolll.g = txcolll.g / 4.0;
    txcolll.b = txcolll.b / 4.0;
    txcol.r = txcol.r + txcoll.r + txcolll.r;
    txcol.g = txcol.g + txcoll.g + txcolll.g;
    txcol.b = txcol.b + txcoll.b + txcolll.b;
    if( txcol.a > 0.0 )
      fragColor = txcol;
    else
      discard;
  }
  )s";
  return text;
}

const std::string & specialPriorityColorOffsetFrag() {
  static const std::string text =
vdp2Uniform() + R"S(
    layout(location = 0) in vec4 v_texcoord;
    layout(binding = 1) uniform highp sampler2D s_texture;
    layout(binding = 2) uniform highp sampler2D s_color;
    layout(binding = 3) uniform highp sampler2D s_linetexture;
    layout(binding = 4) uniform highp sampler2D windowSampler;
    layout(location = 0) out vec4 fragColor;
  )S" +
    fragFuncCheckWindow()
    + R"s(
  void main() {
    checkWindow();
        vec4 txindex = texelFetch( s_texture, ivec2(int(v_texcoord.x),int(v_texcoord.y)) ,0 );
        if(txindex.a == 0.0) { discard; }
        vec4 txcol = texelFetch( s_color,  ivec2( ( int(round(txindex.g*65280.0)) | int(round(txindex.r*255.0)) ) ,0 )  , 0 );
        vec4 color_offset = texelFetch( s_linetexture, ivec2( int(v_texcoord.q), 0), 0 );
        fragColor.r = txcol.r + (color_offset.r-0.5)*2.0;
        fragColor.g = txcol.g + (color_offset.g-0.5)*2.0;
        fragColor.b = txcol.b + (color_offset.b-0.5)*2.0;
        fragColor.a = txindex.a;
        gl_FragDepth = (txindex.b*255.0/10.0);
    }
  )s";
  return text;
}

const std::string & backFrag() {
  static const std::string text =
vdp2Uniform() + R"S(
    layout(location = 0) in vec4 v_texcoord;
    layout(binding = 1) uniform highp sampler2D s_texture;
    layout(location = 0) out vec4 fragColor;
  void main() {
    if( u_blendmode == 0 ){
      fragColor = texelFetch( s_texture, ivec2(0,0) ,0 );
      return;
    }else{
      ivec2 linepos;
      linepos.y = 0; 
      linepos.x = int( (gl_FragCoord.y-u_viewport_offset) * u_emu_height);
      fragColor = texelFetch( s_texture, linepos,0 );
      return;
    }
    return;
  }
  )S";
  return text;
}

const std::string & cramFrag() {
  static const std::string text =
vdp2Uniform() + R"S(
    layout(location = 0) in vec4 v_texcoord;
    layout(binding = 1) uniform highp sampler2D s_texture;
    layout(binding = 2) uniform highp sampler2D s_color;
    layout(binding = 4) uniform highp sampler2D windowSampler;
    layout(location = 0) out vec4 fragColor;
  )S" +
    fragFuncCheckWindow()
    + R"s(
  void main() {
    checkWindow();
        vec4 txindex = texelFetch( s_texture, ivec2(int(v_texcoord.x),int(v_texcoord.y)) ,0 );
        if(txindex.a == 0.0) { discard; }
        vec4 txcol = texelFetch( s_color,  ivec2( ( int(round(txindex.g*65280.0)) | int(round(txindex.r*255.0)) ) ,0 )  , 0 );
        fragColor = txcol + u_color_offset;
        fragColor.a = txindex.a;
  )s" +
    + R"s(
    }
  )s";
  return text;
}

/* The same layer program with the per-fragment depth write, for the layers that
   need it (special-priority mode 2 takes its depth from the pattern byte, and
   the destination-alpha variant keeps writing it).  A shader that writes
   gl_FragDepth loses early-Z, so the common layer program does not have it: the
   GLES renderer picks a separate program for those cases too. */
const std::string & cramDepthFrag() {
  static const std::string text =
vdp2Uniform() + R"S(
    layout(location = 0) in vec4 v_texcoord;
    layout(binding = 1) uniform highp sampler2D s_texture;
    layout(binding = 2) uniform highp sampler2D s_color;
    layout(binding = 4) uniform highp sampler2D windowSampler;
    layout(location = 0) out vec4 fragColor;
  )S" +
    fragFuncCheckWindow()
    + R"s(
  void main() {
    checkWindow();
        vec4 txindex = texelFetch( s_texture, ivec2(int(v_texcoord.x),int(v_texcoord.y)) ,0 );
        if(txindex.a == 0.0) { discard; }
        vec4 txcol = texelFetch( s_color,  ivec2( ( int(round(txindex.g*65280.0)) | int(round(txindex.r*255.0)) ) ,0 )  , 0 );
        fragColor = txcol + u_color_offset;
        fragColor.a = txindex.a;
        if( specialPriority == 2 ){ gl_FragDepth = txindex.b*255.0/10.0; }else{ gl_FragDepth = gl_FragCoord.z; }
    }
  )s";
  return text;
}

const std::string & cramSpecialPriorityFrag() {
  static const std::string text =
vdp2Uniform() + R"S(
    layout(location = 0) in vec4 v_texcoord;
    layout(binding = 1) uniform highp sampler2D s_texture;
    layout(binding = 2) uniform highp sampler2D s_color;
    layout(binding = 4) uniform highp sampler2D windowSampler;
    layout(location = 0) out vec4 fragColor;
  )S" +
    fragFuncCheckWindow()
    + R"S(
  void main() {
    checkWindow();
    vec4 txindex = texelFetch( s_texture, ivec2(int(v_texcoord.x),int(v_texcoord.y)) ,0 );
    if(txindex.a == 0.0) { discard; }
    vec4 txcol = texelFetch( s_color,  ivec2( ( int(round(txindex.g*65280.0)) | int(round(txindex.r*255.0)) ) ,0 )  , 0 );
    fragColor = clamp(txcol+u_color_offset,vec4(0.0),vec4(1.0));
    fragColor.a = txindex.a;
    gl_FragDepth = (txindex.b*255.0/10.0) ;
    }
  )S";
  return text;
}

const std::string & cramAddFrag() {
  static const std::string text =
vdp2Uniform() + R"S(
    layout(location = 0) in vec4 v_texcoord;
    layout(binding = 1) uniform highp sampler2D s_texture;
    layout(binding = 2) uniform highp sampler2D s_color;
    layout(binding = 4) uniform highp sampler2D windowSampler;
    layout(location = 0) out vec4 fragColor;
  )S" +
    fragFuncCheckWindow()
    + R"S(
  void main() {
    checkWindow();
        vec4 txindex = texelFetch( s_texture, ivec2(int(v_texcoord.x),int(v_texcoord.y)) ,0 );
        if(txindex.a == 0.0) { discard; }
        vec4 txcol = texelFetch( s_color,  ivec2( ( int(round(txindex.g*65280.0)) | int(round(txindex.r*255.0)) ) ,0 )  , 0 );
        fragColor = txcol + u_color_offset;
        if( txindex.a > 0.5) { fragColor.a = 1.0;} else {fragColor.a = 0.0;};
    }
  )S";
  return text;
}

const std::string & blitVertex() {
  static const std::string text =
vdp2Uniform() + R"s(
    layout(location = 0) in vec4 a_position;
    layout(location = 1) in vec4 inColor;
    layout(location = 2) in vec4 a_texcoord;
    layout (location = 0) out vec4 v_texcoord;
    void main() {
        v_texcoord  = a_texcoord;
        gl_Position = a_position;
        /* GLES's blit quads run from one line above the field's top to one line
           above its bottom (x: 0..w, y: -1..h-1 in VDP2 pixels), so the field's
           last line is never written.  One emulated line is 2 / u_th in clip
           space at any render scale, since the projection maps u_th lines onto
           the field. */
        gl_Position.y -= 2.0 / u_th;
        gl_Position.z = u_vheight;
    }

  )s";
  return text;
}

const std::string & blitFrag() {
  static const std::string text =
R"s(
  layout(binding = 1) uniform sampler2D s_texture;
  layout(location = 0) in vec4 v_texcoord;
  layout(location = 0) out vec4 outColor;
  void main() {
    outColor = texture( s_texture, v_texcoord.xy ) ;
  }

  )s";
  return text;
}

const std::string & windowVertex() {
  static const std::string text =
R"s(
  layout(binding = 0) uniform UniformBufferObject {
    mat4 mvp;
    int windowBit;
  };

  layout(location = 0) in vec4 a_position;
  layout(location = 1) in vec4 inColor;
  layout(location = 2) in vec4 a_texcoord;

  void main() {
    vec4 pos = vec4( a_position.x, a_position.y, 0.0, 1.0);
    gl_Position = mvp * pos;
  }
  )s";
  return text;
}

const std::string & windowFrag() {
  static const std::string text =
R"s(
  layout(binding = 0) uniform UniformBufferObject {
    mat4 mvp;
    int windowBit;
  };

  layout(location = 0) out vec4 outColor;

  void main() {
    outColor = vec4(float(windowBit) / 255.0 ,0.0,0.0,0.0);
  }

  )s";
  return text;
}

const std::string & groundVertexPlain() {
  static const std::string text =
R"S(
      layout(binding = 0) uniform UniformBufferObject {
         mat4 u_mvpMatrix;
         vec2 u_texsize;
         int u_fbowidth;
         int u_fbohegiht;
         float TessLevelInner;
         float TessLevelOuter;
      };

      layout (location = 0) in vec4 a_position;
      layout (location = 1) in vec4 a_grcolor;
      layout (location = 2) in vec4 a_texcoord;

      layout(location = 0) out  vec4 v_texcoord;
      layout(location = 1) out  vec4 v_vtxcolor;

      void main() {
         v_vtxcolor  = a_grcolor; 
         v_texcoord  = a_texcoord;
         v_texcoord.x  = v_texcoord.x / u_texsize.x;
         v_texcoord.y  = v_texcoord.y / u_texsize.y;
         gl_Position =  u_mvpMatrix * a_position;
      }
    )S";
  return text;
}

const std::string & groundVertexTess() {
  static const std::string text =
R"S(

    layout(binding = 0) uniform UniformBufferObject {
       mat4 u_mvpMatrix;
       vec2 u_texsize;
       int u_fbowidth;
       int u_fbohegiht;
       float TessLevelInner;
       float TessLevelOuter;
    };


   layout (location = 0) in vec4 a_position;
   layout (location = 1) in vec4 a_grcolor; 
   layout (location = 2) in vec4 a_texcoord;
   layout (location = 0) out vec4 v_position; 
   layout (location = 1) out vec4 v_texcoord; 
   layout (location = 2) out vec4 v_vtxcolor;
   void main() {              
      v_position  = a_position; 
      v_vtxcolor  = a_grcolor;  
      v_texcoord  = a_texcoord; 
      v_texcoord.x  = v_texcoord.x / u_texsize.x; 
      v_texcoord.y  = v_texcoord.y / u_texsize.y;
    }
  )S";
  return text;
}

const std::string & groundTessControl() {
  static const std::string text =
R"S(

    layout(binding = 0) uniform UniformBufferObject {
       mat4 u_mvpMatrix;
       vec2 u_texsize;
       int u_fbowidth;
       int u_fbohegiht;
       float TessLevelInner;
       float TessLevelOuter;
    } ;


    layout(vertices = 4) out; //<???? what does it means?
    layout (location = 0) in vec4 v_position[];
    layout (location = 1) in vec4 v_texcoord[];
    layout (location = 2) in vec4 v_vtxcolor[];
    layout (location = 0) out vec4 tcPosition[];
    layout (location = 1) out vec4 tcTexCoord[];
    layout (location = 2) out vec4 tcColor[];
    #define ID gl_InvocationID
    void main() 
    { 
      tcPosition[ID] = v_position[ID];
    	tcTexCoord[ID] = v_texcoord[ID];
    	tcColor[ID] = v_vtxcolor[ID]; 
    	if (ID == 0) {
    		gl_TessLevelInner[0] = TessLevelInner;
    		gl_TessLevelInner[1] = TessLevelInner;
    		gl_TessLevelOuter[0] = TessLevelOuter;
    		gl_TessLevelOuter[1] = TessLevelOuter;
    		gl_TessLevelOuter[2] = TessLevelOuter;
    		gl_TessLevelOuter[3] = TessLevelOuter;
    	}
    }
  )S";
  return text;
}

const std::string & groundTessEvaluation() {
  static const std::string text =
R"S(

    layout(binding = 0) uniform UniformBufferObject {
       mat4 u_mvpMatrix;
       vec2 u_texsize;
       int u_fbowidth;
       int u_fbohegiht;
       float TessLevelInner;
       float TessLevelOuter;
    } ;


    layout(quads, equal_spacing, ccw) in;
    layout (location = 0) in vec4 tcPosition[];
    layout (location = 1) in vec4 tcTexCoord[];
    layout (location = 2) in vec4 tcColor[];
    layout (location = 0) out vec4 teTexCoord;
    layout (location = 1) out vec4 teColor;
    void main()
    {
  	  float u = gl_TessCoord.x, v = gl_TessCoord.y;
  	  vec4 tePosition;
  	  vec4 a = mix(tcPosition[0], tcPosition[3], u);
  	  vec4 b = mix(tcPosition[1], tcPosition[2], u);
  	  tePosition = mix(a, b, v);
  	  gl_Position = u_mvpMatrix * tePosition;
  	  vec4 ta = mix(tcTexCoord[0], tcTexCoord[3], u);
  	  vec4 tb = mix(tcTexCoord[1], tcTexCoord[2], u);
  	  teTexCoord = mix(ta, tb, v); 
  	  vec4 ca = mix(tcColor[0], tcColor[3], u);
  	  vec4 cb = mix(tcColor[1], tcColor[2], u);
  	  teColor = mix(ca, cb, v);
    }
  )S";
  return text;
}

const std::string & groundGeometry() {
  static const std::string text =
R"S(

    layout(binding = 0) uniform UniformBufferObject {
       mat4 u_mvpMatrix;
       vec2 u_texsize;
       int u_fbowidth;
       int u_fbohegiht;
       float TessLevelInner;
       float TessLevelOuter;
    } ;


    layout(triangles) in;
    layout(triangle_strip, max_vertices = 3) out;
    layout(location = 0) in vec4 teTexCoord[3];
    layout(location = 1) in vec4 teColor[3];
    layout(location = 0) out vec4 v_texcoord;
    layout(location = 1) out vec4 v_vtxcolor;
    void main()
    { 
  	  v_texcoord = teTexCoord[0];
  	  v_vtxcolor = teColor[0];
  	  gl_Position = gl_in[0].gl_Position; EmitVertex();
  	  v_texcoord = teTexCoord[1];
  	  v_vtxcolor = teColor[1];
  	  gl_Position = gl_in[1].gl_Position; EmitVertex();
  	  v_texcoord = teTexCoord[2];
  	  v_vtxcolor = teColor[2];
  	  gl_Position = gl_in[2].gl_Position; EmitVertex();
  	  EndPrimitive();
    } 
  )S";
  return text;
}

const std::string & groundFrag() {
  static const std::string text =
R"S(
    layout(binding = 1) uniform sampler2D u_sprite;
    layout(location = 0) in vec4 v_texcoord;
    layout(location = 1) in vec4 v_vtxcolor;
    layout(location = 0) out vec4 fragColor;

    void main() { 

      vec2 addr = v_texcoord.st;
      addr.s = addr.s / (v_texcoord.q);
      addr.t = addr.t / (v_texcoord.q);
      vec4 spriteColor = texture(u_sprite,addr);
      if( spriteColor.a == 0.0 ) discard; 
      fragColor = spriteColor+v_vtxcolor;
      fragColor.a = spriteColor.a;
    }
  )S";
  return text;
}

const std::string & groundSpdFrag() {
  static const std::string text =
R"S(
    layout(binding = 1) uniform sampler2D u_sprite;
    layout(location = 0) in vec4 v_texcoord;
    layout(location = 1) in vec4 v_vtxcolor;
    layout(location = 0) out vec4 fragColor;

    void main() { 

      vec2 addr = v_texcoord.st;
      addr.s = addr.s / (v_texcoord.q);
      addr.t = addr.t / (v_texcoord.q);
      vec4 spriteColor = texture(u_sprite,addr);
      fragColor = spriteColor;
      fragColor = clamp(spriteColor+v_vtxcolor,vec4(0.0),vec4(1.0));
      fragColor.a = spriteColor.a;
    }
  )S";
  return text;
}

const std::string & meshFrag() {
  static const std::string text =
R"S(
    layout(binding = 1) uniform sampler2D u_sprite;
    layout(location = 0) in vec4 v_texcoord;
    layout(location = 1) in vec4 v_vtxcolor;
    layout(location = 0) out vec4 fragColor;

    void main() {                                                                                
      vec2 addr = v_texcoord.st;
      addr.s = addr.s / (v_texcoord.q);
      addr.t = addr.t / (v_texcoord.q);
      vec4 spriteColor = texture(u_sprite,addr);
      if( spriteColor.a == 0.0 ) discard;
      if( (int(gl_FragCoord.y) & 0x01) == 0 ){
        if( (int(gl_FragCoord.x) & 0x01) == 0 ){
           discard;
        }
      }else{
        if( (int(gl_FragCoord.x) & 0x01) == 1 ){
           discard;
        }
      }
      spriteColor += vec4(v_vtxcolor.r,v_vtxcolor.g,v_vtxcolor.b,0.0);
      fragColor = spriteColor;
    }
  )S";
  return text;
}

const std::string & halfLuminanceFrag() {
  static const std::string text =
R"S(
    layout(binding = 0) uniform UniformBufferObject {
       mat4 u_mvpMatrix;
       vec2 u_texsize;
       int u_fbowidth;
       int u_fbohegiht;
    };
    layout(binding = 1) uniform sampler2D u_sprite;
    layout(binding = 2) uniform sampler2D u_fbo;
    layout(location = 0) in vec4 v_texcoord;
    layout(location = 1) in vec4 v_vtxcolor;
    layout(location = 0) out vec4 fragColor;

    void main() {                                                                                
      vec2 addr = v_texcoord.st;
      addr.s = addr.s / (v_texcoord.q);
      addr.t = addr.t / (v_texcoord.q);
      vec4 FragColor = texture( u_sprite, addr ); 
      if( FragColor.a == 0.0 ) discard; 
      fragColor.r = FragColor.r * 0.5;
      fragColor.g = FragColor.g * 0.5;
      fragColor.b = FragColor.b * 0.5;
      fragColor.a = FragColor.a;
    }
  )S";
  return text;
}

const std::string & shadowFrag() {
  static const std::string text =
R"S(
    layout(binding = 0) uniform UniformBufferObject {
       mat4 u_mvpMatrix;
       vec2 u_texsize;
       int u_fbowidth;
       int u_fbohegiht;
    };
    layout(binding = 1) uniform sampler2D u_sprite;
    layout(binding = 2) uniform sampler2D u_fbo;
    layout(location = 0) in vec4 v_texcoord;
    layout(location = 1) in vec4 v_vtxcolor;
    layout(location = 0) out vec4 fragColor;

    void main() {                                                                                
      vec2 addr = v_texcoord.st;
      vec2 faddr = vec2( gl_FragCoord.x/float(u_fbowidth), gl_FragCoord.y/float(u_fbohegiht));
      addr.s = addr.s / (v_texcoord.q);
      addr.t = addr.t / (v_texcoord.q);
      vec4 spriteColor = texture(u_sprite,addr);
      if( spriteColor.a == 0.0 ){ discard; }
      vec4 fboColor = texture(u_fbo,faddr);
      int additional = int(round(fboColor.a * 255.0));
      if( ((additional & 0xC0)==0x80) ) {
        fragColor = vec4(fboColor.r*0.5,fboColor.g*0.5,fboColor.b*0.5,fboColor.a);
      }else{
        discard;
      }
    }
  )S";
  return text;
}

const std::string & glowFrag() {
  static const std::string text =
R"S(
    layout(binding = 0) uniform UniformBufferObject {
       mat4 u_mvpMatrix;
       vec2 u_texsize;
       int u_fbowidth;
       int u_fbohegiht;
    };
    layout(binding = 1) uniform sampler2D u_sprite;
    layout(binding = 2) uniform sampler2D u_fbo;
    layout(location = 0) in vec4 v_texcoord;
    layout(location = 1) in vec4 v_vtxcolor;
    layout(location = 0) out vec4 fragColor;
    void main() { 
      vec2 addr = v_texcoord.st;                                                               
      vec2 faddr = vec2( gl_FragCoord.x/float(u_fbowidth), gl_FragCoord.y/float(u_fbohegiht));
      addr.s = addr.s / (v_texcoord.q);
      addr.t = addr.t / (v_texcoord.q);
      vec4 spriteColor = texture(u_sprite,addr);
      if( spriteColor.a == 0.0 ) discard;
      vec4 fboColor    = texture(u_fbo,faddr);
      int additional = int(round(fboColor.a * 255.0));
      spriteColor += vec4(v_vtxcolor.r,v_vtxcolor.g,v_vtxcolor.b,0.0);
      if( (additional & 0x40) == 0 )
      {
        fragColor = spriteColor*0.5 + fboColor*0.5;
        fragColor.a = spriteColor.a;
      }else{
        fragColor = spriteColor;
      }
    }
  )S";
  return text;
}

const std::string & rbgCramLineFrag() {
  static const std::string text =
vdp2Uniform() +
    "layout(location = 0) in vec4 v_texcoord;\n"
    "layout(binding = 1) uniform highp sampler2D s_texture;\n"
    "layout(binding = 2) uniform highp sampler2D s_color;\n"
    "layout(binding = 3) uniform highp sampler2D s_line_texture;\n"
    "layout(binding = 4) uniform highp sampler2D windowSampler;"
    "layout (location = 0) out vec4 fragColor;\n"
    "void main()\n"
    "{\n"
    "    if (winmode != -1) { \n"
    "      vec2 winaddr = vec2(gl_FragCoord.x / float(windowWidth), gl_FragCoord.y / float(windowHeight)); \n"
    "      vec4 wintexture = texture(windowSampler, winaddr); \n"
    "      int winvalue = int(wintexture.r * 255.0); \n"
    "      // and \n"
    "      if (winmode == 0) {    \n"
    "       if ((winvalue & winmask) != winflag) { \n"
    "         discard; \n"
    "       } \n"
    "       // or \n"
    "     } \n"
    "     else { \n"
    "       if ((winvalue & winmask) == winflag) { \n"
    "         discard; \n"
    "       } \n"
    "     } \n"
    "   } \n"
    "  vec4 txindex = texelFetch( s_texture, ivec2(int(v_texcoord.x),int(v_texcoord.y)) ,0 );         \n"
    "  if(txindex.a > 0.0) {\n"
    "    highp int highg = int(round(txindex.g*255.0));"
    "    vec4 txcol = texelFetch( s_color, ivec2( ((highg&0x7F)<<8) | int(round(txindex.r*255.0)) , 0 ) , 0 );\n"
    "    txcol.a = txindex.a; \n"
    "    if( (highg & 0x80)  != 0) {\n"
    "      int coef = int(round(txindex.b*255.0));\n"
    "      vec4 linecol;\n"
    "      vec4 lineindex = texelFetch( s_line_texture,  ivec2( int(v_texcoord.z),int(v_texcoord.w))  ,0 );\n"
    "      int lineparam = ((int(round(lineindex.g*255.0)) & 0x7F)<<8) | int(round(lineindex.r*255.0)); \n"
    "      if( (coef & 0x80) != 0 ){\n"
    "        int caddr = (lineparam&0x780) | (coef&0x7F);\n "
    "        linecol = texelFetch( s_color, ivec2( caddr,0  ) , 0 );\n"
    "      }else{\n"
    "        linecol = texelFetch( s_color, ivec2( lineparam , 0 ) , 0 );\n"
    "      }\n"
    "      if( u_blendmode == 1 ) { \n"
    "        txcol = mix(txcol,  linecol , 1.0-txindex.a); txcol.a = txindex.a + 0.25;\n"
    "      }else if( u_blendmode == 2 ) {\n"
    "        txcol = clamp(txcol+linecol,vec4(0.0),vec4(1.0)); txcol.a = txindex.a; \n"
    "      }\n"
    "    }\n"
    "    fragColor = clamp(txcol+u_color_offset,vec4(0.0),vec4(1.0));\n"
    "  }else \n"
    "    discard;\n"
    "}\n";
  return text;
}

const std::string & lineColFrag() {
  static const std::string text = lineBaseFrag() + lineColSuffix();
  return text;
}

const std::string & cramLineFrag() {
  static const std::string text = lineBaseFrag() + cramLineSuffix();
  return text;
}

/* The clear pass's two static shaders (Vdp1Renderer's clear pipeline). */
const std::string & clearVertex() {
  static const std::string text =
R"S(
    layout(location = 0) in vec4 a_position;
    layout(location = 1) in vec4 inColor;
    layout(location = 2) in vec4 a_texcoord;
    void main() {
        gl_Position = a_position;
    }
  )S";
  return text;
}

const std::string & clearFrag() {
  static const std::string text =
R"S(
    layout(binding = 0) uniform vdp2regs { 
      vec4 clearColor;
    };
    layout(location = 0) out vec4 outColor;
    void main() {
        outColor = clearColor;
    }
  )S";
  return text;
}



/* The full-screen quad the VDP2 draw paths render with, and the shadow pass's
   program. */
const std::string & framebufferVertex() {
  static const std::string text =
R"S(
    layout(binding = 0) uniform vdp2regs { 
     mat4 u_mvpMatrix;   
     float u_pri[8]; 
     float u_alpha[8]; 
     vec4 u_coloroffset;
     float u_cctl;
     float u_emu_height;
     float u_vheight;
     int u_color_ram_offset;
     float u_viewport_offset;
     int u_sprite_window;
     float u_from;
     float u_to;
    } ubo;

    layout(location = 0) in vec4 a_position;
    layout(location = 1) in vec4 inColor;
    layout(location = 2) in vec4 a_texcoord;

    layout (location = 0) out vec2 v_texcoord;

    void main() {
        v_texcoord  = a_texcoord.xy;
        gl_Position = ubo.u_mvpMatrix * a_position;

    }
  )S";
  return text;
}

const std::string & framebufferShadowFrag() {
  static const std::string text =
#if defined(_OGLES3_)
  "#version 310 es \n"
  "precision highp sampler2D; \n"
  "precision highp float;\n"
#else
  "#version 430 \n"
#endif
  "layout(binding = 0) uniform vdp2regs { \n"
  " mat4 matrix; \n"
  " float u_pri[8]; \n"
  " float u_alpha[8]; \n"
  " vec4 u_coloroffset;\n"
  " float u_cctl; \n"
  " float u_emu_height; \n"
  " float u_vheight; \n"
  " int u_color_ram_offset; \n"
  " float u_viewport_offset; \n"
  " int u_sprite_window; \n"
  " float u_from;\n"
  " float u_to;\n"
  "}; \n"
  "layout(binding = 1) uniform highp sampler2D s_vdp1FrameBuffer;\n"
  "layout(binding = 2) uniform sampler2D s_color; \n"
  "layout(binding = 3) uniform sampler2D s_line; \n"
  "layout(location = 0) in vec2 v_texcoord;\n"
  "layout(location = 0) out vec4 fragColor;\n"
  "void main()\n"
  "{\n"
  "  vec2 addr = v_texcoord;\n"
  "  highp vec4 fbColor = texture(s_vdp1FrameBuffer,addr);\n"
  "  int additional = int(round(fbColor.a * 255.0));\n"
  "  if( (additional & 0x80) == 0 ){ discard; } // show? \n"
  "  highp float depth = u_pri[ (additional&0x07) ];\n"
  "  if( (additional & 0x40) != 0 && fbColor.b != 0.0 ){  // index color and shadow? \n"
  "    fragColor = vec4(0.0,0.0,0.0,0.5);\n"
  "  }else{ // direct color \n"
  "    discard;\n"
  "  } \n"
  "  gl_FragDepth = depth;\n"
  "}\n";;
  return text;
}

/* Prelude + body + epilogue: the composition FramebufferRenderer::compileShader
   builds for every draw-frame-buffer program.  The collector calls this too, so
   the table is built from exactly the text the renderer compiles. */
std::string framebufferProgramText(const char * body, bool hblank) {
  return std::string(hblank ? Yglprg_vdp2_drawfb_hblank_vulkan_f
                            : Yglprg_vdp2_drawfb_cram_vulkan_f) +
         body + Yglprg_vdp2_drawfb_cram_eiploge_vulkan_f;
}

/* The base program list of the RBG cross product, in the order update() picks
   them; the collector walks the whole cross product so the table covers the
   combinations no test game reaches. */
struct RbgBaseParts {
  const char * const * parts;
  int count;
};
#define RBG_BASE(A) { A, (int)(sizeof(A) / sizeof((A)[0])) }
static const RbgBaseParts rbgBases[] = {
  RBG_BASE(a_prg_rbg_0_2w_bitmap),
  RBG_BASE(a_prg_rbg_0_2w_p1_4bpp),
  RBG_BASE(a_prg_rbg_0_2w_p2_4bpp),
  RBG_BASE(a_prg_rbg_0_2w_p1_8bpp),
  RBG_BASE(a_prg_rbg_0_2w_p2_8bpp),
  RBG_BASE(a_prg_rbg_1_2w_bitmap),
  RBG_BASE(a_prg_rbg_1_2w_p1_4bpp),
  RBG_BASE(a_prg_rbg_1_2w_p2_4bpp),
  RBG_BASE(a_prg_rbg_1_2w_p1_8bpp),
  RBG_BASE(a_prg_rbg_1_2w_p2_8bpp),
  RBG_BASE(a_prg_rbg_2_2w_bitmap),
  RBG_BASE(a_prg_rbg_2_2w_p1_4bpp),
  RBG_BASE(a_prg_rbg_2_2w_p2_4bpp),
  RBG_BASE(a_prg_rbg_2_2w_p1_8bpp),
  RBG_BASE(a_prg_rbg_2_2w_p2_8bpp),
  RBG_BASE(a_prg_rbg_3_2w_bitmap),
  RBG_BASE(a_prg_rbg_3_2w_p1_4bpp),
  RBG_BASE(a_prg_rbg_3_2w_p2_4bpp),
  RBG_BASE(a_prg_rbg_3_2w_p1_8bpp),
  RBG_BASE(a_prg_rbg_3_2w_p2_8bpp),
};
#undef RBG_BASE

static const char * const rbgColors[] = {
  prg_rbg_getcolor_4bpp,
  prg_rbg_getcolor_8bpp,
  prg_rbg_getcolor_16bpp_palette,
  prg_rbg_getcolor_16bpp_rbg,
  prg_rbg_getcolor_32bpp_rbg,
};

static const char * const rbgDots[] = {
  prg_generate_rbg_end,
  prg_generate_rbg_line_end,
};

void rbgPrepare(int local_size_x, int local_size_y) {
  /* The workgroup size is substituted into the source; the Vulkan dispatch is
     tex_width_/16 by tex_height_/16, so it always passes 16x16, while the GL
     generator passes the limit it queried. */
  snprintf(prg_generate_rbg, sizeof(prg_generate_rbg), prg_generate_rbg_base,
           local_size_x, local_size_y);
}

size_t rbgBaseCount() { return sizeof(rbgBases) / sizeof(rbgBases[0]); }
size_t rbgColorCount() { return sizeof(rbgColors) / sizeof(rbgColors[0]); }
size_t rbgDotCount() { return sizeof(rbgDots) / sizeof(rbgDots[0]); }

/* Same composition as RBGGeneratorVulkan::compile_color_dot(): everything but
   the array's last two slots (which are its own colour and dot defaults), then
   the requested colour snippet, then the dot snippet. */
std::string rbgComputeText(size_t base, size_t color, size_t dot) {
  const RbgBaseParts & b = rbgBases[base];
  std::string target;
  for (int i = 0; i < b.count - 2; i++) target += b.parts[i];
  target += rbgColors[color];
  target += rbgDots[dot];
  return target;
}

/* The draw-frame-buffer programs the draw paths select by name.  This is the
   list the runtime builds (compileShader) and the list the build-time collector
   writes, so a program added for a draw path cannot be left out of the table. */
static const FramebufferProgram fbProgramTable[] = {
  { "hblank",                 Yglprg_vdp2_drawfb_cram_no_color_col_f,           true  },
  { "no_color_col",           Yglprg_vdp2_drawfb_cram_no_color_col_f,           false },
  { "hblank_destalpha",       Yglprg_vdp2_drawfb_cram_destalpha_col_hblank_f,   true  },
  { "destalpha_col",          Yglprg_vdp2_drawfb_cram_destalpha_col_f,          false },
  { "destalpha_col_noblend",  Yglprg_vdp2_drawfb_cram_destalpha_col_f,          false },
  { "less_color_col_hblank",  Yglprg_vdp2_drawfb_cram_less_color_col_hblank_f,  true  },
  { "less_color_col",         Yglprg_vdp2_drawfb_cram_less_color_col_f,         false },
  { "equal_color_col_hblank", Yglprg_vdp2_drawfb_cram_equal_color_col_hblank_f, true  },
  { "equal_color_col",        Yglprg_vdp2_drawfb_cram_equal_color_col_f,        false },
  { "more_color_col_hblank",  Yglprg_vdp2_drawfb_cram_more_color_col_hblank_f,  true  },
  { "more_color_col",         Yglprg_vdp2_drawfb_cram_more_color_col_f,         false },
  { "msb_color_col_hblank",   Yglprg_vdp2_drawfb_cram_msb_color_col_hblank_f,   true  },
  { "msb_color_col",          Yglprg_vdp2_drawfb_cram_msb_color_col_f,          false },
  { "less_add_hblank",        Yglprg_vdp2_drawfb_cram_less_color_add_f,         true  },
  { "less_color_add",         Yglprg_vdp2_drawfb_cram_less_color_add_f,         false },
  { "equal_add_hblank",       Yglprg_vdp2_drawfb_cram_equal_color_add_f,        true  },
  { "equal_color_add",        Yglprg_vdp2_drawfb_cram_equal_color_add_f,        false },
  { "more_add_hblank",        Yglprg_vdp2_drawfb_cram_more_color_add_f,         true  },
  { "more_color_add",         Yglprg_vdp2_drawfb_cram_more_color_add_f,         false },
  { "msb_add_hblank",         Yglprg_vdp2_drawfb_cram_msb_color_add_f,          true  },
  { "msb_color_add",          Yglprg_vdp2_drawfb_cram_msb_color_add_f,          false },
};

const FramebufferProgram * framebufferPrograms(size_t * count) {
  *count = sizeof(fbProgramTable) / sizeof(fbProgramTable[0]);
  return fbProgramTable;
}

/* The line-colour programs setupShaders() assembles on every start.  Some put
   the line fragment before the body (the destination-alpha ones) and the rest
   append it; blend is the renderer's ColorClacMode value (SRC_ALPHA, ADD,
   DST_ALPHA, NONE -- 0..3).  All twelve pass SRC_ALPHA except the colour/add
   ones, which pass NONE. */
static const FramebufferLineProgram fbLineProgramTable[] = {
  { "less_destalpha_line",  Yglprg_vdp2_drawfb_cram_less_line_dest_alpha_fv,  Yglprg_vdp2_drawfb_cram_destalpha_col_f, 0 },
  { "equal_destalpha_line", Yglprg_vdp2_drawfb_cram_equal_line_dest_alpha_fv, Yglprg_vdp2_drawfb_cram_destalpha_col_f, 0 },
  { "more_destalpha_line",  Yglprg_vdp2_drawfb_cram_more_line_dest_alpha_fv,  Yglprg_vdp2_drawfb_cram_destalpha_col_f, 0 },
  { "msb_destalpha_line",   Yglprg_vdp2_drawfb_cram_msb_line_dest_alpha_fv,   Yglprg_vdp2_drawfb_cram_destalpha_col_f, 0 },
  { "less_color_col_line",  Yglprg_vdp2_drawfb_cram_less_color_col_f,         Yglprg_vdp2_drawfb_line_blend_fv,       3 },
  { "equal_color_col_line", Yglprg_vdp2_drawfb_cram_equal_color_col_f,        Yglprg_vdp2_drawfb_line_blend_fv,       3 },
  { "more_color_col_line",  Yglprg_vdp2_drawfb_cram_more_color_col_f,         Yglprg_vdp2_drawfb_line_blend_fv,       3 },
  { "msb_color_col_line",   Yglprg_vdp2_drawfb_cram_msb_color_col_f,          Yglprg_vdp2_drawfb_line_blend_fv,       3 },
  { "less_color_add_line",  Yglprg_vdp2_drawfb_cram_less_color_add_f,         Yglprg_vdp2_drawfb_line_add_fv,         3 },
  { "equal_color_add_line", Yglprg_vdp2_drawfb_cram_equal_color_add_f,        Yglprg_vdp2_drawfb_line_add_fv,         3 },
  { "more_color_add_line",  Yglprg_vdp2_drawfb_cram_more_color_add_f,         Yglprg_vdp2_drawfb_line_add_fv,         3 },
  { "msb_color_add_line",   Yglprg_vdp2_drawfb_cram_msb_color_add_f,          Yglprg_vdp2_drawfb_line_add_fv,         3 },
};

const FramebufferLineProgram * framebufferLinePrograms(size_t * count) {
  *count = sizeof(fbLineProgramTable) / sizeof(fbLineProgramTable[0]);
  return fbLineProgramTable;
}

std::string framebufferLineProgramBody(const FramebufferLineProgram & p) {
  return std::string(p.first) + p.second;
}

std::string framebufferLineProgramText(const FramebufferLineProgram & p) {
  /* The text FramebufferRenderer::compileShader() compiles: it wraps every
     program in the prelude/epilogue, and "hblank" in the name selects the
     hblank prelude.  The collector needs this complete form; setupShaders()
     passes the body alone and lets compileShader add the wrappers, exactly as
     the hand-written call sites did. */
  return framebufferProgramText(framebufferLineProgramBody(p).c_str(),
                               strstr(p.name, "hblank") != NULL);
}

} /* namespace VkShaderTexts */
