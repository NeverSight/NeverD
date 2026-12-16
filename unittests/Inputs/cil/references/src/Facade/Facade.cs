// The assembly the user's code was built against, as the framework's
// System.Runtime: built FORWARDING, each of its types is Core's, through a
// forwarder (ExportedType); otherwise it defines them itself (Core.cs), as
// the reference assembly the compiler read.
#if FORWARDING
using System.Runtime.CompilerServices;

[assembly: TypeForwardedTo(typeof(Shared.Level))]
[assembly: TypeForwardedTo(typeof(Shared.Far))]
[assembly: TypeForwardedTo(typeof(Shared.Animal))]
[assembly: TypeForwardedTo(typeof(Shared.Outer))]
[assembly: TypeForwardedTo(typeof(Shared.Size2))]
[assembly: TypeForwardedTo(typeof(Shared.Opt<>))]
#endif
