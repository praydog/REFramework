// REFramework.NET (C# API) test suite. Loaded as a source plugin from reframework/plugins/source; writes
// reframework/data/rftest/results/csharp.json in the same format as the Lua and plugin suites.
//
// Uses only the untyped API (TDB lookups, Method.Invoke, MethodHook) and System.* / via.* types common to every RE Engine
// game, so the same file runs in every supported game.
using System;
using System.Collections.Generic;
using System.IO;
using System.Runtime.InteropServices;
using System.Text;
using System.Threading;
using REFrameworkNET;
using REFrameworkNET.Attributes;
using REFrameworkNET.Callbacks;

public class RfTestCsharp {
    class Result { public string Name, Status, Detail; }

    class SkipException : Exception { public SkipException(string m) : base(m) {} }

    static readonly List<Result> s_results = new();
    static readonly object s_lock = new();
    static int s_updates;
    static bool s_finished;

    const string CallbackTest = "Callback(UpdateBehavior, Pre) fires";

    static string ResultsPath() {
        var game = Path.GetDirectoryName(Environment.ProcessPath);
        return Path.Combine(game, "reframework", "data", "rftest", "results", "csharp.json");
    }

    static string Esc(string s) {
        var sb = new StringBuilder();
        foreach (var c in s ?? "") {
            switch (c) {
                case '"': sb.Append("\\\""); break;
                case '\\': sb.Append("\\\\"); break;
                case '\n': sb.Append("\\n"); break;
                case '\r': sb.Append("\\r"); break;
                case '\t': sb.Append("\\t"); break;
                default: if (c < 0x20) sb.AppendFormat("\\u{0:x4}", (int)c); else sb.Append(c); break;
            }
        }
        return sb.ToString();
    }

    // Replaces an earlier entry only if it was pre-recorded as pending; any other repeat of a name is a FAIL of its own,
    // so a PASS can never hide a FAIL.
    static void Record(string name, string status, string detail = "") {
        lock (s_lock) {
            var earlier = s_results.Find(r => r.Name == name);
            if (earlier != null && !earlier.Detail.StartsWith("pending:")) {
                detail = $"recorded twice; second: {status} {detail}";
                name += " (duplicate name)";
                status = "FAIL";
            } else {
                s_results.RemoveAll(r => r.Name == name);
            }
            s_results.Add(new Result { Name = name, Status = status, Detail = detail });
        }
        API.LogInfo($"[rftest] csharp: {status} {name}{(string.IsNullOrEmpty(detail) ? "" : " -- " + detail)}");
    }

    static void Write() {
        lock (s_lock) {
            int pass = 0, fail = 0, skip = 0;
            var sb = new StringBuilder();
            for (int i = 0; i < s_results.Count; i++) {
                var r = s_results[i];
                if (r.Status == "PASS") pass++; else if (r.Status == "SKIP") skip++; else fail++;
                sb.Append(i > 0 ? "," : "").Append($"{{\"name\":\"{Esc(r.Name)}\",\"status\":\"{r.Status}\",\"detail\":\"{Esc(r.Detail)}\"}}");
            }
            var path = ResultsPath();
            Directory.CreateDirectory(Path.GetDirectoryName(path));
            var json = $"{{\"suite\":\"csharp\",\"game\":\"{Esc(Path.GetFileNameWithoutExtension(Environment.ProcessPath))}\",\"pass\":{pass},\"fail\":{fail},\"skip\":{skip},\"tests\":[{sb}]}}";
            File.WriteAllText(path + ".tmp", json);
            File.Move(path + ".tmp", path, true);
            API.LogInfo($"[rftest] csharp: DONE pass={pass} fail={fail} skip={skip} (results written)");
        }
    }

    static void Test(string name, Func<string> body) {
        try {
            Record(name, "PASS", body() ?? "");
        } catch (SkipException e) {
            Record(name, "SKIP", e.Message);
        } catch (Exception e) {
            Record(name, "FAIL", e.Message);
        }
    }

    static void Check(bool ok, string what) { if (!ok) throw new Exception(what); }
    static void Eq<T>(T actual, T expected, string what) {
        if (!EqualityComparer<T>.Default.Equals(actual, expected)) throw new Exception($"{what}: expected {expected}, got {actual}");
    }

    static TypeDefinition Type(string name) {
        var t = TDB.Get().FindType(name);
        if (t == null) throw new SkipException($"{name} is not in this game");
        return t;
    }

    static Method Find(string type, string sig) {
        var m = Type(type).FindMethod(sig);
        if (m == null) throw new SkipException($"{type}.{sig} is not in this game");
        return m;
    }

    static IntPtr Addr(REFrameworkNET.ValueType v) => (IntPtr)(long)v.GetAddress();
    static float ReadF(IntPtr p) => BitConverter.Int32BitsToSingle(Marshal.ReadInt32(p));
    static void WriteF(IntPtr p, float f) => Marshal.WriteInt32(p, BitConverter.SingleToInt32Bits(f));
    static ulong DoubleBits(double d) => (ulong)BitConverter.DoubleToInt64Bits(d);
    static double BitsDouble(ulong u) => BitConverter.Int64BitsToDouble((long)u);

    // Hooks stay installed (the game calls most of these methods too); each acts only on our own call.
    [ThreadStatic] static string t_armed;

    // Main writes the results with the callback test pending; the callback writes them again once it has run 30
    // times. A results file never misses tests: the callback writes only after Main has finished.
    static bool s_mainDone;

    [PluginEntryPoint]
    public static void Main() {
        lock (s_lock) {
            if (!s_finished) Record(CallbackTest, "FAIL", "pending: no UpdateBehavior callback yet");
        }
        try {
            RunTests();
        } catch (Exception e) {
            Record("suite ran to completion", "FAIL", e.ToString());
        }
        lock (s_lock) s_mainDone = true;
        Write();
    }

