-- rftest API suite: checks that the documented Lua API (reframework-book/src/api) behaves as documented.
-- Game-agnostic: uses only System.*, via.* types present in every RE Engine game, so it can be run over every
-- supported game. Expected result on a healthy build: every test PASSES (SKIP only where a game lacks something).
-- See tests/README.md.

local H = require("rftest.harness")
local S = H.suite("api")

local function tdef(name) return H.truthy(sdk.find_type_definition(name), name) end

-------------------------------------------------------------------------------------------------------------------
-- reframework / re / log / thread
-------------------------------------------------------------------------------------------------------------------
S:test("reframework info", function()
    H.eq(type(reframework:get_game_name()), "string", "get_game_name")
    H.ne(reframework:get_game_name(), "", "get_game_name")
    H.eq(type(reframework:get_version_string()), "string", "get_version_string")
    H.eq(type(reframework:get_commit_hash()), "string", "get_commit_hash")
    H.eq(type(reframework:is_drawing_ui()), "boolean", "is_drawing_ui")
    H.eq(reframework:is_key_down(-1), false, "is_key_down(-1)")
    H.eq(reframework:is_key_down(256), false, "is_key_down(256)")
end)

S:test("log functions accept strings", function()
    log.info("[rftest] api: log.info"); log.warn("[rftest] api: log.warn"); log.debug("[rftest] api: log.debug")
end)

S:test("thread ids", function()
    H.eq(math.type(thread.get_id()), "integer", "thread.get_id")
    H.eq(type(thread.get_hash()), "number", "thread.get_hash") -- size_t: large values arrive as floats
end)

do
    local counts = { frame = 0, pre_update = 0, update = 0 }
    re.on_frame(function() counts.frame = counts.frame + 1 end)
    re.on_pre_application_entry("UpdateBehavior", function() counts.pre_update = counts.pre_update + 1 end)
    re.on_application_entry("UpdateBehavior", function() counts.update = counts.update + 1 end)
    S:frame_test("re.on_frame / on_pre_application_entry / on_application_entry fire", function(frame)
        if frame < 30 then return false end
        H.truthy(counts.frame >= 29, "on_frame count " .. counts.frame)
        H.truthy(counts.pre_update > 0, "on_pre_application_entry(UpdateBehavior) count " .. counts.pre_update)
        H.truthy(counts.update > 0, "on_application_entry(UpdateBehavior) count " .. counts.update)
        return true
    end)

    local saved = false
    re.on_config_save(function() saved = true end)
    S:frame_test("re.on_config_save fires after reframework:save_config()", function(frame)
        if frame == 1 then reframework:save_config() end
        return saved
    end)
end

