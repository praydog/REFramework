// REFramework.NET (C# API) test suite. Loaded as a source plugin from reframework/plugins/source; writes
// reframework/data/rftest/results/csharp.json in the same format as the Lua and plugin suites.
//
// Uses the untyped API (TDB lookups, Method.Invoke, MethodHook) and System.* / via.* types common to every RE Engine
// game, so the same file runs in every supported game. The one generated typed proxy it calls is looked up by reflection.
using System;
using System.Collections;
using System.Collections.Generic;
using System.IO;
using System.Reflection;
using System.Runtime.CompilerServices;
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
    const string CallbackPostTest = "Callback(UpdateBehavior, Post) fires in Post, not Pre";
    static bool s_postMarkersInstalled;
    static bool s_postMarkersActive;
    static bool s_afterUpdateBehaviorPre;
    static int s_postTotal;
    static int s_postAfterPre;
    static bool s_postFinished;

    // Control (passes on master on purpose): the attribute form that already worked. A [Callback(UpdateBehavior, Pre)]
    // method runs in Pre, i.e. outside the window between UpdateBehavior.Pre and UpdateBehavior.Post. It has markers of
    // its own, so it keeps measuring after the Post test above has removed its markers.
    const string CallbackPreWindowTest = "Callback(UpdateBehavior, Pre) fires in Pre, not Post";
    static bool s_preWindowMarkersInstalled;
    static bool s_preWindowMarkersActive;
    static bool s_preWindowAfterPre;
    static int s_preWindowTotal;
    static int s_preWindowOutside;
    static bool s_preWindowFinished;

    // The same check as the UpdateBehavior Post test for a second callback type, LockScene (an entry FreeCam and
    // Graphics use in every game): CallbackAttribute is generic over the type, so the Post form must hold for any.
    const string CallbackLockScenePostTest = "Callback(LockScene, Post) fires in Post, not Pre";
    static bool s_lockSceneMarkersInstalled;
    static bool s_lockSceneMarkersActive;
    static bool s_afterLockScenePre;
    static int s_lockSceneTotal;
    static int s_lockSceneAfterPre;
    static bool s_lockSceneFinished;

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
    static bool s_frameDone;

    [PluginEntryPoint]
    public static void Main() {
        lock (s_lock) {
            if (!s_finished) Record(CallbackTest, "FAIL", "pending: no UpdateBehavior callback yet");
            if (!s_postFinished) Record(CallbackPostTest, "FAIL", "pending: no UpdateBehavior Post callback yet");
            if (!s_preWindowFinished) Record(CallbackPreWindowTest, "FAIL", "pending: the Pre window check did not finish");
            if (!s_lockSceneFinished) Record(CallbackLockScenePostTest, "FAIL", "pending: no LockScene Post callback yet");
            Record(FrameThreadTest, "FAIL", "pending: the C# thread did not finish");
            Record(FrameLocalsTest, "FAIL", "pending: the C# thread did not finish");
            Record(StrongFinalizeTest, "FAIL", "pending: waiting for the other tests");
            Record(ReleasedFinalizeTest, "FAIL", "pending: waiting for the other tests");
            Record(GoneFinalizeTest, "FAIL", "pending: waiting for the other tests");
        }
        try {
            RunTests();
        } catch (Exception e) {
            Record("suite ran to completion", "FAIL", e.ToString());
        }
        new Thread(FrameThreadMain) { IsBackground = true }.Start();
        lock (s_lock) s_mainDone = true;
        Write();
    }

    [MethodImpl(MethodImplOptions.NoInlining)]
    static void ForceFinalization() {
        GC.Collect(GC.MaxGeneration, GCCollectionMode.Forced, true, true);
        GC.WaitForPendingFinalizers();
        GC.Collect(GC.MaxGeneration, GCCollectionMode.Forced, true, true);
    }

    // ---------------------------------------------------------------------------------------------------------------
    // Finalizing a wrapper. A ManagedObject that holds no engine reference (the wrapper of a local, or one whose
    // reference was released) has nothing to release when .NET finalizes it, and its object may be gone by then: the
    // engine frees a local when it collects locals and an object at its last release. If that memory went back to
    // Windows, a read of the object on the finalizer thread kills the game (the SF6 crash this was found by). Whether and
    // when the engine returns memory depends on the game (RE4 keeps even 16 MiB arrays in its own heap; SF6 maps the range
    // again within a frame), so the crash test doesn't wait for the engine: it makes the wrapper of a local whose memory
    // is its own. It copies a new local's header (type pointer and negative count) into a page it commits itself, gets the
    // wrapper REFramework.NET makes for that address (a local's: weak, holds nothing), then decommits the page, keeping
    // the range reserved so nothing else can map it. A read of the object now faults every time, in every game. It records
    // a FAIL first, so a build that reads leaves that FAIL. The two controls (they pass on the build before the fix too)
    // check that a wrapper which holds a reference still gives it back exactly once. The steps run one after another from
    // the UpdateBehavior callback, after every other test.
    // ---------------------------------------------------------------------------------------------------------------
    const string StrongFinalizeTest = "finalizing a wrapper that holds a reference releases it exactly once";
    const string ReleasedFinalizeTest = "finalizing a wrapper whose reference was released does not release again";
    const string GoneFinalizeTest = "finalizing the wrapper of a local whose memory is gone does not read it";

    enum FinalizeStep { Controls, Gone, Done }
    static FinalizeStep s_finalizeStep; // only the UpdateBehavior callback reads and writes it
    static readonly List<object> s_finalizeKeep = new();
    static ManagedObject s_goneObj;

    static void StepFinalizeTests() {
        switch (s_finalizeStep) {
            case FinalizeStep.Controls:
                Test(StrongFinalizeTest, StrongFinalize);
                Test(ReleasedFinalizeTest, ReleasedFinalize);
                Write();
                s_finalizeStep = FinalizeStep.Gone;
                break;
            case FinalizeStep.Gone:
                GoneFinalize();
                s_finalizeStep = FinalizeStep.Done;
                break;
        }
    }

    [DllImport("kernel32.dll")]
    static extern IntPtr VirtualAlloc(IntPtr lpAddress, UIntPtr dwSize, uint flAllocationType, uint flProtect);
    [DllImport("kernel32.dll")]
    static extern bool VirtualFree(IntPtr lpAddress, UIntPtr dwSize, uint dwFreeType);
    const uint MEM_COMMIT = 0x1000, MEM_RESERVE = 0x2000, MEM_DECOMMIT = 0x4000, MEM_RELEASE = 0x8000, PAGE_READWRITE = 0x04;
    const int PageBytes = 0x1000;
    const int HeaderBytes = 0x10; // type pointer at +0, reference count at +8: all a local's wrapper reads

    [MethodImpl(MethodImplOptions.NoInlining)]
    static WeakReference<ManagedObject> Drop(ref ManagedObject o) {
        var wr = new WeakReference<ManagedObject>(o);
        o = null;
        return wr;
    }

    // A second wrapper of a global object: ManagedObject.FromAddress makes a cached one, which takes its own reference.
    [MethodImpl(MethodImplOptions.NoInlining)]
    static WeakReference<ManagedObject> SecondWrapper(ManagedObject first, bool release, out int held, out int released) {
        var b = ManagedObject.FromAddress(first.GetAddress());
        Check(b != null && !ReferenceEquals(b, first), "FromAddress made a second wrapper");
        held = first.GetReferenceCount();
        if (release) b.ReleaseIfGlobalized();
        released = first.GetReferenceCount();
        return new WeakReference<ManagedObject>(b);
    }

    static ManagedObject GlobalArray(out int local) {
        var a = Type("System.Object").CreateManagedArray(4);
        Check(a != null, "CreateManagedArray(System.Object, 4) returned null");
        local = a.GetReferenceCount();
        a.Globalize();
        s_finalizeKeep.Add(a); // stays referenced for good: its own finalizer never runs
        return a;
    }

    // Control: the finalizer of a wrapper that holds a reference gives it back, once.
    static string StrongFinalize() {
        var a = GlobalArray(out var local);
        var start = a.GetReferenceCount();
        var wr = SecondWrapper(a, false, out var held, out var unchanged);
        ForceFinalization();
        var after = a.GetReferenceCount();
        var detail = $"count {local} when made, {start} once Globalized, {held} with a second wrapper, {after} after that wrapper was finalized";
        Check(local < 0, "the new array is a local (" + detail + ")");
        Eq(start, 1, "count once Globalized (" + detail + ")");
        Eq(held, 2, "count with the second wrapper (" + detail + ")");
        Check(!wr.TryGetTarget(out ManagedObject unused), "the second wrapper was finalized (" + detail + ")");
        Eq(after, 1, "count after the finalizer (2: it kept the reference; 0: it released one it did not hold; " + detail + ")");
        return detail;
    }

    // Control: ReleaseIfGlobalized gave the reference back; the finalizer must not release a second time.
    static string ReleasedFinalize() {
        var a = GlobalArray(out var local);
        var start = a.GetReferenceCount();
        var wr = SecondWrapper(a, true, out var held, out var released);
        ForceFinalization();
        var after = a.GetReferenceCount();
        var detail = $"count {local} when made, {start} once Globalized, {held} with a second wrapper, {released} after its " +
            $"ReleaseIfGlobalized, {after} after that wrapper was finalized";
        Eq(start, 1, "count once Globalized (" + detail + ")");
        Eq(held, 2, "count with the second wrapper (" + detail + ")");
        Eq(released, 1, "count after ReleaseIfGlobalized (" + detail + ")");
        Check(!wr.TryGetTarget(out ManagedObject unused), "the second wrapper was finalized (" + detail + ")");
        Eq(after, 1, "count after the finalizer (0: it released again; " + detail + ")");
        return detail;
    }

    // The wrapper of a local whose memory is gone (see the section comment).
    static void GoneFinalize() {
        IntPtr page = IntPtr.Zero;
        try {
            var real = Type("System.Object").CreateManagedArray(1);
            Check(real != null, "CreateManagedArray(System.Object, 1) returned null");
            s_finalizeKeep.Add(real); // its own wrapper is never finalized
            var realCount = real.GetReferenceCount();
            page = VirtualAlloc(IntPtr.Zero, (UIntPtr)PageBytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
            Check(page != IntPtr.Zero, "VirtualAlloc of a page failed");
            var header = new byte[HeaderBytes];
            Marshal.Copy((IntPtr)(long)real.GetAddress(), header, 0, HeaderBytes);
            Marshal.Copy(header, 0, page, HeaderBytes);
            s_goneObj = ManagedObject.FromAddress((ulong)(long)page);
            var made = $"new local count {realCount}; copy at 0x{(long)page:X}";
            Check(realCount < 0, "the new array is a local (" + made + ")");
            Check(s_goneObj != null, "FromAddress took the copy for a managed object (" + made + ")");
            Check(!ReferenceEquals(s_goneObj, real) && s_goneObj.GetAddress() == (ulong)(long)page, "FromAddress made a wrapper for the copy (" + made + ")");
            var count = s_goneObj.GetReferenceCount();
            made += $", its wrapper's count {count}";
            Check(count < 0, "the copy's wrapper sees a local (" + made + ")");
            Check(VirtualFree(page, (UIntPtr)PageBytes, MEM_DECOMMIT), "decommitting the page failed (" + made + ")");
            Record(GoneFinalizeTest, "FAIL", $"pending: {made}; page decommitted; finalizing its wrapper (crashed?)");
            Write();
            var wr = Drop(ref s_goneObj);
            ForceFinalization();
            Check(!wr.TryGetTarget(out ManagedObject unused), "the wrapper was not finalized (" + made + ")");
            Record(GoneFinalizeTest, "PASS", made + "; page decommitted; its wrapper finalized");
        } catch (Exception e) {
            if (s_goneObj != null) s_finalizeKeep.Add(s_goneObj); // never finalized
            s_goneObj = null;
            Record(GoneFinalizeTest, "FAIL", e.Message);
        }
        if (page != IntPtr.Zero) VirtualFree(page, UIntPtr.Zero, MEM_RELEASE);
        Write();
    }

    [Callback(typeof(UpdateBehavior), CallbackType.Pre)]
    public static void OnUpdateBehavior() {
        if (!s_postMarkersInstalled) {
            s_postMarkersInstalled = true;
            UpdateBehavior.Pre += OnUpdateBehaviorPreMarker;
            UpdateBehavior.Post += OnUpdateBehaviorPostMarker;
        }
        if (s_finalizeStep == FinalizeStep.Done) return;

        if (!Volatile.Read(ref s_finished)) {
            if (Interlocked.Increment(ref s_updates) < 30) return;
            lock (s_lock) {
                if (!s_finished) {
                    s_finished = true;
                    Record(CallbackTest, "PASS", $"{s_updates} calls");
                    if (s_mainDone) Write();
                }
            }
            return;
        }

        bool ready;
        lock (s_lock) ready = s_finished && s_mainDone && s_frameDone;
        if (ready) StepFinalizeTests();
    }

    static void OnUpdateBehaviorPreMarker() {
        if (s_postMarkersActive) s_afterUpdateBehaviorPre = true;
    }

    static void OnUpdateBehaviorPostMarker() {
        s_afterUpdateBehaviorPre = false;
        s_postMarkersActive = true;
    }

    [Callback(typeof(UpdateBehavior), CallbackType.Post)]
    public static void OnUpdateBehaviorPost() {
        if (Volatile.Read(ref s_postFinished) || !s_postMarkersActive) return;

        bool afterPre = s_afterUpdateBehaviorPre;
        int total = Interlocked.Increment(ref s_postTotal);
        if (afterPre) Interlocked.Increment(ref s_postAfterPre);
        if (total < 30) return;

        lock (s_lock) {
            if (s_postFinished) return;
            s_postFinished = true;
            UpdateBehavior.Pre -= OnUpdateBehaviorPreMarker;
            UpdateBehavior.Post -= OnUpdateBehaviorPostMarker;
            int inPost = s_postAfterPre;
            var detail = $"{inPost} of {total} [Callback(UpdateBehavior, Post)] calls ran after UpdateBehavior.Pre and before UpdateBehavior.Post";
            Record(CallbackPostTest, inPost == total ? "PASS" : "FAIL", detail);
            if (!s_mainDone) return;
        }
        Write();
    }

    [Callback(typeof(UpdateBehavior), CallbackType.Pre)]
    public static void OnUpdateBehaviorPreWindow() {
        if (!s_preWindowMarkersInstalled) {
            s_preWindowMarkersInstalled = true;
            UpdateBehavior.Pre += OnPreWindowPreMarker;
            UpdateBehavior.Post += OnPreWindowPostMarker;
        }
        if (Volatile.Read(ref s_preWindowFinished) || !s_preWindowMarkersActive) return;

        bool afterPre = s_preWindowAfterPre;
        int total = Interlocked.Increment(ref s_preWindowTotal);
        if (!afterPre) Interlocked.Increment(ref s_preWindowOutside);
        if (total < 30) return;

        lock (s_lock) {
            if (s_preWindowFinished) return;
            s_preWindowFinished = true;
            UpdateBehavior.Pre -= OnPreWindowPreMarker;
            UpdateBehavior.Post -= OnPreWindowPostMarker;
            int outside = s_preWindowOutside;
            var detail = $"{outside} of {total} [Callback(UpdateBehavior, Pre)] calls ran outside the window between UpdateBehavior.Pre and UpdateBehavior.Post";
            Record(CallbackPreWindowTest, outside == total ? "PASS" : "FAIL", detail);
            if (!s_mainDone) return;
        }
        Write();
    }

    static void OnPreWindowPreMarker() {
        if (s_preWindowMarkersActive) s_preWindowAfterPre = true;
    }

    static void OnPreWindowPostMarker() {
        s_preWindowAfterPre = false;
        s_preWindowMarkersActive = true;
    }

    // The markers are added from the attribute method's first call, after the attribute installed it, so in each
    // invocation list the attribute method comes before the marker.
    [Callback(typeof(LockScene), CallbackType.Post)]
    public static void OnLockScenePost() {
        if (!s_lockSceneMarkersInstalled) {
            s_lockSceneMarkersInstalled = true;
            LockScene.Pre += OnLockScenePreMarker;
            LockScene.Post += OnLockScenePostMarker;
        }
        if (Volatile.Read(ref s_lockSceneFinished) || !s_lockSceneMarkersActive) return;

        bool afterPre = s_afterLockScenePre;
        int total = Interlocked.Increment(ref s_lockSceneTotal);
        if (afterPre) Interlocked.Increment(ref s_lockSceneAfterPre);
        if (total < 30) return;

        lock (s_lock) {
            if (s_lockSceneFinished) return;
            s_lockSceneFinished = true;
            LockScene.Pre -= OnLockScenePreMarker;
            LockScene.Post -= OnLockScenePostMarker;
            int inPost = s_lockSceneAfterPre;
            var detail = $"{inPost} of {total} [Callback(LockScene, Post)] calls ran after LockScene.Pre and before LockScene.Post";
            Record(CallbackLockScenePostTest, inPost == total ? "PASS" : "FAIL", detail);
            if (!s_mainDone) return;
        }
        Write();
    }

    static void OnLockScenePreMarker() {
        if (s_lockSceneMarkersActive) s_afterLockScenePre = true;
    }

    static void OnLockScenePostMarker() {
        s_afterLockScenePre = false;
        s_lockSceneMarkersActive = true;
    }

    // ---------------------------------------------------------------------------------------------------------------
    // A ManagedFrame on a thread of the plugin's own (plugin API 1.17, #1910). Calls into the game from a thread the game
    // doesn't run are outside any engine frame: when no other thread holds one, the engine destroys an object at its
    // last release at once, while the thread may still allocate from the object's page (the #1910 stress from a plugin's
    // own thread crashed RE4 within 17 s). Inside a ManagedFrame the engine defers that release to the frame's end. The
    // thread makes the Lua suite's engine store/release pair: System.Array.SetValue of a new array (a, the first object
    // of a new local engine page) into a kept array, then SetValue(null) at that index. A second array in the page is
    // kept (Globalize), so an immediate release frees nothing else, and a third gets the same store/release after the
    // tracked one (the engine carries out deferred releases only from two on). Every wrapper the test makes stays
    // referenced for good, so no finalizer reads an object or page after the frame. The thread records the result and
    // writes the file again once Main is done; the runner waits for the pending entry.
    // ---------------------------------------------------------------------------------------------------------------
    const string FrameThreadTest = "an object the engine releases on a C# thread inside a ManagedFrame stays alive until the frame's end";
    static readonly List<object> s_frameObjects = new();

    static void FrameThreadMain() {
        foreach (var (name, test) in new (string, Func<string>)[] { (FrameThreadTest, FrameThreadPair), (FrameLocalsTest, FrameLocals) }) {
            string status = "FAIL", detail;
            try {
                detail = test();
                status = "PASS";
            } catch (SkipException e) {
                status = "SKIP";
                detail = e.Message;
            } catch (Exception e) {
                detail = e.Message;
            }
            Record(name, status, detail);
        }
        lock (s_lock) {
            s_frameDone = true;
            if (!s_mainDone) return;
        }
        Write();
    }

    static int CountAt(long addr) => Marshal.ReadInt32((IntPtr)(addr + 0x8)); // reference count: int32 at +0x8
    static int SlotAt(long addr) => Marshal.ReadByte((IntPtr)(addr + 0xE)); // k: byte at +0xE, 0 when not in a page
    static long PageAt(long addr) { var k = SlotAt(addr); return k == 0 ? 0 : addr - 16L * k; }
    static long AddrOf(ManagedObject o) => (long)o.GetAddress();

    static string FrameThreadPair() {
        var setValue = Find("System.Array", "SetValue(System.Object, System.Int32)");
        var objectT = Type("System.Object");
        ManagedObject a = null, keep = null, second = null, holder;
        long page = 0;
        int stored, before, count, after;
        bool opened;
        using (var frame = new ManagedFrame()) {
            opened = frame.Opened;
            holder = objectT.CreateManagedArray(2).Globalize();
            s_frameObjects.Add(holder);
            NewPagePair(objectT, out a, out keep, out second, out page);
            setValue.Invoke(holder, new object[] { a, 0 });
            stored = CountAt(AddrOf(a));
            before = CountAt(page);
            setValue.Invoke(holder, new object[] { null, 0 });
            count = CountAt(AddrOf(a));
            after = CountAt(page);
            setValue.Invoke(holder, new object[] { second, 1 });
            setValue.Invoke(holder, new object[] { null, 1 });
        }
        // The page stays alive while keep holds it, so a's header is live memory.
        var watch = System.Diagnostics.Stopwatch.StartNew();
        var aCount = CountAt(AddrOf(a));
        while (aCount != 0 && watch.ElapsedMilliseconds < 10000) {
            Thread.Sleep(10);
            aCount = CountAt(AddrOf(a));
        }
        var detail = $"frame opened {opened}; array count {stored} once stored, {count} right after SetValue(null) (0: destroyed " +
            $"at once), {aCount} {watch.ElapsedMilliseconds} ms after the frame's end; page count {before} -> {after}";
        Check(opened, "ManagedFrame opened a frame (" + detail + ")");
        Eq(stored, 1, "array count once SetValue stored it (" + detail + ")");
        Eq(before, 2, "page count with both arrays global (" + detail + ")");
        Eq(count, 1, "array count right after SetValue(null) (0: the engine destroyed it at once; " + detail + ")");
        Eq(after, 2, "page count right after SetValue(null) (" + detail + ")");
        Eq(aCount, 0, "array count within 10 s of the frame's end (the release must still happen; " + detail + ")");
        return detail;
    }

    // New arrays until one is the first object (k = 4) of a page that is still local (count < 0, and k = 0 for the page
    // itself) and the next one lands in the same page, as new_page_pair in the Lua suite: a and keep. keep is made global
    // (Globalize: the page then has one reference, keep's), second is the next array in the page; a stays a local.
    static void NewPagePair(TypeDefinition objectT, out ManagedObject a, out ManagedObject keep, out ManagedObject second, out long page) {
        a = null; keep = null; page = 0;
        ManagedObject first = null;
        long firstPage = 0;
        for (int i = 0; i < 400 && a == null; i++) {
            var arr = objectT.CreateManagedArray(4);
            s_frameObjects.Add(arr);
            var p = PageAt(AddrOf(arr));
            if (first != null && p == firstPage) {
                a = first; keep = arr; page = p;
                break;
            }
            first = null;
            if (SlotAt(AddrOf(arr)) == 4 && p != 0 && CountAt(p) < 0 && SlotAt(p) == 0) { first = arr; firstPage = p; }
        }
        if (a == null) throw new SkipException("no new System.Object[4] array started a local engine page in 400 allocations");
        second = objectT.CreateManagedArray(4);
        s_frameObjects.Add(second);
        keep.Globalize();
        if (CountAt(page) != 1 || CountAt(AddrOf(keep)) != 1 || PageAt(AddrOf(second)) != page) {
            throw new SkipException($"engine page layout not recognized: page count {CountAt(page)}, kept array count " +
                $"{CountAt(AddrOf(keep))}, next array in the page {PageAt(AddrOf(second)) == page}");
        }
    }

    // The thread's locals (#1910): on a thread the game doesn't run no engine transition collects them, so the
    // ManagedFrame's end must (its LocalFrameGC). LocalFrameGC rewinds the thread's page to its high-water mark (the end
    // of the last Globalized object in it) and zero-fills everything above, which collects the locals there
    // (reframework#engine-invariants). keep, Globalized, holds the page and sets that mark; second, the next new array in
    // the page, is never stored anywhere: a local (negative count) inside the frame, zeroed (count 0) when the frame
    // ends, while keep stays at 1. Without the collection second stays a local for good, with every other local the
    // thread made.
    const string FrameLocalsTest = "an object a C# thread creates inside a ManagedFrame that nothing holds is collected at the frame's end";

    static string FrameLocals() {
        var objectT = Type("System.Object");
        ManagedObject a, keep, second;
        long page;
        int local;
        bool opened;
        using (var frame = new ManagedFrame()) {
            opened = frame.Opened;
            NewPagePair(objectT, out a, out keep, out second, out page);
            local = CountAt(AddrOf(second));
        }
        var after = CountAt(AddrOf(second));
        var keepAfter = CountAt(AddrOf(keep));
        var detail = $"frame opened {opened}; unheld array count {local} in the frame (negative: a local), {after} right after the frame's " +
            $"end (0: collected); kept array {keepAfter}; page count {CountAt(page)} (array below the kept one {CountAt(AddrOf(a))})";
        Check(opened, "ManagedFrame opened a frame (" + detail + ")");
        Check(local < 0, "the array is a local inside the frame (" + detail + ")");
        Eq(after, 0, "unheld array count right after the frame's end (" + detail + ")");
        Eq(keepAfter, 1, "kept array count right after the frame's end (" + detail + ")");
        return detail;
    }

    [MethodImpl(MethodImplOptions.NoInlining)]
    static object CompileAndLoadTempPlugin(string prefix, string source, Type pmType, Type psType, List<Assembly> deps, List<string> tempFiles) {
        Assembly compilerAsm = null;
        foreach (var a in AppDomain.CurrentDomain.GetAssemblies()) {
            if (a.GetType("REFrameworkNET.Compiler", false) != null) {
                compilerAsm = a;
                break;
            }
        }
        Check(compilerAsm != null, "REFrameworkNET.Compiler assembly not found");
        var compilerType = compilerAsm.GetType("REFrameworkNET.Compiler", true);
        var compileM = compilerType.GetMethod("Compile", BindingFlags.Public | BindingFlags.Static);
        Check(compileM != null, "REFrameworkNET.Compiler.Compile not found");

        var path = Path.Combine(Path.GetTempPath(), $"rftest_{prefix}_{Guid.NewGuid():N}.cs");
        File.WriteAllText(path, source);
        tempFiles.Add(path);

        var bytecode = (byte[])compileM.Invoke(null, new object[] { path, typeof(REFrameworkNET.API).Assembly, deps });
        Check(bytecode != null && bytecode.Length > 0, $"Compiler.Compile returned null/empty for {prefix}");

        var psCtor = psType.GetConstructor(BindingFlags.Instance | BindingFlags.Public | BindingFlags.NonPublic, null, new[] { typeof(string), typeof(bool) }, null);
        Check(psCtor != null, "PluginState(string, bool) constructor not found");
        var state = psCtor.Invoke(new object[] { path, true });

        var lcField = psType.GetField("load_context", BindingFlags.Instance | BindingFlags.Public | BindingFlags.NonPublic);
        var assemField = psType.GetField("assembly", BindingFlags.Instance | BindingFlags.Public | BindingFlags.NonPublic);
        var triggerLoadM = pmType.GetMethod("TriggerPluginLoad", BindingFlags.Static | BindingFlags.Public | BindingFlags.NonPublic);
        Check(lcField != null && assemField != null && triggerLoadM != null, "PluginState/PluginManager reflection members missing");

        var lc = lcField.GetValue(state);
        var loadFromStreamM = lc.GetType().GetMethod("LoadFromStream", new[] { typeof(Stream) });
        Check(loadFromStreamM != null, "LoadFromStream(Stream) not found");
        Assembly loaded;
        using (var ms = new MemoryStream(bytecode)) {
            loaded = (Assembly)loadFromStreamM.Invoke(lc, new object[] { ms });
        }
        Check(loaded != null, $"LoadFromStream returned null for {prefix}");
        assemField.SetValue(state, loaded);

        var ok = (bool)triggerLoadM.Invoke(null, new object[] { state });
        Check(ok, $"TriggerPluginLoad returned false for {prefix}");
        return state;
    }

    sealed class FinalizerBlocker {
        readonly ManualResetEventSlim _entered;
        readonly ManualResetEventSlim _release;
        public FinalizerBlocker(ManualResetEventSlim entered, ManualResetEventSlim release) {
            _entered = entered;
            _release = release;
        }
        ~FinalizerBlocker() {
            _entered.Set();
            _release.Wait(5000);
        }
    }

    [MethodImpl(MethodImplOptions.NoInlining)]
    static void QueueFinalizerBlocker(ManualResetEventSlim entered, ManualResetEventSlim release) {
        new FinalizerBlocker(entered, release);
    }

    // The wrapper CreateManagedArray returns is made while the array is a local, so it is not cached; Globalize() on it
    // makes the array global and holds its reference for as long as the caller keeps that wrapper (keep).
    [MethodImpl(MethodImplOptions.NoInlining)]
    static ulong CreateGlobalizedObject(TypeDefinition objectT, out ManagedObject keep) {
        var inner = objectT.CreateManagedArray(1);
        Check(inner != null, "CreateManagedArray(System.Object, 1) returned null");
        keep = inner.Globalize();
        return inner.GetAddress();
    }

    [MethodImpl(MethodImplOptions.NoInlining)]
    static void WrapCachedAndDrop(ulong addr) {
        var w = ManagedObject.ToManagedObject(addr);
        Check(w != null, "ManagedObject.ToManagedObject returned null for live globalized object");
    }

    // ManagedObject::Cache<ManagedObject>'s dictionary (native address -> WeakReference to the cached wrapper), the cache
    // ToManagedObject() looks wrappers up in. Read by reflection: the tests below check which addresses have an entry.
    static System.Collections.IDictionary WrapperCache() {
        var cacheT = typeof(ManagedObject).GetNestedType("Cache<REFrameworkNET::ManagedObject>", BindingFlags.Public | BindingFlags.NonPublic);
        Check(cacheT != null, "ManagedObject has no nested type Cache<REFrameworkNET::ManagedObject>");
        var impl = cacheT.GetField("s_impl", BindingFlags.NonPublic | BindingFlags.Static)?.GetValue(null);
        Check(impl != null, "Cache<ManagedObject>.s_impl not found");
        var dict = impl.GetType().GetField("cache", BindingFlags.Public | BindingFlags.NonPublic | BindingFlags.Instance)?.GetValue(impl) as System.Collections.IDictionary;
        Check(dict != null, "Cache<ManagedObject>.s_impl.cache not found");
        return dict;
    }

    // The wrapper the cache entry for addr points to; null when there is no entry or its wrapper is dead.
    static ManagedObject CachedTarget(System.Collections.IDictionary cache, ulong addr) {
        return cache[addr] is WeakReference<ManagedObject> weak && weak.TryGetTarget(out var target) ? target : null;
    }

    static List<string> EntriesLeft(System.Collections.IDictionary cache, ulong[] addrs) {
        var left = new List<string>();
        foreach (var a in addrs) if (cache.Contains(a)) left.Add($"0x{a:X}");
        return left;
    }

    static void CollectAndFinalize() {
        GC.Collect(GC.MaxGeneration, GCCollectionMode.Forced, true, true);
        GC.WaitForPendingFinalizers();
    }

    // n new System.Object[1] arrays, each made global by Globalize() on the wrapper CreateManagedArray returned. That
    // wrapper was made while the array was a local, so it is not in the cache (checked); it holds the array's reference
    // (keep, for the caller to keep alive) independently of the cached wrappers the tests make and drop.
    // ToManagedObject() caches wrappers only for global objects.
    [MethodImpl(MethodImplOptions.NoInlining)]
    static ulong[] GlobalObjects(TypeDefinition objectT, System.Collections.IDictionary cache, int n, out ManagedObject[] keep) {
        var addrs = new ulong[n];
        keep = new ManagedObject[n];
        for (int i = 0; i < n; i++) {
            var arr = objectT.CreateManagedArray(1);
            Check(arr != null, "CreateManagedArray(System.Object, 1) returned null");
            keep[i] = arr.Globalize();
            addrs[i] = arr.GetAddress();
            Check(!cache.Contains(addrs[i]), $"the wrapper CreateManagedArray returned for 0x{addrs[i]:X} is in the cache");
        }
        return addrs;
    }

    // A cached wrapper for each address (checked in the cache), kept or dropped.
    [MethodImpl(MethodImplOptions.NoInlining)]
    static ManagedObject[] WrapCached(System.Collections.IDictionary cache, ulong[] addrs) {
        var ws = new ManagedObject[addrs.Length];
        for (int i = 0; i < addrs.Length; i++) {
            ws[i] = ManagedObject.ToManagedObject(addrs[i]);
            Check(ws[i] != null, $"ToManagedObject(0x{addrs[i]:X}) returned null");
            Check(ReferenceEquals(CachedTarget(cache, addrs[i]), ws[i]), $"ToManagedObject(0x{addrs[i]:X}) did not cache its wrapper");
        }
        return ws;
    }

    [MethodImpl(MethodImplOptions.NoInlining)]
    static void WrapCachedAndDropAll(System.Collections.IDictionary cache, ulong[] addrs) => WrapCached(cache, addrs);

    // Wrappers a test disposed: Dispose() puts a wrapper into the pool with its finalizer suppressed, so they stay
    // referenced for the rest of the run.
    static readonly List<object> s_disposedWrappers = new();

    [MethodImpl(MethodImplOptions.NoInlining)]
    static object[] MakeTempAddArgs(TypeDefinition vec3, out WeakReference<REFrameworkNET.ValueType> wr) {
        var a = new REFrameworkNET.ValueType(vec3);
        WriteF(Addr(a), 1.0f); WriteF(Addr(a) + 4, 2.0f); WriteF(Addr(a) + 8, 3.0f);
        wr = new WeakReference<REFrameworkNET.ValueType>(a);
        var b = new REFrameworkNET.ValueType(vec3);
        WriteF(Addr(b), 4.0f); WriteF(Addr(b) + 4, 5.0f); WriteF(Addr(b) + 8, 6.0f);
        return new object[] { a, b };
    }

    [MethodImpl(MethodImplOptions.NoInlining)]
    static InvokeRet InvokeAddWithTempArgs(Method add, TypeDefinition vec3, out WeakReference<REFrameworkNET.ValueType> wr) {
        return add.Invoke(null, MakeTempAddArgs(vec3, out wr));
    }

    // A new ValueType allocated after padding that nothing keeps, so a compacting collection has room to move it.
    [MethodImpl(MethodImplOptions.NoInlining)]
    static REFrameworkNET.ValueType PaddedValueType(TypeDefinition t) {
        var pad = new byte[64][];
        for (int i = 0; i < pad.Length; i++) pad[i] = new byte[256];
        GC.KeepAlive(pad);
        return new REFrameworkNET.ValueType(t);
    }

    static string Hex(List<ulong> values) => string.Join(", ", values.ConvertAll(v => "0x" + v.ToString("X")));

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

        // When GC clears a dead cached ManagedObject's WeakReference and a new wrapper is created for the same
        // live native address before the old wrapper's finalizer runs ReturnToPool(), ReturnToPool() must not
        // evict the newer live wrapper from ManagedObject::Cache.
        Test("finalizing an old ManagedObject wrapper does not evict a newer cached wrapper", () => {
            var objectT = Type("System.Object");

            // keep holds the object's reference, so RE Engine keeps it globalized (ref_count >= 1) independently of the
            // cached wrappers below.
            var addr = CreateGlobalizedObject(objectT, out var keep);
            GC.Collect(GC.MaxGeneration, GCCollectionMode.Forced, true, true);
            GC.WaitForPendingFinalizers();

            // Not disposed: if the blocker runs only after this test returned, it must still find both events usable
            // (an ObjectDisposedException on the finalizer thread ends the game).
            var entered = new ManualResetEventSlim(false);
            var release = new ManualResetEventSlim(false);
            ManagedObject w2 = null;
            ManagedObject w3 = null;
            try {
                // Pause the finalizer thread inside FinalizerBlocker so the old cached wrapper w1 stays queued
                // while we re-wrap the same native address into w2.
                QueueFinalizerBlocker(entered, release);
                GC.Collect(GC.MaxGeneration, GCCollectionMode.Forced, true, true);
                Check(entered.Wait(5000), "finalizer thread did not enter blocker within 5 s");

                // Create cached wrapper w1, drop it, and run GC so Cache's WeakReference clears while w1 waits to finalize.
                WrapCachedAndDrop(addr);
                GC.Collect(GC.MaxGeneration, GCCollectionMode.Forced, true, true);

                // Re-wrap the same live address into w2 before w1's ReturnToPool() runs.
                w2 = ManagedObject.ToManagedObject(addr);
                Check(w2 != null, "second ToManagedObject returned null");
            } finally {
                release.Set();
            }

            // Now let w1's ReturnToPool() execute on the finalizer thread.
            GC.WaitForPendingFinalizers();

            w3 = ManagedObject.ToManagedObject(addr);
            bool same = ReferenceEquals(w2, w3);
            GC.KeepAlive(w2);
            GC.KeepAlive(keep);

            Check(same, $"live cached wrapper for 0x{addr:X} was evicted by old wrapper's ReturnToPool()");
            return $"cached wrapper for 0x{addr:X} preserved across old wrapper finalization";
        });

        // Control (passes on master too, #1925 review): with no newer wrapper for its address, a cached wrapper's finalizer
        // still removes its cache entry, for each of 64 addresses, so finalized wrappers leave no entries behind.
        Test("a finalized cached ManagedObject wrapper leaves no entry in the wrapper cache", () => {
            var objectT = Type("System.Object");
            var cache = WrapperCache();
            var addrs = GlobalObjects(objectT, cache, 64, out var keep);
            WrapCachedAndDropAll(cache, addrs);
            CollectAndFinalize();
            var left = EntriesLeft(cache, addrs);
            GC.KeepAlive(keep);
            Check(left.Count == 0, $"{left.Count} of 64 addresses still have a cache entry after their wrappers were finalized: {string.Join(", ", left)}");
            return "64 of 64 entries removed";
        });

        // Controls (pass on master too, #1925 review) for the race the test above creates: in either case no cache entry is
        // left once both wrappers of an address are finalized. 16 addresses whose newer wrapper is still alive when the
        // old one is finalized (it is dropped afterwards), 16 whose newer wrapper is dead too by then.
        Test("finalizing an old and a newer ManagedObject wrapper of one address leaves no entry in the wrapper cache", () => {
            var objectT = Type("System.Object");
            var cache = WrapperCache();
            var addrs = GlobalObjects(objectT, cache, 32, out var keep);
            var live = addrs[..16];
            var dead = addrs[16..];
            CollectAndFinalize();

            // Not disposed: if the blocker runs only after this test, it must still find both events usable.
            var entered = new ManualResetEventSlim(false);
            var release = new ManualResetEventSlim(false);
            ManagedObject[] newer = null;
            try {
                QueueFinalizerBlocker(entered, release);
                GC.Collect(GC.MaxGeneration, GCCollectionMode.Forced, true, true);
                Check(entered.Wait(5000), "finalizer thread did not enter blocker within 5 s");
                WrapCachedAndDropAll(cache, addrs); // the old wrappers
                GC.Collect(GC.MaxGeneration, GCCollectionMode.Forced, true, true);
                newer = WrapCached(cache, live);
                WrapCachedAndDropAll(cache, dead);
                GC.Collect(GC.MaxGeneration, GCCollectionMode.Forced, true, true);
            } finally {
                release.Set();
            }
            GC.WaitForPendingFinalizers();
            var leftDead = EntriesLeft(cache, dead);
            GC.KeepAlive(newer);
            newer = null;
            CollectAndFinalize();
            var leftLive = EntriesLeft(cache, live);
            GC.KeepAlive(keep);
            Check(leftDead.Count == 0, $"{leftDead.Count} of 16 addresses whose old and newer wrappers were both dead still have a cache entry after both were finalized: {string.Join(", ", leftDead)}");
            Check(leftLive.Count == 0, $"{leftLive.Count} of 16 addresses still have a cache entry after their newer wrapper was finalized too: {string.Join(", ", leftLive)}");
            return "no entry left for 32 of 32 addresses";
        });

        // Control (passes on master too, #1925 review): Dispose() of a live cached wrapper runs ReturnToPool() while the
        // cache entry still points to that wrapper, and must remove the entry, or ToManagedObject() would hand out the
        // disposed wrapper, whose address Dispose() cleared.
        Test("Dispose() of a cached ManagedObject wrapper removes its entry from the wrapper cache", () => {
            var objectT = Type("System.Object");
            var cache = WrapperCache();
            var addr = GlobalObjects(objectT, cache, 1, out var keep)[0];
            var w = WrapCached(cache, new[] { addr })[0];
            w.Dispose();
            var entry = cache.Contains(addr);
            var again = ManagedObject.ToManagedObject(addr);
            lock (s_disposedWrappers) { s_disposedWrappers.Add(w); s_disposedWrappers.Add(again); }
            GC.KeepAlive(keep);
            var detail = $"cache entry after Dispose: {entry}; ToManagedObject(0x{addr:X}) after Dispose returned address 0x{again?.GetAddress() ?? 0:X}";
            Check(!entry, "the disposed wrapper's cache entry is still there (" + detail + ")");
            Eq(again?.GetAddress() ?? 0, addr, "address of the wrapper ToManagedObject returns after Dispose (" + detail + ")");
            return detail;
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

        // ValueType.Ptr() / GetAddress() expose a raw pointer to the backing byte[] for native calls and field writes.
        // Without pinning the backing array for the ValueType's lifetime (e.g. on the Pinned Object Heap), a compacting
        // GC relocates m_data and invalidates any address obtained before collection.
        Test("ValueType address stays fixed across compacting GC", () => {
            var vec3 = Type("via.vec3");
            const int count = 32;
            var garbage = new List<byte[]>(count);
            var values = new REFrameworkNET.ValueType[count];
            var before = new ulong[count];

            for (int i = 0; i < count; i++) {
                // Allocate disposable padding before each ValueType so Gen0 compaction has free space to slide into.
                garbage.Add(new byte[256]);
                var v = new REFrameworkNET.ValueType(vec3);
                WriteF(Addr(v), i + 1.5f);
                values[i] = v;
                before[i] = v.GetAddress();
            }

            garbage.Clear();
            garbage = null;
            GC.Collect(GC.MaxGeneration, GCCollectionMode.Forced, true, true);

            int moved = 0;
            string firstMove = null;
            for (int i = 0; i < count; i++) {
                var after = values[i].GetAddress();
                if (after != before[i]) {
                    if (firstMove == null) firstMove = $"[{i}] 0x{before[i]:X} -> 0x{after:X}";
                    moved++;
                }
                Eq(ReadF(Addr(values[i])), i + 1.5f, $"value[{i}].x after GC");
            }
            GC.KeepAlive(values);

            var detail = $"{moved} of {count} ValueTypes moved across compacting GC" +
                         (firstMove != null ? $" (first: {firstMove})" : "");
            Eq(moved, 0, detail);
            return detail;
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
        NumberArgumentTests();

        // ValueType arguments are passed to m_method->invoke() as raw pointers in args2[].
        // Without keeping args alive across m_method->invoke(), Release JIT can treat args as dead
        // after reading args->Length, letting GC collect a temporary ValueType while native code
        // is still reading its buffer.
        Test("ValueType argument stays alive during native Method.Invoke", () => {
            var vec3 = Type("via.vec3");
            var add = Find("via.vec3", "op_Addition(via.vec3, via.vec3)");
            WeakReference<REFrameworkNET.ValueType> tracked = null;
            bool fired = false;
            bool aliveInHook = false;

            add.AddHook(false).AddPre(args => {
                if (t_armed != "vt_arg_lifetime") return PreHookResult.Continue;
                fired = true;
                GC.Collect(GC.MaxGeneration, GCCollectionMode.Forced, true, true);
                GC.WaitForPendingFinalizers();
                GC.Collect(GC.MaxGeneration, GCCollectionMode.Forced, true, true);
                aliveInHook = tracked != null && tracked.TryGetTarget(out REFrameworkNET.ValueType unused);
                // If already collected, skip the original so native code does not read freed memory.
                return aliveInHook ? PreHookResult.Continue : PreHookResult.Skip;
            });

            t_armed = "vt_arg_lifetime";
            InvokeRet r;
            try {
                r = InvokeAddWithTempArgs(add, vec3, out tracked);
            } finally {
                t_armed = null;
            }

            Check(fired, "pre-hook on via.vec3.op_Addition fired");
            Check(aliveInHook, "temporary ValueType argument was collected by GC while Method.Invoke was still running");
            var x = BitConverter.ToSingle(BitConverter.GetBytes(r.DWord), 0);
            Eq(x, 5.0f, "op_Addition result x");
            return "ValueType argument stayed rooted across forced GC inside native invoke";
        });

        // Method.Invoke gives the engine a ValueType argument as the address of the value's data (Ptr()), and the engine
        // reads or writes the value there while the call runs. A garbage collection during the call (forced here from a
        // pre-hook of the called method; an allocation in any C# hook, or another thread's collection while this one is
        // in native code, does the same) must not move that data, or the original reads or writes the place it was moved
        // from. The ValueTypes stay referenced by the test, so these test where the data is, not whether it is alive
        // (the test above). Padding allocated before each ValueType and dropped gives a compacting collection room to
        // slide it. When the data moved, the hook skips the original, so an unfixed build never touches the old place.
        Test("a ValueType argument stays where the engine reads it when a GC runs inside the call", () => {
            var vec3 = Type("via.vec3");
            var add = Find("via.vec3", "op_Addition(via.vec3, via.vec3)");
            var a = PaddedValueType(vec3);
            var b = PaddedValueType(vec3);
            WriteF(Addr(a), 1); WriteF(Addr(a) + 4, 2); WriteF(Addr(a) + 8, 3);
            WriteF(Addr(b), 4); WriteF(Addr(b) + 4, 5); WriteF(Addr(b) + 8, 6);
            ulong aBefore = a.GetAddress(), bBefore = b.GetAddress(), aAfter = 0, bAfter = 0;
            var given = new List<ulong>();
            bool fired = false;
            add.AddHook(false).AddPre(args => {
                if (t_armed != "vt_move_arg") return PreHookResult.Continue;
                fired = true;
                foreach (var v in args) given.Add(v);
                GC.Collect(GC.MaxGeneration, GCCollectionMode.Forced, true, true);
                aAfter = a.GetAddress(); bAfter = b.GetAddress();
                return aAfter == aBefore && bAfter == bBefore ? PreHookResult.Continue : PreHookResult.Skip;
            });
            t_armed = "vt_move_arg";
            InvokeRet r;
            try {
                r = add.Invoke(null, new object[] { a, b });
            } finally {
                t_armed = null;
            }
            var detail = $"a 0x{aBefore:X} -> 0x{aAfter:X}, b 0x{bBefore:X} -> 0x{bAfter:X}; hook args {Hex(given)}";
            Check(fired, "the hook fired for the test's own call");
            Check(given.Contains(aBefore) && given.Contains(bBefore), "the original gets the ValueTypes' own addresses (" + detail + ")");
            Eq(aAfter, aBefore, "a's data address after the GC, the address the original reads (" + detail + ")");
            Eq(bAfter, bBefore, "b's data address after the GC, the address the original reads (" + detail + ")");
            var bytes = MemoryMarshal.AsBytes(MemoryMarshal.CreateSpan(ref r, 1));
            var sum = $"{BitConverter.ToSingle(bytes.Slice(0, 4))} {BitConverter.ToSingle(bytes.Slice(4, 4))} {BitConverter.ToSingle(bytes.Slice(8, 4))}";
            Eq(sum, "5 7 9", "op_Addition((1 2 3), (4 5 6))");
            GC.KeepAlive(a); GC.KeepAlive(b);
            return detail;
        });

        // Int32's TryParse: every game has it (DD2 has no Single.TryParse, MMSF no Double.TryParse).
        Test("an out ValueType stays where the engine writes it when a GC runs inside the call", () => {
            var parse = Find("System.Int32", "TryParse(System.String, System.Int32)");
            var output = PaddedValueType(Type("System.Int32"));
            ulong before = output.GetAddress(), after = 0;
            var given = new List<ulong>();
            bool fired = false;
            parse.AddHook(false).AddPre(args => {
                if (t_armed != "vt_move_out") return PreHookResult.Continue;
                fired = true;
                foreach (var v in args) given.Add(v);
                GC.Collect(GC.MaxGeneration, GCCollectionMode.Forced, true, true);
                after = output.GetAddress();
                return after == before ? PreHookResult.Continue : PreHookResult.Skip;
            });
            t_armed = "vt_move_out";
            bool ok;
            try {
                ok = parse.Invoke(null, new object[] { "-123456789", output }).Byte != 0;
            } finally {
                t_armed = null;
            }
            var detail = $"out 0x{before:X} -> 0x{after:X}; hook args {Hex(given)}";
            Check(fired, "the hook fired for the test's own call");
            Check(given.Contains(before), "the original gets the ValueType's own address (" + detail + ")");
            Eq(after, before, "the out ValueType's data address after the GC, the address the original writes (" + detail + ")");
            Check(ok, "TryParse(\"-123456789\") returned true");
            Eq(Marshal.ReadInt32(Addr(output)), -123456789, "the value TryParse wrote to the out ValueType");
            GC.KeepAlive(output);
            return detail;
        });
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

    // ---------------------------------------------------------------------------------------------------------------
    // .NET numbers through the untyped calls: Method.Invoke, Method.InvokeBoxed and IObject.Call("Name(signature)", ...)
    // (C# dynamic is not used: it finds the method by name only). A parameter that takes a number by value gets the
    // number converted to its own type, as the Lua binding and a C# cast convert it: an integer or an enum for a Single
    // or Double parameter keeps its value (a UInt64 as unsigned), a float or double for an integer or enum parameter is
    // truncated toward 0, an integer of another width is cut to the parameter's width, float and double pass for each
    // other. Each row calls a method that returns what it received (the first of NUMBER_TARGETS the game has; a game
    // with none names what it lacks). Its expected value is what the same method returns through the same spelling for
    // the number already of the parameter's type (the reference call, itself checked against the C# conversion), and a
    // wrong row shows what arrived: "<spelling>: <method> <- <.NET type> <value>: got <x>, expected <y>".
    // ---------------------------------------------------------------------------------------------------------------
    static readonly string[] SPELLINGS = { "Invoke", "InvokeBoxed", "Call" };

    static readonly Dictionary<string, System.Type> HOST_TYPE = new() {
        ["System.Single"] = typeof(float), ["System.Double"] = typeof(double), ["System.Int32"] = typeof(int),
        ["System.Int64"] = typeof(long), ["System.Boolean"] = typeof(bool), ["System.Void"] = typeof(void),
    };

    // A result as the rows compare it: integral as a long, floating as a double, a Boolean or a string as itself.
    static object Normal(object v) => v switch {
        null => null,
        float f => (double)f,
        double d => d,
        bool b => b,
        object o when o.GetType().IsPrimitive => Convert.ToInt64(o),
        _ => v,
    };

    // A Single return comes back in InvokeRet as the double the wrapper returns.
    static object FromRet(InvokeRet r, string ret) => ret switch {
        "System.Single" => (object)(double)(float)r.Double,
        "System.Double" => (object)r.Double,
        "System.Int32" => (object)(long)(int)r.DWord,
        "System.Int64" => (object)(long)r.QWord,
        "System.Boolean" => (object)(r.Byte != 0),
        "System.Void" => null,
        _ => throw new Exception($"the test has no reader for {ret}"),
    };

    // One call of type's method sig (on obj, or static when obj is null) through one spelling; the result as Normal.
    static object Spell(string how, string type, string sig, string ret, ManagedObject obj, object[] args) {
        var m = obj != null ? M(obj, sig) : M(type, sig);
        switch (how) {
            case "Invoke": return FromRet(Call(m, obj, args), ret);
            case "InvokeBoxed": return Normal(m.InvokeBoxed(HOST_TYPE[ret], obj, args));
            case "Call": return Normal(obj != null ? (obj as IObject).Call(sig, args) : T(type).Statics.Call(sig, args));
            default: throw new Exception($"the test has no spelling {how}");
        }
    }

    class Target { public string Name; public Func<string, object, object> Call; }

    // Per parameter type, static methods that return what they received, tried in this order: type, signature, return
    // type and the arguments (the received number goes first; the others are of the parameter's own type).
    static readonly Dictionary<string, (string Type, string Sig, string Ret, object[] Args)[]> NUMBER_TARGETS = new() {
        ["System.Single"] = new[] {
            ("via.math", "clamp(System.Single, System.Single, System.Single)", "System.Single", new object[] { null, -float.MaxValue, float.MaxValue }),
            ("System.Convert", "ToDouble(System.Single)", "System.Double", new object[] { null }),
            ("System.Math", "Max(System.Single, System.Single)", "System.Single", new object[] { null, float.MinValue }) },
        ["System.Double"] = new[] {
            ("via.math", "clamp(System.Double, System.Double, System.Double)", "System.Double", new object[] { null, -1e300, 1e300 }),
            ("System.Convert", "ToDouble(System.Double)", "System.Double", new object[] { null }),
            ("System.Math", "Max(System.Double, System.Double)", "System.Double", new object[] { null, double.MinValue }) },
        ["System.Int32"] = new[] {
            ("System.Convert", "ToInt64(System.Int32)", "System.Int64", new object[] { null }),
            ("via.math", "clamp(System.Int32, System.Int32, System.Int32)", "System.Int32", new object[] { null, int.MinValue, int.MaxValue }),
            ("System.Math", "Max(System.Int32, System.Int32)", "System.Int32", new object[] { null, int.MinValue }) },
        ["System.Int64"] = new[] {
            ("via.math", "clamp(System.Int64, System.Int64, System.Int64)", "System.Int64", new object[] { null, long.MinValue, long.MaxValue }),
            ("System.Math", "Max(System.Int64, System.Int64)", "System.Int64", new object[] { null, long.MinValue }),
            ("System.Convert", "ToInt64(System.Int64)", "System.Int64", new object[] { null }) },
    };

    // The method for a parameter of type tn; null, with what the game lacks in absent, when it has none. The enum
    // parameter is element 1 of a new StringComparison[2], set through the spelling and read back with Method.Invoke.
    static Target NumberTarget(string tn, out string absent) {
        absent = null;
        var tdb = TDB.Get();
        if (tn == "System.StringComparison") {
            if (tdb.FindType("System.StringComparison") == null || tdb.FindType("System.StringComparison[]") == null) {
                absent = "System.StringComparison[]";
                return null;
            }
            return new Target { Name = "StringComparison[].Set(1, x), Get(1)", Call = (how, x) => {
                var a = T("System.StringComparison").CreateManagedArray(2) ?? throw new Exception("CreateManagedArray(StringComparison, 2) returned null");
                Spell(how, null, "Set(System.Int32, System.StringComparison)", "System.Void", a, new object[] { 1, x });
                return (long)(int)Call(M(a, "Get(System.Int32)"), a, 1).DWord;
            } };
        }
        var lacking = new List<string>();
        foreach (var (type, sig, ret, args) in NUMBER_TARGETS[tn]) {
            var td = tdb.FindType(type);
            if (td == null || td.FindMethod(sig) == null) { lacking.Add($"{type}.{sig}"); continue; }
            return new Target { Name = $"{Short(type)}.{sig.Replace("System.", "")}", Call = (how, x) => {
                var a = (object[])args.Clone();
                a[0] = x;
                return Spell(how, type, sig, ret, null, a);
            } };
        }
        absent = string.Join(", ", lacking);
        return null;
    }

    // v (a .NET number or enum) converted as C# converts it to a parameter of type tn: the .NET value of that type, and
    // what a method returning it gives (integral as a long, floating as a double).
    static (object Typed, object Want) AsParameter(object v, string tn) {
        if (v is Enum) v = Convert.ChangeType(v, Enum.GetUnderlyingType(v.GetType()));
        if (tn == "System.Single") {
            var f = v is ulong u ? (float)u : v is float || v is double ? (float)Convert.ToDouble(v) : (float)Convert.ToInt64(v);
            return (f, (double)f);
        }
        if (tn == "System.Double") {
            var d = v is ulong u ? (double)u : Convert.ToDouble(v);
            return (d, d);
        }
        var l = v is float || v is double ? (long)Convert.ToDouble(v) : v is ulong ul ? unchecked((long)ul) : Convert.ToInt64(v);
        var i = unchecked((int)l);
        return tn switch {
            "System.Int32" => (i, (long)i),
            "System.Int64" => (l, l),
            "System.StringComparison" => ((StringComparison)i, (long)i),
            _ => throw new Exception($"the test has no conversion to {tn}"),
        };
    }

    static string Src(object v) => v switch {
        Enum e => $"{e.GetType().Name}.{e} ({Convert.ToInt64(e)})",
        float f => $"float {f:R}f",
        double d => $"double {d:R}",
        byte or short or int or long or uint or ulong => $"{(v is byte ? "byte" : v is short ? "short" : v is int ? "int" : v is long ? "long" : v is uint ? "uint" : "ulong")} {v}",
        _ => $"{v.GetType().Name} {v}",
    };

    // One row per spelling: the .NET number v passed for a parameter of type tn.
    static void AddNumberRows(List<Row> rows, string tn, object v) {
        var target = NumberTarget(tn, out var absent);
        var (typed, want) = AsParameter(v, tn);
        foreach (var how in SPELLINGS) {
            rows.Add(new Row { Name = $"{how}: {target?.Name ?? Short(tn)} <- {Src(v)}", Want = want, Call = () => {
                if (target == null) throw new AbsentException(absent);
                var reference = target.Call(how, typed);
                if (!Same(reference, want)) throw new Exception($"the reference call with {Short(tn)} {Show(typed)} returned {Show(reference)}");
                return target.Call(how, v);
            } });
        }
    }

    // A generated typed proxy (the static method type.name with the delegate's parameter and return types), found in
    // the loaded generated assemblies. A direct reference would stop the whole file compiling in a game without it.
    static D Proxy<D>(string type, string name) where D : Delegate {
        var invoke = typeof(D).GetMethod("Invoke");
        var ps = Array.ConvertAll(invoke.GetParameters(), p => p.ParameterType);
        foreach (var asm in AppDomain.CurrentDomain.GetAssemblies()) {
            System.Type t;
            try { t = asm.GetType(type, false); } catch { continue; }
            var mi = t?.GetMethod(name, BindingFlags.Public | BindingFlags.NonPublic | BindingFlags.Static, null, ps, null);
            if (mi != null && mi.ReturnType == invoke.ReturnType) return (D)Delegate.CreateDelegate(typeof(D), mi);
        }
        throw new AbsentException($"typed proxy {type}.{name}({string.Join(", ", Array.ConvertAll(ps, p => p.Name))})");
    }

    static IntPtr Ptr(ManagedObject o) => (IntPtr)(long)o.GetAddress();

    static void NumberArgumentTests() {
        // The failing test. Every integer type and an enum for a Single and a Double parameter, float and double for an
        // Int32, an Int64 and an enum parameter, each through the three spellings. 0 is the same in both encodings, so
        // its rows pass on a build that passes the number in its own encoding; every other row fails there.
        Test("a .NET number is converted to the parameter's type", () => {
            var rows = new List<Row>();
            var integers = new object[] { (byte)0, (byte)1, (byte)5, (short)0, (short)1, (short)-1, (short)5, 0, 1, -1, 5,
                0L, 1L, -1L, 5L, 10000000000L, 0u, 1u, 5u, 0UL, 1UL, 5UL, 10000000000UL, StringComparison.OrdinalIgnoreCase };
            foreach (var tn in new[] { "System.Single", "System.Double" }) {
                foreach (var v in integers) AddNumberRows(rows, tn, v);
            }
            AddNumberRows(rows, "System.Double", 0x8000000000000801UL);
            var floats = new object[] { 0f, 1f, -1f, 5f, 2.5f, -2.5f, 0.0, 1.0, -1.0, 5.0, 2.5, -2.5 };
            foreach (var tn in new[] { "System.Int32", "System.Int64", "System.StringComparison" }) {
                foreach (var v in floats) AddNumberRows(rows, tn, v);
            }
            AddNumberRows(rows, "System.Int64", 1e10f);
            AddNumberRows(rows, "System.Int64", 1e10);
            return RunRows(rows);
        });

        // Control (passes without the fix): an integer for an integer parameter of another width is cut to that width.
        Test("a .NET integer of another width is cut to the integer parameter's width (control)", () => {
            var rows = new List<Row>();
            foreach (var (tn, v) in new (string, object)[] {
                ("System.Int32", 0x100000005L), ("System.Int32", -7L), ("System.Int32", 0xFFFFFFFFu), ("System.Int32", (byte)255),
                ("System.Int32", 0xFFFFFFFF00000003UL), ("System.Int64", -1), ("System.Int64", (short)-2), ("System.Int64", 0xFFFFFFFFu),
                ("System.Int64", (byte)200), ("System.StringComparison", 0x100000005L), ("System.StringComparison", (byte)5) }) {
                AddNumberRows(rows, tn, v);
            }
            return RunRows(rows);
        });

        // Control (passes without the fix): the invoke wrappers take a double for a Single parameter too.
        Test("a .NET float passes for a Double parameter and a double for a Single one (control)", () => {
            var rows = new List<Row>();
            foreach (var (tn, v) in new (string, object)[] {
                ("System.Double", 1.5f), ("System.Double", -2.5f), ("System.Double", 0.1f), ("System.Double", 1e10f),
                ("System.Single", 0.1), ("System.Single", -2.5), ("System.Single", 1e10), ("System.Single", 5.0) }) {
                AddNumberRows(rows, tn, v);
            }
            return RunRows(rows);
        });

        // Control (passes without the fix): a number of the parameter's own type, through each spelling.
        Test("a .NET number of the parameter's type arrives as itself through Invoke, InvokeBoxed and Call (control)", () => {
            var rows = new List<Row>();
            foreach (var (tn, v) in new (string, object)[] {
                ("System.Int32", -7), ("System.Int32", 5), ("System.Int32", int.MaxValue), ("System.Int32", int.MinValue),
                ("System.Int64", -7L), ("System.Int64", 10000000000L), ("System.Single", -2.5f), ("System.Single", 1e10f),
                ("System.Double", -2.5), ("System.Double", 1e10), ("System.Double", 0.1),
                ("System.StringComparison", StringComparison.OrdinalIgnoreCase) }) {
                AddNumberRows(rows, tn, v);
            }
            return RunRows(rows);
        });

        // Control (passes without the fix): a generated typed proxy has float parameters, so the C# compiler converts an
        // int literal before the call and the proxy passes a float. The delegates below have the proxy's parameter
        // types, so the literals are converted exactly as in a direct call.
        Test("a typed proxy called with int literals for float parameters gets the numbers (control)", () => {
            return RunRows(new List<Row> {
                new Row { Name = "via.math.clamp(2.5f, 0, 1)", Want = 1.0, Call = () =>
                    (double)Proxy<Func<float, float, float, float>>("via.math", "clamp")(2.5f, 0, 1) },
                new Row { Name = "via.math.clamp(5, 0, 10)", Want = 5.0, Call = () =>
                    (double)Proxy<Func<float, float, float, float>>("via.math", "clamp")(5, 0, 10) },
                new Row { Name = "via.math.clamp(-3, -1, 1)", Want = -1.0, Call = () =>
                    (double)Proxy<Func<float, float, float, float>>("via.math", "clamp")(-3, -1, 1) },
                new Row { Name = "_System.Math.Max(-1f, 1)", Want = 1.0, Call = () =>
                    (double)Proxy<Func<float, float, float>>("_System.Math", "Max")(-1f, 1) },
                new Row { Name = "_System.Math.Max(-7, 3)", Want = 3.0, Call = () =>
                    (double)Proxy<Func<float, float, float>>("_System.Math", "Max")(-7, 3) },
            });
        });

        // Control (passes without the fix): an IntPtr is an address. For a System.Object parameter it is the object at
        // that address, through each spelling, not a number to convert.
        Test("an IntPtr passed to a System.Object parameter stays an address (control)", () => {
            var rows = new List<Row>();
            const string OBJ = "System.Object";
            foreach (var how in SPELLINGS) {
                rows.Add(new Row { Name = $"{how}: Object.Equals(IntPtr of box Int32 5, IntPtr of another box Int32 5)", Want = true, Call = () => {
                    var a = Box("System.Int32", 5);
                    var b = Box("System.Int32", 5);
                    var r = Spell(how, OBJ, "Equals(System.Object, System.Object)", "System.Boolean", null, new object[] { Ptr(a), Ptr(b) });
                    GC.KeepAlive(a); GC.KeepAlive(b);
                    return r;
                } });
                rows.Add(new Row { Name = $"{how}: Object.ReferenceEquals(IntPtr of a box, the same IntPtr)", Want = true, Call = () => {
                    var a = Box("System.Int32", 5);
                    var r = Spell(how, OBJ, "ReferenceEquals(System.Object, System.Object)", "System.Boolean", null, new object[] { Ptr(a), Ptr(a) });
                    GC.KeepAlive(a);
                    return r;
                } });
                rows.Add(new Row { Name = $"{how}: Object.ReferenceEquals(IntPtr of a box, IntPtr of another box)", Want = false, Call = () => {
                    var a = Box("System.Int32", 5);
                    var b = Box("System.Int32", 5);
                    var r = Spell(how, OBJ, "ReferenceEquals(System.Object, System.Object)", "System.Boolean", null, new object[] { Ptr(a), Ptr(b) });
                    GC.KeepAlive(a); GC.KeepAlive(b);
                    return r;
                } });
            }
            rows.Add(new Row { Name = "InvokeBoxed: String.Concat(IntPtr of box Int32 -7, IntPtr of box Boolean true)", Want = "-7True", Call = () => {
                var a = Box("System.Int32", -7);
                var b = Box("System.Boolean", true);
                var r = M("System.String", "Concat(System.Object, System.Object)").InvokeBoxed(typeof(string), null, new object[] { Ptr(a), Ptr(b) });
                GC.KeepAlive(a); GC.KeepAlive(b);
                return r;
            } });
            return RunRows(rows);
        });

        // Control (passes without the fix): a Boolean for a Boolean parameter, through each spelling. Each Set row starts
        // from the other value.
        Test("a .NET Boolean passed to a Boolean parameter arrives as itself (control)", () => {
            var rows = new List<Row>();
            foreach (var how in SPELLINGS) {
                foreach (var value in new[] { true, false }) {
                    rows.Add(new Row { Name = $"{how}: Boolean[].Set(1, {value}), Get(1)", Want = value, Call = () => {
                        if (TDB.Get().FindType("System.Boolean[]") == null) throw new AbsentException("System.Boolean[]");
                        var a = T("System.Boolean").CreateManagedArray(2) ?? throw new Exception("CreateManagedArray(Boolean, 2) returned null");
                        Call(M(a, "Set(System.Int32, System.Boolean)"), a, 1, !value);
                        Spell(how, null, "Set(System.Int32, System.Boolean)", "System.Void", a, new object[] { 1, value });
                        return Call(M(a, "Get(System.Int32)"), a, 1).Byte != 0;
                    } });
                }
                rows.Add(new Row { Name = $"{how}: String.Compare(\"abc\", \"ABC\", true)", Want = 0L, Call = () =>
                    Spell(how, "System.String", "Compare(System.String, System.String, System.Boolean)", "System.Int32", null, new object[] { "abc", "ABC", true }) });
                // A culture comparison that doesn't ignore the case: not 0.
                rows.Add(new Row { Name = $"{how}: String.Compare(\"abc\", \"ABC\", false)", Want = "not 0", Call = () => {
                    var r = (long)Spell(how, "System.String", "Compare(System.String, System.String, System.Boolean)", "System.Int32", null, new object[] { "abc", "ABC", false });
                    return r != 0 ? "not 0" : "0";
                } });
            }
            return RunRows(rows);
        });

        // PluginManager.UnloadPlugins teardown ordering (two temp plugins compiled and loaded cleanly via PluginManager):
        // Phase 1 must unsubscribe all callbacks and MethodHooks across every plugin BEFORE Phase 2 calls PluginExitPoint,
        // so PluginA's exit code cannot re-enter hooks belonging to PluginA or PluginB.
        Test("PluginManager.UnloadPlugins unsubscribes hooks before invoking PluginExitPoint", () => {
            var rfAsm = typeof(REFrameworkNET.API).Assembly;
            var pmType = rfAsm.GetType("REFrameworkNET.PluginManager", true);
            var psType = rfAsm.GetType("REFrameworkNET.PluginManager+PluginState", true);
            var deps = (List<Assembly>)pmType.GetField("s_dependencies", BindingFlags.Static | BindingFlags.NonPublic).GetValue(null);
            var statesField = pmType.GetField("s_plugin_states", BindingFlags.Static | BindingFlags.NonPublic);
            var unloadPluginsM = pmType.GetMethod("UnloadPlugins", BindingFlags.Static | BindingFlags.NonPublic);
            Check(deps != null && statesField != null && unloadPluginsM != null, "PluginManager reflection members missing");

            var statesList = (IList)statesField.GetValue(null);
            var savedStates = new List<object>();
            foreach (var item in statesList) savedStates.Add(item);
            var tempFiles = new List<string>();

            var maxM = Find("System.Math", "Max(System.Int32, System.Int32)");
            string HookSource(string cls, string key, string exitBody) => $@"
using System;
using REFrameworkNET;
using REFrameworkNET.Attributes;

public class {cls} {{
    [PluginEntryPoint]
    public static void Entry() {{
        TDB.Get().FindType(""System.Math"").FindMethod(""Max(System.Int32, System.Int32)"").AddHook(false).AddPre(OnMaxPre);
    }}

    static PreHookResult OnMaxPre(Span<ulong> args) {{
        var tid = AppDomain.CurrentDomain.GetData(""rftest_unload_tid"");
        if (tid is int t && t == Environment.CurrentManagedThreadId) {{
            int cur = AppDomain.CurrentDomain.GetData(""{key}"") is int n ? n : 0;
            AppDomain.CurrentDomain.SetData(""{key}"", cur + 1);
        }}
        return PreHookResult.Continue;
    }}

    [PluginExitPoint]
    public static void Exit() {{
        {exitBody}
    }}
}}";
            const string srcA = @"
        AppDomain.CurrentDomain.SetData(""rftest_unload_exitA_ran"", true);
        AppDomain.CurrentDomain.SetData(""rftest_unload_tid"", Environment.CurrentManagedThreadId);
        try {
            var m = TDB.Get().FindType(""System.Math"").FindMethod(""Max(System.Int32, System.Int32)"");
            m.Invoke(null, new object[] { 3, 7 });
        } finally {
            AppDomain.CurrentDomain.SetData(""rftest_unload_tid"", null);
        }
        AppDomain.CurrentDomain.SetData(""rftest_unload_exitA_a"", AppDomain.CurrentDomain.GetData(""rftest_unload_a""));
        AppDomain.CurrentDomain.SetData(""rftest_unload_exitA_b"", AppDomain.CurrentDomain.GetData(""rftest_unload_b""));";

            AppDomain.CurrentDomain.SetData("rftest_unload_a", 0);
            AppDomain.CurrentDomain.SetData("rftest_unload_b", 0);
            AppDomain.CurrentDomain.SetData("rftest_unload_exitA_ran", false);
            AppDomain.CurrentDomain.SetData("rftest_unload_exitA_a", -1);
            AppDomain.CurrentDomain.SetData("rftest_unload_exitA_b", -1);
            AppDomain.CurrentDomain.SetData("rftest_unload_tid", null);

            try {
                var stateA = CompileAndLoadTempPlugin("unload_a", HookSource("RfUnloadPluginA", "rftest_unload_a", srcA), pmType, psType, deps, tempFiles);
                var stateB = CompileAndLoadTempPlugin("unload_b", HookSource("RfUnloadPluginB", "rftest_unload_b", ""), pmType, psType, deps, tempFiles);

                AppDomain.CurrentDomain.SetData("rftest_unload_tid", Environment.CurrentManagedThreadId);
                try {
                    maxM.Invoke(null, new object[] { 3, 7 });
                } finally {
                    AppDomain.CurrentDomain.SetData("rftest_unload_tid", null);
                }
                int aBefore = AppDomain.CurrentDomain.GetData("rftest_unload_a") is int a0 ? a0 : 0;
                int bBefore = AppDomain.CurrentDomain.GetData("rftest_unload_b") is int b0 ? b0 : 0;
                Eq(aBefore, 1, "positive control: PluginA Math.Max hook fired before unload");
                Eq(bBefore, 1, "positive control: PluginB Math.Max hook fired before unload");

                AppDomain.CurrentDomain.SetData("rftest_unload_a", 0);
                AppDomain.CurrentDomain.SetData("rftest_unload_b", 0);

                statesList.Clear();
                statesList.Add(stateA);
                statesList.Add(stateB);
                unloadPluginsM.Invoke(null, null);

                bool exitARan = AppDomain.CurrentDomain.GetData("rftest_unload_exitA_ran") is bool ran && ran;
                int aDuringExit = AppDomain.CurrentDomain.GetData("rftest_unload_exitA_a") is int a1 ? a1 : -1;
                int bDuringExit = AppDomain.CurrentDomain.GetData("rftest_unload_exitA_b") is int b1 ? b1 : -1;
                Check(exitARan, "PluginA PluginExitPoint ran");
                Eq(aDuringExit, 0, "PluginA hook fires during PluginA PluginExitPoint (still subscribed during teardown)");
                Eq(bDuringExit, 0, "PluginB hook fires during PluginA PluginExitPoint (still subscribed during teardown)");
                return $"before=({aBefore},{bBefore}) duringExitA=({aDuringExit},{bDuringExit})";
            } finally {
                statesList.Clear();
                foreach (var item in savedStates) statesList.Add(item);
                foreach (var k in new[] { "rftest_unload_tid", "rftest_unload_a", "rftest_unload_b", "rftest_unload_exitA_ran", "rftest_unload_exitA_a", "rftest_unload_exitA_b" }) {
                    AppDomain.CurrentDomain.SetData(k, null);
                }
                foreach (var f in tempFiles) {
                    try { File.Delete(f); } catch {}
                }
            }
        });

        // Phase 2 must invoke PluginExitPoint across every plugin BEFORE Phase 3 clears shared ManagedObject caches.
        Test("PluginManager.UnloadPlugins keeps ManagedObject caches intact until all PluginExitPoints finish", () => {
            var rfAsm = typeof(REFrameworkNET.API).Assembly;
            var pmType = rfAsm.GetType("REFrameworkNET.PluginManager", true);
            var psType = rfAsm.GetType("REFrameworkNET.PluginManager+PluginState", true);
            var deps = (List<Assembly>)pmType.GetField("s_dependencies", BindingFlags.Static | BindingFlags.NonPublic).GetValue(null);
            var statesField = pmType.GetField("s_plugin_states", BindingFlags.Static | BindingFlags.NonPublic);
            var unloadPluginsM = pmType.GetMethod("UnloadPlugins", BindingFlags.Static | BindingFlags.NonPublic);
            Check(deps != null && statesField != null && unloadPluginsM != null, "PluginManager reflection members missing");

            var statesList = (IList)statesField.GetValue(null);
            var savedStates = new List<object>();
            foreach (var item in statesList) savedStates.Add(item);
            var tempFiles = new List<string>();

            var liveObj = Type("System.Object").CreateManagedArray(1);
            Check(liveObj != null, "CreateManagedArray(System.Object, 1) returned null");
            liveObj.Globalize();
            var liveAddr = liveObj.GetAddress();
            var cachedObj = ManagedObject.ToManagedObject(liveAddr);
            Check(cachedObj != null, "ManagedObject.ToManagedObject after Globalize returned null");
            s_frameObjects.Add(liveObj);   // keep native array and initial wrapper alive across UnloadPlugins GC sweeps
            s_frameObjects.Add(cachedObj); // keep cached WeakReference alive unless CleanupKnownCaches clears it

            Check(object.ReferenceEquals(ManagedObject.ToManagedObject(liveAddr), cachedObj), "positive control: cachedObj cached before UnloadPlugins");

            const string srcCacheA = @"
using REFrameworkNET.Attributes;
public class RfUnloadCachePluginA {
    [PluginEntryPoint] public static void Entry() {}
    [PluginExitPoint] public static void Exit() {}
}";
            const string srcCacheB = @"
using System;
using REFrameworkNET;
using REFrameworkNET.Attributes;
public class RfUnloadCachePluginB {
    [PluginEntryPoint] public static void Entry() {}
    [PluginExitPoint] public static void Exit() {
        AppDomain.CurrentDomain.SetData(""rftest_unload_exitB_ran"", true);
        var addrObj = AppDomain.CurrentDomain.GetData(""rftest_unload_cache_addr"");
        var live = AppDomain.CurrentDomain.GetData(""rftest_unload_cache_obj"");
        var fetched = addrObj is ulong addr ? ManagedObject.ToManagedObject(addr) : null;
        AppDomain.CurrentDomain.SetData(""rftest_unload_exitB_same"", object.ReferenceEquals(fetched, live));
    }
}";

            AppDomain.CurrentDomain.SetData("rftest_unload_cache_addr", liveAddr);
            AppDomain.CurrentDomain.SetData("rftest_unload_cache_obj", cachedObj);
            AppDomain.CurrentDomain.SetData("rftest_unload_exitB_ran", false);
            AppDomain.CurrentDomain.SetData("rftest_unload_exitB_same", false);

            try {
                var stateA = CompileAndLoadTempPlugin("unload_cache_a", srcCacheA, pmType, psType, deps, tempFiles);
                var stateB = CompileAndLoadTempPlugin("unload_cache_b", srcCacheB, pmType, psType, deps, tempFiles);

                statesList.Clear();
                statesList.Add(stateA);
                statesList.Add(stateB);
                unloadPluginsM.Invoke(null, null);

                bool exitBRan = AppDomain.CurrentDomain.GetData("rftest_unload_exitB_ran") is bool ran && ran;
                bool cacheIntact = AppDomain.CurrentDomain.GetData("rftest_unload_exitB_same") is bool same && same;
                Check(exitBRan, "PluginB PluginExitPoint ran");
                Check(cacheIntact, "ManagedObject.ToManagedObject returned cached wrapper in PluginB PluginExitPoint (cache was already cleared by an earlier plugin's Unload)");
                return $"cacheIntactDuringExitB={cacheIntact}";
            } finally {
                statesList.Clear();
                foreach (var item in savedStates) statesList.Add(item);
                foreach (var k in new[] { "rftest_unload_cache_addr", "rftest_unload_cache_obj", "rftest_unload_exitB_ran", "rftest_unload_exitB_same" }) {
                    AppDomain.CurrentDomain.SetData(k, null);
                }
                foreach (var f in tempFiles) {
                    try { File.Delete(f); } catch {}
                }
            }
        });

        // Single-plugin PluginState.Unload must also unsubscribe hooks before calling PluginExitPoint.
        Test("PluginState.Unload unsubscribes hooks before invoking PluginExitPoint", () => {
            var rfAsm = typeof(REFrameworkNET.API).Assembly;
            var pmType = rfAsm.GetType("REFrameworkNET.PluginManager", true);
            var psType = rfAsm.GetType("REFrameworkNET.PluginManager+PluginState", true);
            var deps = (List<Assembly>)pmType.GetField("s_dependencies", BindingFlags.Static | BindingFlags.NonPublic).GetValue(null);
            var unloadM = psType.GetMethod("Unload", BindingFlags.Instance | BindingFlags.NonPublic);
            Check(deps != null && unloadM != null, "PluginState.Unload reflection members missing");

            var tempFiles = new List<string>();
            var maxM = Find("System.Math", "Max(System.Int32, System.Int32)");

            const string srcC = @"
using System;
using REFrameworkNET;
using REFrameworkNET.Attributes;

public class RfUnloadSinglePluginC {
    [PluginEntryPoint]
    public static void Entry() {
        TDB.Get().FindType(""System.Math"").FindMethod(""Max(System.Int32, System.Int32)"").AddHook(false).AddPre(OnMaxPre);
    }

    static PreHookResult OnMaxPre(Span<ulong> args) {
        var tid = AppDomain.CurrentDomain.GetData(""rftest_unload_tid"");
        if (tid is int t && t == Environment.CurrentManagedThreadId) {
            int cur = AppDomain.CurrentDomain.GetData(""rftest_unload_c"") is int n ? n : 0;
            AppDomain.CurrentDomain.SetData(""rftest_unload_c"", cur + 1);
        }
        return PreHookResult.Continue;
    }

    [PluginExitPoint]
    public static void Exit() {
        AppDomain.CurrentDomain.SetData(""rftest_unload_exitC_ran"", true);
        AppDomain.CurrentDomain.SetData(""rftest_unload_tid"", Environment.CurrentManagedThreadId);
        try {
            var m = TDB.Get().FindType(""System.Math"").FindMethod(""Max(System.Int32, System.Int32)"");
            m.Invoke(null, new object[] { 3, 7 });
        } finally {
            AppDomain.CurrentDomain.SetData(""rftest_unload_tid"", null);
        }
        AppDomain.CurrentDomain.SetData(""rftest_unload_exitC_c"", AppDomain.CurrentDomain.GetData(""rftest_unload_c""));
    }
}";

            AppDomain.CurrentDomain.SetData("rftest_unload_c", 0);
            AppDomain.CurrentDomain.SetData("rftest_unload_exitC_ran", false);
            AppDomain.CurrentDomain.SetData("rftest_unload_exitC_c", -1);
            AppDomain.CurrentDomain.SetData("rftest_unload_tid", null);

            try {
                var stateC = CompileAndLoadTempPlugin("unload_c", srcC, pmType, psType, deps, tempFiles);

                AppDomain.CurrentDomain.SetData("rftest_unload_tid", Environment.CurrentManagedThreadId);
                try {
                    maxM.Invoke(null, new object[] { 3, 7 });
                } finally {
                    AppDomain.CurrentDomain.SetData("rftest_unload_tid", null);
                }
                int cBefore = AppDomain.CurrentDomain.GetData("rftest_unload_c") is int c0 ? c0 : 0;
                Eq(cBefore, 1, "positive control: PluginC Math.Max hook fired before Unload");

                AppDomain.CurrentDomain.SetData("rftest_unload_c", 0);
                unloadM.Invoke(stateC, null);

                bool exitCRan = AppDomain.CurrentDomain.GetData("rftest_unload_exitC_ran") is bool ran && ran;
                int cDuringExit = AppDomain.CurrentDomain.GetData("rftest_unload_exitC_c") is int c1 ? c1 : -1;
                Check(exitCRan, "PluginC PluginExitPoint ran");
                Eq(cDuringExit, 0, "PluginC hook fired during PluginState.Unload PluginExitPoint (still subscribed during teardown)");
                return $"before={cBefore} duringExitC={cDuringExit}";
            } finally {
                foreach (var k in new[] { "rftest_unload_tid", "rftest_unload_c", "rftest_unload_exitC_ran", "rftest_unload_exitC_c" }) {
                    AppDomain.CurrentDomain.SetData(k, null);
                }
                foreach (var f in tempFiles) {
                    try { File.Delete(f); } catch {}
                }
            }
        });

        // The callbacks half of the same order: a plugin's [Callback] method must be unsubscribed before PluginExitPoint
        // runs. The exit point raises InitializeLog.Pre itself (TriggerPre, the method the native entry callback calls) and
        // counts only its own handler's calls on its own thread, so a game call of the entry on another thread cannot count.
        Test("PluginManager.UnloadPlugins unsubscribes callbacks before invoking PluginExitPoint", () => {
            var rfAsm = typeof(REFrameworkNET.API).Assembly;
            var pmType = rfAsm.GetType("REFrameworkNET.PluginManager", true);
            var psType = rfAsm.GetType("REFrameworkNET.PluginManager+PluginState", true);
            var deps = (List<Assembly>)pmType.GetField("s_dependencies", BindingFlags.Static | BindingFlags.NonPublic).GetValue(null);
            var statesField = pmType.GetField("s_plugin_states", BindingFlags.Static | BindingFlags.NonPublic);
            var unloadPluginsM = pmType.GetMethod("UnloadPlugins", BindingFlags.Static | BindingFlags.NonPublic);
            var triggerPreM = typeof(InitializeLog).GetMethod("TriggerPre", BindingFlags.Static | BindingFlags.NonPublic);
            Check(deps != null && statesField != null && unloadPluginsM != null && triggerPreM != null, "PluginManager / InitializeLog reflection members missing");

            var statesList = (IList)statesField.GetValue(null);
            var savedStates = new List<object>();
            foreach (var item in statesList) savedStates.Add(item);
            var tempFiles = new List<string>();

            const string srcD = @"
using System;
using System.Reflection;
using REFrameworkNET;
using REFrameworkNET.Attributes;
using REFrameworkNET.Callbacks;

public class RfUnloadCallbackPluginD {
    [PluginEntryPoint]
    public static void Entry() {}

    [Callback(typeof(InitializeLog), CallbackType.Pre)]
    public static void OnInitializeLog() {
        var tid = AppDomain.CurrentDomain.GetData(""rftest_unload_tid"");
        if (tid is int t && t == Environment.CurrentManagedThreadId) {
            int cur = AppDomain.CurrentDomain.GetData(""rftest_unload_d"") is int n ? n : 0;
            AppDomain.CurrentDomain.SetData(""rftest_unload_d"", cur + 1);
        }
    }

    [PluginExitPoint]
    public static void Exit() {
        AppDomain.CurrentDomain.SetData(""rftest_unload_exitD_ran"", true);
        AppDomain.CurrentDomain.SetData(""rftest_unload_tid"", Environment.CurrentManagedThreadId);
        try {
            typeof(InitializeLog).GetMethod(""TriggerPre"", BindingFlags.Static | BindingFlags.NonPublic).Invoke(null, null);
        } finally {
            AppDomain.CurrentDomain.SetData(""rftest_unload_tid"", null);
        }
        AppDomain.CurrentDomain.SetData(""rftest_unload_exitD_d"", AppDomain.CurrentDomain.GetData(""rftest_unload_d""));
    }
}";

            AppDomain.CurrentDomain.SetData("rftest_unload_d", 0);
            AppDomain.CurrentDomain.SetData("rftest_unload_exitD_ran", false);
            AppDomain.CurrentDomain.SetData("rftest_unload_exitD_d", -1);
            AppDomain.CurrentDomain.SetData("rftest_unload_tid", null);

            try {
                var stateD = CompileAndLoadTempPlugin("unload_d", srcD, pmType, psType, deps, tempFiles);

                AppDomain.CurrentDomain.SetData("rftest_unload_tid", Environment.CurrentManagedThreadId);
                try {
                    triggerPreM.Invoke(null, null);
                } finally {
                    AppDomain.CurrentDomain.SetData("rftest_unload_tid", null);
                }
                int dBefore = AppDomain.CurrentDomain.GetData("rftest_unload_d") is int d0 ? d0 : 0;
                Eq(dBefore, 1, "positive control: PluginD InitializeLog callback fired before unload");

                AppDomain.CurrentDomain.SetData("rftest_unload_d", 0);
                statesList.Clear();
                statesList.Add(stateD);
                unloadPluginsM.Invoke(null, null);

                bool exitDRan = AppDomain.CurrentDomain.GetData("rftest_unload_exitD_ran") is bool ran && ran;
                int dDuringExit = AppDomain.CurrentDomain.GetData("rftest_unload_exitD_d") is int d1 ? d1 : -1;
                Check(exitDRan, "PluginD PluginExitPoint ran");
                Eq(dDuringExit, 0, "PluginD InitializeLog callback fired during its PluginExitPoint (still subscribed during teardown)");
                return $"before={dBefore} duringExitD={dDuringExit}";
            } finally {
                statesList.Clear();
                foreach (var item in savedStates) statesList.Add(item);
                foreach (var k in new[] { "rftest_unload_tid", "rftest_unload_d", "rftest_unload_exitD_ran", "rftest_unload_exitD_d" }) {
                    AppDomain.CurrentDomain.SetData(k, null);
                }
                foreach (var f in tempFiles) {
                    try { File.Delete(f); } catch {}
                }
            }
        });
    }
}