    [Callback(typeof(UpdateBehavior), CallbackType.Pre)]
    public static void OnUpdateBehavior() {
        if (Volatile.Read(ref s_finished) || Interlocked.Increment(ref s_updates) < 30) return;
        lock (s_lock) {
            if (s_finished) return;
            s_finished = true;
            Record(CallbackTest, "PASS", $"{s_updates} calls");
            if (!s_mainDone) return;
        }
        Write();
    }

    static void RunTests() {
        var tdb = TDB.Get();

        Test("TDB: version, counts, type lookup", () => {
            Check(tdb.GetVersion() >= 67, $"TDB version {tdb.GetVersion()}");
            Check(tdb.GetNumTypes() > 1000, $"{tdb.GetNumTypes()} types");
            Eq(Type("System.String").GetFullName(), "System.String", "FindType name");
            Check(tdb.FindType("RfTest.NoSuchType") == null, "missing type returns null");
            return $"TDB {tdb.GetVersion()}, {tdb.GetNumTypes()} types";
        });

        Test("Method lookup by signature and parameters", () => {
            var m = Find("System.Math", "Max(System.Int32, System.Int32)");
            Eq(m.GetNumParams(), 2u, "param count");
            Check(m.IsStatic(), "Math.Max is static");
            Eq(m.GetReturnType().GetFullName(), "System.Int32", "return type");
            return null;
        });

        Test("Field lookup and offset (via.vec3.y)", () => {
            var f = Type("via.vec3").FindField("y");
            Check(f != null, "field y");
            Eq(f.GetOffsetFromFieldPtr(), 4u, "offset");
            Eq(Type("via.vec3").ValueTypeSize, 16u, "via.vec3 size");
            return null;
        });

        Test("Static invoke: Int32 and Double arguments and returns", () => {
            Eq(Find("System.Math", "Max(System.Int32, System.Int32)").Invoke(null, new object[] { 3, 7 }).DWord, 7u, "Max(3, 7)");
            Eq(Find("System.Math", "Sqrt(System.Double)").Invoke(null, new object[] { 16.0 }).Double, 4.0, "Sqrt(16)");
            return null;
        });

        Test("Managed string: create, instance invoke, returned object", () => {
            var s = VM.CreateString("RfTest");
            Check(s != null, "CreateString");
            Eq((s as IObject).GetTypeDefinition().GetFullName(), "System.String", "type");
            var len = Find("System.String", "get_Length()");
            Eq(len.Invoke(s, new object[0]).DWord, 6u, "get_Length");
            var upper = Find("System.String", "ToUpper()").Invoke(s, new object[0]);
            var obj = ManagedObject.ToManagedObject(upper.Ptr);
            Check(obj != null, "ToUpper returned an object");
            Eq((obj as IObject).GetTypeDefinition().GetFullName(), "System.String", "ToUpper result type");
            Eq(len.Invoke(obj, new object[0]).DWord, 6u, "ToUpper result length");
            return null;
        });

        Test("Struct arguments and struct return (via.vec3.op_Addition)", () => {
            var add = Find("via.vec3", "op_Addition(via.vec3, via.vec3)");
            var a = new REFrameworkNET.ValueType(Type("via.vec3"));
            var b = new REFrameworkNET.ValueType(Type("via.vec3"));
            WriteF(Addr(a), 1); WriteF(Addr(a) + 4, 2); WriteF(Addr(a) + 8, 3);
            WriteF(Addr(b), 4); WriteF(Addr(b) + 4, 5); WriteF(Addr(b) + 8, 6);
            var r = add.Invoke(null, new object[] { a, b });
            var x = BitConverter.ToSingle(BitConverter.GetBytes(r.DWord), 0);
            Eq(x, 5.0f, "result x");
            return null;
        });

        // Before TDB 74, invoke() passes `this` of a value-type method through unchanged.
        Test("ValueType instance call (via.vec3 get_Item / set_Item)", () => {
            var getItem = Find("via.vec3", "get_Item(System.Int32)");
            var setItem = Find("via.vec3", "set_Item(System.Int32, System.Single)");
            var v = new REFrameworkNET.ValueType(Type("via.vec3"));
            WriteF(Addr(v), 1); WriteF(Addr(v) + 4, 2); WriteF(Addr(v) + 8, 3);
            // Invoke wrappers return a Single as a double.
            Eq((float)getItem.Invoke(v, new object[] { 1 }).Double, 2.0f, "get_Item(1)");
            setItem.Invoke(v, new object[] { 2, 7.5f });
            Eq(ReadF(Addr(v) + 8), 7.5f, "z after set_Item(2, 7.5)");
            Eq(ReadF(Addr(v)), 1.0f, "x untouched");
            return null;
        });

        Test("Boxed value type instance call (via.vec3 get_Item)", () => {
            var getItem = Find("via.vec3", "get_Item(System.Int32)");
            var boxed = Type("via.vec3").CreateInstance(0);
            Check(boxed != null, "CreateInstance(via.vec3)");
            var data = (IntPtr)(long)boxed.GetAddress() + 0x10;
            WriteF(data, 1); WriteF(data + 4, 2); WriteF(data + 8, 3);
            Eq((float)getItem.Invoke(boxed, new object[] { 1 }).Double, 2.0f, "get_Item(1)");
            return null;
        });

        // A method System.Enum declares (a reference type) needs a real object as `this`, not the value's data or a
        // fake object header.
        Test("ValueType enum calls a method System.Enum declares (DayOfWeek.GetHashCode)", () => {
            var hash = Find("System.DayOfWeek", "GetHashCode()");
            var v = new REFrameworkNET.ValueType(Type("System.DayOfWeek"));
            System.Runtime.InteropServices.Marshal.WriteInt32(Addr(v), 1);
            Eq(hash.Invoke(v, new object[0]).DWord, 1u, "Monday.GetHashCode()");
            return null;
        });

        Test("MethodHook: args, changing an arg, replacing the return", () => {
            var max = Find("System.Math", "Max(System.Int32, System.Int32)");
            uint seenA = 0, seenB = 0;
            bool fired = false;
            bool post = false;
            max.AddHook(false).AddPre(args => {
                if (t_armed != "max") return PreHookResult.Continue;
                fired = true;
                seenA = (uint)args[1]; seenB = (uint)args[2];
                args[2] = 9;
                return PreHookResult.Continue;
            }).AddPost((ref ulong retval) => {
                if (t_armed != "max") return;
                post = true;
                if (retval == 9) retval = 42;
            });
            t_armed = "max";
            var r = max.Invoke(null, new object[] { 3, 7 }).DWord;
            t_armed = null;
            // The test made this call itself, so a hook that didn't see it is a failure, not an absence.
            Check(fired, "the hook fired for the test's own call");
            Eq(seenA, 3u, "args[1]"); Eq(seenB, 7u, "args[2]");
            Check(post, "post hook ran");
            Eq(r, 42u, "Max(3, 9) with the return replaced");
            return null;
        });

        Test("MethodHook: Skip the original", () => {
            var min = Find("System.Math", "Min(System.Int32, System.Int32)");
            min.AddHook(false).AddPre(args => t_armed == "min" ? PreHookResult.Skip : PreHookResult.Continue)
               .AddPost((ref ulong retval) => { if (t_armed == "min") retval = 99; });
            t_armed = "min";
            var r = min.Invoke(null, new object[] { 3, 7 }).DWord;
            t_armed = null;
            Eq(r, 99u, "skipped Min(3, 7) returns the post hook's value");
            return null;
        });

        // A struct return takes the return buffer as the first native argument, so the Double is in xmm3. Also needs
        // the value-type `this` fix above.
        Test("MethodHook: struct return + Double on a value type (DateTime.AddHours)", () => {
            var addHours = Find("System.DateTime", "AddHours(System.Double)");
            double seen = 0;
            bool fired = false;
            addHours.AddHook(false).AddPre(args => {
                if (t_armed != "addhours") return PreHookResult.Continue;
                fired = true;
                seen = BitsDouble(args[3]);
                args[3] = DoubleBits(1.0);
                return PreHookResult.Continue;
            });
            var dt = new REFrameworkNET.ValueType(Type("System.DateTime"));
            t_armed = "addhours";
            var r = addHours.Invoke(dt, new object[] { 2.5 });
            t_armed = null;
            Check(fired, "the hook fired for the test's own call");
            Eq(seen, 2.5, "args[3]");
            // The return buffer is the InvokeRet; the top two bits of DateTime's data are its Kind.
            Eq(r.QWord & 0x3FFFFFFFFFFFFFFF, 36000000000UL, "ticks of AddHours(1.0) after changing args[3]");
            return null;
        });

        PrimitiveArgumentTests();
    }

