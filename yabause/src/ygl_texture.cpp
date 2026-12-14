/*
        Copyright 2019 devMiyax(smiyaxdev@gmail.com)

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

extern "C" {
#include "ygl.h"
#include "yui.h"
#include "vidshared.h"

  extern vdp2rotationparameter_struct  paraA;
  extern vdp2rotationparameter_struct  paraB;
  extern Vdp2 * fixVdp2Regs;
}

#include <math.h>
#include <string.h> // strcat() for combining shader #define injections
#include <time.h>
#include <chrono>
#include "vulkan/VkShaderTexts.h"

#ifdef __LIBRETRO__
#include "libretro/log.h"
#else
#define LOG_DEBUG(...) ((void)0)
#endif


#if defined(HAVE_VULKAN)
#include "vulkan/VIDVulkan.h"
#include "vulkan/vulkan.hpp"
#ifdef __LIBRETRO__
/* Takes the front end's queue lock (see Window_libretro.cpp). */
extern "C" VkResult yabLibretroVkQueueSubmit(VkQueue queue, uint32_t submit_count,
                                             const VkSubmitInfo *submits, VkFence fence);
#endif
#endif


#define YGLDEBUG LOG



/* The RBG compute shader texts live in vulkan/VkShaderTexts.cpp: one copy for
   the renderer, the table generator and both GL and Vulkan builds. */
extern const char prg_generate_rbg_base[];
extern const char prg_rbg_rpmd0_2w[];
extern const char prg_rbg_rpmd1_2w[];
extern const char prg_rbg_rpmd2_2w[];
extern const char prg_get_param_mode03[];
extern const char prg_rbg_xy[];
extern const char prg_rbg_get_bitmap[];
extern const char prg_rbg_overmode_repeat[];
extern const char prg_rbg_get_patternaddr[];
extern const char prg_rbg_get_pattern_data_1w[];
extern const char prg_rbg_get_pattern_data_2w[];
extern const char prg_rbg_get_charaddr[];
extern const char prg_rbg_getcolor_4bpp[];
extern const char prg_rbg_getcolor_8bpp[];
extern const char prg_rbg_getcolor_16bpp_palette[];
extern const char prg_rbg_getcolor_16bpp_rbg[];
extern const char prg_rbg_getcolor_32bpp_rbg[];
extern const char prg_generate_rbg_end[];
extern const char prg_generate_rbg_line_end[];
extern const char * a_prg_rbg_0_2w_bitmap[6];
extern const char * a_prg_rbg_0_2w_p1_4bpp[9];
extern const char * a_prg_rbg_0_2w_p2_4bpp[9];
extern const char * a_prg_rbg_0_2w_p1_8bpp[9];
extern const char * a_prg_rbg_0_2w_p2_8bpp[9];
extern const char * a_prg_rbg_1_2w_bitmap[6];
extern const char * a_prg_rbg_1_2w_p1_4bpp[9];
extern const char * a_prg_rbg_1_2w_p2_4bpp[9];
extern const char * a_prg_rbg_1_2w_p1_8bpp[9];
extern const char * a_prg_rbg_1_2w_p2_8bpp[9];
extern const char * a_prg_rbg_2_2w_bitmap[6];
extern const char * a_prg_rbg_2_2w_p1_4bpp[9];
extern const char * a_prg_rbg_2_2w_p2_4bpp[9];
extern const char * a_prg_rbg_2_2w_p1_8bpp[9];
extern const char * a_prg_rbg_2_2w_p2_8bpp[9];
extern const char * a_prg_rbg_3_2w_bitmap[6];
extern const char * a_prg_rbg_3_2w_p1_4bpp[9];
extern const char * a_prg_rbg_3_2w_p2_4bpp[9];
extern const char * a_prg_rbg_3_2w_p1_8bpp[9];
extern const char * a_prg_rbg_3_2w_p2_8bpp[9];
extern char prg_generate_rbg[];

struct RBGUniform {
  RBGUniform() {
    pagesize = 0;
    patternshift = 0;
    planew = 0;
    pagewh = 0;
    patterndatasize = 0;
    supplementdata = 0;
    auxmode = 0;
    patternwh = 0;
    coloroffset = 0;
    transparencyenable = 0;
    specialcolormode = 0;
    specialcolorfunction = 0;
    specialcode = 0;
    window_area_mode = 0;
    alpha_ = 0.0;
    cram_shift = 1;
    hires_shift = 0;
    specialprimode = 0;
    priority = 0;
  }
  float hres_scale;
  float vres_scale;
  int cellw;
  int cellh;
  int paladdr_;
  int pagesize;
  int patternshift;
  int planew;
  int pagewh;
  int patterndatasize;
  int supplementdata;
  int auxmode;
  int patternwh;
  unsigned int coloroffset;
  int transparencyenable;
  int specialcolormode;
  int specialcolorfunction;
  unsigned int specialcode;
  int colornumber;
  int window_area_mode;
  float alpha_;
  int cram_shift;
  int hires_shift;
  int specialprimode;
  unsigned int priority;
};

class RBGGenerator {
  GLuint prg_rbg_0_2w_bitmap_4bpp_ = 0;
  GLuint prg_rbg_0_2w_bitmap_8bpp_ = 0;
  GLuint prg_rbg_0_2w_bitmap_16bpp_p_ = 0;
  GLuint prg_rbg_0_2w_bitmap_16bpp_ = 0;
  GLuint prg_rbg_0_2w_bitmap_32bpp_ = 0;
  GLuint prg_rbg_0_2w_p1_4bpp_ = 0;
  GLuint prg_rbg_0_2w_p2_4bpp_ = 0;
  GLuint prg_rbg_0_2w_p1_8bpp_ = 0;
  GLuint prg_rbg_0_2w_p2_8bpp_ = 0;
  GLuint prg_rbg_0_2w_p1_16bpp_p_ = 0;
  GLuint prg_rbg_0_2w_p2_16bpp_p_ = 0;
  GLuint prg_rbg_0_2w_p1_16bpp_ = 0;
  GLuint prg_rbg_0_2w_p2_16bpp_ = 0;
  GLuint prg_rbg_0_2w_p1_32bpp_ = 0;
  GLuint prg_rbg_0_2w_p2_32bpp_ = 0;

  GLuint prg_rbg_1_2w_bitmap_4bpp_ = 0;
  GLuint prg_rbg_1_2w_bitmap_8bpp_ = 0;
  GLuint prg_rbg_1_2w_bitmap_16bpp_p_ = 0;
  GLuint prg_rbg_1_2w_bitmap_16bpp_ = 0;
  GLuint prg_rbg_1_2w_bitmap_32bpp_ = 0;
  GLuint prg_rbg_1_2w_p1_4bpp_ = 0;
  GLuint prg_rbg_1_2w_p2_4bpp_ = 0;
  GLuint prg_rbg_1_2w_p1_8bpp_ = 0;
  GLuint prg_rbg_1_2w_p2_8bpp_ = 0;
  GLuint prg_rbg_1_2w_p1_16bpp_p_ = 0;
  GLuint prg_rbg_1_2w_p2_16bpp_p_ = 0;
  GLuint prg_rbg_1_2w_p1_16bpp_ = 0;
  GLuint prg_rbg_1_2w_p2_16bpp_ = 0;
  GLuint prg_rbg_1_2w_p1_32bpp_ = 0;
  GLuint prg_rbg_1_2w_p2_32bpp_ = 0;

  GLuint prg_rbg_2_2w_bitmap_4bpp_ = 0;
  GLuint prg_rbg_2_2w_bitmap_8bpp_ = 0;
  GLuint prg_rbg_2_2w_bitmap_16bpp_p_ = 0;
  GLuint prg_rbg_2_2w_bitmap_16bpp_ = 0;
  GLuint prg_rbg_2_2w_bitmap_32bpp_ = 0;
  GLuint prg_rbg_2_2w_p1_4bpp_ = 0;
  GLuint prg_rbg_2_2w_p2_4bpp_ = 0;
  GLuint prg_rbg_2_2w_p1_8bpp_ = 0;
  GLuint prg_rbg_2_2w_p2_8bpp_ = 0;
  GLuint prg_rbg_2_2w_p1_16bpp_p_ = 0;
  GLuint prg_rbg_2_2w_p2_16bpp_p_ = 0;
  GLuint prg_rbg_2_2w_p1_16bpp_ = 0;
  GLuint prg_rbg_2_2w_p2_16bpp_ = 0;
  GLuint prg_rbg_2_2w_p1_32bpp_ = 0;
  GLuint prg_rbg_2_2w_p2_32bpp_ = 0;

  GLuint prg_rbg_3_2w_bitmap_4bpp_ = 0;
  GLuint prg_rbg_3_2w_bitmap_8bpp_ = 0;
  GLuint prg_rbg_3_2w_bitmap_16bpp_p_ = 0;
  GLuint prg_rbg_3_2w_bitmap_16bpp_ = 0;
  GLuint prg_rbg_3_2w_bitmap_32bpp_ = 0;
  GLuint prg_rbg_3_2w_p1_4bpp_ = 0;
  GLuint prg_rbg_3_2w_p2_4bpp_ = 0;
  GLuint prg_rbg_3_2w_p1_8bpp_ = 0;
  GLuint prg_rbg_3_2w_p2_8bpp_ = 0;
  GLuint prg_rbg_3_2w_p1_16bpp_p_ = 0;
  GLuint prg_rbg_3_2w_p2_16bpp_p_ = 0;
  GLuint prg_rbg_3_2w_p1_16bpp_ = 0;
  GLuint prg_rbg_3_2w_p2_16bpp_ = 0;
  GLuint prg_rbg_3_2w_p1_32bpp_ = 0;
  GLuint prg_rbg_3_2w_p2_32bpp_ = 0;

  GLuint prg_rbg_0_2w_bitmap_4bpp_line_ = 0;
  GLuint prg_rbg_0_2w_bitmap_8bpp_line_ = 0;
  GLuint prg_rbg_0_2w_bitmap_16bpp_p_line_ = 0;
  GLuint prg_rbg_0_2w_bitmap_16bpp_line_ = 0;
  GLuint prg_rbg_0_2w_bitmap_32bpp_line_ = 0;
  GLuint prg_rbg_0_2w_p1_4bpp_line_ = 0;
  GLuint prg_rbg_0_2w_p2_4bpp_line_ = 0;
  GLuint prg_rbg_0_2w_p1_8bpp_line_ = 0;
  GLuint prg_rbg_0_2w_p2_8bpp_line_ = 0;
  GLuint prg_rbg_0_2w_p1_16bpp_p_line_ = 0;
  GLuint prg_rbg_0_2w_p2_16bpp_p_line_ = 0;
  GLuint prg_rbg_0_2w_p1_16bpp_line_ = 0;
  GLuint prg_rbg_0_2w_p2_16bpp_line_ = 0;
  GLuint prg_rbg_0_2w_p1_32bpp_line_ = 0;
  GLuint prg_rbg_0_2w_p2_32bpp_line_ = 0;

  GLuint prg_rbg_1_2w_bitmap_4bpp_line_ = 0;
  GLuint prg_rbg_1_2w_bitmap_8bpp_line_ = 0;
  GLuint prg_rbg_1_2w_bitmap_16bpp_p_line_ = 0;
  GLuint prg_rbg_1_2w_bitmap_16bpp_line_ = 0;
  GLuint prg_rbg_1_2w_bitmap_32bpp_line_ = 0;
  GLuint prg_rbg_1_2w_p1_4bpp_line_ = 0;
  GLuint prg_rbg_1_2w_p2_4bpp_line_ = 0;
  GLuint prg_rbg_1_2w_p1_8bpp_line_ = 0;
  GLuint prg_rbg_1_2w_p2_8bpp_line_ = 0;
  GLuint prg_rbg_1_2w_p1_16bpp_p_line_ = 0;
  GLuint prg_rbg_1_2w_p2_16bpp_p_line_ = 0;
  GLuint prg_rbg_1_2w_p1_16bpp_line_ = 0;
  GLuint prg_rbg_1_2w_p2_16bpp_line_ = 0;
  GLuint prg_rbg_1_2w_p1_32bpp_line_ = 0;
  GLuint prg_rbg_1_2w_p2_32bpp_line_ = 0;

  GLuint prg_rbg_2_2w_bitmap_4bpp_line_ = 0;
  GLuint prg_rbg_2_2w_bitmap_8bpp_line_ = 0;
  GLuint prg_rbg_2_2w_bitmap_16bpp_p_line_ = 0;
  GLuint prg_rbg_2_2w_bitmap_16bpp_line_ = 0;
  GLuint prg_rbg_2_2w_bitmap_32bpp_line_ = 0;
  GLuint prg_rbg_2_2w_p1_4bpp_line_ = 0;
  GLuint prg_rbg_2_2w_p2_4bpp_line_ = 0;
  GLuint prg_rbg_2_2w_p1_8bpp_line_ = 0;
  GLuint prg_rbg_2_2w_p2_8bpp_line_ = 0;
  GLuint prg_rbg_2_2w_p1_16bpp_p_line_ = 0;
  GLuint prg_rbg_2_2w_p2_16bpp_p_line_ = 0;
  GLuint prg_rbg_2_2w_p1_16bpp_line_ = 0;
  GLuint prg_rbg_2_2w_p2_16bpp_line_ = 0;
  GLuint prg_rbg_2_2w_p1_32bpp_line_ = 0;
  GLuint prg_rbg_2_2w_p2_32bpp_line_ = 0;

  GLuint prg_rbg_3_2w_bitmap_4bpp_line_ = 0;
  GLuint prg_rbg_3_2w_bitmap_8bpp_line_ = 0;
  GLuint prg_rbg_3_2w_bitmap_16bpp_p_line_ = 0;
  GLuint prg_rbg_3_2w_bitmap_16bpp_line_ = 0;
  GLuint prg_rbg_3_2w_bitmap_32bpp_line_ = 0;
  GLuint prg_rbg_3_2w_p1_4bpp_line_ = 0;
  GLuint prg_rbg_3_2w_p2_4bpp_line_ = 0;
  GLuint prg_rbg_3_2w_p1_8bpp_line_ = 0;
  GLuint prg_rbg_3_2w_p2_8bpp_line_ = 0;
  GLuint prg_rbg_3_2w_p1_16bpp_p_line_ = 0;
  GLuint prg_rbg_3_2w_p2_16bpp_p_line_ = 0;
  GLuint prg_rbg_3_2w_p1_16bpp_line_ = 0;
  GLuint prg_rbg_3_2w_p2_16bpp_line_ = 0;
  GLuint prg_rbg_3_2w_p1_32bpp_line_ = 0;
  GLuint prg_rbg_3_2w_p2_32bpp_line_ = 0;

  GLuint tex_surface_ = 0;
  GLuint tex_surface_1 = 0;
  GLuint ssbo_vram_ = 0;
  GLuint ssbo_cram_ = 0;
  GLuint ssbo_window_ = 0;
  GLuint ssbo_paraA_ = 0;
  int tex_width_ = 0;
  int tex_height_ = 0;
  static RBGGenerator * instance_;
  GLuint scene_uniform = 0;
  RBGUniform uniform;
  int struct_size_;

  void * mapped_vram = nullptr;

  int local_size_x = 10;
  int local_size_y = 10;

protected:
  RBGGenerator() {
    tex_surface_ = 0;
    tex_width_ = 0;
    tex_height_ = 0;
    struct_size_ = sizeof(vdp2rotationparameter_struct);
    int am = sizeof(vdp2rotationparameter_struct) % 16;
    if (am != 0) {
      struct_size_ += 16 - am;
    }
  }

public:
  static RBGGenerator * getInstance() {
    if (instance_ == nullptr) {
      instance_ = new RBGGenerator();
    }
    return instance_;
  }

  void resize(int width, int height) {
    if (tex_width_ == width && tex_height_ == height) return;

    YGLDEBUG("resize %d, %d\n", width, height);

    glGetError();

    if (tex_surface_ != 0) {
      glDeleteTextures(1, &tex_surface_);
      tex_surface_ = 0;
    }

    glGenTextures(1, &tex_surface_);
    ErrorHandle("glGenTextures");

    tex_width_ = width;
    tex_height_ = height;

    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, tex_surface_);
    glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
    ErrorHandle("glBindTexture");
    //glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, tex_width_, tex_height_, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, tex_width_, tex_height_);
    ErrorHandle("glTexStorage2D");
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    ErrorHandle("glTexParameteri");

