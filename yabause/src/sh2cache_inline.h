/*
   Inline cache hit lookup shared by the full read entry points and the
   dynarec cache accessors.  Kept out of sh2cache.h so only the two users see
   the layout constants and the lookup code.
*/

#ifndef SH2CACHE_INLINE_H
#define SH2CACHE_INLINE_H

#include "core.h"
#include "memory.h"
#include "sh2cache.h"

#if defined(__x86_64__) || defined(_M_X64)
#include <emmintrin.h>
#if defined(_MSC_VER)
#include <intrin.h>
#endif
#endif

#define AREA_MASK (0xE0000000u)
#define TAG_MASK (0x1FFFFC00)
#define ENTRY_MASK (0x000003F0)
#define ENTRY_SHIFT (4)
#define LINE_MASK (0x0000000F)

#ifdef CACHE_STATICS
#define CACHE_HIT_STAT() cache_stats_read_hit()
#define CACHE_WRITE_STAT(hit) cache_stats_write(hit)
#else
#define CACHE_HIT_STAT() ((void)0)
#define CACHE_WRITE_STAT(hit) ((void)0)
#endif

/* Packed as and_mask | or_mask << 8: one table load when the way is dynamic. */
static const u32 lru_upd[4] = {
  0x0007u, 0x2019u, 0x142Au, 0x0B34u
};

static INLINE void update_lru(int way, u32 *lru)
{
  const u32 upd = lru_upd[way];
  *lru = ((*lru) & (upd & 0xFFu)) | (upd >> 8);
}

static INLINE int cache_find_way_entry(cache_enty *ca, u32 entry, u32 tagaddr)
{
  if (ca->way[entry].tag[3] == tagaddr) return 3;
  if (ca->way[entry].tag[2] == tagaddr) return 2;
  if (ca->way[entry].tag[1] == tagaddr) return 1;
  if (ca->way[entry].tag[0] == tagaddr) return 0;
  return -1;
}

#if defined(__x86_64__) || defined(_M_X64)
static INLINE int cache_find_way_entry_sse(cache_enty *ca, u32 entry, u32 tagaddr)
{
  const __m128i tags = _mm_loadu_si128((const __m128i *)ca->way[entry].tag);
  const __m128i eq = _mm_cmpeq_epi32(tags, _mm_set1_epi32((int)tagaddr));
  const u32 mask = (u32)_mm_movemask_ps(_mm_castsi128_ps(eq));
  if (mask == 0)
    return -1;
#if defined(_MSC_VER)
  unsigned long idx;
  _BitScanReverse(&idx, mask);
  return (int)idx;
#else
  return 31 - __builtin_clz(mask);
#endif
}
#endif

/* The lookup itself assumes the caller checked enable, area and alignment.
   Each way's hit path is kept inline: checking ways in order and jumping to a
   shared tail costs two taken branches on the common hit path. */
#ifdef COHERENCY_CHECK
#define CACHE_COH_B(W) do { \
  u8 real = MappedMemoryReadByteNocache(addr, NULL); \
  if (real != rtn) \
    LOG("[SH2-%s] %d Cache coherency ERROR 1 %08X %d:%d:%d cache = %02X real = %02X\n", CurrentSH2->isslave ? "S" : "M", CurrentSH2->cycles, addr, entry, (W), line, rtn, real); \
} while (0)
#define CACHE_COH_W(W) do { \
  u16 real = MappedMemoryReadWordNocache(addr, NULL); \
  if (real != rtn) \
    LOG("[SH2-%s] %d Cache coherency ERROR 2 %08X %d:%d:%d cache = %04X real = %04X\n", CurrentSH2->isslave ? "S" : "M", CurrentSH2->cycles, addr, entry, (W), line, rtn, real); \
} while (0)
#define CACHE_COH_L(W) do { \
  u32 real = MappedMemoryReadLongNocache(addr, NULL); \
  if (real != rtn) \
    LOG("[SH2-%s] %d Cache coherency ERROR 4 %08X %d:%d:%d cache = %08X real = %08X\n", CurrentSH2->isslave ? "S" : "M", CurrentSH2->cycles, addr, entry, (W), line, rtn, real); \
} while (0)
#else
#define CACHE_COH_B(W) ((void)0)
#define CACHE_COH_W(W) ((void)0)
#define CACHE_COH_L(W) ((void)0)
#endif

