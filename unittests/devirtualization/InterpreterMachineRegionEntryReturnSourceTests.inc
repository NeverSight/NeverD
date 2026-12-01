//===- InterpreterMachineRegionEntryReturnSourceTests.inc - Caller RET ---===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file Complete-state oracle for an authenticated outer physical RET.
// Included after the shared machine-region source fixture.

TEST_F(InterpreterMachineRegionSourceTest,
       KernelEntryReturnSlotPreservesPhysicalTargetAndStack) {
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "entry-return source execution requires clang";
  // RET; unreachable JMP RAX reserved as the explicit machine-region exit.
  auto Image = loadRegion({0xc3, 0xff, 0xe0});
  ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
  auto Options = regionOptions(Entry + 1, ExitKind::Jump);
  Options.EntryFrameBounds = SpecializationEntryFrameBounds{0, 8, {}};
  Options.EntryReturnSlot = SpecializationFrameSlot{0, 8};
  Options.UndefinedModel = SpecializationUndefinedModel::FreshScalarV1;
  Options.X64FlagsProfile = InterpreterMachineStateProfile::KernelX64NoFaultV1;
  Options.X64MXCSRMask = 0xffff;
  const auto Result = specializeBinaryInterpreter(*Image, Entry, Options);
  ASSERT_TRUE(Result.complete()) << Result.Diagnostic;
  EXPECT_TRUE(Result.ExternalExits.empty());
  auto Wrapped = wrapInterpreterMachineRegionChoiceSourceX64V4(Result, Options);
  ASSERT_TRUE(bool(Wrapped)) << llvm::toString(Wrapped.takeError());
  EXPECT_EQ(Wrapped->StateABI, "x64-machine-region-choice-state-v4");
  EXPECT_EQ(Wrapped->StateBytes, 480U);
  Wrapped->Source.Function.Name = "generic_machine_region";
  emitAndRun(Wrapped->Source, R"C(
#include <stdint.h>
#include <string.h>
typedef struct {
  uint64_t gpr[16],flags,queries,count,cursor,xmm[16][2],pc,kind;
  uint64_t choices,choice_count,choice_cursor,fsbase,gsbase,mxcsr;
} state_t;
typedef struct {uint64_t before;state_t s;uint64_t after;} box_t;
_Static_assert(sizeof(state_t)==480,"entry-return state allocation");
int main(void) {
  for(unsigned trial=0;trial<3;++trial) {
    unsigned char stack[128],want_stack[128];box_t box,want;
    memset(&box,0,sizeof(box));
    for(unsigned i=0;i<128;++i)stack[i]=(unsigned char)(i*13+trial);
    box.before=UINT64_C(0x1122334455667788);
    box.after=UINT64_C(0x8877665544332211);
    state_t *s=&box.s;
    for(unsigned i=0;i<16;++i) {
      s->gpr[i]=UINT64_C(0x9265473800000000)+i+trial;
      s->xmm[i][0]=UINT64_C(0x0123456789abcdef)+i;
      s->xmm[i][1]=UINT64_C(0xfedcba9876543210)-i;
    }
    s->gpr[4]=(uintptr_t)(stack+64);
    s->flags=2|((trial*0x291)&0x204ed5);
    s->queries=0x111000;s->count=25;s->cursor=7;
    s->choices=0x222000;s->choice_count=31;s->choice_cursor=3;
    s->fsbase=0x1234567800;s->gsbase=0x5678900000;
    s->mxcsr=trial==2?UINT64_C(0x10000):0x1f80;
    s->pc=0xabcdef;s->kind=0x987654;
    uint64_t resume=UINT64_C(0x123456789abcdef0)+trial;
    memcpy(stack+64,&resume,8);
    want=box;memcpy(want_stack,stack,sizeof(stack));
    unsigned status=trial==2?2:0;
    if(!status) {
      want.s.gpr[4]+=8;want.s.pc=resume;want.s.kind=3;
    }
    if(generic_machine_region(MACHINE_ARG(s))!=status)return 1;
    if(memcmp(&box,&want,sizeof(box)))return 2;
    if(memcmp(stack,want_stack,sizeof(stack)))return 3;
  }
  return 0;
}
)C",
             {}, nullptr, true, true);
  auto MissingSlot = Options;
  MissingSlot.EntryReturnSlot.reset();
  auto Stale =
      wrapInterpreterMachineRegionChoiceSourceX64V4(Result, MissingSlot);
  EXPECT_FALSE(bool(Stale));
  if (!Stale)
    llvm::consumeError(Stale.takeError());
}