    if (tex_surface_1 != 0) {
      glDeleteTextures(1, &tex_surface_1);
      glGenTextures(1, &tex_surface_1);
      glActiveTexture(GL_TEXTURE0);
      glBindTexture(GL_TEXTURE_2D, tex_surface_1);
      glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
      ErrorHandle("glBindTexture");
      //glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, tex_width_, tex_height_, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
      glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, tex_width_, tex_height_);
      ErrorHandle("glTexStorage2D");
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
      ErrorHandle("glTexParameteri");
    }

    YGLDEBUG("resize tex_surface_=%d, tex_surface_1=%d\n", tex_surface_, tex_surface_1);

  }

  GLuint createProgram(int count, const GLchar** prg_strs) {
    GLuint result = glCreateShader(GL_COMPUTE_SHADER);
    glShaderSource(result, count, prg_strs, NULL);
    glCompileShader(result);
    GLint status;
    glGetShaderiv(result, GL_COMPILE_STATUS, &status);
    if (status == GL_FALSE) {
      GLint length;
      glGetShaderiv(result, GL_INFO_LOG_LENGTH, &length);
      GLchar *info = new GLchar[length];
      glGetShaderInfoLog(result, length, NULL, info);
      YGLDEBUG("[COMPILE] %s\n", info);
      FILE * fp = fopen("tmp.cpp", "w");
      if (fp) {
        for (int i = 0; i < count; i++) {
          fprintf(fp, "%s", prg_strs[i]);
        }
        fclose(fp);
      }
      abort();
      delete[] info;
    }
    GLuint program = glCreateProgram();
    glAttachShader(program, result);
    glLinkProgram(program);
    glDetachShader(program, result);
    glGetProgramiv(program, GL_LINK_STATUS, &status);
    if (status == GL_FALSE) {
      GLint length;
      glGetProgramiv(program, GL_INFO_LOG_LENGTH, &length);
      GLchar *info = new GLchar[length];
      glGetProgramInfoLog(program, length, NULL, info);
      YGLDEBUG("[LINK] %s\n", info);
      FILE * fp = fopen("tmp.cpp", "w");
      if (fp) {
        for (int i = 0; i < count; i++) {
          fprintf(fp, "%s", prg_strs[i]);
        }
        fclose(fp);
      }
      YabThreadUSleep(1000000);
      abort();
      delete[] info;
    }
    return program;
  }

  //----------------------------------------------- 
  void init(int width, int height) {

    resize(width, height);
    if (ssbo_vram_ != 0) return; // always inisialized!

    glGenBuffers(1, &ssbo_vram_);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, ssbo_vram_);
    glBufferData(GL_SHADER_STORAGE_BUFFER, 0x80000, (void*)Vdp2RamRender, GL_DYNAMIC_DRAW);

    glGenBuffers(1, &ssbo_paraA_);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, ssbo_paraA_);
    glBufferData(GL_SHADER_STORAGE_BUFFER, struct_size_ * 2, NULL, GL_DYNAMIC_DRAW);

    glGenBuffers(1, &scene_uniform);
    glBindBuffer(GL_UNIFORM_BUFFER, scene_uniform);
    glBufferData(GL_UNIFORM_BUFFER, sizeof(RBGUniform), &uniform, GL_STATIC_DRAW);
    glBindBuffer(GL_UNIFORM_BUFFER, 0);

    glGenBuffers(1, &ssbo_window_);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, ssbo_window_);
    glBufferData(GL_SHADER_STORAGE_BUFFER, sizeof(vdp2WindowInfo) * 512, NULL, GL_DYNAMIC_DRAW);

    {
      GLint maxInvocations = 256;
      glGetIntegerv(GL_MAX_COMPUTE_WORK_GROUP_INVOCATIONS, &maxInvocations);
      /* Local workgroup: X = 16, Y = the remainder of maxInvocations (16x8 for 128),
         so the group size is a multiple of four to match quad execution on
         Bifrost. The dispatch size rounds up, so any size stays correct. */
      { int wg = (int)maxInvocations;
        if (wg < 16) wg = 16;
        local_size_x = 16;
        while (local_size_x > wg) local_size_x >>= 1;
        local_size_y = wg / local_size_x;
        if (local_size_y < 1) local_size_y = 1; }
      // Runs once per process; all lazily compiled RBG program variants share the
      // global prg_generate_rbg buffer.
      VkShaderTexts::rbgPrepare(local_size_x, local_size_y);

    }

    //prg_rbg_0_2w_bitmap_8bpp_ = createProgram(sizeof(a_prg_rbg_0_2w_bitmap) / sizeof(char*), (const GLchar**)a_prg_rbg_0_2w_bitmap);
    //prg_rbg_0_2w_p1_4bpp_ = createProgram(sizeof(a_prg_rbg_0_2w_p1_4bpp) / sizeof(char*), (const GLchar**)a_prg_rbg_0_2w_p1_4bpp);
    //prg_rbg_0_2w_p2_4bpp_ = createProgram(sizeof(a_prg_rbg_0_2w_p2_4bpp) / sizeof(char*), (const GLchar**)a_prg_rbg_0_2w_p2_4bpp);
    //prg_rbg_0_2w_p1_8bpp_ = createProgram(sizeof(a_prg_rbg_0_2w_p1_8bpp) / sizeof(char*), (const GLchar**)a_prg_rbg_0_2w_p1_8bpp);
    //prg_rbg_0_2w_p2_8bpp_ = createProgram(sizeof(a_prg_rbg_0_2w_p2_8bpp) / sizeof(char*), (const GLchar**)a_prg_rbg_0_2w_p2_8bpp);

    //prg_rbg_1_2w_bitmap_8bpp_ = createProgram(sizeof(a_prg_rbg_1_2w_bitmap) / sizeof(char*), (const GLchar**)a_prg_rbg_1_2w_bitmap);
    //prg_rbg_1_2w_p1_4bpp_ = createProgram(sizeof(a_prg_rbg_1_2w_p1_4bpp) / sizeof(char*), (const GLchar**)a_prg_rbg_1_2w_p1_4bpp);
    //prg_rbg_1_2w_p2_4bpp_ = createProgram(sizeof(a_prg_rbg_1_2w_p2_4bpp) / sizeof(char*), (const GLchar**)a_prg_rbg_1_2w_p2_4bpp);
    //prg_rbg_1_2w_p1_8bpp_ = createProgram(sizeof(a_prg_rbg_1_2w_p1_8bpp) / sizeof(char*), (const GLchar**)a_prg_rbg_1_2w_p1_8bpp);
    //prg_rbg_1_2w_p2_8bpp_ = createProgram(sizeof(a_prg_rbg_1_2w_p2_8bpp) / sizeof(char*), (const GLchar**)a_prg_rbg_1_2w_p2_8bpp);

    //prg_rbg_2_2w_bitmap_8bpp_ = createProgram(sizeof(a_prg_rbg_2_2w_bitmap) / sizeof(char*), (const GLchar**)a_prg_rbg_2_2w_bitmap);
    //prg_rbg_2_2w_p1_4bpp_ = createProgram(sizeof(a_prg_rbg_2_2w_p1_4bpp) / sizeof(char*), (const GLchar**)a_prg_rbg_2_2w_p1_4bpp);
    //prg_rbg_2_2w_p2_4bpp_ = createProgram(sizeof(a_prg_rbg_2_2w_p2_4bpp) / sizeof(char*), (const GLchar**)a_prg_rbg_2_2w_p2_4bpp);
    //prg_rbg_2_2w_p1_8bpp_ = createProgram(sizeof(a_prg_rbg_2_2w_p1_8bpp) / sizeof(char*), (const GLchar**)a_prg_rbg_2_2w_p1_8bpp);
    //prg_rbg_2_2w_p2_8bpp_ = createProgram( sizeof(a_prg_rbg_2_2w_p2_8bpp)/sizeof(char*) , (const GLchar**)a_prg_rbg_2_2w_p2_8bpp);

    //prg_rbg_3_2w_bitmap_8bpp_ = createProgram(sizeof(a_prg_rbg_3_2w_bitmap) / sizeof(char*), (const GLchar**)a_prg_rbg_3_2w_bitmap);
    //prg_rbg_3_2w_p1_4bpp_ = createProgram(sizeof(a_prg_rbg_3_2w_p1_4bpp) / sizeof(char*), (const GLchar**)a_prg_rbg_3_2w_p1_4bpp);
    //prg_rbg_3_2w_p2_4bpp_ = createProgram(sizeof(a_prg_rbg_3_2w_p2_4bpp) / sizeof(char*), (const GLchar**)a_prg_rbg_3_2w_p2_4bpp);
    //prg_rbg_3_2w_p1_8bpp_ = createProgram(sizeof(a_prg_rbg_3_2w_p1_8bpp) / sizeof(char*), (const GLchar**)a_prg_rbg_3_2w_p1_8bpp);
    //prg_rbg_3_2w_p2_8bpp_ = createProgram(sizeof(a_prg_rbg_3_2w_p2_8bpp) / sizeof(char*), (const GLchar**)a_prg_rbg_3_2w_p2_8bpp);


    //a_prg_rbg_0_2w_bitmap[sizeof(a_prg_rbg_0_2w_bitmap) / sizeof(char*) -1] = prg_generate_rbg_line_end;
    //prg_rbg_0_2w_bitmap_8bpp_line_ = createProgram(sizeof(a_prg_rbg_0_2w_bitmap) / sizeof(char*), (const GLchar**)a_prg_rbg_0_2w_bitmap);

    //a_prg_rbg_0_2w_p1_4bpp[sizeof(a_prg_rbg_0_2w_p1_4bpp) / sizeof(char*) - 1] = prg_generate_rbg_line_end;
    //prg_rbg_0_2w_p1_4bpp_line_ = createProgram(sizeof(a_prg_rbg_0_2w_p1_4bpp) / sizeof(char*), (const GLchar**)a_prg_rbg_0_2w_p1_4bpp);

    //a_prg_rbg_0_2w_p2_4bpp[sizeof(a_prg_rbg_0_2w_p2_4bpp) / sizeof(char*) -1] = prg_generate_rbg_line_end;
    //prg_rbg_0_2w_p2_4bpp_line_ = createProgram(sizeof(a_prg_rbg_0_2w_p2_4bpp) / sizeof(char*), (const GLchar**)a_prg_rbg_0_2w_p2_4bpp);

    //a_prg_rbg_0_2w_p1_8bpp[sizeof(a_prg_rbg_0_2w_p1_8bpp) / sizeof(char*) -1] = prg_generate_rbg_line_end;
    //prg_rbg_0_2w_p1_8bpp_line_ = createProgram(sizeof(a_prg_rbg_0_2w_p1_8bpp) / sizeof(char*), (const GLchar**)a_prg_rbg_0_2w_p1_8bpp);

    //a_prg_rbg_0_2w_p2_8bpp[sizeof(a_prg_rbg_0_2w_p2_8bpp) / sizeof(char*) -1] = prg_generate_rbg_line_end;
    //prg_rbg_0_2w_p2_8bpp_line_ = createProgram(sizeof(a_prg_rbg_0_2w_p2_8bpp) / sizeof(char*), (const GLchar**)a_prg_rbg_0_2w_p2_8bpp);

    //a_prg_rbg_1_2w_bitmap[sizeof(a_prg_rbg_1_2w_bitmap) / sizeof(char*) - 1] = prg_generate_rbg_line_end;
    //prg_rbg_1_2w_bitmap_8bpp_line_ = createProgram(sizeof(a_prg_rbg_1_2w_bitmap) / sizeof(char*), (const GLchar**)a_prg_rbg_1_2w_bitmap);

    //a_prg_rbg_1_2w_p1_4bpp[sizeof(a_prg_rbg_1_2w_p1_4bpp) / sizeof(char*) - 1] = prg_generate_rbg_line_end;
    //prg_rbg_1_2w_p1_4bpp_line_ = createProgram(sizeof(a_prg_rbg_1_2w_p1_4bpp) / sizeof(char*), (const GLchar**)a_prg_rbg_1_2w_p1_4bpp);

    //a_prg_rbg_1_2w_p2_4bpp[sizeof(a_prg_rbg_1_2w_p2_4bpp) / sizeof(char*) - 1] = prg_generate_rbg_line_end;
    //prg_rbg_1_2w_p2_4bpp_line_ = createProgram(sizeof(a_prg_rbg_1_2w_p2_4bpp) / sizeof(char*), (const GLchar**)a_prg_rbg_1_2w_p2_4bpp);

    //a_prg_rbg_1_2w_p1_8bpp[sizeof(a_prg_rbg_1_2w_p1_8bpp) / sizeof(char*) - 1] = prg_generate_rbg_line_end;
    //prg_rbg_1_2w_p1_8bpp_line_ = createProgram(sizeof(a_prg_rbg_1_2w_p1_8bpp) / sizeof(char*), (const GLchar**)a_prg_rbg_1_2w_p1_8bpp);

    //a_prg_rbg_1_2w_p2_8bpp[sizeof(a_prg_rbg_1_2w_p2_8bpp) / sizeof(char*) - 1] = prg_generate_rbg_line_end;
    //prg_rbg_1_2w_p2_8bpp_line_ = createProgram(sizeof(a_prg_rbg_1_2w_p2_8bpp) / sizeof(char*), (const GLchar**)a_prg_rbg_1_2w_p2_8bpp);

    //a_prg_rbg_2_2w_bitmap[sizeof(a_prg_rbg_2_2w_bitmap) / sizeof(char*) - 1] = prg_generate_rbg_line_end;
    //prg_rbg_2_2w_bitmap_8bpp_line_ = createProgram(sizeof(a_prg_rbg_2_2w_bitmap) / sizeof(char*), (const GLchar**)a_prg_rbg_2_2w_bitmap);

    //a_prg_rbg_2_2w_p1_4bpp[sizeof(a_prg_rbg_2_2w_p1_4bpp) / sizeof(char*) - 1] = prg_generate_rbg_line_end;
    //prg_rbg_2_2w_p1_4bpp_line_ = createProgram(sizeof(a_prg_rbg_2_2w_p1_4bpp) / sizeof(char*), (const GLchar**)a_prg_rbg_2_2w_p1_4bpp);

    //a_prg_rbg_2_2w_p2_4bpp[sizeof(a_prg_rbg_2_2w_p2_4bpp) / sizeof(char*) - 1] = prg_generate_rbg_line_end;
    //prg_rbg_2_2w_p2_4bpp_line_ = createProgram(sizeof(a_prg_rbg_2_2w_p2_4bpp) / sizeof(char*), (const GLchar**)a_prg_rbg_2_2w_p2_4bpp);

    //a_prg_rbg_2_2w_p1_8bpp[sizeof(a_prg_rbg_2_2w_p1_8bpp) / sizeof(char*) - 1] = prg_generate_rbg_line_end;
    //prg_rbg_2_2w_p1_8bpp_line_ = createProgram(sizeof(a_prg_rbg_2_2w_p1_8bpp) / sizeof(char*), (const GLchar**)a_prg_rbg_2_2w_p1_8bpp);

    //a_prg_rbg_2_2w_p2_8bpp[sizeof(a_prg_rbg_2_2w_p2_8bpp) / sizeof(char*) - 1] = prg_generate_rbg_line_end;
    //prg_rbg_2_2w_p2_8bpp_line_ = createProgram(sizeof(a_prg_rbg_2_2w_p2_8bpp) / sizeof(char*), (const GLchar**)a_prg_rbg_2_2w_p2_8bpp);

    //a_prg_rbg_3_2w_bitmap[sizeof(a_prg_rbg_3_2w_bitmap) / sizeof(char*) - 1] = prg_generate_rbg_line_end;
    //prg_rbg_3_2w_bitmap_8bpp_line_ = createProgram(sizeof(a_prg_rbg_3_2w_bitmap) / sizeof(char*), (const GLchar**)a_prg_rbg_3_2w_bitmap);

    //a_prg_rbg_3_2w_p1_4bpp[sizeof(a_prg_rbg_3_2w_p1_4bpp) / sizeof(char*) - 1] = prg_generate_rbg_line_end;
    //prg_rbg_3_2w_p1_4bpp_line_ = createProgram(sizeof(a_prg_rbg_3_2w_p1_4bpp) / sizeof(char*), (const GLchar**)a_prg_rbg_3_2w_p1_4bpp);

    //a_prg_rbg_3_2w_p2_4bpp[sizeof(a_prg_rbg_3_2w_p2_4bpp) / sizeof(char*) - 1] = prg_generate_rbg_line_end;
    //prg_rbg_3_2w_p2_4bpp_line_ = createProgram(sizeof(a_prg_rbg_3_2w_p2_4bpp) / sizeof(char*), (const GLchar**)a_prg_rbg_3_2w_p2_4bpp);

    //a_prg_rbg_3_2w_p1_8bpp[sizeof(a_prg_rbg_3_2w_p1_8bpp) / sizeof(char*) - 1] = prg_generate_rbg_line_end;
    //prg_rbg_3_2w_p1_8bpp_line_ = createProgram(sizeof(a_prg_rbg_3_2w_p1_8bpp) / sizeof(char*), (const GLchar**)a_prg_rbg_3_2w_p1_8bpp);

    //a_prg_rbg_3_2w_p2_8bpp[sizeof(a_prg_rbg_3_2w_p2_8bpp) / sizeof(char*) - 1] = prg_generate_rbg_line_end;
    //prg_rbg_3_2w_p2_8bpp_line_ = createProgram(sizeof(a_prg_rbg_3_2w_p2_8bpp) / sizeof(char*), (const GLchar**)a_prg_rbg_3_2w_p2_8bpp);

  }

  bool ErrorHandle(const char* name)
  {
    return ErrorHandleCode(name, glGetError());
  }

  bool ErrorHandleCode(const char* name, GLenum error_code)
  {
    if (error_code == GL_NO_ERROR) {
      return  true;
    }
    do {
      const char* msg = "";
      switch (error_code) {
      case GL_INVALID_ENUM:      msg = "INVALID_ENUM";      break;
      case GL_INVALID_VALUE:     msg = "INVALID_VALUE";     break;
      case GL_INVALID_OPERATION: msg = "INVALID_OPERATION"; break;
      case GL_OUT_OF_MEMORY:     msg = "OUT_OF_MEMORY";     break;
      case GL_INVALID_FRAMEBUFFER_OPERATION:  msg = "INVALID_FRAMEBUFFER_OPERATION"; break;
      default:  msg = "Unknown"; break;
      }
      YGLDEBUG("GLErrorLayer:ERROR:%04x'%s' %s\n", error_code, msg, name);
      abort();
      error_code = glGetError();
    } while (error_code != GL_NO_ERROR);
    return  false;
  }

  template<typename T>
  T Add(T a, T b) {
    return a + b;
  }


  //#define COMPILE_COLOR_DOT( BASE, COLOR , DOT ) ({ GLuint PRG; BASE[sizeof(BASE)/sizeof(char*) - 2] = COLOR; BASE[sizeof(BASE)/sizeof(char*) - 1] = DOT; PRG=createProgram(sizeof(BASE)/sizeof(char*), (const GLchar**)BASE);}) 