    // ---------------------------------------------------------------------------------------------------------------
    // Primitive arguments. A parameter that takes a primitive (Boolean, Char, SByte, Byte, Int16, UInt16, Int32, UInt32,
    // Int64, UInt64, Single, Double) or an enum by value gets the value itself, whether the caller passes a .NET number,
    // a REFramework.NET ValueType of that type, a ValueType of another numeric type (converted) or a boxed value (a
    // ManagedObject of a value type). An out parameter, a System.Object parameter and a struct parameter keep their own
    // encoding (the controls). Each test is a list of rows, one call per row; its failure lists every wrong row
    // ("<row>: got <x>, expected <y>", with the address of the ValueType's data or of the box that was passed), its PASS
    // detail counts the rows and names the methods the game lacks. A row's name says how the value was passed:
    //   .NET   a .NET number (or enum) of the parameter's type     vt     a ValueType of the parameter's type
    //   vt:T   a ValueType of type T                               box:T  the same as a box of type T
    //   box    a box the engine made with create_instance (TypeDefinition.CreateInstance(0)), the value written at +0x10
    //   ebox   the box the engine returns from System.Enum.ToObject(Type, Int32) (enums)
    // A ValueType or a box passed by its address hands the method the address's bits. A ValueType's data and an engine
    // object are 8-byte aligned, so every integral value here has one of its lowest 3 bits set, no value is 0, and the
    // floating ones are far from 0 (an address read as a Double is a denormal, as a Single 0): no address passes for
    // one. Every method returns what it received or writes into a value the test made; a call whose argument is an
    // index or a length is made only after a ValueType and a box were seen to arrive as their values on this build (an
    // address there would be a garbage index).
    // ---------------------------------------------------------------------------------------------------------------
    class AbsentException : Exception { public AbsentException(string what) : base(what) {} }

    class Row { public string Name; public Func<object> Call; public object Want; }

    // What each row passed, for its failure message.
    static readonly List<string> s_argNotes = new();

    static TypeDefinition T(string name) => TDB.Get().FindType(name) ?? throw new AbsentException(name);

    static Method M(string type, string sig) => T(type).FindMethod(sig) ?? throw new AbsentException($"{type}.{sig}");

    static Method M(ManagedObject obj, string sig) {
        var t = (obj as IObject).GetTypeDefinition();
        return t.FindMethod(sig) ?? throw new AbsentException($"{t.GetFullName()}.{sig}");
    }

