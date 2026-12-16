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
    public virtual int Sound() => Legs + 1;
    public int Paws() => Legs * 2;
  }
  public class Outer {
    public enum Inner : short { Down = -5, Up = 7 }
  }
  public struct Size2 {
    public int W;
    public int H;
  }
  public struct Opt<T> {
    public bool Has;
    public T Value;
    public Opt(T value) {
      Has = true;
      Value = value;
    }
    public T Or(T other) => Has ? Value : other;
  }
}