#define CACHE_HIT_RETURN_B(W) do { \
  CACHE_HIT_STAT(); \
  update_lru((W), &ca->lru[entry]); \
  const u8 rtn = ca->way[entry].data[(W)][line]; \
  CACHE_COH_B(W); \
  *out = rtn; \
  return 1; \
} while (0)

#define CACHE_HIT_RETURN_W(W) do { \
  CACHE_HIT_STAT(); \
  update_lru((W), &ca->lru[entry]); \
  const u16 rtn = BSWAP16L(*(u16 *)(&ca->way[entry].data[(W)][line])); \
  CACHE_COH_W(W); \
  *out = rtn; \
  return 1; \
} while (0)

#define CACHE_HIT_RETURN_L(W) do { \
  CACHE_HIT_STAT(); \
  update_lru((W), &ca->lru[entry]); \
  const u32 rtn = BSWAP32(*(u32 *)(&ca->way[entry].data[(W)][line])); \
  CACHE_COH_L(W); \
  *out = rtn; \
  return 1; \
} while (0)

static INLINE int cache_lookup_hit_b(cache_enty *ca, u32 addr, u8 *out)
{
  const u32 tagaddr = (addr & TAG_MASK) | 0x02;
  const u32 entry = (addr & ENTRY_MASK) >> ENTRY_SHIFT;
  const u32 line = addr & LINE_MASK;
#if defined(__x86_64__) || defined(_M_X64)
  const int way = cache_find_way_entry_sse(ca, entry, tagaddr);
  if (way < 0)
    return 0;
  CACHE_HIT_STAT();
  update_lru(way, &ca->lru[entry]);
  const u8 rtn = ca->way[entry].data[way][line];
  CACHE_COH_B(way);
  *out = rtn;
  return 1;
#else
  if (ca->way[entry].tag[3] == tagaddr) CACHE_HIT_RETURN_B(3);
  if (ca->way[entry].tag[2] == tagaddr) CACHE_HIT_RETURN_B(2);
  if (ca->way[entry].tag[1] == tagaddr) CACHE_HIT_RETURN_B(1);
  if (ca->way[entry].tag[0] == tagaddr) CACHE_HIT_RETURN_B(0);
  return 0;
#endif
}

static INLINE int cache_lookup_hit_w(cache_enty *ca, u32 addr, u16 *out)
{
  const u32 tagaddr = (addr & TAG_MASK) | 0x02;
  const u32 entry = (addr & ENTRY_MASK) >> ENTRY_SHIFT;
  const u32 line = addr & LINE_MASK;
#if defined(__x86_64__) || defined(_M_X64)
  const int way = cache_find_way_entry_sse(ca, entry, tagaddr);
  if (way < 0)
    return 0;
  CACHE_HIT_STAT();
  update_lru(way, &ca->lru[entry]);
  const u16 rtn = BSWAP16L(*(u16 *)(&ca->way[entry].data[way][line]));
  CACHE_COH_W(way);
  *out = rtn;
  return 1;
#else
  if (ca->way[entry].tag[3] == tagaddr) CACHE_HIT_RETURN_W(3);
  if (ca->way[entry].tag[2] == tagaddr) CACHE_HIT_RETURN_W(2);
  if (ca->way[entry].tag[1] == tagaddr) CACHE_HIT_RETURN_W(1);
  if (ca->way[entry].tag[0] == tagaddr) CACHE_HIT_RETURN_W(0);
  return 0;
#endif
}

static INLINE int cache_lookup_hit_l(cache_enty *ca, u32 addr, u32 *out)
{
  const u32 tagaddr = (addr & TAG_MASK) | 0x02;
  const u32 entry = (addr & ENTRY_MASK) >> ENTRY_SHIFT;
  const u32 line = addr & LINE_MASK;
#if defined(__x86_64__) || defined(_M_X64)
  const int way = cache_find_way_entry_sse(ca, entry, tagaddr);
  if (way < 0)
    return 0;
  CACHE_HIT_STAT();
  update_lru(way, &ca->lru[entry]);
  const u32 rtn = BSWAP32(*(u32 *)(&ca->way[entry].data[way][line]));
  CACHE_COH_L(way);
  *out = rtn;
  return 1;
#else
  if (ca->way[entry].tag[3] == tagaddr) CACHE_HIT_RETURN_L(3);
  if (ca->way[entry].tag[2] == tagaddr) CACHE_HIT_RETURN_L(2);
  if (ca->way[entry].tag[1] == tagaddr) CACHE_HIT_RETURN_L(1);
  if (ca->way[entry].tag[0] == tagaddr) CACHE_HIT_RETURN_L(0);
  return 0;
#endif
}