#define COMPILE_COLOR_DOT( BASE, COLOR , DOT )
#define S(A) A, sizeof(A)/sizeof(char*)

  GLuint compile_color_dot(const char * base[], int size, const char * color, const char * dot) {
    base[size - 2] = color;
    base[size - 1] = dot;
    return createProgram(size, (const GLchar**)base);
  }

  //-----------------------------------------------
  void update(RBGDrawInfo * rbg) {
    GLuint error;

    int work_groups_x = 1 + (tex_width_ - 1) / local_size_x;
    int work_groups_y = 1 + (tex_height_ - 1) / local_size_y;

    error = glGetError();
    // Line color insersion
    if (rbg->info.LineColorBase != 0 && VDP2_CC_NONE != (rbg->info.blendmode & 0x03)) {
      if (fixVdp2Regs->RPMD == 0 || (fixVdp2Regs->RPMD == 3 && (fixVdp2Regs->WCTLD & 0xA) == 0)) {
        if (rbg->info.isbitmap) {
          if (prg_rbg_0_2w_bitmap_8bpp_line_ == 0) {
            prg_rbg_0_2w_bitmap_8bpp_line_ = compile_color_dot(
              S(a_prg_rbg_0_2w_bitmap),
              prg_rbg_getcolor_8bpp,
              prg_generate_rbg_line_end);
          }
          glUseProgram(prg_rbg_0_2w_bitmap_8bpp_line_);
        }
        else {
          if (rbg->info.patterndatasize == 1) {
            switch (rbg->info.colornumber) {
            case 0: { // Decathalete ToDo: Line Color Bug
              if (prg_rbg_0_2w_p1_4bpp_line_ == 0) {
                prg_rbg_0_2w_p1_4bpp_line_ = compile_color_dot(
                  S(a_prg_rbg_0_2w_p1_4bpp),
                  prg_rbg_getcolor_4bpp,
                  prg_generate_rbg_line_end);
              }
              glUseProgram(prg_rbg_0_2w_p1_4bpp_line_);
              break;
            }
            case 1: { // Sakatuku 2 Ground, GUNDAM Side Story 2, SonicR ToDo: 2Player
              if (prg_rbg_0_2w_p1_8bpp_line_ == 0) {
                prg_rbg_0_2w_p1_8bpp_line_ = compile_color_dot(
                  S(a_prg_rbg_0_2w_p1_8bpp),
                  prg_rbg_getcolor_8bpp,
                  prg_generate_rbg_line_end);
              }
              glUseProgram(prg_rbg_0_2w_p1_8bpp_line_);
              break;
            }
            case 2: {
              if (prg_rbg_0_2w_p1_16bpp_p_line_ == 0) {
                prg_rbg_0_2w_p1_16bpp_p_line_ = compile_color_dot(
                  S(a_prg_rbg_0_2w_p1_4bpp),
                  prg_rbg_getcolor_16bpp_palette,
                  prg_generate_rbg_line_end);
              }
              glUseProgram(prg_rbg_0_2w_p1_16bpp_p_line_);
              break;
            }
            case 3: {
              if (prg_rbg_0_2w_p1_16bpp_line_ == 0) {
                prg_rbg_0_2w_p1_16bpp_line_ = compile_color_dot(
                  S(a_prg_rbg_0_2w_p1_4bpp),
                  prg_rbg_getcolor_16bpp_rbg,
                  prg_generate_rbg_line_end);
              }
              glUseProgram(prg_rbg_0_2w_p1_16bpp_line_);
              break;
            }
            case 4: {
              if (prg_rbg_0_2w_p1_32bpp_line_ == 0) {
                prg_rbg_0_2w_p1_32bpp_line_ = compile_color_dot(
                  S(a_prg_rbg_0_2w_p1_4bpp),
                  prg_rbg_getcolor_32bpp_rbg,
                  prg_generate_rbg_line_end);
              }
              glUseProgram(prg_rbg_0_2w_p1_32bpp_line_);
              break;
            }
            }
          }
          else {
            switch (rbg->info.colornumber) {
            case 0: {
              if (prg_rbg_0_2w_p2_4bpp_line_ == 0) {
                prg_rbg_0_2w_p2_4bpp_line_ = compile_color_dot(
                  S(a_prg_rbg_0_2w_p2_4bpp),
                  prg_rbg_getcolor_4bpp,
                  prg_generate_rbg_line_end);
              }
              glUseProgram(prg_rbg_0_2w_p2_4bpp_line_);
              break;
            }
            case 1: { // Thunder Force V
              if (prg_rbg_0_2w_p2_8bpp_line_ == 0) {
                prg_rbg_0_2w_p2_8bpp_line_ = compile_color_dot(
                  S(a_prg_rbg_0_2w_p2_8bpp),
                  prg_rbg_getcolor_8bpp,
                  prg_generate_rbg_line_end);
              }
              glUseProgram(prg_rbg_0_2w_p2_8bpp_line_);
              break;
            }
            case 2: {
              if (prg_rbg_0_2w_p2_16bpp_p_line_ == 0) {
                prg_rbg_0_2w_p2_16bpp_p_line_ = compile_color_dot(
                  S(a_prg_rbg_0_2w_p2_4bpp),
                  prg_rbg_getcolor_16bpp_palette,
                  prg_generate_rbg_line_end);
              }
              glUseProgram(prg_rbg_0_2w_p2_16bpp_p_line_);
              break;
            }
            case 3: {
              if (prg_rbg_0_2w_p2_16bpp_line_ == 0) {
                prg_rbg_0_2w_p2_16bpp_line_ = compile_color_dot(
                  S(a_prg_rbg_0_2w_p2_4bpp),
                  prg_rbg_getcolor_16bpp_rbg,
                  prg_generate_rbg_line_end);
              }
              glUseProgram(prg_rbg_0_2w_p2_16bpp_line_);
              break;
            }
            case 4: {
              if (prg_rbg_0_2w_p2_32bpp_line_ == 0) {
                prg_rbg_0_2w_p2_32bpp_line_ = compile_color_dot(
                  S(a_prg_rbg_0_2w_p2_4bpp),
                  prg_rbg_getcolor_32bpp_rbg,
                  prg_generate_rbg_line_end);
              }
              glUseProgram(prg_rbg_0_2w_p2_32bpp_line_);
              break;
            }
            }
          }
        }
      }
      else if (fixVdp2Regs->RPMD == 1) {
        if (rbg->info.isbitmap) {
          if (prg_rbg_1_2w_bitmap_8bpp_line_ == 0) {
            prg_rbg_1_2w_bitmap_8bpp_line_ = compile_color_dot(
              S(a_prg_rbg_1_2w_bitmap),
              prg_rbg_getcolor_8bpp,
              prg_generate_rbg_line_end);
          }
          glUseProgram(prg_rbg_1_2w_bitmap_8bpp_line_);
        }
        else {
          if (rbg->info.patterndatasize == 1) {
            switch (rbg->info.colornumber) {
            case 0: {
              if (prg_rbg_1_2w_p1_4bpp_line_ == 0) {
                prg_rbg_1_2w_p1_4bpp_line_ = compile_color_dot(
                  S(a_prg_rbg_1_2w_p1_4bpp),
                  prg_rbg_getcolor_4bpp,
                  prg_generate_rbg_line_end);
              }
              glUseProgram(prg_rbg_1_2w_p1_4bpp_line_);
              break;
            }
            case 1: {
              if (prg_rbg_1_2w_p1_8bpp_line_ == 0) {
                prg_rbg_1_2w_p1_8bpp_line_ = compile_color_dot(
                  S(a_prg_rbg_1_2w_p1_8bpp),
                  prg_rbg_getcolor_8bpp,
                  prg_generate_rbg_line_end);
              }
              glUseProgram(prg_rbg_1_2w_p1_8bpp_line_);
              break;
            }
            case 2: {
              if (prg_rbg_1_2w_p1_16bpp_p_line_ == 0) {
                prg_rbg_1_2w_p1_16bpp_p_line_ = compile_color_dot(
                  S(a_prg_rbg_1_2w_p1_4bpp),
                  prg_rbg_getcolor_16bpp_palette,
                  prg_generate_rbg_line_end);
              }
              glUseProgram(prg_rbg_1_2w_p1_16bpp_p_line_);
              break;
            }
            case 3: {
              if (prg_rbg_1_2w_p1_16bpp_line_ == 0) {
                prg_rbg_1_2w_p1_16bpp_line_ = compile_color_dot(
                  S(a_prg_rbg_1_2w_p1_4bpp),
                  prg_rbg_getcolor_16bpp_rbg,
                  prg_generate_rbg_line_end);
              }
              glUseProgram(prg_rbg_1_2w_p1_16bpp_line_);
              break;
            }
            case 4: {
              if (prg_rbg_1_2w_p1_32bpp_line_ == 0) {
                prg_rbg_1_2w_p1_32bpp_line_ = compile_color_dot(
                  S(a_prg_rbg_0_2w_p1_4bpp),
                  prg_rbg_getcolor_32bpp_rbg,
                  prg_generate_rbg_line_end);
              }
              glUseProgram(prg_rbg_1_2w_p1_32bpp_line_);
              break;
            }
            }
          }
          else {
            switch (rbg->info.colornumber) {
            case 0: {
              if (prg_rbg_1_2w_p2_4bpp_line_ == 0) {
                prg_rbg_1_2w_p2_4bpp_line_ = compile_color_dot(
                  S(a_prg_rbg_1_2w_p2_4bpp),
                  prg_rbg_getcolor_4bpp,
                  prg_generate_rbg_line_end);
              }
              glUseProgram(prg_rbg_1_2w_p2_4bpp_line_);
              break;
            }
            case 1: {
              if (prg_rbg_1_2w_p2_8bpp_line_ == 0) {
                prg_rbg_1_2w_p2_8bpp_line_ = compile_color_dot(
                  S(a_prg_rbg_1_2w_p2_8bpp),
                  prg_rbg_getcolor_8bpp,
                  prg_generate_rbg_line_end);
              }
              glUseProgram(prg_rbg_1_2w_p2_8bpp_line_);
              break;
            }
            case 2: {
              if (prg_rbg_1_2w_p2_16bpp_p_line_ == 0) {
                prg_rbg_1_2w_p2_16bpp_p_line_ = compile_color_dot(
                  S(a_prg_rbg_1_2w_p2_4bpp),
                  prg_rbg_getcolor_16bpp_palette,
                  prg_generate_rbg_line_end);
              }
              glUseProgram(prg_rbg_1_2w_p2_16bpp_p_line_);
              break;
            }
            case 3: {
              if (prg_rbg_1_2w_p2_16bpp_line_ == 0) {
                prg_rbg_1_2w_p2_16bpp_line_ = compile_color_dot(
                  S(a_prg_rbg_1_2w_p2_4bpp),
                  prg_rbg_getcolor_16bpp_rbg,
                  prg_generate_rbg_line_end);
              }
              glUseProgram(prg_rbg_1_2w_p2_16bpp_line_);
              break;
            }
            case 4: {
              if (prg_rbg_1_2w_p2_32bpp_line_ == 0) {
                prg_rbg_1_2w_p2_32bpp_line_ = compile_color_dot(
                  S(a_prg_rbg_1_2w_p2_4bpp),
                  prg_rbg_getcolor_32bpp_rbg,
                  prg_generate_rbg_line_end);
              }
              glUseProgram(prg_rbg_1_2w_p2_32bpp_line_);
              break;
            }
            }
          }
        }
      }
      else if (fixVdp2Regs->RPMD == 2) {
        if (rbg->info.isbitmap) {
          if (prg_rbg_2_2w_bitmap_8bpp_line_ == 0) {
            prg_rbg_2_2w_bitmap_8bpp_line_ = compile_color_dot(
              S(a_prg_rbg_2_2w_bitmap),
              prg_rbg_getcolor_8bpp,
              prg_generate_rbg_line_end);
          }
          glUseProgram(prg_rbg_2_2w_bitmap_8bpp_line_);
        }
        else {
          if (rbg->info.patterndatasize == 1) {
            switch (rbg->info.colornumber) {
            case 0: {
              if (prg_rbg_2_2w_p1_4bpp_line_ == 0) {
                prg_rbg_2_2w_p1_4bpp_line_ = compile_color_dot(
                  S(a_prg_rbg_2_2w_p1_4bpp),
                  prg_rbg_getcolor_4bpp,
                  prg_generate_rbg_line_end);
              }
              glUseProgram(prg_rbg_2_2w_p1_4bpp_line_);
              break;
            }
            case 1: { // Panzer Dragoon 1
              if (prg_rbg_2_2w_p1_8bpp_line_ == 0) {
                prg_rbg_2_2w_p1_8bpp_line_ = compile_color_dot(
                  S(a_prg_rbg_2_2w_p1_8bpp),
                  prg_rbg_getcolor_8bpp,
                  prg_generate_rbg_line_end);
              }
              glUseProgram(prg_rbg_2_2w_p1_8bpp_line_);
              break;
            }
            case 2: {
              if (prg_rbg_2_2w_p1_16bpp_p_line_ == 0) {
                prg_rbg_2_2w_p1_16bpp_p_line_ = compile_color_dot(
                  S(a_prg_rbg_2_2w_p1_4bpp),
                  prg_rbg_getcolor_16bpp_palette,
                  prg_generate_rbg_line_end);
              }
              glUseProgram(prg_rbg_2_2w_p1_16bpp_p_line_);
              break;
            }
            case 3: {
              if (prg_rbg_2_2w_p1_16bpp_line_ == 0) {
                prg_rbg_2_2w_p1_16bpp_line_ = compile_color_dot(
                  S(a_prg_rbg_2_2w_p1_4bpp),
                  prg_rbg_getcolor_16bpp_rbg,
                  prg_generate_rbg_line_end);
              }
              glUseProgram(prg_rbg_2_2w_p1_16bpp_line_);
              break;
            }
            case 4: {
              if (prg_rbg_2_2w_p1_32bpp_line_ == 0) {
                prg_rbg_2_2w_p1_32bpp_line_ = compile_color_dot(
                  S(a_prg_rbg_2_2w_p1_4bpp),
                  prg_rbg_getcolor_32bpp_rbg,
                  prg_generate_rbg_line_end);
              }
              glUseProgram(prg_rbg_2_2w_p1_32bpp_line_);
              break;
            }
            }
          }
          else {
            switch (rbg->info.colornumber) {
            case 0: {
              if (prg_rbg_2_2w_p2_4bpp_line_ == 0) {
                prg_rbg_2_2w_p2_4bpp_line_ = compile_color_dot(
                  S(a_prg_rbg_2_2w_p2_4bpp),
                  prg_rbg_getcolor_4bpp,
                  prg_generate_rbg_line_end);
              }
              glUseProgram(prg_rbg_2_2w_p2_4bpp_line_);
              break;
            }
            case 1: {
              if (prg_rbg_2_2w_p2_8bpp_line_ == 0) {
                prg_rbg_2_2w_p2_8bpp_line_ = compile_color_dot(
                  S(a_prg_rbg_2_2w_p2_8bpp),
                  prg_rbg_getcolor_8bpp,
                  prg_generate_rbg_line_end);
              }
              glUseProgram(prg_rbg_2_2w_p2_8bpp_line_);
              break;
            }
            case 2: {
              if (prg_rbg_2_2w_p2_16bpp_p_line_ == 0) {
                prg_rbg_2_2w_p2_16bpp_p_line_ = compile_color_dot(
                  S(a_prg_rbg_2_2w_p2_4bpp),
                  prg_rbg_getcolor_16bpp_palette,
                  prg_generate_rbg_line_end);
              }
              glUseProgram(prg_rbg_2_2w_p2_16bpp_p_line_);
              break;
            }
            case 3: {
              if (prg_rbg_2_2w_p2_16bpp_line_ == 0) {
                prg_rbg_2_2w_p2_16bpp_line_ = compile_color_dot(
                  S(a_prg_rbg_2_2w_p2_4bpp),
                  prg_rbg_getcolor_16bpp_rbg,
                  prg_generate_rbg_line_end);
              }
              glUseProgram(prg_rbg_2_2w_p2_16bpp_line_);
              break;
            }
            case 4: {
              if (prg_rbg_2_2w_p2_32bpp_line_ == 0) {
                prg_rbg_2_2w_p2_32bpp_line_ = compile_color_dot(
                  S(a_prg_rbg_2_2w_p2_4bpp),
                  prg_rbg_getcolor_32bpp_rbg,
                  prg_generate_rbg_line_end);
              }
              glUseProgram(prg_rbg_2_2w_p2_32bpp_line_);
              break;
            }
            }
          }
        }
      }
      else if (fixVdp2Regs->RPMD == 3) {

        if (rbg->info.isbitmap) {
          if (prg_rbg_3_2w_bitmap_8bpp_line_ == 0) {
            prg_rbg_3_2w_bitmap_8bpp_line_ = compile_color_dot(
              S(a_prg_rbg_3_2w_bitmap),
              prg_rbg_getcolor_8bpp,
              prg_generate_rbg_line_end);
          }
          glUseProgram(prg_rbg_3_2w_bitmap_8bpp_line_);
        }
        else {
          if (rbg->info.patterndatasize == 1) {
            switch (rbg->info.colornumber) {
            case 0: {
              if (prg_rbg_3_2w_p1_4bpp_line_ == 0) {
                prg_rbg_3_2w_p1_4bpp_line_ = compile_color_dot(
                  S(a_prg_rbg_3_2w_p1_4bpp),
                  prg_rbg_getcolor_4bpp,
                  prg_generate_rbg_line_end);
              }
              glUseProgram(prg_rbg_3_2w_p1_4bpp_line_);
              break;
            }
            case 1: {
              if (prg_rbg_3_2w_p1_8bpp_line_ == 0) {
                prg_rbg_3_2w_p1_8bpp_line_ = compile_color_dot(
                  S(a_prg_rbg_3_2w_p1_8bpp),
                  prg_rbg_getcolor_8bpp,
                  prg_generate_rbg_line_end);
              }
              glUseProgram(prg_rbg_3_2w_p1_8bpp_line_);
              break;
            }
            case 2: {
              if (prg_rbg_3_2w_p1_16bpp_p_line_ == 0) {
                prg_rbg_3_2w_p1_16bpp_p_line_ = compile_color_dot(
                  S(a_prg_rbg_3_2w_p1_4bpp),
                  prg_rbg_getcolor_16bpp_palette,
                  prg_generate_rbg_line_end);
              }
              glUseProgram(prg_rbg_3_2w_p1_16bpp_p_line_);
              break;
            }
            case 3: {
              if (prg_rbg_3_2w_p1_16bpp_line_ == 0) {
                prg_rbg_3_2w_p1_16bpp_line_ = compile_color_dot(
                  S(a_prg_rbg_3_2w_p1_4bpp),
                  prg_rbg_getcolor_16bpp_rbg,
                  prg_generate_rbg_line_end);
              }
              glUseProgram(prg_rbg_3_2w_p1_16bpp_line_);
              break;
            }
            case 4: {
              if (prg_rbg_3_2w_p1_32bpp_line_ == 0) {
                prg_rbg_3_2w_p1_32bpp_line_ = compile_color_dot(
                  S(a_prg_rbg_3_2w_p1_4bpp),
                  prg_rbg_getcolor_32bpp_rbg,
                  prg_generate_rbg_line_end);
              }
              glUseProgram(prg_rbg_3_2w_p1_32bpp_line_);
              break;
            }
            }
          }
          else {
            switch (rbg->info.colornumber) {
            case 0: {
              if (prg_rbg_3_2w_p2_4bpp_line_ == 0) {
                prg_rbg_3_2w_p2_4bpp_line_ = compile_color_dot(
                  S(a_prg_rbg_3_2w_p2_4bpp),
                  prg_rbg_getcolor_4bpp,
                  prg_generate_rbg_line_end);
              }
              glUseProgram(prg_rbg_3_2w_p2_4bpp_line_);
              break;
            }
            case 1: {
              if (prg_rbg_3_2w_p2_8bpp_line_ == 0) {
                prg_rbg_3_2w_p2_8bpp_line_ = compile_color_dot(
                  S(a_prg_rbg_3_2w_p2_8bpp),
                  prg_rbg_getcolor_8bpp,
                  prg_generate_rbg_line_end);
              }
              glUseProgram(prg_rbg_3_2w_p2_8bpp_line_);
              break;
            }
            case 2: {
              if (prg_rbg_3_2w_p2_16bpp_p_line_ == 0) {
                prg_rbg_3_2w_p2_16bpp_p_line_ = compile_color_dot(
                  S(a_prg_rbg_3_2w_p2_4bpp),
                  prg_rbg_getcolor_16bpp_palette,
                  prg_generate_rbg_line_end);
              }
              glUseProgram(prg_rbg_3_2w_p2_16bpp_p_line_);
              break;
            }
            case 3: {
              if (prg_rbg_3_2w_p2_16bpp_line_ == 0) {
                prg_rbg_3_2w_p2_16bpp_line_ = compile_color_dot(
                  S(a_prg_rbg_3_2w_p2_4bpp),
                  prg_rbg_getcolor_16bpp_rbg,
                  prg_generate_rbg_line_end);
              }
              glUseProgram(prg_rbg_3_2w_p2_16bpp_line_);
              break;
            }
            case 4: {
              if (prg_rbg_3_2w_p2_32bpp_line_ == 0) {
                prg_rbg_3_2w_p2_32bpp_line_ = compile_color_dot(
                  S(a_prg_rbg_3_2w_p2_4bpp),
                  prg_rbg_getcolor_32bpp_rbg,
                  prg_generate_rbg_line_end);
              }
              glUseProgram(prg_rbg_3_2w_p2_32bpp_line_);
              break;
            }
            }
          }
        }
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, ssbo_window_);
        glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, sizeof(vdp2WindowInfo)*(int(rbg->vres / rbg->rotate_mval_v) << rbg->info.hres_shift), (void*)rbg->info.pWinInfo);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 4, ssbo_window_);
      }

    }

    // no line color insersion
    else {
      if (rbg->rgb_type == 0 && (fixVdp2Regs->RPMD == 0 || (fixVdp2Regs->RPMD == 3 && (fixVdp2Regs->WCTLD & 0xA) == 0))) {
        if (rbg->info.isbitmap) {
          switch (rbg->info.colornumber) {
          case 0: {
            if (prg_rbg_0_2w_bitmap_4bpp_ == 0) {
              prg_rbg_0_2w_bitmap_4bpp_ = compile_color_dot(
                S(a_prg_rbg_0_2w_bitmap),
                prg_rbg_getcolor_4bpp,
                prg_generate_rbg_end);
            }
            glUseProgram(prg_rbg_0_2w_bitmap_4bpp_);
            break;
          }
          case 1: { // SF3S1( Initial )
            if (prg_rbg_0_2w_bitmap_8bpp_ == 0) {
              prg_rbg_0_2w_bitmap_8bpp_ = compile_color_dot(
                S(a_prg_rbg_0_2w_bitmap),
                prg_rbg_getcolor_8bpp,
                prg_generate_rbg_end);
            }
            glUseProgram(prg_rbg_0_2w_bitmap_8bpp_);
            break;
          }
          case 2: {
            if (prg_rbg_0_2w_bitmap_16bpp_p_ == 0) {
              prg_rbg_0_2w_bitmap_16bpp_p_ = compile_color_dot(
                S(a_prg_rbg_0_2w_bitmap),
                prg_rbg_getcolor_16bpp_palette,
                prg_generate_rbg_end);
            }
            glUseProgram(prg_rbg_0_2w_bitmap_16bpp_p_);
            break;
          }
          case 3: { // NHL 97 Title, GRANDIA Title
            if (prg_rbg_0_2w_bitmap_16bpp_ == 0) {
              prg_rbg_0_2w_bitmap_16bpp_ = compile_color_dot(
                S(a_prg_rbg_0_2w_bitmap),
                prg_rbg_getcolor_16bpp_rbg,
                prg_generate_rbg_end);
            }
            glUseProgram(prg_rbg_0_2w_bitmap_16bpp_);
            break;
          }
          case 4: {
            if (prg_rbg_0_2w_bitmap_32bpp_ == 0) {
              prg_rbg_0_2w_bitmap_32bpp_ = compile_color_dot(
                S(a_prg_rbg_0_2w_bitmap),
                prg_rbg_getcolor_32bpp_rbg,
                prg_generate_rbg_end);
            }
            glUseProgram(prg_rbg_0_2w_bitmap_32bpp_);
            break;
          }
          }
        }
        else {
          if (rbg->info.patterndatasize == 1) {
            switch (rbg->info.colornumber) {
            case 0: { // Dead or Alive, Rediant Silver Gun, Diehard
              if (prg_rbg_0_2w_p1_4bpp_ == 0) {
                prg_rbg_0_2w_p1_4bpp_ = compile_color_dot(
                  S(a_prg_rbg_0_2w_p1_4bpp),
                  prg_rbg_getcolor_4bpp,
                  prg_generate_rbg_end);
              }
              glUseProgram(prg_rbg_0_2w_p1_4bpp_);
              break;
            }
            case 1: { // Sakatuku 2 ( Initial Setting ), Virtua Fighter 2, Virtual-on
              if (prg_rbg_0_2w_p1_8bpp_ == 0) {
                prg_rbg_0_2w_p1_8bpp_ = compile_color_dot(
                  S(a_prg_rbg_0_2w_p1_8bpp),
                  prg_rbg_getcolor_8bpp,
                  prg_generate_rbg_end);
              }
              glUseProgram(prg_rbg_0_2w_p1_8bpp_);
              break;
            }
            case 2: {
              if (prg_rbg_0_2w_p1_16bpp_p_ == 0) {
                prg_rbg_0_2w_p1_16bpp_p_ = compile_color_dot(
                  S(a_prg_rbg_0_2w_p1_4bpp),
                  prg_rbg_getcolor_16bpp_palette,
                  prg_generate_rbg_end);
              }
              glUseProgram(prg_rbg_0_2w_p1_16bpp_p_);
              break;
            }
            case 3: {
              if (prg_rbg_0_2w_p1_16bpp_ == 0) {
                prg_rbg_0_2w_p1_16bpp_ = compile_color_dot(
                  S(a_prg_rbg_0_2w_p1_4bpp),
                  prg_rbg_getcolor_16bpp_rbg,
                  prg_generate_rbg_end);
              }
              glUseProgram(prg_rbg_0_2w_p1_16bpp_);
              break;
            }
            case 4: {
              if (prg_rbg_0_2w_p1_32bpp_ == 0) {
                prg_rbg_0_2w_p1_32bpp_ = compile_color_dot(
                  S(a_prg_rbg_0_2w_p1_4bpp),
                  prg_rbg_getcolor_32bpp_rbg,
                  prg_generate_rbg_end);
              }
              glUseProgram(prg_rbg_0_2w_p1_32bpp_);
              break;
            }
            }
          }
          else {
            switch (rbg->info.colornumber) {
            case 0: {
              if (prg_rbg_0_2w_p2_4bpp_ == 0) {
                prg_rbg_0_2w_p2_4bpp_ = compile_color_dot(
                  S(a_prg_rbg_0_2w_p2_4bpp),
                  prg_rbg_getcolor_4bpp,
                  prg_generate_rbg_end);
              }
              glUseProgram(prg_rbg_0_2w_p2_4bpp_);
              break;
            }
            case 1: { // NHL97(In Game), BIOS 
              if (prg_rbg_0_2w_p2_8bpp_ == 0) {
                prg_rbg_0_2w_p2_8bpp_ = compile_color_dot(
                  S(a_prg_rbg_0_2w_p2_8bpp),
                  prg_rbg_getcolor_8bpp,
                  prg_generate_rbg_end);
              }
              glUseProgram(prg_rbg_0_2w_p2_8bpp_);
              break;
            }
            case 2: {
              if (prg_rbg_0_2w_p2_16bpp_p_ == 0) {
                prg_rbg_0_2w_p2_16bpp_p_ = compile_color_dot(
                  S(a_prg_rbg_0_2w_p2_4bpp),
                  prg_rbg_getcolor_16bpp_palette,
                  prg_generate_rbg_end);
              }
              glUseProgram(prg_rbg_0_2w_p2_16bpp_p_);
              break;
            }
            case 3: {
              if (prg_rbg_0_2w_p2_16bpp_ == 0) {
                prg_rbg_0_2w_p2_16bpp_ = compile_color_dot(
                  S(a_prg_rbg_0_2w_p2_4bpp),
                  prg_rbg_getcolor_16bpp_rbg,
                  prg_generate_rbg_end);
              }
              glUseProgram(prg_rbg_0_2w_p2_16bpp_);
              break;
            }
            case 4: {
              if (prg_rbg_0_2w_p2_32bpp_ == 0) {
                prg_rbg_0_2w_p2_32bpp_ = compile_color_dot(
                  S(a_prg_rbg_0_2w_p2_4bpp),
                  prg_rbg_getcolor_32bpp_rbg,
                  prg_generate_rbg_end);
              }
              glUseProgram(prg_rbg_0_2w_p2_32bpp_);
              break;
            }
            }
          }
        }
      }
      else if ((fixVdp2Regs->RPMD == 1 && rbg->rgb_type == 0) || rbg->rgb_type == 0x04) {
        if (rbg->info.isbitmap) {
          switch (rbg->info.colornumber) {
          case 0: {
            if (prg_rbg_1_2w_bitmap_4bpp_ == 0) {
              prg_rbg_1_2w_bitmap_4bpp_ = compile_color_dot(
                S(a_prg_rbg_1_2w_bitmap),
                prg_rbg_getcolor_4bpp,
                prg_generate_rbg_end);
            }
            glUseProgram(prg_rbg_1_2w_bitmap_4bpp_);
            break;
          }
          case 1: {
            if (prg_rbg_1_2w_bitmap_8bpp_ == 0) {
              prg_rbg_1_2w_bitmap_8bpp_ = compile_color_dot(
                S(a_prg_rbg_1_2w_bitmap),
                prg_rbg_getcolor_8bpp,
                prg_generate_rbg_end);
            }
            glUseProgram(prg_rbg_1_2w_bitmap_8bpp_);
            break;
          }
          case 2: {
            if (prg_rbg_1_2w_bitmap_16bpp_p_ == 0) {
              prg_rbg_1_2w_bitmap_16bpp_p_ = compile_color_dot(
                S(a_prg_rbg_1_2w_bitmap),
                prg_rbg_getcolor_16bpp_palette,
                prg_generate_rbg_end);
            }
            glUseProgram(prg_rbg_1_2w_bitmap_16bpp_p_);
            break;
          }
          case 3: {
            if (prg_rbg_1_2w_bitmap_16bpp_ == 0) {
              prg_rbg_1_2w_bitmap_16bpp_ = compile_color_dot(
                S(a_prg_rbg_1_2w_bitmap),
                prg_rbg_getcolor_16bpp_rbg,
                prg_generate_rbg_end);
            }
            glUseProgram(prg_rbg_1_2w_bitmap_16bpp_);
            break;
          }
          case 4: {
            if (prg_rbg_1_2w_bitmap_32bpp_ == 0) {
              prg_rbg_1_2w_bitmap_32bpp_ = compile_color_dot(
                S(a_prg_rbg_1_2w_bitmap),
                prg_rbg_getcolor_32bpp_rbg,
                prg_generate_rbg_end);
            }
            glUseProgram(prg_rbg_1_2w_bitmap_32bpp_);
            break;
          }
          }
        }
        else {
          if (rbg->info.patterndatasize == 1) {
            switch (rbg->info.colornumber) {
            case 0: {
              if (prg_rbg_1_2w_p1_4bpp_ == 0) {
                prg_rbg_1_2w_p1_4bpp_ = compile_color_dot(
                  S(a_prg_rbg_1_2w_p1_4bpp),
                  prg_rbg_getcolor_4bpp,
                  prg_generate_rbg_end);
              }
              glUseProgram(prg_rbg_1_2w_p1_4bpp_);
              break;
            }
            case 1: {
              if (prg_rbg_1_2w_p1_8bpp_ == 0) {
                prg_rbg_1_2w_p1_8bpp_ = compile_color_dot(
                  S(a_prg_rbg_1_2w_p1_8bpp),
                  prg_rbg_getcolor_8bpp,
                  prg_generate_rbg_end);
              }
              glUseProgram(prg_rbg_1_2w_p1_8bpp_);
              break;
            }
            case 2: {
              if (prg_rbg_1_2w_p1_16bpp_p_ == 0) {
                prg_rbg_1_2w_p1_16bpp_p_ = compile_color_dot(
                  S(a_prg_rbg_1_2w_p1_4bpp),
                  prg_rbg_getcolor_16bpp_palette,
                  prg_generate_rbg_end);
              }
              glUseProgram(prg_rbg_1_2w_p1_16bpp_p_);
              break;
            }
            case 3: {
              if (prg_rbg_1_2w_p1_16bpp_ == 0) {
                prg_rbg_1_2w_p1_16bpp_ = compile_color_dot(
                  S(a_prg_rbg_1_2w_p1_4bpp),
                  prg_rbg_getcolor_16bpp_rbg,
                  prg_generate_rbg_end);
              }
              glUseProgram(prg_rbg_1_2w_p1_16bpp_);
              break;
            }
            case 4: {
              if (prg_rbg_1_2w_p1_32bpp_ == 0) {
                prg_rbg_1_2w_p1_32bpp_ = compile_color_dot(
                  S(a_prg_rbg_0_2w_p1_4bpp),
                  prg_rbg_getcolor_32bpp_rbg,
                  prg_generate_rbg_end);
              }
              glUseProgram(prg_rbg_1_2w_p1_32bpp_);
              break;
            }
            }
          }
          else {
            switch (rbg->info.colornumber) {
            case 0: {
              if (prg_rbg_1_2w_p2_4bpp_ == 0) {
                prg_rbg_1_2w_p2_4bpp_ = compile_color_dot(
                  S(a_prg_rbg_1_2w_p2_4bpp),
                  prg_rbg_getcolor_4bpp,
                  prg_generate_rbg_end);
              }
              glUseProgram(prg_rbg_1_2w_p2_4bpp_);
              break;
            }
            case 1: {
              if (prg_rbg_1_2w_p2_8bpp_ == 0) {
                prg_rbg_1_2w_p2_8bpp_ = compile_color_dot(
                  S(a_prg_rbg_1_2w_p2_8bpp),
                  prg_rbg_getcolor_8bpp,
                  prg_generate_rbg_end);
              }
              glUseProgram(prg_rbg_1_2w_p2_8bpp_);
              break;
            }
            case 2: {
              if (prg_rbg_1_2w_p2_16bpp_p_ == 0) {
                prg_rbg_1_2w_p2_16bpp_p_ = compile_color_dot(
                  S(a_prg_rbg_1_2w_p2_4bpp),
                  prg_rbg_getcolor_16bpp_palette,
                  prg_generate_rbg_end);
              }
              glUseProgram(prg_rbg_1_2w_p2_16bpp_p_);
              break;
            }
            case 3: {
              if (prg_rbg_1_2w_p2_16bpp_ == 0) {
                prg_rbg_1_2w_p2_16bpp_ = compile_color_dot(
                  S(a_prg_rbg_1_2w_p2_4bpp),
                  prg_rbg_getcolor_16bpp_rbg,
                  prg_generate_rbg_end);
              }
              glUseProgram(prg_rbg_1_2w_p2_16bpp_);
              break;
            }
            case 4: {
              if (prg_rbg_1_2w_p2_32bpp_ == 0) {
                prg_rbg_1_2w_p2_32bpp_ = compile_color_dot(
                  S(a_prg_rbg_1_2w_p2_4bpp),
                  prg_rbg_getcolor_32bpp_rbg,
                  prg_generate_rbg_end);
              }
              glUseProgram(prg_rbg_1_2w_p2_32bpp_);
              break;
            }
            }
          }
        }
      }
      else if (fixVdp2Regs->RPMD == 2) {
        if (rbg->info.isbitmap) {
          switch (rbg->info.colornumber) {
          case 0: {
            if (prg_rbg_2_2w_bitmap_4bpp_ == 0) {
              prg_rbg_2_2w_bitmap_4bpp_ = compile_color_dot(
                S(a_prg_rbg_2_2w_bitmap),
                prg_rbg_getcolor_4bpp,
                prg_generate_rbg_end);
            }
            glUseProgram(prg_rbg_2_2w_bitmap_4bpp_);
            break;
          }
          case 1: {
            if (prg_rbg_2_2w_bitmap_8bpp_ == 0) {
              prg_rbg_2_2w_bitmap_8bpp_ = compile_color_dot(
                S(a_prg_rbg_2_2w_bitmap),
                prg_rbg_getcolor_8bpp,
                prg_generate_rbg_end);
            }
            glUseProgram(prg_rbg_2_2w_bitmap_8bpp_);
            break;
          }
          case 2: {
            if (prg_rbg_2_2w_bitmap_16bpp_p_ == 0) {
              prg_rbg_2_2w_bitmap_16bpp_p_ = compile_color_dot(
                S(a_prg_rbg_2_2w_bitmap),
                prg_rbg_getcolor_16bpp_palette,
                prg_generate_rbg_end);
            }
            glUseProgram(prg_rbg_2_2w_bitmap_16bpp_p_);
            break;
          }
          case 3: {
            if (prg_rbg_2_2w_bitmap_16bpp_ == 0) {
              prg_rbg_2_2w_bitmap_16bpp_ = compile_color_dot(
                S(a_prg_rbg_2_2w_bitmap),
                prg_rbg_getcolor_16bpp_rbg,
                prg_generate_rbg_end);
            }
            glUseProgram(prg_rbg_2_2w_bitmap_16bpp_);
            break;
          }
          case 4: {
            if (prg_rbg_2_2w_bitmap_32bpp_ == 0) {
              prg_rbg_2_2w_bitmap_32bpp_ = compile_color_dot(
                S(a_prg_rbg_2_2w_bitmap),
                prg_rbg_getcolor_32bpp_rbg,
                prg_generate_rbg_end);
            }
            glUseProgram(prg_rbg_2_2w_bitmap_32bpp_);
            break;
          }
          }

        }
        else {
          if (rbg->info.patterndatasize == 1) {
            switch (rbg->info.colornumber) {
            case 0: { // BlukSlash
              if (prg_rbg_2_2w_p1_4bpp_ == 0) {
                prg_rbg_2_2w_p1_4bpp_ = compile_color_dot(
                  S(a_prg_rbg_2_2w_p1_4bpp),
                  prg_rbg_getcolor_4bpp,
                  prg_generate_rbg_end);
              }
              glUseProgram(prg_rbg_2_2w_p1_4bpp_);
              break;
            }
            case 1: { // Panzer Dragoon Zwei, Toshiden(Title) ToDo: Sky bug
              if (prg_rbg_2_2w_p1_8bpp_ == 0) {
                prg_rbg_2_2w_p1_8bpp_ = compile_color_dot(
                  S(a_prg_rbg_2_2w_p1_8bpp),
                  prg_rbg_getcolor_8bpp,
                  prg_generate_rbg_end);
              }
              glUseProgram(prg_rbg_2_2w_p1_8bpp_);
              break;
            }
            case 2: {
              if (prg_rbg_2_2w_p1_16bpp_p_ == 0) {
                prg_rbg_2_2w_p1_16bpp_p_ = compile_color_dot(
                  S(a_prg_rbg_2_2w_p1_4bpp),
                  prg_rbg_getcolor_16bpp_palette,
                  prg_generate_rbg_end);
              }
              glUseProgram(prg_rbg_2_2w_p1_16bpp_p_);
              break;
            }
            case 3: {
              if (prg_rbg_2_2w_p1_16bpp_ == 0) {
                prg_rbg_2_2w_p1_16bpp_ = compile_color_dot(
                  S(a_prg_rbg_2_2w_p1_4bpp),
                  prg_rbg_getcolor_16bpp_rbg,
                  prg_generate_rbg_end);
              }
              glUseProgram(prg_rbg_2_2w_p1_16bpp_);
              break;
            }
            case 4: {
              if (prg_rbg_2_2w_p1_32bpp_ == 0) {
                prg_rbg_2_2w_p1_32bpp_ = compile_color_dot(
                  S(a_prg_rbg_2_2w_p1_4bpp),
                  prg_rbg_getcolor_32bpp_rbg,
                  prg_generate_rbg_end);
              }
              glUseProgram(prg_rbg_2_2w_p1_32bpp_);
              break;
            }
            }
          }
          else {
            switch (rbg->info.colornumber) {
            case 0: {
              if (prg_rbg_2_2w_p2_4bpp_ == 0) {
                prg_rbg_2_2w_p2_4bpp_ = compile_color_dot(
                  S(a_prg_rbg_2_2w_p2_4bpp),
                  prg_rbg_getcolor_4bpp,
                  prg_generate_rbg_end);
              }
              glUseProgram(prg_rbg_2_2w_p2_4bpp_);
              break;
            }
            case 1: {
              if (prg_rbg_2_2w_p2_8bpp_ == 0) {
                prg_rbg_2_2w_p2_8bpp_ = compile_color_dot(
                  S(a_prg_rbg_2_2w_p2_8bpp),
                  prg_rbg_getcolor_8bpp,
                  prg_generate_rbg_end);
              }
              glUseProgram(prg_rbg_2_2w_p2_8bpp_);
              break;
            }
            case 2: {
              if (prg_rbg_2_2w_p2_16bpp_p_ == 0) {
                prg_rbg_2_2w_p2_16bpp_p_ = compile_color_dot(
                  S(a_prg_rbg_2_2w_p2_4bpp),
                  prg_rbg_getcolor_16bpp_palette,
                  prg_generate_rbg_end);
              }
              glUseProgram(prg_rbg_2_2w_p2_16bpp_p_);
              break;
            }
            case 3: {
              if (prg_rbg_2_2w_p2_16bpp_ == 0) {
                prg_rbg_2_2w_p2_16bpp_ = compile_color_dot(
                  S(a_prg_rbg_2_2w_p2_4bpp),
                  prg_rbg_getcolor_16bpp_rbg,
                  prg_generate_rbg_end);
              }
              glUseProgram(prg_rbg_2_2w_p2_16bpp_);
              break;
            }
            case 4: {
              if (prg_rbg_2_2w_p2_32bpp_ == 0) {
                prg_rbg_2_2w_p2_32bpp_ = compile_color_dot(
                  S(a_prg_rbg_2_2w_p2_4bpp),
                  prg_rbg_getcolor_32bpp_rbg,
                  prg_generate_rbg_end);
              }
              glUseProgram(prg_rbg_2_2w_p2_32bpp_);
              break;
            }
            }
          }
        }
      }
      else if (fixVdp2Regs->RPMD == 3) {

        if (rbg->info.isbitmap) {
          switch (rbg->info.colornumber) {
          case 0: {
            if (prg_rbg_3_2w_bitmap_4bpp_ == 0) {
              prg_rbg_3_2w_bitmap_4bpp_ = compile_color_dot(
                S(a_prg_rbg_3_2w_bitmap),
                prg_rbg_getcolor_4bpp,
                prg_generate_rbg_end);
            }
            glUseProgram(prg_rbg_3_2w_bitmap_4bpp_);
            break;
          }
          case 1: {
            if (prg_rbg_3_2w_bitmap_8bpp_ == 0) {
              prg_rbg_3_2w_bitmap_8bpp_ = compile_color_dot(
                S(a_prg_rbg_3_2w_bitmap),
                prg_rbg_getcolor_8bpp,
                prg_generate_rbg_end);
            }
            glUseProgram(prg_rbg_3_2w_bitmap_8bpp_);
            break;
          }
          case 2: {
            if (prg_rbg_3_2w_bitmap_16bpp_p_ == 0) {
              prg_rbg_3_2w_bitmap_16bpp_p_ = compile_color_dot(
                S(a_prg_rbg_3_2w_bitmap),
                prg_rbg_getcolor_16bpp_palette,
                prg_generate_rbg_end);
            }
            glUseProgram(prg_rbg_3_2w_bitmap_16bpp_p_);
            break;
          }
          case 3: {
            if (prg_rbg_3_2w_bitmap_16bpp_ == 0) {
              prg_rbg_3_2w_bitmap_16bpp_ = compile_color_dot(
                S(a_prg_rbg_3_2w_bitmap),
                prg_rbg_getcolor_16bpp_rbg,
                prg_generate_rbg_end);
            }
            glUseProgram(prg_rbg_3_2w_bitmap_16bpp_);
            break;
          }
          case 4: {
            if (prg_rbg_3_2w_bitmap_32bpp_ == 0) {
              prg_rbg_3_2w_bitmap_32bpp_ = compile_color_dot(
                S(a_prg_rbg_3_2w_bitmap),
                prg_rbg_getcolor_32bpp_rbg,
                prg_generate_rbg_end);
            }
            glUseProgram(prg_rbg_3_2w_bitmap_32bpp_);
            break;
          }
          }

        }
        else {
          if (rbg->info.patterndatasize == 1) {
            switch (rbg->info.colornumber) {
            case 0: {
              if (prg_rbg_3_2w_p1_4bpp_ == 0) {
                prg_rbg_3_2w_p1_4bpp_ = compile_color_dot(
                  S(a_prg_rbg_3_2w_p1_4bpp),
                  prg_rbg_getcolor_4bpp,
                  prg_generate_rbg_end);
              }
              glUseProgram(prg_rbg_3_2w_p1_4bpp_);
              break;
            }
            case 1: { // Final Fight Revenge, Grandia main
              if (prg_rbg_3_2w_p1_8bpp_ == 0) {
                prg_rbg_3_2w_p1_8bpp_ = compile_color_dot(
                  S(a_prg_rbg_3_2w_p1_8bpp),
                  prg_rbg_getcolor_8bpp,
                  prg_generate_rbg_end);
              }
              glUseProgram(prg_rbg_3_2w_p1_8bpp_);
              break;
            }
            case 2: {
              if (prg_rbg_3_2w_p1_16bpp_p_ == 0) {
                prg_rbg_3_2w_p1_16bpp_p_ = compile_color_dot(
                  S(a_prg_rbg_3_2w_p1_4bpp),
                  prg_rbg_getcolor_16bpp_palette,
                  prg_generate_rbg_end);
              }
              glUseProgram(prg_rbg_3_2w_p1_16bpp_p_);
              break;
            }
            case 3: { // Power Drift
              if (prg_rbg_3_2w_p1_16bpp_ == 0) {
                prg_rbg_3_2w_p1_16bpp_ = compile_color_dot(
                  S(a_prg_rbg_3_2w_p1_4bpp),
                  prg_rbg_getcolor_16bpp_rbg,
                  prg_generate_rbg_end);
              }
              glUseProgram(prg_rbg_3_2w_p1_16bpp_);
              break;
            }
            case 4: {
              if (prg_rbg_3_2w_p1_32bpp_ == 0) {
                prg_rbg_3_2w_p1_32bpp_ = compile_color_dot(
                  S(a_prg_rbg_3_2w_p1_4bpp),
                  prg_rbg_getcolor_32bpp_rbg,
                  prg_generate_rbg_end);
              }
              glUseProgram(prg_rbg_3_2w_p1_32bpp_);
              break;
            }
            }
          }
          else {
            switch (rbg->info.colornumber) {
            case 0: {
              if (prg_rbg_3_2w_p2_4bpp_ == 0) {
                prg_rbg_3_2w_p2_4bpp_ = compile_color_dot(
                  S(a_prg_rbg_3_2w_p2_4bpp),
                  prg_rbg_getcolor_4bpp,
                  prg_generate_rbg_end);
              }
              glUseProgram(prg_rbg_3_2w_p2_4bpp_);
              break;
            }
            case 1: {
              if (prg_rbg_3_2w_p2_8bpp_ == 0) {
                prg_rbg_3_2w_p2_8bpp_ = compile_color_dot(
                  S(a_prg_rbg_3_2w_p2_8bpp),
                  prg_rbg_getcolor_8bpp,
                  prg_generate_rbg_end);
              }
              glUseProgram(prg_rbg_3_2w_p2_8bpp_);
              break;
            }
            case 2: {
              if (prg_rbg_3_2w_p2_16bpp_p_ == 0) {
                prg_rbg_3_2w_p2_16bpp_p_ = compile_color_dot(
                  S(a_prg_rbg_3_2w_p2_4bpp),
                  prg_rbg_getcolor_16bpp_palette,
                  prg_generate_rbg_end);
              }
              glUseProgram(prg_rbg_3_2w_p2_16bpp_p_);
              break;
            }
            case 3: {
              if (prg_rbg_3_2w_p2_16bpp_ == 0) {
                prg_rbg_3_2w_p2_16bpp_ = compile_color_dot(
                  S(a_prg_rbg_3_2w_p2_4bpp),
                  prg_rbg_getcolor_16bpp_rbg,
                  prg_generate_rbg_end);
              }
              glUseProgram(prg_rbg_3_2w_p2_16bpp_);
              break;
            }
            case 4: {
              if (prg_rbg_3_2w_p2_32bpp_ == 0) {
                prg_rbg_3_2w_p2_32bpp_ = compile_color_dot(
                  S(a_prg_rbg_3_2w_p2_4bpp),
                  prg_rbg_getcolor_32bpp_rbg,
                  prg_generate_rbg_end);
              }
              glUseProgram(prg_rbg_3_2w_p2_32bpp_);
              break;
            }
            }
          }
        }
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, ssbo_window_);
        glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, sizeof(vdp2WindowInfo)*(int(rbg->vres / rbg->rotate_mval_v) << rbg->info.hres_shift), (void*)rbg->info.pWinInfo);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 4, ssbo_window_);
      }
    }

    ErrorHandle("glUseProgram");

    glBindBuffer(GL_SHADER_STORAGE_BUFFER, ssbo_vram_);
    if (mapped_vram == nullptr) {
      /* onFinish() did not premap: blocks here */
      mapped_vram = glMapBufferRange(GL_SHADER_STORAGE_BUFFER, 0, 0x80000, GL_MAP_WRITE_BIT);
    }
    memcpy(mapped_vram, Vdp2RamRender, 0x80000);
    glUnmapBuffer(GL_SHADER_STORAGE_BUFFER);
    mapped_vram = nullptr;
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, ssbo_vram_);
    ErrorHandle("glBindBufferBase");

    /* The CRAM binding (binding=5) is always set up: the shader declares it unconditionally, and on Mali-G31
       an unbound storage binding makes every input access fail, so the dispatch writes no pixels. */
    {
      if (ssbo_cram_ == 0) {
        glGenBuffers(1, &ssbo_cram_);
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, ssbo_cram_);
        glBufferData(GL_SHADER_STORAGE_BUFFER, 0x1000, NULL, GL_DYNAMIC_DRAW);
      }
      glBindBuffer(GL_SHADER_STORAGE_BUFFER, ssbo_cram_);
      glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, 0x1000, (void*)Vdp2ColorRam);
      glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 5, ssbo_cram_);
    }

    glBindBuffer(GL_SHADER_STORAGE_BUFFER, ssbo_paraA_);
    glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, sizeof(vdp2rotationparameter_struct), (void*)&paraA);
    glBufferSubData(GL_SHADER_STORAGE_BUFFER, sizeof(vdp2rotationparameter_struct), sizeof(vdp2rotationparameter_struct), (void*)&paraB);
    ErrorHandle("glBufferSubData");
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 2, ssbo_paraA_);

    uniform.hres_scale = 1.0 / rbg->rotate_mval_h;
    uniform.vres_scale = 1.0 / rbg->rotate_mval_v;
    uniform.cellw = rbg->info.cellw;
    uniform.cellh = rbg->info.cellh;
    uniform.paladdr_ = rbg->info.paladdr;
    uniform.pagesize = rbg->pagesize;
    uniform.patternshift = rbg->patternshift;
    uniform.planew = rbg->info.planew;
    uniform.pagewh = rbg->info.pagewh;
    uniform.patterndatasize = rbg->info.patterndatasize;
    uniform.supplementdata = rbg->info.supplementdata;
    uniform.auxmode = rbg->info.auxmode;
    uniform.patternwh = rbg->info.patternwh;
    uniform.coloroffset = rbg->info.coloroffset;
    uniform.transparencyenable = rbg->info.transparencyenable;
    uniform.specialcolormode = rbg->info.specialcolormode;
    uniform.specialcolorfunction = rbg->info.specialcolorfunction;
    uniform.specialcode = rbg->info.specialcode;
    uniform.colornumber = rbg->info.colornumber;
    uniform.window_area_mode = rbg->info.WindwAreaMode;
    uniform.alpha_ = (float)rbg->info.alpha / 255.0f;
    uniform.specialprimode = rbg->info.specialprimode;
    uniform.priority = rbg->info.priority;

    if (Vdp2Internal.ColorMode < 2) {
      uniform.cram_shift = 1;
    }
    else {
      uniform.cram_shift = 2;
    }
    uniform.hires_shift = rbg->info.hres_shift;

    glBindBuffer(GL_UNIFORM_BUFFER, scene_uniform);
    glBufferSubData(GL_UNIFORM_BUFFER, 0, sizeof(RBGUniform), (void*)&uniform);
    ErrorHandle("glBufferSubData");
    glBindBufferBase(GL_UNIFORM_BUFFER, 3, scene_uniform);

    if (rbg->rgb_type == 0x04) {
      if (tex_surface_1 == 0) {
        glActiveTexture(GL_TEXTURE0);
        glGenTextures(1, &tex_surface_1);
        glBindTexture(GL_TEXTURE_2D, tex_surface_1);
        glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
        ErrorHandle("glBindTexture");
        glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, tex_width_, tex_height_);
        ErrorHandle("glTexStorage2D");
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        ErrorHandle("glTexParameteri");
        glBindImageTexture(0, tex_surface_1, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA8);
      }
      else {
        glBindImageTexture(0, tex_surface_1, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA8);
        ErrorHandle("glBindImageTexture 1");
      }
    }
    else {
      glBindImageTexture(0, tex_surface_, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA8);
      ErrorHandle("glBindImageTexture 0");
    }

    /* Full barrier before each dispatch: a narrower set of barrier bits caused
       audible audio dropouts. */
    { static const int db = 1;
      glMemoryBarrier(db ? GL_ALL_BARRIER_BITS
                         : (GL_SHADER_IMAGE_ACCESS_BARRIER_BIT |
                            GL_TEXTURE_UPDATE_BARRIER_BIT |
                            GL_TEXTURE_FETCH_BARRIER_BIT |
                            GL_PIXEL_BUFFER_BARRIER_BIT |
                            GL_BUFFER_UPDATE_BARRIER_BIT |
                            GL_SHADER_STORAGE_BARRIER_BIT)); }
    glDispatchCompute(work_groups_x, work_groups_y, 1);

    ErrorHandle("glDispatchCompute");

    glBindBuffer(GL_UNIFORM_BUFFER, 0);
  }

  //-----------------------------------------------
  GLuint getTexture(int id) {
    /* Only texture fetch visibility is needed here. */
    /* The narrow barrier is intentional; widening it costs performance. */
    glMemoryBarrier(GL_TEXTURE_FETCH_BARRIER_BIT);
    if (id == 1) {
      return tex_surface_;
    }
    return tex_surface_1;
  }

  //-----------------------------------------------
  void onFinish() {
    if (ssbo_vram_ != 0 && mapped_vram == nullptr) {
      glBindBuffer(GL_SHADER_STORAGE_BUFFER, ssbo_vram_);
      /* Do not use INVALIDATE_BUFFER_BIT here: onFinish() runs at frame end while
         the dispatch of the same frame may still be queued; invalidating in place
         would let it read undefined VRAM. */
      mapped_vram = glMapBufferRange(GL_SHADER_STORAGE_BUFFER, 0, 0x80000, GL_MAP_WRITE_BIT);
      glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
    }
  }

};