    static InvokeRet Call(Method m, object obj, params object[] args) {
        var r = m.Invoke(obj, args);
        if (r.ExceptionThrown) throw new Exception($"{m.GetName()} threw an exception in the engine");
        return r;
    }

    static void Put(IntPtr p, object v) {
        if (v is Enum) v = Convert.ChangeType(v, Enum.GetUnderlyingType(v.GetType()));
        switch (v) {
            case bool b: Marshal.WriteByte(p, (byte)(b ? 1 : 0)); break;
            case byte b: Marshal.WriteByte(p, b); break;
            case sbyte b: Marshal.WriteByte(p, unchecked((byte)b)); break;
            case char c: Marshal.WriteInt16(p, unchecked((short)c)); break;
            case short s: Marshal.WriteInt16(p, s); break;
            case ushort s: Marshal.WriteInt16(p, unchecked((short)s)); break;
            case int i: Marshal.WriteInt32(p, i); break;
            case uint i: Marshal.WriteInt32(p, unchecked((int)i)); break;
            case long l: Marshal.WriteInt64(p, l); break;
            case ulong l: Marshal.WriteInt64(p, unchecked((long)l)); break;
            case float f: Marshal.WriteInt32(p, BitConverter.SingleToInt32Bits(f)); break;
            case double d: Marshal.WriteInt64(p, BitConverter.DoubleToInt64Bits(d)); break;
            default: throw new Exception($"the test has no writer for {v.GetType()}");
        }
    }

    static REFrameworkNET.ValueType Vt(string tn, object v) {
        var vt = new REFrameworkNET.ValueType(T(tn));
        Put(Addr(vt), v);
        s_argNotes.Add($"ValueType data at 0x{(long)Addr(vt):x}");
        return vt;
    }

    static ManagedObject Box(string tn, object v) {
        var b = T(tn).CreateInstance(0) ?? throw new Exception($"CreateInstance({tn}) returned null");
        Put((IntPtr)(long)b.GetAddress() + 0x10, v);
        s_argNotes.Add($"box at 0x{b.GetAddress():x}");
        return b;
    }

    static ManagedObject EBox(string tn, object v) {
        var r = Call(M("System.Enum", "ToObject(System.Type, System.Int32)"), null, T(tn), Convert.ToInt32(v));
        var b = ManagedObject.ToManagedObject(r.Ptr) ?? throw new Exception($"Enum.ToObject({tn}, {v}) returned no object");
        var bt = (b as IObject).GetTypeDefinition().GetFullName();
        if (bt != tn) throw new Exception($"Enum.ToObject({tn}, {v}) returned a {bt}");
        s_argNotes.Add($"box at 0x{b.GetAddress():x}");
        return b;
    }

    static readonly Dictionary<string, System.Type> NET_TYPE = new() {
        ["System.Boolean"] = typeof(bool), ["System.Byte"] = typeof(byte), ["System.Int16"] = typeof(short),
        ["System.Int32"] = typeof(int), ["System.Int64"] = typeof(long), ["System.Single"] = typeof(float),
        ["System.Double"] = typeof(double),
    };

    // The argument for one row: v as passed (how), for a parameter of type tn. vt:T and box:T convert v to T first.
    static object Arg(string how, string tn, object v) {
        if (how == ".NET") return v;
        if (how == "vt") return Vt(tn, v);
        if (how == "box") return Box(tn, v);
        if (how == "ebox") return EBox(tn, v);
        var colon = how.IndexOf(':');
        var src = how.Substring(colon + 1);
        if (v is Enum) v = Convert.ChangeType(v, Enum.GetUnderlyingType(v.GetType()));
        if (NET_TYPE.TryGetValue(src, out var nt) && v.GetType() != nt) v = Convert.ChangeType(v, nt);
        return how.StartsWith("vt:") ? Vt(src, v) : Box(src, v);
    }

    static string Show(object v) => v switch {
        null => "null",
        long l => l > 0xFFFF || l < -0xFFFF ? $"{l} (0x{l:x})" : l.ToString(),
        double d => d.ToString("R"),
        string s => s,
        _ => v.ToString(),
    };

    // Doubles compare bit for bit.
    static bool Same(object got, object want) {
        if (want is double w) return got is double g && BitConverter.DoubleToInt64Bits(g) == BitConverter.DoubleToInt64Bits(w);
        return Equals(got, want);
    }

    static string RunRows(List<Row> rows) {
        var wrong = new List<string>();
        var absent = new List<string>();
        int n = 0;
        foreach (var r in rows) {
            s_argNotes.Clear();
            try {
                var got = r.Call();
                n++;
                if (!Same(got, r.Want)) wrong.Add($"{r.Name}: got {Show(got)}, expected {Show(r.Want)}{Notes()}");
            } catch (AbsentException e) {
                if (!absent.Contains(e.Message)) absent.Add(e.Message);
            } catch (Exception e) {
                n++;
                wrong.Add($"{r.Name}: raised {e.GetType().Name}: {e.Message}, expected {Show(r.Want)}{Notes()}");
            }
        }
        if (n == 0) throw new SkipException("not in this game: " + string.Join(", ", absent));
        Check(wrong.Count == 0, $"{wrong.Count} of {n} rows wrong: {string.Join("; ", wrong)}");
        return $"{n} rows" + (absent.Count > 0 ? "; not in this game: " + string.Join(", ", absent) : "");
    }

    static string Notes() => s_argNotes.Count > 0 ? $" ({string.Join(", ", s_argNotes)})" : "";

    static string Short(string tn) => tn.StartsWith("System.") ? tn.Substring(7) : tn;

