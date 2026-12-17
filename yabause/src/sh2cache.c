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

/*! \file sh2cache.c
\brief SH2 internal cache operations FIL0016332.PDF section 8
*/

#ifdef PSP
#include <stdint.h>
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <ctype.h>

#include "memory.h"
#include "yabause.h"
#include "sh2cache.h"
#include "sh2core.h"

#include "debug.h"
#include "sh2cache_inline.h"

#define CACHE_USE ((u32)0x00 << 29)
#define CACHE_THROUGH ((u32)0x01 << 29)
#define CACHE_PURGE ((u32)0x02 << 29)
#define CACHE_ADDRES_ARRAY ((u32)0x03 << 29)
#define CACHE_DATA_ARRAY ((u32)0x06 << 29)
#define CACHE_IO ((u32)0x07 << 29)

#define MAX_CACHE_MISS_CYCLE (128)

#if defined(__GNUC__)
#define CACHE_ALWAYS_INLINE extern inline __attribute__((always_inline))
#else
#define CACHE_ALWAYS_INLINE
#endif

FILE *cache_f = NULL;
//#define COHERENCY_CHECK

#ifdef CACHE_STATICS
static cache_stats_t cache_stats[2];

static cache_stats_t *cache_stats_current(void)
{
  return &cache_stats[(CurrentSH2 != NULL && CurrentSH2->isslave) ? 1 : 0];
}

void cache_stats_read_hit(void)
{
  cache_stats_current()->read_hits++;
}

void cache_stats_write(int hit)
{
  cache_stats_current()->writes++;
  if (hit)
    cache_stats_current()->write_hits++;
}

void cache_stats_reset(void)
{
  memset(cache_stats, 0, sizeof(cache_stats));
}

void cache_stats_get(int cpu, cache_stats_t *out)
{
  if (out == NULL) {
    return;
  }
  if (cpu < 0 || cpu > 1) {
    cpu = 0;
  }
  *out = cache_stats[cpu];
}

#define CACHE_STAT_INC(field) (cache_stats_current()->field++)
#else
#define CACHE_STAT_INC(field) ((void)0)
#endif

void cache_clear(cache_enty *ca)
{
  int entry = 0;
  ca->enable = 0;

  for (entry = 0; entry < 64; entry++)
  {
    int way = 0;
    ca->lru[entry] = 0;

    for (way = 0; way < 4; way++)
    {
      int i = 0;
      ca->way[entry].tag[way] = 0;

      //for (i = 0; i < 16; i++)
      //  ca->way[entry].data[way][i] = 0;

    }
  }
  return;
}

void cache_enable(cache_enty *ca)
{
  // cache enable does not clear the cache
  if (yabsys.use_sh2_cache) {
    ca->enable = 1;
  }
  else {
    ca->enable = 0;
  }
}

void cache_disable(cache_enty *ca)
{
  ca->enable = 0;
}

void cache_set_ccr(cache_enty *ca, u32 ccr)
{
  const u32 stored = ccr & 0xCF;
  ca->ccr_replace_and = (stored & CCR_TW) ? 0x01 : 0x3F;
  ca->ccr_replace_or[0] = (stored & CCR_OD) ? -1 : 0;
  ca->ccr_replace_or[1] = (stored & CCR_ID) ? -1 : 0;
  if (ccr & CCR_CP) {
    CACHE_STAT_INC(purge_all);
    cache_clear(ca);
  }
  if (stored & CCR_CE) {
    cache_enable(ca);
  }
  else {
    cache_disable(ca);
  }
}

static const s8 lru_replace[0x40] =
    {
        0x03, 0x02, -1, 0x02, 0x03, -1, 0x01, 0x01, -1, 0x02, -1, 0x02, -1, -1, 0x01, 0x01,
        0x03, -1, -1, -1, 0x03, -1, 0x01, 0x01, -1, -1, -1, -1, -1, -1, 0x01, 0x01,
        0x03, 0x02, -1, 0x02, 0x03, -1, -1, -1, -1, 0x02, -1, 0x02, -1, -1, -1, -1,
        0x03, -1, -1, -1, 0x03, -1, -1, -1, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};

