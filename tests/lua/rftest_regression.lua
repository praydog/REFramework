-- rftest regression suite: tests for the Lua bugs fixed in the 2026-11 bug hunt (some bugs have several).
-- Game-agnostic: uses only System.*, via.* types and REFramework APIs. The tests fail on a build without the
-- corresponding fix and pass with it, except six controls ("relative paths still work", "integer address to an out
-- System.Single / System.Double parameter", "a wrapper that calls add_ref() again after release() releases that
-- reference when collected", "REField:get_data(nil) on a non-literal static System.String field reads the String",
-- "REManagedObject read_dword(0xE) on a String reads across the header's end", "an access violation at a new
-- instruction after repeated ones at another still logs its dump") that pass on both. See
-- tests/README.md.
--
-- Needs from the runner (tests/run/Run-RFTests.ps1):
--   reframework/data/rftest_loadlib.dll   any loadable DLL (the runner copies one); without it the package.loadlib
--                                         tests fail.
--   reframework/plugins/rftest_plugin.dll the plugin suite's DLL: it registers rftest_peek (a guarded memory read) and
--                                         rftest_poke (its write); without it the local page test and the struct
--                                         result test fail.
-- Side effect on unfixed builds: the root-relative write tests create \rftest_escape\ at the root of the game's
-- drive; the Windows runner removes it. Tests that would corrupt memory on an unfixed build are not run there, except
-- "require inside a coroutine that is collected afterwards": its failure is the corruption, so it runs after every
-- other test.

local H = require("rftest.harness")
local S = H.suite("regression")

-------------------------------------------------------------------------------------------------------------------
-- Lua file APIs must reject rooted paths ("\foo" has a root directory but no drive, "C:foo" a drive
-- but no root directory; neither is absolute, but both replace the data directory when appended to it).
-------------------------------------------------------------------------------------------------------------------
-- The write tests check the error message: on an unfixed build a write can also fail because the drive root isn't
-- writable (e.g. Z: = / under Proton), which must not count as a rejection.
local function raises_rooted(fn)
    local err = tostring(H.raises(fn))
    H.truthy(err:find("absolute paths", 1, true), "rejected as a rooted path, got: " .. err)
end

S:test("fs.write rejects a root-relative path", function()
    raises_rooted(function() fs.write("\\rftest_escape\\fs.txt", "x") end)
end)

S:test("fs.read rejects a drive-relative path", function()
    raises_rooted(function() fs.read("C:rftest_no_such_file.txt") end)
end)

S:test("fs.read rejects a root-relative path", function()
    raises_rooted(function() fs.read("\\Windows\\win.ini") end)
end)

S:test("io.open rejects a root-relative path", function()
    raises_rooted(function() io.open("\\rftest_escape\\io.txt", "w") end)
end)

-- A root-relative path to a place that IS writable: this script's own data directory, with the drive dropped. An
-- unfixed build appends it, which replaces the data directory, and writes there (true); the fix refuses it (false).
-- A path at the drive root would not do: dump_file also returns false when the write fails.
local function rooted_writable_path(name)
    local source = debug.getinfo(1, "S").source:gsub("^@", "")
    local autorun = source:match("^(.*)[\\/][^\\/]+$")
    local data = autorun:gsub("[\\/]autorun$", "\\data")
    return (data:gsub("^%a:", "")) .. "\\rftest\\scratch\\" .. name
end

S:test("json.dump_file refuses a root-relative path", function()
    local path = rooted_writable_path("rooted.json")
    H.truthy(path:sub(1, 1) == "\\", "test setup: root-relative path " .. path)
    H.eq(json.dump_file(path, { x = 1 }), false, "dump_file('" .. path .. "')")
end)

S:test("json.load_file rejects a root-relative path", function()
    raises_rooted(function() json.load_file("\\rftest_escape\\json.json") end)
end)

S:test("imgui.load_font rejects a root-relative path", function()
    local err = tostring(H.raises(function() imgui.load_font("\\Windows\\Fonts\\arial.ttf", 16) end))
    H.truthy(err:find("must not be absolute", 1, true), "rejected as a rooted path, got: " .. err)
end)

S:test("relative paths still work (fs, io, json)", function()
    fs.write("rftest\\scratch\\fs.txt", "hello")
    H.eq(fs.read("rftest\\scratch\\fs.txt"), "hello", "fs round trip")
    local f = H.truthy(io.open("rftest\\scratch\\io.txt", "w"), "io.open")
    f:write("io"); f:close()
    H.eq(json.dump_file("rftest\\scratch\\j.json", { a = 1 }), true, "dump_file")
    H.eq(json.load_file("rftest\\scratch\\j.json").a, 1, "load_file")
end)

-- rftest_loadlib.dll is copied into reframework/data by the runner (tests/run/Run-RFTests.ps1).
S:test("package.loadlib loads a DLL from reframework/data", function()
    H.eq(package.loadlib("rftest_loadlib.dll", "*"), true, "loadlib('rftest_loadlib.dll', '*')")
end)

S:test("package.loadlib returns nil plus a message for a missing DLL", function()
    local r, msg = package.loadlib("rftest_no_such.dll", "*")
    H.eq(r, nil, "result")
    H.eq(type(msg), "string", "error message type")
end)

-- On master this fails because loadlib never finds a DLL in reframework/data at all. What it guards is the first
-- version of the data-dir fix, which returned loadlib's own arguments when called from a coroutine (results read
-- from the wrong stack); that version is the red run for this test.
S:test("package.loadlib inside a coroutine returns its own results", function()
    local r = coroutine.wrap(function() return package.loadlib("rftest_loadlib.dll", "*") end)()
    H.eq(r, true, "loadlib('rftest_loadlib.dll', '*') in coroutine.wrap")
    local missing, msg = coroutine.wrap(function() return package.loadlib("rftest_no_such.dll", "*") end)()
    H.eq(missing, nil, "missing DLL result in a coroutine")
    H.eq(type(msg), "string", "missing DLL message in a coroutine")
end)

S:test("DLL write check covers names Windows normalizes (trailing dot, trailing space, NUL)", function()
    H.raises(function() io.open("rftest\\scratch\\evil.dll.", "wb") end, "io.open('evil.dll.')")
    H.raises(function() io.open("rftest\\scratch\\evil.dll ", "wb") end, "io.open('evil.dll ')")
    H.raises(function() io.open("rftest\\scratch\\evil.exe. . ", "wb") end, "io.open('evil.exe. . ')")
    H.raises(function() fs.write("rftest\\scratch\\evil.dll\0.txt", "x") end, "fs.write('evil.dll\\0.txt')")
    H.no_raise(function() fs.write("rftest\\scratch\\dll.notes.txt", "x") end, "fs.write('dll.notes.txt')")
end)

-- "snbypass.dllx" passes the write check. Where the volume generates 8.3 names (the default on a system drive),
-- Windows also gives it the short name SNBYPA~1.DLL, which loadlib and require's C searcher would load as a DLL.
S:test("loadlib and require refuse a file reached by an 8.3 short name ending in .DLL", function()
    local f = H.truthy(io.open("rftest\\scratch\\snbypass.dllx", "wb"), "io.open('snbypass.dllx')")
    f:write("{}")
    f:close()

    -- json.load_file reads any name, so it finds the file under its short name only if the volume made one. It
    -- returns nil for a missing file; an error here is a failure, not an absent short name.
    local t = json.load_file("rftest\\scratch\\SNBYPA~1.DLL")
    if t == nil then H.skip("this volume has no 8.3 short names") end
    H.eq(type(t), "table", "the short name read back the JSON written under the long name")

    local err = tostring(H.raises(function() package.loadlib("rftest\\scratch\\SNBYPA~1.DLL", "*") end, "loadlib"))
    H.truthy(err:find("only DLLs", 1, true), "loadlib refused it as not a DLL, got: " .. err)

    local loaded, rerr = pcall(require, "reframework.data.rftest.scratch.SNBYPA~1")
    H.eq(loaded, false, "require succeeded")
    H.truthy(tostring(rerr):find("is not a DLL", 1, true), "require refused it as not a DLL, got: " .. tostring(rerr))
end)

