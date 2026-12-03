#include "gtest/gtest.h"
#include <core.h>
#include "sh2core.h"
#include "debug.h"
#include "yabause.h"
#include "memory_for_test.h"
#include "DynarecSh2.h"

namespace {

/* mov.b/w @Rm+,Rn with m == n: the loaded value ends up in Rn (the post
   increment is applied to the address first and then overwritten by the load,
   as dynalib_arm64.s does).  mov.l is covered by movlp_test.cpp. */
class MovpTest : public ::testing::Test {
 protected:
   DynarecSh2 * pctx_;

  MovpTest() {
    initMemory();
    pctx_ = new DynarecSh2();
    pctx_->SetCurrentContext();
  }

  virtual ~MovpTest() {
    delete pctx_;
  }
};

TEST_F(MovpTest, movw_samereg) {
  pctx_->GetGenRegPtr()[0] = 0x0000030c;
  memSetWord(0x0000030c, 0x1234);

  memSetWord(0x0600024c, 0x6005);  /* mov.w @R0+,R0 */
  memSetWord(0x0600024e, 0x000b);
  memSetWord(0x06000250, 0x0009);

  pctx_->SET_PC(0x0600024c);
  pctx_->Execute();

  EXPECT_EQ(0x00001234, pctx_->GetGenRegPtr()[0]);
}

TEST_F(MovpTest, movb_samereg) {
  pctx_->GetGenRegPtr()[0] = 0x0000030c;
  memSetByte(0x0000030c, 0x5a);

  memSetWord(0x0600024c, 0x6004);  /* mov.b @R0+,R0 */
  memSetWord(0x0600024e, 0x000b);
  memSetWord(0x06000250, 0x0009);

  pctx_->SET_PC(0x0600024c);
  pctx_->Execute();

  EXPECT_EQ(0x0000005a, pctx_->GetGenRegPtr()[0]);
}

}  // namespace