static INLINE int select_way_to_replace(cache_enty *ca, u32 lru, u32 isInstr)
{
  return lru_replace[lru & ca->ccr_replace_and] | ca->ccr_replace_or[isInstr];
}

static INLINE int cache_find_way(cache_enty *ca, u32 addr)
{
  return cache_find_way_entry(ca, (addr & ENTRY_MASK) >> ENTRY_SHIFT,
                              (addr & TAG_MASK) | 0x02);
}

#if HAVE_BUILTIN_BSWAP16
#define SWAP16(v) (__builtin_bswap16(v))
#else
static INLINE u16 SWAP16(u16 v)
{
  return ((v >> 8) & 0x00FF) | ((v << 8) & 0xFF00);
}
#endif

#if HAVE_BUILTIN_BSWAP32
#define SWAP32(v) (__builtin_bswap32(v))
#else
static INLINE u32 SWAP32(u32 v)
{
  return ((v >> 24) & 0x000000FF) | ((v >> 8) & 0x0000FF00) | ((v << 8) & 0x00FF0000) | ((v << 24) & 0xFF000000);
}
#endif

void cache_memory_write_b(cache_enty *ca, u32 addr, u8 val, u32 *cycle)
{
  switch (addr & AREA_MASK)
  {
  case CACHE_USE:
  {
    if (ca->enable == 0)
    {
      MappedMemoryWriteByteNocache(addr, val, cycle);
      return;
    }
    cache_lookup_write_b(ca, addr, val);
    MappedMemoryWriteByteNocache(addr, val, NULL);
    break;
  } // THROUGH TO CACHE_THROUGH
  case CACHE_THROUGH:
    if (ca->enable) {
      int way = cache_find_way(ca, addr);
      if (way > -1) {
        CACHE_STAT_INC(through_write_hits);
        update_lru(way, &ca->lru[(addr & ENTRY_MASK) >> ENTRY_SHIFT]);
      }
    }
    MappedMemoryWriteByteNocache(addr, val, NULL);
    break;
  case CACHE_DATA_ARRAY:
    DataArrayWriteByte(addr, val);
    break;
  default:
    MappedMemoryWriteByteNocache(addr, val, NULL);
    break;
  }
}

void cache_memory_write_w(cache_enty *ca, u32 addr, u16 val, u32 *cycle)
{
  switch (addr & AREA_MASK)
  {
  case CACHE_USE:
  {
    if (ca->enable == 0)
    {
      MappedMemoryWriteWordNocache(addr, val, cycle);
      return;
    }

    if ((addr & 0x01))
    {
      CACHE_LOG("[%s] data alignment error for 16bit %08X\n", CurrentSH2->isslave ? "SH2-S" : "SH2-M", addr);
      addr &= ~(0x01);
    }

    cache_lookup_write_w(ca, addr, val);
    MappedMemoryWriteWordNocache(addr, val, NULL);
    break;
  } // THROUGH TO CACHE_THROUGH
  case CACHE_THROUGH:
  {
    if (ca->enable) {
      int way = cache_find_way(ca, addr);
      if (way > -1) {
        CACHE_STAT_INC(through_write_hits);
        update_lru(way, &ca->lru[(addr & ENTRY_MASK) >> ENTRY_SHIFT]);
      }
    }
    MappedMemoryWriteWordNocache(addr, val, NULL);
  }
  break;
  case CACHE_DATA_ARRAY:
    DataArrayWriteWord(addr, val);
    break;
  default:
    MappedMemoryWriteWordNocache(addr, val, NULL);
    break;
  }
}

