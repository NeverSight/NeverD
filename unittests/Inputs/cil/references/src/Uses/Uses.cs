// Code that uses another assembly's types, built against Facade.
using Shared;

public class Dog : Animal {
  public int Barks;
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
  public static int Plain(int a) => a * 3;
}
