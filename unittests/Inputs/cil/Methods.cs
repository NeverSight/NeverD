// The methods the CIL recovery tests decompile, each a rule of CIL that C's
// own operators would get wrong without care.
using System;

public enum Mode : byte { Off, On, Auto = 200 }

public sealed class Counter {
  public static Counter Make() => new Counter();
  public int Twice(int a) => a * 2;
}

public sealed class Holder {
  public int Value;
}

// A base class with a virtual method, and a derived class whose fields
// come after its base's.
public class Shape {
  public int Sides;
  public byte Tag;
  public virtual int Corners() => Sides;
}

public sealed class Square : Shape {
  public long Area;
  public override int Corners() => 4;
}

public delegate int Op(int a);

// A value type: its values are copied, as locals, arguments, results,
// fields and array elements.
public struct Pair {
  public int A;
  public long B;
  public Pair(int a, long b) {
    A = a;
    B = b;
  }
  public long Sum() => A + B;
}

public static class L {
  static int counter;
  static byte small;
  static double scale = 1.5;
  static volatile int ready;

  // Wrapping, checked and dividing arithmetic.
  public static int Add(int a, int b) => a + b;
  public static int AddChecked(int a, int b) => checked(a + b);
  public static int Div(int a, int b) => a / b;
  public static int Rem(int a, int b) => a % b;
  public static uint DivU(uint a, uint b) => a / b;
  public static long MulChecked(long a, long b) => checked(a * b);
  public static ulong SubChecked(ulong a, ulong b) => checked(a - b);
  public static long Widen(int a, long b) => a + b;
  public static nint ShiftNative(nint a, int n) => a << n;
  public static float Remainder(float a, float b) => a % b;

  // Conversions: saturating, checked, through int32, from unsigned.
  public static int ToInt(double d) => (int)d;
  public static int ToIntChecked(double d) => checked((int)d);
  public static byte ToByte(double d) => (byte)d;
  public static uint ToUInt(float f) => (uint)f;
  public static double FromULong(ulong u) => u;
  public static short ToShortChecked(long a) => checked((short)a);

  // Comparisons and branches on unordered floats.
  public static bool Less(double a, double b) => a < b;
  public static int AtLeast(double a, double b) {
    if (a >= b)
      return 1;
    return 2;
  }
  public static int Below(uint a, uint b) => a < b ? 1 : 0;

  // Control flow and calls.
  public static int Pick(int a) {
    switch (a) {
    case 0: return 10;
    case 1: return 20;
    case 2: return 30;
    case 4: return 50;
    default: return -1;
    }
  }
  public static int Sum(int n) {
    int s = 0;
    for (int i = 0; i < n; i++)
      s += i;
    return s;
  }
  public static long Fib(int n) => n < 2 ? n : Fib(n - 1) + Fib(n - 2);
  public static double Many(int a, double b, int c, double d, int e, double f,
                            int g, double h, int i, double j, int k, double l,
                            int m, double n, int o, double p, int q, double r,
                            int s, double t) =>
      a + b * 2 + c * 3 + d * 4 + e * 5 + f * 6 + g * 7 + h * 8 + i * 9 +
      j * 10 + k * 11 + l * 12 + m * 13 + n * 14 + o * 15 + p * 16 + q * 17 +
      r * 18 + s * 19 + t * 20;
  public static double CallMany(int a, double b) =>
      Many(a, b, a + 1, b + 1, a + 2, b + 2, a + 3, b + 3, a + 4, b + 4,
           a + 5, b + 5, a + 6, b + 6, a + 7, b + 7, a + 8, b + 8, a + 9,
           b + 9);

  // Static fields: a small one narrows what it stores; the initializer
  // sets scale.
  public static int Count(int a) {
    counter += a;
    return counter;
  }
  public static int Store(int a) {
    small = (byte)a;
    return small;
  }
  public static double Scaled(double a) => a * scale;
  public static int Ready() => ready;
  public static void SetReady(int a) => ready = a;

  // An enum of this assembly is its underlying byte.
  public static Mode Next(Mode m) =>
      m == Mode.Auto ? Mode.Off : (Mode)((int)m + 1);

  // Objects: an allocation, a call that checks its object, a throw.
  public static int Doubled(int a) => Counter.Make().Twice(a);
  public static int Use(Counter c, int a) => c.Twice(a);
  public static void Hello() => Console.WriteLine("hello, CIL");
  public static void Fail(string Message) =>
      throw new InvalidOperationException(Message);

