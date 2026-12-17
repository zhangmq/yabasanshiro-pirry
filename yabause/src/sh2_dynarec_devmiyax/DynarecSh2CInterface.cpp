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

#include "../core.h"
#include <stdio.h>
#include <string.h>
#include <malloc.h> 
#include <stdint.h>
#include "../sh2core.h"
#include "DynarecSh2.h"
#include "../debug.h"
#include "yabause.h"
#include "../sh2cache_inline.h"

/* These accessors keep the cache hot path free of the stack-canary save and
   check on every guest load/store.  They have no stack buffers to protect. */
#if defined(__has_attribute)
# if __has_attribute(no_stack_protector)
#  define YAB_NO_STACK_PROTECTOR __attribute__((no_stack_protector))
# else
#  define YAB_NO_STACK_PROTECTOR
# endif
#elif defined(__GNUC__) && (__GNUC__ >= 11)
#define YAB_NO_STACK_PROTECTOR __attribute__((no_stack_protector))
#else
#define YAB_NO_STACK_PROTECTOR
#endif

#if defined(__GNUC__)
#define YAB_NOINLINE __attribute__((noinline))
#else
#define YAB_NOINLINE
#endif

/* Current-memory accessor path in the executing JIT block.  Only set by the
   cache-enabled SH2DynExec wrapper; cache-off builds and calls leave it
   untouched and never dereference it. */
static cache_enty *g_dynarec_cache_ptr = NULL;


#define SH2CORE_DYNAMIC             3
#define SH2CORE_DYNAMIC_DEBUG             4