    // Methods that return the value of their one primitive or enum parameter, by parameter type: integral results as a
    // long, floating ones as a double.
    static readonly Dictionary<string, (string Name, Func<object, object> Call)> IDENTITY = new() {
        ["System.Byte"] = ("Convert.ToInt64(Byte)", x => (long)Call(M("System.Convert", "ToInt64(System.Byte)"), null, x).QWord),
        ["System.Int16"] = ("Convert.ToInt64(Int16)", x => (long)Call(M("System.Convert", "ToInt64(System.Int16)"), null, x).QWord),
        ["System.Int32"] = ("Convert.ToInt64(Int32)", x => (long)Call(M("System.Convert", "ToInt64(System.Int32)"), null, x).QWord),
        ["System.Int64"] = ("via.math.clamp(Int64, min, max)", x =>
            (long)Call(M("via.math", "clamp(System.Int64, System.Int64, System.Int64)"), null, x, long.MinValue, long.MaxValue).QWord),
        ["System.Single"] = ("Convert.ToDouble(Single)", x => Call(M("System.Convert", "ToDouble(System.Single)"), null, x).Double),
        ["System.Double"] = ("via.math.clamp(Double, -1e300, 1e300)", x =>
            Call(M("via.math", "clamp(System.Double, System.Double, System.Double)"), null, x, -1e300, 1e300).Double),
        // Stored into element 1 of a new StringComparison[2] and read back.
        ["System.StringComparison"] = ("StringComparison[].Set(1, x), Get(1)", x => {
            var a = T("System.StringComparison").CreateManagedArray(2) ?? throw new Exception("CreateManagedArray(StringComparison, 2) returned null");
            Call(M(a, "Set(System.Int32, System.StringComparison)"), a, 1, x);
            return (long)(int)Call(M(a, "Get(System.Int32)"), a, 1).DWord;
        }),
    };

    // "abc".Equals("ABC", comparison): true only for the case-insensitive comparisons (OrdinalIgnoreCase = 5 here).
    static bool EqualsIgnoringCase(object comparison) =>
        Call(M("System.String", "Equals(System.String, System.StringComparison)"), VM.CreateString("abc"), "ABC", comparison).Byte != 0;

    // Integral values as a long, floating ones as a double (each arm boxed: a switch expression would make them all double).
    static object ReadValue(REFrameworkNET.ValueType v, string tn) => tn switch {
        "System.Int32" => (object)(long)Marshal.ReadInt32(Addr(v)),
        "System.UInt32" => (object)(long)(uint)Marshal.ReadInt32(Addr(v)),
        "System.Int64" => (object)Marshal.ReadInt64(Addr(v)),
        "System.Single" => (object)(double)ReadF(Addr(v)),
        "System.Double" => (object)BitsDouble((ulong)Marshal.ReadInt64(Addr(v))),
        _ => throw new Exception($"the test has no reader for {tn}"),
    };

    static ManagedObject IntArray(params int[] values) {
        var a = T("System.Int32").CreateManagedArray((uint)values.Length) ?? throw new Exception("CreateManagedArray(Int32) returned null");
        var set = M(a, "Set(System.Int32, System.Int32)");
        for (int i = 0; i < values.Length; i++) Call(set, a, i, values[i]);
        return a;
    }

    static string IntArrayText(ManagedObject a, int count) {
        var get = M(a, "Get(System.Int32)");
        var s = new string[count];
        for (int i = 0; i < count; i++) s[i] = ((int)Call(get, a, i).DWord).ToString();
        return string.Join(" ", s);
    }

    // For calls whose argument is an index or a count: fails the row without the call unless a ValueType and a box of
    // an Int32 arrive as their values on this build.
    static void RequireByValue() {
        var conv = M("System.Convert", "ToInt64(System.Int32)");
        var a = (long)Call(conv, null, Vt("System.Int32", 3)).QWord;
        var b = (long)Call(conv, null, Box("System.Int32", 3)).QWord;
        s_argNotes.Clear();
        if (a != 3 || b != 3) throw new Exception($"not called: a ValueType Int32 3 arrives as {Show(a)} and a box as {Show(b)} on this build, so an index from them would be garbage");
    }

