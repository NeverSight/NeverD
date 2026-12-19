import pathlib,os
P=pathlib.Path(__file__).resolve().parent
Q=pathlib.Path(os.environ['Q'])
for name in ['SBFCallXPath','SBFCallXContextFlow']:
 fn=Q/'lib/sbf/analysis'/(name+'.cpp')
 src=(P/'original'/fn.name).read_text()
 assert fn.read_text()==src
 if name=='SBFCallXPath':
    line='    const size_t Slot = Slots[Step];'
    extra="""
    std::fprintf(stderr,"REG %zu %zu",Step,Slot);
    for(const auto &R : State.Registers)
      std::fprintf(stderr," %u:%llu:%lld",unsigned(R.ValueKind),(unsigned long long) R.Value,(long long) R.Offset);
    std::fprintf(stderr,"\\n");
"""
 else:
    line='  const size_t EntrySlot = Program.Med.Blocks[Entry].StartSlot;\n  if (ActiveEntries.contains(EntrySlot) ||'
    extra="""
  static size_t ProbeN = 0;
  if (((ProbeN++) & 4095) == 0)
    std::fprintf(stderr, "MP %zu %zu %zu %zu %zu %zu %zu %d %d %zu %zu\\n", ProbeN, size_t(Visits),size_t(CheckedReplayInstructionVisits),Entry,BindSlot,size_t(Owner.ID),size_t(ActiveEntries.size()),int(PreserveOlderCallerCells),int(FixedMemory),size_t(CompletedMemoryPaths.size()),size_t(RetainedBytes));
"""
 assert src.count(line)==1,(fn,src.count(line))
 out='#include <cstdio>\n'+src.replace(line,line+extra if name=='SBFCallXPath' else extra+line)
 (P/(name+'.meter')).write_text(out)
 fn.write_text(out)