#if defined(HAVE_VULKAN)

#include "vulkan/RBGGeneratorVulkan.h"
#include <iostream>

#define VK_CHECK_RESULT(f)																				\
{																										\
	vk::Result res = (f);																					\
	if (res != vk::Result::eSuccess)																				\
	{																									\
		std::cout << "Fatal : VkResult is \"" << vk::to_string(res) << "\" in " << __FILE__ << " at line " << __LINE__ << "\n"; \
		assert(res == vk::Result::eSuccess);																		\
	}																									\
}

/* The RBG generator's compute shaders come from the same prebuilt table as the
   renderer's (vulkan/VkShaderAot.h), with the same shaderc fallback, so a build
   can be configured without shaderc at all. */
#include "vulkan/VkShaderAot.h"
#include "vulkan/VkShaderCompile.h"
#include <cstdlib>

/* Defined next to compile_color_dot() below; init() calls it to enumerate the
   RBG shader combinations when YAB_VK_SHADERDUMP_ALL is set. */
static void dump_all_rbg_shader_texts();

RBGGeneratorVulkan::RBGGeneratorVulkan() {

  rbgUniformParam = new RBGUniform();

}

RBGGeneratorVulkan::~RBGGeneratorVulkan() {
  delete rbgUniformParam;
}


void RBGGeneratorVulkan::init(VIDVulkan * vulkan, int width, int height) {

  this->vulkan = vulkan;
  VkDevice device = vulkan->getDevice();
  vk::Device d(device);
  resize(width,height);

  /* The compute shader's workgroup size is substituted into its source, and the
     dispatch below is tex_width_/16 by tex_height_/16, so it has to be 16x16.
     Only the GL generator used to fill this buffer (from the GL limit); on a
     Vulkan-only run it stayed empty, the compiled source therefore carried no
     "#version" line, and glslang answered "not supported with this profile:
     none" for every built-in it then tried to parse. */
  VkShaderTexts::rbgPrepare(16, 16);

  /* After the substitution above: every base program starts with that buffer,
     so enumerating before it would compose texts with an empty first line. */
  dump_all_rbg_shader_texts();

  if (queue) return;

  //queue = vk::Queue(vulkan->getVulkanQueue()); //d.getQueue(vulkan->getVulkanComputeQueueFamilyIndex(), 0);
  queue = d.getQueue(vulkan->getVulkanComputeQueueFamilyIndex(), 0);

  semaphores.ready = d.createSemaphore({});
  semaphores.complete[0] = d.createSemaphore({});
  semaphores.complete[1] = d.createSemaphore({});
  /* Created signalled: the first update() has nothing to wait for. */
  fence = d.createFence(vk::FenceCreateInfo{ vk::FenceCreateFlagBits::eSignaled });

  //vk::SubmitInfo computeSubmitInfo;
  //computeSubmitInfo.signalSemaphoreCount = 1;
  //computeSubmitInfo.pSignalSemaphores = &semaphores.complete;
  //queue.submit(computeSubmitInfo, {});
  
  //commandPool = d.createCommandPool({ vk::CommandPoolCreateFlagBits::eResetCommandBuffer, vulkan->getVulkanGraphicsQueueFamilyIndex() /*vulkan->getVulkanComputeQueueFamilyIndex()*/ });
  commandPool = d.createCommandPool({ vk::CommandPoolCreateFlagBits::eResetCommandBuffer, vulkan->getVulkanComputeQueueFamilyIndex() });
  command = d.allocateCommandBuffers({ commandPool, vk::CommandBufferLevel::ePrimary, 1 })[0];
  
  // Create sampler
  vk::SamplerCreateInfo sampler;
  sampler.magFilter = vk::Filter::eLinear;
  sampler.minFilter = vk::Filter::eLinear;
  sampler.mipmapMode = vk::SamplerMipmapMode::eNearest;
  sampler.addressModeU = vk::SamplerAddressMode::eClampToBorder;
  sampler.addressModeV = sampler.addressModeU;
  sampler.addressModeW = sampler.addressModeU;
  sampler.mipLodBias = 0.0f;
  sampler.maxAnisotropy = 1.0f;
  sampler.compareOp = vk::CompareOp::eNever;
  sampler.minLod = 0.0f;
  sampler.maxLod = 1.0f;
  sampler.borderColor = vk::BorderColor::eFloatOpaqueWhite;
  this->sampler = d.createSampler(sampler);


  int size = sizeof(RBGUniform);
  auto allocatedSize = getAllainedSize(size);

  VkBuffer u;
  VkDeviceMemory m;
  vulkan->createBuffer(allocatedSize,
    VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, u, m);
  rbgUniform.buf = vk::Buffer(u);
  rbgUniform.mem = vk::DeviceMemory(m);

  allocatedSize = getAllainedSize(0x80000);
  vulkan->createBuffer(allocatedSize,
    VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, u, m);
  ssbo_vram_.buf = vk::Buffer(u);
  ssbo_vram_.mem = vk::DeviceMemory(m);

  struct_size_ = sizeof(vdp2rotationparameter_struct);

  allocatedSize = getAllainedSize(struct_size_) * 2;
  vulkan->createBuffer(allocatedSize,
    VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, u, m);
  ssbo_paraA_.buf = vk::Buffer(u);
  ssbo_paraA_.mem = vk::DeviceMemory(m);

  allocatedSize = getAllainedSize(sizeof(vdp2WindowInfo) * 512);
  vulkan->createBuffer(allocatedSize,
    VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, u, m);
  ssbo_window_.buf = vk::Buffer(u);
  ssbo_window_.mem = vk::DeviceMemory(m);

  allocatedSize = getAllainedSize(0x1000);
  vulkan->createBuffer(allocatedSize,
    VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, u, m);
  ssbo_cram_.buf = vk::Buffer(u);
  ssbo_cram_.mem = vk::DeviceMemory(m);

  std::vector<vk::DescriptorPoolSize> poolSizes = {
      vk::DescriptorPoolSize{ vk::DescriptorType::eStorageImage, 1 },
      vk::DescriptorPoolSize{ vk::DescriptorType::eStorageBuffer, 1 },
      vk::DescriptorPoolSize{ vk::DescriptorType::eStorageBuffer, 1 },
      vk::DescriptorPoolSize{ vk::DescriptorType::eUniformBuffer, 1 },
      vk::DescriptorPoolSize{ vk::DescriptorType::eStorageBuffer, 1 },
      vk::DescriptorPoolSize{ vk::DescriptorType::eStorageBuffer, 1 },

  };

  descriptorPool = d.createDescriptorPool(vk::DescriptorPoolCreateInfo{ {}, 6, (uint32_t)poolSizes.size(), poolSizes.data() });
  std::vector<vk::DescriptorSetLayoutBinding> setLayoutBindings = {
    vk::DescriptorSetLayoutBinding{ 0, vk::DescriptorType::eStorageImage, 1, vk::ShaderStageFlagBits::eCompute },
    vk::DescriptorSetLayoutBinding{ 1, vk::DescriptorType::eStorageBuffer, 1, vk::ShaderStageFlagBits::eCompute },
    vk::DescriptorSetLayoutBinding{ 2, vk::DescriptorType::eStorageBuffer, 1, vk::ShaderStageFlagBits::eCompute },
    vk::DescriptorSetLayoutBinding{ 3, vk::DescriptorType::eUniformBuffer, 1, vk::ShaderStageFlagBits::eCompute },
    vk::DescriptorSetLayoutBinding{ 4, vk::DescriptorType::eStorageBuffer, 1, vk::ShaderStageFlagBits::eCompute },
    vk::DescriptorSetLayoutBinding{ 5, vk::DescriptorType::eStorageBuffer, 1, vk::ShaderStageFlagBits::eCompute }
  };

  descriptorSetLayout = d.createDescriptorSetLayout({ {}, (uint32_t)setLayoutBindings.size(), setLayoutBindings.data() });
  descriptorSet = d.allocateDescriptorSets({ descriptorPool, 1, &descriptorSetLayout })[0];
  updateDescriptorSets(0);

  std::string target;

  for (int i = 0; i < 6; i++) {
    target += a_prg_rbg_0_2w_bitmap[i];
  }
  const uint32_t * spirv = NULL;
  uint32_t spirv_words = 0;
  std::vector<uint32_t> data;
  if (VkShaderAotFind(VKSC_COMPUTE, target.c_str(), target.size(),
                      &spirv, &spirv_words) == 0) {
    long long compiled_ms = 0;
    if (VkShaderCompileToSpirv(VKSC_COMPUTE, target, "a_prg_rbg_0_2w_bitmap", &data,
                               &compiled_ms) == 0) {
      throw std::runtime_error("failed to create shader module!");
    }
    LOG_INFO("shader a_prg_rbg_0_2w_bitmap compiled in %lld ms", compiled_ms);
    spirv = data.data();
    spirv_words = (uint32_t)data.size();
  }

  VkShaderModuleCreateInfo createInfo = {};
  createInfo.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
  createInfo.codeSize = spirv_words * sizeof(uint32_t);
  createInfo.pCode = spirv;
  VkShaderModule shaderModule;
  if (vkCreateShaderModule(device, &createInfo, nullptr, &shaderModule) != VK_SUCCESS) {
    throw std::runtime_error("failed to create shader module!");
  }

  pipelineLayout = d.createPipelineLayout({ {}, 1, &descriptorSetLayout });

  vk::ComputePipelineCreateInfo computePipelineCreateInfo;
  computePipelineCreateInfo.layout = pipelineLayout;
  computePipelineCreateInfo.stage.module = vk::ShaderModule(shaderModule);
  computePipelineCreateInfo.stage.stage = vk::ShaderStageFlagBits::eCompute;
  computePipelineCreateInfo.stage.pName = "main";
  auto a = d.createComputePipelines(nullptr, computePipelineCreateInfo);
  pipeline = a.value[0];

  d.destroyShaderModule(vk::ShaderModule(shaderModule));

}