void cache_memory_write_l(cache_enty *ca, u32 addr, u32 val, u32 *cycle)
{

  switch (addr & AREA_MASK)
  {
  case CACHE_PURGE: // associative purge
  {
    int i;
    const u32 tagaddr = (addr & TAG_MASK) | 0x02;
    const u32 entry = (addr & ENTRY_MASK) >> ENTRY_SHIFT;

    CACHE_LOG("Cache purge %08X %d\n", addr, entry);
    CACHE_STAT_INC(purge_line);

    for (i = 0; i < 4; i++)
    {
      if (ca->way[entry].tag[i] == tagaddr)
      {
        // only v bit is changed, the rest of the data remains
        ca->way[entry].tag[i] &= ~0x02;
      }
    }
  }
  break;
  case CACHE_USE:
  {
    if (ca->enable == 0)
    {
      MappedMemoryWriteLongNocache(addr, val, cycle);
      return;
    }

    if ((addr & 0x03))
    {
      addr &= ~(0x03);
      CACHE_LOG("[%s] data alignment error for 32bit %08X\n", CurrentSH2->isslave ? "SH2-S" : "SH2-M", addr);
    }

    cache_lookup_write_l(ca, addr, val);
    MappedMemoryWriteLongNocache(addr, val, NULL);
    break;
  } // THROUGH TO CACHE_THROUGH
  case CACHE_THROUGH:
    if (ca->enable) {
      int way = cache_find_way(ca, addr);
      if (way > -1) {
        CACHE_STAT_INC(through_write_hits);
        update_lru(way, &ca->lru[(addr & ENTRY_MASK) >> ENTRY_SHIFT]);
      }
    }
    MappedMemoryWriteLongNocache(addr, val, NULL);
    break;
  case CACHE_ADDRES_ARRAY:
    if (cycle != NULL) { *cycle = 14; }
    AddressArrayWriteLong(addr, val);
    break;
  case CACHE_DATA_ARRAY:
    DataArrayWriteLong(addr, val);
    break;
  default:
    MappedMemoryWriteLongNocache(addr, val, NULL);
    break;
  }
}

/* The miss path is rare (about 4% of reads in the H700 Daytona run) and
   includes a full line fill with four bus accesses.  Keep it out of the
   function so the hit path does not pay for its stack frame and registers. */
static u8 __attribute__((noinline))
cache_read_miss_b(cache_enty *ca, u32 addr, u32 *cycle)
{
  int i;
  const u32 tagaddr = (addr & TAG_MASK) | 0x02;
  const u32 entry = (addr & ENTRY_MASK) >> ENTRY_SHIFT;
  int lruway;

#ifdef CACHE_STATICS
  CACHE_STAT_INC(read_misses);
#endif
  lruway = select_way_to_replace(ca, ca->lru[entry], 0);
  if (lruway >= 0)
  {
    CACHE_STAT_INC(line_fills);
    update_lru(lruway, &ca->lru[entry]);
    ca->way[entry].tag[lruway] = tagaddr;
    u32 tmpcycle = 0;
    for (i = 0; i < 16; i += 4)
    {
      u32 odi = (addr + 4 + i) & 0xC;
      u32 ccycle = 0;
      ca->way[entry].data[lruway][odi] = MappedMemoryReadByteNocache( (addr & 0xFFFFFFF0) + odi, &ccycle);
      tmpcycle = ccycle << 1;
      ca->way[entry].data[lruway][odi + 1] = ReadByteList[(addr >> 16) & 0xFFF]((addr & 0xFFFFFFF0) + odi + 1);
      ca->way[entry].data[lruway][odi + 2] = ReadByteList[(addr >> 16) & 0xFFF]((addr & 0xFFFFFFF0) + odi + 2);
      ca->way[entry].data[lruway][odi + 3] = ReadByteList[(addr >> 16) & 0xFFF]((addr & 0xFFFFFFF0) + odi + 3);
    }
    if (cycle) { *cycle = MIN(MAX_CACHE_MISS_CYCLE, tmpcycle);}

    CACHE_LOG("[SH2-%s] %d+%d Cache miss read 1 %08X\n", CurrentSH2->isslave ? "S" : "M", CurrentSH2->cycles, tmpcycle, addr);

    return ca->way[entry].data[lruway][addr & LINE_MASK];
  }
  return MappedMemoryReadByteNocache(addr, cycle);
}