    static void PrimitiveArgumentTests() {
        // Each method returns the value it received. The enum's String.Equals row only shows whether it received
        // OrdinalIgnoreCase. Three rows go through the dynamic call path instead of Method.Invoke: Method.InvokeBoxed
        // (Convert.ToInt64(Int32)) and IObject.Call on a string (Equals).
        Test("a primitive passed as a ValueType or a boxed value arrives as its value", () => {
            var rows = new List<Row>();
            foreach (var (tn, v, want) in new (string, object, object)[] {
                ("System.Byte", (byte)0x5A, 0x5AL), ("System.Int16", (short)-2, -2L), ("System.Int32", -7, -7L),
                ("System.Int64", (1L << 40) + 3, (1L << 40) + 3), ("System.Single", 1.5f, 1.5), ("System.Double", -2.5, -2.5),
                ("System.StringComparison", StringComparison.OrdinalIgnoreCase, 5L) }) {
                var id = IDENTITY[tn];
                foreach (var how in new[] { ".NET", "vt", tn == "System.StringComparison" ? "ebox" : "box" }) {
                    rows.Add(new Row { Name = $"{id.Name} <- {how} {Short(tn)} {Show(v is Enum ? Convert.ToInt64(v) : v)}", Call = () => id.Call(Arg(how, tn, v)), Want = want });
                }
            }
            foreach (var how in new[] { ".NET", "vt", "ebox" }) {
                rows.Add(new Row { Name = $"\"abc\".Equals(\"ABC\", {how} StringComparison 5)", Want = true,
                    Call = () => EqualsIgnoringCase(Arg(how, "System.StringComparison", StringComparison.OrdinalIgnoreCase)) });
            }
            foreach (var how in new[] { ".NET", "vt", "box" }) {
                rows.Add(new Row { Name = $"InvokeBoxed: Convert.ToInt64(Int32) <- {how} Int32 -7", Want = -7L, Call = () =>
                    Convert.ToInt64(M("System.Convert", "ToInt64(System.Int32)").InvokeBoxed(typeof(long), null, new object[] { Arg(how, "System.Int32", -7) })) });
            }
            foreach (var how in new[] { ".NET", "vt", "ebox" }) {
                rows.Add(new Row { Name = $"IObject.Call: \"abc\".Equals(\"ABC\", {how} StringComparison 5)", Want = true, Call = () => {
                    var s = VM.CreateString("abc") as IObject;
                    return Convert.ToBoolean(s.Call("Equals(System.String, System.StringComparison)", "ABC", Arg(how, "System.StringComparison", StringComparison.OrdinalIgnoreCase)));
                } });
            }
            return RunRows(rows);
        });

        // Converted like a C# cast to the parameter's type: integral to floating keeps the value (a UInt64 as unsigned),
        // floating to integral truncates toward 0, an enum and its underlying type pass for each other.
        Test("a ValueType or box of another numeric type is converted to the primitive parameter's type", () => {
            var rows = new List<Row>();
            foreach (var (how, tn, v, want) in new (string, string, object, object)[] {
                ("vt:System.Int32", "System.Double", -7, -7.0),
                ("box:System.Int32", "System.Double", -7, -7.0),
                ("vt:System.Int64", "System.Double", (1L << 53) + 1, 9007199254740992.0),
                ("vt:System.UInt32", "System.Double", 0xFFFFFFFFu, 4294967295.0),
                ("vt:System.UInt64", "System.Double", ulong.MaxValue, 18446744073709551615.0),
                ("box:System.UInt64", "System.Double", 0x8000000000000801UL, (double)0x8000000000000801UL),
                ("vt:System.Byte", "System.Single", (byte)201, 201.0),
                ("vt:System.Double", "System.Single", 0.1, (double)0.1f),
                ("vt:System.Single", "System.Double", 0.1f, (double)0.1f),
                ("box:System.Single", "System.Double", 1.5f, 1.5),
                ("vt:System.Double", "System.Int32", 2.75, 2L),
                ("box:System.Double", "System.Int32", -2.75, -2L),
                ("vt:System.Single", "System.Int32", -1.5f, -1L),
                ("box:System.Single", "System.Int64", 1.5f, 1L),
                ("vt:System.Int16", "System.Int32", (short)-3, -3L),
                ("vt:System.Int64", "System.Int32", -7L, -7L),
                ("vt:System.Byte", "System.Int64", (byte)255, 255L),
                ("vt:System.StringComparison", "System.Int32", 5, 5L),
                ("vt:System.Int32", "System.StringComparison", 5, 5L) }) {
                var id = IDENTITY[tn];
                rows.Add(new Row { Name = $"{how} {Show(v)} to {Short(tn)} ({id.Name})", Want = want, Call = () => {
                    var src = how.Substring(how.IndexOf(':') + 1);
                    return id.Call(how.StartsWith("vt:") ? Vt(src, v) : Box(src, v));
                } });
            }
            return RunRows(rows);
        });

        // Position. Native arguments are (thread context, [this,] parameters...): the first four travel in registers
        // (floating ones in xmm), the rest on the stack. Each row passes one argument as a ValueType or a box and the
        // others as .NET values, so a value landing one position off shows; each method's ".NET" row passes all of them
        // as .NET values.
        //   via.mat4(16 Single) on a ValueType: #1-#2 in xmm2/xmm3, #3-#16 on the stack; via.Color(4 Int32) on a
        //   ValueType: #1-#2 in registers, #3-#4 on the stack; via.math.lerp(3 Single), static: xmm1-xmm3;
        //   "abc".Equals(String, StringComparison #2): the enum in r9 after two strings; String.Compare(String, String,
        //   Boolean #3): r9 after two strings; Array.Copy(Array, Int32 #2, Array, Int32 #4, Int32 #5): r8 and the stack,
        //   between arrays (index and count: called only once a ValueType and a box arrive as their values).
        Test("a primitive ValueType or box reaches its own position among register and stack arguments", () => {
            var rows = new List<Row>();
            void Add(string name, string[] ptypes, object[] baseArgs, Func<object[], object> call, object want, string[] hows, int[] positions) {
                rows.Add(new Row { Name = name + " .NET", Want = want, Call = () => call((object[])baseArgs.Clone()) });
                foreach (var p in positions) {
                    foreach (var how in hows) {
                        rows.Add(new Row { Name = $"{name} #{p} {how}", Want = want, Call = () => {
                            var a = (object[])baseArgs.Clone();
                            a[p - 1] = Arg(how, ptypes[p - 1], a[p - 1]);
                            return call(a);
                        } });
                    }
                }
            }
            string[] Rep(string t, int n) { var r = new string[n]; for (int i = 0; i < n; i++) r[i] = t; return r; }

            var mat4Sig = ".ctor(" + string.Join(", ", Rep("System.Single", 16)) + ")";
            var mat4Base = new object[16];
            var mat4Want = new string[16];
            for (int k = 0; k < 16; k++) { mat4Base[k] = 2.0f * k + 1; mat4Want[k] = (2 * k + 1).ToString(); }
            Add("via.mat4(16 Single)", Rep("System.Single", 16), mat4Base, a => {
                var v = new REFrameworkNET.ValueType(T("via.mat4"));
                Call(M("via.mat4", mat4Sig), v, a);
                var f = new string[16];
                for (int k = 0; k < 16; k++) f[k] = ReadF(Addr(v) + 4 * k).ToString("R");
                return string.Join(" ", f);
            }, string.Join(" ", mat4Want), new[] { "vt", "box", "vt:System.Double", "vt:System.Int32" }, new[] { 1, 2, 3, 4, 5, 9, 16 });

            Add("via.Color(4 Int32)", Rep("System.Int32", 4), new object[] { 0x11, 0x23, 0x35, 0x47 }, a => {
                var v = new REFrameworkNET.ValueType(T("via.Color"));
                Call(M("via.Color", ".ctor(System.Int32, System.Int32, System.Int32, System.Int32)"), v, a);
                var c = new string[4];
                var getters = new[] { "get_r()", "get_g()", "get_b()", "get_a()" };
                for (int k = 0; k < 4; k++) c[k] = (Call(M("via.Color", getters[k]), v).DWord & 0xFF).ToString();
                return string.Join(" ", c);
            }, "17 35 53 71", new[] { "vt", "box", "vt:System.Byte", "vt:System.Int64" }, new[] { 1, 2, 3, 4 });

            Add("via.math.lerp(3 Single)", Rep("System.Single", 3), new object[] { 10.0f, 20.0f, 0.25f },
                a => (double)(float)Call(M("via.math", "lerp(System.Single, System.Single, System.Single)"), null, a).Double,
                12.5, new[] { "vt", "box", "vt:System.Double" }, new[] { 1, 2, 3 });

            Add("\"abc\".Equals(\"ABC\", StringComparison)", new[] { "System.String", "System.StringComparison" },
                new object[] { "ABC", StringComparison.OrdinalIgnoreCase },
                a => Call(M("System.String", "Equals(System.String, System.StringComparison)"), VM.CreateString("abc"), a).Byte != 0,
                true, new[] { "vt", "ebox", "vt:System.Int32" }, new[] { 2 });

            // The .NET false's result is the reference: a culture comparison, not 0 (true would ignore the case: 0).
            foreach (var how in new[] { "vt", "box" }) {
                rows.Add(new Row { Name = $"String.Compare(\"abc\", \"ABC\", Boolean #3) {how} false", Want = "as with a .NET false", Call = () => {
                    var m = M("System.String", "Compare(System.String, System.String, System.Boolean)");
                    var reference = (int)Call(m, null, "abc", "ABC", false).DWord;
                    var got = (int)Call(m, null, "abc", "ABC", Arg(how, "System.Boolean", false)).DWord;
                    if (reference != 0 && got == reference) return "as with a .NET false";
                    return $"{got} (a .NET false gives {reference})";
                } });
            }

            rows.Add(new Row { Name = "Array.Copy(Int32[], Int32, Int32[], Int32, Int32) .NET", Want = "112 113 35 51", Call = () => {
                var src = IntArray(0x11, 0x23, 0x33, 0x47);
                var dst = IntArray(0x70, 0x71, 0x72, 0x73);
                Call(M("System.Array", "Copy(System.Array, System.Int32, System.Array, System.Int32, System.Int32)"), null, src, 1, dst, 2, 2);
                return IntArrayText(dst, 4);
            } });
            foreach (var p in new[] { 2, 4, 5 }) {
                foreach (var how in new[] { "vt", "box" }) {
                    rows.Add(new Row { Name = $"Array.Copy(Int32[], Int32, Int32[], Int32, Int32) #{p} {how}", Want = "112 113 35 51", Call = () => {
                        RequireByValue();
                        var src = IntArray(0x11, 0x23, 0x33, 0x47);
                        var dst = IntArray(0x70, 0x71, 0x72, 0x73);
                        var a = new object[] { src, 1, dst, 2, 2 };
                        a[p - 1] = Arg(how, "System.Int32", a[p - 1]);
                        Call(M("System.Array", "Copy(System.Array, System.Int32, System.Array, System.Int32, System.Int32)"), null, a);
                        return IntArrayText(dst, 4);
                    } });
                }
            }
            return RunRows(rows);
        });

        // Control (passes without the fix): an out parameter given a ValueType gets the ValueType's address, and the
        // method writes its result there. The ValueType starts at 0, so a build passing its value instead would make the
        // method write through a null pointer. The texts fit in 31 bits (DMC5's own parser mishandles larger ones).
        Test("an out parameter given a ValueType receives its address (control)", () => {
            var rows = new List<Row>();
            foreach (var (tn, text, want) in new (string, string, object)[] {
                ("System.Int32", "-123456789", -123456789L), ("System.UInt32", "123456789", 123456789L),
                ("System.Int64", "-123456789", -123456789L), ("System.Single", "1.5", 1.5), ("System.Double", "2.5", 2.5) }) {
                rows.Add(new Row { Name = $"{Short(tn)}.TryParse(\"{text}\", out ValueType)", Want = $"True {Show(want)}", Call = () => {
                    var m = M(tn, $"TryParse(System.String, {tn})");
                    var output = new REFrameworkNET.ValueType(T(tn));
                    var ok = Call(m, null, text, output).Byte != 0;
                    return $"{ok} {Show(ReadValue(output, tn))}";
                } });
            }
            return RunRows(rows);
        });

        // Control (passes without the fix): a System.Object parameter given a boxed primitive or enum gets the box.
        // Passed its value instead, these methods would read an object at that number.
        Test("a System.Object parameter given a boxed primitive receives the box (control)", () => {
            const string OBJ = "System.Object";
            return RunRows(new List<Row> {
                new Row { Name = "Object.Equals(box Int32 5, box Int32 5)", Want = true, Call = () =>
                    Call(M(OBJ, "Equals(System.Object, System.Object)"), null, Box("System.Int32", 5), Box("System.Int32", 5)).Byte != 0 },
                new Row { Name = "Object.Equals(box Int32 5, box Int64 5)", Want = false, Call = () =>
                    Call(M(OBJ, "Equals(System.Object, System.Object)"), null, Box("System.Int32", 5), Box("System.Int64", 5L)).Byte != 0 },
                new Row { Name = "box Int32 7.Equals(Object box Int32 7)", Want = true, Call = () =>
                    Call(M("System.Int32", "Equals(System.Object)"), Box("System.Int32", 7), Box("System.Int32", 7)).Byte != 0 },
                new Row { Name = "Convert.ToInt64(Object box Int16 -2)", Want = -2L, Call = () =>
                    (long)Call(M("System.Convert", "ToInt64(System.Object)"), null, Box("System.Int16", (short)-2)).QWord },
                new Row { Name = "Convert.ToDouble(Object box Single 1.5)", Want = 1.5, Call = () =>
                    Call(M("System.Convert", "ToDouble(System.Object)"), null, Box("System.Single", 1.5f)).Double },
                new Row { Name = "String.Format(\"{0}|{1}|{2}\", box Int32 -7, box Boolean true, ebox DayOfWeek 1)", Want = "-7|True|Monday", Call = () =>
                    M("System.String", "Format(System.String, System.Object, System.Object, System.Object)").InvokeBoxed(typeof(string), null,
                        new object[] { "{0}|{1}|{2}", Box("System.Int32", -7), Box("System.Boolean", true), EBox("System.DayOfWeek", 1) }) },
                new Row { Name = "Enum.GetName(DayOfWeek, ebox DayOfWeek 1)", Want = "Monday", Call = () =>
                    M("System.Enum", "GetName(System.Type, System.Object)").InvokeBoxed(typeof(string), null, new object[] { T("System.DayOfWeek"), EBox("System.DayOfWeek", 1) }) },
                new Row { Name = "Enum.IsDefined(StringComparison, ebox StringComparison 5)", Want = true, Call = () =>
                    Call(M("System.Enum", "IsDefined(System.Type, System.Object)"), null, T("System.StringComparison"), EBox("System.StringComparison", 5)).Byte != 0 },
            });
        });

        // Control (passes without the fix): a struct parameter given a struct ValueType gets the struct (its address), and
        // strings and managed objects keep theirs.
        Test("a struct ValueType, a string and an object keep their own encoding (control)", () => {
            REFrameworkNET.ValueType GuidVt(int first) {
                var g = new REFrameworkNET.ValueType(T("System.Guid"));
                for (int i = 0; i < 16; i++) Marshal.WriteByte(Addr(g) + i, (byte)(first + i));
                return g;
            }
            REFrameworkNET.ValueType Ticks(string tn, long ticks) {
                var v = new REFrameworkNET.ValueType(T(tn));
                Marshal.WriteInt64(Addr(v), ticks);
                return v;
            }
            REFrameworkNET.ValueType Vec3(float x, float y, float z) {
                var v = new REFrameworkNET.ValueType(T("via.vec3"));
                WriteF(Addr(v), x); WriteF(Addr(v) + 4, y); WriteF(Addr(v) + 8, z);
                return v;
            }
            const string OBJ = "System.Object";
            return RunRows(new List<Row> {
                new Row { Name = "via.vec3.op_Addition(via.vec3 ValueType, via.vec3 ValueType): x y", Want = "5 7", Call = () => {
                    var r = Call(M("via.vec3", "op_Addition(via.vec3, via.vec3)"), null, Vec3(1, 2, 3), Vec3(4, 5, 6));
                    return $"{BitConverter.Int32BitsToSingle((int)(uint)r.QWord)} {BitConverter.Int32BitsToSingle((int)(uint)(r.QWord >> 32))}";
                } },
                new Row { Name = "Guid.op_Equality(Guid ValueType, the same bytes)", Want = true, Call = () =>
                    Call(M("System.Guid", "op_Equality(System.Guid, System.Guid)"), null, GuidVt(0x10), GuidVt(0x10)).Byte != 0 },
                new Row { Name = "Guid.op_Equality(Guid ValueType, other bytes)", Want = false, Call = () =>
                    Call(M("System.Guid", "op_Equality(System.Guid, System.Guid)"), null, GuidVt(0x10), GuidVt(0x11)).Byte != 0 },
                new Row { Name = "TimeSpan ValueType.Equals(TimeSpan ValueType)", Want = true, Call = () =>
                    Call(M("System.TimeSpan", "Equals(System.TimeSpan)"), Ticks("System.TimeSpan", 36000000000), Ticks("System.TimeSpan", 36000000000)).Byte != 0 },
                new Row { Name = "DateTime.op_Subtraction(DateTime ValueType, TimeSpan ValueType)", Want = 631139040000000000L - 36000000000L, Call = () =>
                    (long)(Call(M("System.DateTime", "op_Subtraction(System.DateTime, System.TimeSpan)"), null,
                        Ticks("System.DateTime", 631139040000000000), Ticks("System.TimeSpan", 36000000000)).QWord & 0x3FFFFFFFFFFFFFFF) },
                new Row { Name = "Object.Equals(string, the same string)", Want = true, Call = () => {
                    var s = VM.CreateString("x");
                    return Call(M(OBJ, "Equals(System.Object, System.Object)"), null, s, s).Byte != 0;
                } },
                new Row { Name = "Object.Equals(Int32[] object, another Int32[] object)", Want = false, Call = () =>
                    Call(M(OBJ, "Equals(System.Object, System.Object)"), null, IntArray(1), IntArray(1)).Byte != 0 },
                new Row { Name = "String.Concat(\"ab\", \"cd\") (.NET strings)", Want = "abcd", Call = () =>
                    M("System.String", "Concat(System.String, System.String)").InvokeBoxed(typeof(string), null, new object[] { "ab", "cd" }) },
            });
        });
    }
}
