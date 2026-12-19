import re,collections,sys,glob
for f in sorted(glob.glob('profile?.txt')):
 a=open(f).read().split('Call graph:')[-1].split('Total number in stack')[0].split('Sort by')[0]
 counts=collections.Counter()
 stack=[]
 for line in a.splitlines():
    m=re.match(r'^([ +!:|.]*)(\d+) (.+?)  \(in .*?\)(?: \+ (\d+))?',line)
    if not m:continue
    i=len(m[1]);name=m[3].replace('::(anonymous namespace)::','::').split('(')[0].replace('neverd::sbf::','')[:42]
    while stack and stack[-1][0]>=i:stack.pop()
    if name in ('ContextFlow::instantiateMemoryPath','ContextFlow::replay','ContextFlow::summarize','stateBytes','ContextState::ContextState','StoredRegisterMemory::StoredRegisterMemory','StoredRegisterMemory::readValues','ScratchState::retainedByteEstimate','ContextFlow::callTarget'):
        counts[(name,m[4],stack[-1][1] if stack else '')]+=int(m[2])
    stack.append((i,name))
 print(f,counts.most_common(20))