extern "C" {
int SH2DynInit(void);
void SH2DynDeInit(void);
void SH2DynReset(SH2_struct *context);
void SH2DynDebugReset(SH2_struct *context);
void FASTCALL SH2DynExec(SH2_struct *context, u32 cycles);
static void FASTCALL SH2DynExecCache(SH2_struct *context, u32 cycles);
void SH2DynGetRegisters(SH2_struct *context, sh2regs_struct *regs);
u32 SH2DynGetGPR(SH2_struct *context, int num);
u32 SH2DynGetSR(SH2_struct *context);
u32 SH2DynGetGBR(SH2_struct *context);
u32 SH2DynGetVBR(SH2_struct *context);
u32 SH2DynGetMACH(SH2_struct *context);
u32 SH2DynGetMACL(SH2_struct *context);
u32 SH2DynGetPR(SH2_struct *context);
u32 SH2DynGetPC(SH2_struct *context);
void SH2DynSetRegisters(SH2_struct *context, const sh2regs_struct *regs);
void SH2DynSetGPR(SH2_struct *context, int num, u32 value);
void SH2DynSetSR(SH2_struct *context, u32 value);
void SH2DynSetGBR(SH2_struct *context, u32 value);
void SH2DynSetVBR(SH2_struct *context, u32 value);
void SH2DynSetMACH(SH2_struct *context, u32 value);
void SH2DynSetMACL(SH2_struct *context, u32 value);
void SH2DynSetPR(SH2_struct *context, u32 value);
void SH2DynSetPC(SH2_struct *context, u32 value);
void SH2DynOnFrame(SH2_struct *context);
void SH2DynSendInterrupt(SH2_struct *context, u8 level, u8 vector);
void SH2DynRemoveInterrupt(SH2_struct *context, u8 level, u8 vector);
int SH2DynGetInterrupts(SH2_struct *context, interrupt_struct interrupts[MAX_INTERRUPTS]);
void SH2DynSetInterrupts(SH2_struct *context, int num_interrupts, const interrupt_struct interrupts[MAX_INTERRUPTS]);
void SH2DynWriteNotify(u32 start, u32 length);
void SH2DynAddCycle(SH2_struct *context, u32 value);

SH2Interface_struct SH2Dyn = {
  SH2CORE_DYNAMIC,
  "SH2 Dynamic Recompiler",

  SH2DynInit,
  SH2DynDeInit,
  SH2DynReset,
  SH2DynExec,

  SH2DynGetRegisters,
  SH2DynGetGPR,
  SH2DynGetSR,
  SH2DynGetGBR,
  SH2DynGetVBR,
  SH2DynGetMACH,
  SH2DynGetMACL,
  SH2DynGetPR,
  SH2DynGetPC,

  SH2DynSetRegisters,
  SH2DynSetGPR,
  SH2DynSetSR,
  SH2DynSetGBR,
  SH2DynSetVBR,
  SH2DynSetMACH,
  SH2DynSetMACL,
  SH2DynSetPR,
  SH2DynSetPC,
  SH2DynOnFrame,

  SH2DynSendInterrupt,
  SH2DynRemoveInterrupt,
  SH2DynGetInterrupts,
  SH2DynSetInterrupts,
  SH2DynWriteNotify,
  SH2DynAddCycle
};

SH2Interface_struct SH2DynDebug = {
  SH2CORE_DYNAMIC_DEBUG,
  "SH2 Dynamic Recompiler Debug",

  SH2DynInit,
  SH2DynDeInit,
  SH2DynDebugReset,
  SH2DynExec,

  SH2DynGetRegisters,
  SH2DynGetGPR,
  SH2DynGetSR,
  SH2DynGetGBR,
  SH2DynGetVBR,
  SH2DynGetMACH,
  SH2DynGetMACL,
  SH2DynGetPR,
  SH2DynGetPC,

  SH2DynSetRegisters,
  SH2DynSetGPR,
  SH2DynSetSR,
  SH2DynSetGBR,
  SH2DynSetVBR,
  SH2DynSetMACH,
  SH2DynSetMACL,
  SH2DynSetPR,
  SH2DynSetPC,
  SH2DynOnFrame,

  SH2DynSendInterrupt,
  SH2DynRemoveInterrupt,
  SH2DynGetInterrupts,
  SH2DynSetInterrupts,
  SH2DynWriteNotify,
  SH2DynAddCycle
};

int SH2DynInit(void) {
  SH2Dyn.Exec = yabsys.use_sh2_cache ? SH2DynExecCache : SH2DynExec;
  SH2DynDebug.Exec = SH2Dyn.Exec;
  return 0;
}

void SH2DynDeInit(void){
}

void SH2DynReset(SH2_struct *context) {

  if (context->ext == NULL) {
    DynarecSh2 * pctx = new DynarecSh2();
    context->ext = (void*)pctx;
    pctx->SetContext(context);
  }

  DynarecSh2 * pctx = (DynarecSh2*)context->ext;
  if (context->isslave) {
    pctx->SetSlave(true);
  }
  else {
    pctx->SetSlave(false);
  }
  CompileBlocks * block = CompileBlocks::getInstance();
  block->Init();
  block->SetDebugMode(false);
  pctx->ResetCPU();
}

void SH2DynDebugReset(SH2_struct *context) {

  if (context->ext == NULL) {
    DynarecSh2 * pctx = new DynarecSh2();
    context->ext = (void*)pctx;
    pctx->SetContext(context);
  }

  DynarecSh2 * pctx = (DynarecSh2*)context->ext;
  if (context->isslave) {
    pctx->SetSlave(true);
  }
  else {
    pctx->SetSlave(false);
  }
  CompileBlocks * block = CompileBlocks::getInstance();
  block->Init();
  block->SetDebugMode(true);
  pctx->ResetCPU();
}

/* Per-CPU cycle count since the last common point, used by the doorbell catch-up in sh2core.c.
   context->cycles only holds the length of the last slice, so the difference of two of them is
   not a cycle distance. A regular master slice (not a catch-up run from a slave doorbell) starts
   when both CPUs have finished the previous step, so both counters restart there. */
extern "C" { unsigned long long g_sync_cycles[2] = { 0, 0 }; }

static INLINE void SH2DynExecCommon(SH2_struct *context, u32 cycles, bool use_cache)
{
  DynarecSh2* pctx = ((DynarecSh2*)context->ext);
  // SH2DynExec can be re-entered from inside a compiled block (an FRT
  // input-capture doorbell runs the other CPU synchronously). The previous
  // context must be restored afterwards, otherwise the interrupted block
  // continues with the wrong CurrentContext and corrupts both CPUs' state.
  DynarecSh2* prev_ctx = DynarecSh2::CurrentContext;
  if (!pctx->IsSlave() && (SSH2 == NULL || SSH2->depth == 0)) {
    g_sync_cycles[0] = 0;
    g_sync_cycles[1] = 0;
  }
  cache_enty *prev_cache = NULL;
  if (use_cache) {
    prev_cache = g_dynarec_cache_ptr;
    pctx->SetCurrentContext();
    g_dynarec_cache_ptr = (context != NULL) ? &context->onchip.cache : NULL;
  } else {
    pctx->SetCurrentContext();
  }
  pctx->ExecuteCount(cycles);
  if (use_cache) {
    g_dynarec_cache_ptr = prev_cache;
  }
  DynarecSh2::CurrentContext = prev_ctx;
}

void FASTCALL SH2DynExec(SH2_struct *context, u32 cycles)
{
  SH2DynExecCommon(context, cycles, false);
}

static void FASTCALL SH2DynExecCache(SH2_struct *context, u32 cycles)
{
  SH2DynExecCommon(context, cycles, true);
}

/* Cycles this CPU has run since the common point, including the running slice. */
extern "C" long long SH2DynCyclesNow(SH2_struct *context) {
  DynarecSh2 *pctx = (DynarecSh2*)context->ext;
  unsigned long long z = g_sync_cycles[pctx->IsSlave() ? 1 : 0];
  if (DynarecSh2::CurrentContext == pctx) z += pctx->GET_COUNT();
  return (long long)z;
}
extern "C" void SH2DynSyncCredit(SH2_struct *context, u32 n) {
  ((DynarecSh2*)context->ext)->SyncCredit(n);
}

void SH2DynSendInterrupt(SH2_struct *context, u8 vector, u8 level){
  DynarecSh2 *pctx = (DynarecSh2*)context->ext;
  pctx->AddInterrupt(vector, level);
}

void SH2DynRemoveInterrupt(SH2_struct *context, u8 vector, u8 level) {
  DynarecSh2 *pctx = (DynarecSh2*)context->ext;
  pctx->RemoveInterrupt(vector, level);
}


/* Copies the pending interrupts into the save-state array and returns their
   count (the loader restores them through SH2DynSetInterrupts). */
int SH2DynGetInterrupts(SH2_struct *context, interrupt_struct interrupts[MAX_INTERRUPTS]){
  DynarecSh2 *pctx = (DynarecSh2*)context->ext;
  dlstIntct::iterator itr = pctx->m_IntruptTbl.begin();
  int i = 0;
  /* bounded by MAX_INTERRUPTS so the output array cannot overflow */
  while (itr != pctx->m_IntruptTbl.end() && i < MAX_INTERRUPTS) {
    interrupts[i].level = itr->level;
    interrupts[i].vector = itr->Vector;
    itr++;
    i++;
  }

  return i;
}

void SH2DynSetInterrupts(SH2_struct *context, int num_interrupts, const interrupt_struct interrupts[MAX_INTERRUPTS]){
  DynarecSh2 *pctx = (DynarecSh2*)context->ext;
  pctx->m_IntruptTbl.clear();
  for (int i = 0; i < num_interrupts; i++) {
    dIntcTbl tmp;
    tmp.level = interrupts[i].level;
    tmp.Vector = interrupts[i].vector;
    pctx->AddInterrupt(interrupts[i].vector, interrupts[i].level );
  }
  return;
}

void SH2DynGetRegisters(SH2_struct *context, sh2regs_struct *regs) {
  DynarecSh2 *pctx = (DynarecSh2*)context->ext;
  memcpy(regs->R, pctx->GetGenRegPtr(), sizeof(regs->R));
  regs->GBR = pctx->GET_GBR();
  regs->VBR = pctx->GET_VBR();
  regs->SR.all = pctx->GET_SR();
  regs->MACH = pctx->GET_MACH();
  regs->MACL = pctx->GET_MACL();
  regs->PC = pctx->GET_PC();
  regs->PR = pctx->GET_PR();
}

u32 SH2DynGetGPR(SH2_struct *context, int num){
  DynarecSh2 *pctx = (DynarecSh2*)context->ext;
  return pctx->GetGenRegPtr()[num];
}

u32 SH2DynGetSR(SH2_struct *context){
  DynarecSh2 *pctx = (DynarecSh2*)context->ext;
  return pctx->GET_SR();
}

u32 SH2DynGetGBR(SH2_struct *context){
  DynarecSh2 *pctx = (DynarecSh2*)context->ext;
  return pctx->GET_GBR();
}

u32 SH2DynGetVBR(SH2_struct *context){
  DynarecSh2 *pctx = (DynarecSh2*)context->ext;
  return pctx->GET_VBR();
}

u32 SH2DynGetMACH(SH2_struct *context){
  DynarecSh2 *pctx = (DynarecSh2*)context->ext;
  return pctx->GET_MACH();
}

u32 SH2DynGetMACL(SH2_struct *context){
  DynarecSh2 *pctx = (DynarecSh2*)context->ext;
  return pctx->GET_MACL();
}

u32 SH2DynGetPR(SH2_struct *context){
  DynarecSh2 *pctx = (DynarecSh2*)context->ext;
  return pctx->GET_PR();
}

u32 SH2DynGetPC(SH2_struct *context){
  DynarecSh2 *pctx = (DynarecSh2*)context->ext;
  return pctx->GET_PC();
}

void SH2DynSetRegisters(SH2_struct *context, const sh2regs_struct *regs){
  DynarecSh2 *pctx = (DynarecSh2*)context->ext;
  memcpy(pctx->GetGenRegPtr(), regs->R , sizeof(regs->R));
  pctx->SET_GBR(regs->GBR);
  pctx->SET_VBR(regs->VBR);
  pctx->SET_SR(regs->SR.all);
  pctx->SET_MACH(regs->MACH);
  pctx->SET_MACL(regs->MACL);
  pctx->SET_PC(regs->PC);
  pctx->SET_PR(regs->PR);
}

void SH2DynSetGPR(SH2_struct *context, int num, u32 value) {
  DynarecSh2 *pctx = (DynarecSh2*)context->ext;
  pctx->GetGenRegPtr()[num] = value;
}

void SH2DynSetSR(SH2_struct *context, u32 value){
  DynarecSh2 *pctx = (DynarecSh2*)context->ext;
  pctx->SET_SR(value);
}

void SH2DynSetGBR(SH2_struct *context, u32 value){
  DynarecSh2 *pctx = (DynarecSh2*)context->ext;
  pctx->SET_GBR(value);
}

void SH2DynSetVBR(SH2_struct *context, u32 value){
  DynarecSh2 *pctx = (DynarecSh2*)context->ext;
  pctx->SET_VBR(value);
}

void SH2DynSetMACH(SH2_struct *context, u32 value){
  DynarecSh2 *pctx = (DynarecSh2*)context->ext;
  pctx->SET_MACH(value);
}

void SH2DynSetMACL(SH2_struct *context, u32 value){
  DynarecSh2 *pctx = (DynarecSh2*)context->ext;
  pctx->SET_MACL(value);
}
void SH2DynSetPR(SH2_struct *context, u32 value){
  DynarecSh2 *pctx = (DynarecSh2*)context->ext;
  pctx->SET_PR(value);
}
void SH2DynSetPC(SH2_struct *context, u32 value){
  DynarecSh2 *pctx = (DynarecSh2*)context->ext;
  pctx->SET_PC(value);
}

void SH2DynAddCycle(SH2_struct *context, u32 value) {
  DynarecSh2 *pctx = (DynarecSh2*)context->ext;
  pctx->AddCycle(value);
}


void SH2DynWriteNotify(u32 start, u32 length){
  CompileBlocks * block = CompileBlocks::getInstance();
  
  switch (start & 0x0FF00000){
    // ROM
  case 0x00000000:
      block->LookupTableRom[ (start&0x000FFFFF)>>1 ] = NULL;
    break;

  // Low Memory
  case 0x00200000:
    for (u32 addr = start; addr< start + length; addr += 2)
      block->LookupTableLow[ (addr&0x000FFFFF)>>1 ] = NULL;
    break;
    // High Memory
  case 0x06000000:
    for( u32 addr = start; addr< start+length; addr+=2 )
#if defined(SET_DIRTY)
    block->setDirty(addr);
#else
    block->LookupTable[ (addr&0x000FFFFF)>>1 ] = NULL;
#endif
    break;

    // Cache
  default:
    if ((start & 0xFF000000) == 0xC0000000){
      block->LookupTableC[ (start&0x000FFFFF)>>1 ] = NULL;
    }
    break;
  }
}

//********************************************************************
// MemoyAcess from DynarecCPU
//********************************************************************


#if defined(__JETSON__) || defined(__N2__) || defined(__XU4__) || defined(__RP64__)
#pragma GCC push_options
#pragma GCC optimize ("O1")
#endif


/* A cache hit reports no extra memory cycles.  Most cache-mode accesses are
   hits, so keep the memcycle update out of that path instead of loading and
   storing the counter for a zero addition. */
static inline void addMemcycle(u32 cycle)
{
  if (cycle != 0)
    DynarecSh2::CurrentContext->getDynaSh()->memcycle += cycle;
}

/* Code-cache invalidation shared by the full write accessors and the cache-on
   leaf wrappers.  High Wram uses setDirty()'s presence prefilter; the bool
   return tells the leaf wrapper that the rare slow path must run. */
static inline void memSetByteLowInvalidate(CompileBlocks *block, u32 addr)
{
  block->LookupTableLow[(addr & 0xFFFFF) >> 1] = NULL;
}

static inline bool memSetByteHighDirty(CompileBlocks *block, u32 addr, u8 data)
{
#if defined(SET_DIRTY)
  return block->dirtyNeeded(addr) &&
         T2ReadByte(HighWram, addr & 0xFFFFF) != data;
#else
  block->LookupTable[(addr & 0xFFFFF) >> 1] = NULL;
  return false;
#endif
}

static inline void memSetWordLowInvalidate(CompileBlocks *block, u32 addr)
{
  block->LookupTableLow[(addr & 0xFFFFF) >> 1] = NULL;
}

static inline bool memSetWordHighDirty(CompileBlocks *block, u32 addr, u16 data)
{
#if defined(SET_DIRTY)
  return block->dirtyNeeded(addr) &&
         T2ReadWord(HighWram, addr & 0xFFFFF) != data;
#else
  block->LookupTable[(addr & 0xFFFFF) >> 1] = NULL;
  return false;
#endif
}

static inline void memSetLongLowInvalidate(CompileBlocks *block, u32 addr)
{
  u32 index = (addr & 0xFFFFF) >> 1;
  block->LookupTableLow[index] = NULL;
  block->LookupTableLow[index + 1] = NULL;
}

static inline bool memSetLongHighDirty(CompileBlocks *block, u32 addr, u32 data)
{
#if defined(SET_DIRTY)
  if (!block->dirtyNeeded(addr) && !block->dirtyNeeded(addr + 2))
    return false;
  return T2ReadLong(HighWram, addr & 0xFFFFF) != data;
#else
  u32 index = (addr & 0xFFFFF) >> 1;
  block->LookupTable[index] = NULL;
  block->LookupTable[index + 1] = NULL;
  return false;
#endif
}


YAB_NO_STACK_PROTECTOR void memSetByte(u32 addr , u8 data )
{
  dynaLock();
  u32 cycle = 0;
  //LOG("memSetWord %08X, %08X\n", addr, data);
  CompileBlocks * block = CompileBlocks::getInstance();
  if (yabsys.use_sh2_cache) {
    switch (addr & 0xDFF00000)
    {
    case 0x00200000:
      memSetByteLowInvalidate(block, addr);
      break;
    case 0x06000000:
      if (memSetByteHighDirty(block, addr, data))
        block->setDirty(addr);
      break;
    default:
      if ((addr & 0xFF000000) == 0xC0000000)
        block->LookupTableC[(addr & 0x000FFFFF) >> 1] = NULL;
      break;
    }
    cache_memory_write_b(&CurrentSH2->onchip.cache, addr, data, &cycle);
    addMemcycle(cycle);
    dynaFree();
    return;
  }
  switch (addr & 0xDFF00000)
  {
  // Low Memory
  case 0x00200000:
    memSetByteLowInvalidate(block, addr);
    T2WriteByte(LowWram, addr & 0xFFFFF, data);
    if (addr & 0x20000000) DynarecSh2::CurrentContext->getDynaSh()->memcycle += 7;
    dynaFree();
    return;
    break;
  // High Memory
  case 0x06000000:
    if (memSetByteHighDirty(block, addr, data))
      block->setDirty(addr);
    T2WriteByte(HighWram, addr & 0xFFFFF, data);
    if (addr & 0x20000000) DynarecSh2::CurrentContext->getDynaSh()->memcycle += 2;
    dynaFree();
    return;
    break;

  // Cache
  default:
    if ((addr & 0xFF000000) == 0xC0000000)
    {
      block->LookupTableC[ (addr&0x000FFFFF)>>1] = NULL;
    }
  }
  MappedMemoryWriteByte(addr, data, &cycle);
  DynarecSh2::CurrentContext->getDynaSh()->memcycle += cycle;
  dynaFree();
}

YAB_NO_STACK_PROTECTOR void memSetWord(u32 addr, u16 data )
{
  dynaLock();
  u32 cycle = 0;
  //LOG("memSetWord %08X, %08X\n", addr, data);

  CompileBlocks * block = CompileBlocks::getInstance();
  if (yabsys.use_sh2_cache) {
    switch (addr & 0xDFF00000)
    {
    case 0x00200000:
      memSetWordLowInvalidate(block, addr);
      break;
    case 0x06000000:
      if (memSetWordHighDirty(block, addr, data))
        block->setDirty(addr);
      break;
    default:
      if ((addr & 0xFF000000) == 0xC0000000)
        block->LookupTableC[(addr & 0x000FFFFF) >> 1] = NULL;
      break;
    }
    cache_memory_write_w(&CurrentSH2->onchip.cache, addr, data, &cycle);
    addMemcycle(cycle);
    dynaFree();
    return;
  }
  switch (addr & 0xDFF00000)
  {
  // Low Memory
   case 0x00200000:
    memSetWordLowInvalidate(block, addr);
    T2WriteWord(LowWram, addr & 0xFFFFF, data);
    if (addr & 0x20000000) DynarecSh2::CurrentContext->getDynaSh()->memcycle += 7;
    dynaFree();
    return;
    break;
  // High Memory
   case 0x06000000:  {
    if (memSetWordHighDirty(block, addr, data))
      block->setDirty(addr);
    T2WriteWord(HighWram, addr & 0xFFFFF, data);
    if (addr & 0x20000000) DynarecSh2::CurrentContext->getDynaSh()->memcycle += 2;
    dynaFree();
    return;
   }
    break;
  // Cache
  default:
    if ((addr & 0xFF000000) == 0xC0000000)
    {
      block->LookupTableC[ (addr&0x000FFFFF) >> 1] = NULL;
    }
  }
  MappedMemoryWriteWord(addr, data, &cycle);
  DynarecSh2::CurrentContext->getDynaSh()->memcycle += cycle;
  dynaFree();
}

YAB_NO_STACK_PROTECTOR void memSetLong(u32 addr , u32 data )
{
  dynaLock();
  //LOG("memSetLong %08X, %08X\n", addr, data);
  u32 cycle = 0;

  CompileBlocks * block = CompileBlocks::getInstance();
  if (yabsys.use_sh2_cache) {
    switch (addr & 0xDFF00000)
    {
    case 0x00200000:
      memSetLongLowInvalidate(block, addr);
      break;
    case 0x06000000:
      if (memSetLongHighDirty(block, addr, data)) {
        block->setDirty(addr);
        block->setDirty(addr + 2);
      }
      break;
    default:
      if ((addr & 0xFF000000) == 0xC0000000)
        block->LookupTableC[(addr & 0x000FFFFF) >> 1] = NULL;
      break;
    }
    cache_memory_write_l(&CurrentSH2->onchip.cache, addr, data, &cycle);
    addMemcycle(cycle);
    dynaFree();
    return;
  }
  switch (addr & 0xDFF00000)
  {  
  // Low Memory
  case 0x00200000:
    memSetLongLowInvalidate(block, addr);
    T2WriteLong(LowWram, addr & 0xFFFFF, data);
    if(addr&0x20000000) DynarecSh2::CurrentContext->getDynaSh()->memcycle += 7;
    dynaFree();
    return;
    break;
  // High Memory
  case 0x06000000:
    if (memSetLongHighDirty(block, addr, data)) {
      block->setDirty(addr);
      block->setDirty(addr+2);
    }
    T2WriteLong(HighWram, addr & 0xFFFFF, data);
    if (addr & 0x20000000) DynarecSh2::CurrentContext->getDynaSh()->memcycle += 2;
    dynaFree();
    return;
    break;

  // Cache
  default:
    if ((addr & 0xFF000000) == 0xC0000000)
    {
      block->LookupTableC[ (addr&0x000FFFFF)>>1 ] = NULL;
    }
  }
  MappedMemoryWriteLong(addr, data, &cycle);
  DynarecSh2::CurrentContext->getDynaSh()->memcycle += cycle;
  dynaFree();
}

/* Cache-on write fast paths.  Only the cacheable Low/High work RAM regions
   are handled here; every other address falls back to the full accessor.
   On these regions the cache-use write cost is zero cycles, so no memcycle
   update is needed.  HWRAM code invalidation can still require the slow
   path (setDirtySlow); the dirtyNeeded prefilter keeps the common path leaf. */
YAB_NO_STACK_PROTECTOR void memSetByteCache(u32 addr, u8 data)
{
  dynaLock();
  cache_enty *ca = g_dynarec_cache_ptr;
  const u32 region = addr & 0xDFF00000u;
  if (ca->enable && (addr & AREA_MASK) == 0 &&
      (region == 0x00200000u || region == 0x06000000u)) {
    CompileBlocks *block = CompileBlocks::getExistingInstance();
    if (block == NULL) {
      dynaFree();
      memSetByte(addr, data);
      return;
    }
    if (region == 0x06000000u && memSetByteHighDirty(block, addr, data)) {
      dynaFree();
      memSetByte(addr, data);
      return;
    }
    if (region == 0x00200000u) {
      memSetByteLowInvalidate(block, addr);
      cache_lookup_write_b(ca, addr, data);
      T2WriteByte(LowWram, addr & 0xFFFFF, data);
    } else {
      cache_lookup_write_b(ca, addr, data);
      T2WriteByte(HighWram, addr & 0xFFFFF, data);
    }
    dynaFree();
    return;
  }
  dynaFree();
  memSetByte(addr, data);
}

YAB_NO_STACK_PROTECTOR void memSetWordCache(u32 addr, u16 data)
{
  dynaLock();
  cache_enty *ca = g_dynarec_cache_ptr;
  const u32 region = addr & 0xDFF00000u;
  if (ca->enable && (addr & AREA_MASK) == 0 && !(addr & 0x01) &&
      (region == 0x00200000u || region == 0x06000000u)) {
    CompileBlocks *block = CompileBlocks::getExistingInstance();
    if (block == NULL) {
      dynaFree();
      memSetWord(addr, data);
      return;
    }
    if (region == 0x06000000u && memSetWordHighDirty(block, addr, data)) {
      dynaFree();
      memSetWord(addr, data);
      return;
    }
    if (region == 0x00200000u) {
      memSetWordLowInvalidate(block, addr);
      cache_lookup_write_w(ca, addr, data);
      T2WriteWord(LowWram, addr & 0xFFFFF, data);
    } else {
      cache_lookup_write_w(ca, addr, data);
      T2WriteWord(HighWram, addr & 0xFFFFF, data);
    }
    dynaFree();
    return;
  }
  dynaFree();
  memSetWord(addr, data);
}

YAB_NO_STACK_PROTECTOR void memSetLongCache(u32 addr, u32 data)
{
  dynaLock();
  cache_enty *ca = g_dynarec_cache_ptr;
  const u32 region = addr & 0xDFF00000u;
  if (ca->enable && (addr & AREA_MASK) == 0 && !(addr & 0x03) &&
      (region == 0x00200000u || region == 0x06000000u)) {
    CompileBlocks *block = CompileBlocks::getExistingInstance();
    if (block == NULL) {
      dynaFree();
      memSetLong(addr, data);
      return;
    }
    if (region == 0x06000000u && memSetLongHighDirty(block, addr, data)) {
      dynaFree();
      memSetLong(addr, data);
      return;
    }
    if (region == 0x00200000u) {
      memSetLongLowInvalidate(block, addr);
      cache_lookup_write_l(ca, addr, data);
      T2WriteLong(LowWram, addr & 0xFFFFF, data);
    } else {
      cache_lookup_write_l(ca, addr, data);
      T2WriteLong(HighWram, addr & 0xFFFFF, data);
    }
    dynaFree();
    return;
  }
  dynaFree();
  memSetLong(addr, data);
}

/* Fast path for the SH2 on-chip registers (0xFFFFFE00-0xFFFFFFFF): reads
   skip the generic MappedMemoryRead dispatch. The memory cycle cost for this
   range is 0 in every configuration, so omitting memcycle is equivalent. */

YAB_NO_STACK_PROTECTOR YAB_NOINLINE u8 memGetByte(u32 addr)
{
  dynaLock();
  u8 val;
  u32 cycle = 0;

  if (yabsys.use_sh2_cache && addr < 0xFFFFFE00u) {
    u8 cached = cache_memory_read_b(&CurrentSH2->onchip.cache, addr, &cycle);
    addMemcycle(cycle);
    dynaFree();
    return cached;
  }
  
  switch (addr & 0xDFF00000)
  {
    // Low Memory
  case 0x00200000:
    val = T2ReadByte(LowWram, addr & 0xFFFFF);
    if (addr & 0x20000000) DynarecSh2::CurrentContext->getDynaSh()->memcycle += 4;
    dynaFree();
    return val;
    break;
    // High Memory
  case 0x06000000:
    val = T2ReadByte(HighWram, addr & 0xFFFFF);
    if (addr & 0x20000000) DynarecSh2::CurrentContext->getDynaSh()->memcycle += 2;
    dynaFree();
    return val;
    break;
  }
  if (addr >= 0xFFFFFE00u) {
    dynaFree();
    return OnchipReadByte(addr & 0x1FFu);
  }
  val = MappedMemoryReadByte(addr, &cycle);
  DynarecSh2::CurrentContext->getDynaSh()->memcycle += cycle;
  dynaFree();
  return val;
}

/* TAS reads are cache-through even in the cacheable area and do not compare
   address tags (SH7604 manual 8.4.4).  They must therefore not use the cached
   byte path above.  The following TAS write still uses memSetByte. */
YAB_NO_STACK_PROTECTOR u8 memGetByteTas(u32 addr)
{
  dynaLock();
  u32 cycle = 0;
  u8 val = MappedMemoryReadByteTas(addr, &cycle);
  addMemcycle(cycle);
  dynaFree();
  return val;
}
 
YAB_NO_STACK_PROTECTOR YAB_NOINLINE u16 memGetWord(u32 addr)
{
  dynaLock();
  u16 val;
  u32 cycle = 0;

  if (yabsys.use_sh2_cache && addr < 0xFFFFFE00u) {
    u16 cached = cache_memory_read_w(&CurrentSH2->onchip.cache, addr, &cycle, 0);
    addMemcycle(cycle);
    dynaFree();
    return cached;
  }

  switch (addr & 0xDFF00000)
  {
  // Low Memory
  case 0x00200000:
    val = T2ReadWord(LowWram, addr & 0xFFFFF);
    if (addr & 0x20000000) DynarecSh2::CurrentContext->getDynaSh()->memcycle += 4;
    dynaFree();
    return val;
    break;
    // High Memory
  case 0x06000000:
    val = T2ReadWord(HighWram, addr & 0xFFFFF);
    if (addr & 0x20000000) DynarecSh2::CurrentContext->getDynaSh()->memcycle += 2;
    dynaFree();
    return val;
    break;
  }
  if (addr >= 0xFFFFFE00u) {
    dynaFree();
    return OnchipReadWord(addr & 0x1FFu);
  }
  val = MappedMemoryReadWord(addr, &cycle);
  DynarecSh2::CurrentContext->getDynaSh()->memcycle += cycle;
  dynaFree();
  return val;
}

YAB_NO_STACK_PROTECTOR YAB_NOINLINE u32 memGetLong(u32 addr)
{
  dynaLock();

  u32 val;
  u32 cycle = 0;

  if (yabsys.use_sh2_cache && addr < 0xFFFFFE00u) {
    u32 cached = cache_memory_read_l(&CurrentSH2->onchip.cache, addr, &cycle);
    addMemcycle(cycle);
    dynaFree();
    return cached;
  }
  switch (addr & 0xDFF00000)
  {
  // Low Memory
  case 0x00200000:
    val = T2ReadLong(LowWram, addr & 0xFFFFF);
    if (addr & 0x20000000) DynarecSh2::CurrentContext->getDynaSh()->memcycle += 4;
    dynaFree();
    return val;
    break;
    // High Memory
  case 0x06000000:
    val = T2ReadLong(HighWram, addr & 0xFFFFF);
    if (addr & 0x20000000) DynarecSh2::CurrentContext->getDynaSh()->memcycle += 2;
    dynaFree();
    return val;
    break;
  }
  if (addr >= 0xFFFFFE00u) {
    dynaFree();
    return OnchipReadLong(addr & 0x1FFu);
  }
  val = MappedMemoryReadLong(addr, &cycle);
  DynarecSh2::CurrentContext->getDynaSh()->memcycle += cycle;
  dynaFree();
  return val;
}

YAB_NO_STACK_PROTECTOR u8 memGetByteCache(u32 addr)
{
  dynaLock();
  u8 val;
  cache_enty *ca = g_dynarec_cache_ptr;
  if (cache_memory_hit_b(ca, addr, &val)) {
    dynaFree();
    return val;
  }
  dynaFree();
  return memGetByte(addr);
}

YAB_NO_STACK_PROTECTOR u16 memGetWordCache(u32 addr)
{
  dynaLock();
  u16 val;
  cache_enty *ca = g_dynarec_cache_ptr;
  if (cache_memory_hit_w(ca, addr, &val)) {
    dynaFree();
    return val;
  }
  dynaFree();
  return memGetWord(addr);
}

YAB_NO_STACK_PROTECTOR u32 memGetLongCache(u32 addr)
{
  dynaLock();
  u32 val;
  cache_enty *ca = g_dynarec_cache_ptr;
  if (cache_memory_hit_l(ca, addr, &val)) {
    dynaFree();
    return val;
  }
  dynaFree();
  return memGetLong(addr);
}

#if defined(__JETSON__) || defined(__N2__) || defined(__XU4__) || defined(__RP64__)
#pragma GCC pop_options
#endif


/* Free-running idle-skip counter per CPU; callers take differences. */
extern "C" u32 SH2DynGetLoopskip(SH2_struct *context) {
  if (context == NULL || context->ext == NULL) return 0;
  return ((DynarecSh2*)context->ext)->GetLoopskipCnt();
}

void SH2DynOnFrame(SH2_struct *context) {
  DynarecSh2 *pctx = (DynarecSh2*)context->ext;
  pctx->SET_COUNT(0);
  pctx->onFrame();
}


//************************************************
// Callbacks from DynarecCPU
//************************************************
extern "C" {
  void SH2HandleBreakpoints(SH2_struct *context);
}

void DynaCheckBreakPoint(u32 pc) {
  CurrentSH2->regs.PC = pc;
  SH2HandleBreakpoints(CurrentSH2);
}


int DelayEachClock() {
  return 0;
}

int DebugDelayClock() {
  dynaLock();
  DynaCheckBreakPoint(DynarecSh2::CurrentContext->GET_PC());
  dynaFree();
  return 0;
}

int DebugEachClock() {
  dynaLock();

  #define INSTRUCTION_B(x) ((x & 0x0F00) >> 8)
  #define INSTRUCTION_C(x) ((x & 0x00F0) >> 4)

  //printf("PC:%08X\n",DynarecSh2::CurrentContext->GET_PC());

#if 0
  u32 pc = DynarecSh2::CurrentContext->GET_PC();
  u16 inst = memGetWord(pc);
  s32 m = INSTRUCTION_C(inst);
  s32 n = INSTRUCTION_B(inst);

  LOG("%08X: rotcrout R%d=%08X, SR=%08X\n", 
    DynarecSh2::CurrentContext->GET_PC(), 
    n,DynarecSh2::CurrentContext->GetGenRegPtr()[n], 
    DynarecSh2::CurrentContext->GET_SR());
#endif

#if 0  
  LOG("%08X: subc R%d=%08X R%d=%08X SR=%08X\n", 
    DynarecSh2::CurrentContext->GET_PC(), 
    m,DynarecSh2::CurrentContext->GetGenRegPtr()[m], 
    n,DynarecSh2::CurrentContext->GetGenRegPtr()[n], 
    DynarecSh2::CurrentContext->GET_SR());
#endif

#if 0
if( DynarecSh2::CurrentContext->GET_PC() >= 0x0602E3C2 &&  DynarecSh2::CurrentContext->GET_PC() < 0x0602E468 ) {
   u32 addrn = DynarecSh2::CurrentContext->GetGenRegPtr()[6]-4;
   u32 addrm = DynarecSh2::CurrentContext->GetGenRegPtr()[7]-4;
   printf("%08X: MACL R[%d]=%08X@%08X,R[%d]=%08X@%08X,MACH=%08X,MACL=%08X\n",
      DynarecSh2::CurrentContext->GET_PC(),
      6,addrn,MappedMemoryReadLong(addrn),
      7,addrm,MappedMemoryReadLong(addrm),
      DynarecSh2::CurrentContext->GET_MACH(),
      DynarecSh2::CurrentContext->GET_MACL()
   );
}
#endif

#if 0
  #define INSTRUCTION_B(x) ((x & 0x0F00) >> 8)
  #define INSTRUCTION_C(x) ((x & 0x00F0) >> 4)

  u32 pc = DynarecSh2::CurrentContext->GET_PC();
  u16 inst = memGetWord(pc);
  s32 m = INSTRUCTION_C(inst);
  s32 n = INSTRUCTION_B(inst);
  printf("%08X: DIV0S %04X R[%d]:%08X,R[%d]:%08X,SR:%08X\n", 
    DynarecSh2::CurrentContext->GET_PC(), 
    inst,
    m,DynarecSh2::CurrentContext->GetGenRegPtr()[m], 
    n,DynarecSh2::CurrentContext->GetGenRegPtr()[n], 
    DynarecSh2::CurrentContext->GET_SR());
#endif

#if 0
u32 pc = DynarecSh2::CurrentContext->GET_PC();
if( pc == 0x060133C8 ) {
  u16 inst = memGetWord(pc);
  s32 m = INSTRUCTION_C(inst);
  s32 n = INSTRUCTION_B(inst);
  printf("%08X: DIV1(O) m:%08X,n:%08X,SR:%08X\n", 
    DynarecSh2::CurrentContext->GET_PC(), 
    DynarecSh2::CurrentContext->GetGenRegPtr()[m], 
    DynarecSh2::CurrentContext->GetGenRegPtr()[n], 
    DynarecSh2::CurrentContext->GET_SR());
}
#endif


#ifdef DMPHISTORY
  CurrentSH2->pchistory_index++;
  CurrentSH2->pchistory[CurrentSH2->pchistory_index & (MAX_DMPHISTORY-1) ] = DynarecSh2::CurrentContext->GET_PC();
  //CurrentSH2->regshistory[CurrentSH2->pchistory_index & 0xFF] = NULL;
#endif
  DynaCheckBreakPoint(DynarecSh2::CurrentContext->GET_PC());

  if (DynarecSh2::CurrentContext->CheckOneStep()){
    dynaFree();
    return 1;
  }

  dynaFree();
  return 0;
}
  
int EachClock() {
  dynaLock();
  if (DynarecSh2::CurrentContext->CheckInterupt()) {
      dynaFree();
      return 1;
  }
  dynaFree();
  return 0;
}


}


/* Removes a pending (not yet accepted) interrupt from the dynarec core and
   reports whether it was pending. Caller: scu.c, on IMS writes only. */
extern "C" int SH2DynRemoveInterruptHit(SH2_struct *context, u8 vector) {
  DynarecSh2 *pctx = (DynarecSh2*)context->ext;
  const size_t prev_cnt = pctx->m_IntruptTbl.size();
  pctx->RemoveInterrupt(vector, 0);
  return pctx->m_IntruptTbl.size() != prev_cnt;
}
