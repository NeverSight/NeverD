// The assembly that defines the types: as System.Private.CoreLib is to the
// framework's System.Runtime.
namespace Shared {
  public enum Level : byte { Low = 1, High = 200 }
  public enum Far : long { Away = 1L << 40 }
  public class Animal {
    public int Legs;
    private object Tag;
    public long Id;
    public Level Kind;
    public Animal() { Tag = null; }
    public object Tagged() => Tag;
  }
  public class Outer {
    public enum Inner : short { Down = -5, Up = 7 }
  }
}
