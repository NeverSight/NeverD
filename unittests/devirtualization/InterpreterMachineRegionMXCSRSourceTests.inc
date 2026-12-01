//===- InterpreterMachineRegionMXCSRSourceTests.inc - MXCSR source -------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file Complete-state checks for the explicit kernel MXCSR source layout.
// Included after the shared machine-region source fixture.

TEST_F(InterpreterMachineRegionSourceTest,
       KernelMXCSRSourcePreservesStateAndRejectsInvalidEntry) {
  if (!hasCrossTargetClang())
    GTEST_SKIP() << "MXCSR source execution requires clang";
  // MOV dword ptr [RSP-4],0x1f80; LDMXCSR [RSP-4]; RET.
  auto Image = loadRegion({0xc7, 0x44, 0x24, 0xfc, 0x80, 0x1f, 0, 0, 0x0f, 0xae,
                           0x54, 0x24, 0xfc, 0xc3});
  ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
  auto Options = regionOptions(Entry + 13, ExitKind::Return);
  Options.UndefinedModel = SpecializationUndefinedModel::FreshScalarV1;
  Options.X64FlagsProfile = InterpreterMachineStateProfile::KernelX64NoFaultV1;
  Options.X64MXCSRMask = 0xffff;
  const auto Result = specializeBinaryInterpreter(*Image, Entry, Options);
  ASSERT_TRUE(Result.complete()) << Result.Diagnostic;
  auto Wrapped = wrapInterpreterMachineRegionChoiceSourceX64V4(Result, Options);
  ASSERT_TRUE(bool(Wrapped)) << llvm::toString(Wrapped.takeError());
  EXPECT_EQ(Wrapped->StateABI, "x64-machine-region-choice-state-v4");
  EXPECT_EQ(Wrapped->StateBytes, 480U);
  EXPECT_EQ(Wrapped->Environment.IdentityDigest,
            Result.RawEnvironment->IdentityDigest);
  Wrapped->Source.Function.Name = "generic_machine_region";
  emitAndRun(Wrapped->Source, R"C(
#include <stdint.h>
#include <string.h>
typedef struct {
  uint64_t gpr[16],flags,queries,count,cursor,xmm[16][2],pc,kind;
  uint64_t choices,choice_count,choice_cursor,fsbase,gsbase,mxcsr;
} state_t;
typedef struct {uint64_t before;state_t s;uint64_t after;} box_t;
_Static_assert(sizeof(state_t)==480,"MXCSR region allocation");
int main(void) {
  for(unsigned trial=0;trial<4;++trial) {
    unsigned char arena[256],want_arena[256];box_t box,want;
    memset(&box,0,sizeof(box));
    for(unsigned i=0;i<256;++i)arena[i]=(unsigned char)(i*17+trial);
    box.before=0x12345678;box.after=0x87654321;
    state_t *s=&box.s;
    for(unsigned i=0;i<16;++i) {
      s->gpr[i]=UINT64_C(0x9283746500000000)+i+trial;
      s->xmm[i][0]=UINT64_C(0x123456789abcdef0)+i;
      s->xmm[i][1]=UINT64_C(0xfedcba9876543210)-i;
    }
    s->gpr[4]=(uintptr_t)(arena+128);s->flags=2|((trial*0x291)&0x204ed5);
    s->queries=0x111000;s->count=25;s->cursor=7;
    s->choices=0x222000;s->choice_count=31;s->choice_cursor=3;
    s->fsbase=0x1234567800;s->gsbase=0x5678900000;
    s->mxcsr=trial==3?UINT64_C(0x10000):trial*0x1f80;
    s->pc=0xabcdef;s->kind=0x987654;
    uint64_t resume=UINT64_C(0x123456789abcdef0)+trial;
    memcpy(arena+128,&resume,8);
    want=box;memcpy(want_arena,arena,sizeof(arena));
    unsigned status=trial==3?2:0;
    if(!status) {
      uint32_t value=0x1f80;
      memcpy(want_arena+124,&value,4);
      want.s.mxcsr=value;want.s.gpr[4]+=8;want.s.pc=resume;want.s.kind=3;
    }
    if(generic_machine_region(MACHINE_ARG(s))!=status)return 1;
    if(memcmp(&box,&want,sizeof(box)))return 2;
    if(memcmp(arena,want_arena,sizeof(arena)))return 3;
  }
  return 0;
}
)C",
             {}, nullptr, true, true);
  auto Old = wrapInterpreterMachineRegionChoiceSourceX64V3(Result, Options);
  EXPECT_FALSE(bool(Old));
  if (!Old)
    llvm::consumeError(Old.takeError());
  auto Changed = Options;
  Changed.X64MXCSRMask = 0xffbf;
  auto Stale = wrapInterpreterMachineRegionChoiceSourceX64V4(Result, Changed);
  EXPECT_FALSE(bool(Stale));
  if (!Stale)
    llvm::consumeError(Stale.takeError());
}
