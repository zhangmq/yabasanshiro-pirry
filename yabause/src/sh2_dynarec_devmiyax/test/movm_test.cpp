#include "gtest/gtest.h"
#include <core.h>
#include "sh2core.h"
#include "debug.h"
#include "yabause.h"
#include "memory_for_test.h"
#include "DynarecSh2.h"

namespace {

/*
   mov Rm,@-Rn (pre-decrement store) with m == n.  The source register must be
   read before Rn is decremented, exactly as dynalib_arm64.s does it: the x64
   snippet used to decrement first and then read Rn, so mov.l R15,@-R15 in an
   interrupt prologue saved the already decremented stack pointer and the RTE
   frame was off by four bytes (Daytona USA hung after an interrupt).
*/
class MovmTest : public ::testing::Test {
 protected:
   DynarecSh2 * pctx_;

  MovmTest() {
    initMemory();
    pctx_ = new DynarecSh2();
    pctx_->SetCurrentContext();
  }

  virtual ~MovmTest() {
    delete pctx_;
  }
};

TEST_F(MovmTest, movl_samereg) {
  /* mov.l R0,@-R0 : R0 = 0x030c -> store 0x030c at 0x0308, R0 = 0x0308 */
  pctx_->GetGenRegPtr()[0] = 0x0000030c;
  memSetLong(0x00000308, 0xdeadbeef);

  memSetWord(0x0600024c, 0x2006);  /* mov.l R0,@-R0 */
  memSetWord(0x0600024e, 0x000b);  /* rts */
  memSetWord(0x06000250, 0x0009);  /* nop */

  pctx_->SET_PC(0x0600024c);
  pctx_->Execute();

  EXPECT_EQ(0x00000308, pctx_->GetGenRegPtr()[0]);
  EXPECT_EQ(0x0000030c, memGetLong(0x00000308));
}

TEST_F(MovmTest, movw_samereg) {
  /* mov.w R0,@-R0 : store the low half of the OLD R0 at R0-2 */
  pctx_->GetGenRegPtr()[0] = 0x0000030c;
  memSetWord(0x0000030a, 0xffff);

  memSetWord(0x0600024c, 0x2005);  /* mov.w R0,@-R0 */
  memSetWord(0x0600024e, 0x000b);
  memSetWord(0x06000250, 0x0009);

  pctx_->SET_PC(0x0600024c);
  pctx_->Execute();

  EXPECT_EQ(0x0000030a, pctx_->GetGenRegPtr()[0]);
  EXPECT_EQ(0x030c, memGetWord(0x0000030a));
}

TEST_F(MovmTest, movb_samereg) {
  /* mov.b R0,@-R0 : store the low byte of the OLD R0 at R0-1 */
  pctx_->GetGenRegPtr()[0] = 0x0000030c;
  memSetByte(0x0000030b, 0xff);

  memSetWord(0x0600024c, 0x2004);  /* mov.b R0,@-R0 */
  memSetWord(0x0600024e, 0x000b);
  memSetWord(0x06000250, 0x0009);

  pctx_->SET_PC(0x0600024c);
  pctx_->Execute();

  EXPECT_EQ(0x0000030b, pctx_->GetGenRegPtr()[0]);
  EXPECT_EQ(0x0c, memGetByte(0x0000030b));
}

TEST_F(MovmTest, movl_distinct) {
  /* mov.l R1,@-R0 must still use R1 as the value */
  pctx_->GetGenRegPtr()[0] = 0x0000030c;
  pctx_->GetGenRegPtr()[1] = 0x11223344;

  memSetWord(0x0600024c, 0x2016);  /* mov.l R1,@-R0 */
  memSetWord(0x0600024e, 0x000b);
  memSetWord(0x06000250, 0x0009);

  pctx_->SET_PC(0x0600024c);
  pctx_->Execute();

  EXPECT_EQ(0x00000308, pctx_->GetGenRegPtr()[0]);
  EXPECT_EQ(0x11223344, memGetLong(0x00000308));
}

}  // namespace