-- require inside a coroutine. The require wrapper built the C searcher wrappers it puts into package.searchers (3 and
-- 4) from the calling thread's lua_State, and they outlive the call: the next require replaces package.searchers, and
-- when the old table is collected each wrapper releases its reference through that lua_State. Once the coroutine had
-- been collected that was freed memory: luaL_unref on a freed lua_State, an access violation in lua_rawgeti as soon as
-- the block had been reused (RE2 and DMC5, in the first frame of a probe doing the steps below 25 times per frame;
-- under cdb after 31 and 33 coroutines). Nothing a script can read shows the freed state (require returns the module
-- inside the coroutine on every build), so the failure is what the writes through it do. Depending on what reused the
-- block that is the access violation (RE2, DMC5, SF6, MH Rise with the regression and plugin suites installed) or,
-- with the api suite installed too, the C-call count of the thread running the test growing by 5 per iteration until
-- require raises "C stack overflow" (iteration 50 in the same four games); with every coroutine kept alive neither
-- happens. Each iteration creates the timing: require of an already loaded module (no file is searched) in a fresh
-- coroutine, a full collection that frees the coroutine, strings of the sizes of the freed blocks that reuse them,
-- require on the main thread (the old searchers table becomes garbage) and a full collection that finalizes its
-- wrappers. Runs last, after every other last test, recorded as FAIL before it starts. The module is put into
-- package.loaded for the test and taken out again.
local REQUIRE_CO_TEST = "require inside a coroutine that is collected afterwards"
do
    local MODULE, ITERATIONS, PER_FRAME = "rftest_require_in_coroutine", 300, 25
    local st = nil
    -- Long strings (never interned) of the sizes a freed thread leaves: its lua_State (~0xd0 bytes) and its first
    -- stack (45 TValues, 720 bytes). 0xFF bytes, so a lua_State read from a reused block holds garbage pointers.
    local function churn(i)
        local keep = {}
        for n = 0, 63 do keep[#keep + 1] = string.rep("\255", 150 + n) .. i end
        for n = 0, 15 do keep[#keep + 1] = string.rep("\255", 680 + n * 8) .. i end
        return keep
    end
    -- In a separate function, so no stack slot keeps the coroutine reachable.
    local function require_in_coroutine(weak)
        local co = coroutine.create(function() return require(MODULE) end)
        weak[co] = true
        return coroutine.resume(co)
    end
    local function iteration()
        st.i = st.i + 1
        local weak = setmetatable({}, { __mode = "k" })
        local ok, r = require_in_coroutine(weak)
        if not (ok and rawequal(r, st.module)) then st.wrong[#st.wrong + 1] = string.format("%d: %s %s", st.i, tostring(ok), tostring(r)) end
        collectgarbage("collect")
        if next(weak) == nil then st.collected = st.collected + 1 end
        local keep = churn(st.i)
        if not rawequal(require(MODULE), st.module) then st.wrong[#st.wrong + 1] = string.format("%d: main thread", st.i) end
        keep = nil
        collectgarbage("collect")
    end
    S:last_frame_test(REQUIRE_CO_TEST, function(frame)
        -- An unfixed build can crash here: wait until no other last test is still pending.
        for _, r in ipairs(S.results) do
            if r.name ~= REQUIRE_CO_TEST and tostring(r.detail):sub(1, 8) == "pending:" then return false end
        end
        if st == nil then
            st = { i = 0, collected = 0, wrong = {}, module = { name = MODULE }, before = package.loaded[MODULE], first = frame }
            package.loaded[MODULE] = st.module
        end
        local ok, err = pcall(function()
            for _ = 1, PER_FRAME do
                if st.i >= ITERATIONS then break end
                iteration()
            end
        end)
        if not ok or st.i >= ITERATIONS then package.loaded[MODULE] = st.before end
        if not ok then error(string.format("iteration %d of %d: %s", st.i, ITERATIONS, tostring(err)), 0) end
        if st.i < ITERATIONS then return false end
        H.eq(#st.wrong, 0, "require returned another value than the loaded module (" .. table.concat(st.wrong, ", ") .. ")")
        H.eq(st.collected, ITERATIONS, "coroutines collected by the full collection after their require")
        return string.format("%d coroutines, each collected right after its require, in %d frames", ITERATIONS, frame - st.first + 1)
    end)
end

-------------------------------------------------------------------------------------------------------------------
-- ValueType field writes and bounds.
-------------------------------------------------------------------------------------------------------------------
S:test("set_field with a ValueType writes only the field (via.vec3.x)", function()
    local vec3 = H.truthy(sdk.find_type_definition("via.vec3"), "via.vec3")
    local single = sdk.find_type_definition("System.Single")
    local fx = H.truthy(vec3:get_field("x"), "via.vec3.x")
    local off = fx:get_offset_from_fieldptr()
    local size = vec3:get_size()
    local container = ValueType.new(vec3)
    for i = 0, size - 1 do container:write_byte(i, 0xAA) end
    local src = ValueType.new(single)
    for i = 0, single:get_valuetype_size() - 1 do src:write_byte(i, 0x11) end
    container:set_field("x", src)
    local clobbered = 0
    for i = 0, size - 1 do
        local b = container:read_byte(i)
        if i >= off and i < off + 4 then H.eq(b, 0x11, "field byte " .. i)
        elseif b ~= 0xAA then clobbered = clobbered + 1 end
    end
    H.eq(clobbered, 0, "bytes changed outside the field")
end)

S:test("set_field on a System.Char field stores the value", function()
    local td = sdk.find_type_definition("System.Char")
    local field
    for _, f in ipairs(td:get_fields()) do if not f:is_static() then field = f break end end
    if field == nil then H.skip("System.Char has no instance field in this game") end
    local vt = ValueType.new(td)
    local off = field:get_offset_from_fieldptr()
    vt:write_short(off, 0x41)
    vt:set_field(field:get_name(), 0x42)
    H.eq(vt:read_short(off), 0x42, "char after set_field")
end)

S:test("ValueType read_* rejects reads that run past the buffer", function()
    local td = sdk.find_type_definition("System.Int32")
    local vt = ValueType.new(td)
    local size = td:get_size()
    vt:write_dword(size - 4, 0x11223344)
    H.eq(vt:read_dword(size - 4), 0x11223344, "in-bounds dword")
    H.eq(vt:read_qword(size - 4), 0, "qword crossing the end")
    H.eq(vt:read_byte(size), 0, "byte at size")
end)

-------------------------------------------------------------------------------------------------------------------
-- A method called on a ValueType gets the value as `this` however the call is spelled: vt:call("M", ...), vt:M(...)
-- (that is vt.M(vt, ...): ValueType's __index returns the method), method:call(vt, ...) and sdk.call_native_func(vt,
-- type, "M", ...). Only vt:call worked `this` out; the other three passed the ValueType's data as it is. From TDB 74 on
-- invoke() skips what it takes for a boxed object's 0x10-byte header, so those three read and wrote 0x10 bytes past
-- the value (Onimusha 2, MMSF, PRAGMATA: the value at +0x10 in every informative case), and on every TDB a method a
-- reference type declares (System.Enum ToString/GetHashCode, System.Object.GetType) raised "Invoke threw an exception"
-- (DMC5, RE2, SF6, Onimusha 2, MMSF, PRAGMATA). Each call gets a new ValueType with the value in its first bytes and
-- another value at +0x10, inside its buffer (get_size() is 0x10 + the value's size), so a read there is recognisable.
-- The setter case is a via.mat4 (64 bytes): written 0x10 further, m0's values land in m1, inside the value. Cases whose
-- type or method the game lacks are named in the PASS detail.
-------------------------------------------------------------------------------------------------------------------
do
    local SPELLINGS = {
        { "vt:call", function(vt, td, sig, ...) return vt:call(sig, ...) end },
        { "vt:M", function(vt, td, sig, ...) return vt[sig](vt, ...) end },
        { "method:call", function(vt, td, sig, ...) return td:get_method(sig):call(vt, ...) end },
        { "sdk.call_native_func", function(vt, td, sig, ...) return sdk.call_native_func(vt, td, sig, ...) end },
    }
    local function mat4_rows(_, vt)
        local f = {}
        for k = 0, 7 do f[#f + 1] = string.format("%g", vt:read_float(4 * k)) end
        return string.format("m0 (%s), m1 (%s)", table.concat(f, ", ", 1, 4), table.concat(f, ", ", 5, 8))
    end
    -- { type, method, args, fill(vt, size), result(r, vt) (default tostring(r)), expected text }. The values at +0x10
    -- are what a read there returns: Guid a3a2a1a0-a5a4-a7a6-a8a9-aaabacadaeaf, ticks of 2001-01-01, CompareTo 1.
    local CASES = {
        { "System.Guid", "ToString()", {}, function(vt, size)
            for i = 0, size - 1 do vt:write_byte(i, i < 16 and i or (0xA0 + i - 16) & 0xFF) end
        end, nil, "03020100-0504-0706-0809-0a0b0c0d0e0f" },
        { "System.DateTime", "get_Ticks()", {}, function(vt)
            vt:write_qword(0, 637134336000000000); vt:write_qword(16, 631139040000000000)
        end, nil, "637134336000000000" },
        { "System.Int32", "CompareTo(System.Int32)", { 1234567 }, function(vt)
            vt:write_dword(0, 1234567); vt:write_dword(16, 7654321)
        end, nil, "0" },
        { "System.DayOfWeek", "ToString()", {}, function(vt) vt:write_dword(0, 1) end, nil, "Monday" },
        { "System.DayOfWeek", "GetHashCode()", {}, function(vt) vt:write_dword(0, 1) end, nil, "1" },
        { "System.Int32", "GetType()", {}, function(vt) vt:write_dword(0, 1234567) end,
            function(r) return r:call("get_FullName()") end, "System.Int32" },
        { "via.mat4", "set_m0(via.vec4)", { Vector4f.new(7, 8, 9, 10) }, function(vt, size)
            for k = 0, size // 4 - 1 do vt:write_float(4 * k, k + 0.25) end
        end, mat4_rows, "m0 (7, 8, 9, 10), m1 (4.25, 5.25, 6.25, 7.25)" },
    }

    S:frame_test("a method called on a ValueType gets the value as `this` in every call spelling", function()
        local wrong, absent, cells = {}, {}, 0
        for _, c in ipairs(CASES) do
            local tn, sig, args, fill, result, expected = c[1], c[2], c[3], c[4], c[5] or tostring, c[6]
            local td = sdk.find_type_definition(tn)
            if td == nil or td:get_method(sig) == nil then
                absent[#absent + 1] = tn .. "." .. sig
            else
                for _, sp in ipairs(SPELLINGS) do
                    local vt = ValueType.new(td)
                    fill(vt, td:get_size())
                    local ok, r = pcall(sp[2], vt, td, sig, table.unpack(args))
                    local got
                    if ok then
                        local ok2, g = pcall(result, r, vt)
                        got = ok2 and tostring(g) or ("result unreadable: " .. tostring(g))
                    else
                        got = "raised: " .. tostring(r):sub(1, 120)
                    end
                    if got ~= expected then
                        wrong[#wrong + 1] = string.format("%s %s.%s: %s, expected %s", sp[1], tn, sig, got, expected)
                    end
                    cells = cells + 1
                end
            end
        end
        if cells == 0 then H.skip("none of the cases is in this game: " .. table.concat(absent, ", ")) end
        H.truthy(#wrong == 0, table.concat(wrong, "; "))
        return string.format("%d calls%s", cells, #absent > 0 and ("; not in this game: " .. table.concat(absent, ", ")) or "")
    end)
end

-- REManagedObject read_*/write_* must reject a value that starts inside the object and ends past it. A new System.Byte
-- array is the object: is_valid_offset bounds an array by its data offset + length (one dimension), so its last element
-- is its last valid byte. Unfixed, a read starting there returns that byte plus memory past the object; fixed, 0. The
-- reads run first (unfixed, read_short runs 1 byte past and fails the test), the out-of-range writes only once they
-- are rejected.
S:test("REManagedObject read_*/write_* reject values that run past the object", function()
    local N = 13
    local arr = H.truthy(sdk.create_managed_array("System.Byte", N), "create_managed_array")
    arr[0] = sdk.create_byte(0x5A)
    arr[N - 1] = sdk.create_byte(0xA5)
    -- Find the data offset with single-byte reads (never past the object, fixed or not): 0x5A, N - 2 zeros, 0xA5.
    local data
    for o = 0, 0x100 - N do
        if arr:read_byte(o) == 0x5A and arr:read_byte(o + N - 1) == 0xA5 then
            local zeros = true
            for i = 1, N - 2 do if arr:read_byte(o + i) ~= 0 then zeros = false break end end
            if zeros then data = o break end
        end
    end
    H.truthy(data, "array data found by read_byte")
    H.eq(arr:read_dword(data - 4), N, "element count right before the data")
    H.truthy(arr:read_dword(data - 8) <= 1, "one-dimensional array (the bound is data offset + length)")
    local last = data + N - 1
    -- In range on either build.
    H.eq(arr:read_byte(data), 0x5A, "byte at the first element")
    H.eq(arr:read_dword(data), 0x5A, "dword at the first element")
    H.eq(arr:read_byte(last), 0xA5, "byte at the last element")
    H.eq(arr:read_dword(last - 3), 0xA5000000, "last full dword")
    H.eq(arr:read_qword(last - 7), 0xA5 << 56, "last full qword")
    -- Crossing the end.
    H.eq(arr:read_short(last), 0, "short starting at the last byte")
    H.eq(arr:read_dword(last), 0, "dword starting at the last byte")
    H.eq(arr:read_qword(last), 0, "qword starting at the last byte")
    H.eq(arr:read_qword(last - 3), 0, "qword starting 4 bytes before the end")
    arr:write_dword(last, 0x11111111)
    arr:write_qword(last - 3, 0x2222222222222222)
    H.eq(arr:read_dword(last - 3), 0xA5000000, "last dword after the rejected writes")
    arr:write_dword(last - 3, 0x01020304)
    H.eq(arr:read_dword(last - 3), 0x01020304, "in-range dword write")
    arr:write_qword(last - 7, 0x0102030405060708)
    H.eq(arr:read_qword(last - 7), 0x0102030405060708, "in-range qword write")
end)

-- arr[i] = <ValueType> must store the value. DMC5's (TDB 67) array types declare only Set/Get, so the "set_Item" the
-- binding looks up first is the parent's System.Array.set_Item(Int32, Object). That one takes an object: the engine
-- read the value's bytes as one and faulted ("Invoke threw an exception"), and the element stayed 0. The other games'
-- array types declare their own set_Item(Int32, T), so this passes there on any build.
S:test("array[i] = ValueType stores the value (System.Guid)", function()
    local arr = H.truthy(sdk.create_managed_array("System.Guid", 3), "create_managed_array")
    local v = ValueType.new(sdk.find_type_definition("System.Guid"))
    v:write_qword(0, 0x1122334455667788)
    v:write_qword(8, 0x0102030405060708)
    arr[1] = v
    -- Reading an element gives a boxed copy: its data follows the 0x10-byte object header.
    local e = H.truthy(arr[1], "arr[1]")
    H.eq(e:read_qword(0x10), 0x1122334455667788, "element 1, bytes 0-7")
    H.eq(e:read_qword(0x18), 0x0102030405060708, "element 1, bytes 8-15")
end)

-- arr[i] = value must check the index and the kind of value. The checks sit on the array's Set. Arrays with a set_Item
-- of their own (every game but DMC5, DD2 and PRAGMATA) never got there: a string stored its managed string's pointer
-- bits in a value element, and a fractional index wrote the element below it. The number into a reference element
-- comes last: unchecked, it would leave a bogus pointer in the array, and an unfixed build fails before it.
S:test("array[i] = value checks the index and the kind of value", function()
    local arr = H.truthy(sdk.create_managed_array("System.Int32", 3), "create_managed_array")
    arr[1] = 0x11223344
    -- Reading an element gives a boxed copy: its data follows the 0x10-byte object header.
    H.eq(arr[1]:read_dword(0x10), 0x11223344, "element 1 after a number")

    local err = tostring(H.raises(function() arr[1] = "text" end, "a string into a System.Int32 element"))
    H.truthy(err:find("Cannot assign a string", 1, true), "rejected as a string, got: " .. err)
    H.eq(arr[1]:read_dword(0x10), 0x11223344, "element 1 after the rejected string")

    err = tostring(H.raises(function() arr[1.5] = 7 end, "index 1.5"))
    H.truthy(err:find("Array index must be an integer", 1, true), "rejected as a fractional index, got: " .. err)
    H.eq(arr[1]:read_dword(0x10), 0x11223344, "element 1 after the rejected index")

    local strings = H.truthy(sdk.create_managed_array("System.String", 2), "create_managed_array(System.String)")
    err = tostring(H.raises(function() strings[0] = 5 end, "a number into a System.String element"))
    H.truthy(err:find("Cannot assign a number", 1, true), "rejected as a number, got: " .. err)
end)

-- arr[0] = "text" on a two-dimensional System.String array. Its Set is Set(Int32, Int32, String), which arr[i] = v
-- can't call; up to TDB 71 the array inherits System.Array.set_Item(Int32, Object), and master stored the string
-- through it (in the element [0,0]). The Set checks above left such an array no setter at all: "Attempted to new_index
-- invalid REManagedObject field". The type database can't create a multi-dimensional array (its System.Array has only
-- CreateInstance(Type, Int32)), so the test clones one the game holds in a static field and writes only into the
-- clone. The fields below are the System.String[,] instances a search of every type's fields found (SF6, MH Rise; the
-- other games have none, or no such type). Where System.Array has no set_Item (TDB 73 and later), no build stores a
-- value through arr[i] = v in such an array, and the test skips.
local STRING_2D_FIELDS = {
    { "app.UIPartsContactPanelBase", "mArrPlayStateName" },        -- SF6
    { "snow.eventcut.UniqueEventManager", "OtomoClipNodeMatrix" }, -- MH Rise
}
S:frame_test("a string written into a two-dimensional string array is stored", function(frame)
    local array_t = H.truthy(sdk.find_type_definition("System.Array"), "System.Array")
    if array_t:get_method("set_Item") == nil then
        H.skip("System.Array.set_Item(Int32, Object) is not in this game: no build stores arr[i] = v in a multi-dimensional array")
    end
    local looked, field, src = {}, nil, nil
    for _, c in ipairs(STRING_2D_FIELDS) do
        looked[#looked + 1] = c[1] .. "." .. c[2]
        local t = sdk.find_type_definition(c[1])
        local f = t and t:get_field(c[2])
        if f ~= nil and f:is_static() then field = looked[#looked]; src = f:get_data(nil); break end
    end
    if field == nil then H.skip("no System.String[,] instance known in this game (looked for the static fields " .. table.concat(looked, ", ") .. ")") end
    -- The game fills the field itself; wait for it (the suite's frame budget bounds the wait).
    if src == nil then return false end
    H.eq(H.type_name(src), "System.String[,]", field)
    local clone_m = H.truthy(src:get_type_definition():get_method("Clone"), "System.String[,] Clone()")
    local clone = H.truthy(clone_m:call(src), field .. ":Clone()")
    H.ne(clone:get_address(), src:get_address(), "Clone() returned a new array")
    local original = src:call("Get", 0, 0)
    H.eq(clone:call("Get", 0, 0), original, "the clone's [0,0] before the write")
    H.ne(original, "rftest-2d", "the game's [0,0]")
    H.no_raise(function() clone[0] = "rftest-2d" end, "clone[0] = 'rftest-2d'")
    H.eq(clone:call("Get", 0, 0), "rftest-2d", "the clone's [0,0] after clone[0] = 'rftest-2d'")
    H.eq(src:call("Get", 0, 0), original, "the game's " .. field .. " [0,0] after the write into its clone")
    return string.format("%s (cloned, frame %d): [0,0] %s -> rftest-2d", field, frame, tostring(original))
end)

-- A String's real size is 0x14 + 2 * (length + 1): the 0x10-byte header, the length dword at 0x10, then the UTF-16
-- characters from 0x14 and a terminator. is_valid_offset bounded every object but an array by its type's size, and
-- the String type's size S is one fixed number per game: 0x10 (the header alone) in some games, 0x18 in others.
-- With S = 0x10 every read at 0x10 or later returned 0, the length included. With S = 0x18 reads past 0x18 returned
-- 0, while reads starting below 0x18 on a 1- or 2-character String (0x18 / 0x1A bytes) ran past its end. The first
-- version of the whole-value rule also rejected in-object reads that cross S. Strings are now bounded by their own
-- size. The layout is checked with get_object_size(), which reads the length at 0x10 itself, before anything relies
-- on it. Reads inside the object run first, the writes past its end only once the reads past it returned 0.
do
    local function new_string(text)
        local str = H.truthy(sdk.create_managed_string(text), "create_managed_string(\"" .. text .. "\")")
        H.eq(str:get_object_size(), 0x14 + 2 * (#text + 1), "get_object_size() of \"" .. text .. "\"")
        return str
    end

    -- Control: passes without the fix too. Guards the fix against its first version, which rejected this read where
    -- S = 0x10 (it lies inside S = 0x18 everywhere else, so only those games can show that).
    S:test("REManagedObject read_dword(0xE) on a String reads across the header's end (control)", function()
        local str = new_string("0123456789")
        H.eq(str:read_dword(0xE) >> 16, 10, "upper half of the dword at 0xE (the length's low half)")
    end)

    S:test("REManagedObject read_*/write_* on a String are bounded by the String's own size", function()
        local text = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz-_"
        local n = #text
        local function ch(i) return text:byte(i + 1) end -- character i, 0-based
        local last = 0x14 + 2 * (n - 1) -- offset of the last character
        local str = new_string(text)
        -- Inside the object.
        H.eq(str:read_dword(0x10), n, "length at 0x10")
        H.eq(str:read_short(0x14), ch(0), "first character")
        H.eq(str:read_qword(0x10), n | (ch(0) << 32) | (ch(1) << 48), "qword at 0x10 (length, first two characters)")
        H.eq(str:read_dword(0x16), ch(1) | (ch(2) << 16), "dword at 0x16 (characters 1 and 2)")
        H.eq(str:read_short(last), ch(n - 1), "last character")
        H.eq(str:read_short(last + 2), 0, "terminator")
        H.eq(str:read_dword(last), ch(n - 1), "dword ending at the object's end")
        H.eq(str:read_qword(last - 4), ch(n - 3) | (ch(n - 2) << 16) | (ch(n - 1) << 32), "qword ending at the object's end")
        -- Past the end.
        H.eq(str:read_qword(last), 0, "qword starting at the last character")
        H.eq(str:read_dword(last + 2), 0, "dword starting at the terminator")
        str:write_qword(last, 0x0041004100410041)
        str:write_dword(last + 2, 0x00410041)
        H.eq(str:read_dword(last), ch(n - 1), "last character and terminator after the rejected writes")
        -- In range.
        str:write_short(0x14 + 2 * 10, string.byte("!"))
        H.eq(str:read_short(0x14 + 2 * 10), string.byte("!"), "in-range write to character 10")
        H.eq(str:call("ToString"), text:sub(1, 10) .. "!" .. text:sub(12), "the String's text after the write")
    end)

    -- 1- and 2-character Strings end at 0x18 / 0x1A, at or just past S = 0x18: there the reads past their end are
    -- what the type-size bound let through. With S = 0x10 the in-object reads are the ones that fail without the fix.
    S:test("REManagedObject read_*/write_* on a short String stop at the String's end", function()
        for _, text in ipairs({ "A", "BC" }) do
            local str = new_string(text)
            local size = 0x14 + 2 * (#text + 1)
            local last_char = text:byte(-1)
            local label = "\"" .. text .. "\": "
            -- Inside the object.
            H.eq(str:read_short(0x14), text:byte(1), label .. "first character")
            H.eq(str:read_dword(size - 4), last_char, label .. "dword ending at the object's end")
            -- Past the end.
            H.eq(str:read_qword(0x14), 0, label .. "qword at 0x14")
            H.eq(str:read_qword(size - 4), 0, label .. "qword starting at the last character")
            H.eq(str:read_dword(size - 2), 0, label .. "dword starting at the terminator")
            str:write_qword(size - 4, 0x0041004100410041)
            str:write_dword(size - 2, 0x00410041)
            H.eq(str:read_dword(size - 4), last_char, label .. "last character and terminator after the rejected writes")
        end
    end)
end

-------------------------------------------------------------------------------------------------------------------
-- Static String fields read through REField:get_data(nil). A literal (const) field has no storage: its data is the
-- constant's text in the type database's string table, which the String read used as a pointer to a managed String,
-- so every such read raised "caught (...) exception". No System.* literal String field is in every game; of the two
-- below, each game has one or both (System.Exception.InnerExceptionPrefix is in 11 of the 20 games, the LinkedList
-- one in 13). Every one the game has is checked; the pass detail names them.
-------------------------------------------------------------------------------------------------------------------
S:frame_test("REField:get_data(nil) on a literal System.String field returns the constant's text", function()
    local candidates = {
        { "System.Exception", "InnerExceptionPrefix", " ---> " },
        { "System.Collections.Generic.LinkedList`1<!0>", "VersionName", "Version" },
    }
    local found = {}
    for _, c in ipairs(candidates) do
        local t = sdk.find_type_definition(c[1])
        local f = t and t:get_field(c[2])
        if f ~= nil then
            local name = c[1] .. "." .. c[2]
            H.eq(f:get_type():get_full_name(), "System.String", name .. " type")
            H.eq(f:is_literal(), true, name .. " is_literal()")
            H.eq(f:get_data(nil), c[3], name .. " get_data(nil)")
            found[#found + 1] = name
        end
    end
    H.truthy(#found > 0, "System.Exception.InnerExceptionPrefix or System.Collections.Generic.LinkedList`1<!0>.VersionName "
        .. "in this game")
    return "checked " .. table.concat(found, ", ")
end)

-- Control: passes without the fix too. A static String field that isn't a literal holds a managed String.
S:test("REField:get_data(nil) on a non-literal static System.String field reads the String (control)", function()
    local f = H.truthy(sdk.find_type_definition("System.String"):get_field("Empty"), "System.String.Empty")
    H.eq(f:is_static(), true, "is_static()")
    H.eq(f:is_literal(), false, "is_literal()")
    H.eq(f:get_data(nil), "", "get_data(nil)")
end)

-------------------------------------------------------------------------------------------------------------------
-- release() right after add_ref() on a new object. A new small object (an array here) lives in one of the engine's
-- per-thread pages: 16-byte slots, bump-allocated behind a 0x40-byte page header, with the slot number k in byte 0xE
-- of the object's header, so the page starts at object - 16k. A page the thread started since the engine's last
-- local cleanup is itself local (negative count). add_ref() on an object in it makes the page global with one
-- reference, the object's. Releasing the object's last reference destroys it and releases that page reference, so
-- the page was freed while the thread still allocated from it and listed it, with other local objects in it. Game
-- code never gets there: a last release inside the engine's update scopes waits until after the cleanup. A script's
-- release() runs outside them, so the engine freed the page at once: a probe doing add_ref() then release() on new
-- arrays crashed RE2 in 10 of 36 runs, frames later in unrelated engine code (0 of 10 with add_ref() alone).
-- The test add_ref()s a second array in the same page and keeps it until the end, so on an unfixed build the page
-- survives and the failure is recorded instead of crashing: right after release() the page must still hold both
-- references. From frame 3 on (REFramework hands its delayed release to the engine at the second frame boundary) the
-- test polls the released array's engine count until it reads 0: the release is delayed, not lost. It passes with
-- the frame that happened in the result's detail, so each game's latency shows in the results, and fails if it hasn't
-- happened within RELEASE_BOUND frames of release(). get_reference_count() must read 0 right after release(): with
-- the fix the reference REFramework gave up isn't counted, so a "release until the count is 0" loop ends. Headers are
-- read through the rftest plugin's guarded rftest_peek (the engine's own count, delays included), and the layout is
-- checked on the page itself before anything relies on it.
-- The engine delays a last release itself while any thread is inside one of its update scopes, keeping the object at
-- count 1 until it flushes its own list. RE9 does that at on_frame: there an unfixed build fails at the
-- get_reference_count() check (it reads the engine's 1, as it always did on RE9), not at the page check, because the
-- page is never freed early; with the fix the engine delays REFramework's release once more, so the released array
-- reaches 0 later than elsewhere. In such a game a page-check pass on an unfixed build proves nothing; the page check
-- is red where the release is immediate (RE2, SF6, MH Rise, Kunitsu-Gami, PRAGMATA).
-------------------------------------------------------------------------------------------------------------------
do
    -- Frames after release() within which the released array must be destroyed. Provisional, to be confirmed against
    -- the RE9 probe (the engine's own delay there is the longest seen).
    local RELEASE_BOUND = 600
    local state
    local kept = {} -- arrays kept for good when the layout isn't recognized: releasing them could be the bug itself
    local function s32(v) if v ~= nil and v >= 0x80000000 then return v - 0x100000000 end return v end
    local function count_of(addr) return s32(rftest_peek(addr + 0x8, 4)) end -- reference count: int32 at +0x8
    local function slot_of(addr) return rftest_peek(addr + 0xE, 1) end -- k: byte at +0xE, 0 when not in a page
    local function page_of(addr)
        local k = slot_of(addr)
        if k == nil or k == 0 then return nil, k end
        return addr - 16 * k, k
    end
    -- New System.Object[4] arrays until one is the first object (k = 4, right after the header) of a page that is
    -- still local (count < 0, and k = 0 for the page itself) and the next one lands in the same page. The page the
    -- thread uses after a cleanup is global (count >= 1), so a first slot alone doesn't qualify.
    local function new_page_pair(limit)
        local first
        for _ = 1, limit do
            local arr = sdk.create_managed_array("System.Object", 4)
            local addr = arr:get_address()
            local page, k = page_of(addr)
            if first ~= nil and page == first.page then return first, { arr = arr, addr = addr } end
            first = nil
            local page_count = page and count_of(page)
            if k == 4 and page_count ~= nil and page_count < 0 and slot_of(page) == 0 then
                first = { arr = arr, addr = addr, page = page }
            end
        end
    end
    S:frame_test("release() right after add_ref() on a new array keeps the engine's local page alive", function(frame)
        if frame == 1 then
            H.truthy(rftest_peek, "rftest_peek (registered by tests/plugin's rftest_plugin.dll)")
            local a, keep = new_page_pair(400)
            if a == nil then H.skip("no new System.Object[4] array started a local engine page in 400 allocations") end
            local page = a.page
            keep.arr:add_ref()
            -- The page is now global with one reference, keep's. Check the layout before relying on it: that count,
            -- keep's count 1, keep's bit in the page bitmap at +0x20, and the page's high-water mark at +0x12 (in
            -- 16-byte units after the header) covering keep's first slot.
            local k = slot_of(keep.addr)
            local bits, high = rftest_peek(page + 0x20 + (k >> 3), 1), rftest_peek(page + 0x12, 1)
            if count_of(page) ~= 1 or count_of(keep.addr) ~= 1 or bits == nil or (bits >> (k & 7)) & 1 ~= 1
                or high == nil or high < k - 3 then
                kept[#kept + 1] = keep.arr
                H.skip(string.format("engine page layout not recognized: page count %s, array count %s, "
                    .. "bitmap byte %s, high-water %s, slot %d", tostring(count_of(page)), tostring(count_of(keep.addr)),
                    tostring(bits), tostring(high), k))
            end
            a.arr:add_ref()
            local before = count_of(page)
            a.arr:release()
            state = { a = a, keep = keep, before = before, after = count_of(page),
                visible = a.arr:get_reference_count() }
            return false
        end
        if frame < 3 then return false end
        -- The page is still alive while keep holds it, so the released array's header is live memory.
        local a_count = count_of(state.a.addr)
        if a_count ~= 0 and frame - 1 < RELEASE_BOUND then return false end
        -- The engine's local cleanup ran in between (every frame on this thread), so releasing keep is safe on any
        -- build.
        state.keep.arr:release()
        H.eq(state.before, 2, "page count with both arrays add_ref()'d")
        H.eq(state.visible, 0, "get_reference_count() right after release()")
        H.eq(state.after, 2, "page count right after release() (1: only the kept array holds the page; without it "
            .. "the engine frees the page here, while the thread still allocates from it)")
        H.eq(a_count, 0, string.format("released array's engine count %d frames after release() (the release must "
            .. "still happen, within %d frames)", frame - 1, RELEASE_BOUND))
        return string.format("released array destroyed %d frames after release()", frame - 1)
    end)

    -- REFramework runs its BeginRendering dispatch inside an engine frame (#1910). On the first frame after start-up
    -- that dispatch also initializes the plugins, loads the scripts and makes their first re.on_frame call. The frame's
    -- live validation runs on that first open: one enter/leave pair must move the VM's global frame count by exactly
    -- +1/-1. When another thread moved the count during the pair, the whole dispatch ran without a frame
    -- (reframework#106; seen in SF6, DD2, RE9 and the MH Wilds beta), so this script's load and its first re.on_frame
    -- call ran outside one, and the engine destroyed an object at its last release at once there (the release test
    -- below then reads count 0). The thread's reference count and the VM's global frame count, read as the fault test
    -- below reads them, at this script's load and in its first re.on_frame call: inside a frame both are at least 1.
    -- Game-agnostic, unlike the release test (games without SetValue skip it).
    local function frame_counters()
        if rftest_peek == nil then return nil, nil end
        local ctx = sdk.to_int64(sdk.get_thread_context())
        local vm = rftest_peek(ctx + 0x58)
        return s32(rftest_peek(ctx + 0x78, 4)), vm ~= nil and s32(rftest_peek(vm + 0x458, 4)) or nil
    end
    local load_rc, load_count = frame_counters()
    S:frame_test("a script's load and its first re.on_frame call run inside an engine frame", function(frame)
        H.truthy(rftest_peek, "rftest_peek (registered by tests/plugin's rftest_plugin.dll)")
        local rc, count = frame_counters()
        local detail = string.format("at load: thread reference count %s, VM global frame count %s; first re.on_frame "
            .. "call (frame %d): %s, %s", tostring(load_rc), tostring(load_count), frame, tostring(rc), tostring(count))
        H.eq(frame, 1, "frame of the first call (" .. detail .. ")")
        H.truthy(load_rc ~= nil and load_rc >= 1 and load_count ~= nil and load_count >= 1, "at load inside a frame (" .. detail .. ")")
        H.truthy(rc ~= nil and rc >= 1 and count ~= nil and count >= 1, "first re.on_frame call inside a frame (" .. detail .. ")")
        return detail
    end)

    -- The same last release made by the engine itself, inside a method a script calls from re.on_frame (issue #1910).
    -- System.Array.SetValue stores a new array into a kept array: the engine's add_ref makes the new array and its page
    -- global. SetValue(nil) at that index is the engine's release, 1 -> 0. Inside the engine's update scopes that
    -- release is queued until after the local cleanup and the array stays at count 1. re.on_frame runs outside them, so
    -- the engine destroys the array at once and releases its page reference while the thread still allocates from the
    -- page. REFramework's own deferred release (above) never sees this release. Repeated 100 times a frame from
    -- re.on_frame, it crashed RE4 within the first second in 3 of 3 runs; the same calls from a game update method ran
    -- 714,000 times per run without a crash. keep holds the page, so an unfixed build records the failure instead of
    -- freeing it.
    local SET_VALUE = "SetValue(System.Object, System.Int32)"
    -- The engine's store and release on a new array whose page keep holds. Returns what check_engine_release needs.
    -- The engine carries out deferred releases at the end of a frame only when it holds two or more (EndGlobalFrame
    -- flushes when its queue count is above 1: RE2, RE4, RE9, SF6, DMC5, Kunitsu-Gami); a single one waits for the next.
    -- DMC5's title defers none of its own (one deferred release stayed queued for 40 frames, and was carried out the frame
    -- after a second one arrived), so the pair is followed by the same store and release on a second new array in keep's
    -- page.
    local function engine_release_pair()
        H.truthy(rftest_peek, "rftest_peek (registered by tests/plugin's rftest_plugin.dll)")
        local set_value = sdk.find_type_definition("System.Array"):get_method(SET_VALUE)
        if set_value == nil then H.skip("System.Array." .. SET_VALUE .. " is not in this game") end
        local holder = sdk.create_managed_array("System.Object", 2):add_ref()
        local a, keep = new_page_pair(400)
        if a == nil then H.skip("no new System.Object[4] array started a local engine page in 400 allocations") end
        local second = sdk.create_managed_array("System.Object", 4)
        keep.arr:add_ref()
        if count_of(a.page) ~= 1 or count_of(keep.addr) ~= 1 or page_of(second:get_address()) ~= a.page then
            kept[#kept + 1] = keep.arr
            H.skip(string.format("engine page layout not recognized: page count %s, array count %s, next array in "
                .. "the page %s", tostring(count_of(a.page)), tostring(count_of(keep.addr)),
                tostring(page_of(second:get_address()) == a.page)))
        end
        set_value:call(holder, a.arr, 0)
        local stored, before = count_of(a.addr), count_of(a.page)
        set_value:call(holder, nil, 0)
        local count, after = count_of(a.addr), count_of(a.page)
        set_value:call(holder, second, 1)
        set_value:call(holder, nil, 1)
        return { a = a, keep = keep, holder = holder, stored = stored, before = before, count = count, after = after }
    end
    -- Polls the released array from the second frame after the pair (made in frame pair_frame) until the engine destroyed
    -- it; then the checks. false while waiting, the detail when done.
    local function check_engine_release(e, frame, pair_frame)
        if frame < pair_frame + 2 then return false end
        local a_count = count_of(e.a.addr)
        if a_count ~= 0 and frame - pair_frame < RELEASE_BOUND then return false end
        e.keep.arr:release()
        e.holder:release()
        H.eq(e.stored, 1, "new array's engine count once SetValue stored it")
        H.eq(e.before, 2, "page count with both arrays global")
        H.eq(e.count, 1, "engine count right after SetValue(nil) (0: the engine destroyed it at once)")
        H.eq(e.after, 2, "page count right after SetValue(nil) (1: the engine released the page reference at once)")
        H.eq(a_count, 0, string.format("array's engine count %d frames after SetValue(nil) (the release must still "
            .. "happen, within %d frames)", frame - pair_frame, RELEASE_BOUND))
        return string.format("array destroyed %d frames after SetValue(nil)", frame - pair_frame)
    end
    local estate
    S:frame_test("an object the engine releases inside a call from re.on_frame stays alive until its local cleanup", function(frame)
        if frame == 1 then
            estate = engine_release_pair()
            return false
        end
        return check_engine_release(estate, frame, 1)
    end)

    -- The same from REFramework's other callbacks that run outside the engine's update scopes (measured in RE2, RE4 and
    -- RE9: reference count 0 and VM count 0 in each): application entries before and after the engine's function, GUI
    -- element drawing (the game thread and the engine's worker threads) and transform updates (worker threads). The
    -- #1910 stress (100 engine store/release pairs a frame) from each of these crashed RE4 on master within 16 s. The
    -- callback makes the pair once, the frame test asks for it and polls. install(fn) registers the callback and returns
    -- true, or false while what it needs doesn't exist yet (it is retried each frame). A callback that never runs within
    -- bound frames (CALLBACK_BOUND unless given) is a FAIL.
    local CALLBACK_BOUND = 300
    local function callback_release_test(test_name, install, bound)
        bound = bound or CALLBACK_BOUND
        local wanted, result, pair_frame, test_frame = false, nil, nil, 0
        local function in_callback()
            if not wanted or result ~= nil then return end
            result = table.pack(pcall(engine_release_pair))
            pair_frame = test_frame
        end
        S:frame_test(test_name, function(frame)
            test_frame = frame
            if not wanted then
                wanted = install(in_callback)
                if not wanted and frame >= bound then H.truthy(false, "callback installed within " .. bound .. " frames") end
                return false
            end
            if result == nil then
                if frame >= bound then H.truthy(false, "the callback ran within " .. bound .. " frames") end
                return false
            end
            if not result[1] then error(result[2], 0) end
            return check_engine_release(result[2], frame, pair_frame)
        end)
    end
    callback_release_test("an object the engine releases inside a call from re.on_pre_application_entry stays alive until its local cleanup",
        function(fn) re.on_pre_application_entry("UpdateBehavior", fn); return true end)
    callback_release_test("an object the engine releases inside a call from re.on_application_entry stays alive until its local cleanup",
        function(fn) re.on_application_entry("UpdateBehavior", fn); return true end)
    -- The GUI callbacks run only once the game draws GUI elements: MH Wilds draws its first one 480 to 540 frames after
    -- the scripts load (master and fixed builds alike), the other 19 games within the first 300.
    local GUI_BOUND = 1800
    callback_release_test("an object the engine releases inside a call from re.on_pre_gui_draw_element stays alive until its local cleanup",
        function(fn) re.on_pre_gui_draw_element(function() fn(); return true end); return true end, GUI_BOUND)
    callback_release_test("an object the engine releases inside a call from re.on_gui_draw_element stays alive until its local cleanup",
        function(fn) re.on_gui_draw_element(function() fn() end); return true end, GUI_BOUND)
    -- A transform the test moves itself. The update_transform callback runs when the engine's scene job updates a
    -- transform. At the title that is only the primary camera's in RE4 and DMC5, and none at all in SF6, MH Rise, AAJT,
    -- Onimusha 2 and MMSF (up to 1140 scene transforms hooked there). A GameObject made in the scene's first folder and
    -- moved in re.on_pre_application_entry("UpdateBehavior"), before the scene update, is updated every frame on the
    -- engine's worker threads; moved from re.on_frame, after the scene update, it never is. The first update after the
    -- install makes the pair (the install runs in the frame test, which holds the Lua state until the test is waiting);
    -- the GameObject is destroyed at the next UpdateBehavior.
    local moved
    re.on_pre_application_entry("UpdateBehavior", function()
        if moved == nil then return end
        if moved.done then
            moved.go:call("destroy(via.GameObject)", moved.go)
            moved.go:release()
            moved = nil
            return
        end
        moved.n = moved.n + 1
        moved.transform:call("set_Position", Vector3f.new((moved.n % 100) * 0.01, 1000.0, 0.0))
    end)
    callback_release_test("an object the engine releases inside a call from a transform's hook_update stays alive until its local cleanup",
        function(fn)
            local scene = sdk.call_native_func(sdk.get_native_singleton("via.SceneManager"),
                sdk.find_type_definition("via.SceneManager"), "get_CurrentScene()")
            local go = sdk.find_type_definition("via.GameObject"):get_method("create(System.String, via.Folder)")
                :call(nil, "rftest_hook_update", scene:call("get_FirstFolder()"))
            go:add_ref()
            local state = { go = go, transform = go:call("get_Transform"), n = 0, done = false }
            state.transform:hook_update(function()
                fn()
                state.done = true
            end)
            moved = state
            return true
        end)

    -- A call from re.on_frame that faults inside an engine frame. REFramework's exception cleanup
    -- (VMContext::cleanup_after_exception) undoes what the engine's native->managed transition left open when the
    -- managed code faulted: one reference count of the thread context. With REFramework's frame around re.on_frame
    -- (#1910) the count is 1 before the call and 2 at the fault. The engine's own leave at 2 only counts down; its
    -- LocalFrameGC and EndGlobalFrame belong to the frame's end, at 0. Run at the fault, they destroy the frame's local
    -- objects and end REFramework's frame while re.on_frame still runs: the VM's global frame count drops to 0 (engine
    -- releases are immediate again, the #1910 crash), and REFramework's own EndGlobalFrame at the frame's end takes it
    -- below 0. The fault: a System.Action whose method the test plugin points at its engine_call_fault, which raises
    -- the counts as the engine's transition does and then reads through null. System.Action.Invoke() runs it from the
    -- engine's code (the engine's delegate invoke itself opens no frame: measured in RE2, RE4 and RE9). Games where
    -- REFramework cleans up with the engine's full cleanup function (used when the separate functions aren't found)
    -- already only count down there, and where other threads hold engine frames at that moment the VM count stays
    -- above 0: a pass in those on an unfixed build proves nothing. A last test: on an unfixed build the early
    -- LocalFrameGC destroys this frame's local objects. When it finds the VM count at 0 with this thread's frame open,
    -- the test puts the count back to 1 so the rest of the run is not affected. The transition also raised the local
    -- frame depth, and its leave never ran: the cleanup must put the depth back too. A depth left one higher (every
    -- game, before that fix) is a FAIL; the test then puts it back so later frames are not affected.
    S:last_frame_test("a call that faults inside an engine frame from re.on_frame leaves REFramework's frame open", function()
        H.truthy(rftest_fault_in_engine_call, "rftest_fault_in_engine_call (registered by tests/plugin's rftest_plugin.dll)")
        local ctx = sdk.to_int64(sdk.get_thread_context())
        local vm = rftest_peek(ctx + 0x58)
        local function counters()
            return s32(rftest_peek(ctx + 0x78, 4)), s32(rftest_peek(ctx + 0x7C, 4)), s32(rftest_peek(vm + 0x458, 4))
        end
        local rc0, depth0, count0 = counters()
        H.truthy(rc0 >= 1, string.format("re.on_frame inside a managed frame (thread reference count %d, VM count %d)",
            rc0, count0))
        local d = sdk.create_delegate("System.Action", 1)
        d:add_ref()
        d[0] = function() end
        local retargeted, why = rftest_fault_in_engine_call(d:get_address())
        H.truthy(retargeted, "delegate method pointed at the plugin's engine_call_fault (" .. tostring(why) .. ")")
        local faults = rftest_engine_call_faults()
        local ok, err = pcall(function() d:call("Invoke") end)
        local rc1, depth1, count1 = counters()
        local repaired = ""
        if count1 == 0 and rc1 >= 1 then
            rftest_poke(vm + 0x458, 1, 4)
            repaired = "; VM count put back to 1"
        end
        local depth_repaired = ""
        if depth1 ~= depth0 then
            rftest_poke(ctx + 0x7C, depth0, 4)
            depth_repaired = "; depth put back"
        end
        d:release()
        H.eq(rftest_engine_call_faults() - faults, 1, "faults in the plugin's engine_call_fault (Invoke reached it)")
        H.eq(ok, false, "Invoke() of the faulting delegate raised")
        H.truthy(tostring(err):find("Invoke threw an exception", 1, true), "the invoke's error (" .. tostring(err) .. ")")
        local detail = string.format("thread reference count %d -> %d, VM global frame count %d -> %d, local frame depth "
            .. "%d -> %d%s%s", rc0, rc1, count0, count1, depth0, depth1, repaired, depth_repaired)
        H.eq(rc1, rc0, "thread reference count after the failed call (" .. detail .. ")")
        H.truthy(count1 >= 1, "VM global frame count after the failed call, with this thread's frame open (0: the "
            .. "cleanup ended REFramework's frame; " .. detail .. ")")
        H.eq(depth1, depth0, "local frame depth after the failed call (one higher: the cleanup left the faulted "
            .. "transition's depth; " .. detail .. ")")
        return detail
    end)
end

-------------------------------------------------------------------------------------------------------------------
-- An access violation inside a call (REMethodDefinition::invoke) reaches VMContext::ScopedTranslator::translator,
-- which logs the registers and walks the stack with DbgHelp (a "RIP: <address>" line, then "Call stack:", ~150 log
-- lines) and turns it into the script error "Invoke threw an exception". A script that retries a call faulting at the
-- same instruction (a bad this or argument, every frame) wrote that dump on every retry (GitHub PR #1921: 281 dumps
-- in #1884's log). The dump is written once per faulting instruction; every call still raises the same error. The
-- faults: a System.Action whose method the test plugin points at one of its fault stubs (rftest_fault_at), each one
-- instruction that reads through null in a page of the plugin's own, so the RIP is the stub's address and nothing
-- else faults there. Counted: the lines of REFramework's log with "RIP: <stub address>", one per dump. Needs the
-- plugin suite installed.
-------------------------------------------------------------------------------------------------------------------
do
    local REPEATS = 20

    -- Faults count times at fault stub index. Returns how many dumps the log gained for the stub's address, how many
    -- calls raised the invoke's error, the first other outcome (nil if none) and the milliseconds the calls took.
    local function fault_at(index, count)
        H.truthy(rftest_fault_at, "rftest_fault_at (registered by tests/plugin's rftest_plugin.dll)")
        local d = sdk.create_delegate("System.Action", 1)
        d:add_ref()
        d[0] = function() end
        local ok, rip = rftest_fault_at(d:get_address(), index)
        if not ok then
            d:release()
            H.truthy(false, "delegate method pointed at the plugin's fault stub " .. index .. " (" .. tostring(rip) .. ")")
        end
        local needle = string.format("RIP: %x", rip)
        local before = rftest_log_lines(needle)
        local raised, other = 0, nil
        local t0 = os.clock()
        for _ = 1, count do
            local called, err = pcall(function() d:call("Invoke") end)
            if not called and tostring(err):find("Invoke threw an exception", 1, true) then
                raised = raised + 1
            elseif other == nil then
                other = called and "returned" or tostring(err)
            end
        end
        local ms = (os.clock() - t0) * 1000
        local after = rftest_log_lines(needle)
        d:release()
        H.truthy(before >= 0 and after >= 0, "REFramework's log readable")
        return after - before, raised, other, ms, needle
    end

    S:frame_test("repeated access violations at one instruction in a call log one register and call stack dump", function()
        local dumps, raised, other, ms, needle = fault_at(0, REPEATS)
        H.eq(raised, REPEATS, "calls that raised \"Invoke threw an exception\" (other outcome: " .. tostring(other) .. ")")
        H.eq(dumps, 1, string.format("dumps (log lines \"%s\") for %d access violations there", needle, REPEATS))
        return string.format("%d calls raised, 1 dump, %.1f ms for the %d calls", raised, ms, REPEATS)
    end)

    -- Control (passes on builds before the change on purpose): the first access violation at another instruction is
    -- still dumped after one whose repeats were not.
    S:frame_test("an access violation at a new instruction after repeated ones at another still logs its dump", function()
        local repeated = fault_at(1, 3)
        local dumps, raised, other, _, needle = fault_at(2, 1)
        H.eq(raised, 1, "the call raised \"Invoke threw an exception\" (other outcome: " .. tostring(other) .. ")")
        H.eq(dumps, 1, string.format("dumps (log lines \"%s\") for its access violation, after %d for 3 at another stub",
            needle, repeated))
        return string.format("1 dump at the new instruction; %d for the 3 repeats before it", repeated)
    end)
end

-------------------------------------------------------------------------------------------------------------------
-- The key of the dump history (GitHub PR #1921, second version): the translator dumps an access violation once per
-- faulting RIP and caller, the caller being the return address one RtlVirtualUnwind step up from the RIP, and logs a
-- line with that caller and the number of faults so far for each suppressed repeat. A bad this or argument faults
-- inside the engine method, so every call of that method shares the RIP; each call path's stack is worth one dump.
-- The faults: rftest_fault_code points a System.Action's method at a fault stub of the plugin's, or at a caller of the
-- plugin's that calls the stub (`call <stub>`): the same faulting instruction from a second native caller. Each stub
-- comes with unwind data (as compiled code, the engine's methods among it, has) or without (as code generated at run
-- time often has). (The history across a script reset is the plugin_regression test "an access violation dumped
-- before a script reset is dumped again when it recurs after the reset": only the first reset happens without the
-- user, and only the plugin runs before it.) Needs the plugin suite installed.
-------------------------------------------------------------------------------------------------------------------
do
    -- A one-method System.Action pointed at fault code slot (its stub or the stub's caller). Returns the delegate (with
    -- a reference the caller releases) and the faulting instruction's address.
    local function delegate_at(slot, with_unwind_data, from_caller)
        H.truthy(rftest_fault_code, "rftest_fault_code (registered by tests/plugin's rftest_plugin.dll)")
        local d = sdk.create_delegate("System.Action", 1)
        d:add_ref()
        d[0] = function() end
        local ok, rip = rftest_fault_code(d:get_address(), slot, with_unwind_data, from_caller)
        if not ok then
            d:release()
            H.truthy(false, "delegate method pointed at the plugin's fault code " .. slot .. " (" .. tostring(rip) .. ")")
        end
        return d, rip
    end

    -- Calls d's Invoke count times; returns how many calls raised the invoke's error and the first other outcome.
    local function call_count(d, count)
        local raised, other = 0, nil
        for _ = 1, count do
            local called, err = pcall(function() d:call("Invoke") end)
            if not called and tostring(err):find("Invoke threw an exception", 1, true) then
                raised = raised + 1
            elseif other == nil then
                other = called and "returned" or tostring(err)
            end
        end
        return raised, other
    end

    -- 3 faults at the stub called directly (by the engine's System.Action.Invoke), then 3 at the same stub called by
    -- the plugin's caller.
    local function second_caller(slot, with_unwind_data)
        local direct, rip = delegate_at(slot, with_unwind_data, false)
        local through, rip2 = delegate_at(slot, with_unwind_data, true)
        local needle = string.format("RIP: %x", rip)
        local before = rftest_log_lines(needle)
        local raised1, other1 = call_count(direct, 3)
        local mid = rftest_log_lines(needle)
        local raised2, other2 = call_count(through, 3)
        local after = rftest_log_lines(needle)
        direct:release()
        through:release()
        H.truthy(before >= 0 and after >= 0, "REFramework's log readable")
        H.eq(rip2, rip, "the faulting instruction through the caller is the stub's")
        H.eq(raised1, 3, "direct calls that raised \"Invoke threw an exception\" (other outcome: " .. tostring(other1) .. ")")
        H.eq(raised2, 3, "calls through the caller that raised \"Invoke threw an exception\" (other outcome: " .. tostring(other2) .. ")")
        H.eq(mid - before, 1, string.format("dumps (log lines \"%s\") for 3 faults called directly", needle))
        H.eq(after - mid, 1, string.format("dumps (log lines \"%s\") for 3 faults at the same instruction from the second caller", needle))
        return "1 dump for each caller"
    end

    S:frame_test("an access violation at one instruction reached from a second caller logs that caller's dump", function()
        return second_caller(0, true)
    end)

    S:frame_test("an access violation at one instruction without unwind data reached from a second caller logs that caller's dump", function()
        return second_caller(0, false)
    end)

    S:frame_test("the line for a suppressed repeat names the caller and counts the faults at the instruction and caller", function()
        H.truthy(rftest_log_find, "rftest_log_find (registered by tests/plugin's rftest_plugin.dll)")
        local d, rip = delegate_at(1, true, false)
        local needle = string.format("Access violation at RIP %x (", rip)
        local before = rftest_log_find(needle)
        local raised, other = call_count(d, 20)
        local lines = rftest_log_find(needle)
        d:release()
        H.truthy(before ~= nil and lines ~= nil, "REFramework's log readable")
        H.eq(raised, 20, "calls that raised \"Invoke threw an exception\" (other outcome: " .. tostring(other) .. ")")
        H.eq(#lines - #before, 19, string.format("suppressed-repeat lines (\"%s\") for 20 faults", needle))
        local caller
        for i = #before + 1, #lines do
            local n = i - #before + 1
            H.truthy(lines[i]:find(string.format("repeat %d;", n), 1, true),
                string.format("suppressed repeat %d of 19 says \"repeat %d;\": %s", n - 1, n, lines[i]))
            local c = lines[i]:match("%(caller (%x+),")
            H.truthy(c ~= nil, "suppressed repeat " .. (n - 1) .. " names a caller: " .. lines[i])
            caller = caller or c
            H.eq(c, caller, "the caller in suppressed repeat " .. (n - 1))
        end
        H.ne(caller, "0", "the caller of a stub with unwind data")
        return string.format("19 lines, repeats 2 to 20, caller %s", caller)
    end)
end

-------------------------------------------------------------------------------------------------------------------
-- Objects a script creates and keeps. The book (REManagedObject.md): "The only time you will need to manually call
-- self:add_ref() and self:release() is when a newly created object is returned by the engine, e.g. an array". Kept
-- the usual way, add_ref()'s result stored straight into a long-lived table, Lua finalized the wrapper while the table
-- still held it and REFramework's __gc released the array: sizes read 0, 1, 2 or garbage a few frames later (RE2, RE9,
-- Kunitsu-Gami; master too). The cached-wrapper push had cleared the wrapper's GC color bits, which skipped Lua's
-- write barrier. The checks go through GetLength/GetValue inside pcall and compare element addresses recorded at
-- creation. Runs last, recorded as FAIL before it starts: once Lua has released a held array, the game can crash.
-------------------------------------------------------------------------------------------------------------------
do
    -- The arrays go into `held` directly, the usual way (cache[key] = obj:add_ref()); per-array data lives in `info`.
    -- REFramework runs Lua's collector in generational mode by default. A full collection first makes everything that
    -- exists old (`held` included) and resets the growth baseline, so the two steps after storing are minor
    -- collections even after the suite's own allocations; a minor collection is what swept the wrapper. A wrapper on
    -- the array metatable's __gc counts finalizations of held arrays; it is removed before any assertion can fail. On a
    -- build whose wrappers have no __gc it is the only __gc there, and removing it leaves none.
    local held, info = {}, {}
    local finalized, mt, orig_gc, installed = 0, nil, nil, false
    local function restore_gc() if installed then mt.__gc = orig_gc installed = false end end
    -- In a separate function, so no stale stack slot keeps an array reachable during the collections.
    local function make_and_hold(frame)
        local arr = sdk.create_managed_array("System.String", 4)
        if mt == nil then
            mt = getmetatable(arr)
            orig_gc = mt.__gc
            mt.__gc = function(o)
                for _, h in ipairs(held) do if rawequal(o, h) then finalized = finalized + 1 end end
                if orig_gc ~= nil then return orig_gc(o) end
            end
            installed = true
        end
        for i = 0, 3 do arr[i] = sdk.create_managed_string("s" .. i) end
        held[#held + 1] = arr:add_ref()
        local elements = {}
        for i = 0, 3 do elements[i] = arr:get_element(i):get_address() end
        info[#info + 1] = { frame = frame, elements = elements }
    end
    S:last_frame_test("an array kept with add_ref() stays intact across frames", function(frame)
        if frame == 1 then
            collectgarbage("collect")
            for _ = 1, 8 do make_and_hold(frame) end
            collectgarbage("step")
            collectgarbage("step")
        end
        if finalized > 0 then restore_gc() end
        H.eq(finalized, 0, string.format("frame %d: arrays still held that Lua finalized", frame))
        for k, arr in ipairs(held) do
            local e = info[k]
            local ok, n = pcall(arr.get_size, arr)
            if not (ok and n == 4) then restore_gc() end
            H.truthy(ok and n == 4, string.format("frame %d: array %d has size %s", frame, k, tostring(n)))
            for i = 0, 3 do
                local okp, p = pcall(function() return arr:get_element(i):get_address() end)
                if not (okp and p == e.elements[i]) then restore_gc() end
                H.truthy(okp and p == e.elements[i], string.format("frame %d: array %d, element %d is %s, was %x",
                    frame, k, i, okp and string.format("%x", p) or tostring(p), e.elements[i]))
            end
        end
        if frame < 30 then return false end
        restore_gc()
        for _, arr in ipairs(held) do arr:release() end
        return true
    end)
end

-------------------------------------------------------------------------------------------------------------------
-- add_ref() then release() on a new (local) object: release() has to drop REFramework's cached wrapper, like it does
-- for any other object. add_ref() left the local-object count at 0 instead of removing it, and release() keeps the
-- cached wrapper while that count exists. The next push of the address then returned the old wrapper without taking
-- a reference: for an object the engine still holds, and for a new object the engine allocates at that address once
-- the old one is freed (which may be a different type).
-- An extra add_ref_permanent() keeps the array alive across release(), so the same address can be pushed again (with
-- sdk.to_managed_object) without depending on address reuse. That push has to take an engine reference of its own.
-- The array is never freed: the old wrapper is still alive, and on a build whose wrappers release by address in
-- __gc, once the array were gone that __gc could release a reference owned by a later object at the same address. A
-- full collection first removes wrappers of freed objects that Lua no longer reaches, so the new array's push can't
-- hit one.
-------------------------------------------------------------------------------------------------------------------
S:test("an object pushed again after add_ref() and release() holds its own reference", function()
    collectgarbage("collect")
    local a = sdk.create_managed_array("System.Object", 1)
    a:add_ref()
    a:add_ref_permanent()
    a:release()
    local addr = a:get_address()
    local rc_before = a:get_reference_count()
    H.truthy(rc_before > 0, "test setup: reference count after add_ref_permanent() and release() is " .. rc_before)
    local b = H.truthy(sdk.to_managed_object(addr), "to_managed_object")
    H.eq(b:get_reference_count(), rc_before + 1, "reference count after pushing the object again")
    H.truthy(not rawequal(a, b), "pushing the object again returned the released wrapper")
end)

-------------------------------------------------------------------------------------------------------------------
-- A wrapper's __gc released one reference by address, also when the script had already given that wrapper's
-- reference up with release(). Once the object had been fetched again, the reference it released belonged to the
-- new wrapper, and the new wrapper's cache entry went with it: the script held a wrapper the engine could free under
-- it, and the next fetch of the address made yet another wrapper. Wrappers without __gc release nothing when they
-- are collected: REFramework releases an address's reference a few frames after the address has no cached wrapper
-- left, so a wrapper fetched again keeps it.
-- The wrappers are made in helpers, so no stack slot keeps them reachable. A build that keeps the wrappers pushed in
-- the last two frames strongly (f35d040a) lets them be collected only from frame 4 on, so the test collects then.
-- The `seen` tables (weak values) show when they have been collected; where wrappers have a __gc, a full collection
-- runs the finalizers of what it collects before it returns. add_ref_permanent() keeps each array alive whatever is
-- released; the arrays are never freed (see the test above).
-------------------------------------------------------------------------------------------------------------------
do
    local function collect_until_gone(seen)
        for _ = 1, 5 do
            if next(seen) == nil then return end
            collectgarbage("collect")
        end
        H.eq(next(seen), nil, "test setup: a wrapper the test dropped is still alive after 5 full collections")
    end

    local seen, st = setmetatable({}, { __mode = "v" }), {}
    local function create_and_release()
        local w1 = sdk.create_managed_array("System.Object", 1)
        w1:add_ref()
        w1:add_ref_permanent()
        w1:release()
        seen[1] = w1
        return w1:get_address(), w1:get_reference_count()
    end
    S:frame_test("a wrapper fetched after release() keeps its reference when the released wrapper is collected", function(frame)
        if frame == 1 then
            local addr, rc_released = create_and_release()
            st.addr = addr
            st.w2 = H.truthy(sdk.to_managed_object(addr), "to_managed_object")
            st.rc = st.w2:get_reference_count()
            H.eq(st.rc, rc_released + 1, "test setup: reference count after fetching the released object again")
            return false
        end
        if frame < 4 then return false end
        collect_until_gone(seen)
        H.eq(st.w2:get_reference_count(), st.rc, "reference count after the released wrapper was collected")
        H.truthy(rawequal(sdk.to_managed_object(st.addr), st.w2), "fetching the object again returns the live wrapper")
        return true
    end)

    -- Control for the fix: add_ref() after release() gives the wrapper a reference of its own again, and that
    -- reference has to be given back once the wrapper is gone (the fix must not skip it). add_ref() makes the wrapper
    -- it's called on the cached one again, so the object it returns is that wrapper (on a build whose add_ref()
    -- doesn't, a second wrapper with a reference of its own, released by its __gc). Once they are collected, the
    -- reference is released a few frames later, or taken over by a push of the address before that: either way a new
    -- fetch leaves the array with the permanent reference plus exactly one.
    local seen2, st2 = setmetatable({}, { __mode = "v" }), {}
    local function release_then_add_ref()
        local w = sdk.create_managed_array("System.Object", 1)
        w:add_ref()
        w:add_ref_permanent()
        w:release()
        local rc_released = w:get_reference_count()
        seen2[1] = w
        seen2[2] = w:add_ref()
        return w:get_address(), rc_released
    end
    S:frame_test("a wrapper that calls add_ref() again after release() releases that reference when collected", function(frame)
        if frame == 1 then
            st2.addr, st2.rc_released = release_then_add_ref()
            return false
        end
        if frame < 4 then return false end
        collect_until_gone(seen2)
        local w3 = H.truthy(sdk.to_managed_object(st2.addr), "to_managed_object")
        H.eq(w3:get_reference_count(), st2.rc_released + 1, "reference count of a new fetch after both wrappers were collected")
        return true
    end)
end

-------------------------------------------------------------------------------------------------------------------
-- Numbers are encoded by the callee's parameter type.
-------------------------------------------------------------------------------------------------------------------
S:test("integer argument to a System.Double parameter", function()
    local sqrt = H.truthy(sdk.find_type_definition("System.Math"):get_method("Sqrt(System.Double)"), "Math.Sqrt")
    H.eq(sqrt:call(nil, 4), 2.0, "Sqrt(4)")
    H.eq(sqrt:call(nil, 4.0), 2.0, "Sqrt(4.0)")
end)

S:test("float argument to a System.Int32 parameter", function()
    local s = sdk.create_managed_string("ABCDEF")
    H.eq(s:call("Substring(System.Int32)", 4 / 2), "CDEF", "Substring(4/2)")
    H.eq(s:call("Substring(System.Int32)", 2), "CDEF", "Substring(2)")
end)

S:test("integer address to an out System.Single / System.Double parameter", function()
    local tested = 0
    for _, tn in ipairs({ "System.Single", "System.Double" }) do
        local t = sdk.find_type_definition(tn)
        local try_parse
        for _, m in ipairs(t:get_methods()) do
            if m:get_name() == "TryParse" and m:get_num_params() == 2 then try_parse = m break end
        end
        if try_parse ~= nil then
            local out = ValueType.new(t)
            local read = tn == "System.Single" and out.read_float or out.read_double
            local write = tn == "System.Single" and out.write_float or out.write_double
            write(out, 0, -1.0)
            H.eq(try_parse:call(nil, sdk.create_managed_string("1.5"), out:get_address()), true, tn .. ".TryParse result")
            H.eq(read(out, 0), 1.5, tn .. ": value written through the address")
            tested = tested + 1
        end
    end
    if tested == 0 then H.skip("neither System.Single nor System.Double has TryParse(String, out T) in this game") end
end)

-- A primitive passed as a ValueType or a boxed value must reach the method as its value. build_args pushed a
-- ValueType's data address and a boxed object's pointer whatever the parameter took, so a method taking a primitive or
-- an enum by value got the address's bits: Math.Abs(Int32) of -7 returned 664177984 (the address's low 32 bits), an
-- Int64 parameter got the whole address, a Double the address read as a Double, a Single 0 (RE2, DMC5, RE9; in DMC5
-- String.PadLeft faulted on such a width). Each method below returns the value it received; it is called with a Lua
-- number, a ValueType of the parameter's type and a box (sdk.create_*; for the enum, Enum.ToObject). The values'
-- lowest 4 bits aren't 0, as a 16-byte aligned address's are, and none is 0 or tiny, so no address passes for one (the
-- Single an address's bits make is 0). The enum's last method only compares strings: what it received doesn't show,
-- only that it wasn't OrdinalIgnoreCase. Methods a game lacks are named in the PASS detail.
do
    local function arr_enum(m, x)
        local a = sdk.create_managed_array("System.StringComparison", 2)
        m:call(a, 1, x)
        return a:call("Get(System.Int32)", 1)
    end
    -- { type, value, box, declaring type, signature, call(method, argument) (default: static, one parameter) }
    local ROWS = {
        { "System.Byte", 0x5A, sdk.create_byte, "System.Convert", "ToInt64(System.Byte)" },
        { "System.Int16", -2, sdk.create_int16, "System.Convert", "ToInt64(System.Int16)" },
        { "System.Int32", -7, sdk.create_int32, "System.Convert", "ToInt64(System.Int32)" },
        { "System.Int64", (1 << 40) + 3, sdk.create_int64, "via.math", "clamp(System.Int64, System.Int64, System.Int64)",
            function(m, x) return m:call(nil, x, math.mininteger, math.maxinteger) end },
        { "System.Single", 1.5, sdk.create_single, "System.Convert", "ToDouble(System.Single)" },
        { "System.Double", -2.5, sdk.create_double, "via.math", "clamp(System.Double, System.Double, System.Double)",
            function(m, x) return m:call(nil, x, -1e300, 1e300) end },
        { "System.StringComparison", 5, nil, "System.StringComparison[]", "Set(System.Int32, System.StringComparison)", arr_enum },
        { "System.StringComparison", 5, nil, "System.String", "Equals(System.String, System.StringComparison)",
            function(m, x) return m:call(sdk.create_managed_string("abc"), "ABC", x) and 5 or "not OrdinalIgnoreCase" end },
    }

    local function value_type(tn, v)
        local vt = ValueType.new(sdk.find_type_definition(tn))
        if tn == "System.Byte" then vt:write_byte(0, v)
        elseif tn == "System.Int16" then vt:write_short(0, v & 0xFFFF)
        elseif tn == "System.Int64" then vt:write_qword(0, v)
        elseif tn == "System.Single" then vt:write_float(0, v)
        elseif tn == "System.Double" then vt:write_double(0, v)
        else vt:write_dword(0, v & 0xFFFFFFFF) end
        return vt
    end

    local function show(r)
        if math.type(r) == "integer" then return string.format("%d (0x%x)", r, r) end
        if math.type(r) == "float" then return string.format("%.17g", r) end
        return tostring(r)
    end

    S:frame_test("a primitive passed as a ValueType or a boxed value arrives as its value", function()
        local wrong, absent, cells = {}, {}, 0
        for _, c in ipairs(ROWS) do
            local tn, v, create, owner, sig, call = c[1], c[2], c[3], c[4], c[5], c[6]
            local t = sdk.find_type_definition(owner)
            local m = t and t:get_method(sig)
            if m == nil then
                absent[#absent + 1] = owner .. "." .. sig
            else
                call = call or function(method, x) return method:call(nil, x) end
                local args = {
                    { "a Lua number", function() return v end },
                    { "a ValueType " .. tn, function() return value_type(tn, v) end },
                    { create and ("a box from sdk.create_*") or "a box from Enum.ToObject", function()
                        if create then return create(v) end
                        return sdk.find_type_definition("System.Enum"):get_method("ToObject(System.Type, System.Int32)"):call(nil, sdk.typeof(tn), v)
                    end },
                }
                for _, a in ipairs(args) do
                    local ok, r = pcall(function() return call(m, a[2]()) end)
                    if not ok then
                        wrong[#wrong + 1] = string.format("%s.%s <- %s %s: raised %s", owner, sig, a[1], tostring(v), tostring(r):sub(1, 160))
                    elseif r ~= v then
                        wrong[#wrong + 1] = string.format("%s.%s <- %s %s: got %s, expected %s", owner, sig, a[1], tostring(v), show(r), tostring(v))
                    end
                    cells = cells + 1
                end
            end
        end
        if cells == 0 then H.skip("none of the methods is in this game: " .. table.concat(absent, ", ")) end
        H.truthy(#wrong == 0, table.concat(wrong, "; "))
        return string.format("%d calls%s", cells, #absent > 0 and ("; not in this game: " .. table.concat(absent, ", ")) or "")
    end)
end

-------------------------------------------------------------------------------------------------------------------
-- Math type operators and indexing.
-------------------------------------------------------------------------------------------------------------------
S:test("scalar * vector", function()
    local v = 2.0 * Vector3f.new(1, 2, 3)
    H.eq(v.x, 2); H.eq(v.y, 4); H.eq(v.z, 6)
    local w = 0.5 * Vector4f.new(2, 4, 6, 8)
    H.eq(w.w, 4)
end)

S:test("vector * vector raises instead of returning zeros", function()
    H.raises(function() return Vector3f.new(1, 2, 3) * Vector3f.new(2, 2, 2) end)
end)

S:test("Matrix4x4f / Quaternion negative index reads return nil", function()
    local m = Matrix4x4f.identity()
    local q = Quaternion.identity()
    H.eq(m[-1], nil, "m[-1]"); H.eq(m[4], nil, "m[4]")
    H.eq(q[-1], nil, "q[-1]"); H.eq(q[4], nil, "q[4]")
end)

S:test("Matrix4x4f / Quaternion out-of-range writes raise", function()
    local m = Matrix4x4f.identity()
    local q = Quaternion.identity()
    -- Without the fix these writes land outside the userdata and corrupt the Lua heap; detect that build by its
    -- read behavior (same commit) and fail without writing.
    if m[-1] ~= nil or q[-1] ~= nil then error("unfixed build (negative index reads succeed); writes not attempted") end
    H.raises(function() m[4] = Vector4f.new(1, 1, 1, 1) end, "m[4] =")
    H.raises(function() m[-1] = Vector4f.new(1, 1, 1, 1) end, "m[-1] =")
    H.raises(function() q[4] = 1.0 end, "q[4] =")
    m[1] = Vector4f.new(5, 6, 7, 8)
    H.eq(m[1].w, 8, "in-range write")
end)

-------------------------------------------------------------------------------------------------------------------
-- thread.get_hook_storage() survives a nested hooked call. Hooks install at the end of the frame
-- in which they are added, so the check runs from a frame test.
-------------------------------------------------------------------------------------------------------------------
do
    local str_t = sdk.find_type_definition("System.String")
    local picked, seen = {}, {}
    for _, name in ipairs({ "ToUpper()", "ToLower()", "Trim()", "ToUpperInvariant()", "ToLowerInvariant()", "TrimStart()", "TrimEnd()" }) do
        local m = str_t:get_method(name)
        if m ~= nil and not m:is_static() and m:get_num_params() == 0 then
            local addr = sdk.to_int64(m:get_function())
            if addr ~= 0 and not seen[addr] then seen[addr] = true; picked[#picked + 1] = { name = name, method = m } end
        end
    end
    local outer, inner = picked[1], picked[2]
    local armed, nested, inner_fired, target, observed = false, false, false, nil, nil

    if outer and inner then
        sdk.hook(outer.method, function(args)
            if not armed then return end
            armed = false
            local before = thread.get_hook_storage()
            nested = true
            target:call(inner.name)
            nested = false
            local after = thread.get_hook_storage()
            observed = { before = before, after = after }
        end, function(retval) return retval end)
        -- The nested call must really go through a hook: that is what pops a storage table in the middle.
        sdk.hook(inner.method, function(args) if nested then inner_fired = true end end, function(retval) return retval end)
    end

    S:frame_test("thread.get_hook_storage() after a nested hooked call", function(frame)
        if not (outer and inner) then H.skip("need two distinct hookable System.String methods") end
        if frame < 5 then return false end
        target = sdk.create_managed_string("RfTest")
        armed = true
        target:call(outer.name)
        armed = false
        H.truthy(observed ~= nil, "hook on " .. outer.name .. " fired for the test's own call")
        H.truthy(inner_fired, "hook on " .. inner.name .. " fired for the nested call")
        H.truthy(observed.before ~= nil, "storage before")
        H.truthy(observed.after ~= nil, "storage after the nested call")
        H.truthy(rawequal(observed.before, observed.after), "same storage table")
        return true
    end)
end

-------------------------------------------------------------------------------------------------------------------
-- Helper for the plugin_regression test "a plugin's Lua state calling on its own thread leaves the main state's call
-- arguments alone" (described in tests/plugin/rftest_plugin.cpp, which records it). When the plugin asks, it makes the
-- main state's call via.vec3.op_Division((10, 20, 30), 2) while a call in the plugin's own Lua state, on the plugin's
-- thread, waits, and hands the plugin the result. Not a test itself; without the plugin it does nothing.
-------------------------------------------------------------------------------------------------------------------
do
    local vec3_t = sdk.find_type_definition("via.vec3")
    local div = vec3_t and vec3_t:get_method("op_Division(via.vec3, System.Single)")

    re.on_frame(function()
        if div == nil or rftest_two_states_request == nil or not rftest_two_states_request() then return end
        -- Lets the plugin's thread start; true once its call is waiting.
        if not rftest_two_states_begin() then return end
        local ok, r = pcall(function()
            local v = div:call(nil, Vector3f.new(10, 20, 30), 2.0)
            return string.format("(%.9g, %.9g, %.9g)", v.x, v.y, v.z)
        end)
        if ok then rftest_two_states_main(r) else rftest_two_states_main(nil, tostring(r)) end
    end)
end

-------------------------------------------------------------------------------------------------------------------
-- A call made from a hook callback must not change the arguments of the call it interrupts. Vector2f / Vector3f
-- arguments are passed as addresses into a buffer REFramework keeps for the call. The nested call reused that buffer,
-- so the outer method computed with the nested call's vectors: (1, 2, 3) + (4, 5, 6) gave (110, 220, 330).
-------------------------------------------------------------------------------------------------------------------
do
    local vec3_t = sdk.find_type_definition("via.vec3")
    local add = vec3_t and vec3_t:get_method("op_Addition(via.vec3, via.vec3)")
    local sub = vec3_t and vec3_t:get_method("op_Subtraction(via.vec3, via.vec3)")
    local armed, armed_thread, nested = false, nil, nil
    local function fmt(v) return string.format("(%g, %g, %g)", v.x, v.y, v.z) end

    if add and sub then
        sdk.hook(add, function(args)
            -- The game adds vectors too, on any thread: only the test's own call counts.
            if not armed or thread.get_id() ~= armed_thread then return end
            armed = false
            nested = sub:call(nil, Vector3f.new(100, 200, 300), Vector3f.new(10, 20, 30))
        end, function(retval) return retval end)
    end

    S:frame_test("a vector call made from a hook leaves the outer call's vector arguments alone", function(frame)
        if not (add and sub) then H.skip("need via.vec3.op_Addition and op_Subtraction") end
        if frame < 5 then return false end
        armed, armed_thread = true, thread.get_id()
        local sum = add:call(nil, Vector3f.new(1, 2, 3), Vector3f.new(4, 5, 6))
        armed = false
        H.truthy(nested ~= nil, "hook on op_Addition fired for the test's own call")
        H.eq(fmt(nested), "(90, 180, 270)", "nested (100, 200, 300) - (10, 20, 30)")
        H.eq(fmt(sum), "(5, 7, 9)", "outer (1, 2, 3) + (4, 5, 6)")
        return true
    end)
end

-------------------------------------------------------------------------------------------------------------------
-- A ValueType call made from a hook callback must leave the ValueType call it interrupts alone. From TDB 74 on, a
-- ValueType method gets `this` from a copy of the value in a buffer REFramework keeps per thread, and every call used
-- the same one: a second ValueType call from a hook on the first one's method wrote its value there, and the first
-- method then ran on that. The outer System.Guid.ToString() returned the inner value's string and the outer value's
-- bytes became the inner value's (MMSF and PRAGMATA, 8 of 8). Two inner calls: a value of the same size (a Guid) and a
-- smaller one (an Int32). Before TDB 74 the value itself is `this` and no such buffer is used: there this passes with
-- and without the fix and covers only build_args' per-level buffers under nested ValueType calls.
-------------------------------------------------------------------------------------------------------------------
do
    local guid_t = sdk.find_type_definition("System.Guid")
    local i32_t = sdk.find_type_definition("System.Int32")
    local to_string = guid_t and guid_t:get_method("ToString()")
    local armed, armed_tid, inner = false, nil, nil

    local function guid(first)
        local v = ValueType.new(guid_t)
        for i = 0, 15 do v:write_byte(i, (first + i) & 0xFF) end
        return v
    end
    local function hex16(v)
        local p = {}
        for i = 0, 15 do p[#p + 1] = string.format("%02x", v:read_byte(i)) end
        return table.concat(p)
    end

    if to_string then
        sdk.hook(to_string, function(args)
            -- The game formats Guids too, on any thread: only the test's own call counts.
            if not armed or thread.get_id() ~= armed_tid then return end
            armed = false
            local ok, r = pcall(inner.call)
            inner.fired, inner.result = true, ok and r or ("raised: " .. tostring(r))
        end, function(retval) return retval end)
    end

    S:frame_test("a ValueType call made from a hook leaves the outer call's value alone", function(frame)
        local missing = not to_string and "System.Guid.ToString()" or not guid_t:get_method("GetHashCode()") and "System.Guid.GetHashCode()"
            or not (i32_t and i32_t:get_method("ToString()")) and "System.Int32.ToString()" or nil
        if missing then H.skip(missing .. " is not in this game") end
        if frame < 5 then return false end
        local cases = {
            { "a Guid's GetHashCode()", function() return guid(0xF0):call("GetHashCode()") end },
            { "an Int32's ToString()", function()
                local b = ValueType.new(i32_t)
                b:write_dword(0, 0x11223344)
                return b:call("ToString()")
            end, "287454020" },
        }
        for _, c in ipairs(cases) do
            local a = guid(0x00)
            inner = { call = c[2] }
            armed, armed_tid = true, thread.get_id()
            local ok, outer = pcall(function() return a:call("ToString()") end)
            armed = false
            H.truthy(ok, "outer call: " .. tostring(outer))
            H.truthy(inner.fired, "hook on System.Guid.ToString() fired for the test's own call")
            H.eq(outer, "03020100-0504-0706-0809-0a0b0c0d0e0f", "outer Guid.ToString() with " .. c[1] .. " made from its hook")
            H.eq(hex16(a), "000102030405060708090a0b0c0d0e0f", "outer value's bytes after the call with " .. c[1] .. " inside")
            if c[3] then H.eq(inner.result, c[3], c[1] .. " made from the hook") end
        end
        return true
    end)
end

-------------------------------------------------------------------------------------------------------------------
-- imgui bindings. Each check runs inside a window in a frame test.
-------------------------------------------------------------------------------------------------------------------
local function width_of(draw)
    -- Width of the item drawn by draw(): cursor x after same_line() minus the start x and the item spacing.
    local x0 = imgui.get_cursor_pos().x
    draw()
    imgui.same_line(); local x1 = imgui.get_cursor_pos().x
    imgui.new_line()
    return x1 - x0
end

S:frame_test("imgui.text_colored shows '%' sequences literally", function(frame)
    if frame < 3 then return false end
    return H.in_window("rftest regression: text_colored", function()
        local label = "rftest 50%% off 100%d"
        local plain = width_of(function() imgui.text(label) end)
        local colored = width_of(function() imgui.text_colored(label, 0xFFFFFFFF) end)
        H.truthy(plain > 0, "plain text has a width (" .. tostring(plain) .. ")")
        H.near(colored, plain, 0.5, "text_colored width vs text width")
        return true
    end)
end)

S:frame_test("imgui.get_id(int) hashes with the ID stack", function(frame)
    return H.in_window("rftest regression: get_id", function()
        imgui.push_id("A"); local a = imgui.get_id(5); imgui.pop_id()
        imgui.push_id("B"); local b = imgui.get_id(5); imgui.pop_id()
        H.ne(a, b, "get_id(5) under A vs B")
        H.ne(a, 5, "get_id(5) returned the raw int")
        return true
    end)
end)

S:frame_test("imgui.indent takes fractional widths", function(frame)
    return H.in_window("rftest regression: indent", function()
        local x0 = imgui.get_cursor_screen_pos().x
        imgui.indent(0.4)
        local dx = imgui.get_cursor_screen_pos().x - x0
        imgui.unindent(0.4)
        H.near(dx, 0.4, 0.05, "indent(0.4)")
        return true
    end)
end)

S:frame_test("imgui.table_get_column_name() means the current column", function(frame)
    return H.in_window("rftest regression: table", function()
        H.truthy(imgui.begin_table("rftest_t", 3), "begin_table")
        local ok, name = pcall(function()
            imgui.table_setup_column("A"); imgui.table_setup_column("B"); imgui.table_setup_column("C")
            imgui.table_next_row(); imgui.table_set_column_index(2)
            return imgui.table_get_column_name()
        end)
        imgui.end_table()
        H.truthy(ok, name)
        H.eq(name, "C", "column name")
        return true
    end)
end)

do
    local scroll = {}
    local function child(id, horizontal, act, frame)
        local pos
        if imgui.begin_child_window(id, Vector2f.new(300, horizontal and 60 or 120), true, horizontal and 2048 or 0) then
            for i = 1, 60 do
                if horizontal and i > 1 then imgui.same_line() end
                imgui.text(string.format("[%02d]", i))
                if i == 30 and frame == 2 then
                    -- After text() the cursor is already at the start of the next line; for x, stay on this line so
                    -- the position is after item 30, not the window's left edge (that made both x cases scroll 0).
                    if horizontal then imgui.same_line() end
                    act(horizontal and imgui.get_cursor_pos().x or imgui.get_cursor_pos().y)
                end
            end
            pos = horizontal and imgui.get_scroll_x() or imgui.get_scroll_y()
            imgui.end_child_window()
        end
        return pos
    end
    local cases = {
        { "set_scroll_here_y", false, function() imgui.set_scroll_here_y() end, function() imgui.set_scroll_here_y(0.5) end },
        { "set_scroll_from_pos_y", false, function(p) imgui.set_scroll_from_pos_y(p) end, function(p) imgui.set_scroll_from_pos_y(p, 0.5) end },
        { "set_scroll_here_x", true, function() imgui.set_scroll_here_x() end, function() imgui.set_scroll_here_x(0.5) end },
        { "set_scroll_from_pos_x", true, function(p) imgui.set_scroll_from_pos_x(p) end, function(p) imgui.set_scroll_from_pos_x(p, 0.5) end },
    }
    S:frame_test("imgui scroll setters default to centering (0.5)", function(frame)
        return H.in_window("rftest regression: scroll", function()
            for _, c in ipairs(cases) do
                local a = child(c[1] .. " default", c[2], c[3], frame)
                imgui.same_line()
                scroll[c[1]] = { a, child(c[1] .. " 0.5", c[2], c[4], frame) }
            end
            if frame < 6 then return false end
            for _, c in ipairs(cases) do
                local r = scroll[c[1]]
                H.truthy(r[1] ~= nil and r[2] ~= nil, c[1] .. ": both child windows visible")
                H.truthy(r[2] > 0, c[1] .. "(..., 0.5) scrolled (" .. tostring(r[2]) .. ")")
                H.near(r[1], r[2], 1.0, c[1] .. "() vs " .. c[1] .. "(..., 0.5)")
            end
            return true
        end, 680, 500)
    end)
end

-------------------------------------------------------------------------------------------------------------------
-- A struct result that a pre-hook writes into the return buffer (args[1]) before it skips the original must reach the
-- caller. A hook's argument list ends with 2 spare slots after the method's parameters, and after the pre-hooks the
-- hook wrote every stack slot back to the caller's frame, the spare ones too. A spare slot can be the caller's own
-- memory: in PRAGMATA the game's caller of via.vec3.op_Multiply, and REFramework's own invoke of op_Addition and
-- op_Subtraction, pass a return buffer that lies exactly on the 2 spare slots, so the write-back put what the slots
-- held before the pre-hook over the result (a SKIP_ORIGINAL hook writing the result lost 13,417 of 63,374 at
-- PRAGMATA's title screen). The test hooks op_Subtraction and acts only on its own call: the pre-hook writes
-- (11.5, 22.5, 33.5) into the buffer through the plugin's rftest_poke and skips the original, the post-hook returns the
-- buffer as the original does. Red without the fix in 13 of the 20 games (RE4, RE9, SF6, MH Wilds, MH Stories 3, DD2,
-- PRAGMATA, Kunitsu-Gami, Ace Attorney 456, Onimusha 2, DRDR, Onimusha WotS, MMSF); in RE2, RE3, RE7, RE8, DMC5,
-- MH Rise and Ghosts 'n Goblins Resurrection it passes with and without the fix.
-------------------------------------------------------------------------------------------------------------------
do
    local vec3_t = sdk.find_type_definition("via.vec3")
    local sub = vec3_t and vec3_t:get_method("op_Subtraction(via.vec3, via.vec3)")
    local WRITE = { 11.5, 22.5, 33.5 }
    local armed_tid, seen = nil, nil

    if sub then
        sdk.hook(sub, function(args)
            -- The game subtracts vectors too, on any thread: only the test's own call counts.
            if armed_tid == nil or thread.get_id() ~= armed_tid then return end
            seen.pre, seen.buffer, seen.poke = true, sdk.to_int64(args[1]), rftest_poke ~= nil
            if not seen.poke then return end
            for i, f in ipairs(WRITE) do
                if not rftest_poke(seen.buffer + 4 * (i - 1), (string.unpack("<I4", string.pack("<f", f))), 4) then
                    seen.poke_failed = true
                end
            end
            return sdk.PreHookResult.SKIP_ORIGINAL
        end, function(retval)
            if armed_tid == nil or thread.get_id() ~= armed_tid or not seen.pre then return retval end
            seen.post = true
            return sdk.to_ptr(seen.buffer)
        end)
    end

    S:frame_test("a struct result a pre-hook writes before skipping the original reaches the caller", function(frame)
        if sub == nil then H.skip("via.vec3.op_Subtraction(via.vec3, via.vec3) is not in this game") end
        if frame < 5 then return false end
        seen = {}
        armed_tid = thread.get_id()
        local ok, r = pcall(sub.call, sub, nil, Vector3f.new(9, 9, 9), Vector3f.new(1, 2, 3))
        armed_tid = nil
        if not ok then error(r, 0) end
        H.truthy(seen.pre, "the hook fired for the test's own call")
        H.truthy(seen.poke, "rftest_poke is registered (the plugin suite registers it)")
        H.truthy(not seen.poke_failed, string.format("rftest_poke wrote the return buffer at 0x%x", seen.buffer))
        H.truthy(seen.post, "post hook ran")
        H.eq(string.format("(%g, %g, %g)", r.x, r.y, r.z), "(11.5, 22.5, 33.5)", "result, written by the pre-hook (the original's is (8, 7, 6))")
        return string.format("return buffer 0x%x", seen.buffer)
    end)
end

-------------------------------------------------------------------------------------------------------------------
-- Hooking a method that returns a struct and takes a by-value float. Its native arguments are
-- (return buffer, thread context, &vec3, float in xmm3); the hook saved and restored registers one slot early, so
-- r8 (&vec3) and xmm3 were clobbered and the game hung as soon as the hook was installed. args keep the native
-- order: args[1] return buffer, args[2] thread context, args[3] &vec3, args[4] the float.
-------------------------------------------------------------------------------------------------------------------
do
    local m = sdk.find_type_definition("via.vec3"):get_method("op_Multiply(via.vec3, System.Single)")
    local installed_frame, game_calls, ours, armed_tid = nil, 0, nil, nil

    S:last_frame_test("hooking a struct-returning method with a float parameter", function(frame)
        if m == nil then H.skip("via.vec3.op_Multiply(via.vec3, System.Single) is not in this game") end

        if installed_frame == nil then
            installed_frame = frame
            sdk.hook(m, function(args)
                if thread.get_id() == armed_tid then
                    ours = { v = sdk.to_valuetype(args[3], "via.vec3"):read_float(4), f = sdk.to_float(args[4]) }
                else
                    game_calls = game_calls + 1
                end
            end, function(retval) return retval end)
            return false
        end

        -- Let the game run through the hook for a while; on a broken build it never gets here.
        if frame - installed_frame < 120 then return false end

        armed_tid = thread.get_id()
        local product = m:call(nil, Vector3f.new(1, 2, 3), 2.0)
        armed_tid = nil
        H.truthy(ours ~= nil, "the hook fired for our call")
        H.eq(ours.v, 2.0, "args[3] points at the vector (y)")
        H.eq(ours.f, 2.0, "args[4] is the float")
        H.eq(product.x, 2.0); H.eq(product.y, 4.0); H.eq(product.z, 6.0)
        log.info(string.format("[rftest] regression: op_Multiply hook saw %d game calls", game_calls))
        return true
    end)
end

-------------------------------------------------------------------------------------------------------------------
-- FreeCam (src/mods/FreeCam.cpp) moves the primary camera from REFramework's UpdateTransform hook. The tests switch it
-- on and off and move it up with the keys the runner binds in re2_fw_config.txt (FreeCam_ToggleKey_V2 = F13,
-- FreeCam_MoveUpKey_V2 = F14), pressed through tests/plugin's rftest_post_key: a WM_KEYDOWN/WM_KEYUP posted to the
-- game's window reaches REFramework's keyboard state as a real key does. The camera goes through the hook only when the
-- engine updates its transform, which at some title screens it never does: the tests make the engine update it each
-- frame themselves, setting its position before the scene update (re.on_pre_application_entry("UpdateBehavior")).
-- Positions are read from via.Transform.get_WorldMatrix, which only the engine's transform update (and FreeCam)
-- writes; get_Position of a root transform reads back what set_Position wrote.
-- FreeCam re-reads the primary camera every frame and moves that one. A game can switch its primary camera while the
-- test runs (MH Rise does, one frame before its network start-up loads webio.dll), and the camera the test measures
-- then stops moving, and about 56 frames later the engine stops updating it at all (also seen in the follow test). So
-- the movement test checks every frame, up to FreeCam off, that its camera is still the primary camera; after a switch
-- it turns FreeCam off and runs the whole sequence again on the new primary camera, up to MAX_SWITCHES times.
-- MH Wilds beta: the camera stopped moving after FreeCam's first frames, also after FreeCam was turned off.
-------------------------------------------------------------------------------------------------------------------
do
    local VK_F13, VK_F14 = 0x7C, 0x7D
    local CAMERA_BOUND, HOLD_FRAMES, MOVE_FRAMES, FOLLOW_FRAMES, MAX_SWITCHES = 400, 20, 60, 30, 2
    local cam -- { tr = the primary camera's transform, addr = its address, hits = its hook_update callbacks }
    local drive -- nil: leave the camera alone; true: set its position to the one it has; a Vector3f: set that one
    local moved -- nil while the movement test runs; then true, or the reason it stopped early

    re.on_pre_application_entry("UpdateBehavior", function()
        if cam == nil or drive == nil then return end
        cam.tr:call("set_Position", drive == true and cam.tr:call("get_Position") or drive)
    end)

    -- The camera's position right before the scene's transform update (LockScene runs it): the one the test set, or the
    -- one the game gave it after that. The MH Wilds beta's title camera puts its own position back every frame between
    -- LateUpdateBehavior and LockScene, so the world position follows that one, not the test's.
    re.on_pre_application_entry("LockScene", function()
        if cam == nil or drive == nil then return end
        cam.lock_pos = cam.tr:call("get_Position")
    end)

    local function world_position()
        local t = cam.tr:call("get_WorldMatrix")[3]
        return Vector3f.new(t.x, t.y, t.z)
    end
    local function world_up()
        local u = cam.tr:call("get_WorldMatrix")[1]
        return Vector3f.new(u.x, u.y, u.z)
    end
    local function dist(a, b) return math.sqrt((a.x - b.x) ^ 2 + (a.y - b.y) ^ 2 + (a.z - b.z) ^ 2) end
    local function fmt3(v) return string.format("(%.4f, %.4f, %.4f)", v.x, v.y, v.z) end

    local function primary_transform()
        local c = sdk.get_primary_camera()
        local go = c and c:call("get_GameObject")
        return go and go:call("get_Transform")
    end

    -- Each camera counts its own hook_update callbacks: the hook of a camera the test measured before a switch stays
    -- installed and must not count for the new one.
    local function find_camera()
        local tr = primary_transform()
        if tr == nil then return false end
        tr:add_ref()
        local c = { tr = tr, addr = tr:get_address(), hits = 0 }
        tr:hook_update(function() c.hits = c.hits + 1 end)
        cam = c
        return true
    end

    local function post_key(vk, down)
        local ok, why = rftest_post_key(vk, down)
        if not ok then error(string.format("rftest_post_key(0x%X, %s): %s", vk, tostring(down), tostring(why)), 0) end
    end

    -- Steps by frame from `start`: FreeCam on (F13), HOLD_FRAMES without a key (FreeCam holds the camera still), then
    -- MOVE_FRAMES with F14 held (the camera moves up, along its own up axis, every frame), then F14 up and FreeCam off.
    -- `switches` lists the steps at which the primary camera changed in earlier runs of the sequence.
    local s, switches = { since = 0 }, {}
    S:frame_test("FreeCam moves the camera's world position every frame while its move key is held", function(frame)
        if s.start == nil then
            if rftest_post_key == nil then
                moved = "rftest_post_key is missing"
                H.truthy(false, "rftest_post_key (registered by tests/plugin's rftest_plugin.dll)")
            end
            if cam == nil and not find_camera() then
                if frame - s.since >= CAMERA_BOUND then
                    moved = "no primary camera"
                    H.truthy(false, "a primary camera with a transform within " .. CAMERA_BOUND .. " frames")
                end
                return false
            end
            drive = true
            s.start = frame + 5
            return false
        end
        local t = frame - s.start
        local last = 5 + HOLD_FRAMES + MOVE_FRAMES
        -- After a switch only the toggle key's release (step 3) still runs, then FreeCam is turned off below.
        if s.err == nil and t <= last and (s.switched == nil or t <= 3) then
            local ok, err = pcall(function()
                if s.switched == nil then
                    local tr = primary_transform()
                    if tr == nil or tr:get_address() ~= cam.addr then s.switched = t end
                end
                if t == 0 then s.hits0 = cam.hits; post_key(VK_F13, true)
                elseif t == 3 then post_key(VK_F13, false)
                elseif s.switched ~= nil then -- FreeCam moves the new primary camera, not the one measured here
                elseif t == 5 then s.held_from = world_position(); s.held_changes = 0; s.prev = s.held_from
                elseif t > 5 and t <= 5 + HOLD_FRAMES then
                    local p = world_position()
                    if dist(p, s.prev) > 0 then s.held_changes = s.held_changes + 1 end
                    s.prev = p
                    if t == 5 + HOLD_FRAMES then s.move_from = p; s.up = world_up(); s.moves = 0; post_key(VK_F14, true) end
                elseif t > 5 + HOLD_FRAMES then
                    local p = world_position()
                    if dist(p, s.prev) > 0 then s.moves = s.moves + 1; s.last_move = t - 5 - HOLD_FRAMES end
                    s.prev = p
                end
            end)
            if not ok then s.err = tostring(err) end
            if ok and t < last then return false end
        end
        -- Move key up and FreeCam off (F13 held 3 frames) before any assertion, so the follow test starts with
        -- FreeCam off whatever happened here.
        if s.off == nil then
            s.off = frame
            pcall(post_key, VK_F14, false)
            pcall(post_key, VK_F13, true)
            return false
        end
        if frame < s.off + 3 then return false end
        pcall(post_key, VK_F13, false)
        if frame < s.off + 6 then return false end
        -- The follow test takes the camera over from here: it must still be the primary camera.
        if s.err == nil and s.switched == nil then
            local ok, tr = pcall(primary_transform)
            if not ok then s.err = tostring(tr)
            elseif tr == nil or tr:get_address() ~= cam.addr then s.switched = frame - s.start end
        end
        if s.err == nil and s.switched ~= nil then
            switches[#switches + 1] = string.format("step %d (move key held at steps %d-%d, FreeCam off at %d)",
                s.switched, 6 + HOLD_FRAMES, last, frame - s.start)
            if #switches > MAX_SWITCHES then
                drive = nil
                moved = "the primary camera kept changing"
                H.truthy(false, string.format("a primary camera that stays the same for the whole sequence within %d "
                    .. "tries (it changed at %s)", MAX_SWITCHES + 1, table.concat(switches, ", ")))
            end
            cam, s = nil, { since = frame }
            return false
        end
        drive = nil
        moved = s.err or true
        if s.err then error(s.err, 0) end
        local p = s.prev
        local d = Vector3f.new(p.x - s.move_from.x, p.y - s.move_from.y, p.z - s.move_from.z)
        local along_up = d.x * s.up.x + d.y * s.up.y + d.z * s.up.z
        local detail = string.format("camera's hook_update callbacks since FreeCam was turned on %d; world position "
            .. "changed in %d of %d frames without a key, then in %d of %d frames with the move key held (last at frame "
            .. "%s), from %s to %s (%.4f along the camera's up axis)", cam.hits - s.hits0, s.held_changes, HOLD_FRAMES,
            s.moves, MOVE_FRAMES, tostring(s.last_move), fmt3(s.move_from), fmt3(p), along_up)
        if #switches > 0 then
            detail = detail .. string.format("; sequence restarted after the primary camera changed at %s",
                table.concat(switches, ", "))
        end
        H.eq(s.held_changes, 0, "frames the camera moved while FreeCam held it without a key (" .. detail .. ")")
        H.truthy(s.moves >= MOVE_FRAMES * 3 // 4, "the camera moved in most frames with the move key held (" .. detail .. ")")
        H.truthy(along_up > 0 and along_up >= 0.9 * dist(p, s.move_from), "the camera moved along its up axis (" .. detail .. ")")
        return detail
    end)

    -- After FreeCam is turned off, the test moves the camera itself, one step a frame: the engine must update the
    -- transform again (its hook_update callback runs), and its world position must be the position the camera had when
    -- the update ran (the test's, or the game's when the game puts its own back), not one FreeCam left behind.
    local f = {}
    S:frame_test("the camera's transform is updated again after FreeCam is turned off", function(frame)
        if moved == nil then return false end
        if moved ~= true then H.truthy(false, "the FreeCam movement test ran its sequence (" .. tostring(moved) .. ")") end
        if f.base == nil then
            f.base, f.hits0, f.matches, f.step, f.first = world_position(), cam.hits, 0, 0, frame
            f.want = Vector3f.new(f.base.x, f.base.y + 0.01, f.base.z)
            drive = f.want
            cam.lock_pos = nil
            return false
        end
        local p, lock = world_position(), cam.lock_pos
        cam.lock_pos = nil
        if lock ~= nil and dist(p, lock) < 1e-3 then f.matches = f.matches + 1 end
        f.step = f.step + 1
        f.last, f.last_lock = p, lock
        if f.step < FOLLOW_FRAMES then
            f.want = Vector3f.new(f.base.x, f.base.y + 0.01 * (f.step + 1), f.base.z)
            drive = f.want
            return false
        end
        drive = f.base
        if frame < f.first + FOLLOW_FRAMES + 2 then return false end
        drive = nil
        local detail = string.format("over %d frames: camera's hook_update callbacks %d, world position at the camera's "
            .. "position before the transform update in %d frames (last: set %s, before the update %s, world %s)",
            FOLLOW_FRAMES, cam.hits - f.hits0, f.matches, fmt3(f.want), f.last_lock and fmt3(f.last_lock) or "not read",
            fmt3(f.last))
        H.truthy(cam.hits - f.hits0 >= FOLLOW_FRAMES - 5, "the engine updated the camera's transform (" .. detail .. ")")
        H.truthy(f.matches >= FOLLOW_FRAMES - 5, "the camera's world position followed its position (" .. detail .. ")")
        return detail
    end)
end

-------------------------------------------------------------------------------------------------------------------
-- draw.sphere / draw.capsule when the camera's up vector can't be found. get_camera_up() looks up the camera's
-- GameObject, its transform, the transform's joints and the first joint, and has to give up (the shape isn't drawn)
-- when one of them is null. It wrote `std::nullopt;` without `return`, so it went on with the null.
-- REFramework calls via.Transform.get_GameObject and get_Joints through their function pointers, so the test's hooks
-- replace REFramework's own calls while the test draws: get_Joints returns null or an empty via.Joint[] (whose
-- element 0 is null), get_GameObject returns null or a GameObject whose transform field is null. The step an
-- unfixed build takes next with the null is a hooked method too (get_Joints on the transform, System.Array.GetLength
-- on the array, via.Joint.get_Rotation on the joint): its hook counts the call and skips the original, so the
-- unfixed build fails on that count instead of running engine code on a null object.
-- A null GameObject is different: REFramework reads the transform field itself, so no hook can stop it, and an
-- unfixed build takes an access violation there (REFramework is built with /EHa, so sol is expected to turn it into
-- a Lua error). That case runs after every other last test has finished.
-- Both are last tests: game code calls the hooked methods too, and every call runs the Lua hooks for the rest of the
-- session. Their pass details count the calls the hooks passed through since they were installed.
-------------------------------------------------------------------------------------------------------------------
do
    local transform_t = sdk.find_type_definition("via.Transform")
    local get_go = transform_t:get_method("get_GameObject")
    local get_joints = transform_t:get_method("get_Joints")
    local get_length = sdk.find_type_definition("System.Array"):get_method("GetLength")
    local get_rotation = sdk.find_type_definition("via.Joint"):get_method("get_Rotation")
    local NULL_GO, NO_TRANSFORM = "null GameObject", "GameObject without a transform"
    local NULL_JOINTS, NO_JOINT = "null joints array", "empty joints array"
    local armed_tid, mode, run, installed_frame = nil, nil, nil, nil
    local passed = { get_GameObject = 0, get_Joints = 0, GetLength = 0, get_Rotation = 0 }

    local function ours() return armed_tid ~= nil and thread.get_id() == armed_tid end
    local function is_null(p) return sdk.to_int64(p) == 0 end

    local function install_hooks()
        -- Only the first get_GameObject call is replaced: an unfixed build that went on draws with the real camera.
        sdk.hook(get_go, function(args)
            if ours() and (mode == NULL_GO or mode == NO_TRANSFORM) and not run.go_replaced then
                run.go_replaced, run.go_pending = true, true
                return sdk.PreHookResult.SKIP_ORIGINAL
            end
            passed.get_GameObject = passed.get_GameObject + 1
        end, function(retval)
            if not (ours() and run.go_pending) then return retval end
            run.go_pending = false
            return sdk.to_ptr(mode == NULL_GO and 0 or run.fake_go)
        end)
        sdk.hook(get_joints, function(args)
            if ours() and is_null(args[2]) then
                run.joints_on_null, run.joints_pending = run.joints_on_null + 1, true
                return sdk.PreHookResult.SKIP_ORIGINAL
            end
            if ours() and (mode == NULL_JOINTS or mode == NO_JOINT) then
                run.joints_replaced, run.joints_pending = run.joints_replaced + 1, true
                return sdk.PreHookResult.SKIP_ORIGINAL
            end
            passed.get_Joints = passed.get_Joints + 1
        end, function(retval)
            if not (ours() and run.joints_pending) then return retval end
            run.joints_pending = false
            return sdk.to_ptr(mode == NO_JOINT and run.empty:get_address() or 0)
        end)
        sdk.hook(get_length, function(args)
            if ours() and is_null(args[2]) then
                run.length_on_null, run.length_pending = run.length_on_null + 1, true
                return sdk.PreHookResult.SKIP_ORIGINAL
            end
            passed.GetLength = passed.GetLength + 1
        end, function(retval)
            if not (ours() and run.length_pending) then return retval end
            run.length_pending = false
            return sdk.to_ptr(0)
        end)
        -- A struct return: args[1] is the return buffer, args[3] the joint.
        sdk.hook(get_rotation, function(args)
            if ours() and is_null(args[3]) then
                run.rotation_on_null, run.rotation_buffer = run.rotation_on_null + 1, sdk.to_int64(args[1])
                return sdk.PreHookResult.SKIP_ORIGINAL
            end
            passed.get_Rotation = passed.get_Rotation + 1
        end, function(retval)
            if not (ours() and run.rotation_buffer ~= nil) then return retval end
            local buffer = run.rotation_buffer
            run.rotation_buffer = nil
            return sdk.to_ptr(buffer)
        end)
    end

    -- Color 0 (transparent) and no outline: an unfixed build that goes on draws nothing visible.
    local draws = {
        { "draw.sphere", function() draw.sphere(Vector3f.new(0, 0, 0), 1.0, 0, false) end },
        { "draw.capsule", function() draw.capsule(Vector3f.new(0, 0, 0), Vector3f.new(0, 1, 0), 1.0, 0, false) end },
    }

    local function run_case(case_mode, setup)
        for _, d in ipairs(draws) do
            local label = d[1] .. ", " .. case_mode
            run = { joints_replaced = 0, joints_on_null = 0, length_on_null = 0, rotation_on_null = 0 }
            setup(run)
            mode, armed_tid = case_mode, thread.get_id()
            local ok, err = pcall(d[2])
            mode, armed_tid = nil, nil
            H.truthy(ok, label .. ": raised " .. tostring(err))
            if case_mode == NULL_GO or case_mode == NO_TRANSFORM then
                H.truthy(run.go_replaced, label .. ": the get_GameObject hook replaced REFramework's call")
            else
                H.truthy(run.joints_replaced > 0, label .. ": the get_Joints hook replaced REFramework's call")
            end
            H.eq(run.joints_on_null, 0, label .. ": via.Transform.get_Joints calls on the null transform")
            H.eq(run.length_on_null, 0, label .. ": System.Array.GetLength calls on the null joints array")
            H.eq(run.rotation_on_null, 0, label .. ": via.Joint.get_Rotation calls on the null joint")
        end
    end

    local function need_camera()
        H.truthy(sdk.get_primary_camera(), "sdk.get_primary_camera() (without a camera get_camera_up returns before "
            .. "the calls this test replaces)")
    end

    local function passed_through(frame)
        return string.format("calls the hooks passed through in the %d frames since they were installed: "
            .. "get_GameObject %d, get_Joints %d, System.Array.GetLength %d, via.Joint.get_Rotation %d",
            frame, passed.get_GameObject, passed.get_Joints, passed.GetLength, passed.get_Rotation)
    end

    S:last_frame_test("draw.sphere / draw.capsule draw nothing when the camera's transform or joints are missing", function(frame)
        if frame == 1 then
            H.truthy(get_go, "via.Transform.get_GameObject (get_camera_up calls it)")
            H.truthy(get_joints, "via.Transform.get_Joints (get_camera_up calls it)")
            H.truthy(get_length, "System.Array.GetLength (get_camera_up calls it on the joints array)")
            H.truthy(get_rotation, "via.Joint.get_Rotation (get_camera_up calls it on the first joint)")
            install_hooks()
            installed_frame = S.frame
            return false
        end
        if frame < 3 then return false end
        need_camera()

        run_case(NULL_JOINTS, function() end)
        run_case(NO_JOINT, function(r)
            r.empty = H.truthy(sdk.create_managed_array("via.Joint", 0), "create_managed_array(via.Joint, 0)")
        end)
        -- The fake GameObject starts 0x40 bytes into a new System.Byte[0x100], inside its zeroed data (the array
        -- header is 0x20 or 0x30 bytes), so the transform field REFramework reads (at 0x18 or 0x20) is 0.
        run_case(NO_TRANSFORM, function(r)
            r.fake_array = H.truthy(sdk.create_managed_array("System.Byte", 0x100), "create_managed_array(System.Byte, 0x100)")
            for off = 0x40, 0x78, 8 do H.eq(r.fake_array:read_qword(off), 0, string.format("fake GameObject bytes at 0x%X", off)) end
            r.fake_go = r.fake_array:get_address() + 0x40
        end)

        return passed_through(S.frame - installed_frame)
    end)

    local NULL_GO_TEST = "draw.sphere / draw.capsule draw nothing when the camera's GameObject is null"
    S:last_frame_test(NULL_GO_TEST, function(frame)
        -- An unfixed build takes an access violation here: wait until no other last test is still pending (but the
        -- require-in-a-coroutine test, which waits for this one).
        for _, r in ipairs(S.results) do
            if r.name ~= NULL_GO_TEST and r.name ~= REQUIRE_CO_TEST and tostring(r.detail):sub(1, 8) == "pending:" then return false end
        end
        H.truthy(installed_frame, "hooks installed by the transform/joints test")
        need_camera()
        run_case(NULL_GO, function() end)
        return passed_through(S.frame - installed_frame)
    end)
end

S:finish()
