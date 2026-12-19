"""Model sign-propagating shifts instead of letting a guard depend on a new symbol."""
from variants import checker
checked=checker.replace("'LSh','RSh','Mul'","'LSh','RSh','ARSh','Mul'").replace("     else:ex=z3.LShR(shrink(x,w),y&(w-1))","""     elif k=='ARSh':
      left=x if w==64 else z3.SignExt(64-w,z3.Extract(w-1,0,x))
      ex=left>>(y&(w-1))
     else:ex=z3.LShR(shrink(x,w),y&(w-1))""")
checked=checked.replace("timeout=1000","timeout=5000")
env={}
exec(compile(checked,'signed-scratch','exec'),env)
independent=env['check']
def signed(code):
 return code.replace("'LSh','RSh','Mul'","'LSh','RSh','ARSh','Mul'").replace("a>>(v%w) if k=='RSh' else a*v","a>>(v%w) if k=='RSh' else (((a&((1<<w)-1))^(1<<(w-1)))-(1<<(w-1)))>>(v%w) if k=='ARSh' else a*v")