void RBGGeneratorVulkan::updateDescriptorSets( int texindex ) {

  VkDevice device = vulkan->getDevice();
  vk::Device d(device);

  if (descriptorSet == (vk::DescriptorSet)nullptr) return;

  vk::DescriptorBufferInfo descriptor;
  descriptor.buffer = rbgUniform.buf;
  descriptor.range = VK_WHOLE_SIZE;
  descriptor.offset = 0;

  vk::DescriptorImageInfo texDescriptor{
    this->sampler, tex_surface[texindex].view, vk::ImageLayout::eGeneral
  };

  vk::DescriptorBufferInfo descriptor2;
  descriptor2.buffer = ssbo_vram_.buf;
  descriptor2.range = VK_WHOLE_SIZE;
  descriptor2.offset = 0;

  vk::DescriptorBufferInfo descriptor3;
  descriptor3.buffer = ssbo_paraA_.buf;
  descriptor3.range = VK_WHOLE_SIZE;
  descriptor3.offset = 0;

  vk::DescriptorBufferInfo descriptor4;
  descriptor4.buffer = ssbo_window_.buf;
  descriptor4.range = VK_WHOLE_SIZE;
  descriptor4.offset = 0;

  vk::DescriptorBufferInfo descriptor5;
  descriptor5.buffer = ssbo_cram_.buf;
  descriptor5.range = VK_WHOLE_SIZE;
  descriptor5.offset = 0;


  std::vector<vk::WriteDescriptorSet> computeWriteDescriptorSets{
    { descriptorSet, 0, 0, 1, vk::DescriptorType::eStorageImage, &texDescriptor },
    { descriptorSet, 1, 0, 1, vk::DescriptorType::eStorageBuffer, nullptr, &descriptor2 },
    { descriptorSet, 2, 0, 1, vk::DescriptorType::eStorageBuffer, nullptr, &descriptor3 },
    { descriptorSet, 3, 0, 1, vk::DescriptorType::eUniformBuffer, nullptr, &descriptor },
    { descriptorSet, 4, 0, 1, vk::DescriptorType::eStorageBuffer, nullptr, &descriptor4 },
    { descriptorSet, 5, 0, 1, vk::DescriptorType::eStorageBuffer, nullptr, &descriptor5 },
  };

  
  d.updateDescriptorSets(computeWriteDescriptorSets, {});
}


int RBGGeneratorVulkan::getAllainedSize(int size) {

  VkDevice device = vulkan->getDevice();
  vk::Device d(device);
  auto p = vk::PhysicalDevice(vulkan->getPhysicalDevice());
  auto alignment = p.getProperties().limits.minUniformBufferOffsetAlignment;
  auto extra = size % alignment;
  auto count = 1;
  auto alignedSize = size + (alignment - extra);
  auto allocatedSize = count * alignedSize;

  return allocatedSize;

}

