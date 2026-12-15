/* Adaptive subdivision of VDP1 quads: the decision shared by the GLES renderer
   (ygles.c) and the Vulkan renderer (vulkan/Vdp1Renderer.cpp).  Both used to
   carry their own copy of these helpers; the copies are only correct while they
   stay identical, and the Vulkan path must draw the same grid GLES draws.

   PERSPECTIVE_CORRECTION_PLAIN is the pre-1.6.4 behaviour: a quad is subdivided
   only when two of its corners coincide.  A triangle encoded as such a quad
   would otherwise lose half of its texture (one of the two split triangles has
   no area and the other is stretched over the whole quad).

   PERSPECTIVE_CORRECTION also subdivides a flat-shaded textured quad whose
   distortion A-B+C-D exceeds VDP1_TESS_FORM_PIX pixels, because VDP1
   interpolates bilinearly between the two opposite edges while a two-triangle
   split follows the diagonal (stripes on long surfaces).

   CPU_TESSERATION subdivides every quad.  The grid size is size-based, with a
   floor of two cells for textured quads and a distortion floor of
   ceil(sqrt(|A-B+C-D|/2)) cells (error per cell falls with 1/n^2), capped at
   YGL_TESS_MAX. */
#ifndef VDP1_TESS_H
#define VDP1_TESS_H

#include <math.h>
#include "ygl.h"          /* YglSprite, POLYGONMODE, YGL_TESS_MAX/COUNT */

#define VDP1_TESS_FORM_PIX 2.0f

static inline int Vdp1TessIsDegenerate(const float *p)
{
  if ((p[0] == p[2]) && (p[1] == p[3])) return 1;
  if ((p[2] == p[4]) && (p[3] == p[5])) return 1;
  if ((p[4] == p[6]) && (p[5] == p[7])) return 1;
  if ((p[6] == p[0]) && (p[7] == p[1])) return 1;
  return 0;
}

/* area of the quad, Gauss trapezoid formula */
static inline float Vdp1TessArea(const float *v)
{
  float area = 0.0f;
  int j = 3;
  for (int i = 0; i < 4; i++) {
    area += (v[j * 2] + v[i * 2]) * (v[j * 2 + 1] - v[i * 2 + 1]);
    j = i;
  }
  return fabsf(area) * 0.5f;
}

/* longest edge of the quad */
static inline float Vdp1TessMaxEdge(const float *v)
{
  float maxLength = 0.0f;
  for (int i = 0; i < 4; i++) {
    int next = (i + 1) % 4;
    float dx = v[next * 2] - v[i * 2];
    float dy = v[next * 2 + 1] - v[i * 2 + 1];
    float length = sqrtf(dx * dx + dy * dy);
    if (length > maxLength) maxLength = length;
  }
  return maxLength;
}

/* 1 / 2 / 4 / 8 subdivisions depending on size */
static inline int Vdp1TessOptimal(const float *v)
{
  const float area    = Vdp1TessArea(v);
  const float maxEdge = Vdp1TessMaxEdge(v);
  int tessCount;

  if (area > 10000.0f || maxEdge > 256.0f)     tessCount = 8;
  else if (area > 1000.0f || maxEdge > 64.0f)  tessCount = 4;
  else if (area > 100.0f || maxEdge > 16.0f)   tessCount = 2;
  else                                         tessCount = 1;
  if (tessCount < 1) tessCount = 1;
  return tessCount;
}

/* Distortion of a quad from a parallelogram: A - B + C - D.  Only flat-shaded
   textured sprites are affected; gouraud quads hide it and a 1x1 tile has no
   texture to stretch. */
static inline int Vdp1TessFormNeeded(const YglSprite *s, int has_colors)
{
  if (has_colors || s->dst != 1 || (s->w <= 1 && s->h <= 1)) return 0;
  { const float *v = s->vertices;
    const float ex = v[0] - v[2] + v[4] - v[6];
    const float ey = v[1] - v[3] + v[5] - v[7];
    return (ex * ex + ey * ey > VDP1_TESS_FORM_PIX * VDP1_TESS_FORM_PIX); }
}

/* ceil(sqrt(|A-B+C-D| / 2)) cells keep the bilinear error of one cell under
   half a pixel. */
static inline int Vdp1TessFloor(const float *v)
{
  const float ex = v[0] - v[2] + v[4] - v[6];
  const float ey = v[1] - v[3] + v[5] - v[7];
  int nmin = (int)ceilf(sqrtf(sqrtf(ex * ex + ey * ey) * 0.5f));
  if (nmin > YGL_TESS_MAX) nmin = YGL_TESS_MAX;
  return nmin;
}

/* Grid size for this quad; 1 means "draw it as the plain two-triangle quad".
   The caller routes GPU_TESSERATION to its own path, so returning 1 here is
   only a safeguard. */
static inline int Vdp1TessGridSize(const YglSprite *s, int has_colors, POLYGONMODE mode)
{
  const int degenerate = Vdp1TessIsDegenerate(s->vertices);
  const int flat = (s->w <= 1 && s->h <= 1);
  const int distorted = (mode == PERSPECTIVE_CORRECTION)
                        ? Vdp1TessFormNeeded(s, has_colors) : 0;
  int tess;

  if (mode == GPU_TESSERATION) return 1;
  if (mode != CPU_TESSERATION && !degenerate && !distorted) return 1;

  if (flat) {
    tess = has_colors ? 2 : 1;             /* constant texture: nothing to fix */
  } else {
    tess = Vdp1TessOptimal(s->vertices);
    if (tess < 2) tess = 2;                /* textured: avoid the 1<->2 flicker */
  }

  if (mode == PERSPECTIVE_CORRECTION_PLAIN) {
    /* Pre-1.6.4 grid: size-based only, no distortion floor. */
  } else if (distorted) {
    const int nmin = Vdp1TessFloor(s->vertices);
    tess = (nmin < 2) ? 2 : nmin;
  } else {
    const int nmin = Vdp1TessFloor(s->vertices);
    if (tess < nmin) tess = nmin;
  }
  return tess;
}

#endif
