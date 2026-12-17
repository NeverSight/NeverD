// Code that uses another assembly's types, built against Facade.
using Shared;

public class Dog : Animal {
  public int Barks;
  // A base call: the base class's method itself, not the override.
  public override int Sound() => base.Sound() * 10 + Barks;
  // A call of a method no type overrides, which C# makes non-virtual on
  // `this`: the method a virtual call of it calls.
  public int Steps() => this.Paws() + Barks;
}

public static class U {
  // Another assembly's enums are their underlying integers, in signatures
  // and in fields.
  public static Level Up(Level l) => l + 1;
  public static long Widen(Far f) => (long)f + 1;
  public static int Twice(Outer.Inner i) => (int)i * 2;
  // Fields of another assembly's class, and of a class derived from it,
  // after the base class's (with its private field).
  public static long Fields(int a) {
    var d = new Dog();
    d.Legs = a;
    d.Barks = a * 2;
    d.Id = a;
    d.Kind = (Level)a;
    return d.Legs + d.Barks + d.Id + (long)d.Kind;
  }
  public static int Legs(Animal x) => x.Legs;
  // Another assembly's value types, a generic one's instance among them,
  // laid out as that assembly declares them; their methods are its.
  public static int Area(Size2 s) => s.W * s.H;
  public static int AreaOf(int a) {
    var s = new Size2 { W = a, H = 3 };
    return Area(s);
  }
  public static int Pick(int a) {
    var o = a > 0 ? new Opt<int>(a) : default;
    return o.Or(-1) + (o.Has ? 100 : 0);
  }
  public static int Plain(int a) => a * 3;
  public static int Woof(int a) {
    var d = new Dog();
    d.Legs = a;
    d.Barks = 2;
    return d.Sound();
  }
  public static int Walk(int a) {
    var d = new Dog();
    d.Legs = a;
    d.Barks = 1;
    return d.Steps();
  }
}