  // Fields, each its own width, after the base class's; a null object
  // raises.
  public static int Read(Holder h) => h.Value;
  public static int Kept(int a) {
    var h = new Holder();
    h.Value = a;
    return Read(h);
  }
  public static long Fields(int a) {
    var s = new Square();
    s.Sides = a;
    s.Tag = (byte)a;
    s.Area = (long)a * a;
    return s.Sides + s.Tag + s.Area;
  }
  public static Square MakeSquare(int a) {
    var s = new Square();
    s.Area = (long)a * a;
    return s;
  }

  // A virtual call goes to the object's type's method; a cast tests the
  // type; a delegate calls the method it holds.
  public static int Corners(Shape s) => s.Corners();
  public static int IsSquare(object o) => o is Square ? 1 : 0;
  public static long AreaOf(object o) => ((Square)o).Area;
  public static int Triple(int a) => a * 3;
  public static int Apply(int a) {
    Op f = Triple;
    return f(a) + 1;
  }

  // Arrays: a length, the bounds, an element's width, a reference to an
  // element, and the check a store to an array of references makes.
  public static int Squares(int n) {
    var a = new short[n];
    for (int i = 0; i < a.Length; i++)
      a[i] = (short)(i * i);
    int s = 0;
    foreach (var v in a)
      s += v;
    return s;
  }
  public static int At(int n, int i) => (new int[n])[i];
  public static int Bump(int i) {
    var a = new int[2];
    ref int r = ref a[i];
    r += 5;
    return a[i];
  }
  public static int StoreShape(int k) {
    Shape[] a = new Square[1];
    a[0] = k == 0 ? new Shape() : new Square();
    return a.Length;
  }

  // A local or an argument whose address a call takes: the callee writes
  // through it, and the caller reads what it wrote.
  public static void AddThree(ref int x) { x += 3; }
  public static void Twice(int v, out long x) { x = v * 2L; }
  public static void Swap(ref byte a, ref byte b) {
    byte t = a;
    a = b;
    b = t;
  }
  public static int RefLocal(int a) {
    int b = a;
    AddThree(ref b);
    return b;
  }
  public static int RefArgument(int a) {
    AddThree(ref a);
    AddThree(ref a);
    return a;
  }
  public static long OutLocal(int a) {
    Twice(a, out long x);
    return x;
  }
  public static int Swapped(int a, int b) {
    byte x = (byte)a, y = (byte)b;
    Swap(ref x, ref y);
    return x * 1000 + y;
  }
  public static int RefCount(int n) {
    int s = 0;
    for (int i = 0; i < n; i++)
      AddThree(ref s);
    return s;
  }

  // Values of a value type, each a copy of the one it is made from.
  public static Pair MakePair(int a) => new Pair(a, a * 3L);
  public static long PairSum(Pair p) => p.Sum();
  public static long Pairs(int a) {
    var p = MakePair(a);
    var q = p;
    q.A = 7;
    var arr = new Pair[2];
    arr[1] = q;
    arr[0].B = 5;
    return PairSum(p) * 1000 + arr[1].A + arr[0].B;
  }
  // A box holds a copy; an unbox of the box gives it back.
  public static int Boxed(int a) {
    object o = a;
    return o is int i ? i + 1 : -1;
  }
  public static long Unboxed(object o) => ((Pair)o).B;
  public static object BoxPair(int a) => new Pair(a, -a);

  // What the lowering leaves out, and says why.
  public static int Guarded(int a) {
    try {
      return 100 / a;
    } catch (DivideByZeroException) {
      return -1;
    }
  }
  public static T Same<T>(T x) => x;
  // A call of a generic method's instance: a function of its own, which
  // the C calls by its arguments' names.
  public static int SameInt(int a) => Same(a) * 2;
  // Narrow arguments, which a call reads from its register's low 32 bits:
  // a bool in the first register and in the third, a short in the second.
  public static int Sign(bool positive) => positive ? 1 : -1;
  public static int Choose(int a, int b, bool first) => first ? a : b;
  public static int AddShort(int a, short s) => a + s;
  // A constrained call of a method the value's type does not override,
  // which the value's boxed object takes.
  public static int ModeHash(int a) => ((Mode)a).GetHashCode();
  public static int Narrow(int a) =>
      Sign(a > 0) * 100 + Choose(a, -a, a == 3) + Choose(7, 9, a < -1) +
      AddShort(a, (short)(a * 1000));
}