CACHE_ALWAYS_INLINE u8 cache_memory_read_b(cache_enty *ca, u32 addr, u32 *cycle)
{
  switch (addr & AREA_MASK)
  {
  case CACHE_USE:
  {
    if (ca->enable == 0)
    {
      return MappedMemoryReadByteNocache(addr, cycle);
    }
    u8 rtn;
    if (cache_lookup_hit_b(ca, addr, &rtn))
      return rtn;
    return cache_read_miss_b(ca, addr, cycle);
  }
  break;
  case CACHE_THROUGH:
    {
      const u8 rtn = MappedMemoryReadByteNocache(addr, cycle);
      return rtn;
    }
    break;
  default:
    return MappedMemoryReadByteNocache(addr, cycle);
    break;
  }
  return 0;
}

static u16 __attribute__((noinline))
cache_read_miss_w(cache_enty *ca, u32 addr, u32 *cycle, u32 isInst)
{
  int i;
  const u32 tagaddr = (addr & TAG_MASK) | 0x02;
  const u32 entry = (addr & ENTRY_MASK) >> ENTRY_SHIFT;
  int lruway;

#ifdef CACHE_STATICS
  CACHE_STAT_INC(read_misses);
#endif
  lruway = select_way_to_replace(ca, ca->lru[entry], isInst);
  if (lruway >= 0)
  {
    CACHE_STAT_INC(line_fills);
    update_lru(lruway, &ca->lru[entry]);
    ca->way[entry].tag[lruway] = tagaddr;

    u32 tmpcycle = 0;
    for (i = 0; i < 16; i += 4)
    {
      u32 odi = (addr + 4 + i) & 0xC;
      u32 ccycle = 0;
      *(u16 *)(&ca->way[entry].data[lruway][odi]) = SWAP16(MappedMemoryReadWordNocache((addr & 0xFFFFFFF0) + odi, &ccycle));
      tmpcycle = ccycle << 1;
      *(u16 *)(&ca->way[entry].data[lruway][odi + 2]) = SWAP16(ReadWordList[(addr >> 16) & 0xFFF]((addr & 0xFFFFFFF0) + odi + 2));
    }
    if (cycle) { *cycle = MIN(MAX_CACHE_MISS_CYCLE, tmpcycle);}
    CACHE_LOG("[SH2-%s] %d+%d Cache miss read 2 %08X\n", CurrentSH2->isslave ? "S" : "M", CurrentSH2->cycles, tmpcycle, addr);
    return SWAP16(*(u16 *)(&ca->way[entry].data[lruway][(addr & LINE_MASK)]));
  }
  return MappedMemoryReadWordNocache(addr, cycle);
}

CACHE_ALWAYS_INLINE u16 cache_memory_read_w(cache_enty *ca, u32 addr, u32 *cycle, u32 isInst)
{

  switch (addr & AREA_MASK)
  {
  case CACHE_USE:
  {
    if (ca->enable == 0)
    {
      return MappedMemoryReadWordNocache(addr, cycle);
    }

    if ((addr & 0x01))
    {
      CACHE_LOG("[%s] data alignment error for 16bit %08X\n", CurrentSH2->isslave ? "SH2-S" : "SH2-M", addr);
      addr &= ~(0x01);
    }

    u16 rtn;
    if (cache_lookup_hit_w(ca, addr, &rtn))
      return rtn;
    return cache_read_miss_w(ca, addr, cycle, isInst);
  }
  break;
  case CACHE_THROUGH:
    {
      const u16 rtn = MappedMemoryReadWordNocache(addr, cycle);
      return rtn;
    }
    break;
  default:
    return MappedMemoryReadWordNocache(addr, cycle);
    break;
  }
  return 0;
}

static u32 __attribute__((noinline))
cache_read_miss_l(cache_enty *ca, u32 addr, u32 *cycle)
{
  int i;
  const u32 tagaddr = (addr & TAG_MASK) | 0x02;
  const u32 entry = (addr & ENTRY_MASK) >> ENTRY_SHIFT;
  int lruway;

#ifdef CACHE_STATICS
  CACHE_STAT_INC(read_misses);
#endif
  lruway = select_way_to_replace(ca, ca->lru[entry], 0);
  if (lruway >= 0)
  {
    CACHE_STAT_INC(line_fills);
    update_lru(lruway, &ca->lru[entry]);
    ca->way[entry].tag[lruway] = tagaddr;
    u32 tmpcycle = 0;
    for (i = 0; i < 16; i += 4)
    {
      u32 odi = (addr + 4 + i) & 0xC;
      u32 ccycle = 0;
      u32 data = MappedMemoryReadLongNocache((addr & 0xFFFFFFF0) + odi, &ccycle);
      *(u32 *)(&ca->way[entry].data[lruway][odi]) = SWAP32(data);
      tmpcycle = ccycle << 1;
    }
    if (cycle) { *cycle = MIN(MAX_CACHE_MISS_CYCLE, tmpcycle);}
    CACHE_LOG("[SH2-%s] %d+%d Cache miss read 4 %08X\n", CurrentSH2->isslave ? "S" : "M", CurrentSH2->cycles, tmpcycle, addr);
    return SWAP32(*(u32 *)(&ca->way[entry].data[lruway][(addr & LINE_MASK)]));
  }
  return MappedMemoryReadLongNocache(addr, cycle);
}