void RBGGeneratorVulkan::resize(int width, int height) {
  if (tex_width_ == width && tex_height_ == height) return;

  VkDevice device = vulkan->getDevice();
  vk::Device d(device);

  YGLDEBUG("resize %d, %d\n", width, height);

  tex_width_ = width;
  tex_height_ = height;

  if (tex_surface[0].image) d.destroyImage(tex_surface[0].image);
  if (tex_surface[0].view) d.destroyImageView(tex_surface[0].view);
  if (tex_surface[0].mem) d.freeMemory(tex_surface[0].mem);
  if (tex_surface[1].image) d.destroyImage(tex_surface[1].image);
  if (tex_surface[1].view) d.destroyImageView(tex_surface[1].view);
  if (tex_surface[1].mem) d.freeMemory(tex_surface[1].mem);

  
  vk::ImageCreateInfo imageCreateInfo;
  imageCreateInfo.imageType = vk::ImageType::e2D;
  imageCreateInfo.format = vk::Format::eR8G8B8A8Unorm;
  imageCreateInfo.extent.width = width;
  imageCreateInfo.extent.height = height;
  imageCreateInfo.extent.depth = 1;
  imageCreateInfo.mipLevels = 1;
  imageCreateInfo.arrayLayers = 1;
  imageCreateInfo.tiling = vk::ImageTiling::eOptimal;
  imageCreateInfo.usage = vk::ImageUsageFlagBits::eSampled | vk::ImageUsageFlagBits::eStorage;
  imageCreateInfo.sharingMode = vk::SharingMode::eConcurrent;
  imageCreateInfo.queueFamilyIndexCount = 2;
  uint32_t indexes[] = { vulkan->getVulkanGraphicsQueueFamilyIndex(),vulkan->getVulkanComputeQueueFamilyIndex() };
  imageCreateInfo.pQueueFamilyIndices = indexes;

  for (int i = 0; i < 2; i++) {
    VK_CHECK_RESULT(d.createImage(&imageCreateInfo, nullptr, &tex_surface[i].image));

    vk::MemoryRequirements memReqs = d.getImageMemoryRequirements(tex_surface[i].image);
    vk::MemoryAllocateInfo memAllocInfo;

    memAllocInfo.allocationSize = memReqs.size;
    memAllocInfo.memoryTypeIndex = vulkan->findMemoryType(memReqs.memoryTypeBits, VK_MEMORY_HEAP_DEVICE_LOCAL_BIT);
    tex_surface[i].mem = d.allocateMemory(memAllocInfo);
    d.bindImageMemory(tex_surface[i].image, tex_surface[i].mem, 0);

    vk::ImageViewCreateInfo view;
    view.viewType = vk::ImageViewType::e2D;
    view.format = vk::Format::eR8G8B8A8Unorm;
    view.subresourceRange = { vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1 };
    view.components = { VK_COMPONENT_SWIZZLE_R, VK_COMPONENT_SWIZZLE_G, VK_COMPONENT_SWIZZLE_B, VK_COMPONENT_SWIZZLE_A };
    view.image = tex_surface[i].image;
    tex_surface[i].view = d.createImageView(view);

    vulkan->transitionImageLayout(VkImage(tex_surface[i].image), VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
  }

  updateDescriptorSets(0);
}

vk::Pipeline RBGGeneratorVulkan::compile_color_dot(
  const char * base[], int size, const char * color, const char * dot) {
  
  VkDevice device = vulkan->getDevice();
  vk::Device d(device);

  vk::Pipeline rtn = nullptr;

  std::string target;
  for (int i = 0; i < size-2; i++) {
    target += base[i];
  }

  target += color;
  target += dot;

  /* 104 call sites, each a different base x colour x dot combination: they all
     go through the same table lookup, and only the ones a game actually asks
     for are ever compiled. */
  const uint32_t * spirv = NULL;
  uint32_t spirv_words = 0;
  std::vector<uint32_t> data;
  if (VkShaderAotFind(VKSC_COMPUTE, target.c_str(), target.size(),
                      &spirv, &spirv_words) == 0) {
    long long compiled_ms = 0;
    if (VkShaderCompileToSpirv(VKSC_COMPUTE, target, "RBG", &data, &compiled_ms) == 0) {
      throw std::runtime_error("failed to create shader module!");
    }
    LOG_INFO("shader RBG variant compiled in %lld ms (%u bytes)", compiled_ms,
             (unsigned)target.size());
    spirv = data.data();
    spirv_words = (uint32_t)data.size();
  }

  VkShaderModuleCreateInfo createInfo = {};
  createInfo.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
  createInfo.codeSize = spirv_words * sizeof(uint32_t);
  createInfo.pCode = spirv;
  VkShaderModule shaderModule;
  if (vkCreateShaderModule(device, &createInfo, nullptr, &shaderModule) != VK_SUCCESS) {
    throw std::runtime_error("failed to create shader module!");
  }

  pipelineLayout = d.createPipelineLayout({ {}, 1, &descriptorSetLayout });

  vk::ComputePipelineCreateInfo computePipelineCreateInfo;
  computePipelineCreateInfo.layout = pipelineLayout;
  computePipelineCreateInfo.stage.module = vk::ShaderModule(shaderModule);
  computePipelineCreateInfo.stage.stage = vk::ShaderStageFlagBits::eCompute;
  computePipelineCreateInfo.stage.pName = "main";
  auto a = d.createComputePipelines(nullptr, computePipelineCreateInfo);
  rtn = a.value[0];

  d.destroyShaderModule(vk::ShaderModule(shaderModule));

  return rtn;
}

/* The VDP2 line-colour path picks one of these base programs and pairs it with
   one colour snippet and one dot snippet (compile_color_dot() takes both as
   arguments).  update() has 104 call sites that pick from exactly this set;
   enumerating the cross product writes every combination to the shader dump
   (YAB_VK_SHADERDUMP_ALL=1), so the prebuilt table also covers the
   combinations no test game happened to reach. */
#define RBG_BASE(A) { A, (int)(sizeof(A) / sizeof((A)[0])) }
/* Build-time text collector entry; the renderer calls it only with
   YAB_VK_SHADERDUMP_ALL set.  The texts and the base x colour x dot list live
   in VkShaderTexts, so the collector writes exactly these programs. */
extern "C" void VkDumpRbgShaderTextsForBuild(void) { dump_all_rbg_shader_texts(); }

static void dump_all_rbg_shader_texts() {
  if (getenv("YAB_VK_SHADERDUMP_ALL") == NULL) return;
  unsigned count = 0;
  for (size_t b = 0; b < VkShaderTexts::rbgBaseCount(); b++) {
    for (size_t c = 0; c < VkShaderTexts::rbgColorCount(); c++) {
      for (size_t d = 0; d < VkShaderTexts::rbgDotCount(); d++) {
        const std::string target = VkShaderTexts::rbgComputeText(b, c, d);
        VkShaderAotDumpText(VKSC_COMPUTE, target.c_str(), target.size());
        count++;
      }
    }
  }
  LOG_INFO("rbg: dumped %u compute shader combination(s)", count);
}

void RBGGeneratorVulkan::update(VIDVulkan::RBGDrawInfo * rbg, const vdp2rotationparameter_struct & paraa, const vdp2rotationparameter_struct & parab){

  VkDevice device = vulkan->getDevice();
  vk::Device d(device);

  vk::Pipeline CurrentPipeline = nullptr;

  int texindex = 0;
  if (rbg->rgb_type != 0) {
    texindex = 1;
  }

  // Line color insersion
  if (rbg->info.LineColorBase != 0 && VDP2_CC_NONE != (rbg->info.blendmode & 0x03)) {
    if (fixVdp2Regs->RPMD == 0 || (fixVdp2Regs->RPMD == 3 && (fixVdp2Regs->WCTLD & 0xA) == 0)) {
      if (rbg->info.isbitmap) {
        if (!prg_rbg_0_2w_bitmap_8bpp_line_) {
          prg_rbg_0_2w_bitmap_8bpp_line_ = compile_color_dot(
            S(a_prg_rbg_0_2w_bitmap),
            prg_rbg_getcolor_8bpp,
            prg_generate_rbg_line_end);
        }
        CurrentPipeline = prg_rbg_0_2w_bitmap_8bpp_line_;
      }
      else {
        if (rbg->info.patterndatasize == 1) {
          switch (rbg->info.colornumber) {
          case 0: { // Decathalete ToDo: Line Color Bug
            if (!prg_rbg_0_2w_p1_4bpp_line_) {
              prg_rbg_0_2w_p1_4bpp_line_ = compile_color_dot(
                S(a_prg_rbg_0_2w_p1_4bpp),
                prg_rbg_getcolor_4bpp,
                prg_generate_rbg_line_end);
            }
            CurrentPipeline=prg_rbg_0_2w_p1_4bpp_line_;
            break;
          }
          case 1: { // Sakatuku 2 Ground, GUNDAM Side Story 2, SonicR ToDo: 2Player
            if (!prg_rbg_0_2w_p1_8bpp_line_) {
              prg_rbg_0_2w_p1_8bpp_line_ = compile_color_dot(
                S(a_prg_rbg_0_2w_p1_8bpp),
                prg_rbg_getcolor_8bpp,
                prg_generate_rbg_line_end);
            }
            CurrentPipeline=prg_rbg_0_2w_p1_8bpp_line_;
            break;
          }
          case 2: {
            if (!prg_rbg_0_2w_p1_16bpp_p_line_) {
              prg_rbg_0_2w_p1_16bpp_p_line_ = compile_color_dot(
                S(a_prg_rbg_0_2w_p1_4bpp),
                prg_rbg_getcolor_16bpp_palette,
                prg_generate_rbg_line_end);
            }
            CurrentPipeline=prg_rbg_0_2w_p1_16bpp_p_line_;
            break;
          }
          case 3: {
            if (!prg_rbg_0_2w_p1_16bpp_line_) {
              prg_rbg_0_2w_p1_16bpp_line_ = compile_color_dot(
                S(a_prg_rbg_0_2w_p1_4bpp),
                prg_rbg_getcolor_16bpp_rbg,
                prg_generate_rbg_line_end);
            }
            CurrentPipeline=prg_rbg_0_2w_p1_16bpp_line_;
            break;
          }
          case 4: {
            if (!prg_rbg_0_2w_p1_32bpp_line_) {
              prg_rbg_0_2w_p1_32bpp_line_ = compile_color_dot(
                S(a_prg_rbg_0_2w_p1_4bpp),
                prg_rbg_getcolor_32bpp_rbg,
                prg_generate_rbg_line_end);
            }
            CurrentPipeline=prg_rbg_0_2w_p1_32bpp_line_;
            break;
          }
          }
        }
        else {
          switch (rbg->info.colornumber) {
          case 0: {
            if (!prg_rbg_0_2w_p2_4bpp_line_) {
              prg_rbg_0_2w_p2_4bpp_line_ = compile_color_dot(
                S(a_prg_rbg_0_2w_p2_4bpp),
                prg_rbg_getcolor_4bpp,
                prg_generate_rbg_line_end);
            }
            CurrentPipeline=prg_rbg_0_2w_p2_4bpp_line_;
            break;
          }
          case 1: { // Thunder Force V
            if (!prg_rbg_0_2w_p2_8bpp_line_) {
              prg_rbg_0_2w_p2_8bpp_line_ = compile_color_dot(
                S(a_prg_rbg_0_2w_p2_8bpp),
                prg_rbg_getcolor_8bpp,
                prg_generate_rbg_line_end);
            }
            CurrentPipeline=prg_rbg_0_2w_p2_8bpp_line_;
            break;
          }
          case 2: {
            if (!prg_rbg_0_2w_p2_16bpp_p_line_) {
              prg_rbg_0_2w_p2_16bpp_p_line_ = compile_color_dot(
                S(a_prg_rbg_0_2w_p2_4bpp),
                prg_rbg_getcolor_16bpp_palette,
                prg_generate_rbg_line_end);
            }
            CurrentPipeline=prg_rbg_0_2w_p2_16bpp_p_line_;
            break;
          }
          case 3: {
            if (!prg_rbg_0_2w_p2_16bpp_line_) {
              prg_rbg_0_2w_p2_16bpp_line_ = compile_color_dot(
                S(a_prg_rbg_0_2w_p2_4bpp),
                prg_rbg_getcolor_16bpp_rbg,
                prg_generate_rbg_line_end);
            }
            CurrentPipeline=prg_rbg_0_2w_p2_16bpp_line_;
            break;
          }
          case 4: {
            if (!prg_rbg_0_2w_p2_32bpp_line_) {
              prg_rbg_0_2w_p2_32bpp_line_ = compile_color_dot(
                S(a_prg_rbg_0_2w_p2_4bpp),
                prg_rbg_getcolor_32bpp_rbg,
                prg_generate_rbg_line_end);
            }
            CurrentPipeline=prg_rbg_0_2w_p2_32bpp_line_;
            break;
          }
          }
        }
      }
    }
    else if (fixVdp2Regs->RPMD == 1) {
      if (rbg->info.isbitmap) {
        if (!prg_rbg_1_2w_bitmap_8bpp_line_) {
          prg_rbg_1_2w_bitmap_8bpp_line_ = compile_color_dot(
            S(a_prg_rbg_1_2w_bitmap),
            prg_rbg_getcolor_8bpp,
            prg_generate_rbg_line_end);
        }
        CurrentPipeline=prg_rbg_1_2w_bitmap_8bpp_line_;
      }
      else {
        if (rbg->info.patterndatasize == 1) {
          switch (rbg->info.colornumber) {
          case 0: {
            if (!prg_rbg_1_2w_p1_4bpp_line_) {
              prg_rbg_1_2w_p1_4bpp_line_ = compile_color_dot(
                S(a_prg_rbg_1_2w_p1_4bpp),
                prg_rbg_getcolor_4bpp,
                prg_generate_rbg_line_end);
            }
            CurrentPipeline=prg_rbg_1_2w_p1_4bpp_line_;
            break;
          }
          case 1: {
            if (!prg_rbg_1_2w_p1_8bpp_line_) {
              prg_rbg_1_2w_p1_8bpp_line_ = compile_color_dot(
                S(a_prg_rbg_1_2w_p1_8bpp),
                prg_rbg_getcolor_8bpp,
                prg_generate_rbg_line_end);
            }
            CurrentPipeline=prg_rbg_1_2w_p1_8bpp_line_;
            break;
          }
          case 2: {
            if (!prg_rbg_1_2w_p1_16bpp_p_line_) {
              prg_rbg_1_2w_p1_16bpp_p_line_ = compile_color_dot(
                S(a_prg_rbg_1_2w_p1_4bpp),
                prg_rbg_getcolor_16bpp_palette,
                prg_generate_rbg_line_end);
            }
            CurrentPipeline=prg_rbg_1_2w_p1_16bpp_p_line_;
            break;
          }
          case 3: {
            if (!prg_rbg_1_2w_p1_16bpp_line_) {
              prg_rbg_1_2w_p1_16bpp_line_ = compile_color_dot(
                S(a_prg_rbg_1_2w_p1_4bpp),
                prg_rbg_getcolor_16bpp_rbg,
                prg_generate_rbg_line_end);
            }
            CurrentPipeline=prg_rbg_1_2w_p1_16bpp_line_;
            break;
          }
          case 4: {
            if (!prg_rbg_1_2w_p1_32bpp_line_) {
              prg_rbg_1_2w_p1_32bpp_line_ = compile_color_dot(
                S(a_prg_rbg_0_2w_p1_4bpp),
                prg_rbg_getcolor_32bpp_rbg,
                prg_generate_rbg_line_end);
            }
            CurrentPipeline=prg_rbg_1_2w_p1_32bpp_line_;
            break;
          }
          }
        }
        else {
          switch (rbg->info.colornumber) {
          case 0: {
            if (!prg_rbg_1_2w_p2_4bpp_line_) {
              prg_rbg_1_2w_p2_4bpp_line_ = compile_color_dot(
                S(a_prg_rbg_1_2w_p2_4bpp),
                prg_rbg_getcolor_4bpp,
                prg_generate_rbg_line_end);
            }
            CurrentPipeline=prg_rbg_1_2w_p2_4bpp_line_;
            break;
          }
          case 1: {
            if (!prg_rbg_1_2w_p2_8bpp_line_) {
              prg_rbg_1_2w_p2_8bpp_line_ = compile_color_dot(
                S(a_prg_rbg_1_2w_p2_8bpp),
                prg_rbg_getcolor_8bpp,
                prg_generate_rbg_line_end);
            }
            CurrentPipeline=prg_rbg_1_2w_p2_8bpp_line_;
            break;
          }
          case 2: {
            if (!prg_rbg_1_2w_p2_16bpp_p_line_) {
              prg_rbg_1_2w_p2_16bpp_p_line_ = compile_color_dot(
                S(a_prg_rbg_1_2w_p2_4bpp),
                prg_rbg_getcolor_16bpp_palette,
                prg_generate_rbg_line_end);
            }
            CurrentPipeline=prg_rbg_1_2w_p2_16bpp_p_line_;
            break;
          }
          case 3: {
            if (!prg_rbg_1_2w_p2_16bpp_line_) {
              prg_rbg_1_2w_p2_16bpp_line_ = compile_color_dot(
                S(a_prg_rbg_1_2w_p2_4bpp),
                prg_rbg_getcolor_16bpp_rbg,
                prg_generate_rbg_line_end);
            }
            CurrentPipeline=prg_rbg_1_2w_p2_16bpp_line_;
            break;
          }
          case 4: {
            if (!prg_rbg_1_2w_p2_32bpp_line_) {
              prg_rbg_1_2w_p2_32bpp_line_ = compile_color_dot(
                S(a_prg_rbg_1_2w_p2_4bpp),
                prg_rbg_getcolor_32bpp_rbg,
                prg_generate_rbg_line_end);
            }
            CurrentPipeline=prg_rbg_1_2w_p2_32bpp_line_;
            break;
          }
          }
        }
      }
    }
    else if (fixVdp2Regs->RPMD == 2) {
      if (rbg->info.isbitmap) {
        if (!prg_rbg_2_2w_bitmap_8bpp_line_) {
          prg_rbg_2_2w_bitmap_8bpp_line_ = compile_color_dot(
            S(a_prg_rbg_2_2w_bitmap),
            prg_rbg_getcolor_8bpp,
            prg_generate_rbg_line_end);
        }
        CurrentPipeline=prg_rbg_2_2w_bitmap_8bpp_line_;
      }
      else {
        if (rbg->info.patterndatasize == 1) {
          switch (rbg->info.colornumber) {
          case 0: {
            if (!prg_rbg_2_2w_p1_4bpp_line_) {
              prg_rbg_2_2w_p1_4bpp_line_ = compile_color_dot(
                S(a_prg_rbg_2_2w_p1_4bpp),
                prg_rbg_getcolor_4bpp,
                prg_generate_rbg_line_end);
            }
            CurrentPipeline=prg_rbg_2_2w_p1_4bpp_line_;
            break;
          }
          case 1: { // Panzer Dragoon 1
            if (!prg_rbg_2_2w_p1_8bpp_line_) {
              prg_rbg_2_2w_p1_8bpp_line_ = compile_color_dot(
                S(a_prg_rbg_2_2w_p1_8bpp),
                prg_rbg_getcolor_8bpp,
                prg_generate_rbg_line_end);
            }
            CurrentPipeline=prg_rbg_2_2w_p1_8bpp_line_;
            break;
          }
          case 2: {
            if (!prg_rbg_2_2w_p1_16bpp_p_line_) {
              prg_rbg_2_2w_p1_16bpp_p_line_ = compile_color_dot(
                S(a_prg_rbg_2_2w_p1_4bpp),
                prg_rbg_getcolor_16bpp_palette,
                prg_generate_rbg_line_end);
            }
            CurrentPipeline=prg_rbg_2_2w_p1_16bpp_p_line_;
            break;
          }
          case 3: {
            if (!prg_rbg_2_2w_p1_16bpp_line_) {
              prg_rbg_2_2w_p1_16bpp_line_ = compile_color_dot(
                S(a_prg_rbg_2_2w_p1_4bpp),
                prg_rbg_getcolor_16bpp_rbg,
                prg_generate_rbg_line_end);
            }
            CurrentPipeline=prg_rbg_2_2w_p1_16bpp_line_;
            break;
          }
          case 4: {
            if (!prg_rbg_2_2w_p1_32bpp_line_) {
              prg_rbg_2_2w_p1_32bpp_line_ = compile_color_dot(
                S(a_prg_rbg_2_2w_p1_4bpp),
                prg_rbg_getcolor_32bpp_rbg,
                prg_generate_rbg_line_end);
            }
            CurrentPipeline=prg_rbg_2_2w_p1_32bpp_line_;
            break;
          }
          }
        }
        else {
          switch (rbg->info.colornumber) {
          case 0: {
            if (!prg_rbg_2_2w_p2_4bpp_line_) {
              prg_rbg_2_2w_p2_4bpp_line_ = compile_color_dot(
                S(a_prg_rbg_2_2w_p2_4bpp),
                prg_rbg_getcolor_4bpp,
                prg_generate_rbg_line_end);
            }
            CurrentPipeline=prg_rbg_2_2w_p2_4bpp_line_;
            break;
          }
          case 1: {
            if (!prg_rbg_2_2w_p2_8bpp_line_) {
              prg_rbg_2_2w_p2_8bpp_line_ = compile_color_dot(
                S(a_prg_rbg_2_2w_p2_8bpp),
                prg_rbg_getcolor_8bpp,
                prg_generate_rbg_line_end);
            }
            CurrentPipeline=prg_rbg_2_2w_p2_8bpp_line_;
            break;
          }
          case 2: {
            if (!prg_rbg_2_2w_p2_16bpp_p_line_) {
              prg_rbg_2_2w_p2_16bpp_p_line_ = compile_color_dot(
                S(a_prg_rbg_2_2w_p2_4bpp),
                prg_rbg_getcolor_16bpp_palette,
                prg_generate_rbg_line_end);
            }
            CurrentPipeline=prg_rbg_2_2w_p2_16bpp_p_line_;
            break;
          }
          case 3: {
            if (!prg_rbg_2_2w_p2_16bpp_line_) {
              prg_rbg_2_2w_p2_16bpp_line_ = compile_color_dot(
                S(a_prg_rbg_2_2w_p2_4bpp),
                prg_rbg_getcolor_16bpp_rbg,
                prg_generate_rbg_line_end);
            }
            CurrentPipeline=prg_rbg_2_2w_p2_16bpp_line_;
            break;
          }
          case 4: {
            if (!prg_rbg_2_2w_p2_32bpp_line_) {
              prg_rbg_2_2w_p2_32bpp_line_ = compile_color_dot(
                S(a_prg_rbg_2_2w_p2_4bpp),
                prg_rbg_getcolor_32bpp_rbg,
                prg_generate_rbg_line_end);
            }
            CurrentPipeline=prg_rbg_2_2w_p2_32bpp_line_;
            break;
          }
          }
        }
      }
    }
    else if (fixVdp2Regs->RPMD == 3) {

      if (rbg->info.isbitmap) {
        if (!prg_rbg_3_2w_bitmap_8bpp_line_) {
          prg_rbg_3_2w_bitmap_8bpp_line_ = compile_color_dot(
            S(a_prg_rbg_3_2w_bitmap),
            prg_rbg_getcolor_8bpp,
            prg_generate_rbg_line_end);
        }
        CurrentPipeline=prg_rbg_3_2w_bitmap_8bpp_line_;
      }
      else {
        if (rbg->info.patterndatasize == 1) {
          switch (rbg->info.colornumber) {
          case 0: {
            if (!prg_rbg_3_2w_p1_4bpp_line_) {
              prg_rbg_3_2w_p1_4bpp_line_ = compile_color_dot(
                S(a_prg_rbg_3_2w_p1_4bpp),
                prg_rbg_getcolor_4bpp,
                prg_generate_rbg_line_end);
            }
            CurrentPipeline=prg_rbg_3_2w_p1_4bpp_line_;
            break;
          }
          case 1: {
            if (!prg_rbg_3_2w_p1_8bpp_line_) {
              prg_rbg_3_2w_p1_8bpp_line_ = compile_color_dot(
                S(a_prg_rbg_3_2w_p1_8bpp),
                prg_rbg_getcolor_8bpp,
                prg_generate_rbg_line_end);
            }
            CurrentPipeline=prg_rbg_3_2w_p1_8bpp_line_;
            break;
          }
          case 2: {
            if (!prg_rbg_3_2w_p1_16bpp_p_line_) {
              prg_rbg_3_2w_p1_16bpp_p_line_ = compile_color_dot(
                S(a_prg_rbg_3_2w_p1_4bpp),
                prg_rbg_getcolor_16bpp_palette,
                prg_generate_rbg_line_end);
            }
            CurrentPipeline=prg_rbg_3_2w_p1_16bpp_p_line_;
            break;
          }
          case 3: {
            if (!prg_rbg_3_2w_p1_16bpp_line_) {
              prg_rbg_3_2w_p1_16bpp_line_ = compile_color_dot(
                S(a_prg_rbg_3_2w_p1_4bpp),
                prg_rbg_getcolor_16bpp_rbg,
                prg_generate_rbg_line_end);
            }
            CurrentPipeline=prg_rbg_3_2w_p1_16bpp_line_;
            break;
          }
          case 4: {
            if (!prg_rbg_3_2w_p1_32bpp_line_) {
              prg_rbg_3_2w_p1_32bpp_line_ = compile_color_dot(
                S(a_prg_rbg_3_2w_p1_4bpp),
                prg_rbg_getcolor_32bpp_rbg,
                prg_generate_rbg_line_end);
            }
            CurrentPipeline=prg_rbg_3_2w_p1_32bpp_line_;
            break;
          }
          }
        }
        else {
          switch (rbg->info.colornumber) {
          case 0: {
            if (!prg_rbg_3_2w_p2_4bpp_line_) {
              prg_rbg_3_2w_p2_4bpp_line_ = compile_color_dot(
                S(a_prg_rbg_3_2w_p2_4bpp),
                prg_rbg_getcolor_4bpp,
                prg_generate_rbg_line_end);
            }
            CurrentPipeline=prg_rbg_3_2w_p2_4bpp_line_;
            break;
          }
          case 1: {
            if (!prg_rbg_3_2w_p2_8bpp_line_) {
              prg_rbg_3_2w_p2_8bpp_line_ = compile_color_dot(
                S(a_prg_rbg_3_2w_p2_8bpp),
                prg_rbg_getcolor_8bpp,
                prg_generate_rbg_line_end);
            }
            CurrentPipeline=prg_rbg_3_2w_p2_8bpp_line_;
            break;
          }
          case 2: {
            if (!prg_rbg_3_2w_p2_16bpp_p_line_) {
              prg_rbg_3_2w_p2_16bpp_p_line_ = compile_color_dot(
                S(a_prg_rbg_3_2w_p2_4bpp),
                prg_rbg_getcolor_16bpp_palette,
                prg_generate_rbg_line_end);
            }
            CurrentPipeline=prg_rbg_3_2w_p2_16bpp_p_line_;
            break;
          }
          case 3: {
            if (!prg_rbg_3_2w_p2_16bpp_line_) {
              prg_rbg_3_2w_p2_16bpp_line_ = compile_color_dot(
                S(a_prg_rbg_3_2w_p2_4bpp),
                prg_rbg_getcolor_16bpp_rbg,
                prg_generate_rbg_line_end);
            }
            CurrentPipeline=prg_rbg_3_2w_p2_16bpp_line_;
            break;
          }
          case 4: {
            if (!prg_rbg_3_2w_p2_32bpp_line_) {
              prg_rbg_3_2w_p2_32bpp_line_ = compile_color_dot(
                S(a_prg_rbg_3_2w_p2_4bpp),
                prg_rbg_getcolor_32bpp_rbg,
                prg_generate_rbg_line_end);
            }
            CurrentPipeline=prg_rbg_3_2w_p2_32bpp_line_;
            break;
          }
          }
        }
      }
      // ToDo: Copy Window Info
      //glBindBuffer(GL_SHADER_STORAGE_BUFFER, ssbo_window_);
      //glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, sizeof(vdp2WindowInfo)*(int(rbg->vres / rbg->rotate_mval_v) << rbg->info.hres_shift), (void*)rbg->info.pWinInfo);
      //glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 4, ssbo_window_);
    }

  }

  // no line color insersion
  else {
    if (rbg->rgb_type == 0 && (fixVdp2Regs->RPMD == 0 || (fixVdp2Regs->RPMD == 3 && (fixVdp2Regs->WCTLD & 0xA) == 0))) {
      if (rbg->info.isbitmap) {
        switch (rbg->info.colornumber) {
        case 0: {
          if (!prg_rbg_0_2w_bitmap_4bpp_) {
            prg_rbg_0_2w_bitmap_4bpp_ = compile_color_dot(
              S(a_prg_rbg_0_2w_bitmap),
              prg_rbg_getcolor_4bpp,
              prg_generate_rbg_end);
          }
          CurrentPipeline=prg_rbg_0_2w_bitmap_4bpp_;
          break;
        }
        case 1: { // SF3S1( Initial )
          if (!prg_rbg_0_2w_bitmap_8bpp_) {
            prg_rbg_0_2w_bitmap_8bpp_ = compile_color_dot(
              S(a_prg_rbg_0_2w_bitmap),
              prg_rbg_getcolor_8bpp,
              prg_generate_rbg_end);
          }
          CurrentPipeline=prg_rbg_0_2w_bitmap_8bpp_;
          break;
        }
        case 2: {
          if (!prg_rbg_0_2w_bitmap_16bpp_p_) {
            prg_rbg_0_2w_bitmap_16bpp_p_ = compile_color_dot(
              S(a_prg_rbg_0_2w_bitmap),
              prg_rbg_getcolor_16bpp_palette,
              prg_generate_rbg_end);
          }
          CurrentPipeline=prg_rbg_0_2w_bitmap_16bpp_p_;
          break;
        }
        case 3: { // NHL 97 Title, GRANDIA Title
          if (!prg_rbg_0_2w_bitmap_16bpp_) {
            prg_rbg_0_2w_bitmap_16bpp_ = compile_color_dot(
              S(a_prg_rbg_0_2w_bitmap),
              prg_rbg_getcolor_16bpp_rbg,
              prg_generate_rbg_end);
          }
          CurrentPipeline=prg_rbg_0_2w_bitmap_16bpp_;
          break;
        }
        case 4: {
          if (!prg_rbg_0_2w_bitmap_32bpp_) {
            prg_rbg_0_2w_bitmap_32bpp_ = compile_color_dot(
              S(a_prg_rbg_0_2w_bitmap),
              prg_rbg_getcolor_32bpp_rbg,
              prg_generate_rbg_end);
          }
          CurrentPipeline=prg_rbg_0_2w_bitmap_32bpp_;
          break;
        }
        }
      }
      else {
        if (rbg->info.patterndatasize == 1) {
          switch (rbg->info.colornumber) {
          case 0: { // Dead or Alive, Rediant Silver Gun, Diehard
            if (!prg_rbg_0_2w_p1_4bpp_) {
              prg_rbg_0_2w_p1_4bpp_ = compile_color_dot(
                S(a_prg_rbg_0_2w_p1_4bpp),
                prg_rbg_getcolor_4bpp,
                prg_generate_rbg_end);
            }
            CurrentPipeline=prg_rbg_0_2w_p1_4bpp_;
            break;
          }
          case 1: { // Sakatuku 2 ( Initial Setting ), Virtua Fighter 2, Virtual-on
            if (!prg_rbg_0_2w_p1_8bpp_) {
              prg_rbg_0_2w_p1_8bpp_ = compile_color_dot(
                S(a_prg_rbg_0_2w_p1_8bpp),
                prg_rbg_getcolor_8bpp,
                prg_generate_rbg_end);
            }
            CurrentPipeline=prg_rbg_0_2w_p1_8bpp_;
            break;
          }
          case 2: {
            if (!prg_rbg_0_2w_p1_16bpp_p_) {
              prg_rbg_0_2w_p1_16bpp_p_ = compile_color_dot(
                S(a_prg_rbg_0_2w_p1_4bpp),
                prg_rbg_getcolor_16bpp_palette,
                prg_generate_rbg_end);
            }
            CurrentPipeline=prg_rbg_0_2w_p1_16bpp_p_;
            break;
          }
          case 3: {
            if (!prg_rbg_0_2w_p1_16bpp_) {
              prg_rbg_0_2w_p1_16bpp_ = compile_color_dot(
                S(a_prg_rbg_0_2w_p1_4bpp),
                prg_rbg_getcolor_16bpp_rbg,
                prg_generate_rbg_end);
            }
            CurrentPipeline=prg_rbg_0_2w_p1_16bpp_;
            break;
          }
          case 4: {
            if (!prg_rbg_0_2w_p1_32bpp_) {
              prg_rbg_0_2w_p1_32bpp_ = compile_color_dot(
                S(a_prg_rbg_0_2w_p1_4bpp),
                prg_rbg_getcolor_32bpp_rbg,
                prg_generate_rbg_end);
            }
            CurrentPipeline=prg_rbg_0_2w_p1_32bpp_;
            break;
          }
          }
        }
        else {
          switch (rbg->info.colornumber) {
          case 0: {
            if (!prg_rbg_0_2w_p2_4bpp_) {
              prg_rbg_0_2w_p2_4bpp_ = compile_color_dot(
                S(a_prg_rbg_0_2w_p2_4bpp),
                prg_rbg_getcolor_4bpp,
                prg_generate_rbg_end);
            }
            CurrentPipeline=prg_rbg_0_2w_p2_4bpp_;
            break;
          }
          case 1: { // NHL97(In Game), BIOS 
            if (!prg_rbg_0_2w_p2_8bpp_) {
              prg_rbg_0_2w_p2_8bpp_ = compile_color_dot(
                S(a_prg_rbg_0_2w_p2_8bpp),
                prg_rbg_getcolor_8bpp,
                prg_generate_rbg_end);
            }
            CurrentPipeline=prg_rbg_0_2w_p2_8bpp_;
            break;
          }
          case 2: {
            if (!prg_rbg_0_2w_p2_16bpp_p_) {
              prg_rbg_0_2w_p2_16bpp_p_ = compile_color_dot(
                S(a_prg_rbg_0_2w_p2_4bpp),
                prg_rbg_getcolor_16bpp_palette,
                prg_generate_rbg_end);
            }
            CurrentPipeline=prg_rbg_0_2w_p2_16bpp_p_;
            break;
          }
          case 3: {
            if (!prg_rbg_0_2w_p2_16bpp_) {
              prg_rbg_0_2w_p2_16bpp_ = compile_color_dot(
                S(a_prg_rbg_0_2w_p2_4bpp),
                prg_rbg_getcolor_16bpp_rbg,
                prg_generate_rbg_end);
            }
            CurrentPipeline=prg_rbg_0_2w_p2_16bpp_;
            break;
          }
          case 4: {
            if (!prg_rbg_0_2w_p2_32bpp_) {
              prg_rbg_0_2w_p2_32bpp_ = compile_color_dot(
                S(a_prg_rbg_0_2w_p2_4bpp),
                prg_rbg_getcolor_32bpp_rbg,
                prg_generate_rbg_end);
            }
            CurrentPipeline=prg_rbg_0_2w_p2_32bpp_;
            break;
          }
          }
        }
      }
    }
    else if ((fixVdp2Regs->RPMD == 1 && rbg->rgb_type == 0) || rbg->rgb_type == 0x04) {
      if (rbg->info.isbitmap) {
        switch (rbg->info.colornumber) {
        case 0: {
          if (!prg_rbg_1_2w_bitmap_4bpp_) {
            prg_rbg_1_2w_bitmap_4bpp_ = compile_color_dot(
              S(a_prg_rbg_1_2w_bitmap),
              prg_rbg_getcolor_4bpp,
              prg_generate_rbg_end);
          }
          CurrentPipeline=prg_rbg_1_2w_bitmap_4bpp_;
          break;
        }
        case 1: {
          if (!prg_rbg_1_2w_bitmap_8bpp_) {
            prg_rbg_1_2w_bitmap_8bpp_ = compile_color_dot(
              S(a_prg_rbg_1_2w_bitmap),
              prg_rbg_getcolor_8bpp,
              prg_generate_rbg_end);
          }
          CurrentPipeline=prg_rbg_1_2w_bitmap_8bpp_;
          break;
        }
        case 2: {
          if (!prg_rbg_1_2w_bitmap_16bpp_p_) {
            prg_rbg_1_2w_bitmap_16bpp_p_ = compile_color_dot(
              S(a_prg_rbg_1_2w_bitmap),
              prg_rbg_getcolor_16bpp_palette,
              prg_generate_rbg_end);
          }
          CurrentPipeline=prg_rbg_1_2w_bitmap_16bpp_p_;
          break;
        }
        case 3: {
          if (!prg_rbg_1_2w_bitmap_16bpp_) {
            prg_rbg_1_2w_bitmap_16bpp_ = compile_color_dot(
              S(a_prg_rbg_1_2w_bitmap),
              prg_rbg_getcolor_16bpp_rbg,
              prg_generate_rbg_end);
          }
          CurrentPipeline=prg_rbg_1_2w_bitmap_16bpp_;
          break;
        }
        case 4: {
          if (!prg_rbg_1_2w_bitmap_32bpp_) {
            prg_rbg_1_2w_bitmap_32bpp_ = compile_color_dot(
              S(a_prg_rbg_1_2w_bitmap),
              prg_rbg_getcolor_32bpp_rbg,
              prg_generate_rbg_end);
          }
          CurrentPipeline=prg_rbg_1_2w_bitmap_32bpp_;
          break;
        }
        }
      }
      else {
        if (rbg->info.patterndatasize == 1) {
          switch (rbg->info.colornumber) {
          case 0: {
            if (!prg_rbg_1_2w_p1_4bpp_) {
              prg_rbg_1_2w_p1_4bpp_ = compile_color_dot(
                S(a_prg_rbg_1_2w_p1_4bpp),
                prg_rbg_getcolor_4bpp,
                prg_generate_rbg_end);
            }
            CurrentPipeline=prg_rbg_1_2w_p1_4bpp_;
            break;
          }
          case 1: {
            if (!prg_rbg_1_2w_p1_8bpp_) {
              prg_rbg_1_2w_p1_8bpp_ = compile_color_dot(
                S(a_prg_rbg_1_2w_p1_8bpp),
                prg_rbg_getcolor_8bpp,
                prg_generate_rbg_end);
            }
            CurrentPipeline=prg_rbg_1_2w_p1_8bpp_;
            break;
          }
          case 2: {
            if (!prg_rbg_1_2w_p1_16bpp_p_) {
              prg_rbg_1_2w_p1_16bpp_p_ = compile_color_dot(
                S(a_prg_rbg_1_2w_p1_4bpp),
                prg_rbg_getcolor_16bpp_palette,
                prg_generate_rbg_end);
            }
            CurrentPipeline=prg_rbg_1_2w_p1_16bpp_p_;
            break;
          }
          case 3: {
            if (!prg_rbg_1_2w_p1_16bpp_) {
              prg_rbg_1_2w_p1_16bpp_ = compile_color_dot(
                S(a_prg_rbg_1_2w_p1_4bpp),
                prg_rbg_getcolor_16bpp_rbg,
                prg_generate_rbg_end);
            }
            CurrentPipeline=prg_rbg_1_2w_p1_16bpp_;
            break;
          }
          case 4: {
            if (!prg_rbg_1_2w_p1_32bpp_) {
              prg_rbg_1_2w_p1_32bpp_ = compile_color_dot(
                S(a_prg_rbg_0_2w_p1_4bpp),
                prg_rbg_getcolor_32bpp_rbg,
                prg_generate_rbg_end);
            }
            CurrentPipeline=prg_rbg_1_2w_p1_32bpp_;
            break;
          }
          }
        }
        else {
          switch (rbg->info.colornumber) {
          case 0: {
            if (!prg_rbg_1_2w_p2_4bpp_) {
              prg_rbg_1_2w_p2_4bpp_ = compile_color_dot(
                S(a_prg_rbg_1_2w_p2_4bpp),
                prg_rbg_getcolor_4bpp,
                prg_generate_rbg_end);
            }
            CurrentPipeline=prg_rbg_1_2w_p2_4bpp_;
            break;
          }
          case 1: {
            if (!prg_rbg_1_2w_p2_8bpp_) {
              prg_rbg_1_2w_p2_8bpp_ = compile_color_dot(
                S(a_prg_rbg_1_2w_p2_8bpp),
                prg_rbg_getcolor_8bpp,
                prg_generate_rbg_end);
            }
            CurrentPipeline=prg_rbg_1_2w_p2_8bpp_;
            break;
          }
          case 2: {
            if (!prg_rbg_1_2w_p2_16bpp_p_) {
              prg_rbg_1_2w_p2_16bpp_p_ = compile_color_dot(
                S(a_prg_rbg_1_2w_p2_4bpp),
                prg_rbg_getcolor_16bpp_palette,
                prg_generate_rbg_end);
            }
            CurrentPipeline=prg_rbg_1_2w_p2_16bpp_p_;
            break;
          }
          case 3: {
            if (!prg_rbg_1_2w_p2_16bpp_) {
              prg_rbg_1_2w_p2_16bpp_ = compile_color_dot(
                S(a_prg_rbg_1_2w_p2_4bpp),
                prg_rbg_getcolor_16bpp_rbg,
                prg_generate_rbg_end);
            }
            CurrentPipeline=prg_rbg_1_2w_p2_16bpp_;
            break;
          }
          case 4: {
            if (!prg_rbg_1_2w_p2_32bpp_) {
              prg_rbg_1_2w_p2_32bpp_ = compile_color_dot(
                S(a_prg_rbg_1_2w_p2_4bpp),
                prg_rbg_getcolor_32bpp_rbg,
                prg_generate_rbg_end);
            }
            CurrentPipeline=prg_rbg_1_2w_p2_32bpp_;
            break;
          }
          }
        }
      }
    }
    else if (fixVdp2Regs->RPMD == 2) {
      if (rbg->info.isbitmap) {
        switch (rbg->info.colornumber) {
        case 0: {
          if (!prg_rbg_2_2w_bitmap_4bpp_) {
            prg_rbg_2_2w_bitmap_4bpp_ = compile_color_dot(
              S(a_prg_rbg_2_2w_bitmap),
              prg_rbg_getcolor_4bpp,
              prg_generate_rbg_end);
          }
          CurrentPipeline=prg_rbg_2_2w_bitmap_4bpp_;
          break;
        }
        case 1: {
          if (!prg_rbg_2_2w_bitmap_8bpp_) {
            prg_rbg_2_2w_bitmap_8bpp_ = compile_color_dot(
              S(a_prg_rbg_2_2w_bitmap),
              prg_rbg_getcolor_8bpp,
              prg_generate_rbg_end);
          }
          CurrentPipeline=prg_rbg_2_2w_bitmap_8bpp_;
          break;
        }
        case 2: {
          if (!prg_rbg_2_2w_bitmap_16bpp_p_) {
            prg_rbg_2_2w_bitmap_16bpp_p_ = compile_color_dot(
              S(a_prg_rbg_2_2w_bitmap),
              prg_rbg_getcolor_16bpp_palette,
              prg_generate_rbg_end);
          }
          CurrentPipeline=prg_rbg_2_2w_bitmap_16bpp_p_;
          break;
        }
        case 3: {
          if (!prg_rbg_2_2w_bitmap_16bpp_) {
            prg_rbg_2_2w_bitmap_16bpp_ = compile_color_dot(
              S(a_prg_rbg_2_2w_bitmap),
              prg_rbg_getcolor_16bpp_rbg,
              prg_generate_rbg_end);
          }
          CurrentPipeline=prg_rbg_2_2w_bitmap_16bpp_;
          break;
        }
        case 4: {
          if (!prg_rbg_2_2w_bitmap_32bpp_) {
            prg_rbg_2_2w_bitmap_32bpp_ = compile_color_dot(
              S(a_prg_rbg_2_2w_bitmap),
              prg_rbg_getcolor_32bpp_rbg,
              prg_generate_rbg_end);
          }
          CurrentPipeline=prg_rbg_2_2w_bitmap_32bpp_;
          break;
        }
        }

      }
      else {
        if (rbg->info.patterndatasize == 1) {
          switch (rbg->info.colornumber) {
          case 0: { // BlukSlash
            if (!prg_rbg_2_2w_p1_4bpp_) {
              prg_rbg_2_2w_p1_4bpp_ = compile_color_dot(
                S(a_prg_rbg_2_2w_p1_4bpp),
                prg_rbg_getcolor_4bpp,
                prg_generate_rbg_end);
            }
            CurrentPipeline=prg_rbg_2_2w_p1_4bpp_;
            break;
          }
          case 1: { // Panzer Dragoon Zwei, Toshiden(Title) ToDo: Sky bug
            if (!prg_rbg_2_2w_p1_8bpp_) {
              prg_rbg_2_2w_p1_8bpp_ = compile_color_dot(
                S(a_prg_rbg_2_2w_p1_8bpp),
                prg_rbg_getcolor_8bpp,
                prg_generate_rbg_end);
            }
            CurrentPipeline=prg_rbg_2_2w_p1_8bpp_;
            break;
          }
          case 2: {
            if (!prg_rbg_2_2w_p1_16bpp_p_) {
              prg_rbg_2_2w_p1_16bpp_p_ = compile_color_dot(
                S(a_prg_rbg_2_2w_p1_4bpp),
                prg_rbg_getcolor_16bpp_palette,
                prg_generate_rbg_end);
            }
            CurrentPipeline=prg_rbg_2_2w_p1_16bpp_p_;
            break;
          }
          case 3: {
            if (!prg_rbg_2_2w_p1_16bpp_) {
              prg_rbg_2_2w_p1_16bpp_ = compile_color_dot(
                S(a_prg_rbg_2_2w_p1_4bpp),
                prg_rbg_getcolor_16bpp_rbg,
                prg_generate_rbg_end);
            }
            CurrentPipeline=prg_rbg_2_2w_p1_16bpp_;
            break;
          }
          case 4: {
            if (!prg_rbg_2_2w_p1_32bpp_) {
              prg_rbg_2_2w_p1_32bpp_ = compile_color_dot(
                S(a_prg_rbg_2_2w_p1_4bpp),
                prg_rbg_getcolor_32bpp_rbg,
                prg_generate_rbg_end);
            }
            CurrentPipeline=prg_rbg_2_2w_p1_32bpp_;
            break;
          }
          }
        }
        else {
          switch (rbg->info.colornumber) {
          case 0: {
            if (!prg_rbg_2_2w_p2_4bpp_) {
              prg_rbg_2_2w_p2_4bpp_ = compile_color_dot(
                S(a_prg_rbg_2_2w_p2_4bpp),
                prg_rbg_getcolor_4bpp,
                prg_generate_rbg_end);
            }
            CurrentPipeline=prg_rbg_2_2w_p2_4bpp_;
            break;
          }
          case 1: {
            if (!prg_rbg_2_2w_p2_8bpp_) {
              prg_rbg_2_2w_p2_8bpp_ = compile_color_dot(
                S(a_prg_rbg_2_2w_p2_8bpp),
                prg_rbg_getcolor_8bpp,
                prg_generate_rbg_end);
            }
            CurrentPipeline=prg_rbg_2_2w_p2_8bpp_;
            break;
          }
          case 2: {
            if (!prg_rbg_2_2w_p2_16bpp_p_) {
              prg_rbg_2_2w_p2_16bpp_p_ = compile_color_dot(
                S(a_prg_rbg_2_2w_p2_4bpp),
                prg_rbg_getcolor_16bpp_palette,
                prg_generate_rbg_end);
            }
            CurrentPipeline=prg_rbg_2_2w_p2_16bpp_p_;
            break;
          }
          case 3: {
            if (!prg_rbg_2_2w_p2_16bpp_) {
              prg_rbg_2_2w_p2_16bpp_ = compile_color_dot(
                S(a_prg_rbg_2_2w_p2_4bpp),
                prg_rbg_getcolor_16bpp_rbg,
                prg_generate_rbg_end);
            }
            CurrentPipeline=prg_rbg_2_2w_p2_16bpp_;
            break;
          }
          case 4: {
            if (!prg_rbg_2_2w_p2_32bpp_) {
              prg_rbg_2_2w_p2_32bpp_ = compile_color_dot(
                S(a_prg_rbg_2_2w_p2_4bpp),
                prg_rbg_getcolor_32bpp_rbg,
                prg_generate_rbg_end);
            }
            CurrentPipeline=prg_rbg_2_2w_p2_32bpp_;
            break;
          }
          }
        }
      }
    }
    else if (fixVdp2Regs->RPMD == 3) {

      if (rbg->info.isbitmap) {
        switch (rbg->info.colornumber) {
        case 0: {
          if (!prg_rbg_3_2w_bitmap_4bpp_) {
            prg_rbg_3_2w_bitmap_4bpp_ = compile_color_dot(
              S(a_prg_rbg_3_2w_bitmap),
              prg_rbg_getcolor_4bpp,
              prg_generate_rbg_end);
          }
          CurrentPipeline=prg_rbg_3_2w_bitmap_4bpp_;
          break;
        }
        case 1: {
          if (!prg_rbg_3_2w_bitmap_8bpp_) {
            prg_rbg_3_2w_bitmap_8bpp_ = compile_color_dot(
              S(a_prg_rbg_3_2w_bitmap),
              prg_rbg_getcolor_8bpp,
              prg_generate_rbg_end);
          }
          CurrentPipeline=prg_rbg_3_2w_bitmap_8bpp_;
          break;
        }
        case 2: {
          if (!prg_rbg_3_2w_bitmap_16bpp_p_) {
            prg_rbg_3_2w_bitmap_16bpp_p_ = compile_color_dot(
              S(a_prg_rbg_3_2w_bitmap),
              prg_rbg_getcolor_16bpp_palette,
              prg_generate_rbg_end);
          }
          CurrentPipeline=prg_rbg_3_2w_bitmap_16bpp_p_;
          break;
        }
        case 3: {
          if (!prg_rbg_3_2w_bitmap_16bpp_) {
            prg_rbg_3_2w_bitmap_16bpp_ = compile_color_dot(
              S(a_prg_rbg_3_2w_bitmap),
              prg_rbg_getcolor_16bpp_rbg,
              prg_generate_rbg_end);
          }
          CurrentPipeline=prg_rbg_3_2w_bitmap_16bpp_;
          break;
        }
        case 4: {
          if (!prg_rbg_3_2w_bitmap_32bpp_) {
            prg_rbg_3_2w_bitmap_32bpp_ = compile_color_dot(
              S(a_prg_rbg_3_2w_bitmap),
              prg_rbg_getcolor_32bpp_rbg,
              prg_generate_rbg_end);
          }
          CurrentPipeline=prg_rbg_3_2w_bitmap_32bpp_;
          break;
        }
        }

      }
      else {
        if (rbg->info.patterndatasize == 1) {
          switch (rbg->info.colornumber) {
          case 0: {
            if (!prg_rbg_3_2w_p1_4bpp_) {
              prg_rbg_3_2w_p1_4bpp_ = compile_color_dot(
                S(a_prg_rbg_3_2w_p1_4bpp),
                prg_rbg_getcolor_4bpp,
                prg_generate_rbg_end);
            }
            CurrentPipeline=prg_rbg_3_2w_p1_4bpp_;
            break;
          }
          case 1: { // Final Fight Revenge, Grandia main
            if (!prg_rbg_3_2w_p1_8bpp_) {
              prg_rbg_3_2w_p1_8bpp_ = compile_color_dot(
                S(a_prg_rbg_3_2w_p1_8bpp),
                prg_rbg_getcolor_8bpp,
                prg_generate_rbg_end);
            }
            CurrentPipeline=prg_rbg_3_2w_p1_8bpp_;
            break;
          }
          case 2: {
            if (!prg_rbg_3_2w_p1_16bpp_p_) {
              prg_rbg_3_2w_p1_16bpp_p_ = compile_color_dot(
                S(a_prg_rbg_3_2w_p1_4bpp),
                prg_rbg_getcolor_16bpp_palette,
                prg_generate_rbg_end);
            }
            CurrentPipeline=prg_rbg_3_2w_p1_16bpp_p_;
            break;
          }
          case 3: { // Power Drift
            if (!prg_rbg_3_2w_p1_16bpp_) {
              prg_rbg_3_2w_p1_16bpp_ = compile_color_dot(
                S(a_prg_rbg_3_2w_p1_4bpp),
                prg_rbg_getcolor_16bpp_rbg,
                prg_generate_rbg_end);
            }
            CurrentPipeline=prg_rbg_3_2w_p1_16bpp_;
            break;
          }
          case 4: {
            if (!prg_rbg_3_2w_p1_32bpp_) {
              prg_rbg_3_2w_p1_32bpp_ = compile_color_dot(
                S(a_prg_rbg_3_2w_p1_4bpp),
                prg_rbg_getcolor_32bpp_rbg,
                prg_generate_rbg_end);
            }
            CurrentPipeline=prg_rbg_3_2w_p1_32bpp_;
            break;
          }
          }
        }
        else {
          switch (rbg->info.colornumber) {
          case 0: {
            if (!prg_rbg_3_2w_p2_4bpp_) {
              prg_rbg_3_2w_p2_4bpp_ = compile_color_dot(
                S(a_prg_rbg_3_2w_p2_4bpp),
                prg_rbg_getcolor_4bpp,
                prg_generate_rbg_end);
            }
            CurrentPipeline=prg_rbg_3_2w_p2_4bpp_;
            break;
          }
          case 1: {
            if (!prg_rbg_3_2w_p2_8bpp_) {
              prg_rbg_3_2w_p2_8bpp_ = compile_color_dot(
                S(a_prg_rbg_3_2w_p2_8bpp),
                prg_rbg_getcolor_8bpp,
                prg_generate_rbg_end);
            }
            CurrentPipeline=prg_rbg_3_2w_p2_8bpp_;
            break;
          }
          case 2: {
            if (!prg_rbg_3_2w_p2_16bpp_p_) {
              prg_rbg_3_2w_p2_16bpp_p_ = compile_color_dot(
                S(a_prg_rbg_3_2w_p2_4bpp),
                prg_rbg_getcolor_16bpp_palette,
                prg_generate_rbg_end);
            }
            CurrentPipeline=prg_rbg_3_2w_p2_16bpp_p_;
            break;
          }
          case 3: {
            if (!prg_rbg_3_2w_p2_16bpp_) {
              prg_rbg_3_2w_p2_16bpp_ = compile_color_dot(
                S(a_prg_rbg_3_2w_p2_4bpp),
                prg_rbg_getcolor_16bpp_rbg,
                prg_generate_rbg_end);
            }
            CurrentPipeline=prg_rbg_3_2w_p2_16bpp_;
            break;
          }
          case 4: {
            if (!prg_rbg_3_2w_p2_32bpp_) {
              prg_rbg_3_2w_p2_32bpp_ = compile_color_dot(
                S(a_prg_rbg_3_2w_p2_4bpp),
                prg_rbg_getcolor_32bpp_rbg,
                prg_generate_rbg_end);
            }
            CurrentPipeline=prg_rbg_3_2w_p2_32bpp_;
            break;
          }
          }
        }
      }
      // ToDo: Copy Window Info
      //glBindBuffer(GL_SHADER_STORAGE_BUFFER, ssbo_window_);
      //glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, sizeof(vdp2WindowInfo)*(int(rbg->vres / rbg->rotate_mval_v) << rbg->info.hres_shift), (void*)rbg->info.pWinInfo);
      //glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 4, ssbo_window_);
    }
  }



  const auto rbg_t0 = std::chrono::steady_clock::now();

  void* data;
  if (rbg->info.pWinInfo != nullptr) {
    int wsize = sizeof(vdp2WindowInfo)*(int(rbg->vres / rbg->rotate_mval_v) << rbg->info.hres_shift);
    data = d.mapMemory(ssbo_window_.mem, 0, wsize);
    memcpy(data, (void*)rbg->info.pWinInfo, wsize);
    d.unmapMemory(ssbo_window_.mem);
  }

  data = d.mapMemory(ssbo_vram_.mem, 0, 0x80000);
  memcpy(data, Vdp2RamRender, 0x80000);
  d.unmapMemory(ssbo_vram_.mem);

  if (rbg->info.specialcolormode == 3 || paraa.k_mem_type != 0 || parab.k_mem_type != 0) {
    data = d.mapMemory(ssbo_cram_.mem, 0, 0x1000);
    memcpy(data, Vdp2ColorRam, 0x1000);
    d.unmapMemory(ssbo_cram_.mem);
  }

  int asize = getAllainedSize(sizeof(vdp2rotationparameter_struct));
  data = d.mapMemory(ssbo_paraA_.mem, 0, asize*2);
  memcpy(data, &paraa, sizeof(vdp2rotationparameter_struct) );
  memcpy(((char*)data + sizeof(vdp2rotationparameter_struct)), &parab, sizeof(vdp2rotationparameter_struct));
  d.unmapMemory(ssbo_paraA_.mem);

  rbgUniformParam->hres_scale = 1.0 / rbg->rotate_mval_h;
  rbgUniformParam->vres_scale = 1.0 / rbg->rotate_mval_v;
  rbgUniformParam->cellw = rbg->info.cellw;
  rbgUniformParam->cellh = rbg->info.cellh;
  rbgUniformParam->paladdr_ = rbg->info.paladdr;
  rbgUniformParam->pagesize = rbg->pagesize;
  rbgUniformParam->patternshift = rbg->patternshift;
  rbgUniformParam->planew = rbg->info.planew;
  rbgUniformParam->pagewh = rbg->info.pagewh;
  rbgUniformParam->patterndatasize = rbg->info.patterndatasize;
  rbgUniformParam->supplementdata = rbg->info.supplementdata;
  rbgUniformParam->auxmode = rbg->info.auxmode;
  rbgUniformParam->patternwh = rbg->info.patternwh;
  rbgUniformParam->coloroffset = rbg->info.coloroffset;
  rbgUniformParam->transparencyenable = rbg->info.transparencyenable;
  rbgUniformParam->specialcolormode = rbg->info.specialcolormode;
  rbgUniformParam->specialcolorfunction = rbg->info.specialcolorfunction;
  rbgUniformParam->specialcode = rbg->info.specialcode;
  rbgUniformParam->colornumber = rbg->info.colornumber;
  rbgUniformParam->window_area_mode = rbg->info.WindwAreaMode;
  rbgUniformParam->alpha_ = (float)rbg->info.alpha / 255.0f;
  rbgUniformParam->specialprimode = rbg->info.specialprimode;
  rbgUniformParam->priority = rbg->info.priority;

  if (Vdp2Internal.ColorMode < 2) {
    rbgUniformParam->cram_shift = 1;
  }
  else {
    rbgUniformParam->cram_shift = 2;
  }
  rbgUniformParam->hires_shift = rbg->info.hres_shift;

  data = d.mapMemory(rbgUniform.mem, 0, sizeof(*rbgUniformParam));
  memcpy(data, rbgUniformParam, sizeof(*rbgUniformParam));
  d.unmapMemory(rbgUniform.mem);

  const auto rbg_t1 = std::chrono::steady_clock::now();
  /* Only our own previous submission, not the queue: see the fence's comment in
     RBGGeneratorVulkan.h.  It reads the buffers refilled above and the command
     buffer reused below. */
  if (fence) {
    d.waitForFences(fence, VK_TRUE, UINT64_MAX);
    d.resetFences(fence);
  }
  const auto rbg_t2 = std::chrono::steady_clock::now();

  //vk::CommandBufferUsageFlagBits::eSimultaneousUse

  updateDescriptorSets(texindex);

  auto c = vk::CommandBuffer(command);
  c.begin({ vk::CommandBufferUsageFlagBits::eOneTimeSubmit});
  
  vk::ImageMemoryBarrier barrierBegin;
  barrierBegin.oldLayout = vk::ImageLayout::eShaderReadOnlyOptimal;
  barrierBegin.newLayout = vk::ImageLayout::eGeneral;
  barrierBegin.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  barrierBegin.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  barrierBegin.image = tex_surface[texindex].image;
  barrierBegin.subresourceRange.aspectMask = vk::ImageAspectFlagBits::eColor;
  barrierBegin.subresourceRange.baseMipLevel = 0;
  barrierBegin.subresourceRange.levelCount = 1;
  barrierBegin.subresourceRange.baseArrayLayer = 0;
  barrierBegin.subresourceRange.layerCount = 1;
  barrierBegin.srcAccessMask = vk::AccessFlagBits::eShaderRead;
  barrierBegin.dstAccessMask = vk::AccessFlags();

  c.pipelineBarrier(
    vk::PipelineStageFlagBits::eComputeShader,
    vk::PipelineStageFlagBits::eComputeShader,
    vk::DependencyFlags(),
    0, nullptr,
    0, nullptr,
    1, &barrierBegin);
  

  c.bindPipeline(vk::PipelineBindPoint::eCompute, CurrentPipeline);
  c.bindDescriptorSets(vk::PipelineBindPoint::eCompute, pipelineLayout, 0, descriptorSet, nullptr);
  c.dispatch(tex_width_ / 16, tex_height_ / 16, 1);

  vk::ImageMemoryBarrier barrier;
  barrier.oldLayout = vk::ImageLayout::eGeneral;
  barrier.newLayout = vk::ImageLayout::eShaderReadOnlyOptimal;
  barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  barrier.image = tex_surface[texindex].image;
  barrier.subresourceRange.aspectMask = vk::ImageAspectFlagBits::eColor;
  barrier.subresourceRange.baseMipLevel = 0;
  barrier.subresourceRange.levelCount = 1;
  barrier.subresourceRange.baseArrayLayer = 0;
  barrier.subresourceRange.layerCount = 1;
  barrier.srcAccessMask = vk::AccessFlags();
  barrier.dstAccessMask = vk::AccessFlagBits::eShaderRead;

  c.pipelineBarrier(
    vk::PipelineStageFlagBits::eComputeShader,
    vk::PipelineStageFlagBits::eComputeShader,
    vk::DependencyFlags(),
    0, nullptr,
    0, nullptr,
    1, &barrier);

  c.end();
    
  static const std::vector<vk::PipelineStageFlags> waitStages{ vk::PipelineStageFlagBits::eComputeShader };
  // Submit compute commands
  vk::SubmitInfo computeSubmitInfo;
  computeSubmitInfo.commandBufferCount = 1;
  computeSubmitInfo.pCommandBuffers = &c;
  //computeSubmitInfo.waitSemaphoreCount = 1;
  //computeSubmitInfo.pWaitSemaphores = &semaphores.ready;
  //computeSubmitInfo.pWaitDstStageMask = waitStages.data();
  computeSubmitInfo.signalSemaphoreCount = 1;
  computeSubmitInfo.pSignalSemaphores = &semaphores.complete[texindex];
  tex_surface[texindex].rendered = true;
#ifdef __LIBRETRO__
  /* The queue is the front end's: libretro_vulkan.h requires the core to take
     its lock for any submission of its own. */
  yabLibretroVkQueueSubmit(static_cast<VkQueue>(queue), 1,
                           &static_cast<const VkSubmitInfo &>(computeSubmitInfo), fence);
#else
  queue.submit(computeSubmitInfo, fence);
#endif
  const auto rbg_t3 = std::chrono::steady_clock::now();
  LOG_DEBUG("rbg: update copy=%.3f wait=%.3f submit=%.3f ms",
            std::chrono::duration<double, std::milli>(rbg_t1 - rbg_t0).count(),
            std::chrono::duration<double, std::milli>(rbg_t2 - rbg_t1).count(),
            std::chrono::duration<double, std::milli>(rbg_t3 - rbg_t2).count());
  
  
  //vulkan->transitionImageLayout(VkImage(tex_surface[0].image), 
  //  VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);

  }

VkImageView RBGGeneratorVulkan::getTexture(int id) {
  return static_cast<VkImageView>(tex_surface[id].view);
}

void RBGGeneratorVulkan::onFinish() {

/*
  if (tex_surface[0].rendered) {
    vulkan->transitionImageLayout(VkImage(tex_surface[0].image),
      VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL);
    tex_surface[0].rendered = false;
  }

  if (tex_surface[1].rendered) {
    vulkan->transitionImageLayout(VkImage(tex_surface[1].image),
      VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL);
    tex_surface[1].rendered = false;
  }
*/
}

#endif

RBGGenerator * RBGGenerator::instance_ = nullptr;

extern "C" {
  void RBGGenerator_init(int width, int height) {
    if (_Ygl->rbg_use_compute_shader == 0) return;

    RBGGenerator * instance = RBGGenerator::getInstance();
    instance->init(width, height);
  }
  void RBGGenerator_resize(int width, int height) {
    if (_Ygl->rbg_use_compute_shader == 0) return;

    RBGGenerator * instance = RBGGenerator::getInstance();
    instance->resize(width, height);
  }
  void RBGGenerator_update(RBGDrawInfo * rbg) {
    if (_Ygl->rbg_use_compute_shader == 0) return;

    RBGGenerator * instance = RBGGenerator::getInstance();
    instance->update(rbg);
  }
  GLuint RBGGenerator_getTexture(int id) {
    if (_Ygl->rbg_use_compute_shader == 0) return 0;

    RBGGenerator * instance = RBGGenerator::getInstance();
    return instance->getTexture(id);
  }
  void RBGGenerator_onFinish() {

    if (_Ygl->rbg_use_compute_shader == 0) return;
    RBGGenerator * instance = RBGGenerator::getInstance();
    instance->onFinish();
  }
}