#undef CACHE_HIT_RETURN_B
#undef CACHE_HIT_RETURN_W
#undef CACHE_HIT_RETURN_L
#undef CACHE_COH_B
#undef CACHE_COH_W
#undef CACHE_COH_L

/* Dynarec fast path: checks the cacheable area and alignment before looking
   up the line.  A miss returns 0 so the caller can run the full accessor. */
static INLINE int cache_memory_hit_b(cache_enty *ca, u32 addr, u8 *out)
{
  if (ca->enable == 0 || (addr & AREA_MASK))
    return 0;
  return cache_lookup_hit_b(ca, addr, out);
}

static INLINE int cache_memory_hit_w(cache_enty *ca, u32 addr, u16 *out)
{
  if (ca->enable == 0 || (addr & AREA_MASK) || (addr & 0x01))
    return 0;
  return cache_lookup_hit_w(ca, addr, out);
}

static INLINE int cache_memory_hit_l(cache_enty *ca, u32 addr, u32 *out)
{
  if (ca->enable == 0 || (addr & AREA_MASK) || (addr & 0x03))
    return 0;
  return cache_lookup_hit_l(ca, addr, out);
}

/* Write-through cache update: on a tag hit replace the line data and refresh
   LRU, on a miss leave the cache untouched.  Callers write memory themselves. */
#if defined(__x86_64__) || defined(_M_X64)
#define CACHE_FIND_WAY_FOR_WRITE(ca, entry, tagaddr) cache_find_way_entry_sse((ca), (entry), (tagaddr))
#else
#define CACHE_FIND_WAY_FOR_WRITE(ca, entry, tagaddr) cache_find_way_entry((ca), (entry), (tagaddr))
#endif

static INLINE int cache_lookup_write_b(cache_enty *ca, u32 addr, u8 val)
{
  const u32 tagaddr = (addr & TAG_MASK) | 0x02;
  const u32 entry = (addr & ENTRY_MASK) >> ENTRY_SHIFT;
  int way = CACHE_FIND_WAY_FOR_WRITE(ca, entry, tagaddr);
  CACHE_WRITE_STAT(way >= 0);
  if (way < 0)
    return 0;
  ca->way[entry].data[way][(addr & LINE_MASK)] = val;
  update_lru(way, &ca->lru[entry]);
  return 1;
}

static INLINE int cache_lookup_write_w(cache_enty *ca, u32 addr, u16 val)
{
  const u32 tagaddr = (addr & TAG_MASK) | 0x02;
  const u32 entry = (addr & ENTRY_MASK) >> ENTRY_SHIFT;
  int way = CACHE_FIND_WAY_FOR_WRITE(ca, entry, tagaddr);
  CACHE_WRITE_STAT(way >= 0);
  if (way < 0)
    return 0;
  *(u16 *)(&ca->way[entry].data[way][(addr & LINE_MASK)]) = BSWAP16L(val);
  update_lru(way, &ca->lru[entry]);
  return 1;
}

static INLINE int cache_lookup_write_l(cache_enty *ca, u32 addr, u32 val)
{
  const u32 tagaddr = (addr & TAG_MASK) | 0x02;
  const u32 entry = (addr & ENTRY_MASK) >> ENTRY_SHIFT;
  int way = CACHE_FIND_WAY_FOR_WRITE(ca, entry, tagaddr);
  CACHE_WRITE_STAT(way >= 0);
  if (way < 0)
    return 0;
  *(u32 *)(&ca->way[entry].data[way][(addr & LINE_MASK)]) = BSWAP32(val);
  update_lru(way, &ca->lru[entry]);
  return 1;
}

#undef CACHE_FIND_WAY_FOR_WRITE

#endif /* SH2CACHE_INLINE_H */