CACHE_ALWAYS_INLINE u32 cache_memory_read_l(cache_enty *ca, u32 addr, u32 *cycle)
{

  switch (addr & AREA_MASK)
  {
  case CACHE_USE:
  {
    if (ca->enable == 0 )
    {
      return MappedMemoryReadLongNocache(addr, cycle);
    }

    if ((addr & 0x03))
    {
      CACHE_LOG("[%s] data alignment error for 32bit %08X\n", CurrentSH2->isslave ? "SH2-S" : "SH2-M", addr);
      addr &= ~(0x03);
    }

    u32 rtn;
    if (cache_lookup_hit_l(ca, addr, &rtn))
      return rtn;
    return cache_read_miss_l(ca, addr, cycle);
  }
  break;
  case CACHE_THROUGH:
    {
      const u32 rtn = MappedMemoryReadLongNocache(addr, cycle);
      return rtn;
    }
    break;
  default:
    return MappedMemoryReadLongNocache(addr, cycle);
    break;
  }
  return 0;
}

//////////////////////////////////////////////////////////////////////////////

u32 FASTCALL AddressArrayReadLong(u32 addr)
{
  if (!yabsys.use_sh2_cache)
    return CurrentSH2->AddressArray[(addr & 0x3FC) >> 2];

  int way = (CurrentSH2->onchip.CCR >> 6) & 3;
  int entry = (addr & 0x3FC) >> 4;
  u32 tag = CurrentSH2->onchip.cache.way[entry].tag[way];
  /* The internal tag keeps the valid bit at bit 1.  The address-array data
     format puts it at bit 2 (SH7604 manual, Figure 8.11). */
  u32 data = (tag & ~0x02u) | ((tag & 0x02u) << 1);
  data |= CurrentSH2->onchip.cache.lru[entry] << 4;
  CACHE_LOG(cache_f, "[SH2-%s] Address Read %08X %d:%d:%d %08X\n", CurrentSH2->isslave ? "S" : "M", addr, entry, way, addr & 0x0F, data);
  return data;
}

//////////////////////////////////////////////////////////////////////////////

void FASTCALL AddressArrayWriteLong(u32 addr, u32 val)
{
  if (!yabsys.use_sh2_cache) {
    CurrentSH2->AddressArray[(addr & 0x3FC) >> 2] = val;
    return;
  }

  int way = (CurrentSH2->onchip.CCR >> 6) & 3;
  int entry = (addr & 0x3FC) >> 4;
  /* Tag address and valid bit come from the write address; the valid bit is
     address bit 2 and is stored internally at bit 1. */
  CurrentSH2->onchip.cache.way[entry].tag[way] =
      (addr & 0x1FFFFC00u) | ((addr & 0x04u) >> 1);
  CurrentSH2->onchip.cache.lru[entry] = (val >> 4) & 0x3f;
  CACHE_LOG(cache_f, "[SH2-%s] Address Write %08X %d:%d:%d %08X\n", CurrentSH2->isslave ? "S" : "M", addr, entry, way, addr & 0x0F, val);
}

//////////////////////////////////////////////////////////////////////////////