-------------------------------------------------------------------------------------------------------------------
-- json / fs / io
-------------------------------------------------------------------------------------------------------------------
S:test("json string round trip", function()
    local src = { int = 42, float = 1.5, neg = -7, str = "h\195\169llo", yes = true, no = false, list = { 1, 2, 3 }, nested = { a = { b = "c" } } }
    local back = H.truthy(json.load_string(json.dump_string(src)), "load_string")
    H.eq(back.int, 42); H.eq(back.float, 1.5); H.eq(back.neg, -7); H.eq(back.str, src.str)
    H.eq(back.yes, true); H.eq(back.no, false); H.eq(#back.list, 3); H.eq(back.list[3], 3); H.eq(back.nested.a.b, "c")
end)

S:test("json.load_string of invalid JSON returns nil", function()
    H.eq(json.load_string("{not json"), nil)
end)

S:test("json file round trip and indent", function()
    H.eq(json.dump_file("rftest\\scratch\\api.json", { k = "v", n = 3 }, 2), true, "dump_file")
    local back = H.truthy(json.load_file("rftest\\scratch\\api.json"), "load_file")
    H.eq(back.k, "v"); H.eq(back.n, 3)
    H.eq(json.load_file("rftest\\scratch\\no_such.json"), nil, "missing file")
end)

S:test("json rejects parent-directory paths", function()
    H.eq(json.dump_file("..\\rftest_parent.json", {}), false, "dump_file('..')")
    H.raises(function() json.load_file("..\\re2_framework_log.txt") end, "load_file('..')")
end)

S:test("fs.write / fs.read / fs.glob", function()
    fs.write("rftest\\scratch\\glob_a.txt", "A")
    fs.write("rftest\\scratch\\glob_b.txt", "BB")
    H.eq(fs.read("rftest\\scratch\\glob_b.txt"), "BB", "fs.read")
    local found = {}
    for _, p in ipairs(fs.glob([[rftest\\scratch\\glob_.*\.txt]])) do found[p:match("[^\\/]+$")] = true end
    H.truthy(found["glob_a.txt"] and found["glob_b.txt"], "glob found both files")
end)

S:test("fs rejects parent-directory and absolute paths", function()
    H.raises(function() fs.read("..\\re2_framework_log.txt") end, "fs.read('..')")
    H.raises(function() fs.write("C:\\rftest_abs.txt", "x") end, "fs.write('C:\\\\...')")
end)

S:test("io.open / write / lines / read", function()
    local f = H.truthy(io.open("rftest\\scratch\\io.txt", "w"), "io.open w")
    f:write("one\n", "two\n"); f:close()
    local lines = {}
    for l in io.lines("rftest\\scratch\\io.txt") do lines[#lines + 1] = l end
    H.eq(#lines, 2, "line count"); H.eq(lines[2], "two")
    local r = H.truthy(io.open("rftest\\scratch\\io.txt", "r"), "io.open r")
    H.eq(r:read("a"), "one\ntwo\n"); r:close()
    H.raises(function() io.open("..\\rftest_parent.txt", "w") end, "io.open('..')")
end)

S:test("unsafe os/io functions are removed", function()
    H.eq(io.popen, nil, "io.popen")
    H.eq(os.execute, nil, "os.execute")
    H.eq(os.remove, nil, "os.remove")
    H.eq(os.rename, nil, "os.rename")
end)

-------------------------------------------------------------------------------------------------------------------
-- Type database
-------------------------------------------------------------------------------------------------------------------
S:test("sdk.get_tdb_version / game_namespace", function()
    H.truthy(sdk.get_tdb_version() > 0, "tdb version")
    H.eq(type(sdk.game_namespace("x")), "string", "game_namespace")
end)

S:test("find_type_definition", function()
    local s = tdef("System.String")
    H.eq(s:get_full_name(), "System.String"); H.eq(s:get_name(), "String"); H.eq(s:get_namespace(), "System")
    H.eq(s:is_value_type(), false, "String is_value_type")
    H.eq(s:get_parent_type():get_full_name(), "System.Object", "String parent")
    H.truthy(s:is_a("System.Object"), "String is_a Object")
    H.eq(s:is_a("System.Int32"), false, "String is_a Int32")
    local i = tdef("System.Int32")
    H.eq(i:is_value_type(), true, "Int32 is_value_type")
    H.eq(i:get_valuetype_size(), 4, "Int32 valuetype size")
    H.eq(sdk.find_type_definition("rftest.NoSuchType"), nil, "missing type")
end)

S:test("methods: lookup, signature, enumeration", function()
    local s = tdef("System.String")
    local m = H.truthy(s:get_method("Substring(System.Int32, System.Int32)"), "Substring(Int32, Int32)")
    H.eq(m:get_name(), "Substring"); H.eq(m:get_num_params(), 2); H.eq(m:is_static(), false)
    H.eq(m:get_return_type():get_full_name(), "System.String", "return type")
    local pts = m:get_param_types()
    H.eq(#pts, 2); H.eq(pts[1]:get_full_name(), "System.Int32")
    H.eq(#m:get_param_names(), 2, "param names")
    H.eq(m:get_declaring_type():get_full_name(), "System.String", "declaring type")
    H.ne(sdk.to_int64(m:get_function()), 0, "function pointer")
    H.truthy(#s:get_methods() > 10, "String has methods")
    H.truthy(tdef("System.Math"):get_method("Max(System.Int32, System.Int32)"):is_static(), "Math.Max is static")
end)

S:test("fields: lookup and offsets (via.vec3)", function()
    local v = tdef("via.vec3")
    H.eq(v:is_value_type(), true)
    local names = {}
    for _, f in ipairs(v:get_fields()) do if not f:is_static() then names[f:get_name()] = f end end
    H.truthy(names.x and names.y and names.z, "x, y, z fields")
    H.eq(v:get_field("y"):get_offset_from_fieldptr(), 4, "y offset")
    H.eq(v:get_field("z"):get_offset_from_fieldptr(), 8, "z offset")
    H.eq(v:get_field("x"):get_type():get_full_name(), "System.Single", "x type")
end)

S:test("sdk.typeof returns a runtime type", function()
    local t = H.truthy(sdk.typeof("System.String"), "typeof")
    H.truthy(H.type_name(t):find("RuntimeType", 1, true), "typeof type name " .. tostring(H.type_name(t)))
end)

-------------------------------------------------------------------------------------------------------------------
-- Managed objects, strings, arrays, boxing
-------------------------------------------------------------------------------------------------------------------
S:test("managed strings: create, call, convert", function()
    local s = H.truthy(sdk.create_managed_string("RfTest"), "create_managed_string")
    H.eq(H.type_name(s), "System.String")
    H.eq(s:call("ToUpper"), "RFTEST", "ToUpper")
    H.eq(s:call("get_Length"), 6, "get_Length")
    H.eq(s:call("Substring(System.Int32, System.Int32)", 1, 3), "fTe", "Substring(1, 3)")
    H.eq(s:call("Contains(System.String)", "Te"), true, "Contains")
    H.eq(s:call("IndexOf(System.String)", "Te"), 2, "IndexOf")
end)

S:test("method call via REMethodDefinition (instance and static)", function()
    local s = sdk.create_managed_string("abc")
    H.eq(tdef("System.String"):get_method("ToUpper"):call(s), "ABC", "instance call")
    H.eq(tdef("System.Math"):get_method("Max(System.Int32, System.Int32)"):call(nil, 3, 7), 7, "Math.Max")
    H.near(tdef("System.Math"):get_method("Sqrt(System.Double)"):call(nil, 6.25), 2.5, 1e-9, "Math.Sqrt(Double)")
end)

S:test("object addresses round trip", function()
    local s = sdk.create_managed_string("addr")
    local addr = s:get_address()
    H.eq(math.type(addr), "integer")
    H.eq(sdk.is_managed_object(addr), true, "is_managed_object(addr)")
    local back = H.truthy(sdk.to_managed_object(addr), "to_managed_object")
    H.eq(back:get_address(), addr, "same object")
    H.eq(sdk.is_managed_object(0), false, "is_managed_object(0)")
    H.eq(sdk.to_managed_object(0), nil, "to_managed_object(0)")
end)

S:test("managed arrays", function()
    local a = H.truthy(sdk.create_managed_array("System.Int32", 5), "create_managed_array")
    H.eq(a:get_size(), 5, "size")
    H.eq(H.type_name(a), "System.Int32[]", "array type")
    local strs = sdk.create_managed_array("System.String", 2)
    strs[0] = sdk.create_managed_string("first")
    H.eq(strs[0]:call("ToString"), "first", "string element")
    H.eq(#strs:get_elements(), 2, "get_elements")
    H.raises(function() sdk.create_managed_array("System.Int32", -1) end, "negative length")
end)

S:test("boxed primitives", function()
    H.eq(H.type_name(sdk.create_int32(5)), "System.Int32")
    H.eq(H.type_name(sdk.create_single(1.5)), "System.Single")
    H.eq(H.type_name(sdk.create_double(1.5)), "System.Double")
    H.eq(H.type_name(sdk.create_uint64(1)), "System.UInt64")
    H.eq(H.type_name(sdk.create_byte(1)), "System.Byte")
end)

S:test("pointer conversions", function()
    H.eq(sdk.to_int64(sdk.to_ptr(123456789)), 123456789)
    H.eq(sdk.to_int64(sdk.to_ptr(-1)), -1, "negative integer")
    -- Floats convert to the nearest integer (hooks return computed integers this way, e.g. to_ptr(x / 2)).
    H.eq(sdk.to_int64(sdk.to_ptr(6 / 2)), 3, "to_ptr(6 / 2)")
    H.eq(sdk.to_float(sdk.float_to_ptr(1.5)), 1.5)
    H.eq(sdk.to_int64(sdk.to_ptr(true)), 1)
end)

-------------------------------------------------------------------------------------------------------------------
-- ValueType / MemoryView
-------------------------------------------------------------------------------------------------------------------
S:test("ValueType fields and memory", function()
    local v = ValueType.new(tdef("via.vec3"))
    v:set_field("x", 1.5); v.y = 2.5; v:set_field("z", -3)
    H.eq(v:get_field("x"), 1.5, "x"); H.eq(v.y, 2.5, "y"); H.eq(v.z, -3, "z")
    H.eq(v:read_float(4), 2.5, "read_float(4)")
    v:write_float(0, 9.0)
    H.eq(v.x, 9.0, "x after write_float")
    H.eq(H.type_name(v), "via.vec3")
    H.ne(v:get_address(), 0, "address")
end)

S:test("ValueType method call", function()
    local g = ValueType.new(tdef("System.Guid"))
    for i = 0, 15 do g:write_byte(i, i) end
    local str = g:call("ToString()")
    -- Guid layout: Data1 (Int32), Data2 and Data3 (Int16) little-endian, then 8 bytes in order.
    H.eq(str, "03020100-0504-0706-0809-0a0b0c0d0e0f", "Guid.ToString of bytes 00..0f")
end)

-------------------------------------------------------------------------------------------------------------------
-- Call variants: parameter counts, types and orders. Every signature below exists in re7, re2, ggr, mhrise, dd2, re9
-- and gs456 (scan of 2026-11-17); a game without one SKIPs that test.
-------------------------------------------------------------------------------------------------------------------
local function method(tn, sig)
    local t = sdk.find_type_definition(tn)
    local m = t and t:get_method(sig)
    if m == nil then H.skip(tn .. "." .. sig .. " is not in this game") end
    return m
end

local function scall(tn, sig, ...) return method(tn, sig):call(nil, ...) end

local function string_array(...)
    local values = { ... }
    local arr = sdk.create_managed_array("System.String", #values)
    for i, v in ipairs(values) do arr[i - 1] = sdk.create_managed_string(v) end
    return arr
end

-- A method declared on a reference type (System.Enum), called on a boxed value: `this` must stay the object, not
-- its data (before TDB 74 calls on a value type's own methods pass the data instead).
S:test("boxed enum calls a method System.Enum declares (DayOfWeek.ToString)", function()
    local to_object = method("System.Enum", "ToObject(System.Type, System.Int32)")
    local o = to_object:call(nil, sdk.typeof("System.DayOfWeek"), 1)
    H.eq(H.type_name(o), "System.DayOfWeek")
    H.eq(o:call("ToString()"), "Monday", "ToString")
end)

-- The same call through a ValueType (no object header of its own). Before TDB 74 a value type's own methods take its
-- data as `this`; this one is declared on System.Enum, a reference type, so it must get a box.
S:test("ValueType enum calls a method System.Enum declares (DayOfWeek.ToString)", function()
    local v = ValueType.new(tdef("System.DayOfWeek"))
    v:write_dword(0, 1)
    H.eq(v:call("ToString()"), "Monday", "ToString")
end)

S:test("3 integer parameters (Int32, Int64, UInt32)", function()
    H.eq(scall("via.math", "clamp(System.Int32, System.Int32, System.Int32)", 15, 0, 10), 10, "clamp(15, 0, 10)")
    H.eq(scall("via.math", "clamp(System.Int32, System.Int32, System.Int32)", -3, 0, 10), 0, "clamp(-3, 0, 10)")
    H.eq(scall("via.math", "clamp(System.Int64, System.Int64, System.Int64)", 1 << 40, 0, 1 << 35), 1 << 35, "Int64 clamp")
    H.eq(scall("via.math", "clamp(System.Int64, System.Int64, System.Int64)", -(1 << 40), -(1 << 36), 0), -(1 << 36), "Int64 negative clamp")
    H.eq(scall("via.math", "clamp(System.UInt32, System.UInt32, System.UInt32)", 5, 1, 3), 3, "UInt32 clamp")
end)

S:test("3 floating-point parameters (Single, Double)", function()
    H.eq(scall("via.math", "clamp(System.Single, System.Single, System.Single)", 1.5, 0.0, 1.0), 1.0, "Single clamp high")
    H.eq(scall("via.math", "clamp(System.Single, System.Single, System.Single)", 0.25, 0.0, 1.0), 0.25, "Single clamp inside")
    H.near(scall("via.math", "lerp(System.Single, System.Single, System.Single)", 10.0, 20.0, 0.25), 12.5, 1e-5, "Single lerp")
    H.near(scall("via.math", "inverseLerp(System.Single, System.Single, System.Single)", 10.0, 20.0, 15.0), 0.5, 1e-5, "inverseLerp")
    H.eq(scall("via.math", "clamp(System.Double, System.Double, System.Double)", 2.5, -1.0, 2.0), 2.0, "Double clamp")
    H.near(scall("via.math", "lerp(System.Double, System.Double, System.Double)", -1.0, 1.0, 0.75), 0.5, 1e-12, "Double lerp")
end)

S:test("Single parameters by value and Single returns", function()
    H.eq(scall("System.Math", "Max(System.Single, System.Single)", 1.5, -2.5), 1.5, "Max")
    H.eq(scall("System.Math", "Min(System.Single, System.Single)", 1.5, -2.5), -2.5, "Min")
    H.eq(sdk.create_single(1.5):call("CompareTo(System.Single)", 2.0), -1, "boxed Single.CompareTo(Single)")
end)

S:test("64-bit integer parameters and returns", function()
    H.eq(scall("System.Convert", "ToInt64(System.Double)", 1099511627776.0), 1099511627776, "ToInt64(2^40)")
    H.eq(scall("System.Convert", "ToDouble(System.Int64)", -(1 << 53)), -9007199254740992.0, "ToDouble(Int64 -2^53)")
    H.eq(scall("System.Convert", "ToDouble(System.UInt64)", -1), 18446744073709551615.0, "ToDouble(UInt64 max)")
end)

S:test("Boolean parameter after two strings", function()
    H.eq(scall("System.String", "Compare(System.String, System.String, System.Boolean)", "abc", "ABC", true), 0, "ignoreCase = true")
    H.ne(scall("System.String", "Compare(System.String, System.String, System.Boolean)", "abc", "ABC", false), 0, "ignoreCase = false")
end)

S:test("Char parameters (Replace)", function()
    method("System.String", "Replace(System.Char, System.Char)")
    H.eq(sdk.create_managed_string("a.b.c"):call("Replace(System.Char, System.Char)", 46, 45), "a-b-c", "Replace('.', '-')")
end)

S:test("Int32 + Char parameters (PadLeft)", function()
    method("System.String", "PadLeft(System.Int32, System.Char)")
    H.eq(sdk.create_managed_string("ab"):call("PadLeft(System.Int32, System.Char)", 5, 42), "***ab", "PadLeft(5, '*')")
end)

S:test("enum parameter (StringComparison)", function()
    method("System.String", "Equals(System.String, System.StringComparison)")
    local s = sdk.create_managed_string("abc")
    H.eq(s:call("Equals(System.String, System.StringComparison)", "ABC", 5), true, "OrdinalIgnoreCase")
    H.eq(s:call("Equals(System.String, System.StringComparison)", "ABC", 4), false, "Ordinal")
end)

S:test("4 string parameters", function()
    H.eq(scall("System.String", "Concat(System.String, System.String, System.String, System.String)", "a", "b", "c", "d"), "abcd")
end)

S:test("string + 3 boxed object parameters", function()
    H.eq(scall("System.String", "Format(System.String, System.Object, System.Object, System.Object)", "{0}-{1}-{2}",
        sdk.create_int32(1), sdk.create_managed_string("x"), sdk.create_int32(3)), "1-x-3")
end)

S:test("4 parameters: array, object, Int32, Int32", function()
    local arr = string_array("a", "b", "c", "d")
    H.eq(scall("System.Array", "IndexOf(System.Array, System.Object, System.Int32, System.Int32)", arr, arr[2], 1, 3), 2,
        "IndexOf(arr, arr[2], 1, 3)")
    H.eq(scall("System.Array", "IndexOf(System.Array, System.Object, System.Int32, System.Int32)", arr, arr[0], 1, 3), -1,
        "IndexOf outside the range")
end)

S:test("5 parameters: array, Int32, array, Int32, Int32", function()
    local src = string_array("a", "b", "c", "d")
    local dst = string_array("w", "x", "y", "z")
    scall("System.Array", "Copy(System.Array, System.Int32, System.Array, System.Int32, System.Int32)", src, 1, dst, 2, 2)
    H.eq(dst[0]:call("ToString"), "w"); H.eq(dst[1]:call("ToString"), "x")
    H.eq(dst[2]:call("ToString"), "b"); H.eq(dst[3]:call("ToString"), "c")
end)

S:test("struct parameters and struct returns (via.vec2/vec3, Quaternion, mat4)", function()
    local v = scall("via.vec3", "op_Addition(via.vec3, via.vec3)", Vector3f.new(1, 2, 3), Vector3f.new(4, 5, 6))
    H.eq(v.x, 5); H.eq(v.y, 7); H.eq(v.z, 9)
    local m = scall("via.vec3", "op_Multiply(via.vec3, System.Single)", Vector3f.new(1, 2, 3), 2.0)
    H.eq(m.x, 2); H.eq(m.z, 6)
    local m2 = scall("via.vec2", "op_Multiply(via.vec2, System.Single)", Vector2f.new(3, 4), 0.5)
    H.eq(m2.x, 1.5); H.eq(m2.y, 2)
    H.eq(scall("via.vec3", "op_Equality(via.vec3, via.vec3)", Vector3f.new(1, 2, 3), Vector3f.new(1, 2, 3)), true, "op_Equality")
    H.eq(scall("via.vec3", "op_Equality(via.vec3, via.vec3)", Vector3f.new(1, 2, 3), Vector3f.new(1, 2, 4)), false, "op_Equality")
    local half = math.sqrt(0.5)
    local q = scall("via.Quaternion", "op_Multiply(via.Quaternion, via.Quaternion)", Quaternion.identity(), Quaternion.new(half, 0, 0, half))
    H.near(q.w, half, 1e-6, "Quaternion op_Multiply w"); H.near(q.z, half, 1e-6, "Quaternion op_Multiply z")
    local t = Matrix4x4f.new(1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 5, 6, 7, 1)
    local p = scall("via.mat4", "op_Multiply(via.mat4, via.mat4)", Matrix4x4f.identity(), t)
    H.eq(p[3].x, 5, "mat4 op_Multiply translation x"); H.eq(p[3].z, 7, "mat4 op_Multiply translation z")
end)

S:test("ValueType instance call with Int32 + Single", function()
    method("via.vec3", "set_Item(System.Int32, System.Single)") -- skips where via.vec3 has no set_Item (starforce)
    local v = ValueType.new(tdef("via.vec3"))
    v:call("set_Item(System.Int32, System.Single)", 1, 2.5)
    v:call("set_Item(System.Int32, System.Single)", 2, -4.0)
    H.eq(v.x, 0, "x untouched"); H.eq(v.y, 2.5, "y"); H.eq(v.z, -4.0, "z")
end)

-------------------------------------------------------------------------------------------------------------------
-- Primitive arguments. A parameter that takes a primitive (Boolean, Char, SByte, Byte, Int16, UInt16, Int32, UInt32,
-- Int64, UInt64, Single, Double) or an enum by value gets the value itself, however the script passes it: a Lua
-- number or boolean, a ValueType of that type, a ValueType of another numeric type (converted like a Lua number), or
-- a boxed value (from sdk.create_*, or one the engine returned). An out parameter, a System.Object parameter and a
-- struct parameter keep their own encoding (the controls below). Each test is a matrix of rows, one call per row,
-- and its failure lists every wrong row ("<row>: got <x>, expected <y>"); its PASS detail counts the rows and names
-- the methods or types the game lacks. A row's name says how the value was passed:
--   lua     a Lua number or boolean       vt     a ValueType of the parameter's type    vt:T   a ValueType of type T
--   box     a box from sdk.create_*       box:T  a box of type T                         nil    nil
--   ebox    a box the engine made: Enum.ToObject for an enum, otherwise an element read from a one-element array
-- A ValueType or a box passed by its address hands the method the address's bits instead. Every vt/box/ebox argument
-- is made again until the bits of its address that the parameter reads differ from the value it must receive, and no
-- ValueType or box row passes +0.0 to a Single (an address's bits become +0.0 there). So no such row can pass by
-- chance, with one exception: an address is never 0, and a Boolean parameter took one as true even with its low byte
-- 0 (all six games of the first run, builds without the fix), so the Boolean true rows pass with an address too; the
-- false rows can't. Every method is a pure function of its arguments or writes only into a value the test made; a
-- call whose argument is an index or a length is made only after a ValueType and a box were seen to arrive as their
-- values on this build (an address there would be a garbage index).
-------------------------------------------------------------------------------------------------------------------
do
    local ABSENT = {}

    -- The method, or an error that run() reports as "not in this game".
    local function M(tn, sig)
        local t = sdk.find_type_definition(tn)
        local m = t and t:get_method(sig)
        if m == nil then error(setmetatable({ what = tn .. "." .. sig }, ABSENT), 0) end
        return m
    end

    local function short(tn) return (tn:gsub("^System%.", "")) end

    local function show(v)
        if math.type(v) == "integer" then
            return (v > 0xFFFF or v < -0xFFFF) and string.format("%d (0x%x)", v, v) or tostring(v)
        elseif math.type(v) == "float" then
            return string.format("%.17g", v)
        elseif type(v) == "string" then
            return string.format("%q", v)
        elseif type(v) == "userdata" then
            return "a " .. tostring(H.type_name(v))
        end
        return tostring(v)
    end

    -- Floats compare bit for bit (-0.0 is not 0.0); NaN equals NaN.
    local function same(got, want)
        if math.type(want) == "float" then
            if want ~= want then return math.type(got) == "float" and got ~= got end
            return math.type(got) == "float" and string.pack("<d", got) == string.pack("<d", want)
        end
        return got == want
    end

    -- rows: { name, call, expected }. Runs every row and fails with the list of wrong ones; returns the PASS detail.
    local function run(rows)
        local wrong, absent, named, n = {}, {}, {}, 0
        for _, r in ipairs(rows) do
            local ok, got = pcall(r[2])
            if not ok and getmetatable(got) == ABSENT then
                if not named[got.what] then named[got.what] = true; absent[#absent + 1] = got.what end
            else
                n = n + 1
                if not ok then
                    wrong[#wrong + 1] = string.format("%s: raised %s, expected %s", r[1], tostring(got):sub(1, 200), show(r[3]))
                elseif not same(got, r[3]) then
                    wrong[#wrong + 1] = string.format("%s: got %s, expected %s", r[1], show(got), show(r[3]))
                end
            end
        end
        if n == 0 then H.skip("not in this game: " .. table.concat(absent, ", ")) end
        H.truthy(#wrong == 0, string.format("%d of %d rows wrong: %s", #wrong, n, table.concat(wrong, "; ")))
        return string.format("%d rows%s", n, #absent > 0 and ("; not in this game: " .. table.concat(absent, ", ")) or "")
    end

    local WIDTH = { ["System.Boolean"] = 8, ["System.SByte"] = 8, ["System.Byte"] = 8, ["System.Char"] = 16,
        ["System.Int16"] = 16, ["System.UInt16"] = 16, ["System.Int32"] = 32, ["System.UInt32"] = 32,
        ["System.Int64"] = 64, ["System.UInt64"] = 64, ["System.StringComparison"] = 32, ["System.DateTimeKind"] = 32,
        ["System.DayOfWeek"] = 32 }
    local ENUM = { ["System.StringComparison"] = true, ["System.DateTimeKind"] = true, ["System.DayOfWeek"] = true }

    local function f32(x) return (string.unpack("<f", string.pack("<f", x))) end

    -- What a value of type tn holds for v: integers masked to the type's width, a Single rounded to float.
    local function bits(tn, v)
        if tn == "System.Single" then return f32(v) end
        if tn == "System.Double" then return v end
        if type(v) == "boolean" then v = v and 1 or 0 end
        local w = WIDTH[tn]
        return w == 64 and v or v & ((1 << w) - 1)
    end

    local function put(target, offset, tn, v)
        local w = WIDTH[tn]
        if tn == "System.Single" then target:write_float(offset, v)
        elseif tn == "System.Double" then target:write_double(offset, v)
        elseif w == 8 then target:write_byte(offset, bits(tn, v))
        elseif w == 16 then target:write_short(offset, bits(tn, v))
        elseif w == 32 then target:write_dword(offset, bits(tn, v))
        else target:write_qword(offset, v) end
    end

    local function get(source, offset, tn)
        local w = WIDTH[tn]
        if tn == "System.Single" then return source:read_float(offset)
        elseif tn == "System.Double" then return source:read_double(offset)
        elseif w == 8 then return source:read_byte(offset)
        elseif w == 16 then return source:read_short(offset)
        elseif w == 32 then return source:read_dword(offset) end
        return source:read_qword(offset)
    end

    -- Could the bits of an address, read by a parameter of type ptn, be the value v?
    local function address_could_pass(address, ptn, v)
        if ptn == "System.Boolean" then return false end -- reads as true for any address: false rows can't pass, true ones do
        local w = WIDTH[ptn]
        if w ~= nil then
            local mask = w == 64 and -1 or (1 << w) - 1
            return (address & mask) == (bits(ptn, v) & mask)
        end
        return ptn == "System.Single" and math.type(v) == "float" and string.pack("<d", v) == string.pack("<d", 0.0)
    end

    -- make() until the argument's address can't pass for v as a ptn. The rejected ones stay referenced until it
    -- returns, so the next one doesn't get their memory.
    local function fresh(make, ptn, v)
        local rejected = {}
        for _ = 1, 1000 do
            local a = make()
            if not address_could_pass(a:get_address(), ptn, v) then return a end
            rejected[#rejected + 1] = a
        end
        error("setup: 1000 arguments in a row had an address that could pass for " .. show(v))
    end

    local function new_vt(tn, v)
        local t = sdk.find_type_definition(tn)
        if t == nil then error(setmetatable({ what = tn }, ABSENT), 0) end
        local x = ValueType.new(t)
        put(x, 0, tn, v)
        return x
    end

    -- A box's value follows its 0x10-byte object header. A box that doesn't hold v fails its row as a setup error.
    local function checked_box(b, tn, v, from)
        if b == nil then error("setup: " .. from .. " returned nil") end
        local got = get(b, 0x10, tn)
        if not same(got, bits(tn, v)) then error(string.format("setup: %s holds %s, not %s", from, show(got), show(v))) end
        return b
    end

    local CREATE = { ["System.SByte"] = "create_sbyte", ["System.Byte"] = "create_byte", ["System.Int16"] = "create_int16",
        ["System.UInt16"] = "create_uint16", ["System.Int32"] = "create_int32", ["System.UInt32"] = "create_uint32",
        ["System.Int64"] = "create_int64", ["System.UInt64"] = "create_uint64", ["System.Single"] = "create_single",
        ["System.Double"] = "create_double" }

    local function new_box(tn, v)
        -- sdk.create_uint32 takes an Int32 with the same bits.
        local a = v
        if tn == "System.UInt32" and v >= 0x80000000 then a = v - 0x100000000 end
        return checked_box(sdk[CREATE[tn]](a), tn, v, "sdk." .. CREATE[tn] .. "(" .. show(a) .. ")")
    end

    local function new_ebox(tn, v)
        if ENUM[tn] then
            local b = M("System.Enum", "ToObject(System.Type, System.Int32)"):call(nil, sdk.typeof(tn), v)
            return checked_box(b, tn, v, "Enum.ToObject(" .. short(tn) .. ", " .. show(v) .. ")")
        end
        local ok, arr = pcall(sdk.create_managed_array, tn, 1)
        if not ok or arr == nil then error(setmetatable({ what = tn .. "[]" }, ABSENT), 0) end
        arr[0] = v -- Set(Int32, T) with a Lua number or boolean
        return checked_box(arr[0], tn, v, short(tn) .. "[0]")
    end

    -- The argument for a row passing how ("lua", "nil", "vt", "box", "ebox", "vt:<type>", "box:<type>", "ebox:<type>")
    -- to a parameter of type ptn that must receive v; sv is the value in the passed type when that is another one.
    local function arg(how, ptn, v, sv)
        local kind, tn = how:match("^(%a+):?(.*)$")
        if kind == "lua" then return v end
        if kind == "nil" then return nil end
        if tn == "" then tn = ptn end
        if sv == nil then sv = v end
        local make = kind == "vt" and new_vt or kind == "box" and new_box or new_ebox
        return fresh(function() return make(tn, sv) end, ptn, v)
    end

    -- Rows whose argument is an index or a length call this first.
    local by_value
    local function require_by_value()
        if by_value == nil then
            local f = M("System.Convert", "ToInt64(System.Int32)")
            local a = f:call(nil, new_vt("System.Int32", 0x1234567))
            local b = f:call(nil, sdk.create_int32(0x1234567))
            by_value = (a == 0x1234567 and b == 0x1234567) or
                string.format("a ValueType Int32 0x1234567 arrives as %s and a boxed one as %s", show(a), show(b))
        end
        if by_value ~= true then error("not called, the argument is an index or a length: on this build " .. by_value, 0) end
    end

    -- Calls the constructor sig on a new ValueType of type tn and returns read(value).
    local function construct(tn, sig, read, ...)
        local m = M(tn, sig)
        local v = ValueType.new(sdk.find_type_definition(tn))
        m:call(v, ...)
        return read(v)
    end

    -- One method per type that returns what it received: Convert.ToInt64 widens every integral type exactly,
    -- Convert.ToDouble(Single) a Single, Convert.ToDouble(UInt64) a UInt64 (exactly up to 2^53, rounded above, which
    -- an address's bits can't match); via.math.clamp over the whole range returns an Int64 or a finite Double as it is,
    -- Math.Abs gives |x| of an infinite or NaN Double; a StringComparison[] element stores the enum as it is.
    local function convert(sig) return function(x) return M("System.Convert", sig):call(nil, x) end end
    local function special(v) return v ~= v or v == math.huge or v == -math.huge end
    local IDENTITY = {
        ["System.Boolean"] = convert("ToInt64(System.Boolean)"),
        ["System.Char"] = convert("ToInt64(System.Char)"),
        ["System.SByte"] = convert("ToInt64(System.SByte)"),
        ["System.Byte"] = convert("ToInt64(System.Byte)"),
        ["System.Int16"] = convert("ToInt64(System.Int16)"),
        ["System.UInt16"] = convert("ToInt64(System.UInt16)"),
        ["System.Int32"] = convert("ToInt64(System.Int32)"),
        ["System.UInt32"] = convert("ToInt64(System.UInt32)"),
        ["System.Int64"] = function(x)
            return M("via.math", "clamp(System.Int64, System.Int64, System.Int64)"):call(nil, x, math.mininteger, math.maxinteger)
        end,
        ["System.UInt64"] = convert("ToDouble(System.UInt64)"),
        ["System.Single"] = convert("ToDouble(System.Single)"),
        ["System.Double"] = function(x, v)
            if special(v) then return M("System.Math", "Abs(System.Double)"):call(nil, x) end
            return M("via.math", "clamp(System.Double, System.Double, System.Double)"):call(nil, x, -math.huge, math.huge)
        end,
        ["System.StringComparison"] = function(x)
            local arr = sdk.create_managed_array("System.StringComparison", 2)
            M("System.StringComparison[]", "Set(System.Int32, System.StringComparison)"):call(arr, 1, x)
            return M("System.StringComparison[]", "Get(System.Int32)"):call(arr, 1)
        end,
    }

    -- What IDENTITY returns for v (a UInt64 is given with the bits a Lua integer has for it: -1 is 2^64 - 1).
    local function expect(tn, v)
        if tn == "System.Boolean" then return v and 1 or 0 end
        if tn == "System.Single" then return f32(v) end
        if tn == "System.Double" and special(v) then return math.abs(v) end
        if tn == "System.UInt64" then return v >= 0 and v + 0.0 or ((v >> 1) | (v & 1)) * 2.0 end
        return v
    end

    local NAN = 0 / 0
    -- Each type's limits: 0, 1, -1, min and max, values above 2^31 and 2^53 for the 64-bit types (2^63 and 2^64 - 1
    -- of a UInt64 as Lua sees their bits), fractions, the largest and smallest normal floats, infinities and NaN.
    local KINDS = {
        { "System.Boolean", { false, true } },
        { "System.Char", { 0, 0x41, 0x3A9, 0xFFFF } },
        { "System.SByte", { 0, 1, -1, -128, 127 } },
        { "System.Byte", { 0, 1, 0x5A, 255 } },
        { "System.Int16", { 0, 1, -1, -32768, 32767 } },
        { "System.UInt16", { 0, 1, 0x1234, 0xFFFF } },
        { "System.Int32", { 0, 1, -1, -0x80000000, 0x7FFFFFFF } },
        { "System.UInt32", { 0, 1, 0x80000000, 0xFFFFFFFF } },
        { "System.Int64", { 0, 1, -1, 0x80000005, (1 << 53) + 1, -(1 << 53) - 1, math.mininteger, math.maxinteger } },
        { "System.UInt64", { 0, 1, 0x80000005, (1 << 53) + 1, math.mininteger, -1 } },
        { "System.Single", { 0.0, -0.0, 1.0, -1.0, 1.5, -2.25, 0.1, 3.4028234663852886e38, 1.1754943508222875e-38,
            math.huge, -math.huge, NAN } },
        { "System.Double", { 0.0, 1.0, -0.5, 0.1, 1.7976931348623157e308, 2.2250738585072014e-308, -1e-300, math.huge,
            -math.huge, NAN } },
        { "System.StringComparison", { 0, 1, 5 } },
    }

    local function is_plus_zero(v) return math.type(v) == "float" and string.pack("<d", v) == string.pack("<d", 0.0) end

    -- Rows passing every value of every type in one way (how = "vt", "box" or "ebox"; box only where sdk.create_*
    -- has a function for the type).
    local function value_rows(how)
        local rows = {}
        for _, k in ipairs(KINDS) do
            local tn = k[1]
            if how ~= "box" or CREATE[tn] then
                for _, v in ipairs(k[2]) do
                    if not (tn == "System.Single" and is_plus_zero(v)) then
                        rows[#rows + 1] = { string.format("%s %s %s", how, short(tn), show(v)),
                            function() return IDENTITY[tn](arg(how, tn, v), v) end, expect(tn, v) }
                    end
                end
            end
        end
        return rows
    end

    -- Passes on builds without the fix for ValueType and box arguments too: the Lua side of the contract, and the
    -- reference the other tests are measured against.
    S:frame_test("a Lua number or boolean reaches a primitive or enum parameter as its value at the type's limits", function()
        local rows = {}
        for _, k in ipairs(KINDS) do
            for _, v in ipairs(k[2]) do
                rows[#rows + 1] = { string.format("lua %s %s", short(k[1]), show(v)), function() return IDENTITY[k[1]](v, v) end, expect(k[1], v) }
            end
        end
        -- Lua floats to integral parameters are truncated toward 0, Lua integers to floating ones converted (rounded
        -- to the nearest Single or Double); a Lua 0 or 1 to a Boolean is false or true.
        for _, x in ipairs({
            { "System.Boolean", 0, 0 }, { "System.Boolean", 1, 1 }, { "System.Char", 65.9, 65 }, { "System.SByte", -1.75, -1 },
            { "System.Byte", 200.5, 200 }, { "System.Int16", -32768.5, -32768 }, { "System.UInt16", 65535.25, 65535 },
            { "System.Int32", 2.75, 2 }, { "System.Int32", -2.75, -2 }, { "System.UInt32", 4294967295.0, 4294967295 },
            { "System.Int64", 1099511627776.5, 1099511627776 }, { "System.Int64", -9007199254740992.0, -9007199254740992 },
            { "System.UInt64", 9007199254740992.0, 9007199254740992 }, { "System.Single", 3, 3.0 },
            { "System.Single", 16777217, 16777216.0 }, { "System.Single", -7, -7.0 },
            { "System.Double", (1 << 53) + 1, 9007199254740992.0 }, { "System.Double", -7, -7.0 },
            { "System.StringComparison", 5.0, 5 },
        }) do
            rows[#rows + 1] = { string.format("lua %s %s", short(x[1]), show(x[2])), function() return IDENTITY[x[1]](x[2], x[3]) end, x[3] }
        end
        return run(rows)
    end)

    S:frame_test("a ValueType reaches a parameter of its own primitive or enum type as its value", function()
        return run(value_rows("vt"))
    end)

    S:frame_test("a boxed primitive or enum reaches a parameter of its type as its value", function()
        local rows = value_rows("box")
        for _, r in ipairs(value_rows("ebox")) do rows[#rows + 1] = r end
        return run(rows)
    end)

    -- Converted like a Lua number of the same value: integral to floating becomes that number, floating to integral
    -- is truncated toward 0, narrower to wider and the reverse (with a value that fits) keep the value, an enum and
    -- its underlying type pass for each other.
    S:frame_test("a ValueType or box of another numeric type is converted for a primitive parameter like a Lua number", function()
        local rows = {}
        for _, c in ipairs({ -- { how, parameter type, value passed, value received }
            { "vt:System.Int32", "System.Double", -7, -7.0 },
            { "vt:System.Int64", "System.Double", (1 << 53) + 1, 9007199254740992.0 },
            { "vt:System.UInt32", "System.Double", 0xFFFFFFFF, 4294967295.0 },
            { "vt:System.UInt64", "System.Double", -1, 18446744073709551615.0 },
            { "vt:System.Byte", "System.Single", 200, 200.0 },
            { "vt:System.Single", "System.Double", 0.1, f32(0.1) },
            { "vt:System.Double", "System.Single", 0.1, f32(0.1) },
            { "vt:System.Double", "System.Int32", 2.75, 2 },
            { "vt:System.Double", "System.Int32", -2.75, -2 },
            { "vt:System.Single", "System.Int64", -1.5, -1 },
            { "vt:System.Int16", "System.Int32", -2, -2 },
            { "vt:System.Byte", "System.Int32", 255, 255 },
            { "vt:System.SByte", "System.Int64", -1, -1 },
            { "vt:System.Char", "System.Int32", 0x41, 0x41 },
            { "vt:System.Boolean", "System.Int32", true, 1 },
            { "vt:System.UInt16", "System.Int64", 0xFFFF, 0xFFFF },
            { "vt:System.Int64", "System.Int32", -7, -7 },
            { "vt:System.Int32", "System.Byte", 200, 200 },
            { "vt:System.Int32", "System.StringComparison", 5, 5 },
            { "vt:System.StringComparison", "System.Int32", 5, 5 },
            { "box:System.Int32", "System.Double", -7, -7.0 },
            { "box:System.Double", "System.Int32", 2.75, 2 },
            { "box:System.Single", "System.Double", 1.5, 1.5 },
            { "box:System.Int16", "System.Int64", -2, -2 },
            { "box:System.UInt64", "System.Double", -1, 18446744073709551615.0 },
            { "ebox:System.Char", "System.Int64", 0x3A9, 0x3A9 },
            { "ebox:System.StringComparison", "System.Int32", 5, 5 },
        }) do
            rows[#rows + 1] = { string.format("%s %s to %s", c[1], show(c[3]), short(c[2])),
                function() return IDENTITY[c[2]](arg(c[1], c[2], c[4], c[3]), c[4]) end, c[4] }
        end
        -- A floating value of 2^63 or more to a UInt64 parameter. The Lua float's result is the reference (build_args
        -- converts a Lua float to an Int64 for any integral parameter), so a ValueType or a box of the same value must
        -- give what the Lua float gives. User-space addresses are below 2^47, so none can pass for such a value. What the
        -- Lua float gives is recorded in the PASS detail.
        local lua_gives = {}
        for _, c in ipairs({ { "vt:System.Double", 9223372036854775808.0 }, { "vt:System.Double", 1e19 }, { "box:System.Double", 1e19 },
            { "vt:System.Single", 9223372036854775808.0 }, { "box:System.Single", 1e19 } }) do
            rows[#rows + 1] = { string.format("%s %s to UInt64, as the same Lua float", c[1], show(c[2])), function()
                local value = c[1]:find("Single") and f32(c[2]) or c[2]
                local lua = IDENTITY["System.UInt64"](value, 0)
                lua_gives[show(value)] = show(lua)
                local got = IDENTITY["System.UInt64"](arg(c[1], "System.UInt64", math.mininteger, c[2]), 0)
                if same(got, lua) then return "as the Lua float" end
                return string.format("%s (the Lua float gives %s)", show(got), show(lua))
            end, "as the Lua float" }
        end
        local detail = run(rows)
        local notes = {}
        for k, v in pairs(lua_gives) do notes[#notes + 1] = k .. " -> " .. v end
        table.sort(notes)
        return detail .. "; a Lua float to UInt64 (read back with Convert.ToDouble(UInt64)): " .. table.concat(notes, ", ")
    end)

    -- nil is passed as a null pointer: all bits 0, which a primitive parameter reads as 0, 0.0 or false. Passes
    -- without the fix too.
    S:frame_test("nil for a primitive or enum parameter arrives as zero", function()
        local rows = {}
        for _, x in ipairs({ { "System.Boolean", 0 }, { "System.Char", 0 }, { "System.Int32", 0 }, { "System.Int64", 0 },
            { "System.UInt64", 0 }, { "System.Single", 0.0 }, { "System.Double", 0.0 }, { "System.StringComparison", 0 } }) do
            rows[#rows + 1] = { "nil " .. short(x[1]), function() return IDENTITY[x[1]](nil, x[2]) end, x[2] }
        end
        return run(rows)
    end)

    -- Position and count. Rows pass one argument as a ValueType or a box and the others as Lua numbers, so a value
    -- landing one position off shows. Native arguments are (thread context, [this,] parameters...): the first four
    -- travel in registers (floating ones in xmm), the rest on the stack. Each method's "lua" row passes every argument
    -- as a Lua number and gives the layout the other rows must match (it passes without the fix too).
    --   via.mat4(16 Single) on a ValueType: positions 1-2 in xmm2/xmm3, 3-16 on the stack;
    --   via.Color(4 Int32) and Decimal(Int32, Int32, Int32, Boolean, Byte) on a ValueType: 2 in registers, the rest on
    --   the stack (the Decimal mixes three kinds there); TimeSpan(3 Int32); via.math.lerp/inverseLerp, static, 3 Single
    --   or Double in xmm1-xmm3; DateTime(6 Int32, DateTimeKind), the enum 7th (called only once a ValueType and a box
    --   arrive as their values: an address as a month would index the engine's month table).
    S:frame_test("a primitive ValueType or box reaches its own position among register and stack arguments", function()
        local rows = {}
        local function add(name, ptypes, base, call, want, hows, positions, guarded)
            rows[#rows + 1] = { name .. " lua", function() return call(table.unpack(base, 1, #ptypes)) end, want }
            for _, p in ipairs(positions) do
                for _, how in ipairs(hows[ptypes[p]] or hows.all) do
                    rows[#rows + 1] = { string.format("%s #%d %s", name, p, how), function()
                        if guarded then require_by_value() end
                        local args = table.pack(table.unpack(base, 1, #ptypes))
                        local src = how:match(":(.*)$")
                        local sv = base[p]
                        if src and WIDTH[src] and math.type(sv) == "float" then sv = math.tointeger(sv) end
                        args[p] = arg(how, ptypes[p], base[p], sv)
                        return call(table.unpack(args, 1, #ptypes))
                    end, want }
                end
            end
        end
        local function rep(t, n) local r = {} for i = 1, n do r[i] = t end return r end

        local MAT4_SIG = ".ctor(" .. string.rep("System.Single", 16, ", ") .. ")"
        local mat4_base, mat4_want = {}, {}
        for k = 1, 16 do mat4_base[k] = 2.0 * k - 1; mat4_want[k] = string.format("%g", mat4_base[k]) end
        add("via.mat4(16 Single)", rep("System.Single", 16), mat4_base, function(...)
            return construct("via.mat4", MAT4_SIG, function(v)
                local f = {}
                for k = 0, 15 do f[#f + 1] = string.format("%g", v:read_float(4 * k)) end
                return table.concat(f, " ")
            end, ...)
        end, table.concat(mat4_want, " "), { all = { "vt", "box", "ebox", "vt:System.Double", "vt:System.Int32", "box:System.Int32" } },
            { 1, 2, 3, 4, 5, 9, 16 })

        local function color_read(v)
            local c = {}
            for _, g in ipairs({ "get_r()", "get_g()", "get_b()", "get_a()" }) do c[#c + 1] = tostring(M("via.Color", g):call(v)) end
            return table.concat(c, " ")
        end
        add("via.Color(4 Int32)", rep("System.Int32", 4), { 0x11, 0x22, 0x33, 0x44 }, function(...)
            return construct("via.Color", ".ctor(System.Int32, System.Int32, System.Int32, System.Int32)", color_read, ...)
        end, "17 34 51 68", { all = { "vt", "box", "ebox", "vt:System.Byte", "vt:System.Int64", "box:System.Int16" } }, { 1, 2, 3, 4 })

        -- The Decimal's bytes: flags (scale << 16, the sign in bit 31), hi, lo, mid, as the constructor wrote them in all
        -- six games. Read back through the engine's Decimal methods it raised in every game (see the Decimal test below).
        add("Decimal(Int32, Int32, Int32, Boolean, Byte)", { "System.Int32", "System.Int32", "System.Int32", "System.Boolean", "System.Byte" },
            { 1234567, 3, 0, false, 2 }, function(...)
            return construct("System.Decimal", ".ctor(System.Int32, System.Int32, System.Int32, System.Boolean, System.Byte)",
                function(v) return string.format("%08x %08x %08x %08x", v:read_dword(0), v:read_dword(4), v:read_dword(8), v:read_dword(12)) end, ...)
        end, "00020000 00000000 0012d687 00000003", { ["System.Int32"] = { "vt", "box", "ebox" }, ["System.Boolean"] = { "vt", "ebox" },
            ["System.Byte"] = { "vt", "box", "ebox", "vt:System.Int32" } }, { 1, 2, 3, 4, 5 })

        add("TimeSpan(3 Int32)", rep("System.Int32", 3), { 1, 2, 3 }, function(...)
            return construct("System.TimeSpan", ".ctor(System.Int32, System.Int32, System.Int32)",
                function(v) return M("System.TimeSpan", "get_Ticks()"):call(v) end, ...)
        end, 37230000000, { all = { "vt", "box", "ebox" } }, { 1, 2, 3 })

        for _, tn in ipairs({ "System.Single", "System.Double" }) do
            local s = short(tn)
            local hows = { all = { "vt", "box", "ebox", tn == "System.Single" and "vt:System.Double" or "vt:System.Single" } }
            add("via.math.lerp(3 " .. s .. ")", rep(tn, 3), { 10.0, 20.0, 0.25 }, function(...)
                return M("via.math", string.format("lerp(%s, %s, %s)", tn, tn, tn)):call(nil, ...)
            end, 12.5, hows, { 1, 2, 3 })
        end
        add("via.math.inverseLerp(3 Single)", rep("System.Single", 3), { 10.0, 20.0, 15.0 }, function(...)
            return M("via.math", "inverseLerp(System.Single, System.Single, System.Single)"):call(nil, ...)
        end, 0.5, { all = { "vt", "box", "vt:System.Int32" } }, { 1, 2, 3 })

        -- 2001-02-03 04:05:06 UTC: ticks and DateTimeKind.Utc.
        local dt_types = rep("System.Int32", 6)
        dt_types[7] = "System.DateTimeKind"
        add("DateTime(6 Int32, DateTimeKind)", dt_types, { 2001, 2, 3, 4, 5, 6, 1 }, function(...)
            return construct("System.DateTime", ".ctor(System.Int32, System.Int32, System.Int32, System.Int32, System.Int32, System.Int32, System.DateTimeKind)",
                function(v) return string.format("%d %d", M("System.DateTime", "get_Ticks()"):call(v), M("System.DateTime", "get_Kind()"):call(v)) end, ...)
        end, "631167699060000000 1", { ["System.Int32"] = { "vt", "box" }, ["System.DateTimeKind"] = { "vt", "ebox", "vt:System.Int32" } },
            { 1, 4, 6, 7 }, true)
        return run(rows)
    end)

    -- The same beside other kinds of arguments: strings (an enum, a Boolean or a Char after them), vectors and a
    -- struct passed as a ValueType (a Single after them), arrays and objects (Int32s after them; called only once a
    -- ValueType and a box arrive as their values, since those are an index and a count).
    S:frame_test("a primitive ValueType or box beside strings, objects, vectors, structs and arrays reaches its parameter", function()
        local rows = {}
        local function row(name, call, want) rows[#rows + 1] = { name, call, want } end
        local STRING = "System.String"
        local function v2(v) return string.format("%g %g", v.x, v.y) end
        local function v4(v) return string.format("%g %g %g %g", v.x, v.y, v.z, v.w) end
        for _, how in ipairs({ "vt", "ebox", "vt:System.Int32" }) do
            row("\"abc\":Equals(\"ABC\", StringComparison) " .. how, function()
                return M(STRING, "Equals(System.String, System.StringComparison)"):call(sdk.create_managed_string("abc"), "ABC",
                    arg(how, "System.StringComparison", 5))
            end, true)
            row("\"abcdef\":StartsWith(\"ABC\", StringComparison) " .. how, function()
                return M(STRING, "StartsWith(System.String, System.StringComparison)"):call(sdk.create_managed_string("abcdef"), "ABC",
                    arg(how, "System.StringComparison", 5))
            end, true)
        end
        for _, how in ipairs({ "vt", "ebox" }) do
            row("String.Compare(\"abc\", \"ABC\", Boolean true) " .. how, function()
                return M(STRING, "Compare(System.String, System.String, System.Boolean)"):call(nil, "abc", "ABC", arg(how, "System.Boolean", true))
            end, 0)
            -- The Lua false's result is the reference: a culture comparison, not 0.
            row("String.Compare(\"abc\", \"ABC\", Boolean false) " .. how, function()
                local m = M(STRING, "Compare(System.String, System.String, System.Boolean)")
                local want = m:call(nil, "abc", "ABC", false)
                local got = m:call(nil, "abc", "ABC", arg(how, "System.Boolean", false))
                if want ~= 0 and got == want then return "as with a Lua false" end
                return string.format("%s (a Lua false gives %s)", show(got), show(want))
            end, "as with a Lua false")
        end
        for _, how in ipairs({ "vt", "ebox", "vt:System.Int32", "box:System.UInt16" }) do
            row("\"a.b.c\":Replace(Char #1, '-') " .. how, function()
                return M(STRING, "Replace(System.Char, System.Char)"):call(sdk.create_managed_string("a.b.c"), arg(how, "System.Char", 0x2E), 0x2D)
            end, "a-b-c")
            row("\"a.b.c\":Replace('.', Char #2) " .. how, function()
                return M(STRING, "Replace(System.Char, System.Char)"):call(sdk.create_managed_string("a.b.c"), 0x2E, arg(how, "System.Char", 0x2D))
            end, "a-b-c")
            row("\"abcdef\":IndexOf(Char) " .. how, function()
                return M(STRING, "IndexOf(System.Char)"):call(sdk.create_managed_string("abcdef"), arg(how, "System.Char", 0x63))
            end, 2)
        end
        for _, how in ipairs({ "vt", "box", "ebox", "vt:System.Int32" }) do
            row("via.vec2.op_Division(Vector2f, Single) " .. how, function()
                return v2(M("via.vec2", "op_Division(via.vec2, System.Single)"):call(nil, Vector2f.new(3, 4), arg(how, "System.Single", 2.0, how:find("Int32") and 2 or nil)))
            end, "1.5 2")
            row("via.vec4.op_Multiply(Vector4f, Single) " .. how, function()
                return v4(M("via.vec4", "op_Multiply(via.vec4, System.Single)"):call(nil, Vector4f.new(1, 2, 3, 4), arg(how, "System.Single", 2.0, how:find("Int32") and 2 or nil)))
            end, "2 4 6 8")
        end
        for _, how in ipairs({ "vt", "box", "vt:System.Double" }) do
            row("via.vec3(Vector2f, Single) " .. how, function()
                return construct("via.vec3", ".ctor(via.vec2, System.Single)", function(v)
                    return string.format("%g %g %g", v:read_float(0), v:read_float(4), v:read_float(8))
                end, Vector2f.new(1, 2), arg(how, "System.Single", 3.5))
            end, "1 2 3.5")
            row("via.vec3(via.vec2 ValueType, Single) " .. how, function()
                local s = ValueType.new(sdk.find_type_definition("via.vec2"))
                s:write_float(0, 1); s:write_float(4, 2)
                return construct("via.vec3", ".ctor(via.vec2, System.Single)", function(v)
                    return string.format("%g %g %g", v:read_float(0), v:read_float(4), v:read_float(8))
                end, s, arg(how, "System.Single", 3.5))
            end, "1 2 3.5")
            row("via.vec4(Vector3f, Single) " .. how, function()
                return construct("via.vec4", ".ctor(via.vec3, System.Single)", function(v)
                    return string.format("%g %g %g %g", v:read_float(0), v:read_float(4), v:read_float(8), v:read_float(12))
                end, Vector3f.new(1, 2, 3), arg(how, "System.Single", 4.5))
            end, "1 2 3 4.5")
        end
        local function strings(...)
            local values = { ... }
            local arr = sdk.create_managed_array("System.String", #values)
            for i, v in ipairs(values) do arr[i - 1] = sdk.create_managed_string(v) end
            return arr
        end
        local function texts(arr)
            local t = {}
            for i = 0, arr:get_size() - 1 do t[#t + 1] = arr[i]:call("ToString()") end
            return table.concat(t, " ")
        end
        for _, how in ipairs({ "vt", "box", "ebox" }) do
            row("Array.IndexOf(array, object, Int32 #3, Int32) " .. how, function()
                require_by_value()
                local a = strings("a", "b", "c", "d")
                return M("System.Array", "IndexOf(System.Array, System.Object, System.Int32, System.Int32)"):call(nil, a, a[2], arg(how, "System.Int32", 1), 3)
            end, 2)
            row("Array.IndexOf(array, object, Int32, Int32 #4) " .. how, function()
                require_by_value()
                local a = strings("a", "b", "c", "d")
                return M("System.Array", "IndexOf(System.Array, System.Object, System.Int32, System.Int32)"):call(nil, a, a[2], 1, arg(how, "System.Int32", 3))
            end, 2)
            for _, p in ipairs({ 2, 4, 5 }) do
                row(string.format("Array.Copy(array, Int32, array, Int32, Int32) #%d %s", p, how), function()
                    require_by_value()
                    local src, dst = strings("a", "b", "c", "d"), strings("w", "x", "y", "z")
                    local args = { src, 1, dst, 2, 2 }
                    args[p] = arg(how, "System.Int32", args[p])
                    M("System.Array", "Copy(System.Array, System.Int32, System.Array, System.Int32, System.Int32)"):call(nil, table.unpack(args, 1, 5))
                    return texts(dst)
                end, "w x b c")
            end
        end
        return run(rows)
    end)

    -- Control (passes without the fix): an out parameter given a ValueType gets the ValueType's address, and the
    -- method writes its result there (TryParse of every primitive type the game has it for). The ValueType starts at
    -- 0, so a build passing its value instead would make the method write through a null pointer, which REFramework
    -- reports as an exception rather than writing anywhere. The UInt32 and Int64 texts fit in 31 bits: DMC5's own
    -- parser rejects UInt32 4294967295 and keeps only the low 32 bits of an Int64, with Parse (no out parameter) too.
    S:frame_test("an out parameter given a ValueType receives its address (control)", function()
        local rows = {}
        for _, x in ipairs({ { "System.Boolean", "True", true }, { "System.Char", "A", 0x41 }, { "System.SByte", "-5", -5 },
            { "System.Byte", "250", 250 }, { "System.Int16", "-32768", -32768 }, { "System.UInt16", "65535", 0xFFFF },
            { "System.Int32", "-123456789", -123456789 }, { "System.UInt32", "123456789", 123456789 },
            { "System.Int64", "-123456789", -123456789 }, { "System.UInt64", "18446744073709551615", -1 },
            { "System.Single", "1.5", 1.5 }, { "System.Double", "2.5", 2.5 } }) do
            local tn = x[1]
            rows[#rows + 1] = { string.format("%s.TryParse(\"%s\", out ValueType)", short(tn), x[2]), function()
                local out = new_vt(tn, 0)
                local ok = M(tn, string.format("TryParse(System.String, %s)", tn)):call(nil, x[2], out)
                return string.format("%s %s", tostring(ok), show(get(out, 0, tn)))
            end, "true " .. show(bits(tn, x[3])) }
        end
        return run(rows)
    end)

    -- Control (passes without the fix): a System.Object parameter given a boxed primitive or enum gets the box.
    -- Passed its value instead, these methods would read an object at that number and raise.
    S:frame_test("a System.Object parameter given a boxed primitive receives the box (control)", function()
        local OBJ = "System.Object"
        local function dow(n) return M("System.Enum", "ToObject(System.Type, System.Int32)"):call(nil, sdk.typeof("System.DayOfWeek"), n) end
        return run({
            { "Object.Equals(box Int32 5, box Int32 5)", function()
                return M(OBJ, "Equals(System.Object, System.Object)"):call(nil, sdk.create_int32(5), sdk.create_int32(5)) end, true },
            { "Object.Equals(box Int32 5, box Int64 5)", function()
                return M(OBJ, "Equals(System.Object, System.Object)"):call(nil, sdk.create_int32(5), sdk.create_int64(5)) end, false },
            { "Object.Equals(ebox Boolean true, ebox Boolean true)", function()
                return M(OBJ, "Equals(System.Object, System.Object)"):call(nil, new_ebox("System.Boolean", true), new_ebox("System.Boolean", true)) end, true },
            { "box Int32 7:Equals(Object box Int32 7)", function()
                return sdk.create_int32(7):call("Equals(System.Object)", sdk.create_int32(7)) end, true },
            -- Less than 0, as documented: RE2, DMC5 and SF6 return the difference (-2), PRAGMATA, RE9 and Onimusha 2 -1.
            { "box Int32 3:CompareTo(Object box Int32 5) < 0", function()
                return sdk.create_int32(3):call("CompareTo(System.Object)", sdk.create_int32(5)) < 0 end, true },
            { "Convert.ToInt64(Object box Int16 -2)", function()
                return M("System.Convert", "ToInt64(System.Object)"):call(nil, sdk.create_int16(-2)) end, -2 },
            { "Convert.ToInt64(Object ebox Char 'A')", function()
                return M("System.Convert", "ToInt64(System.Object)"):call(nil, new_ebox("System.Char", 0x41)) end, 65 },
            { "Convert.ToDouble(Object box Single 1.5)", function()
                return M("System.Convert", "ToDouble(System.Object)"):call(nil, sdk.create_single(1.5)) end, 1.5 },
            { "String.Format(\"{0}|{1}|{2}\", box Int32 -7, ebox Boolean true, ebox DayOfWeek 1)", function()
                return M("System.String", "Format(System.String, System.Object, System.Object, System.Object)"):call(nil, "{0}|{1}|{2}",
                    sdk.create_int32(-7), new_ebox("System.Boolean", true), dow(1)) end, "-7|True|Monday" },
            { "Enum.GetName(DayOfWeek, ebox DayOfWeek 1)", function()
                return M("System.Enum", "GetName(System.Type, System.Object)"):call(nil, sdk.typeof("System.DayOfWeek"), dow(1)) end, "Monday" },
            { "Enum.GetName(DayOfWeek, box Int32 2)", function()
                return M("System.Enum", "GetName(System.Type, System.Object)"):call(nil, sdk.typeof("System.DayOfWeek"), sdk.create_int32(2)) end, "Tuesday" },
            { "Enum.IsDefined(StringComparison, ebox StringComparison 5)", function()
                return M("System.Enum", "IsDefined(System.Type, System.Object)"):call(nil, sdk.typeof("System.StringComparison"),
                    new_ebox("System.StringComparison", 5)) end, true },
        })
    end)

    -- Control (passes without the fix): a struct parameter given a struct ValueType gets the struct (its address),
    -- and strings, managed objects and nil keep theirs. nil comes second to Object.Equals: DMC5's own Object.Equals
    -- raises for a nil first argument, also (nil, "x"), and its String.Format raises for a nil argument.
    S:frame_test("a struct ValueType, a string, an object and nil keep their own encoding (control)", function()
        local function guid(first)
            local g = ValueType.new(sdk.find_type_definition("System.Guid"))
            for i = 0, 15 do g:write_byte(i, (first + i) & 0xFF) end
            return g
        end
        local function ticks_vt(tn, ticks)
            local v = ValueType.new(sdk.find_type_definition(tn))
            v:write_qword(0, ticks)
            return v
        end
        local OBJ = "System.Object"
        return run({
            { "via.vec3.op_Addition(via.vec3 ValueType, Vector3f)", function()
                local a = ValueType.new(sdk.find_type_definition("via.vec3"))
                a:write_float(0, 1); a:write_float(4, 2); a:write_float(8, 3)
                local r = M("via.vec3", "op_Addition(via.vec3, via.vec3)"):call(nil, a, Vector3f.new(4, 5, 6))
                return string.format("%g %g %g", r.x, r.y, r.z)
            end, "5 7 9" },
            { "Guid.op_Equality(Guid ValueType, the same bytes)", function()
                return M("System.Guid", "op_Equality(System.Guid, System.Guid)"):call(nil, guid(0x10), guid(0x10)) end, true },
            { "Guid.op_Equality(Guid ValueType, other bytes)", function()
                return M("System.Guid", "op_Equality(System.Guid, System.Guid)"):call(nil, guid(0x10), guid(0x11)) end, false },
            { "TimeSpan ValueType:Equals(TimeSpan ValueType)", function()
                return ticks_vt("System.TimeSpan", 36000000000):call("Equals(System.TimeSpan)", ticks_vt("System.TimeSpan", 36000000000)) end, true },
            { "DateTime.op_Subtraction(DateTime ValueType, TimeSpan ValueType)", function()
                local r = M("System.DateTime", "op_Subtraction(System.DateTime, System.TimeSpan)"):call(nil,
                    ticks_vt("System.DateTime", 631139040000000000), ticks_vt("System.TimeSpan", 36000000000))
                return r:read_qword(0) & 0x3FFFFFFFFFFFFFFF
            end, 631139040000000000 - 36000000000 },
            { "Object.Equals(string, the same string)", function()
                local s = sdk.create_managed_string("x")
                return M(OBJ, "Equals(System.Object, System.Object)"):call(nil, s, s) end, true },
            { "Object.Equals(array, nil)", function()
                return M(OBJ, "Equals(System.Object, System.Object)"):call(nil, sdk.create_managed_array("System.Int32", 1), nil) end, false },
            { "Object.Equals(string, nil)", function() return M(OBJ, "Equals(System.Object, System.Object)"):call(nil, sdk.create_managed_string("x"), nil) end, false },
            { "String.IsNullOrEmpty(nil)", function() return M("System.String", "IsNullOrEmpty(System.String)"):call(nil, nil) end, true },
            { "Array.IndexOf(array, element)", function()
                local a = sdk.create_managed_array("System.String", 3)
                for i = 0, 2 do a[i] = sdk.create_managed_string(tostring(i)) end
                return M("System.Array", "IndexOf(System.Array, System.Object)"):call(nil, a, a[2])
            end, 2 },
        })
    end)

    -- Control (a struct parameter, not about primitives): a Decimal ValueType reaches the engine's Decimal methods with
    -- all 16 bytes (flags with scale and sign, hi, lo, mid) and a Decimal result comes back with all 16. Arithmetic and
    -- conversions (op_Addition, Add, Truncate, ToInt32, ToInt64, ToUInt64, ToDouble, Compare, op_Equality, ToString)
    -- are not used: in the engine their code is a throw new NotImplementedException() stub, seen in the disassembly of
    -- RE2 (op_Addition, scaled ToInt64) and PRAGMATA (op_Addition, every ToInt64/ToUInt64), with the arguments intact
    -- at the native entry. That list is fixed from that evidence (the harness can't see an exception's type); every
    -- method below has real code in both games, and one a game lacks is named in the detail.
    S:frame_test("a Decimal ValueType reaches the engine's Decimal methods intact (control)", function()
        local DEC = "System.Decimal"
        local function raw(flags, hi, lo, mid)
            local d = ValueType.new(sdk.find_type_definition(DEC))
            d:write_dword(0, flags); d:write_dword(4, hi); d:write_dword(8, lo); d:write_dword(12, mid)
            return d
        end
        local function hex(...)
            local t = {}
            for i, v in ipairs({ ... }) do t[i] = string.format("%08x", v & 0xFFFFFFFF) end
            return table.concat(t, " ")
        end
        local function bytes(d) return hex(d:read_dword(0), d:read_dword(4), d:read_dword(8), d:read_dword(12)) end
        -- A positive value with scale 5 and a negative one with scale 28: every dword nonzero and different.
        local function pos() return raw(0x00050000, 0x00012345, 0x09ABCDEF, 0x13579BDF) end
        local function neg() return raw(0x801C0000, 0x7EDCBA98, 0x12345678, 0x0F1E2D3C) end
        local function unary(sig, d) return bytes(M(DEC, sig):call(nil, d)) end
        return run({
            { "Decimal.op_UnaryNegation(positive Decimal)", function() return unary("op_UnaryNegation(System.Decimal)", pos()) end,
                "80050000 00012345 09abcdef 13579bdf" },
            { "Decimal.op_UnaryNegation(negative Decimal)", function() return unary("op_UnaryNegation(System.Decimal)", neg()) end,
                "001c0000 7edcba98 12345678 0f1e2d3c" },
            { "Decimal.Negate(positive Decimal)", function() return unary("Negate(System.Decimal)", pos()) end,
                "80050000 00012345 09abcdef 13579bdf" },
            { "Decimal.Abs(negative Decimal)", function() return unary("Abs(System.Decimal)", neg()) end,
                "001c0000 7edcba98 12345678 0f1e2d3c" },
            { "Decimal.Sign(positive Decimal)", function() return M(DEC, "Sign(System.Decimal)"):call(nil, pos()) end, 1 },
            { "Decimal.Sign(negative Decimal)", function() return M(DEC, "Sign(System.Decimal)"):call(nil, neg()) end, -1 },
            -- GetBits: lo, mid, hi, flags.
            { "Decimal.GetBits(negative Decimal)", function()
                local a = M(DEC, "GetBits(System.Decimal)"):call(nil, neg())
                if a:get_size() ~= 4 then return "size " .. a:get_size() end
                return hex(a[0]:read_dword(0x10), a[1]:read_dword(0x10), a[2]:read_dword(0x10), a[3]:read_dword(0x10))
            end, "12345678 0f1e2d3c 7edcba98 801c0000" },
            { "(positive Decimal ValueType):get_Low()", function() return M(DEC, "get_Low()"):call(pos()) end, 0x09ABCDEF },
            { "(positive Decimal ValueType):get_Low64()", function() return M(DEC, "get_Low64()"):call(pos()) end, 0x13579BDF09ABCDEF },
        })
    end)

    -- Every way of calling: obj:call(sig, ...), obj:M(...) (obj[sig](obj, ...)), method:call(obj, ...), method(obj, ...),
    -- sdk.call_native_func(obj, type, sig, ...), with a managed object, a boxed value and a ValueType as obj, and the
    -- static forms with nil.
    S:frame_test("a primitive ValueType or box is passed by value in every call spelling", function()
        local rows = {}
        local CMP = "CompareTo(System.Int32)"
        local IDX = "IndexOf(System.Char)"
        local TO64 = "ToInt64(System.Int32)"
        local function spellings(tn, sig)
            return {
                { "obj:call", function(o, ...) return o:call(sig, ...) end },
                { "obj:M", function(o, ...) return o[sig](o, ...) end },
                { "method:call(obj)", function(o, ...) return M(tn, sig):call(o, ...) end },
                { "method(obj)", function(o, ...) return M(tn, sig)(o, ...) end },
                { "sdk.call_native_func(obj)", function(o, ...) M(tn, sig); return sdk.call_native_func(o, sdk.find_type_definition(tn), sig, ...) end },
            }
        end
        for _, how in ipairs({ "vt", "box", "ebox" }) do
            for _, sp in ipairs({
                { "static get_method():call(nil)", function(x) return M("System.Convert", TO64):call(nil, x) end },
                { "static method(nil)", function(x) return M("System.Convert", TO64)(nil, x) end },
                { "static sdk.call_native_func(nil)", function(x)
                    M("System.Convert", TO64)
                    return sdk.call_native_func(nil, sdk.find_type_definition("System.Convert"), TO64, x)
                end },
            }) do
                rows[#rows + 1] = { string.format("%s Convert.%s %s", sp[1], TO64, how), function() return sp[2](arg(how, "System.Int32", -7)) end, -7 }
            end
            for _, sp in ipairs(spellings("System.Int32", CMP)) do
                rows[#rows + 1] = { string.format("%s on a box: Int32 10:%s(%s 10)", sp[1], CMP, how), function()
                    return sp[2](sdk.create_int32(10), arg(how, "System.Int32", 10)) end, 0 }
                rows[#rows + 1] = { string.format("%s on a ValueType: Int32 10:%s(%s 10)", sp[1], CMP, how), function()
                    return sp[2](new_vt("System.Int32", 10), arg(how, "System.Int32", 10)) end, 0 }
            end
            local chow = how == "box" and "box:System.UInt16" or how
            for _, sp in ipairs(spellings("System.String", IDX)) do
                rows[#rows + 1] = { string.format("%s on a string: \"abcdef\":%s(%s 'c')", sp[1], IDX, chow), function()
                    return sp[2](sdk.create_managed_string("abcdef"), arg(chow, "System.Char", 0x63)) end, 2 }
            end
            rows[#rows + 1] = { "vt:call on a ValueType: DateTime 0:AddHours(Double 2.5) " .. how, function()
                local d = ValueType.new(sdk.find_type_definition("System.DateTime"))
                M("System.DateTime", "AddHours(System.Double)")
                return d:call("AddHours(System.Double)", arg(how, "System.Double", 2.5)):read_qword(0) & 0x3FFFFFFFFFFFFFFF
            end, 90000000000 }
        end
        return run(rows)
    end)

    -- arr[i] = v stores through the array's Set(Int32, T) for a ValueType (the argument path above) and through
    -- System.Array.SetValue(Object, Int32) for a box, which the engine unboxes: the box and ebox rows are controls
    -- that pass without the fix. Element 1 of three is written; elements 0 and 2 must stay 0.
    S:frame_test("arr[i] = a primitive ValueType or box stores the value in its element", function()
        local rows = {}
        local function store(elem, how, v, sv)
            local zero = show(bits(elem, (elem == "System.Single" or elem == "System.Double") and 0.0 or 0))
            return { string.format("%s[1] = %s %s", short(elem), how, show(sv == nil and v or sv)), function()
                local ok, arr = pcall(sdk.create_managed_array, elem, 3)
                if not ok or arr == nil then error(setmetatable({ what = elem .. "[]" }, ABSENT), 0) end
                arr[1] = arg(how, elem, v, sv)
                local e = {}
                for i = 0, 2 do e[#e + 1] = show(get(arr[i], 0x10, elem)) end
                return table.concat(e, " ")
            end, string.format("%s %s %s", zero, show(bits(elem, v)), zero) }
        end
        for _, x in ipairs({ { "System.Boolean", true }, { "System.Char", 0x3A9 }, { "System.SByte", -128 }, { "System.Byte", 0xA5 },
            { "System.Int16", -32768 }, { "System.UInt16", 0xFFFF }, { "System.Int32", -7 }, { "System.UInt32", 0xFFFFFFFF },
            { "System.Int64", (1 << 53) + 1 }, { "System.UInt64", -1 }, { "System.Single", -2.25 }, { "System.Double", 0.1 },
            { "System.StringComparison", 5 } }) do
            rows[#rows + 1] = store(x[1], "vt", x[2])
            if CREATE[x[1]] then rows[#rows + 1] = store(x[1], "box", x[2]) end
            rows[#rows + 1] = store(x[1], "ebox", x[2])
        end
        rows[#rows + 1] = store("System.Double", "vt:System.Int32", 5.0, 5)
        rows[#rows + 1] = store("System.Single", "vt:System.Double", 0.1, 0.1)
        rows[#rows + 1] = store("System.Int32", "vt:System.Double", 2, 2.75)
        rows[#rows + 1] = store("System.Int64", "vt:System.Int32", -7, -7)
        return run(rows)
    end)

    -- A call made from a hook callback while another call is in its method: each call has its own argument buffers
    -- (one per nesting level), so both get their own values. The outer call passes a ValueType and a box; its
    -- pre-hook records what the method received and makes calls with ValueType and box arguments of its own,
    -- including 16 on a via.mat4 (more arguments than the outer call has).
    local outer_t = sdk.find_type_definition("via.math")
    local outer = outer_t and outer_t:get_method("clamp(System.Double, System.Double, System.Double)")
    local armed, armed_tid, seen = false, nil, nil
    if outer then
        sdk.hook(outer, function(args)
            -- The game may clamp Doubles too, on any thread: only the test's own call counts.
            if not armed or thread.get_id() ~= armed_tid then return end
            armed = false
            seen = { received = string.format("%s %s %s", show(sdk.to_double(args[2])), show(sdk.to_double(args[3])), show(sdk.to_double(args[4]))) }
            local ok, r = pcall(function()
                local i64 = M("via.math", "clamp(System.Int64, System.Int64, System.Int64)"):call(nil,
                    arg("vt", "System.Int64", (1 << 40) + 3), arg("box", "System.Int64", -5), 1 << 41)
                local base = {}
                for k = 1, 16 do base[k] = 2.0 * k - 1 end
                base[2] = arg("vt", "System.Single", 3.0)
                base[9] = arg("box", "System.Single", 17.0)
                base[16] = arg("vt:System.Int32", "System.Single", 31.0, 31)
                local m = construct("via.mat4", ".ctor(" .. string.rep("System.Single", 16, ", ") .. ")", function(v)
                    return string.format("%g %g %g", v:read_float(4), v:read_float(32), v:read_float(60))
                end, table.unpack(base, 1, 16))
                local cmp = new_vt("System.Int32", 10):call("CompareTo(System.Int32)", arg("box", "System.Int32", 10))
                return string.format("%s | %s | %s", show(i64), m, show(cmp))
            end)
            seen.inner = ok and r or ("raised " .. tostring(r):sub(1, 200))
        end, function(retval) return retval end)
    end

    S:frame_test("a call made from a hook with primitive ValueType and box arguments leaves the interrupted call's alone", function(frame)
        if outer == nil then H.skip("via.math.clamp(System.Double, System.Double, System.Double) is not in this game") end
        if frame < 5 then return false end
        seen = nil
        local a, b = arg("vt", "System.Double", 2.5), arg("box", "System.Double", -1.25)
        armed, armed_tid = true, thread.get_id()
        local ok, r = pcall(outer.call, outer, nil, a, b, 3.75)
        armed = false
        H.truthy(seen ~= nil, "the hook on via.math.clamp(Double, Double, Double) fired for the test's own call")
        local wrong = {}
        if seen.received ~= "2.5 -1.25 3.75" then wrong[#wrong + 1] = "the outer call's method received " .. seen.received .. ", expected 2.5 -1.25 3.75" end
        local want_inner = string.format("%s | 3 17 31 | 0", show((1 << 40) + 3))
        if seen.inner ~= want_inner then wrong[#wrong + 1] = "the calls from the hook gave " .. seen.inner .. ", expected " .. want_inner end
        if not ok then wrong[#wrong + 1] = "the outer call raised " .. tostring(r):sub(1, 200)
        elseif not same(r, 2.5) then wrong[#wrong + 1] = "the outer call returned " .. show(r) .. ", expected 2.5" end
        H.truthy(#wrong == 0, table.concat(wrong, "; "))
        return true
    end)
end

-------------------------------------------------------------------------------------------------------------------
-- Scene access (via.* singletons exist in every game)
-------------------------------------------------------------------------------------------------------------------
-- A frame test: some games (re7) have no transforms in the scene yet when autorun scripts load.
S:frame_test("native singleton + call_native_func + scene components", function(frame)
    local sm_t = tdef("via.SceneManager")
    local sm = H.truthy(sdk.get_native_singleton("via.SceneManager"), "via.SceneManager singleton")
    local scene = H.truthy(sdk.call_native_func(sm, sm_t, "get_CurrentScene()"), "get_CurrentScene")
    H.truthy(H.type_name(scene):find("via.Scene", 1, true), "scene type " .. tostring(H.type_name(scene)))
    local comps = H.truthy(scene:call("findComponents(System.Type)", sdk.typeof("via.Transform")), "findComponents")
    if comps:get_size() == 0 then
        if frame < 600 then return false end
        error("no via.Transform in the current scene after 600 frames")
    end
    local t = comps[0]
    H.eq(H.type_name(t), "via.Transform")
    local go = H.truthy(t:call("get_GameObject"), "get_GameObject")
    H.eq(type(go:call("get_Name")), "string", "GameObject name")
    local pos = t:call("get_Position")
    H.eq(type(pos.x), "number", "position.x")
    return true
end)

S:test("sdk.get_thread_context", function()
    H.truthy(sdk.get_thread_context() ~= nil, "thread context")
end)

-------------------------------------------------------------------------------------------------------------------
-- Hooks (installed at the end of the frame in which sdk.hook is called; checked from a frame test)
-------------------------------------------------------------------------------------------------------------------
do
    local max = tdef("System.Math"):get_method("Max(System.Int32, System.Int32)")
    local mode, seen = nil, {}
    sdk.hook(max, function(args)
        if mode == nil then return end
        seen.a, seen.b = sdk.to_int64(args[2]) & 0xFFFFFFFF, sdk.to_int64(args[3]) & 0xFFFFFFFF
        seen.storage = thread.get_hook_storage()
        if seen.storage ~= nil then seen.storage.marker = mode end
        if mode == "args" then args[3] = sdk.to_ptr(100) end
        if mode == "skip" then return sdk.PreHookResult.SKIP_ORIGINAL end
    end, function(retval)
        if mode == nil then return retval end
        seen.post_storage = thread.get_hook_storage()
        if mode == "retval" or mode == "skip" then return sdk.to_ptr(42) end
        return retval
    end)

    S:frame_test("sdk.hook: args, return value, SKIP_ORIGINAL, hook storage", function(frame)
        if frame < 3 then return false end
        local function run(m, a, b)
            mode, seen = m, {}
            local ok, r = pcall(max.call, max, nil, a, b)
            mode = nil
            if not ok then error(r) end
            return r
        end
        H.eq(run("observe", 3, 7), 7, "unmodified call")
        H.eq(seen.a, 3, "args[2]"); H.eq(seen.b, 7, "args[3]")
        H.truthy(seen.storage ~= nil, "hook storage in pre")
        H.truthy(rawequal(seen.storage, seen.post_storage), "same hook storage in post")
        H.eq(seen.storage.marker, "observe", "storage contents")
        H.eq(run("args", 3, 7), 100, "modified args[3]")
        H.eq(run("retval", 3, 7), 42, "replaced return value")
        H.eq(run("skip", 3, 7), 42, "SKIP_ORIGINAL with post return value")
        return true
    end)
end

-------------------------------------------------------------------------------------------------------------------
-- sdk.hook across signatures: what the pre-hook sees in args (args[1] is the thread context; static methods have
-- their parameters from args[2], instance methods have this in args[2] and parameters from args[3]), changes to
-- args and return values, register vs stack arguments, int/float/double/bool/struct returns. Each hook only acts
-- on our own call (same case, same thread), since the game calls most of these methods too.
-------------------------------------------------------------------------------------------------------------------
do
    local armed_case, armed_tid = nil, nil

    local function i64(p) return sdk.to_int64(p) end
    local function i32(p) return sdk.to_int64(p) & 0xFFFFFFFF end
    local function dbl(x) return sdk.to_ptr((string.unpack("<i8", string.pack("<d", x)))) end

    -- def: args (list), this (instance object or nil), invoke(this, ...) (calls the method; default m:call), pre(args,
    -- seen) (reads into seen, may change args, may return a PreHookResult), post(retval, seen) (may return a
    -- replacement), check(result, seen) (assertions).
    local function hook_case(name, tn, sig, def)
        local t = sdk.find_type_definition(tn)
        local m = t and t:get_method(sig)
        local c = {}

        if m ~= nil then
            sdk.hook(m, function(args)
                if armed_case ~= c or thread.get_id() ~= armed_tid then return end
                c.seen.pre = true
                if def.pre then return def.pre(args, c.seen) end
            end, function(retval)
                if armed_case ~= c or thread.get_id() ~= armed_tid then return retval end
                c.seen.post = true
                c.seen.retval = retval
                if def.post then return def.post(retval, c.seen) end
                return retval
            end)
        end

        S:frame_test("sdk.hook " .. name, function(frame)
            if m == nil then H.skip(tn .. "." .. sig .. " is not in this game") end
            if frame < 3 then return false end
            c.seen = {}
            local this = def.this and def.this() or nil
            armed_case, armed_tid = c, thread.get_id()
            local call = def.invoke or function(obj, ...) return m:call(obj, ...) end
            local ok, result = pcall(call, this, table.unpack(def.args()))
            armed_case = nil
            if not ok then error(result, 0) end
            -- The test made this call itself, so a hook that didn't see it is a failure, not an absence.
            H.truthy(c.seen.pre, "the hook fired for the test's own call")
            H.truthy(c.seen.post, "post hook ran")
            c.seen.this = this
            def.check(result, c.seen)
            return true
        end)
    end

    hook_case("static, 3 Int32: read args, change the last one", "via.math", "clamp(System.Int32, System.Int32, System.Int32)", {
        args = function() return { 15, 0, 10 } end,
        pre = function(args, seen) seen.a = { i32(args[2]), i32(args[3]), i32(args[4]) }; args[4] = sdk.to_ptr(5) end,
        check = function(result, seen)
            H.eq(seen.a[1], 15, "args[2]"); H.eq(seen.a[2], 0, "args[3]"); H.eq(seen.a[3], 10, "args[4]")
            H.eq(result, 5, "clamp(15, 0, 5) after changing args[4]")
        end,
    })

    hook_case("static, 3 Int32: replace the Int32 return", "via.math", "clamp(System.Int32, System.Int32, System.Int32)", {
        args = function() return { 15, 0, 10 } end,
        post = function() return sdk.to_ptr(99) end,
        check = function(result) H.eq(result, 99, "replaced return value") end,
    })

    hook_case("static, 3 Single (xmm1-3): read args, change one", "via.math", "clamp(System.Single, System.Single, System.Single)", {
        args = function() return { 1.5, 0.0, 1.0 } end,
        pre = function(args, seen)
            seen.f = { sdk.to_float(args[2]), sdk.to_float(args[3]), sdk.to_float(args[4]) }
            args[4] = sdk.float_to_ptr(0.5)
        end,
        check = function(result, seen)
            H.eq(seen.f[1], 1.5, "args[2]"); H.eq(seen.f[2], 0.0, "args[3]"); H.eq(seen.f[3], 1.0, "args[4]")
            H.eq(result, 0.5, "clamp(1.5, 0, 0.5) after changing args[4]")
        end,
    })

    hook_case("static, 3 Single: replace the Single return (xmm0)", "via.math", "clamp(System.Single, System.Single, System.Single)", {
        args = function() return { 0.25, 0.0, 1.0 } end,
        post = function() return sdk.float_to_ptr(0.75) end,
        check = function(result) H.eq(result, 0.75, "replaced return value") end,
    })

    hook_case("static, 3 Double: read args", "via.math", "lerp(System.Double, System.Double, System.Double)", {
        args = function() return { -1.0, 1.0, 0.75 } end,
        pre = function(args, seen) seen.d = { sdk.to_double(args[2]), sdk.to_double(args[3]), sdk.to_double(args[4]) } end,
        check = function(result, seen)
            H.eq(seen.d[1], -1.0, "args[2]"); H.eq(seen.d[2], 1.0, "args[3]"); H.eq(seen.d[3], 0.75, "args[4]")
            H.near(result, 0.5, 1e-12, "result")
        end,
    })

    do
        local src, dst
        hook_case("static, 5 args (2 on the stack): read and change a stack arg", "System.Array",
            "Copy(System.Array, System.Int32, System.Array, System.Int32, System.Int32)", {
            args = function()
                src = string_array("a", "b", "c", "d")
                dst = string_array("w", "x", "y", "z")
                return { src, 1, dst, 2, 2 }
            end,
            pre = function(args, seen)
                seen.a = { H.type_name(sdk.to_managed_object(args[2])), i32(args[3]), H.type_name(sdk.to_managed_object(args[4])), i32(args[5]), i32(args[6]) }
                args[6] = sdk.to_ptr(1) -- length: copy one element instead of two
            end,
            check = function(_, seen)
                H.eq(seen.a[1], "System.String[]", "args[2] is an array"); H.eq(seen.a[2], 1, "args[3]")
                H.eq(seen.a[3], "System.String[]", "args[4] is an array"); H.eq(seen.a[4], 2, "args[5] (stack)")
                H.eq(seen.a[5], 2, "args[6] (stack)")
                H.eq(dst[2]:call("ToString"), "b", "copied element"); H.eq(dst[3]:call("ToString"), "z", "length changed to 1")
            end,
        })
    end

    hook_case("instance, Int32 + Char: this in args[2], change the Char", "System.String", "PadLeft(System.Int32, System.Char)", {
        this = function() return sdk.create_managed_string("ab") end,
        args = function() return { 5, 42 } end,
        pre = function(args, seen) seen.this_addr = i64(args[2]); seen.a = { i32(args[3]), i32(args[4]) & 0xFFFF }; args[4] = sdk.to_ptr(45) end,
        check = function(result, seen)
            H.eq(seen.this_addr, seen.this:get_address(), "args[2] is this")
            H.eq(seen.a[1], 5, "args[3]"); H.eq(seen.a[2], 42, "args[4]")
            H.eq(result, "---ab", "PadLeft(5, '-') after changing args[4]")
        end,
    })

    hook_case("instance, enum arg: change it, Boolean return follows", "System.String", "Equals(System.String, System.StringComparison)", {
        this = function() return sdk.create_managed_string("abc") end,
        args = function() return { "ABC", 5 } end,
        pre = function(args, seen) seen.cmp = i32(args[4]); args[4] = sdk.to_ptr(4) end,
        check = function(result, seen)
            H.eq(seen.cmp, 5, "args[4] (OrdinalIgnoreCase)")
            H.eq(result, false, "Equals with Ordinal after changing args[4]")
        end,
    })

    hook_case("instance: replace the Boolean return", "System.String", "Equals(System.String, System.StringComparison)", {
        this = function() return sdk.create_managed_string("abc") end,
        args = function() return { "ABC", 4 } end,
        post = function() return sdk.to_ptr(1) end,
        check = function(result) H.eq(result, true, "replaced return value") end,
    })

    -- A method returning a struct gets the return buffer as its first native argument, so for these args[1] is
    -- that buffer, args[2] the thread context, and the parameters (here pointers to the vectors) follow.
    hook_case("static, struct return (vec3) with struct args: args[1] is the return buffer", "via.vec3", "op_Addition(via.vec3, via.vec3)", {
        args = function() return { Vector3f.new(1, 2, 3), Vector3f.new(4, 5, 6) } end,
        pre = function(args, seen)
            seen.ret_buffer = i64(args[1])
            seen.ax = sdk.to_valuetype(args[3], "via.vec3"):read_float(0)
            seen.bz = sdk.to_valuetype(args[4], "via.vec3"):read_float(8)
        end,
        check = function(result, seen)
            H.eq(seen.ax, 1, "args[3] points at the first vector"); H.eq(seen.bz, 6, "args[4] points at the second vector")
            H.eq(i64(seen.retval), seen.ret_buffer, "post-hook retval is the return buffer")
            H.eq(result.x, 5); H.eq(result.y, 7); H.eq(result.z, 9)
        end,
    })

    -- Instance method of a value type returning a struct: return buffer, context, this, then the Double in xmm3.
    hook_case("value-type instance, struct return (DateTime) + Double: args[4] is the Double", "System.DateTime", "AddHours(System.Double)", {
        this = function() return ValueType.new(sdk.find_type_definition("System.DateTime")) end,
        invoke = function(this, ...) return this:call("AddHours(System.Double)", ...) end,
        args = function() return { 2.5 } end,
        pre = function(args, seen)
            seen.ret_buffer = i64(args[1])
            seen.hours = sdk.to_double(args[4])
            args[4] = dbl(1.0)
        end,
        check = function(result, seen)
            H.eq(seen.hours, 2.5, "args[4]")
            H.eq(i64(seen.retval), seen.ret_buffer, "post-hook retval is the return buffer")
            -- The top two bits of DateTime's data are its Kind (some games set Local); the rest are ticks.
            H.eq(result:read_qword(0) & 0x3FFFFFFFFFFFFFFF, 36000000000, "ticks of AddHours(1.0) after changing args[4]")
        end,
    })

    -- Four Single parameters after context and this: two in xmm2/xmm3, two on the stack.
    hook_case("value-type instance, 4 Single (2 on the stack): read them, change a register and a stack one", "via.vec4",
        ".ctor(System.Single, System.Single, System.Single, System.Single)", {
        this = function() return ValueType.new(sdk.find_type_definition("via.vec4")) end,
        invoke = function(this, ...) this:call(".ctor(System.Single, System.Single, System.Single, System.Single)", ...); return this end,
        args = function() return { 1.0, 2.0, 3.0, 4.0 } end,
        pre = function(args, seen)
            seen.f = { sdk.to_float(args[3]), sdk.to_float(args[4]), sdk.to_float(args[5]), sdk.to_float(args[6]) }
            args[3] = sdk.float_to_ptr(0.5)
            args[6] = sdk.float_to_ptr(8.0)
        end,
        check = function(v, seen)
            H.eq(seen.f[1], 1.0, "args[3] (xmm2)"); H.eq(seen.f[2], 2.0, "args[4] (xmm3)")
            H.eq(seen.f[3], 3.0, "args[5] (stack)"); H.eq(seen.f[4], 4.0, "args[6] (stack)")
            H.eq(v:read_float(0), 0.5, "x after changing args[3]"); H.eq(v:read_float(4), 2.0, "y")
            H.eq(v:read_float(8), 3.0, "z"); H.eq(v:read_float(12), 8.0, "w after changing args[6]")
        end,
    })

    hook_case("static: replace the Double return (xmm0)", "System.Math", "Sqrt(System.Double)", {
        args = function() return { 16.0 } end,
        pre = function(args, seen) seen.d = sdk.to_double(args[2]) end,
        post = function() return dbl(2.5) end,
        check = function(result, seen)
            H.eq(seen.d, 16.0, "args[2]")
            H.eq(result, 2.5, "replaced return value")
        end,
    })

    -- Skipping a struct-returning method leaves the return buffer unwritten, so it holds whatever invoke's buffer held
    -- before: not zeros (seen -1.0e-26, -5.1e-26 and 3.7e-40 for x across builds). The defined outcome is that the
    -- original's result (9,9,9) - (1,2,3) = (8,7,6) never lands there.
    hook_case("static, struct return: SKIP_ORIGINAL skips the original", "via.vec3", "op_Subtraction(via.vec3, via.vec3)", {
        args = function() return { Vector3f.new(9, 9, 9), Vector3f.new(1, 2, 3) } end,
        pre = function(args, seen) seen.ret_buffer = i64(args[1]); return sdk.PreHookResult.SKIP_ORIGINAL end,
        post = function(retval, seen) return sdk.to_ptr(seen.ret_buffer) end,
        check = function(result)
            H.truthy(not (result.x == 8.0 and result.y == 7.0 and result.z == 6.0), "the original ran and returned (8, 7, 6)")
        end,
    })
end

-------------------------------------------------------------------------------------------------------------------
-- Math types
-------------------------------------------------------------------------------------------------------------------
S:test("Vector2f / Vector3f / Vector4f", function()
    local a, b = Vector3f.new(1, 2, 3), Vector3f.new(4, 5, 6)
    local s = a + b
    H.eq(s.x, 5); H.eq(s.z, 9)
    local d = b - a
    H.eq(d.y, 3)
    H.eq(a:dot(b), 32, "dot")
    local c = Vector3f.new(1, 0, 0):cross(Vector3f.new(0, 1, 0))
    H.eq(c.z, 1, "cross")
    H.near(Vector3f.new(3, 4, 0):length(), 5, 1e-5, "length")
    H.near(Vector3f.new(0, 0, 9):normalized().z, 1, 1e-6, "normalized")
    local m = a * 2.0
    H.eq(m.y, 4, "vec * scalar")
    local l = Vector3f.new(0, 0, 0):lerp(Vector3f.new(10, 10, 10), 0.25)
    H.near(l.x, 2.5, 1e-5, "lerp")
    local v2 = Vector2f.new(3, 4)
    H.near(v2:length(), 5, 1e-5, "vec2 length")
    H.eq(v2:to_vec3().z, 0, "vec2 to_vec3")
    local v4 = Vector4f.new(1, 2, 3, 4)
    H.eq(v4:to_vec3().z, 3, "vec4 to_vec3")
    local cl = a:clone(); cl.x = 100
    H.eq(a.x, 1, "clone is a copy")
end)

S:test("Matrix4x4f", function()
    local id = Matrix4x4f.identity()
    H.eq(id[0].x, 1); H.eq(id[1].y, 1); H.eq(id[3].w, 1); H.eq(id[0].y, 0)
    local v = id * Vector4f.new(1, 2, 3, 1)
    H.eq(v.x, 1); H.eq(v.z, 3)
    local t = Matrix4x4f.new(1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 5, 6, 7, 1)
    local moved = t * Vector4f.new(1, 1, 1, 1)
    H.eq(moved.x, 6, "translation x"); H.eq(moved.z, 8, "translation z")
    local inv = t:inverse() * t
    H.near(inv[3].x, 0, 1e-5, "inverse"); H.near(inv[0].x, 1, 1e-5, "inverse diagonal")
    local q = id:to_quat()
    H.near(q.w, 1, 1e-6, "to_quat")
end)

S:test("Quaternion", function()
    local id = Quaternion.identity()
    H.eq(id.w, 1); H.eq(id.x, 0)
    local v = id * Vector3f.new(1, 2, 3)
    H.near(v.y, 2, 1e-6, "identity rotate")
    local half = math.sqrt(0.5)
    local rz = Quaternion.new(half, 0, 0, half) -- 90 degrees about +Z (w, x, y, z)
    local r = rz * Vector3f.new(1, 0, 0)
    H.near(r.x, 0, 1e-5, "rot x"); H.near(r.y, 1, 1e-5, "rot y")
    H.near(rz:length(), 1, 1e-6, "length")
    H.near(rz:dot(rz), 1, 1e-6, "dot")
    local s = id:slerp(rz, 0.5)
    H.near(s:length(), 1, 1e-5, "slerp unit")
    local back = rz * rz:inverse()
    H.near(back.w, 1, 1e-5, "q * inverse")
    H.near(rz:to_mat4()[1].x, -1, 1e-5, "to_mat4")
end)

-------------------------------------------------------------------------------------------------------------------
-- imgui (frame tests run inside a window)
-------------------------------------------------------------------------------------------------------------------
S:frame_test("imgui widgets return documented values", function(frame)
    return H.in_window("rftest api: widgets", function(opened)
        H.eq(type(opened), "boolean", "begin_window")
        H.eq(imgui.button("rftest button"), false, "button not clicked")
        local changed, value = imgui.checkbox("rftest checkbox", true)
        H.eq(changed, false); H.eq(value, true)
        changed, value = imgui.slider_float("rftest slider", 0.25, 0.0, 1.0)
        H.eq(changed, false); H.near(value, 0.25, 1e-6, "slider value")
        local c2, v2 = imgui.slider_int("rftest slider_int", 3, 0, 10)
        H.eq(c2, false); H.eq(v2, 3)
        local c3, v3 = imgui.input_text("rftest input", "text")
        H.eq(c3, false); H.eq(v3, "text")
        local c4, v4 = imgui.combo("rftest combo", 2, { "a", "b", "c" })
        H.eq(c4, false); H.eq(v4, 2)
        local c5, v5 = imgui.drag_float3("rftest drag3", Vector3f.new(1, 2, 3), 0.1, 0.0, 10.0)
        H.eq(c5, false); H.eq(v5.z, 3)
        local sz = imgui.calc_text_size("rftest")
        H.truthy(sz.x > 0 and sz.y > 0, "calc_text_size")
        H.truthy(imgui.get_window_size().x > 0, "get_window_size")
        H.truthy(imgui.get_display_size().x > 0, "get_display_size")
        return true
    end)
end)

S:frame_test("imgui id stack, trees, tables, styles", function(frame)
    return H.in_window("rftest api: layout", function()
        imgui.push_id("rftest"); local a = imgui.get_id("x"); imgui.pop_id()
        H.ne(a, imgui.get_id("x"), "push_id changes ids")
        imgui.set_next_item_open(false)
        if imgui.tree_node("rftest tree") then imgui.tree_pop(); error("collapsed tree node reported open") end
        if imgui.begin_table("rftest api table", 2) then
            imgui.table_setup_column("one"); imgui.table_setup_column("two")
            imgui.table_headers_row()
            imgui.table_next_row(); imgui.table_next_column(); imgui.text("1"); imgui.table_next_column(); imgui.text("2")
            local cols = imgui.table_get_column_count()
            imgui.end_table()
            H.eq(cols, 2, "table_get_column_count")
        else
            error("begin_table returned false")
        end
        imgui.push_style_color(0, 0xFF00FF00); imgui.text("rftest colored"); imgui.pop_style_color(1)
        imgui.push_item_width(100); H.near(imgui.calc_item_width(), 100, 1, "push_item_width"); imgui.pop_item_width()
        local x0 = imgui.get_cursor_pos().x
        imgui.indent(12); H.near(imgui.get_cursor_pos().x - x0, 12, 0.5, "indent"); imgui.unindent(12)
        return true
    end)
end)

S:frame_test("imgui draw lists accept documented arguments", function(frame)
    return H.in_window("rftest api: draw list", function()
        local dl = H.truthy(imgui.get_window_draw_list(), "get_window_draw_list")
        local p = imgui.get_cursor_screen_pos()
        dl:add_line(p, Vector2f.new(p.x + 50, p.y), 0xFFFFFFFF, 1.0)
        dl:add_rect(p, Vector2f.new(p.x + 50, p.y + 20), 0xFFFFFFFF, 0, 0, 1.0)
        dl:add_circle(Vector2f.new(p.x + 80, p.y + 10), 10, 0xFFFFFFFF, 16, 1.0)
        dl:add_text(Vector2f.new(p.x + 100, p.y), 0xFFFFFFFF, "rftest")
        dl:path_clear(); dl:path_line_to(p); dl:path_line_to(Vector2f.new(p.x + 10, p.y + 10)); dl:path_stroke(0xFFFFFFFF, 0, 1.0)
        H.truthy(imgui.get_background_draw_list() ~= nil, "background draw list")
        return true
    end)
end)

-------------------------------------------------------------------------------------------------------------------
-- draw (screen/world helpers; valid during on_frame)
-------------------------------------------------------------------------------------------------------------------
S:frame_test("draw: 2D primitives", function(frame)
    draw.text("rftest", 10, 10, 0xFFFFFFFF)
    draw.filled_rect(10, 30, 20, 10, 0x8000FF00)
    draw.outline_rect(10, 30, 20, 10, 0xFFFFFFFF)
    draw.line(10, 50, 40, 50, 0xFFFFFFFF)
    draw.filled_circle(60, 40, 5, 0xFFFFFFFF, 12)
    return true
end)

S:frame_test("draw.world_to_screen", function(frame)
    local p = draw.world_to_screen(Vector3f.new(0, 0, 0))
    H.truthy(p == nil or type(p.x) == "number", "world_to_screen returns nil or a Vector2f")
    return true
end)

-- The box a ValueType gets for a System.Enum method is a temporary engine object. A first version of that code took
-- and released a reference on it: one call returned the right string, but 2000 calls per frame raised exceptions and
-- crashed RE9 and SF6 within a frame. Runs last, recorded as FAIL before it starts, because the failure is a crash.
-- (It doesn't check other objects for corruption: when it was written, arrays a script holds across frames with
-- add_ref() were corrupted without any of these calls, on master too, so such a check couldn't tell the box apart.
-- That was a separate bug, fixed since; the regression test "an array kept with add_ref() stays intact across frames"
-- covers it.)
do
    local names = { [0] = "Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday" }
    S:last_frame_test("ValueType System.Enum calls stay correct under load (2000 per frame, 30 frames)", function(frame)
        local dow = tdef("System.DayOfWeek")
        for i = 1, 2000 do
            local v = ValueType.new(dow)
            v:write_dword(0, i % 7)
            H.eq(v:call("ToString()"), names[i % 7], string.format("frame %d call %d", frame, i))
        end
        return frame >= 30
    end)
end

S:finish()
