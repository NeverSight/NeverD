"""Prepare a focused change in a private copy; apply it only after observing red."""
import os as _sbf_os  # evidence paths, configurable (see the directory's README.md)
_SBF_EVIDENCE = _sbf_os.environ.get('SBF_CALLX_EVIDENCE') or _sbf_os.path.normpath(
    _sbf_os.path.join(_sbf_os.path.dirname(_sbf_os.path.abspath(__file__)), '..'))
_SBF_NEVERD = _sbf_os.environ.get('SBF_CALLX_NEVERD') or _sbf_os.path.normpath(
    _sbf_os.path.join(_SBF_EVIDENCE, '..', '..', '..'))
_SBF_ASSETS = _sbf_os.environ.get('SBF_CORPUS_ASSETS') or _sbf_os.path.join(_SBF_NEVERD, 'build-sbf-corpus-planning', 'assets')
from pathlib import Path
d=Path(__file__).resolve().parent
q=Path(_SBF_NEVERD)
for rel in ['lib/sbf/analysis/SBFCallXPath.cpp','docs/sbf-corpus.md']:
 f=q/rel
 orig=(d/'original'/f.name).read_text()
 src=orig
 if f.suffix=='.cpp':
    src=src.replace('#include "neverd/sbf/analysis/SBFDataflow.h"', '#include "neverd/sbf/SBFConstants.h"\n#include "neverd/sbf/analysis/SBFDataflow.h"')
    src=src.replace('''      const auto Right =
          It->Semantics.Source == OperandSourceKind::SourceRegister
              ? State[It->Src]
              : RegisterValue{
                    RegisterValue::Kind::Constant,
                    normalizeImmediate(It->Immediate, It->Semantics.Immediate)};''','''      const bool RegisterSource =
          It->Semantics.Source == OperandSourceKind::SourceRegister;
      const auto Right =
          RegisterSource ? State[It->Src]
                         : RegisterValue{RegisterValue::Kind::Constant,
                                         normalizeImmediate(
                                             It->Immediate, It->Semantics.Immediate)};''')
    src=src.replace('''      else
        Allowed |= It->BranchTarget == Next;''','''      else {
        Allowed |= It->BranchTarget == Next;
        // The slot sequence distinguishes the comparison outcomes only
        // when the two edges have different destinations. A 32-bit guard
        // cannot supply the high bits of a guest address.
        if (Allowed && It->Width == kDoubleWordBitWidth &&
            It->BranchTarget != Fallthrough &&
            ((It->Op == Operation::Eq && It->BranchTarget == Next) ||
             (It->Op == Operation::Ne && Next == Fallthrough))) {
          if (Left.ValueKind == RegisterValue::Kind::Unknown &&
              Right.ValueKind == RegisterValue::Kind::Constant)
            State.Registers[It->Dst] = Right;
          else if (RegisterSource &&
                   Right.ValueKind == RegisterValue::Kind::Unknown &&
                   Left.ValueKind == RegisterValue::Kind::Constant)
            State.Registers[It->Src] = Left;
        }
      }''')
    assert 'RegisterSource' in src and 'It->BranchTarget != Fallthrough' in src
 else:
    src=src.replace('Entry reachability and observed execution require their own evidence.','''Entry reachability and observed execution require their own evidence.

Both path and route replay can bind an unknown register to a known constant
on the taken edge of a 64-bit JEQ or the fallthrough edge of a 64-bit JNE.
The constant can come from either register or the normalized immediate. A
32-bit comparison leaves the high bits unknown. If both edges have the same
destination, the listed slots do not establish equality. Later register
writes and call clobbers still apply.''')
 assert (q/rel).read_text()==orig and src!=orig
 saved=d/'corrected'/f.name
 saved.parent.mkdir(exist_ok=True)
 saved.write_text(src)