TEST_F(InterpreterMachineRegionSourceTest,
       KernelEntryReturnSlotDistinguishesInternalAndOuterRet) {
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "contextual return source execution requires clang";
  // CALL to the shared RET, JMP back to it, then the same native RET is outer.
  // The trailing JMP RAX is an unreachable declared machine-region exit.
  auto Image = loadRegion({0xe8, 2, 0, 0, 0, 0xeb, 0, 0xc3, 0xff, 0xe0});
  ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
  auto Options = regionOptions(Entry + 8, ExitKind::Jump);
  Options.EntryFrameBounds = SpecializationEntryFrameBounds{-16, 8, {}};
  Options.EntryReturnSlot = SpecializationFrameSlot{0, 8};
  Options.UndefinedModel = SpecializationUndefinedModel::FreshScalarV1;
  Options.X64FlagsProfile = InterpreterMachineStateProfile::KernelX64NoFaultV1;
  Options.X64MXCSRMask = 0xffff;
  const auto Result = specializeBinaryInterpreter(*Image, Entry, Options);
  ASSERT_TRUE(Result.complete()) << Result.Diagnostic;
  auto Wrapped = wrapInterpreterMachineRegionChoiceSourceX64V4(Result, Options);
  ASSERT_TRUE(bool(Wrapped)) << llvm::toString(Wrapped.takeError());
  Wrapped->Source.Function.Name = "generic_machine_region";
  emitAndRun(Wrapped->Source, R"C(
#include <stdint.h>
#include <string.h>
typedef struct {
  uint64_t gpr[16],flags,queries,count,cursor,xmm[16][2],pc,kind;
  uint64_t choices,choice_count,choice_cursor,fsbase,gsbase,mxcsr;
} state_t;
typedef struct {uint64_t before;state_t s;uint64_t after;} box_t;
_Static_assert(sizeof(state_t)==480,"contextual return state allocation");
int main(void) {
  for(unsigned trial=0;trial<2;++trial) {
    unsigned char stack[128],want_stack[128];box_t box,want;
    memset(&box,0,sizeof(box));
    for(unsigned i=0;i<128;++i)stack[i]=(unsigned char)(i*11+trial);
    box.before=0x12345678;box.after=0x87654321;
    state_t *s=&box.s;
    for(unsigned i=0;i<16;++i) {
      s->gpr[i]=UINT64_C(0x9283746500000000)+i+trial;
      s->xmm[i][0]=UINT64_C(0x123456789abcdef0)+i;
      s->xmm[i][1]=UINT64_C(0xfedcba9876543210)-i;
    }
    s->gpr[4]=(uintptr_t)(stack+64);s->flags=2;
    s->queries=0x111000;s->count=25;s->cursor=7;
    s->choices=0x222000;s->choice_count=31;s->choice_cursor=3;
    s->fsbase=0x1234567800;s->gsbase=0x5678900000;
    s->mxcsr=0x1f80;s->pc=0xabcdef;s->kind=0x987654;
    uint64_t resume=UINT64_C(0x123456789abcdef0)+trial;
    memcpy(stack+64,&resume,8);
    want=box;memcpy(want_stack,stack,sizeof(stack));
    uint64_t internal=UINT64_C(0x140001005);
    memcpy(want_stack+56,&internal,8);
    want.s.gpr[4]+=8;want.s.pc=resume;want.s.kind=3;
    if(generic_machine_region(MACHINE_ARG(s))!=0)return 1;
    if(memcmp(&box,&want,sizeof(box)))return 2;
    if(memcmp(stack,want_stack,sizeof(stack)))return 3;
  }
  return 0;
}
)C",
             {}, nullptr, true, true);
}