u8 FASTCALL DataArrayReadByte(u32 addr)
{
  if (yabsys.use_sh2_cache) {
    int way = (addr >> 10) & 3;
    int entry = (addr >> 4) & 0x3f;
    u8 data = CurrentSH2->onchip.cache.way[entry].data[way][addr & 0xf];
    CACHE_LOG(cache_f, "[SH2-%s] DataArrayReadByte %08X %d:%d:%d %08X\n", CurrentSH2->isslave ? "S" : "M", addr, entry, way, addr & 0x0F, data);
    return data;
  }
  else {
    return T2ReadByte(CurrentSH2->DataArray, addr & 0xFFF);
  }
}

//////////////////////////////////////////////////////////////////////////////

u16 FASTCALL DataArrayReadWord(u32 addr)
{
  if (!yabsys.use_sh2_cache)
    return T2ReadWord(CurrentSH2->DataArray, addr & 0xFFF);

  int way = (addr >> 10) & 3;
  int entry = (addr >> 4) & 0x3f;
  u16 data = ((u16)(CurrentSH2->onchip.cache.way[entry].data[way][addr & 0xf]) << 8) | CurrentSH2->onchip.cache.way[entry].data[way][(addr & 0xf) + 1];
  CACHE_LOG(cache_f, "[SH2-%s] DataArrayReadWord %08X %d:%d:%d %08X\n", CurrentSH2->isslave ? "S" : "M", addr, entry, way, addr & 0x0F, data);
  return data;
}

//////////////////////////////////////////////////////////////////////////////

u32 FASTCALL DataArrayReadLong(u32 addr)
{
  if (!yabsys.use_sh2_cache)
    return T2ReadLong(CurrentSH2->DataArray, addr & 0xFFF);

  int way = (addr >> 10) & 3;
  int entry = (addr >> 4) & 0x3f;
  u32 data = ((u32)(CurrentSH2->onchip.cache.way[entry].data[way][addr & 0xf]) << 24) |
      ((u32)(CurrentSH2->onchip.cache.way[entry].data[way][(addr & 0xf) + 1]) << 16) |
      ((u32)(CurrentSH2->onchip.cache.way[entry].data[way][(addr & 0xf) + 2]) << 8) |
      ((u32)(CurrentSH2->onchip.cache.way[entry].data[way][(addr & 0xf) + 3]) << 0);
  return data;
}

//////////////////////////////////////////////////////////////////////////////

void FASTCALL DataArrayWriteByte(u32 addr, u8 val)
{
  if (!yabsys.use_sh2_cache) {
    T2WriteByte(CurrentSH2->DataArray, addr & 0xFFF, val);
    return;
  }

  int way = (addr >> 10) & 3;
  int entry = (addr >> 4) & 0x3f;
  CurrentSH2->onchip.cache.way[entry].data[way][addr & 0xf] = val;
}

//////////////////////////////////////////////////////////////////////////////

void FASTCALL DataArrayWriteWord(u32 addr, u16 val)
{
  if (!yabsys.use_sh2_cache) {
    T2WriteWord(CurrentSH2->DataArray, addr & 0xFFF, val);
    return;
  }

  int way = (addr >> 10) & 3;
  int entry = (addr >> 4) & 0x3f;
  CurrentSH2->onchip.cache.way[entry].data[way][addr & 0xf] = val >> 8;
  CurrentSH2->onchip.cache.way[entry].data[way][(addr & 0xf) + 1] = val;
}

//////////////////////////////////////////////////////////////////////////////

void FASTCALL DataArrayWriteLong(u32 addr, u32 val)
{
  if (!yabsys.use_sh2_cache) {
    T2WriteLong(CurrentSH2->DataArray, addr & 0xFFF, val);
    return;
  }

    int way = (addr >> 10) & 3;
    int entry = (addr >> 4) & 0x3f;
    CurrentSH2->onchip.cache.way[entry].data[way][(addr & 0xf)] = ((val >> 24) & 0xFF);
    CurrentSH2->onchip.cache.way[entry].data[way][(addr & 0xf) + 1] = ((val >> 16) & 0xFF);
    CurrentSH2->onchip.cache.way[entry].data[way][(addr & 0xf) + 2] = ((val >> 8) & 0xFF);
    CurrentSH2->onchip.cache.way[entry].data[way][(addr & 0xf) + 3] = ((val >> 0) & 0xFF);
}
