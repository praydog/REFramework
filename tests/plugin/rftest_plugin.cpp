// rftest plugin: tests for REFramework's C plugin API (include/reframework/API.h) and its C++ wrapper (API.hpp,
// which the C# API is built on). Game-agnostic: uses only System.* and via.* types.
//
// Two suites, written like the Lua ones to reframework/data/rftest/results/<suite>.json:
//   plugin_api         documented plugin API behavior; every test passes on a healthy build.
//   plugin_regression  bugs fixed in the 2026-11 bug hunt; fail without the fixes.
//
// plugin_regression also runs Lua code in a Lua state the plugin creates (create_script_state), through the copy of
// dependencies/lua that build.bat compiles into the plugin.
//
// The two callback re-entrancy tests run late because, without the fix, they deadlock the game. Before running them
// the plugin waits for the Lua suites' result files (or a frame budget), writes every result so far, and pre-records
// those two tests as FAIL, so a hang still leaves a complete results file behind. The two-state test (a plugin's Lua
// state calling on its own thread while the main state calls), the three swap chain tests (swap chains the plugin
// creates for a window of its own and for the game's window; the second and third deadlock the game without the fix)
// and the three tests of Presents for a window of the plugin's own (the second and third deadlock the game without the
// fixes) run after them, in that order, and are pre-recorded with them. The device change tests run last.
// The managed frame test at the game's teardown runs in the game's TerminateScene entry, while the runner closes the
// game: it is pre-recorded as FAIL ("at shutdown:", which the runner does not wait for); the callback only records what
// it sees, and a worker thread replaces the result.
//
// It also registers functions in REFramework's Lua state for the Lua regression suite: rftest_peek(address, size), a
// guarded raw memory read (nil instead of a crash when the memory isn't readable), rftest_poke(address, value, size),
// its guarded write, rftest_fault_in_engine_call / rftest_engine_call_faults (a delegate method that faults inside an
// engine frame), rftest_fault_at (a delegate method that faults at an instruction of the plugin's own),
// rftest_log_lines (counts lines of REFramework's log) and the rftest_two_states_* functions the suite's helper for the
// two-state test calls.
//
// Build: tests/plugin/build.bat (MSVC, C++20; links dependencies/lua). Install: copy rftest_plugin.dll to
// reframework/plugins.

#include <windows.h>
#include <dbt.h>
#include <dxgi1_2.h>
#define DIRECTINPUT_VERSION 0x0800
#include <dinput.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

#include <reframework/API.hpp>

#include <lua.hpp>

using API = reframework::API;

namespace {
const REFrameworkPluginInitializeParam* g_param{};

struct Result {
    std::string name;
    std::string status;
    std::string detail;
};

struct Suite {
    std::string name;
    std::vector<Result> results;

    void record(const std::string& test, bool ok, const std::string& detail = {}) {
        set(test, ok ? "PASS" : "FAIL", detail);
    }

    // Replaces an earlier entry only if it was pre-recorded as pending (the deadlock tests record their FAIL first) or
    // as "at shutdown:" (a test that can only run at the game's exit; the runner does not wait for it, and reads the
    // results after the exit); any other repeat of a name is a FAIL of its own, so a PASS can never hide a FAIL.
    void set(const std::string& test, const char* status, const std::string& detail) {
        for (auto& r : results) {
            if (r.name == test) {
                if (r.detail.rfind("pending:", 0) == 0 || r.detail.rfind("at shutdown:", 0) == 0) {
                    r.status = status;
                    r.detail = detail;
                    log(r);
                } else {
                    results.push_back({test + " (duplicate name)", "FAIL", std::string{"recorded twice; second: "} + status + " " + detail});
                    log(results.back());
                }
                return;
            }
        }

        results.push_back({test, status, detail});
        log(results.back());
    }

    void log(const Result& r) const {
        g_param->functions->log_info("[rftest] %s: %s %s%s%s", name.c_str(), r.status.c_str(), r.name.c_str(),
            r.detail.empty() ? "" : " -- ", r.detail.c_str());
    }

    void write() const;
};

Suite g_api{"plugin_api"};
Suite g_regression{"plugin_regression"};

std::string fmt(const char* format, ...) {
    char buf[1024];
    va_list args;
    va_start(args, format);
    vsnprintf(buf, sizeof(buf), format, args);
    va_end(args);
    return buf;
}

// Calls a C API list function (out buffer, size in bytes, out count) with a growing buffer and returns the full count.
template <typename T>
unsigned int full_count(REFrameworkResult (*fn)(T*, unsigned int, unsigned int*)) {
    for (size_t n = 64; n <= (1u << 20); n *= 2) {
        std::vector<T> buf(n);
        unsigned int count = 0;

        if (fn(buf.data(), (unsigned int)(n * sizeof(T)), &count) == REFRAMEWORK_ERROR_NONE) {
            return count;
        }
    }

    return 0;
}

std::filesystem::path game_dir() {
    wchar_t buf[MAX_PATH]{};
    GetModuleFileNameW(nullptr, buf, MAX_PATH);
    return std::filesystem::path{buf}.parent_path();
}

std::filesystem::path results_dir() {
    return game_dir() / "reframework" / "data" / "rftest" / "results";
}

std::string json_escape(const std::string& s) {
    std::string out;

    for (const auto c : s) {
        switch (c) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if ((unsigned char)c < 0x20) {
                out += fmt("\\u%04x", (unsigned char)c);
            } else {
                out += c;
            }
        }
    }

    return out;
}

void Suite::write() const {
    int pass = 0, fail = 0, skip = 0;

    for (const auto& r : results) {
        if (r.status == "PASS") ++pass;
        else if (r.status == "SKIP") ++skip;
        else ++fail;
    }

    std::error_code ec{};
    std::filesystem::create_directories(results_dir(), ec);

    const auto path = results_dir() / (name + ".json");
    const auto tmp = std::filesystem::path{path}.concat(".tmp");

    {
        std::ofstream f{tmp, std::ios::trunc};
        const auto game = g_param->version->game_name != nullptr ? g_param->version->game_name : "";
        f << "{\"suite\":\"" << json_escape(name) << "\",\"game\":\"" << json_escape(game) << "\",\"pass\":" << pass
          << ",\"fail\":" << fail << ",\"skip\":" << skip << ",\"tests\":[";

        for (size_t i = 0; i < results.size(); ++i) {
            const auto& r = results[i];
            f << (i ? "," : "") << "{\"name\":\"" << json_escape(r.name) << "\",\"status\":\"" << r.status
              << "\",\"detail\":\"" << json_escape(r.detail) << "\"}";
        }

        f << "]}";
    }

    // The Lua regression suite (every frame while it waits for this suite) and the runner read the results files, and
    // the rename can fail while the file is open there (seen once in 51 runs: RE4, "results NOT written", the last
    // result lost). Retry for up to a second.
    std::filesystem::rename(tmp, path, ec);
    const auto first_error = ec ? ec.message() : std::string{};
    int retries = 0;
    for (; ec && retries < 50; ++retries) {
        Sleep(20);
        std::filesystem::rename(tmp, path, ec);
    }
    g_param->functions->log_info("[rftest] %s: DONE pass=%d fail=%d skip=%d (results %s)%s%s", name.c_str(), pass, fail, skip,
        ec ? "NOT written" : "written", retries > 0 ? fmt(" after %d retries; first rename error: ", retries).c_str() : "",
        first_error.c_str());
}

// ----------------------------------------------------------------------------------------------------------------
// Counters for callback tests
// ----------------------------------------------------------------------------------------------------------------
std::atomic<int> g_presents{0};
std::atomic<int> g_pre_update{0};
std::atomic<int> g_post_update{0};
std::atomic<int> g_imgui_frames{0};
std::atomic<int> g_lua_created{0};

// ----------------------------------------------------------------------------------------------------------------
// plugin_api: tests that run during initialize
// ----------------------------------------------------------------------------------------------------------------
void api_init_tests() {
    auto& S = g_api;
    const auto& api = API::get();
    const auto tdb = api->tdb();

    S.record("version", g_param->version->major == REFRAMEWORK_PLUGIN_VERSION_MAJOR && g_param->version->minor >= 0,
        fmt("%d.%d.%d", g_param->version->major, g_param->version->minor, g_param->version->patch));
    S.record("game name", g_param->version->game_name != nullptr && g_param->version->game_name[0] != '\0',
        g_param->version->game_name ? g_param->version->game_name : "(null)");
    S.record("renderer data", g_param->renderer_data != nullptr &&
        (g_param->renderer_data->renderer_type == REFRAMEWORK_RENDERER_D3D11 || g_param->renderer_data->renderer_type == REFRAMEWORK_RENDERER_D3D12),
        g_param->renderer_data ? fmt("type %d", g_param->renderer_data->renderer_type) : "null");

    S.record("tdb type count", tdb->get_num_types() > 1000, fmt("%u types", tdb->get_num_types()));

    const auto str_t = tdb->find_type("System.String");
    const auto int_t = tdb->find_type("System.Int32");
    const auto math_t = tdb->find_type("System.Math");
    const auto vec3_t = tdb->find_type("via.vec3");

    if (str_t == nullptr || int_t == nullptr || math_t == nullptr || vec3_t == nullptr) {
        S.record("find_type (System.String, System.Int32, System.Math, via.vec3)", false);
        return;
    }

    S.record("TypeDefinition names", str_t->get_full_name() == "System.String" && std::string{str_t->get_name()} == "String" &&
        std::string{str_t->get_namespace()} == "System", str_t->get_full_name());
    S.record("TypeDefinition value types", !str_t->is_valuetype() && int_t->is_valuetype() && int_t->get_valuetype_size() == 4,
        fmt("Int32 valuetype size %u", int_t->get_valuetype_size()));
    S.record("TypeDefinition parent / derivation", str_t->get_parent_type() != nullptr &&
        str_t->get_parent_type()->get_full_name() == "System.Object" && str_t->is_derived_from("System.Object"));
    S.record("tdb find_type of a missing type", tdb->find_type("rftest.NoSuchType") == nullptr);

    const auto substring = str_t->find_method("Substring(System.Int32, System.Int32)");
    if (substring == nullptr) {
        S.record("find_method with signature", false);
    } else {
        const auto params = substring->get_params();
        const auto ret = substring->get_return_type();
        S.record("Method signature", substring->get_num_params() == 2 && params.size() == 2 &&
            params[0].t != nullptr && ((API::TypeDefinition*)params[0].t)->get_full_name() == "System.Int32" &&
            ret != nullptr && ret->get_full_name() == "System.String" && !substring->is_static() &&
            substring->get_declaring_type() == str_t && substring->get_function_raw() != nullptr,
            fmt("%u params", substring->get_num_params()));
    }

    const auto methods = str_t->get_methods();
    const auto fields = vec3_t->get_fields();
    S.record("TypeDefinition get_methods / get_num_methods", methods.size() == str_t->get_num_methods() && methods.size() > 10,
        fmt("%zu methods", methods.size()));
    S.record("TypeDefinition get_fields / get_num_fields", fields.size() == vec3_t->get_num_fields() && fields.size() >= 3,
        fmt("%zu fields", fields.size()));

    const auto y = vec3_t->find_field("y");
    S.record("Field lookup and offset (via.vec3.y)", y != nullptr && y->get_offset_from_fieldptr() == 4 &&
        y->get_type() != nullptr && y->get_type()->get_full_name() == "System.Single" && !y->is_static(),
        y ? fmt("offset %u", y->get_offset_from_fieldptr()) : "missing");

    // get_param_modifiers (API 1.16): one byte per parameter, 0 = by value, 2 = by reference (out/ref), the count through
    // out_len; a buffer shorter than the parameter count gets REFRAMEWORK_ERROR_OUT_TOO_SMALL and nothing written past
    // out_size. The out parameter is TryParse's (Int32's, else the first of these types that has it).
    {
        const char* name = "Method get_param_modifiers: by value, out parameter, count, too-small buffer";
        const auto sdk = g_param->sdk;
        const auto max_m = math_t->find_method("Max(System.Int32, System.Int32)");
        const auto get_type_m = tdb->find_method("System.Object", "GetType");
        API::Method* try_parse{};
        std::string try_parse_name{};

        for (const char* tn : {"System.Int32", "System.Int64", "System.Double", "System.Single", "System.UInt32"}) {
            const auto t = tdb->find_type(tn);
            const auto sig = std::string{"TryParse(System.String, "} + tn + ")";

            if (try_parse = t != nullptr ? t->find_method(sig) : nullptr; try_parse != nullptr) {
                try_parse_name = std::string{tn} + "." + sig;
                break;
            }
        }

        if (try_parse == nullptr || max_m == nullptr || get_type_m == nullptr) {
            S.set(name, "SKIP", fmt("not in this game:%s%s%s", try_parse == nullptr ? " TryParse(System.String, out T) of Int32/Int64/Double/Single/UInt32" : "",
                max_m == nullptr ? " System.Math.Max(Int32, Int32)" : "", get_type_m == nullptr ? " System.Object.GetType()" : ""));
        } else {
            std::string wrong{};
            const auto show = [](const unsigned char* b, unsigned int n) {
                std::string s{};
                for (unsigned int i = 0; i < n; ++i) s += fmt("%s%u", i > 0 ? " " : "", b[i]);
                return s;
            };
            // Calls the C function with out_size bytes of room in a buffer of 0xCC and checks the result, the count and
            // the bytes; the byte after the count (after out_size for the error) must stay 0xCC.
            const auto check = [&](const char* what, API::Method* m, unsigned int out_size, REFrameworkResult want_r,
                                   unsigned int want_len, std::vector<unsigned char> want) {
                unsigned char buf[8];
                memset(buf, 0xCC, sizeof(buf));
                unsigned int len = 0xDEAD;
                const auto r = sdk->method->get_param_modifiers(*m, buf, out_size, &len);
                const auto written = want_r == REFRAMEWORK_ERROR_NONE ? want_len : out_size;
                bool ok = r == want_r && (want_r != REFRAMEWORK_ERROR_NONE || len == want_len) && buf[written] == 0xCC;
                for (size_t i = 0; i < want.size(); ++i) ok = ok && buf[i] == want[i];
                if (!ok) {
                    wrong += fmt("%s%s: result %d, out_len %u, bytes [%s], expected result %d%s [%s] and byte %u untouched (0xcc, is 0x%02x)",
                        wrong.empty() ? "" : "; ", what, r, len, show(buf, out_size > 4 ? 4 : out_size).c_str(), want_r,
                        want_r == REFRAMEWORK_ERROR_NONE ? fmt(", out_len %u", want_len).c_str() : "", show(want.data(), (unsigned int)want.size()).c_str(),
                        written, buf[written]);
                }
            };
            check("System.Math.Max(Int32, Int32)", max_m, 4, REFRAMEWORK_ERROR_NONE, 2, {0, 0});
            check(try_parse_name.c_str(), try_parse, 4, REFRAMEWORK_ERROR_NONE, 2, {0, 2});
            check("System.Object.GetType()", get_type_m, 4, REFRAMEWORK_ERROR_NONE, 0, {});
            check((try_parse_name + " with out_size 1").c_str(), try_parse, 1, REFRAMEWORK_ERROR_OUT_TOO_SMALL, 0, {});
            // The C++ wrapper the C# API uses.
            const auto wrapped = try_parse->get_param_modifiers();
            if (wrapped != std::vector<uint8_t>{0, 2}) {
                wrong += fmt("%sAPI::Method::get_param_modifiers() of %s: [%s], expected [0 2]", wrong.empty() ? "" : "; ", try_parse_name.c_str(),
                    show(wrapped.data(), (unsigned int)wrapped.size()).c_str());
            }
            S.record(name, wrong.empty(), wrong.empty() ? fmt("Max(Int32, Int32) [0 0], %s [0 2], GetType() 0 parameters, out_size 1 refused", try_parse_name.c_str()) : wrong);
        }
    }
}

// Runs on the game thread once the game is up (from on_pre_application_entry).
void api_runtime_tests() {
    auto& S = g_api;
    const auto& api = API::get();
    const auto tdb = api->tdb();
    const auto str_t = tdb->find_type("System.String");
    const auto math_t = tdb->find_type("System.Math");

    S.record("get_vm_context", api->get_vm_context() != nullptr);

    // Managed strings and instance invoke.
    auto s = api->create_managed_string_normal("RfTest");
    if (s == nullptr) {
        S.record("create_managed_string_normal", false);
    } else {
        s->add_ref();
        const auto td = s->get_type_definition();
        S.record("ManagedObject type / is_managed_object", td == str_t && s->is_managed_object() &&
            s->get_vm_obj_type() == REFRAMEWORK_VM_OBJ_TYPE_STRING, td ? td->get_full_name() : "null");
        const auto len = s->invoke("get_Length", {});
        S.record("Method::invoke instance (String.get_Length)", !len.exception_thrown && len.dword == 6, fmt("%u", len.dword));
        const auto upper = s->invoke("ToUpper", {});
        const auto upper_obj = (API::ManagedObject*)upper.ptr;
        S.record("Method::invoke returning an object (String.ToUpper)", !upper.exception_thrown && upper_obj != nullptr &&
            upper_obj->get_type_definition() == str_t);
        const auto rc = s->get_ref_count();
        s->add_ref();
        const auto rc2 = s->get_ref_count();
        s->release();
        S.record("ManagedObject add_ref / release", rc2 == rc + 1 && s->get_ref_count() == rc, fmt("%d -> %d", rc, rc2));
        s->release();
    }

    const auto wide = api->create_managed_string(L"wide");
    S.record("create_managed_string (wchar_t)", wide != nullptr && wide->get_type_definition() == str_t);

    // Static invoke: arguments are 8-byte slots.
    const auto max_m = math_t->find_method("Max(System.Int32, System.Int32)");
    const auto sqrt_m = math_t->find_method("Sqrt(System.Double)");
    if (max_m != nullptr) {
        std::vector<void*> args{(void*)(uintptr_t)3, (void*)(uintptr_t)7};
        const auto r = max_m->invoke(nullptr, args);
        S.record("Method::invoke static Int32 (Math.Max)", !r.exception_thrown && r.dword == 7, fmt("%u", r.dword));
    } else {
        S.record("Method::invoke static Int32 (Math.Max)", false, "method missing");
    }
    if (sqrt_m != nullptr) {
        double four = 4.0;
        void* slot{};
        memcpy(&slot, &four, sizeof(four));
        const auto r = sqrt_m->invoke(nullptr, std::vector<void*>{slot});
        S.record("Method::invoke static Double (Math.Sqrt)", !r.exception_thrown && r.d == 2.0, fmt("%f", r.d));
    } else {
        S.record("Method::invoke static Double (Math.Sqrt)", false, "method missing");
    }

    // Invoke argument-size validation (documented: in_args_size must match).
    if (max_m != nullptr) {
        void* one[1]{(void*)(uintptr_t)3};
        reframework::InvokeRet out{};
        const auto r = g_param->sdk->method->invoke(*max_m, nullptr, one, sizeof(one), &out, sizeof(out));
        S.record("invoke rejects a wrong argument count", r == REFRAMEWORK_ERROR_IN_ARGS_SIZE_MISMATCH, fmt("result %d", r));
    } else {
        S.record("invoke rejects a wrong argument count", false, "System.Math.Max(Int32, Int32) missing");
    }

    // Types and singletons.
    const auto rt = api->typeof("System.String");
    S.record("typeof", rt != nullptr && rt->get_type_definition() != nullptr &&
        rt->get_type_definition()->get_full_name().find("RuntimeType") != std::string::npos,
        rt && rt->get_type_definition() ? rt->get_type_definition()->get_full_name() : "null");
    S.record("get_native_singleton(via.SceneManager)", api->get_native_singleton("via.SceneManager") != nullptr);
    const auto natives = api->get_native_singletons();
    const auto native_count = full_count<REFrameworkNativeSingleton>(g_param->sdk->functions->get_native_singletons);
    S.record("get_native_singletons returns every native singleton", native_count > 0 && natives.size() == native_count,
        fmt("API.hpp %zu, C API %u", natives.size(), native_count));

    const auto arr = api->create_managed_array(tdb->find_type("System.Int32"), 5);
    S.record("create_managed_array", arr != nullptr && arr->get_vm_obj_type() == REFRAMEWORK_VM_OBJ_TYPE_ARRAY &&
        arr->get_type_definition() != nullptr && arr->get_type_definition()->get_full_name() == "System.Int32[]",
        arr && arr->get_type_definition() ? arr->get_type_definition()->get_full_name() : "null");
}

// Hooks: installed from the game thread, exercised by invoking the hooked method.
std::atomic<int> g_hook_mode{0}; // 0 off, 1 observe, 2 replace return value, 3 skip original
int g_hook_argc{0};
uint32_t g_hook_a{0}, g_hook_b{0};
bool g_hook_post{false};

int hook_pre(int argc, void** argv, REFrameworkTypeDefinitionHandle*, unsigned long long) {
    const auto mode = g_hook_mode.load();
    if (mode == 0) return REFRAMEWORK_HOOK_CALL_ORIGINAL;
    g_hook_argc = argc;
    // argv[0] is the thread context; a static method's parameters follow.
    g_hook_a = (uint32_t)(uintptr_t)argv[1];
    g_hook_b = (uint32_t)(uintptr_t)argv[2];
    return mode == 3 ? REFRAMEWORK_HOOK_SKIP_ORIGINAL : REFRAMEWORK_HOOK_CALL_ORIGINAL;
}

void hook_post(void** ret_val, REFrameworkTypeDefinitionHandle, unsigned long long) {
    const auto mode = g_hook_mode.load();
    if (mode == 0) return;
    g_hook_post = true;
    if (mode == 2 || mode == 3) *ret_val = (void*)(uintptr_t)42;
}

unsigned int g_hook_id{};
API::Method* g_hook_method{};

void api_hook_install() {
    g_hook_method = API::get()->tdb()->find_type("System.Math")->find_method("Max(System.Int32, System.Int32)");
    if (g_hook_method != nullptr) {
        g_hook_id = g_hook_method->add_hook(hook_pre, hook_post, false);
    }
}

void api_hook_test() {
    auto& S = g_api;

    if (g_hook_method == nullptr) {
        S.set("add_hook: args, return value, SKIP_ORIGINAL", "SKIP", "System.Math.Max(Int32, Int32) missing");
        return;
    }

    auto run = [](int mode) {
        g_hook_mode = mode;
        g_hook_post = false;
        g_hook_a = g_hook_b = 0;
        const auto r = g_hook_method->invoke(nullptr, std::vector<void*>{(void*)(uintptr_t)3, (void*)(uintptr_t)7});
        g_hook_mode = 0;
        return r.dword;
    };

    const auto observed = run(1);
    const bool args_ok = g_hook_a == 3 && g_hook_b == 7 && g_hook_argc >= 3 && g_hook_post;
    const auto replaced = run(2);
    const auto skipped = run(3);
    S.record("add_hook: args, return value, SKIP_ORIGINAL", observed == 7 && args_ok && replaced == 42 && skipped == 42,
        fmt("observe=%u args=(%u,%u) argc=%d post=%d replace=%u skip=%u", observed, g_hook_a, g_hook_b, g_hook_argc, (int)g_hook_post,
            replaced, skipped));

    g_hook_method->remove_hook(g_hook_id);
    const auto after = run(2);
    S.record("remove_hook", after == 7, fmt("Max(3, 7) after remove = %u", after));
}

// A hook installed from reframework_plugin_initialize (REFramework's init thread, before the game thread runs any
// script) on a method with by-value float parameters and a float return. Its argument layout must not depend on
// what the managed runtime can answer at that point: the args must hold the floats.
// Control: it also passes on the build before the hook layout stopped asking the runtime (no red run shown); it
// guards the init-thread case, which the other hook tests don't reach.
std::atomic<bool> g_fhook_observe{false};
float g_fhook_a{0.0f}, g_fhook_b{0.0f};
unsigned int g_fhook_id{};
API::Method* g_fhook_method{};

int fhook_pre(int argc, void** argv, REFrameworkTypeDefinitionHandle*, unsigned long long) {
    if (g_fhook_observe && argc >= 3) {
        // argv[0] is the thread context; by-value floats are saved from their XMM registers.
        memcpy(&g_fhook_a, &argv[1], sizeof(float));
        memcpy(&g_fhook_b, &argv[2], sizeof(float));
    }
    return REFRAMEWORK_HOOK_CALL_ORIGINAL;
}

void fhook_post(void**, REFrameworkTypeDefinitionHandle, unsigned long long) {}

void api_init_hook_install() {
    const auto math = API::get()->tdb()->find_type("System.Math");
    g_fhook_method = math != nullptr ? math->find_method("Max(System.Single, System.Single)") : nullptr;
    if (g_fhook_method != nullptr) {
        g_fhook_id = g_fhook_method->add_hook(fhook_pre, fhook_post, false);
    }
}

void api_init_hook_test() {
    auto& S = g_api;
    constexpr auto name = "add_hook from plugin initialize: by-value Single args (Math.Max)";

    if (g_fhook_method == nullptr) {
        S.set(name, "SKIP", "System.Math.Max(Single, Single) missing");
        return;
    }

    // Single parameters are passed to invoke() as doubles.
    const double a = 1.5, b = -2.5;
    void* slots[2]{};
    memcpy(&slots[0], &a, sizeof(a));
    memcpy(&slots[1], &b, sizeof(b));

    g_fhook_a = g_fhook_b = 0.0f;
    g_fhook_observe = true;
    const auto r = g_fhook_method->invoke(nullptr, std::vector<void*>{slots[0], slots[1]});
    g_fhook_observe = false;
    g_fhook_method->remove_hook(g_fhook_id);

    // invoke() returns a Single widened to a double (seen: r.f = 0, r.d = 1.5).
    S.record(name, !r.exception_thrown && r.d == 1.5 && g_fhook_a == 1.5f && g_fhook_b == -2.5f,
        fmt("Max = %f, hook saw (%f, %f)", r.d, g_fhook_a, g_fhook_b));
}

// ----------------------------------------------------------------------------------------------------------------
// plugin_regression: out-parameters and terminators of the type database functions, and callback re-entrancy.
// ----------------------------------------------------------------------------------------------------------------
void regression_init_tests() {
    auto& S = g_regression;
    const auto sdk = g_param->sdk;
    const auto tdb = sdk->functions->get_tdb();

    S.record("REFrameworkModule instantiated-method functions are set",
        sdk->module->get_num_instantiated_methods != nullptr && sdk->module->get_instantiated_methods != nullptr);

    // A missing or failing case records a FAIL; a test must never silently disappear from the results.
    constexpr auto callable_name = "REFrameworkModule instantiated methods callable";
    if (sdk->module->get_num_instantiated_methods == nullptr || sdk->module->get_instantiated_methods == nullptr) {
        S.record(callable_name, false, "functions not set");
    } else {
        bool found = false;
        for (unsigned int i = 0; i < sdk->tdb->get_num_modules(tdb) && !found; ++i) {
            const auto m = sdk->tdb->get_module(tdb, i);
            const auto n = sdk->module->get_num_instantiated_methods(m);
            if (n == 0) continue;
            const auto p = sdk->module->get_instantiated_methods(m);
            S.record(callable_name, p != nullptr, fmt("module %u: %u methods", i, n));
            found = true;
        }
        // REModule::get_instantiated_methods() has no data from TDB 81 on (it logs "This TDB version does not support
        // ..."), so every module reports 0 there (DD2, MH Wilds): the game can't express the test. Before TDB 81 a
        // zero for every module would be a bug; the run's skip list shows which games skipped.
        if (!found) S.set(callable_name, "SKIP", "no module reports instantiated methods (no instantiation data in TDB 81+)");
    }

    const auto str_t = sdk->tdb->find_type(tdb, "System.String");
    char buf[64];
    memset(buf, 'X', sizeof(buf));
    unsigned int len = 0xFFFFFFFF;
    auto r = sdk->type_definition->get_full_name(str_t, buf, sizeof(buf), &len);
    S.record("get_full_name writes the terminator", r == REFRAMEWORK_ERROR_NONE && len == 13 && buf[13] == '\0',
        fmt("r=%d len=%u buf[13]=%d", r, len, (int)buf[13]));

    memset(buf, 'X', sizeof(buf));
    r = sdk->type_definition->get_full_name(str_t, buf, 13, &len);
    S.record("get_full_name fails when there is no room for the terminator", r == REFRAMEWORK_ERROR_OUT_TOO_SMALL,
        fmt("r=%d (size 13 for a 13-character name)", r));

    bool fields_done = false, methods_done = false;
    const auto n_types = sdk->tdb->get_num_types(tdb);

    for (unsigned int i = 0; i < n_types && !(fields_done && methods_done); ++i) {
        const auto t = sdk->tdb->get_type(tdb, i);
        if (t == nullptr) continue;

        if (!fields_done && sdk->type_definition->get_num_fields(t) == 0) {
            REFrameworkFieldHandle fb[1]{};
            unsigned int n = 0xDEADBEEF;
            r = sdk->type_definition->get_fields(t, fb, sizeof(fb), &n);
            S.record("get_fields writes out_count 0 for a type without fields", r == REFRAMEWORK_ERROR_NONE && n == 0,
                fmt("%s: r=%d out_count=0x%X", sdk->type_definition->get_name(t), r, n));
            fields_done = true;
        }

        if (!methods_done && sdk->type_definition->get_num_methods(t) == 0) {
            REFrameworkMethodHandle mb[1]{};
            unsigned int n = 0xDEADBEEF;
            r = sdk->type_definition->get_methods(t, mb, sizeof(mb), &n);
            S.record("get_methods writes out_count 0 for a type without methods", r == REFRAMEWORK_ERROR_NONE && n == 0,
                fmt("%s: r=%d out_count=0x%X", sdk->type_definition->get_name(t), r, n));
            methods_done = true;
        }
    }

    if (!fields_done) S.record("get_fields writes out_count 0 for a type without fields", false, "no type without fields");
    if (!methods_done) S.record("get_methods writes out_count 0 for a type without methods", false, "no type without methods");

    const auto get_type_m = sdk->type_definition->find_method(sdk->tdb->find_type(tdb, "System.Object"), "GetType");
    if (get_type_m != nullptr) {
        REFrameworkMethodParameter pb[1]{};
        unsigned int n = 0xDEADBEEF;
        r = sdk->method->get_params(get_type_m, pb, sizeof(pb), &n);
        S.record("get_params writes out_count 0 for a method without parameters", r == REFRAMEWORK_ERROR_NONE && n == 0,
            fmt("System.Object.GetType: r=%d out_count=0x%X", r, n));
    } else {
        S.record("get_params writes out_count 0 for a method without parameters", false, "System.Object.GetType missing");
    }
}

// ----------------------------------------------------------------------------------------------------------------
// plugin_regression: IntegrityCheckBypass's job function validation (GitHub #1902).
// ----------------------------------------------------------------------------------------------------------------
// From TDB 82 the game's integrity check replaces the function pointer of queued engine jobs with the address of a UD2
// instruction somewhere in the game. REFramework hooks the call sites that run jobs (immediate_patch_re9,
// validate_job_func): a job whose function starts with UD2 gets the function REFramework last saw in the same job
// entry, or a no-op when it has seen none. Job entries are reused for other jobs, so the function last seen in an
// entry can belong to a different job than the one the entry holds now.
//
// The tests run jobs of their own through the engine's "run a JobSet's jobs on this thread" function (found by its
// prologue; the same code in WotS, RE9, DD2, MHST3 and Pragmata), whose call site REFramework hooks. The JobSet and the
// job entries are the plugin's statics, so nothing the game owns is touched. Engine layout, read from the function:
//   JobSet: +0x00 function run after the jobs (null: none), +0x18 the first 8 job entries, +0x58 the rest,
//           +0x74 job count, +0x7C kind.
//   job entry: +0x00 its JobSet, +0x08 function, +0x10 context (first argument), +0x18 argument.
const char* const JOB_RECYCLED = "job validation: a job in a reused job entry never runs the function of the job the entry held before";
const char* const JOB_RESTORED = "job validation: a job whose function the integrity check replaced still runs its own function";
const char* const JOB_SAME_DATA = "job validation: a replaced job runs its own function, not that of another job with the same JobSet, context and argument";

enum class EngineJobSetKind : uint8_t { Counted = 0, SingleJob = 3 };

struct alignas(16) EngineJob {
    void* job_set;
    void (*func)(void* ctx, void* arg);
    void* ctx;
    void* arg;
    void* next;
};

struct alignas(16) EngineJobSet {
    void* after_jobs;
    void* after_jobs_arg;
    void* after_jobs_ctx;
    EngineJob* jobs[8];
    EngineJob** more_jobs;
    uint8_t unknown_60[0x14];
    uint32_t job_count;
    uint32_t unknown_78;
    EngineJobSetKind kind;
    uint8_t unknown_7d[3];
};
static_assert(offsetof(EngineJob, func) == 0x08 && offsetof(EngineJob, ctx) == 0x10 && offsetof(EngineJob, arg) == 0x18);
static_assert(offsetof(EngineJobSet, jobs) == 0x18 && offsetof(EngineJobSet, more_jobs) == 0x58 &&
    offsetof(EngineJobSet, job_count) == 0x74 && offsetof(EngineJobSet, kind) == 0x7C);

// What the integrity check puts in a job's function pointer: an address whose code starts with UD2. Never executed as
// long as REFramework's hook is on the call site (the tests check that first); readable, so the hook can look at it.
alignas(16) const uint8_t g_ud2_job[16]{0x0F, 0x0B, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC};

struct JobCall {
    void* ctx;
    void* arg;
};
std::vector<JobCall> g_job_a_calls{};

void job_a(void* ctx, void* arg) {
    g_job_a_calls.push_back({ctx, arg});
}

std::vector<JobCall> g_job_c_calls{};

void job_c(void* ctx, void* arg) {
    g_job_c_calls.push_back({ctx, arg});
}

int g_ctx_a{}, g_arg_a{}, g_ctx_b{}, g_arg_b{}, g_ctx_c{}, g_arg_c{}, g_ctx_d{}, g_arg_d{};
EngineJobSet g_recycled_set{}, g_restored_set{}, g_same_data_set{};
EngineJob g_recycled_job{}, g_restored_job{}, g_same_data_job_a{}, g_same_data_job_c{};

using RunJobSet = void (*)(EngineJobSet*);

bool is_readable(uintptr_t addr, size_t size);

// Runs the JobSet's jobs; false when running them faulted (the UD2 function ran, or REFramework jumped somewhere wrong).
bool run_job_set(RunJobSet run, EngineJobSet* set) {
    __try {
        run(set);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// The engine's function, or nullptr. push r15; push r14; push rsi; push rdi; push rbx; sub rsp, 20h; mov rsi, rcx;
// cmp byte ptr [rcx+7Ch], 3 (the kind).
RunJobSet find_run_job_set() {
    static const uint8_t prologue[]{0x41, 0x57, 0x41, 0x56, 0x56, 0x57, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x89, 0xCE, 0x80, 0x79, 0x7C, 0x03};
    const auto game = (uint8_t*)GetModuleHandleW(nullptr);
    const auto nt = (IMAGE_NT_HEADERS*)(game + ((IMAGE_DOS_HEADER*)game)->e_lfanew);
    auto section = IMAGE_FIRST_SECTION(nt);
    for (unsigned i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++section) {
        if ((section->Characteristics & IMAGE_SCN_MEM_EXECUTE) == 0) {
            continue;
        }
        const auto begin = game + section->VirtualAddress;
        const auto end = begin + section->Misc.VirtualSize;
        if (!is_readable((uintptr_t)begin, end - begin)) {
            continue;
        }
        const auto it = std::search(begin, end, std::boyer_moore_horspool_searcher(std::begin(prologue), std::end(prologue)));
        if (it != end) {
            return (RunJobSet)it;
        }
    }
    return nullptr;
}

void regression_job_validation_tests() {
    auto& S = g_regression;
    const auto tdb_version = *(const uint32_t*)((const uint8_t*)g_param->sdk->functions->get_tdb() + 4);

    if (tdb_version < 82) {
        const auto why = fmt("REFramework validates job functions from TDB 82 on (immediate_patch_re9); this game is TDB %u", tdb_version);
        S.set(JOB_RECYCLED, "SKIP", why);
        S.set(JOB_RESTORED, "SKIP", why);
        S.set(JOB_SAME_DATA, "SKIP", why);
        return;
    }

    const auto run = find_run_job_set();
    if (run == nullptr) {
        S.record(JOB_RECYCLED, false, "the engine's run-a-JobSet function was not found");
        S.record(JOB_RESTORED, false, "the engine's run-a-JobSet function was not found");
        S.record(JOB_SAME_DATA, false, "the engine's run-a-JobSet function was not found");
        return;
    }

    // Its call site: mov rax, [rdx+8] (the job's function), then REFramework's hook (a jump) where the original has
    // mov rcx, [rdx+10h].
    const uint8_t* site = nullptr;
    for (auto p = (const uint8_t*)run; p < (const uint8_t*)run + 0x60; ++p) {
        if (p[0] == 0x48 && p[1] == 0x8B && p[2] == 0x42 && p[3] == 0x08) {
            site = p;
            break;
        }
    }
    if (site == nullptr || !(site[4] == 0xE9 || (site[4] == 0xFF && site[5] == 0x25))) {
        const auto why = site == nullptr ? std::string{"no mov rax, [rdx+8] in the run-a-JobSet function"}
                                         : fmt("REFramework's hook is not on the run-a-JobSet call site %p (bytes after it: %02X %02X)", site, site[4], site[5]);
        S.record(JOB_RECYCLED, false, why);
        S.record(JOB_RESTORED, false, why);
        S.record(JOB_SAME_DATA, false, why);
        return;
    }

    // A job entry runs job A, is reused for job B, and the integrity check replaces B's function with UD2. REFramework
    // has seen only A's function in that entry. Job A must not run with job B's context and argument, and the entry
    // must not be left holding A's function for B.
    {
        g_job_a_calls.clear();
        g_recycled_set.jobs[0] = &g_recycled_job;
        g_recycled_set.job_count = 1;
        g_recycled_set.kind = EngineJobSetKind::Counted;
        g_recycled_job = {&g_recycled_set, job_a, &g_ctx_a, &g_arg_a, nullptr};
        const auto ran_a = run_job_set(run, &g_recycled_set);
        const auto a_calls = g_job_a_calls.size();

        g_recycled_job.func = (void (*)(void*, void*))&g_ud2_job[0];
        g_recycled_job.ctx = &g_ctx_b;
        g_recycled_job.arg = &g_arg_b;
        const auto ran_b = run_job_set(run, &g_recycled_set);

        size_t a_with_b = 0;
        for (const auto& c : g_job_a_calls) {
            a_with_b += c.ctx == &g_ctx_b || c.arg == &g_arg_b;
        }
        const auto entry_func = g_recycled_job.func;
        if (!ran_a || a_calls != 1 || g_job_a_calls[0].ctx != &g_ctx_a || g_job_a_calls[0].arg != &g_arg_a) {
            S.record(JOB_RECYCLED, false, fmt("setup: job A did not run once with its own context (ran %d, %zu calls)", ran_a, a_calls));
        } else {
            S.record(JOB_RECYCLED, ran_b && a_with_b == 0 && entry_func != job_a,
                fmt("job B run %s; job A's function ran %zu time(s) with job B's context/argument; the entry's function afterwards: %s",
                    ran_b ? "returned" : "FAULTED", a_with_b,
                    entry_func == job_a ? "job A's" : entry_func == (void (*)(void*, void*))&g_ud2_job[0] ? "the UD2 address" : "other"));
        }
    }

    // Control (passes on master on purpose): a job entry runs job A, then the integrity check replaces the function of
    // that same job (same context and argument) with UD2. REFramework restores A's function and A runs again; a fix
    // for the test above must keep this.
    {
        g_job_a_calls.clear();
        g_restored_set.jobs[0] = &g_restored_job;
        g_restored_set.job_count = 1;
        g_restored_set.kind = EngineJobSetKind::Counted;
        g_restored_job = {&g_restored_set, job_a, &g_ctx_c, &g_arg_c, nullptr};
        const auto ran_first = run_job_set(run, &g_restored_set);

        g_restored_job.func = (void (*)(void*, void*))&g_ud2_job[0];
        const auto ran_second = run_job_set(run, &g_restored_set);

        size_t with_c = 0;
        for (const auto& c : g_job_a_calls) {
            with_c += c.ctx == &g_ctx_c && c.arg == &g_arg_c;
        }
        S.record(JOB_RESTORED, ran_first && ran_second && with_c == 2 && g_job_a_calls.size() == 2,
            fmt("runs returned %d/%d; job A ran %zu time(s), %zu with its own context and argument (expected 2)", ran_first,
                ran_second, g_job_a_calls.size(), with_c));
    }

    // Control (passes on master on purpose): one JobSet runs two jobs with the same context and argument but different
    // functions, as the game does (a title-screen run of WotS saw one (JobSet, context, argument) run several functions,
    // in several entries). The integrity check replaces the second job's function with UD2. It must get its own
    // function back, not the first job's: the job's data alone does not tell which function it runs.
    {
        g_job_a_calls.clear();
        g_job_c_calls.clear();
        g_same_data_set.jobs[0] = &g_same_data_job_a;
        g_same_data_set.jobs[1] = &g_same_data_job_c;
        g_same_data_set.job_count = 2;
        g_same_data_set.kind = EngineJobSetKind::Counted;
        g_same_data_job_a = {&g_same_data_set, job_a, &g_ctx_d, &g_arg_d, nullptr};
        g_same_data_job_c = {&g_same_data_set, job_c, &g_ctx_d, &g_arg_d, nullptr};
        const auto ran_first = run_job_set(run, &g_same_data_set);

        g_same_data_job_c.func = (void (*)(void*, void*))&g_ud2_job[0];
        const auto ran_second = run_job_set(run, &g_same_data_set);

        S.record(JOB_SAME_DATA, ran_first && ran_second && g_job_a_calls.size() == 2 && g_job_c_calls.size() == 2,
            fmt("runs returned %d/%d; job A ran %zu time(s) (expected 2), job C ran %zu time(s) (expected 2)", ran_first,
                ran_second, g_job_a_calls.size(), g_job_c_calls.size()));
    }
}

// ----------------------------------------------------------------------------------------------------------------
// plugin_regression: the REType layout REFramework reads type info with.
// ----------------------------------------------------------------------------------------------------------------
// REType has two layouts: 0x60 (super +0x38, fields +0x50, classInfo +0x58) and 0x68 (each pointer 8 later). The
// TypeInfo functions read through them: get_type_definition = classInfo, get_parent = super, the reflection property
// lookup = fields of each type in the super chain. The MH Wilds beta (TDB 81, the release exe's name) is 0x60 and
// release Wilds is 0x68; a build that picks the layout by game id reads the beta's classInfo as its field list, and
// the DeltaTime lookup (FreeCam's) crashed the beta. The DeltaTime read runs only when classInfo and super read
// right: with a wrong layout the field walk goes through a wrong pointer (rule 4), so it records a FAIL instead.
const char* const RETYPE_LOGGED = "REType layout: REFramework detected the layout and logged it";
const char* const RETYPE_CLASSINFO = "REType classInfo points back at its type definition";
const char* const RETYPE_SUPER = "REType super chain of via.Transform: named types, via.Component next, ends in null";
const char* const RETYPE_DELTATIME = "REType reflection property DeltaTime of a transform the test creates";

// The name of a type info, or nullptr when it isn't readable as one (larger layout, name at +0x20).
const char* type_info_name(API::TypeInfo* ti) {
    if (ti == nullptr || ((uintptr_t)ti & 7) != 0 || IsBadReadPtr(ti, 0x68)) {
        return nullptr;
    }

    const auto name = ti->get_name();
    return name != nullptr && !IsBadReadPtr(name, 1) && name[0] != '\0' ? name : nullptr;
}

// Runs on the game thread once the game is up (from on_pre_application_entry, with api_runtime_tests).
void regression_retype_tests() {
    auto& S = g_regression;
    const auto& api = API::get();
    const auto tdb = api->tdb();

    // The detection logs one "[REType layout] Detected ..." line, or "[REType layout] Detection failed ..." when it
    // falls back to the game-id table.
    {
        wchar_t exe[MAX_PATH]{};
        GetModuleFileNameW(nullptr, exe, MAX_PATH);
        std::ifstream log{std::filesystem::path{exe}.parent_path() / "re2_framework_log.txt"};
        std::string line, detected, failed;

        while (std::getline(log, line)) {
            const auto at = line.find("[REType layout] ");
            if (at == std::string::npos) continue;
            if (line.find("Detection failed", at) != std::string::npos) {
                if (failed.empty()) failed = line.substr(at, 300);
            } else if (line.find("Detected", at) != std::string::npos) {
                if (detected.empty()) detected = line.substr(at, 300);
            }
        }

        S.record(RETYPE_LOGGED, log.is_open() && failed.empty() && !detected.empty(),
            !log.is_open() ? "re2_framework_log.txt not readable" : !failed.empty() ? failed : !detected.empty() ? detected
            : "no \"[REType layout] Detected\" line in re2_framework_log.txt");
    }

    std::string wrong{};
    int checked = 0;

    // System.Object's type info is the engine's via.clr.ManagedObject (its classInfo points back at System.Object; seen
    // in the MH Wilds beta and release): its name is not System.Object's, so only the others' names are compared.
    for (const auto name : {"System.Object", "System.String", "via.Component", "via.Transform", "via.GameObject"}) {
        const auto td = tdb->find_type(name);
        const auto ti = td != nullptr ? td->get_type_info() : nullptr;
        const auto ti_name = type_info_name(ti);
        const bool own_name = std::string_view{name} != "System.Object";

        if (ti_name == nullptr || (own_name && std::string_view{ti_name} != name)) {
            wrong += fmt("%s: type definition %p has no readable type info%s (%p %s); ", name, td,
                own_name ? " of that name" : "", ti, ti_name != nullptr ? ti_name : "");
            continue;
        }

        if (const auto back = ti->get_type_definition(); back != td) {
            wrong += fmt("%s: classInfo %p, type definition %p; ", name, back, td);
        }

        ++checked;
    }

    const bool classinfo_ok = wrong.empty();
    S.record(RETYPE_CLASSINFO, classinfo_ok, classinfo_ok ? fmt("%d types", checked) : wrong);

    // Every type info in the chain is named; those the TDB has a definition for point back at it. The chain passes
    // System.Object's type info (via.clr.ManagedObject) on the way to the root.
    const auto object_t = tdb->find_type("System.Object");
    const auto object_ti = object_t != nullptr ? object_t->get_type_info() : nullptr;
    const auto transform_t = tdb->find_type("via.Transform");
    auto ti = transform_t != nullptr ? transform_t->get_type_info() : nullptr;
    std::vector<std::string> chain{};
    std::string why = ti == nullptr ? "via.Transform has no type info" : "";
    bool ended = false, reached_object = false;

    for (int i = 0; i < 32 && why.empty(); ++i) {
        const auto name = type_info_name(ti);
        if (name == nullptr) {
            why = fmt("element %d (%p) is not a named type info", i, ti);
            break;
        }

        chain.push_back(name);
        reached_object = reached_object || (object_ti != nullptr && ti == object_ti);

        if (const auto td = tdb->find_type(name); td != nullptr && td->get_type_info() == ti && ti->get_type_definition() != td) {
            why = fmt("%s: classInfo %p, type definition %p", name, ti->get_type_definition(), td);
            break;
        }

        const auto parent = ti->get_parent();
        if (parent == nullptr) {
            ended = true;
            break;
        }
        if (parent == ti) {
            why = fmt("%s is its own parent", name);
            break;
        }
        ti = parent;
    }

    std::string joined{};
    for (const auto& n : chain) joined += (joined.empty() ? "" : " -> ") + n;
    if (why.empty() && !ended) why = "no null parent within 32 types";
    if (why.empty() && (chain.size() < 2 || chain[1] != "via.Component")) why = "via.Component is not via.Transform's parent";
    if (why.empty() && !reached_object) why = fmt("System.Object's type info (%p) is not in the chain", object_ti);

    const bool super_ok = why.empty();
    S.record(RETYPE_SUPER, super_ok, super_ok ? joined : why + " (chain: " + joined + ")");

    if (!classinfo_ok || !super_ok) {
        S.record(RETYPE_DELTATIME, false, "not run: classInfo or super read wrong, so the field walk would read through a wrong pointer");
        return;
    }

    const auto desc = transform_t->get_type_info()->get_reflection_property_descriptor("DeltaTime");
    if (desc == nullptr) {
        S.record(RETYPE_DELTATIME, false, "no DeltaTime reflection property in via.Transform's chain");
        return;
    }

    // The GameObject is created without a folder (via.GameObject.create(System.String), as the Object Explorer does):
    // RE9's via.Scene has no get_FirstFolder, so a folder from the scene can't be had in every game.
    const auto getter = g_param->sdk->reflection_property->get_getter((REFrameworkReflectionPropertyHandle)desc);
    const auto game_object_t = tdb->find_type("via.GameObject");
    const auto create = game_object_t != nullptr ? game_object_t->find_method("create(System.String)") : nullptr;
    const auto destroy = game_object_t != nullptr ? game_object_t->find_method("destroy(via.GameObject)") : nullptr;

    if (getter == nullptr || create == nullptr || destroy == nullptr) {
        S.record(RETYPE_DELTATIME, false, fmt("missing: getter %p, create %p, destroy %p", getter, create, destroy));
        return;
    }

    const auto go_name = api->create_managed_string_normal("rftest_retype");
    const auto go = go_name != nullptr ? (API::ManagedObject*)create->invoke(nullptr, std::vector<void*>{go_name}).ptr : nullptr;

    if (go == nullptr) {
        S.record(RETYPE_DELTATIME, false, fmt("could not create a GameObject (name string %p)", go_name));
        return;
    }

    go->add_ref();
    const auto transform = (API::ManagedObject*)go->invoke("get_Transform", {}).ptr;
    float delta = -1.0f;

    if (transform != nullptr) {
        getter((REFrameworkReflectionPropertyHandle)desc, (REFrameworkManagedObjectHandle)transform, &delta);
    }

    destroy->invoke(nullptr, std::vector<void*>{go});
    go->release();

    S.record(RETYPE_DELTATIME, transform != nullptr && std::isfinite(delta) && delta >= 0.0f,
        transform != nullptr ? fmt("DeltaTime %f", delta) : "the GameObject has no transform");
}

const char* const REENTRANT_PRESENT = "registering a callback from inside on_present does not deadlock";
const char* const REENTRANT_LUA_CREATED = "on_lua_state_created callback may register callbacks";

std::atomic<bool> g_reentrant_imgui_fired{false};
std::atomic<bool> g_lua_created_cb_done{false};

void on_imgui_frame_late(REFImGuiFrameCbData*) { g_reentrant_imgui_fired = true; }
void on_device_reset_noop() {}

void on_lua_created_registers(lua_State*) {
    // Registering from inside the callback: without the fix the caller still holds the callback lock here.
    g_param->functions->on_device_reset(on_device_reset_noop);
    g_lua_created_cb_done = true;
}

// ----------------------------------------------------------------------------------------------------------------
// plugin_regression: a Lua state the plugin creates (create_script_state / delete_script_state)
// ----------------------------------------------------------------------------------------------------------------
// REFramework keeps its bookkeeping for engine objects (the wrapper cache, the engine references Lua holds, the
// tracker that releases them once their wrappers are gone) in each Lua state's registry. A state a plugin creates
// must get its own, keep what its scripts add_ref() like the main state does, and give its references back when the
// plugin deletes it.
//
// The state, L2, creates an array and keeps it with add_ref() the way the Lua regression test "an array kept with
// add_ref() stays intact across frames" does: stored into a table a full collection made old, then two forced steps.
// For MS_FRAMES frames L2 then collects every frame and checks the array's size and elements, and that pushing its
// address again gives the wrapper it holds. The plugin takes its own engine reference before the forced steps, so the
// array outlives L2 (a build whose collector finalizes the held wrapper fails on the count instead of freeing the
// array under L2) and its count can be read throughout: the count must not move while L2 holds the array, and must
// drop by exactly one (L2's reference) once ScriptRunner has processed the deletion, which it does in its next on_frame.
//
// Runs on the game thread (UpdateBehavior) while the main state's suites run. Every call into L2 is under lock_lua,
// which also keeps REFramework's per-frame collection of L2 out. A script reset destroys plugin-created states; the
// runner never resets scripts.
const char* const MULTI_STATE = "a plugin-created Lua state keeps add_ref'd objects and releases them when deleted";
constexpr int MS_FRAMES = 30;         // frames L2 holds the array, collecting every frame
constexpr int MS_DELETE_FRAMES = 300; // budget for the deletion to be processed
constexpr int MS_SETTLE_FRAMES = 10;  // frames after the count first moves before the final read
constexpr int MS_START_FRAMES = 600;  // budget for the main state to exist (the first script reset destroys states
                                      // created before it)

const char* const MS_SETUP = R"lua(
local M = { held = {} }
rftest_ms = M
-- In a separate function, so no stale stack slot keeps the array reachable during the collections.
local function make()
    local arr = sdk.create_managed_array("System.String", 4)
    if arr == nil then error("sdk.create_managed_array returned nil") end
    for i = 0, 3 do arr[i] = sdk.create_managed_string("rftest_ms_" .. i) end
    M.held[1] = arr:add_ref()
    M.elements = {}
    for i = 0, 3 do M.elements[i] = arr:get_element(i):get_address() end
    M.addr = arr:get_address()
end
collectgarbage("collect")
make()

-- Called once the plugin holds its own reference: two minor collections right after the store.
function M.settle()
    collectgarbage("step")
    collectgarbage("step")
end

-- Returns nil if the held array is intact, else what is wrong with it.
function M.check()
    collectgarbage("collect")
    for _ = 1, 4 do collectgarbage("step") end
    local arr = M.held[1]
    if arr == nil then return "held[1] is nil" end
    local ok, n = pcall(arr.get_size, arr)
    if not (ok and n == 4) then return "size is " .. tostring(n) end
    for i = 0, 3 do
        local okp, p = pcall(function() return arr:get_element(i):get_address() end)
        if not (okp and p == M.elements[i]) then
            return string.format("element %d is %s, was %x", i, okp and string.format("%x", p) or tostring(p), M.elements[i])
        end
    end
    if not rawequal(sdk.to_managed_object(M.addr), arr) then
        return "sdk.to_managed_object(address) gave a different wrapper than the one held"
    end
    return nil
end

return M.addr
)lua";

struct MultiState {
    int step{0};  // 0 waiting for the main state, 1 L2 holds the array, 2 L2 deleted, 3 count moved, 4 done
    int frame{0}; // frames in the current step
    lua_State* L{};
    API::ManagedObject* arr{};
    int rc_before{0}; // the array's engine reference count before the plugin's add_ref
    int rc_held{0};   // after it, while L2 holds the array
    int rc_moved{0};  // the first different count after delete_script_state
    int delete_frames{0};
};

MultiState g_ms{};
std::atomic<bool> g_ms_done{false};

std::string pop_lua_error(lua_State* L) {
    const auto msg = lua_tostring(L, -1);
    std::string out = msg != nullptr ? msg : "(error object is not a string)";
    lua_pop(L, 1);
    return out;
}

// Runs MS_SETUP in L. Returns an error message, or "" with the array's address in addr.
std::string ms_setup(lua_State* L, uintptr_t& addr) {
    if (luaL_loadstring(L, MS_SETUP) != LUA_OK || lua_pcall(L, 0, 1, 0) != LUA_OK) {
        return pop_lua_error(L);
    }

    int is_num = 0;
    addr = (uintptr_t)lua_tointegerx(L, -1, &is_num);
    lua_pop(L, 1);
    return is_num ? "" : "the setup chunk returned no address";
}

// Calls rftest_ms[name]() in L, which returns nil when all is well. Returns "", or what it returned or raised.
std::string ms_call(lua_State* L, const char* name) {
    if (lua_getglobal(L, "rftest_ms") != LUA_TTABLE) {
        lua_pop(L, 1);
        return "rftest_ms is gone";
    }

    lua_getfield(L, -1, name);
    lua_remove(L, -2);

    if (lua_pcall(L, 0, 1, 0) != LUA_OK) {
        return pop_lua_error(L);
    }

    const auto msg = lua_tostring(L, -1);
    std::string out = lua_isnil(L, -1) ? "" : msg != nullptr ? msg : fmt("%s() returned a non-string", name);
    lua_pop(L, 1);
    return out;
}

void ms_finish(bool ok, const std::string& detail) {
    auto& m = g_ms;

    if (m.L != nullptr) {
        g_param->functions->delete_script_state(m.L);
        m.L = nullptr;
    }

    if (m.arr != nullptr) {
        m.arr->release();
        m.arr = nullptr;
    }

    g_regression.record(MULTI_STATE, ok, detail);
    m.step = 4;
    g_ms_done = true;
}

// Called once per frame from on_pre_update until g_ms_done.
void multistate_step() {
    auto& m = g_ms;
    const auto fns = g_param->functions;
    ++m.frame;

    switch (m.step) {
    case 0: {
        if (g_lua_created == 0) {
            if (m.frame > MS_START_FRAMES) {
                ms_finish(false, fmt("no main Lua state after %d frames", MS_START_FRAMES));
            }
            return;
        }

        m.L = fns->create_script_state();
        if (m.L == nullptr) {
            ms_finish(false, "create_script_state returned null");
            return;
        }

        // The plugin's reference is taken under the same lock as the setup, before any collection of L2.
        uintptr_t addr = 0;
        int rc_settled = 0;
        fns->lock_lua();
        auto err = ms_setup(m.L, addr);
        if (err.empty() && !g_param->sdk->managed_object->is_managed_object((void*)addr)) {
            err = fmt("address 0x%llx from L2 is not a managed object", (unsigned long long)addr);
        }
        if (err.empty()) {
            m.arr = (API::ManagedObject*)addr;
            m.rc_before = m.arr->get_ref_count();
            m.arr->add_ref();
            m.rc_held = m.arr->get_ref_count();
            err = ms_call(m.L, "settle");
            rc_settled = m.arr->get_ref_count();
        }
        fns->unlock_lua();

        if (!err.empty()) {
            ms_finish(false, "setup in L2: " + err);
        } else if (m.rc_held != m.rc_before + 1) {
            ms_finish(false, fmt("the plugin's add_ref moved the engine reference count %d -> %d", m.rc_before, m.rc_held));
        } else if (rc_settled != m.rc_held) {
            ms_finish(false, fmt("engine refs %d after two collection steps in L2, expected %d (L2 released the array it holds)",
                rc_settled, m.rc_held));
        } else {
            m.step = 1;
            m.frame = 0;
        }
        break;
    }

    case 1: {
        fns->lock_lua();
        const auto err = ms_call(m.L, "check");
        fns->unlock_lua();
        const auto rc = m.arr->get_ref_count();

        if (!err.empty()) {
            ms_finish(false, fmt("frame %d, in L2: %s (engine refs %d, expected %d)", m.frame, err.c_str(), rc, m.rc_held));
        } else if (rc != m.rc_held) {
            ms_finish(false, fmt("frame %d: engine refs %d while L2 holds the array, expected %d (L2 released it)", m.frame, rc,
                m.rc_held));
        } else if (m.frame >= MS_FRAMES) {
            fns->delete_script_state(m.L);
            m.L = nullptr;
            m.step = 2;
            m.frame = 0;
        }
        break;
    }

    case 2: {
        const auto rc = m.arr->get_ref_count();

        if (rc != m.rc_held) {
            m.rc_moved = rc;
            m.delete_frames = m.frame;
            m.step = 3;
            m.frame = 0;
        } else if (m.frame > MS_DELETE_FRAMES) {
            ms_finish(false, fmt("engine refs still %d %d frames after delete_script_state: the deleted state kept its reference",
                rc, MS_DELETE_FRAMES));
        }
        break;
    }

    case 3:
        if (m.frame >= MS_SETTLE_FRAMES) {
            const auto rc = m.arr->get_ref_count();
            ms_finish(rc == m.rc_held - 1,
                fmt("engine refs %d before the plugin's add_ref, %d while L2 held the array (%d frames, collected every frame), "
                    "%d after delete_script_state (expected %d; first moved to %d after %d frames)",
                    m.rc_before, m.rc_held, MS_FRAMES, rc, m.rc_held - 1, m.rc_moved, m.delete_frames));
        }
        break;
    }
}

// ----------------------------------------------------------------------------------------------------------------
// plugin_regression: a plugin's Lua state calling on the plugin's own thread while the main state calls
// ----------------------------------------------------------------------------------------------------------------
// A hook callback of a Lua state the plugin creates runs on whatever thread calls the hooked method, under that
// state's own lock only, so its Lua can run on the plugin's thread while the main state's Lua runs on another. The
// buffers a Lua call keeps its arguments in (build_args' nesting depth and per-level argument lists) were one set per
// process, not per thread: a probe with both states calling at once got wrong sums or a crash in 11 of 11 runs (DMC5,
// PRAGMATA; 4 of the 9 crash stacks in build_args growing the shared lists). This test makes one interleaving of the
// two threads happen in order, each thread building its arguments only while the other waits, so an unfixed build
// fails on a value instead of racing:
//   1. the plugin's thread, in L3's hook on a rarely called method T, calls X with (100, 200, 300) / 4 and waits in
//      it (the plugin's own hook on X waits) until 2. has happened;
//   2. the main state, on its thread (the regression suite's helper for this test), calls X with (10, 20, 30) / 2 and
//      waits in it until 3. has happened;
//   3. the plugin's thread finishes its first call and calls X with (1000, 2000, 3000) / 4.
// X is via.vec3.op_Division(via.vec3, System.Single): it reads its vector through the address the call passed, after
// the hook on it returned. Neither suite hooks X or T in the main state (a main-state hook on a method the plugin's
// thread calls would wait for the main state's lock, which the waiting main-state thread holds). With one set of
// buffers the third call took the nesting level the main state's call was using and wrote its vector over that call's
// vector, so the main state got (1000, 2000, 3000) / 2. Each wait gives up after TS_WAIT_MS and the detail says so.
// Runs after the callback re-entrancy tests, pre-recorded as FAIL with them. L3 is deleted afterwards (which removes
// its hook on T) and the plugin's hook on X is removed.
const char* const TWO_STATES = "a plugin's Lua state calling on its own thread leaves the main state's call arguments alone";
constexpr double TS_MAGIC = 12345.6789;  // T's arguments in the plugin's call; L3's hook ignores every other call
constexpr DWORD TS_WAIT_MS = 5000;
constexpr int TS_HOOK_FRAMES = 10;      // frames for ScriptRunner to install L3's hook
constexpr int TS_HELPER_FRAMES = 600;   // budget for the main state's helper to report once the plugin's thread is done
constexpr ULONGLONG TS_WORKER_MS = 60000;

// T: rarely called static methods with Double parameters; the first one the game has is used (PRAGMATA has none
// before Atan2). Without any of them (RE9, MMSF), the first static System.Math method taking one or two Doubles and
// returning a Double. Not Sqrt: the api suite hooks it.
const char* const TS_T_CANDIDATES[][2] = {
    {"System.Math", "Log10(System.Double)"},
    {"System.Math", "IEEERemainder(System.Double, System.Double)"},
    {"System.Math", "Tanh(System.Double)"},
    {"System.Math", "Cosh(System.Double)"},
    {"System.Math", "Exp(System.Double)"},
    {"System.Math", "Log(System.Double)"},
    {"System.Math", "Atan2(System.Double, System.Double)"},
    {"System.Math", "Pow(System.Double, System.Double)"},
};

const char* const TS_SETUP = R"lua(
local t_type, t_sig, magic = ...
local T = sdk.find_type_definition(t_type):get_method(t_sig)
local X = sdk.find_type_definition("via.vec3"):get_method("op_Division(via.vec3, System.Single)")
local function fmt(v) return string.format("(%.9g, %.9g, %.9g)", v.x, v.y, v.z) end
sdk.hook(T, function(args)
    if sdk.to_double(args[2]) ~= magic then return end
    local ok, err = pcall(function()
        local first = X:call(nil, Vector3f.new(100, 200, 300), 4.0)
        local second = X:call(nil, Vector3f.new(1000, 2000, 3000), 4.0)
        rftest_two_states_worker(fmt(first), fmt(second))
    end)
    if not ok then rftest_two_states_worker(nil, nil, tostring(err)) end
end, function(retval) return retval end)
)lua";

struct TwoStates {
    int step{0};  // 0 set up, 1 waiting for L3's hook, 2 running, 3 done
    int frame{0}; // frames in the current step
    lua_State* L{};
    API::Method* x{};
    API::Method* t{};
    std::string t_name{};
    unsigned int x_hook{};
    bool x_hooked{false};
    HANDLE worker{};
    ULONGLONG worker_start{0};
    int worker_exit_frame{0};
};

TwoStates g_ts{};
std::atomic<bool> g_ts_done{false};

// Shared by the plugin's hook on X, the plugin's thread and the Lua functions below. Manual-reset events.
HANDLE g_ts_helper_ready{}, g_ts_worker_inside{}, g_ts_main_inside{}, g_ts_worker_finished{};
std::atomic<DWORD> g_ts_worker_tid{0}, g_ts_main_tid{0};
std::atomic<bool> g_ts_request{false}, g_ts_worker_armed{false}, g_ts_main_armed{false};
std::atomic<bool> g_ts_main_reported{false}, g_ts_worker_reported{false};
std::mutex g_ts_mux{};
std::string g_ts_main_result{}, g_ts_first{}, g_ts_third{}, g_ts_notes{};

void ts_note(const std::string& s) {
    std::scoped_lock _{g_ts_mux};
    g_ts_notes += (g_ts_notes.empty() ? "" : "; ") + s;
}

int ts_x_pre(int, void**, REFrameworkTypeDefinitionHandle*, unsigned long long) {
    const auto tid = GetCurrentThreadId();

    if (tid == g_ts_worker_tid && g_ts_worker_armed.exchange(false)) {
        SetEvent(g_ts_worker_inside);
        if (WaitForSingleObject(g_ts_main_inside, TS_WAIT_MS) != WAIT_OBJECT_0) {
            ts_note("the main state's call never reached X while the plugin thread's first call waited in it");
        }
    } else if (tid == g_ts_main_tid && g_ts_main_armed.exchange(false)) {
        SetEvent(g_ts_main_inside);
        if (WaitForSingleObject(g_ts_worker_finished, TS_WAIT_MS) != WAIT_OBJECT_0) {
            ts_note("the plugin thread's third call did not finish while the main state's call waited in X");
        }
    }

    return REFRAMEWORK_HOOK_CALL_ORIGINAL;
}

void ts_x_post(void**, REFrameworkTypeDefinitionHandle, unsigned long long) {}

// Main state: rftest_two_states_request() is true once, when the test wants the helper to run.
int l_ts_request(lua_State* L) {
    lua_pushboolean(L, g_ts_request.exchange(false));
    return 1;
}

// Main state: rftest_two_states_begin() lets the plugin's thread start and waits until its first call is in X.
int l_ts_begin(lua_State* L) {
    g_ts_main_tid = GetCurrentThreadId();
    SetEvent(g_ts_helper_ready);
    const bool ok = WaitForSingleObject(g_ts_worker_inside, TS_WAIT_MS) == WAIT_OBJECT_0;
    if (ok) {
        g_ts_main_armed = true;
    } else {
        ts_note("the plugin thread's first call never reached X");
    }
    lua_pushboolean(L, ok);
    return 1;
}

// Main state: rftest_two_states_main(result, error) reports the main state's call.
int l_ts_main(lua_State* L) {
    const std::string result = luaL_optstring(L, 1, "");
    if (!lua_isnoneornil(L, 2)) {
        ts_note(std::string{"main state's call raised: "} + luaL_checkstring(L, 2));
    }
    {
        std::scoped_lock _{g_ts_mux};
        g_ts_main_result = result;
    }
    g_ts_main_reported = true;
    return 0;
}

// L3: rftest_two_states_worker(first, third, error) reports the plugin thread's calls and lets the main state's go on.
int l_ts_worker(lua_State* L) {
    const std::string first = luaL_optstring(L, 1, "");
    const std::string third = luaL_optstring(L, 2, "");
    if (!lua_isnoneornil(L, 3)) {
        ts_note(std::string{"plugin thread's calls raised: "} + luaL_checkstring(L, 3));
    }
    {
        std::scoped_lock _{g_ts_mux};
        g_ts_first = first;
        g_ts_third = third;
    }
    g_ts_worker_reported = true;
    SetEvent(g_ts_worker_finished);
    return 0;
}

DWORD WINAPI ts_worker(LPVOID) {
    g_ts_worker_tid = GetCurrentThreadId();

    if (WaitForSingleObject(g_ts_helper_ready, 2 * TS_WAIT_MS) != WAIT_OBJECT_0) {
        ts_note("the main state's helper never started (it is in the regression suite)");
        return 0;
    }

    double magic = TS_MAGIC;
    void* slot{};
    memcpy(&slot, &magic, sizeof(magic));
    const std::vector<void*> args(g_ts.t->get_num_params(), slot);
    g_ts_worker_armed = true;
    g_ts.t->invoke(nullptr, args);
    g_ts_worker_armed = false;

    if (!g_ts_worker_reported) {
        ts_note("L3's hook on " + g_ts.t_name + " did not report: it did not run, or did not reach the end");
        SetEvent(g_ts_worker_finished); // don't leave the main state's call waiting
    }

    return 0;
}

void ts_finish(const char* status, const std::string& detail, bool clean_up = true) {
    auto& t = g_ts;
    g_ts_request = false;

    if (clean_up) {
        if (t.x_hooked) {
            t.x->remove_hook(t.x_hook);
            t.x_hooked = false;
        }
        if (t.L != nullptr) {
            g_param->functions->delete_script_state(t.L);
            t.L = nullptr;
        }
        if (t.worker != nullptr) {
            CloseHandle(t.worker);
            t.worker = nullptr;
        }
    }

    g_regression.set(TWO_STATES, status, detail);
    t.step = 3;
    g_ts_done = true;
}

// Called once per frame from on_pre_update (the game thread) until g_ts_done.
void two_states_step() {
    auto& t = g_ts;
    const auto fns = g_param->functions;
    ++t.frame;

    switch (t.step) {
    case 0: {
        const auto tdb = API::get()->tdb();
        t.x = tdb->find_method("via.vec3", "op_Division(via.vec3, System.Single)");
        if (t.x == nullptr) {
            ts_finish("SKIP", "via.vec3.op_Division(via.vec3, System.Single) is not in this game");
            return;
        }
        for (const auto& c : TS_T_CANDIDATES) {
            t.t = tdb->find_method(c[0], c[1]);
            if (t.t != nullptr) {
                t.t_name = std::string{c[0]} + "." + c[1];
                break;
            }
        }
        const auto math_t = t.t == nullptr ? tdb->find_type("System.Math") : nullptr;
        for (const auto m : math_t != nullptr ? math_t->get_methods() : std::vector<API::Method*>{}) {
            const auto ret = m->get_return_type();
            const auto params = m->get_params();
            if (!m->is_static() || std::string{m->get_name()} == "Sqrt" || params.empty() || params.size() > 2 ||
                ret == nullptr || ret->get_full_name() != "System.Double") {
                continue;
            }
            bool doubles = true;
            for (const auto& p : params) {
                doubles = doubles && p.t != nullptr && ((API::TypeDefinition*)p.t)->get_full_name() == "System.Double";
            }
            if (doubles) {
                t.t = m;
                t.t_name = std::string{"System.Math."} + m->get_name() + (params.size() == 1 ? "(System.Double)" : "(System.Double, System.Double)");
                break;
            }
        }
        if (t.t == nullptr) {
            ts_finish("SKIP", "System.Math has no static method taking one or two Doubles and returning a Double but Sqrt in this game");
            return;
        }

        g_ts_helper_ready = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        g_ts_worker_inside = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        g_ts_main_inside = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        g_ts_worker_finished = CreateEventW(nullptr, TRUE, FALSE, nullptr);

        t.L = fns->create_script_state();
        if (t.L == nullptr) {
            ts_finish("FAIL", "create_script_state returned null");
            return;
        }

        std::string err{};
        fns->lock_lua();
        lua_register(t.L, "rftest_two_states_worker", l_ts_worker);
        if (luaL_loadstring(t.L, TS_SETUP) != LUA_OK) {
            err = pop_lua_error(t.L);
        } else {
            const auto dot = t.t_name.find('.', std::string{"System."}.size());
            lua_pushstring(t.L, t.t_name.substr(0, dot).c_str());
            lua_pushstring(t.L, t.t_name.substr(dot + 1).c_str());
            lua_pushnumber(t.L, TS_MAGIC);
            if (lua_pcall(t.L, 3, 0, 0) != LUA_OK) {
                err = pop_lua_error(t.L);
            }
        }
        fns->unlock_lua();

        if (!err.empty()) {
            ts_finish("FAIL", "setup in L3: " + err);
            return;
        }

        t.x_hook = t.x->add_hook(ts_x_pre, ts_x_post, false);
        t.x_hooked = true;
        t.step = 1;
        t.frame = 0;
        break;
    }

    case 1:
        if (t.frame < TS_HOOK_FRAMES) {
            return;
        }
        t.worker = CreateThread(nullptr, 0, ts_worker, nullptr, 0, nullptr);
        if (t.worker == nullptr) {
            ts_finish("FAIL", fmt("CreateThread failed (%lu)", GetLastError()));
            return;
        }
        t.worker_start = GetTickCount64();
        g_ts_request = true;
        t.step = 2;
        t.frame = 0;
        break;

    case 2: {
        if (WaitForSingleObject(t.worker, 0) != WAIT_OBJECT_0) {
            if (GetTickCount64() - t.worker_start > TS_WORKER_MS) {
                // Bounded waits make this unreachable; if it happens, leave L3 and the hook alone while it runs.
                ts_finish("FAIL", fmt("the plugin's thread still runs after %llu ms", (unsigned long long)TS_WORKER_MS), false);
            }
            return;
        }
        if (t.worker_exit_frame == 0) {
            t.worker_exit_frame = t.frame;
        }
        if (!g_ts_main_reported && t.frame - t.worker_exit_frame < TS_HELPER_FRAMES) {
            return;
        }

        std::string main_result, first, third, notes;
        {
            std::scoped_lock _{g_ts_mux};
            main_result = g_ts_main_result;
            first = g_ts_first;
            third = g_ts_third;
            notes = g_ts_notes;
        }
        if (!g_ts_main_reported) {
            notes += std::string{notes.empty() ? "" : "; "} + "the main state's helper did not report";
        }

        const bool ok = notes.empty() && main_result == "(5, 10, 15)" && first == "(25, 50, 75)" && third == "(250, 500, 750)";
        ts_finish(ok ? "PASS" : "FAIL",
            fmt("main state (thread %lu): (10, 20, 30) / 2 = %s, expected (5, 10, 15); plugin thread (%lu, L3's hook on %s): "
                "(100, 200, 300) / 4 = %s, then while the main state's call ran (1000, 2000, 3000) / 4 = %s%s%s",
                g_ts_main_tid.load(), main_result.empty() ? "(none)" : main_result.c_str(), g_ts_worker_tid.load(), t.t_name.c_str(),
                first.empty() ? "(none)" : first.c_str(), third.empty() ? "(none)" : third.c_str(), notes.empty() ? "" : "; ",
                notes.c_str()));
        break;
    }
    }
}

// ----------------------------------------------------------------------------------------------------------------
// plugin_regression: swap chains created for windows that are not the game's
// ----------------------------------------------------------------------------------------------------------------
// REFramework hooks IDXGIFactory2::CreateSwapChainForHwnd (D3D12Hook::create_swapchain) in the vtable all DXGI
// factories share, so the hook sees every swap chain created in the process. Overlays and in-process VR runtimes
// create swap chains for windows of their own (the Meta XR Simulator: its preview window, inside xrBeginSession).
// Such a swap chain does not replace the game's: it must not reset REFramework, and the hook must not make its creator
// wait for REFramework's locks. A swap chain for the game's own window still resets REFramework.
//
// The tests create 64x64 swap chains on the game's renderer (the D3D12 command queue or the D3D11 device from the
// renderer data), on threads of their own, and release them again; "another window" is a hidden window of the
// plugin's own. Before each creation they check that the factory's CreateSwapChainForHwnd is REFramework's hook, so a
// game where the hook is not in place fails instead of passing without reaching it.
//
// FOREIGN_SWAPCHAIN counts the on_device_reset calls from the creation until FS_PRESENTS_AFTER presents later: none
// expected, and the presents show that REFramework still presents. It counts the calls from every thread, so a resize
// by the game within those presents fails it too.
//
// The two lock-cycle tests make the deadlock seen with the simulator deterministic: an OpenXR call creates the
// runtime's window while it holds OpenXR::sync_mtx, while a ResizeBuffers holding the hook's lock waits for sync_mtx
// in VR::on_device_reset. g_cycle_lock stands in for sync_mtx: while a test runs, the plugin's on_device_reset
// callback signals that it was entered, then takes g_cycle_lock. Thread A takes g_cycle_lock and starts thread B, which
// creates a swap chain. Once B is inside the callback (or has finished), A creates its own swap chain for another
// window, then releases the lock.
// - SWAPCHAIN_LOCK_CYCLE: B's swap chain is for another window too. If B's creation takes the hook's lock and resets
//   REFramework, B waits for the lock A holds while A waits for the hook's lock B holds, and so does the render
//   thread: the game hangs.
// - SWAPCHAIN_RESET_CYCLE: B's swap chain is for the game's window, so B takes the hook's lock and resets REFramework,
//   the part the resize plays in the simulator deadlock. B's description has one buffer, which DXGI rejects for a flip
//   model (DXGI_ERROR_INVALID_CALL), so no second swap chain is made for the game's window. If A's creation waits for
//   the hook's lock, A and B wait for each other and the game hangs. If B's creation does not reset REFramework, A
//   goes on because B finished, and the test fails. REFramework hooks D3D12 again after B's reset and must go on
//   presenting (FS_PRESENTS_AFTER presents).
// All three are pre-recorded as FAIL and run late, before the Present tests below.
const char* const FOREIGN_SWAPCHAIN = "creating a swap chain for another window does not reset the device";
const char* const SWAPCHAIN_LOCK_CYCLE = "creating a swap chain for another window under a lock on_device_reset takes does not deadlock";
const char* const SWAPCHAIN_RESET_CYCLE = "creating a swap chain for another window under a lock that a reset for the game's window waits for does not deadlock";
constexpr int FS_PRESENTS_AFTER = 60;     // presents after the creation before the reset count is read
constexpr int FS_BUDGET_FRAMES = 1800;    // presents for the creating threads to finish
constexpr DWORD CYCLE_WAIT_MS = 5000;     // thread A's waits for thread B
constexpr size_t CREATE_SWAPCHAIN_FOR_HWND_SLOT = 15; // the IDXGIFactory2 vtable slot REFramework hooks
const wchar_t* const FS_WINDOW_CLASS = L"rftest_foreign_swapchain";
const wchar_t* const FS_WINDOW_TITLE = L"rftest foreign swap chain";

// The swap chain description a test creates with: a valid one, or one with a single buffer, which DXGI rejects for a
// flip model.
enum class SwapchainDesc { Valid, RejectedByDxgi };

std::atomic<int> g_device_resets{0};
thread_local int t_device_resets{0}; // on_device_reset calls on the calling thread
std::atomic<bool> g_reset_cb_registered{false}; // on_device_reset(on_device_reset_counted) succeeded in initialize

std::mutex g_cycle_lock;
std::atomic<bool> g_cycle_armed{false};
std::atomic<int> g_cycle_entries{0};
HANDLE g_cycle_entered{}; // manual-reset event: the callback was entered while the cycle test was armed

// The phase-1 tests (below): the thread whose reset runs the test's step, and the step.
std::atomic<DWORD> g_phase1_thread{0};
std::atomic<void (*)()> g_phase1_step{nullptr};
void phase1_on_reset();

void on_device_reset_counted() {
    ++g_device_resets;
    ++t_device_resets;

    if (g_cycle_armed) {
        ++g_cycle_entries;
        g_param->functions->log_info("[rftest] plugin: on_device_reset during the lock-cycle test (thread %lu): taking the test's lock",
            GetCurrentThreadId());
        SetEvent(g_cycle_entered);
        std::scoped_lock _{g_cycle_lock};
    }

    if (g_phase1_step != nullptr && g_phase1_thread == GetCurrentThreadId()) {
        phase1_on_reset();
    }
}

// The module an address lies in, or nullptr when it lies in none (heap memory, for one).
HMODULE module_of(const void* address) {
    HMODULE module{};
    return GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCWSTR)address,
        &module) ? module : nullptr;
}

// Whether CreateSwapChainForHwnd in the factory's vtable is REFramework's hook: it lies in REFramework's module, the
// one the plugin functions come from.
bool factory_hooked(IDXGIFactory2* factory) {
    const auto hook_module = module_of((*(void***)factory)[CREATE_SWAPCHAIN_FOR_HWND_SLOT]);
    return hook_module != nullptr && hook_module == module_of((const void*)g_param->functions->log_info);
}

// Creates a swap chain for wnd on the calling thread, then releases it, or hands it to *keep if keep is given.
// Returns the result of CreateSwapChainForHwnd, or of the step before it that failed (named in step).
HRESULT create_swapchain_for(HWND wnd, SwapchainDesc kind, const char*& step, IDXGISwapChain1** keep = nullptr) {
    const auto rd = g_param->renderer_data;
    const auto device = (IUnknown*)(rd->renderer_type == REFRAMEWORK_RENDERER_D3D12 ? rd->command_queue : rd->device);

    if (device == nullptr) {
        step = "renderer data: no command queue / device";
        return E_POINTER;
    }

    IDXGIFactory2* factory{};
    auto hr = CreateDXGIFactory1(__uuidof(IDXGIFactory2), (void**)&factory);

    if (FAILED(hr)) {
        step = "CreateDXGIFactory1";
        return hr;
    }

    if (!factory_hooked(factory)) {
        step = "the factory's CreateSwapChainForHwnd is not REFramework's hook";
        factory->Release();
        return E_FAIL;
    }

    DXGI_SWAP_CHAIN_DESC1 desc{};
    desc.Width = 64;
    desc.Height = 64;
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.BufferCount = kind == SwapchainDesc::Valid ? 2 : 1; // a flip model needs at least 2
    desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;

    IDXGISwapChain1* swapchain{};
    step = "CreateSwapChainForHwnd";
    hr = factory->CreateSwapChainForHwnd(device, wnd, &desc, nullptr, nullptr, &swapchain);

    if (swapchain != nullptr) {
        if (keep != nullptr) {
            *keep = swapchain;
        } else {
            swapchain->Release();
        }
    }

    factory->Release();
    return hr;
}

// A new hidden window of the plugin's own, created on (and owned by) the calling thread, or nullptr.
HWND create_test_window(const wchar_t* title) {
    static std::once_flag registered;
    std::call_once(registered, [] {
        WNDCLASSEXW wc{sizeof(wc)};
        wc.lpfnWndProc = DefWindowProcW;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.lpszClassName = FS_WINDOW_CLASS;
        RegisterClassExW(&wc);
    });

    return CreateWindowExW(0, FS_WINDOW_CLASS, title, WS_OVERLAPPEDWINDOW, 0, 0, 64, 64, nullptr, nullptr,
        GetModuleHandleW(nullptr), nullptr);
}

// Creates a swap chain for a new hidden window on the calling thread, then releases both. Returns as
// create_swapchain_for does, or the result of CreateWindowExW.
HRESULT create_foreign_swapchain(const char*& step) {
    const auto wnd = create_test_window(FS_WINDOW_TITLE);

    if (wnd == nullptr) {
        step = "CreateWindowExW";
        return HRESULT_FROM_WIN32(GetLastError());
    }

    const auto hr = create_swapchain_for(wnd, SwapchainDesc::Valid, step);
    DestroyWindow(wnd);
    return hr;
}

struct ForeignSwapchainTest {
    int resets_before{0};
    int done_frame{-1}; // the stage frame at which the creating thread was seen finished
    const char* step{};
    HRESULT hr{E_PENDING};
};
ForeignSwapchainTest g_fs{};
std::atomic<bool> g_fs_done{false};

void fs_start() {
    g_fs.resets_before = g_device_resets;
    CreateThread(nullptr, 0, [](LPVOID) -> DWORD {
        g_fs.hr = create_foreign_swapchain(g_fs.step);
        g_fs_done = true;
        return 0;
    }, nullptr, 0, nullptr);
}

// Called from on_present with the presents since the test started, until it returns true (the result is recorded).
bool fs_step(int stage_frame) {
    if (!g_fs_done) {
        if (stage_frame > FS_BUDGET_FRAMES) {
            g_regression.record(FOREIGN_SWAPCHAIN, false, fmt("the creating thread did not finish within %d presents", FS_BUDGET_FRAMES));
            return true;
        }
        return false;
    }

    if (g_fs.done_frame < 0) {
        g_fs.done_frame = stage_frame;
    }

    const auto presents = stage_frame - g_fs.done_frame;
    if (presents < FS_PRESENTS_AFTER) {
        return false;
    }

    const auto resets = g_device_resets - g_fs.resets_before;
    g_regression.record(FOREIGN_SWAPCHAIN, g_reset_cb_registered && g_fs.hr == S_OK && resets == 0,
        fmt("%s 0x%08lX; on_device_reset called %d times; %d presents after it%s", g_fs.step, (unsigned long)g_fs.hr, resets, presents,
            g_reset_cb_registered ? "" : "; registering the on_device_reset callback failed"));
    return true;
}

// Why thread A went on to create its swap chain.
enum class CycleWake { NotWaited, CallbackEntered, BFinished, TimedOut };

const char* to_string(CycleWake w) {
    switch (w) {
    case CycleWake::CallbackEntered: return "on_device_reset was entered";
    case CycleWake::BFinished: return "thread B finished";
    case CycleWake::TimedOut: return "it timed out waiting for thread B";
    default: return "thread B could not be started";
    }
}

struct SwapchainCycleTest {
    const char* step_a{};
    const char* step_b{};
    HRESULT hr_a{E_PENDING};
    HRESULT hr_b{E_PENDING};
    CycleWake woke{CycleWake::NotWaited};
    bool b_finished{false};
};
SwapchainCycleTest g_cycle{};
std::atomic<bool> g_cycle_done{false};

DWORD WINAPI cycle_thread_b(LPVOID) {
    g_cycle.hr_b = create_foreign_swapchain(g_cycle.step_b);
    return 0;
}

DWORD WINAPI cycle_thread_a(LPVOID) {
    auto& t = g_cycle;
    std::unique_lock lock{g_cycle_lock};
    const auto b = CreateThread(nullptr, 0, cycle_thread_b, nullptr, 0, nullptr);

    if (b != nullptr) {
        const HANDLE events[] = {g_cycle_entered, b};
        const auto r = WaitForMultipleObjects(2, events, FALSE, CYCLE_WAIT_MS);
        t.woke = r == WAIT_OBJECT_0 ? CycleWake::CallbackEntered : r == WAIT_OBJECT_0 + 1 ? CycleWake::BFinished : CycleWake::TimedOut;
        g_param->functions->log_info("[rftest] plugin: lock-cycle test: thread A (%lu) goes on because %s and creates its swap chain",
            GetCurrentThreadId(), to_string(t.woke));
    }

    t.hr_a = create_foreign_swapchain(t.step_a);
    lock.unlock();

    if (b != nullptr) {
        t.b_finished = WaitForSingleObject(b, CYCLE_WAIT_MS) == WAIT_OBJECT_0;
        CloseHandle(b);
    }

    g_cycle_armed = false;
    g_cycle_done = true;
    return 0;
}

void cycle_start() {
    g_cycle_entered = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    g_cycle_armed = true;
    CreateThread(nullptr, 0, cycle_thread_a, nullptr, 0, nullptr);
}

// Called from on_present with the presents since the test started, until it returns true (the result is recorded).
bool cycle_step(int stage_frame) {
    if (!g_cycle_done) {
        if (stage_frame > FS_BUDGET_FRAMES) {
            g_regression.record(SWAPCHAIN_LOCK_CYCLE, false, fmt("the threads did not finish within %d presents", FS_BUDGET_FRAMES));
            return true;
        }
        return false;
    }

    const auto& t = g_cycle;
    g_regression.record(SWAPCHAIN_LOCK_CYCLE, g_reset_cb_registered && t.hr_a == S_OK && t.hr_b == S_OK && t.b_finished &&
        (t.woke == CycleWake::CallbackEntered || t.woke == CycleWake::BFinished),
        fmt("thread B: %s 0x%08lX, %s; thread A went on because %s: %s 0x%08lX; on_device_reset entered %d times during the test%s",
            t.step_b ? t.step_b : "(none)", (unsigned long)t.hr_b, t.b_finished ? "finished" : "did not finish", to_string(t.woke),
            t.step_a ? t.step_a : "(none)", (unsigned long)t.hr_a, g_cycle_entries.load(),
            g_reset_cb_registered ? "" : "; registering the on_device_reset callback failed"));
    CloseHandle(g_cycle_entered);
    return true;
}

struct SwapchainResetCycleTest {
    HWND game_wnd{};      // OutputWindow of the renderer data's swap chain
    const char* step_a{};
    const char* step_b{};
    HRESULT hr_a{E_PENDING};
    HRESULT hr_b{E_PENDING};
    int b_resets{0};      // on_device_reset calls on thread B
    int entries_before{0};
    CycleWake woke{CycleWake::NotWaited};
    bool b_finished{false};
    int done_frame{-1};   // the stage frame at which both threads were seen finished
};
SwapchainResetCycleTest g_reset_cycle{};
std::atomic<bool> g_reset_cycle_done{false};

DWORD WINAPI reset_cycle_thread_b(LPVOID) {
    auto& t = g_reset_cycle;

    if (t.game_wnd == nullptr) {
        t.step_b = "the game's window from the renderer data's swap chain";
        t.hr_b = E_POINTER;
        return 0;
    }

    t.hr_b = create_swapchain_for(t.game_wnd, SwapchainDesc::RejectedByDxgi, t.step_b);
    t.b_resets = t_device_resets;
    return 0;
}

DWORD WINAPI reset_cycle_thread_a(LPVOID) {
    auto& t = g_reset_cycle;
    std::unique_lock lock{g_cycle_lock};
    const auto b = CreateThread(nullptr, 0, reset_cycle_thread_b, nullptr, 0, nullptr);

    if (b != nullptr) {
        const HANDLE events[] = {g_cycle_entered, b};
        const auto r = WaitForMultipleObjects(2, events, FALSE, CYCLE_WAIT_MS);
        t.woke = r == WAIT_OBJECT_0 ? CycleWake::CallbackEntered : r == WAIT_OBJECT_0 + 1 ? CycleWake::BFinished : CycleWake::TimedOut;
        g_param->functions->log_info("[rftest] plugin: reset-cycle test: thread A (%lu) goes on because %s and creates its swap chain",
            GetCurrentThreadId(), to_string(t.woke));
    }

    t.hr_a = create_foreign_swapchain(t.step_a);
    lock.unlock();

    if (b != nullptr) {
        t.b_finished = WaitForSingleObject(b, CYCLE_WAIT_MS) == WAIT_OBJECT_0;
        CloseHandle(b);
    }

    g_cycle_armed = false;
    g_reset_cycle_done = true;
    return 0;
}

// Called from on_present: reads the game's window there, where the renderer data is current.
void reset_cycle_start() {
    auto& t = g_reset_cycle;
    const auto swapchain = (IDXGISwapChain*)g_param->renderer_data->swapchain;
    DXGI_SWAP_CHAIN_DESC desc{};

    if (swapchain != nullptr && SUCCEEDED(swapchain->GetDesc(&desc))) {
        t.game_wnd = desc.OutputWindow;
    }

    t.entries_before = g_cycle_entries;
    g_cycle_entered = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    g_cycle_armed = true;
    CreateThread(nullptr, 0, reset_cycle_thread_a, nullptr, 0, nullptr);
}

// Called from on_present with the presents since the test started, until it returns true (the result is recorded).
bool reset_cycle_step(int stage_frame) {
    auto& t = g_reset_cycle;

    if (!g_reset_cycle_done) {
        if (stage_frame > FS_BUDGET_FRAMES) {
            g_regression.record(SWAPCHAIN_RESET_CYCLE, false, fmt("the threads did not finish within %d presents", FS_BUDGET_FRAMES));
            return true;
        }
        return false;
    }

    if (t.done_frame < 0) {
        t.done_frame = stage_frame;
    }

    const auto presents = stage_frame - t.done_frame;
    if (presents < FS_PRESENTS_AFTER) {
        return false;
    }

    g_regression.record(SWAPCHAIN_RESET_CYCLE, g_reset_cb_registered && t.hr_b == DXGI_ERROR_INVALID_CALL && t.b_resets == 1 &&
        t.b_finished && t.woke == CycleWake::CallbackEntered && t.hr_a == S_OK,
        fmt("thread B (the game's window %p): %s 0x%08lX, on_device_reset called %d times on it, %s; thread A went on because %s: "
            "%s 0x%08lX; on_device_reset entered %d times during the test; %d presents after it%s",
            (void*)t.game_wnd, t.step_b ? t.step_b : "(none)", (unsigned long)t.hr_b, t.b_resets, t.b_finished ? "finished" : "did not finish",
            to_string(t.woke), t.step_a ? t.step_a : "(none)", (unsigned long)t.hr_a, g_cycle_entries.load() - t.entries_before, presents,
            g_reset_cb_registered ? "" : "; registering the on_device_reset callback failed"));
    CloseHandle(g_cycle_entered);
    return true;
}

// ----------------------------------------------------------------------------------------------------------------
// plugin_regression: Presents of swap chains for windows that are not the game's, in REFramework's phase 1
// ----------------------------------------------------------------------------------------------------------------
// D3D12Hook hooks Present in two phases. When it hooks D3D12 it replaces Present in the vtable that every swap chain
// of the class shares (phase 1), so every swap chain's Present reaches it. The first Present of a window it does not
// filter makes that swap chain REFramework's: the swap chain gets a hooked copy of the vtable of its own and the shared
// vtable is restored (phase 2). From then on only that swap chain's Presents reach REFramework. So a swap chain for
// another window reaches the Present hook only in phase 1: after REFramework hooked D3D12, until the game's next Present.
//
// These tests make phase 1 last while thread B holds REFramework's hook lock. B creates a swap chain for the game's
// window with the description DXGI rejects (as SWAPCHAIN_RESET_CYCLE does), so REFramework takes its hook lock and
// resets. B's on_device_reset callback creates a second one for the game's window, nested (the lock is recursive):
// REFramework resets again, removes its hooks and hooks D3D12 again, which is phase 1. The game's next Present waits for
// the lock B holds, so phase 1 lasts while the callback runs the test's step. When B's first creation goes on,
// REFramework hooks D3D12 again, takes the game's swap chain back at its next Present and must go on presenting
// (FS_PRESENTS_AFTER presents). The tests read phase 1 off the game's swap chain (the renderer data's): its vtable is
// its class's again, in a module image (REFramework's copy is heap memory), and that vtable's Present lies in
// REFramework's module.
//
// WINDOW_FILTER_LATE: REFramework filters windows whose title contains "PimaxXR" (an in-process VR runtime's window).
// It classifies a window on a thread of its own after the first Present it sees from it, and filters the window until
// then. B creates such a window long after the game's, Presents its swap chain once, waits WF_CLASSIFY_MS (dispatching
// messages, as a window's thread normally does) and Presents again. If REFramework takes that swap chain, phase 1 has
// ended (the shared vtable's Present is no longer REFramework's) and the test fails. Either way the reset after B's step
// gives REFramework the game's swap chain back; B keeps its window and swap chain until REFramework presents again.
//
// WINDOW_FILTER_NO_MESSAGES: the same with another such window, but B does not dispatch messages while it waits: it
// Presents the swap chain every WF_PRESENT_EVERY_MS instead, as a runtime's render loop presenting a window its thread
// owns would. Reading the title with GetWindowText sends the window a message and waits for B to dispatch it; if
// REFramework's classification does that while holding the lock its Present hook takes to look the window up, B and
// the classification wait for each other and the game hangs. The classification must read the title without a message
// to the window's thread (InternalGetWindowText).
//
// What the two WINDOW_FILTER tests pin depends on the build. The Present hook passes every window that is not the
// game's to the original before its lock and before the filter (the fix PRESENT_CYCLE pins), and REFramework knows the
// game's window long before these tests run. With that check, B's windows never reach the filter: the two tests then
// only show that REFramework does not take another window's swap chain in phase 1. They pin the filter itself (its
// thread keeps classifying, and it reads titles without a message to the window's thread) only on builds without
// that check. The filter still decides for windows presented before the game's window is known, and in D3D11.
//
// PRESENT_CYCLE: thread A holds g_cycle_lock and Presents a swap chain for a window of its own while B, in its
// callback, waits for g_cycle_lock and holds REFramework's hook lock: an in-process OpenXR runtime presenting its
// preview window while it holds OpenXR::sync_mtx, against a reset that waits for sync_mtx in VR::on_device_reset. If
// A's Present waits for the hook lock, A and B wait for each other and the game hangs. A Presents
// PC_PHASE1_PRESENTS times, PC_PRESENT_GAP_MS apart, as a runtime presents every frame: the first Present of a window
// REFramework has not seen is always filtered, so a fix that only moved the window filter before the lock would pass
// one Present and hang on the next (the filter has classified the window by then). A Presents the same swap chain once
// before the test, in phase 2, where REFramework's hook is not on its path. Each Present in phase 1 must return the
// same result and move the swap chain's present count (GetLastPresentCount) by exactly one, as that one did, so a
// hook that drops the Present fails.
//
// All three are pre-recorded as FAIL and run last, in that order.
const char* const WINDOW_FILTER_LATE = "a window with a VR runtime's title that REFramework first sees late is filtered: its swap chain does not become REFramework's";
const char* const WINDOW_FILTER_NO_MESSAGES = "a window with a VR runtime's title whose thread presents it without dispatching messages is filtered without a deadlock";
const char* const PRESENT_CYCLE = "presenting a swap chain for another window under a lock that a reset for the game's window waits for does not deadlock";
constexpr size_t PRESENT_SLOT = 8;          // the IDXGISwapChain vtable slot REFramework hooks
constexpr DWORD WF_CLASSIFY_MS = 2500;      // between B's two Presents: many runs of the filter's thread (every 100 ms),
                                            // and longer than the 2 s it filters a window that still waits for one
constexpr DWORD WF_PRESENT_EVERY_MS = 10;   // WINDOW_FILTER_NO_MESSAGES: B's Presents meanwhile
constexpr DWORD WF_KEEP_MS = 60000;         // at most this long B keeps its window for REFramework to present again
constexpr int PC_PHASE1_PRESENTS = 2;       // PRESENT_CYCLE: A's Presents in phase 1
constexpr DWORD PC_PRESENT_GAP_MS = 500;    // between them: several runs of the filter's thread (every 100 ms)

// What thread B does between its two Presents.
enum class WfWait { Dispatching, PresentingWithoutDispatching };

// Whether a Present on any swap chain of swapchain's class reaches REFramework's hook (its phase 1): the swap chain's
// vtable is its class's, in a module image, and that vtable's Present lies in REFramework's module.
bool present_hooked_for_class(IUnknown* swapchain) {
    if (swapchain == nullptr) {
        return false;
    }

    const auto vtable = *(void***)swapchain;
    return module_of(vtable) != nullptr && module_of(vtable[PRESENT_SLOT]) == module_of((const void*)g_param->functions->log_info);
}

// Waits until event (if given) is set or ms have passed, dispatching the calling thread's messages meanwhile. Returns
// whether the event was set.
bool wait_dispatching(HANDLE event, DWORD ms) {
    const auto end = GetTickCount64() + ms;

    for (;;) {
        MSG msg{};
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            DispatchMessageW(&msg);
        }

        const auto now = GetTickCount64();
        if (now >= end) {
            return false;
        }

        const auto r = MsgWaitForMultipleObjects(event != nullptr ? 1 : 0, event != nullptr ? &event : nullptr, FALSE, (DWORD)(end - now), QS_ALLINPUT);
        if (event != nullptr && r == WAIT_OBJECT_0) {
            return true;
        }
    }
}

struct Phase1Run {
    IUnknown* game_swapchain{}; // the renderer data's swap chain
    HWND game_wnd{};            // its OutputWindow
    const char* step_outer{};
    const char* step_nested{};
    HRESULT hr_outer{E_PENDING};
    HRESULT hr_nested{E_PENDING};
    bool step_ran{false};
    bool phase1{false};         // REFramework was in phase 1 after the nested creation
    int b_resets{0};            // on_device_reset calls on thread B
};
Phase1Run g_phase1{};
thread_local bool t_phase1_nested{false};

// Called from on_present: reads the game's swap chain there, where the renderer data is current.
void phase1_prepare() {
    g_phase1 = {};
    const auto swapchain = (IDXGISwapChain*)g_param->renderer_data->swapchain;
    DXGI_SWAP_CHAIN_DESC desc{};

    if (swapchain != nullptr && SUCCEEDED(swapchain->GetDesc(&desc))) {
        g_phase1.game_swapchain = swapchain;
        g_phase1.game_wnd = desc.OutputWindow;
    }
}

// On thread B: creates the swap chain for the game's window whose reset runs step in phase 1.
void phase1_run(void (*step)()) {
    auto& p = g_phase1;

    if (p.game_wnd == nullptr) {
        p.step_outer = "the game's window from the renderer data's swap chain";
        p.hr_outer = E_POINTER;
        return;
    }

    g_phase1_thread = GetCurrentThreadId();
    g_phase1_step = step;
    p.hr_outer = create_swapchain_for(p.game_wnd, SwapchainDesc::RejectedByDxgi, p.step_outer);
    g_phase1_step = nullptr;
    g_phase1_thread = 0;
    p.b_resets = t_device_resets;
}

// B's on_device_reset callback: the reset of B's creation creates the nested swap chain, then runs the step; the
// nested creation's reset comes back here and does nothing more.
void phase1_on_reset() {
    const auto step = g_phase1_step.load();

    if (step == nullptr || t_phase1_nested) {
        return;
    }

    auto& p = g_phase1;
    t_phase1_nested = true;
    p.hr_nested = create_swapchain_for(p.game_wnd, SwapchainDesc::RejectedByDxgi, p.step_nested);
    p.phase1 = present_hooked_for_class(p.game_swapchain);
    p.step_ran = true;
    step();
    t_phase1_nested = false;
}

bool phase1_ok() {
    const auto& p = g_phase1;
    return p.hr_outer == DXGI_ERROR_INVALID_CALL && p.hr_nested == DXGI_ERROR_INVALID_CALL && p.b_resets == 2 && p.step_ran && p.phase1;
}

std::string phase1_detail() {
    const auto& p = g_phase1;
    return fmt("thread B (the game's window %p): %s 0x%08lX, nested %s 0x%08lX, on_device_reset called %d times on it, phase 1 in "
        "its callback: %s", (void*)p.game_wnd, p.step_outer ? p.step_outer : "(none)", (unsigned long)p.hr_outer,
        p.step_nested ? p.step_nested : "(none)", (unsigned long)p.hr_nested, p.b_resets, !p.step_ran ? "not reached" : p.phase1 ? "yes" : "no");
}

struct WindowFilterTest {
    const char* name;             // the test
    const wchar_t* title;         // B's window's
    WfWait wait;
    IDXGISwapChain1* swapchain{};
    const char* step{};
    HRESULT hr_create{E_PENDING};
    HRESULT hr_present1{E_PENDING};
    HRESULT hr_present2{E_PENDING};
    bool phase1_after1{false};
    bool phase1_after2{false};
    int done_frame{-1};           // the stage frame at which B's creation for the game's window was seen returned
};
WindowFilterTest g_wf_late{WINDOW_FILTER_LATE, L"rftest PimaxXR stand-in", WfWait::Dispatching};
WindowFilterTest g_wf_no_messages{WINDOW_FILTER_NO_MESSAGES, L"rftest PimaxXR stand-in without messages", WfWait::PresentingWithoutDispatching};
WindowFilterTest* g_wf{};         // the one running
HANDLE g_wf_release{};            // manual-reset event: REFramework presents again, B may release its window
std::atomic<bool> g_wf_returned{false};
std::atomic<bool> g_wf_done{false};

// Thread B's step, in phase 1.
void wf_step() {
    auto& t = *g_wf;
    t.hr_present1 = t.swapchain->Present(0, 0);
    t.phase1_after1 = present_hooked_for_class(g_phase1.game_swapchain);

    if (t.wait == WfWait::Dispatching) {
        wait_dispatching(nullptr, WF_CLASSIFY_MS);
    } else {
        for (const auto end = GetTickCount64() + WF_CLASSIFY_MS; GetTickCount64() < end;) {
            t.swapchain->Present(0, 0);
            Sleep(WF_PRESENT_EVERY_MS);
        }
    }

    t.hr_present2 = t.swapchain->Present(0, 0);
    t.phase1_after2 = present_hooked_for_class(g_phase1.game_swapchain);
}

DWORD WINAPI wf_thread_b(LPVOID) {
    auto& t = *g_wf;
    const auto wnd = create_test_window(t.title);

    if (wnd == nullptr) {
        t.step = "CreateWindowExW";
        t.hr_create = HRESULT_FROM_WIN32(GetLastError());
    } else {
        t.hr_create = create_swapchain_for(wnd, SwapchainDesc::Valid, t.step, &t.swapchain);
    }

    if (t.swapchain != nullptr) {
        phase1_run(wf_step);
    }

    g_wf_returned = true;

    // A build that took the swap chain uses it and the window until REFramework takes the game's swap chain back.
    wait_dispatching(g_wf_release, WF_KEEP_MS);

    if (t.swapchain != nullptr) {
        t.swapchain->Release();
    }

    if (wnd != nullptr) {
        DestroyWindow(wnd);
    }

    g_wf_done = true;
    return 0;
}

void wf_start(WindowFilterTest& test) {
    phase1_prepare();
    g_wf = &test;
    g_wf_returned = false;
    g_wf_done = false;
    g_wf_release = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    CreateThread(nullptr, 0, wf_thread_b, nullptr, 0, nullptr);
}

// Called from on_present with the presents since the test started, until it returns true (the result is recorded).
bool wf_present_step(int stage_frame) {
    auto& t = *g_wf;

    if (!g_wf_returned) {
        if (stage_frame > FS_BUDGET_FRAMES) {
            g_regression.record(t.name, false, fmt("thread B did not finish within %d presents", FS_BUDGET_FRAMES));
            return true;
        }
        return false;
    }

    if (t.done_frame < 0) {
        t.done_frame = stage_frame;
    }

    const auto presents = stage_frame - t.done_frame;
    if (presents < FS_PRESENTS_AFTER) {
        return false;
    }

    SetEvent(g_wf_release);

    if (!g_wf_done) {
        if (presents > FS_BUDGET_FRAMES) {
            g_regression.record(t.name, false, fmt("thread B did not release its window within %d presents", FS_BUDGET_FRAMES));
            return true;
        }
        return false;
    }

    g_regression.record(t.name, g_reset_cb_registered && phase1_ok() && t.hr_create == S_OK && t.phase1_after2,
        fmt("%s; the window \"%ls\": %s 0x%08lX; Present 0x%08lX, phase 1 after it: %s; Present %lu ms later (%s meanwhile) "
            "0x%08lX, phase 1 after it: %s; %d presents after it%s",
            phase1_detail().c_str(), t.title, t.step ? t.step : "(none)", (unsigned long)t.hr_create, (unsigned long)t.hr_present1,
            t.phase1_after1 ? "yes" : "no", (unsigned long)WF_CLASSIFY_MS,
            t.wait == WfWait::Dispatching ? "dispatching messages" : "presenting without dispatching messages", (unsigned long)t.hr_present2,
            t.phase1_after2 ? "yes" : "no (REFramework took its swap chain)", presents,
            g_reset_cb_registered ? "" : "; registering the on_device_reset callback failed"));
    CloseHandle(g_wf_release);
    return true;
}

// One Present of thread A's swap chain: its result and how far it moved the swap chain's present count.
struct CountedPresent {
    HRESULT hr{E_PENDING};
    UINT counted{0}; // GetLastPresentCount after minus before: 1 if the Present reached DXGI
};

CountedPresent present_counted(IDXGISwapChain1* swapchain) {
    CountedPresent p{};
    UINT before{}, after{};
    swapchain->GetLastPresentCount(&before);
    p.hr = swapchain->Present(0, 0);
    swapchain->GetLastPresentCount(&after);
    p.counted = after - before;
    return p;
}

struct PresentCycleTest {
    const char* step_a{};
    HRESULT hr_create{E_PENDING};
    CountedPresent control{};                  // A's Present before the test, in phase 2
    CountedPresent cycle[PC_PHASE1_PRESENTS]{}; // A's Presents while B waits in its callback
    bool phase1_at_present{false};
    CycleWake woke{CycleWake::NotWaited};
    bool b_finished{false};
    int done_frame{-1};            // the stage frame at which both threads were seen finished
};
PresentCycleTest g_pc{};
std::atomic<bool> g_pc_done{false};

// Thread B's step, in phase 1.
void pc_step() {
    g_param->functions->log_info("[rftest] plugin: present-cycle test: thread B (%lu) in on_device_reset, phase 1: %d; taking the test's lock",
        GetCurrentThreadId(), (int)g_phase1.phase1);
    SetEvent(g_cycle_entered);
    std::scoped_lock _{g_cycle_lock};
}

DWORD WINAPI pc_thread_b(LPVOID) {
    phase1_run(pc_step);
    return 0;
}

DWORD WINAPI pc_thread_a(LPVOID) {
    auto& t = g_pc;
    IDXGISwapChain1* swapchain{};
    const auto wnd = create_test_window(FS_WINDOW_TITLE);

    if (wnd == nullptr) {
        t.step_a = "CreateWindowExW";
        t.hr_create = HRESULT_FROM_WIN32(GetLastError());
    } else {
        t.hr_create = create_swapchain_for(wnd, SwapchainDesc::Valid, t.step_a, &swapchain);
    }

    if (swapchain != nullptr) {
        t.control = present_counted(swapchain);
    }

    std::unique_lock lock{g_cycle_lock};
    const auto b = CreateThread(nullptr, 0, pc_thread_b, nullptr, 0, nullptr);

    if (b != nullptr) {
        const HANDLE events[] = {g_cycle_entered, b};
        const auto r = WaitForMultipleObjects(2, events, FALSE, CYCLE_WAIT_MS);
        t.woke = r == WAIT_OBJECT_0 ? CycleWake::CallbackEntered : r == WAIT_OBJECT_0 + 1 ? CycleWake::BFinished : CycleWake::TimedOut;
        g_param->functions->log_info("[rftest] plugin: present-cycle test: thread A (%lu) goes on because %s and presents its swap chain",
            GetCurrentThreadId(), to_string(t.woke));
    }

    t.phase1_at_present = present_hooked_for_class(g_phase1.game_swapchain);

    if (swapchain != nullptr) {
        for (auto i = 0; i < PC_PHASE1_PRESENTS; ++i) {
            if (i > 0) {
                wait_dispatching(nullptr, PC_PRESENT_GAP_MS);
            }

            t.cycle[i] = present_counted(swapchain);
        }
    }

    lock.unlock();

    if (b != nullptr) {
        t.b_finished = WaitForSingleObject(b, CYCLE_WAIT_MS) == WAIT_OBJECT_0;
        CloseHandle(b);
    }

    if (swapchain != nullptr) {
        swapchain->Release();
    }

    if (wnd != nullptr) {
        DestroyWindow(wnd);
    }

    g_pc_done = true;
    return 0;
}

void pc_start() {
    phase1_prepare();
    g_cycle_entered = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    CreateThread(nullptr, 0, pc_thread_a, nullptr, 0, nullptr);
}

// Called from on_present with the presents since the test started, until it returns true (the result is recorded).
bool pc_present_step(int stage_frame) {
    auto& t = g_pc;

    if (!g_pc_done) {
        if (stage_frame > FS_BUDGET_FRAMES) {
            g_regression.record(PRESENT_CYCLE, false, fmt("the threads did not finish within %d presents", FS_BUDGET_FRAMES));
            return true;
        }
        return false;
    }

    if (t.done_frame < 0) {
        t.done_frame = stage_frame;
    }

    const auto presents = stage_frame - t.done_frame;
    if (presents < FS_PRESENTS_AFTER) {
        return false;
    }

    // Every Present returns what A's Present returned before the test and reaches DXGI exactly once.
    auto presents_ok = SUCCEEDED(t.control.hr) && t.control.counted == 1;
    std::string cycle_detail{};

    for (const auto& p : t.cycle) {
        presents_ok = presents_ok && p.hr == t.control.hr && p.counted == 1;
        cycle_detail += fmt("%s0x%08lX (counted %u)", cycle_detail.empty() ? "" : ", ", (unsigned long)p.hr, p.counted);
    }

    g_regression.record(PRESENT_CYCLE, g_reset_cb_registered && phase1_ok() && t.woke == CycleWake::CallbackEntered &&
        t.phase1_at_present && t.hr_create == S_OK && presents_ok && t.b_finished,
        fmt("%s, %s; thread A went on because %s; its window's swap chain: %s 0x%08lX; Present before the test 0x%08lX "
            "(counted %u), then %d in phase 1 (%s), %lu ms apart: %s; %d presents after it%s",
            phase1_detail().c_str(), t.b_finished ? "finished" : "did not finish", to_string(t.woke), t.step_a ? t.step_a : "(none)",
            (unsigned long)t.hr_create, (unsigned long)t.control.hr, t.control.counted, PC_PHASE1_PRESENTS,
            t.phase1_at_present ? "yes" : "no", (unsigned long)PC_PRESENT_GAP_MS, cycle_detail.c_str(),
            presents, g_reset_cb_registered ? "" : "; registering the on_device_reset callback failed"));
    CloseHandle(g_cycle_entered);
    return true;
}

// ----------------------------------------------------------------------------------------------------------------
// Device changes (#1298). The engine lists its DirectInput controllers (IDirectInput8W::EnumDevices) again only when its
// window gets a WM_DEVICECHANGE it cares about: DBT_DEVNODES_CHANGED, or the arrival or removal of any device interface.
// REFramework keeps most of them from the game (each one costs a stutter, also for a disk), and let only XUSB devices
// (Xbox controllers) through. Any other controller, like a DualShock 4, a DualSense or most Bluetooth ones, is a HID
// device: once disconnected it stayed dead in DMC5 until the game was restarted. The thread here sends the game's window
// the messages Windows sends and counts the EnumDevices calls in the process. Not by caller: Steam's overlay wraps the
// game's IDirectInput8W and makes the call for it, one for one. Without a message there must be none. The XUSB count is
// only reported: DMC5 (TDB 67) lists its DirectInput controllers for any device, Onimusha WotS (TDB 82) for HID ones only.
// ----------------------------------------------------------------------------------------------------------------
const char* const DC_HID = "the game lists its controllers again when a HID device arrives and when one is removed";
const char* const DC_OTHER = "the game does not list its controllers again when a disk arrives (control)";
constexpr GUID DC_IID_IDIRECTINPUT8W{0xBF798031, 0x483A, 0x4DA2, {0xAA, 0x99, 0x5D, 0x64, 0xED, 0x36, 0x97, 0x00}};
constexpr GUID DC_INTERFACE_HID{0x4D1E55B2, 0xF16F, 0x11CF, {0x88, 0xCB, 0x00, 0x11, 0x11, 0x00, 0x00, 0x30}};
constexpr GUID DC_INTERFACE_XUSB{0xEC87F1E3, 0xC13B, 0x4100, {0xB5, 0xF7, 0x8B, 0x84, 0xD5, 0x42, 0x60, 0xCB}};
constexpr GUID DC_INTERFACE_DISK{0x53F56307, 0xB6BF, 0x11D0, {0x94, 0xF2, 0x00, 0xA0, 0xC9, 0x1E, 0xFB, 0x8B}};
constexpr size_t DC_ENUM_DEVICES_SLOT = 4; // IDirectInput8W: IUnknown's three, CreateDevice, EnumDevices
constexpr DWORD DC_LIST_BOUND_MS = 3000;   // how long the game may take to list its controllers after a message
constexpr DWORD DC_QUIET_MS = 1000;        // between two messages, for the calls of the first one to end
constexpr int DC_BUDGET_FRAMES = 6000;

using EnumDevicesFn = HRESULT(WINAPI*)(IDirectInput8W*, DWORD, LPDIENUMDEVICESCALLBACKW, LPVOID, DWORD);
EnumDevicesFn g_dc_enum_devices{};
std::atomic<int> g_dc_calls{0};
std::atomic<bool> g_dc_done{false};
struct DeviceChangeTest {
    std::string error{};
    int idle{}, xusb{}, disk{}, hid_arrival{}, hid_removal{}; // EnumDevices calls after each message
};
DeviceChangeTest g_dc{};

HRESULT WINAPI dc_enum_devices(IDirectInput8W* self, DWORD type, LPDIENUMDEVICESCALLBACKW callback, LPVOID context, DWORD flags) {
    ++g_dc_calls;
    return g_dc_enum_devices(self, type, callback, context, flags);
}

// Every IDirectInput8W of the system's dinput8.dll has the same method table, the one behind the game's too.
void** dc_enum_devices_slot() {
    wchar_t path[MAX_PATH]{};
    GetSystemDirectoryW(path, MAX_PATH);
    const auto dinput8 = LoadLibraryW((std::wstring{path} + L"\\dinput8.dll").c_str());
    const auto create = dinput8 != nullptr ? (decltype(&DirectInput8Create))GetProcAddress(dinput8, "DirectInput8Create") : nullptr;
    IDirectInput8W* dinput{};
    if (create == nullptr || FAILED(create(GetModuleHandleW(nullptr), DIRECTINPUT_VERSION, DC_IID_IDIRECTINPUT8W, (void**)&dinput, nullptr))) {
        return nullptr;
    }
    const auto slot = *(void***)dinput + DC_ENUM_DEVICES_SLOT;
    dinput->Release();
    return slot;
}

void dc_write_slot(void** slot, void* value) {
    DWORD protect{};
    VirtualProtect(slot, sizeof(void*), PAGE_READWRITE, &protect);
    InterlockedExchangePointer(slot, value);
    VirtualProtect(slot, sizeof(void*), protect, &protect);
}

// The EnumDevices calls within DC_LIST_BOUND_MS of the message, or of now without one (event 0).
int dc_calls_after(HWND wnd, WPARAM event, const GUID& interface_class) {
    Sleep(DC_QUIET_MS);
    g_dc_calls = 0;
    if (event != 0) {
        DEV_BROADCAST_DEVICEINTERFACE_W device{};
        device.dbcc_size = sizeof(device);
        device.dbcc_devicetype = DBT_DEVTYP_DEVICEINTERFACE;
        device.dbcc_classguid = interface_class;
        // As Windows sends it: a sent message (one with a pointer can't be posted).
        DWORD_PTR result{};
        if (SendMessageTimeoutW(wnd, WM_DEVICECHANGE, event, (LPARAM)&device, SMTO_NORMAL, 5000, &result) == 0) {
            g_dc.error = fmt("the game's window did not take WM_DEVICECHANGE, error %lu", GetLastError());
        }
    }
    Sleep(DC_LIST_BOUND_MS);
    return g_dc_calls;
}

DWORD WINAPI dc_thread(LPVOID) {
    DXGI_SWAP_CHAIN_DESC desc{};
    const auto swapchain = (IDXGISwapChain*)g_param->renderer_data->swapchain;
    const auto slot = dc_enum_devices_slot();
    if (swapchain == nullptr || FAILED(swapchain->GetDesc(&desc)) || desc.OutputWindow == nullptr) {
        g_dc.error = "no game window (renderer data's swap chain)";
    } else if (slot == nullptr) {
        g_dc.error = "no IDirectInput8W from the system's dinput8.dll";
    } else {
        g_dc_enum_devices = (EnumDevicesFn)*slot;
        dc_write_slot(slot, (void*)&dc_enum_devices);
        g_dc.idle = dc_calls_after(desc.OutputWindow, 0, {});
        g_dc.xusb = dc_calls_after(desc.OutputWindow, DBT_DEVICEARRIVAL, DC_INTERFACE_XUSB);
        g_dc.disk = dc_calls_after(desc.OutputWindow, DBT_DEVICEARRIVAL, DC_INTERFACE_DISK);
        g_dc.hid_arrival = dc_calls_after(desc.OutputWindow, DBT_DEVICEARRIVAL, DC_INTERFACE_HID);
        g_dc.hid_removal = dc_calls_after(desc.OutputWindow, DBT_DEVICEREMOVECOMPLETE, DC_INTERFACE_HID);
        dc_write_slot(slot, (void*)g_dc_enum_devices);
    }
    g_dc_done = true;
    return 0;
}

// Called from on_present with the presents since the test started, until it returns true (the results are recorded).
bool dc_present_step(int stage_frame) {
    if (!g_dc_done) {
        if (stage_frame > DC_BUDGET_FRAMES) {
            for (const auto name : {DC_HID, DC_OTHER}) {
                g_regression.record(name, false, fmt("the thread did not finish within %d presents", DC_BUDGET_FRAMES));
            }
            return true;
        }
        return false;
    }
    const auto detail = g_dc.error + fmt("%sEnumDevices calls in %lu ms: no message %d, XUSB arrival %d, disk arrival %d, HID arrival %d, HID removal %d",
        g_dc.error.empty() ? "" : "; ", DC_LIST_BOUND_MS, g_dc.idle, g_dc.xusb, g_dc.disk, g_dc.hid_arrival, g_dc.hid_removal);
    g_regression.record(DC_HID, g_dc.error.empty() && g_dc.idle == 0 && g_dc.hid_arrival > 0 && g_dc.hid_removal > 0, detail);
    g_regression.record(DC_OTHER, g_dc.error.empty() && g_dc.idle == 0 && g_dc.disk == 0, detail);
    return true;
}

// ----------------------------------------------------------------------------------------------------------------
// Callbacks and the test schedule
// ----------------------------------------------------------------------------------------------------------------
enum class Stage { WaitGame, Runtime, WaitLua, LuaCreated, Present, Finish, TwoStates, ForeignSwapchain, SwapchainCycle, SwapchainResetCycle,
    WindowFilterLate, WindowFilterNoMessages, PresentCycle, DeviceChange, Done };
std::atomic<Stage> g_stage{Stage::WaitGame};
std::atomic<int> g_stage_frame{0};
std::atomic<bool> g_runtime_requested{false};
std::atomic<bool> g_hooks_tested{false};

// ----------------------------------------------------------------------------------------------------------------
// rftest_peek(address [, size = 8]) for the Lua regression suite: the size (1, 2, 4 or 8) bytes at address as an
// unsigned integer, or nil when any of them isn't committed, readable memory. The Lua test reads engine headers at
// addresses it derives from an object's own header, so a game whose layout differs gets nil rather than a crash.
// ----------------------------------------------------------------------------------------------------------------
bool is_readable(uintptr_t addr, size_t size) {
    constexpr DWORD readable = PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READ |
        PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
    const auto end = addr + size;
    if (addr == 0 || end < addr) {
        return false;
    }
    for (auto p = addr; p < end;) {
        MEMORY_BASIC_INFORMATION mbi{};
        if (VirtualQuery((LPCVOID)p, &mbi, sizeof(mbi)) == 0 || mbi.State != MEM_COMMIT ||
            (mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS)) != 0 || (mbi.Protect & readable) == 0) {
            return false;
        }
        p = (uintptr_t)mbi.BaseAddress + mbi.RegionSize;
    }
    return true;
}

// Memory can still be released between the check and the copy; the SEH guard covers that.
bool copy_guarded(uintptr_t addr, void* out, size_t size) {
    __try {
        memcpy(out, (const void*)addr, size);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

int rftest_peek(lua_State* L) {
    const auto addr = (uintptr_t)luaL_checkinteger(L, 1);
    const auto size = luaL_optinteger(L, 2, 8);
    luaL_argcheck(L, size == 1 || size == 2 || size == 4 || size == 8, 2, "size must be 1, 2, 4 or 8");
    uint64_t value{};
    if (is_readable(addr, (size_t)size) && copy_guarded(addr, &value, (size_t)size)) {
        lua_pushinteger(L, (lua_Integer)value);
    } else {
        lua_pushnil(L);
    }
    return 1;
}

// rftest_poke(address, value [, size = 8]) for the Lua regression suite: writes the low size (1, 2, 4 or 8) bytes of
// value at address and returns true, or returns false and writes nothing when any of them isn't committed, writable
// memory. The Lua test writes a hooked method's result into the return buffer the hook was given.
bool is_writable(uintptr_t addr, size_t size) {
    constexpr DWORD writable = PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
    const auto end = addr + size;
    if (addr == 0 || end < addr) {
        return false;
    }
    for (auto p = addr; p < end;) {
        MEMORY_BASIC_INFORMATION mbi{};
        if (VirtualQuery((LPCVOID)p, &mbi, sizeof(mbi)) == 0 || mbi.State != MEM_COMMIT ||
            (mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS)) != 0 || (mbi.Protect & writable) == 0) {
            return false;
        }
        p = (uintptr_t)mbi.BaseAddress + mbi.RegionSize;
    }
    return true;
}

bool write_guarded(uintptr_t addr, const void* in, size_t size) {
    __try {
        memcpy((void*)addr, in, size);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

int rftest_poke(lua_State* L) {
    const auto addr = (uintptr_t)luaL_checkinteger(L, 1);
    const auto value = (uint64_t)luaL_checkinteger(L, 2);
    const auto size = luaL_optinteger(L, 3, 8);
    luaL_argcheck(L, size == 1 || size == 2 || size == 4 || size == 8, 3, "size must be 1, 2, 4 or 8");
    lua_pushboolean(L, is_writable(addr, (size_t)size) && write_guarded(addr, &value, (size_t)size));
    return 1;
}

// ----------------------------------------------------------------------------------------------------------------
// rftest_fault_in_engine_call(delegate_address) for the Lua regression test of a call that faults inside an engine
// frame: points method 0 of a one-method delegate, which REFramework filled for a Lua callback, at engine_call_fault.
// Returns true, or false and the reason when the delegate doesn't look as expected (one method, its function inside
// REFramework's module). rftest_engine_call_faults() returns how often engine_call_fault faulted.
// ----------------------------------------------------------------------------------------------------------------
std::atomic<int> g_engine_call_faults{0};

// Stands in for managed code the engine runs from native code. The engine's transition (RE4 0xDEBAC0; the same
// fields in every supported game) raises the thread context's reference count (+0x78) and local frame depth (+0x7C)
// by one before the managed code runs, calling BeginGlobalFrame first when the count was 0. It is only used with a
// frame open (count >= 1), so no BeginGlobalFrame; with none it returns without faulting. Then it faults, as managed
// code reading through null does: the transition's leave half never runs, and REFramework's invoke finds the counts
// one higher.
void engine_call_fault(void* ctx, void*) {
    auto& reference_count = *(volatile int32_t*)((uint8_t*)ctx + 0x78);
    if (reference_count < 1) {
        return;
    }
    ++reference_count;
    ++*(volatile int32_t*)((uint8_t*)ctx + 0x7C);
    ++g_engine_call_faults;
    *(volatile int32_t*)nullptr = 0;
}

// Points method 0 of the one-method delegate at addr at target. Pushes true, or false and the reason when the delegate
// doesn't look as expected (one method, its function inside REFramework's module).
int point_delegate_at(lua_State* L, uintptr_t addr, uintptr_t target) {
    // sdk::Delegate (shared/sdk/REDelegate.hpp): the object header (0x10), uint32 num_methods, then the methods
    // { object, func, method }.
    const auto num_methods = addr + 0x10, func = addr + 0x20;
    uint32_t count{};
    uintptr_t fn{};
    if (!is_readable(addr, 0x30) || !copy_guarded(num_methods, &count, sizeof(count)) || !copy_guarded(func, &fn, sizeof(fn))) {
        lua_pushboolean(L, false);
        lua_pushstring(L, "delegate not readable");
        return 2;
    }
    HMODULE fn_module{}, reframework{};
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCWSTR)fn, &fn_module);
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
        (LPCWSTR)g_param->functions->log_info, &reframework);
    if (count != 1 || fn_module == nullptr || fn_module != reframework) {
        lua_pushboolean(L, false);
        lua_pushstring(L, fmt("num_methods %u, method 0's function %p in module %p (REFramework %p)", count, (void*)fn,
            (void*)fn_module, (void*)reframework).c_str());
        return 2;
    }
    lua_pushboolean(L, write_guarded(func, &target, sizeof(target)));
    lua_pushstring(L, "method 0's function not writable");
    return 2;
}

int rftest_fault_in_engine_call(lua_State* L) {
    return point_delegate_at(L, (uintptr_t)luaL_checkinteger(L, 1), (uintptr_t)&engine_call_fault);
}

int rftest_engine_call_faults(lua_State* L) {
    lua_pushinteger(L, g_engine_call_faults.load());
    return 1;
}

// ----------------------------------------------------------------------------------------------------------------
// rftest_fault_at(delegate_address, index) for the Lua regression tests of the access violation dump in a call
// (VMContext::ScopedTranslator::translator): points method 0 of a one-method delegate, which REFramework filled for a
// Lua callback, at fault stub index (0 to FAULT_STUBS - 1). Returns true and the stub's address, or false and the
// reason. Each stub is `mov eax, [0]; ret` in an executable page of the plugin's own, so the access violation's RIP is
// the stub's address and nothing else in the process faults there. The stubs have no unwind data: they fault on their
// first instruction, before touching the stack, which unwinds as a leaf function's. They touch no engine state.
// rftest_log_lines(needle) returns how many lines of REFramework's log contain needle, or -1 when it can't be read.
// ----------------------------------------------------------------------------------------------------------------
constexpr size_t FAULT_STUBS = 16, FAULT_STUB_SIZE = 16;

uint8_t* fault_stubs() {
    static uint8_t* const stubs = []() -> uint8_t* {
        constexpr size_t size = FAULT_STUBS * FAULT_STUB_SIZE;
        const auto page = (uint8_t*)VirtualAlloc(nullptr, size, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        if (page == nullptr) {
            return nullptr;
        }
        constexpr uint8_t stub[] = { 0x8B, 0x04, 0x25, 0x00, 0x00, 0x00, 0x00, 0xC3 }; // mov eax, [0]; ret
        for (size_t i = 0; i < FAULT_STUBS; ++i) {
            memcpy(page + i * FAULT_STUB_SIZE, stub, sizeof(stub));
        }
        DWORD old{};
        if (!VirtualProtect(page, size, PAGE_EXECUTE_READ, &old)) {
            VirtualFree(page, 0, MEM_RELEASE);
            return nullptr;
        }
        FlushInstructionCache(GetCurrentProcess(), page, size);
        return page;
    }();
    return stubs;
}

int rftest_fault_at(lua_State* L) {
    const auto addr = (uintptr_t)luaL_checkinteger(L, 1);
    const auto index = luaL_checkinteger(L, 2);
    luaL_argcheck(L, index >= 0 && index < (lua_Integer)FAULT_STUBS, 2, "no such fault stub");
    const auto stubs = fault_stubs();
    if (stubs == nullptr) {
        lua_pushboolean(L, false);
        lua_pushstring(L, fmt("no executable page for the fault stubs (error %lu)", GetLastError()).c_str());
        return 2;
    }
    const auto target = (uintptr_t)(stubs + index * FAULT_STUB_SIZE);
    point_delegate_at(L, addr, target);
    if (lua_toboolean(L, -2)) {
        lua_pop(L, 1);
        lua_pushinteger(L, (lua_Integer)target);
    }
    return 2;
}

int count_log_lines(const std::string& needle, std::filesystem::path& path);

int rftest_log_lines(lua_State* L) {
    std::filesystem::path path{};
    lua_pushinteger(L, count_log_lines(luaL_checkstring(L, 1), path));
    return 1;
}

// rftest_log_find(needle): the lines of REFramework's log that contain needle, in order, as a table (nil when the log
// can't be read).
std::vector<std::string> find_log_lines(const std::string& needle, bool& found);

int rftest_log_find(lua_State* L) {
    bool found{};
    const auto lines = find_log_lines(luaL_checkstring(L, 1), found);
    if (!found) {
        lua_pushnil(L);
        return 1;
    }
    lua_createtable(L, (int)lines.size(), 0);
    for (size_t i = 0; i < lines.size(); ++i) {
        lua_pushstring(L, lines[i].c_str());
        lua_rawseti(L, -2, (lua_Integer)(i + 1));
    }
    return 1;
}

// ----------------------------------------------------------------------------------------------------------------
// Fault code with and without unwind data, for the Lua regression tests of the caller in the key of the access
// violation dump history (VMContext::ScopedTranslator::translator keys it on the faulting RIP and the return address
// one RtlVirtualUnwind step up). One executable page of the plugin's own, FAULT_CODE_SLOTS slots of each kind:
//   - a stub, `mov eax, [0]; ret`, with unwind data registered (RtlAddFunctionTable) as a leaf function, as compiled
//     code has; or the same stub without unwind data, as code generated at run time often has (rftest_fault_at's);
//   - next to each stub a caller of its own, `sub rsp, 28h; call <stub>; add rsp, 28h; ret`, always with unwind data
//     (the C++ exception the translator throws unwinds through it).
// rftest_fault_code(delegate_address, slot, with_unwind_data, from_caller) points method 0 of a one-method delegate at
// the stub, or at its caller. Returns true and the faulting instruction's address (the stub's in both cases), or false
// and the reason.
// ----------------------------------------------------------------------------------------------------------------
enum class FaultUnwind { WithUnwindData, WithoutUnwindData };
constexpr size_t FAULT_CODE_SLOTS = 4, FAULT_CODE_SLOT_SIZE = 0x40, FAULT_CODE_CALLER = 0x10;
constexpr size_t FAULT_CODE_LEAF_INFO = 0x200, FAULT_CODE_CALLER_INFO = 0x208, FAULT_CODE_TABLE = 0x220;
constexpr DWORD FAULT_CODE_STUB_SIZE = 8, FAULT_CODE_CALLER_SIZE = 14;

size_t fault_code_slot(FaultUnwind unwind, size_t slot) {
    return (unwind == FaultUnwind::WithUnwindData ? 0 : FAULT_CODE_SLOTS * FAULT_CODE_SLOT_SIZE) + slot * FAULT_CODE_SLOT_SIZE;
}

uint8_t* fault_code() {
    static uint8_t* const page = []() -> uint8_t* {
        constexpr size_t size = 0x1000;
        const auto p = (uint8_t*)VirtualAlloc(nullptr, size, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        if (p == nullptr) {
            return nullptr;
        }
        constexpr uint8_t stub[] = { 0x8B, 0x04, 0x25, 0x00, 0x00, 0x00, 0x00, 0xC3 }; // mov eax, [0]; ret
        std::vector<RUNTIME_FUNCTION> table{};
        for (const auto unwind : { FaultUnwind::WithUnwindData, FaultUnwind::WithoutUnwindData }) {
            for (size_t slot = 0; slot < FAULT_CODE_SLOTS; ++slot) {
                const auto at = fault_code_slot(unwind, slot), caller = at + FAULT_CODE_CALLER;
                memcpy(p + at, stub, sizeof(stub));
                // sub rsp, 28h; call rel32 <stub>; add rsp, 28h; ret
                const auto rel = (int32_t)((int64_t)at - (int64_t)(caller + 9));
                uint8_t code[FAULT_CODE_CALLER_SIZE] = { 0x48, 0x83, 0xEC, 0x28, 0xE8, 0, 0, 0, 0, 0x48, 0x83, 0xC4, 0x28, 0xC3 };
                memcpy(code + 5, &rel, sizeof(rel));
                memcpy(p + caller, code, sizeof(code));
                if (unwind == FaultUnwind::WithUnwindData) {
                    table.push_back({ (DWORD)at, (DWORD)at + FAULT_CODE_STUB_SIZE, (DWORD)FAULT_CODE_LEAF_INFO });
                }
                table.push_back({ (DWORD)caller, (DWORD)caller + FAULT_CODE_CALLER_SIZE, (DWORD)FAULT_CODE_CALLER_INFO });
            }
        }
        // UNWIND_INFO, version 1: the leaf has no prolog; the caller's 4-byte prolog is UWOP_ALLOC_SMALL (2) of 0x28
        // bytes (op info 0x28 / 8 - 1 = 4) ending at offset 4.
        constexpr uint8_t leaf_info[] = { 0x01, 0x00, 0x00, 0x00 };
        constexpr uint8_t caller_info[] = { 0x01, 0x04, 0x01, 0x00, 0x04, 0x42, 0x00, 0x00 };
        memcpy(p + FAULT_CODE_LEAF_INFO, leaf_info, sizeof(leaf_info));
        memcpy(p + FAULT_CODE_CALLER_INFO, caller_info, sizeof(caller_info));
        const auto entries = (RUNTIME_FUNCTION*)(p + FAULT_CODE_TABLE);
        memcpy(entries, table.data(), table.size() * sizeof(RUNTIME_FUNCTION));
        DWORD old{};
        if (!VirtualProtect(p, size, PAGE_EXECUTE_READ, &old) || !RtlAddFunctionTable(entries, (DWORD)table.size(), (DWORD64)p)) {
            VirtualFree(p, 0, MEM_RELEASE);
            return nullptr;
        }
        FlushInstructionCache(GetCurrentProcess(), p, size);
        return p;
    }();
    return page;
}

int rftest_fault_code(lua_State* L) {
    const auto addr = (uintptr_t)luaL_checkinteger(L, 1);
    const auto slot = luaL_checkinteger(L, 2);
    luaL_argcheck(L, slot >= 0 && slot < (lua_Integer)FAULT_CODE_SLOTS, 2, "no such fault code slot");
    const auto unwind = lua_toboolean(L, 3) ? FaultUnwind::WithUnwindData : FaultUnwind::WithoutUnwindData;
    const auto from_caller = lua_toboolean(L, 4) != 0;
    const auto page = fault_code();
    if (page == nullptr) {
        lua_pushboolean(L, false);
        lua_pushstring(L, fmt("no executable page with unwind data for the fault code (error %lu)", GetLastError()).c_str());
        return 2;
    }
    const auto stub = (uintptr_t)(page + fault_code_slot(unwind, (size_t)slot));
    point_delegate_at(L, addr, from_caller ? stub + FAULT_CODE_CALLER : stub);
    if (lua_toboolean(L, -2)) {
        lua_pop(L, 1);
        lua_pushinteger(L, (lua_Integer)stub);
    }
    return 2;
}

// ----------------------------------------------------------------------------------------------------------------
// The dump history across a script reset (PR #1921's second version: ScriptRunner::reset_scripts() clears it). The
// only reset that happens without the user is the first one, which creates the Lua state; the plugin initializes
// before it. So the plugin faults twice before it (one dump, one suppressed repeat), and once more after it, from the
// same call path: that fault is dumped again. The faults: System.String.get_Length invoked through the plugin API on a
// `this` in a region the plugin reserves and never makes accessible, so the method faults at its first read of the
// object and writes nothing. The faulting RIP is the one in the first fault's dump: the last "RIP: " dump line after
// the plugin's "starting" line. (Not a vectored exception handler: REFramework's AddVectoredExceptionHandler hook
// refuses the first one from an unknown module in the games with an integrity check, MH Wilds among them.) The log is
// checked for the first reset's line before the first faults, so a plugin that initialized after it fails the test
// instead of passing it vacuously. on_pre_update
// runs the fault after the reset once on_lua_state_created has fired (reset_scripts clears the history before it
// creates the state); on_present records the result.
// ----------------------------------------------------------------------------------------------------------------
const char* const AV_RESET = "an access violation dumped before a script reset is dumped again when it recurs after the reset";
constexpr size_t BAD_THIS_SIZE = 0x10000;
uintptr_t g_bad_this{}; // the game thread's only (plugin initialization, then on_pre_update)

template <typename Fn>
bool for_each_log_line(std::filesystem::path& path, Fn&& fn);

// The RIP of the last register dump (VMContext's "RIP: <hex>" line) after the last line containing marker, or 0.
uintptr_t last_dump_rip_after(const std::string& marker) {
    uintptr_t rip{};
    std::filesystem::path path{};
    for_each_log_line(path, [&](const std::string& line) {
        if (line.find(marker) != std::string::npos) {
            rip = 0;
        } else if (const auto at = line.find("] [error] RIP: "); at != std::string::npos) {
            rip = (uintptr_t)strtoull(line.c_str() + at + 15, nullptr, 16);
        }
    });
    return rip;
}

// Invokes System.String.get_Length on the reserved region count times; returns how many calls returned
// REFRAMEWORK_ERROR_EXCEPTION, or -1 when the region or the method is missing.
int invoke_bad_this(int count) {
    if (g_bad_this == 0) {
        g_bad_this = (uintptr_t)VirtualAlloc(nullptr, BAD_THIS_SIZE, MEM_RESERVE, PAGE_NOACCESS);
        if (g_bad_this == 0) {
            return -1;
        }
    }
    const auto get_length = API::get()->tdb()->find_method("System.String", "get_Length");
    if (get_length == nullptr) {
        return -1;
    }
    int raised{};
    for (int i = 0; i < count; ++i) {
        reframework::InvokeRet out{};
        raised += g_param->sdk->method->invoke((REFrameworkMethodHandle)get_length, (void*)(g_bad_this + 0x100), nullptr, 0,
            &out, sizeof(out)) == REFRAMEWORK_ERROR_EXCEPTION;
    }
    return raised;
}

struct AvResetBefore {
    int reset_lines{-1}; // log lines of the first reset before the faults (want 0)
    int raised{};
    uintptr_t rip{};
    int dumps{};
    int repeats{};
};
AvResetBefore g_avr_before{};
std::atomic<bool> g_avr_before_done{false};
std::atomic<bool> g_avr_done{false};
bool g_avr_recorded{false}; // on_present's
Result g_avr_result{};

std::string rip_dump_needle(uintptr_t rip) { return fmt("RIP: %llx", (unsigned long long)rip); }
std::string rip_repeat_needle(uintptr_t rip) { return fmt("Access violation at RIP %llx (", (unsigned long long)rip); }

// At plugin initialization, before the first script reset.
void av_reset_before() {
    std::filesystem::path log{};
    auto& b = g_avr_before;
    b.reset_lines = count_log_lines("[ScriptRunner] Initializing Lua state for the first time", log);
    b.raised = invoke_bad_this(1);
    b.rip = last_dump_rip_after("[rftest] plugin: starting");
    b.raised += invoke_bad_this(1);
    if (b.rip != 0) {
        b.dumps = count_log_lines(rip_dump_needle(b.rip), log);
        b.repeats = count_log_lines(rip_repeat_needle(b.rip), log);
    }
    g_avr_before_done = true;
}

// In on_pre_update, once the first reset has created the Lua state.
void av_reset_after() {
    const auto& b = g_avr_before;
    std::filesystem::path log{};
    const auto raised = invoke_bad_this(1);
    const auto dumps = b.rip != 0 ? count_log_lines(rip_dump_needle(b.rip), log) - b.dumps : -1;
    const auto repeats = b.rip != 0 ? count_log_lines(rip_repeat_needle(b.rip), log) - b.repeats : -1;
    const auto ok = b.reset_lines == 0 && b.raised == 2 && b.rip != 0 && b.dumps == 1 && b.repeats == 1 && raised == 1 && dumps == 1 &&
        repeats == 0;
    g_avr_result = Result{AV_RESET, ok ? "PASS" : "FAIL", fmt("before the first reset (its log lines then: %d, want 0): %d of 2 calls raised, "
        "RIP %llx (from the first call's dump), %d dump(s) (want 1), %d repeat line(s) (want 1); after it: %d of 1 call raised, "
        "%d dump(s) at that RIP (want 1), %d repeat line(s) (want 0)", b.reset_lines, b.raised, (unsigned long long)b.rip, b.dumps,
        b.repeats, raised, dumps, repeats)};
    g_avr_done = true;
}

// rftest_post_key(virtual_key, down) for the Lua regression suite's FreeCam tests: posts WM_KEYDOWN (down true) or
// WM_KEYUP for the key to the game's window (the OutputWindow of the renderer data's swap chain), where REFramework's
// window hook (REFramework::on_message) records it in the keyboard state mods read, as it does a real key press.
// Returns true, or false and the reason.
int rftest_post_key(lua_State* L) {
    const auto vk = (WPARAM)luaL_checkinteger(L, 1);
    const auto down = lua_toboolean(L, 2) != 0;
    DXGI_SWAP_CHAIN_DESC desc{};
    const auto swapchain = (IDXGISwapChain*)g_param->renderer_data->swapchain;
    if (swapchain == nullptr || FAILED(swapchain->GetDesc(&desc)) || desc.OutputWindow == nullptr) {
        lua_pushboolean(L, false);
        lua_pushstring(L, "no game window (renderer data's swap chain)");
        return 2;
    }
    const auto scan = (LPARAM)MapVirtualKeyW((UINT)vk, MAPVK_VK_TO_VSC) << 16;
    const auto posted = PostMessageW(desc.OutputWindow, down ? WM_KEYDOWN : WM_KEYUP, vk, down ? (scan | 1) : (scan | 1 | (3LL << 30)));
    lua_pushboolean(L, posted != FALSE);
    lua_pushstring(L, posted != FALSE ? "posted" : fmt("PostMessageW failed, error %lu", GetLastError()).c_str());
    return 2;
}

void on_lua_state_created(lua_State* L) {
    ++g_lua_created;
    // This runs the plugin's own copy of Lua (build.bat compiles dependencies/lua/src) on REFramework's state, and an
    // error in rftest_peek long-jumps from it into REFramework's. Both must be the same Lua release and build options:
    // build the plugin from a checkout whose dependencies/lua matches the REFramework build under test
    // (`git diff <build commit> -- dependencies/lua` empty; LUA_VERSION_RELEASE in dependencies/lua/src/lua.h). Nothing
    // checks this at run time.
    lua_register(L, "rftest_peek", rftest_peek);
    lua_register(L, "rftest_poke", rftest_poke);
    lua_register(L, "rftest_fault_in_engine_call", rftest_fault_in_engine_call);
    lua_register(L, "rftest_engine_call_faults", rftest_engine_call_faults);
    lua_register(L, "rftest_fault_at", rftest_fault_at);
    lua_register(L, "rftest_log_lines", rftest_log_lines);
    lua_register(L, "rftest_log_find", rftest_log_find);
    lua_register(L, "rftest_fault_code", rftest_fault_code);
    lua_register(L, "rftest_post_key", rftest_post_key);
    lua_register(L, "rftest_two_states_request", l_ts_request);
    lua_register(L, "rftest_two_states_begin", l_ts_begin);
    lua_register(L, "rftest_two_states_main", l_ts_main);
}
void on_imgui_frame(REFImGuiFrameCbData*) { ++g_imgui_frames; }

// The engine frame state a plugin callback runs in (#1910): the lowest reference count of the calling thread's
// context (+0x78) and the lowest VM global frame count ([context+0x58]+0x458) seen in the callback, over the run.
// Application entries and GUI element drawing run outside the engine's update scopes (both 0 in RE2, RE4 and RE9 on
// master); the #1910 stress (100 engine store/release pairs a frame) from a plugin's application-entry callbacks
// crashed RE4 on master within 18 s. REFramework opens an engine frame around these dispatches; inside one both
// counts are at least 1. The Lua twins of these tests check the engine's deferred release itself.
struct FrameState {
    std::atomic<int> samples{0};
    std::atomic<int> min_reference_count{INT32_MAX};
    std::atomic<int> min_vm_count{INT32_MAX};

    void sample() {
        auto* ctx = (uint8_t*)g_param->sdk->functions->get_vm_context();
        if (ctx == nullptr) {
            return;
        }
        int32_t rc{}, count{};
        uintptr_t vm{};
        if (!copy_guarded((uintptr_t)ctx + 0x78, &rc, sizeof(rc)) || !copy_guarded((uintptr_t)ctx + 0x58, &vm, sizeof(vm)) ||
            !is_readable(vm + 0x458, sizeof(count)) || !copy_guarded(vm + 0x458, &count, sizeof(count))) {
            return;
        }
        ++samples;
        for (auto [slot, v] : {std::pair{&min_reference_count, rc}, std::pair{&min_vm_count, count}}) {
            auto cur = slot->load();
            while (v < cur && !slot->compare_exchange_weak(cur, v)) {}
        }
    }

    void record(const char* name) {
        const auto n = samples.load();
        g_regression.record(name, n > 0 && min_reference_count >= 1 && min_vm_count >= 1,
            n > 0 ? fmt("%d calls: lowest thread reference count %d, lowest VM global frame count %d", n,
                min_reference_count.load(), min_vm_count.load()) : std::string{"the callback never ran"});
    }
};
FrameState g_pre_update_frame{}, g_post_update_frame{}, g_gui_draw_frame{}, g_message_frame{};

// ----------------------------------------------------------------------------------------------------------------
// begin_managed_frame / end_managed_frame (1.17) on a plugin-owned thread (#1910). A thread the game doesn't run holds
// no engine frame: when no other thread holds one either (the VM's global frame count is 0), the engine destroys an
// object at its last release at once, while the thread may still allocate from the object's page. The #1910 stress
// from a plugin's own thread crashed RE4 on master within 17 s, and still did at 38 s with REFramework's callbacks
// in a frame. The thread here, started once the game runs, checks the API, then makes the Lua suite's engine
// store/release pair (System.Array.SetValue of a new array into a kept array, then SetValue(null) at that index) on
// itself: outside a frame (the control: all a plugin thread could do before 1.17) and inside begin/end_managed_frame.
// As in the Lua suite, a second array in the same page is kept with add_ref, so an immediate release frees nothing
// else; after the tracked pair the same store/release on a third array there makes two deferred releases (the engine
// carries them out only from two on). on_present records the results once the thread is done, MANAGED_FRAME_BOUND
// frames at most.
// ----------------------------------------------------------------------------------------------------------------
// The thread context's reference count and local frame depth, its VM, and the VM's global frame count: the fields
// FrameState reads, the same in every supported game.
constexpr uintptr_t CONTEXT_REFERENCE_COUNT = 0x78, CONTEXT_LOCAL_FRAME_DEPTH = 0x7C, CONTEXT_VM = 0x58, VM_GLOBAL_FRAME_COUNT = 0x458;
// An object's reference count (int32) and its slot k in its page (byte; the page starts at object - 16k), as in the
// Lua suite's engine page tests.
constexpr uintptr_t OBJECT_REFERENCE_COUNT = 0x8, OBJECT_SLOT = 0xE, PAGE_SLOT_SIZE = 16;
constexpr int MANAGED_FRAME_BOUND = 1800;
constexpr DWORD RELEASE_BOUND_MS = 10000;

const char* const MF_EXISTS = "VMContext begin_managed_frame / end_managed_frame exist (1.17)";
const char* const MF_NESTING = "begin_managed_frame / end_managed_frame on a plugin-owned thread: balanced and nesting-safe";
const char* const MF_OTHER_CONTEXT = "begin_managed_frame / end_managed_frame refuse another thread's context";
const char* const MF_SCOPE = "API.hpp ManagedFrame opens a frame for its scope";
const char* const MF_DEFERRED = "an object the engine releases on a plugin-owned thread inside begin/end_managed_frame stays alive until the frame's end";
const char* const MF_CONTROL = "an object the engine releases on a plugin-owned thread outside a managed frame is destroyed at once when no thread holds a frame (control)";
const char* const MF_LOCALS = "an object a plugin-owned thread creates inside begin/end_managed_frame that nothing holds is collected at the frame's end";
const char* const MF_EXCEPTION = "a managed exception left pending on a plugin-owned thread inside begin/end_managed_frame is handled at the frame's end";
// REFramework initializes the plugins in its first BeginRendering dispatch after start-up, inside the engine frame it
// opens there (#1910). That first open runs the frame's live validation; when another thread moved the VM's global
// frame count during its enter/leave pair, the whole dispatch ran without a frame (reframework#106), and with it
// reframework_plugin_initialize. Read there: the thread's reference count and the VM's count, both at least 1 inside
// a frame.
const char* const PI_FRAME = "reframework_plugin_initialize runs inside an engine frame";

// The thread context's pending managed exception: the object at +0x50 (ReClass UnkThreadContextObject), its pointer at
// +0x18, as VMContext::has_exception reads it.
constexpr uintptr_t CONTEXT_EXCEPTION_OBJECT = 0x50, EXCEPTION_OBJECT_PENDING = 0x18;

std::atomic<bool> g_mf_started{false}, g_mf_done{false};
// The pending-exception test runs on the same thread once MF_EXCEPTION's pending FAIL is written (it could crash the
// game where the scope calls a wrong UnhandledException); on_present records its result when g_mf_exception_done is set.
std::atomic<bool> g_mf_exception_go{false}, g_mf_exception_done{false}, g_mf_exception_recorded{false};
Result g_mf_exception_result{};
std::atomic<REFrameworkVMContextHandle> g_game_context{}; // the game thread's, from on_pre_update
std::vector<std::pair<Suite*, Result>> g_mf_results{}; // the thread's; read once g_mf_done is set

void mf_record(Suite& suite, const char* name, bool ok, const std::string& detail) {
    g_mf_results.push_back({&suite, Result{name, ok ? "PASS" : "FAIL", detail}});
}

void mf_skip(Suite& suite, const char* name, const std::string& why) {
    g_mf_results.push_back({&suite, Result{name, "SKIP", why}});
}

struct FrameCounters {
    int32_t reference_count{}, depth{}, vm_count{};
    bool read{};

    bool same_thread_state(const FrameCounters& o) const {
        return read && o.read && reference_count == o.reference_count && depth == o.depth;
    }

    std::string str() const {
        return read ? fmt("rc %d depth %d VM %d", reference_count, depth, vm_count) : std::string{"unreadable"};
    }
};

// The VM's page is checked once: in the game's teardown (the MF_SHUTDOWN callback in TerminateScene) a call of this
// function took ~2 ms in RE4 with the VirtualQuery in is_readable, and microseconds without it.
std::atomic<uintptr_t> g_readable_vm{};

FrameCounters read_frame_counters(REFrameworkVMContextHandle ctx) {
    FrameCounters c{};
    uintptr_t vm{};
    const auto p = (uintptr_t)ctx;
    c.read = copy_guarded(p + CONTEXT_REFERENCE_COUNT, &c.reference_count, sizeof(int32_t)) &&
        copy_guarded(p + CONTEXT_LOCAL_FRAME_DEPTH, &c.depth, sizeof(int32_t)) && copy_guarded(p + CONTEXT_VM, &vm, sizeof(vm)) &&
        (vm == g_readable_vm.load() || is_readable(vm + VM_GLOBAL_FRAME_COUNT, sizeof(int32_t))) &&
        copy_guarded(vm + VM_GLOBAL_FRAME_COUNT, &c.vm_count, sizeof(int32_t));
    if (c.read) {
        g_readable_vm = vm;
    }
    return c;
}

int32_t count_at(uintptr_t addr) {
    int32_t v{INT32_MIN};
    copy_guarded(addr + OBJECT_REFERENCE_COUNT, &v, sizeof(v));
    return v;
}

uint8_t slot_at(uintptr_t addr) {
    uint8_t k{};
    copy_guarded(addr + OBJECT_SLOT, &k, sizeof(k));
    return k;
}

uintptr_t page_at(uintptr_t addr) {
    const auto k = slot_at(addr);
    return k == 0 ? 0 : addr - PAGE_SLOT_SIZE * k;
}

// The engine store/release pair on new System.Object[4] arrays in one engine page: a (tracked), keep (held with
// add_ref, so the page outlives an immediate release) and second (the second release).
struct EnginePair {
    API::ManagedObject* a{};
    API::ManagedObject* keep{};
    API::ManagedObject* second{};
    uintptr_t page{};
    int32_t stored{}, before{}, count{}, after{};
    FrameCounters at_release{}, after_release{};
};

// New arrays until one is the first object (k = 4) of a page that is still local (count < 0, and k = 0 for the page
// itself) and the next one lands in the same page, as new_page_pair in the Lua suite; then keep is held and the layout
// checked. Returns the reason when that fails (a SKIP: the game's pages can't be recognized).
std::string new_engine_pair(API::TypeDefinition* object_t, EnginePair& p) {
    API::ManagedObject* first{};
    uintptr_t first_page{};

    for (int i = 0; i < 400 && p.a == nullptr; ++i) {
        const auto arr = API::get()->create_managed_array(object_t, 4);
        if (arr == nullptr) {
            return "create_managed_array(System.Object, 4) returned null";
        }
        const auto page = page_at((uintptr_t)arr);
        if (first != nullptr && page == first_page) {
            p.a = first;
            p.keep = arr;
            p.page = page;
            break;
        }
        first = nullptr;
        if (slot_at((uintptr_t)arr) == 4 && page != 0 && count_at(page) < 0 && slot_at(page) == 0) {
            first = arr;
            first_page = page;
        }
    }

    if (p.a == nullptr) {
        return "no new System.Object[4] array started a local engine page in 400 allocations";
    }

    p.second = API::get()->create_managed_array(object_t, 4);
    p.keep->add_ref();

    if (count_at(p.page) != 1 || count_at((uintptr_t)p.keep) != 1 || p.second == nullptr || page_at((uintptr_t)p.second) != p.page) {
        return fmt("engine page layout not recognized: page count %d, kept array count %d, next array in the page %d",
            count_at(p.page), count_at((uintptr_t)p.keep), p.second != nullptr && page_at((uintptr_t)p.second) == p.page);
    }

    return {};
}

// SetValue(a, 0), then before_release(), then SetValue(null, 0) with the counts around it, then the second pair.
template <typename F>
std::string engine_store_release(API::Method* set_value, API::ManagedObject* holder, REFrameworkVMContextHandle ctx, EnginePair& p,
    F before_release) {
    const auto set = [&](API::ManagedObject* value, uintptr_t index) {
        return !set_value->invoke(holder, std::vector<void*>{value, (void*)index}).exception_thrown;
    };
    if (!set(p.a, 0)) {
        return "SetValue(array, 0) threw";
    }
    p.stored = count_at((uintptr_t)p.a);
    p.before = count_at(p.page);
    before_release();
    p.at_release = read_frame_counters(ctx);
    if (!set(nullptr, 0)) {
        return "SetValue(null, 0) threw";
    }
    p.after_release = read_frame_counters(ctx);
    p.count = count_at((uintptr_t)p.a);
    p.after = count_at(p.page);
    if (!set(p.second, 1) || !set(nullptr, 1)) {
        return "the second array's SetValue pair threw";
    }
    return {};
}

DWORD WINAPI managed_frame_thread(LPVOID) {
    const auto vmc = g_param->sdk->vm_context;
    const auto& api = API::get();
    const auto ctx = (REFrameworkVMContextHandle)api->get_vm_context();
    const bool exists = g_param->version->minor >= 17 && vmc->begin_managed_frame != nullptr && vmc->end_managed_frame != nullptr;
    mf_record(g_api, MF_EXISTS, exists, fmt("REFramework plugin API %d.%d", g_param->version->major, g_param->version->minor));

    if (!exists || ctx == nullptr) {
        const auto why = ctx == nullptr ? "get_vm_context() returned null on a plugin-owned thread" : "the functions are missing";
        for (const auto name : {MF_NESTING, MF_OTHER_CONTEXT, MF_SCOPE}) mf_record(g_api, name, false, why);
        for (const auto name : {MF_DEFERRED, MF_CONTROL, MF_LOCALS}) mf_record(g_regression, name, false, why);
        g_mf_exception_result = Result{MF_EXCEPTION, "FAIL", why};
        g_mf_exception_done = true;
        g_mf_done = true;
        return 0;
    }

    const auto tdb = api->tdb();
    const auto object_t = tdb->find_type("System.Object");
    const auto array_t = tdb->find_type("System.Array");
    const auto set_value = array_t != nullptr ? array_t->find_method("SetValue(System.Object, System.Int32)") : nullptr;
    const auto holder = api->create_managed_array(object_t, 2);
    std::vector<API::ManagedObject*> held{};
    if (holder != nullptr) {
        holder->add_ref();
        held.push_back(holder);
    }

    // The control, outside any frame: pairs until five were made while no thread held a frame (the VM's global frame
    // count 0 right before and right after the release), at most 40. Before each release the thread waits up to 50 ms
    // for a moment the count is 0.
    if (set_value == nullptr || holder == nullptr) {
        mf_skip(g_regression, MF_CONTROL, "System.Array.SetValue(System.Object, System.Int32) is not in this game");
    } else {
        int decisive{}, immediate{}, tries{};
        std::string layout_why{}, error{}, last{};
        for (; tries < 40 && decisive < 5; ++tries) {
            EnginePair p{};
            layout_why = new_engine_pair(object_t, p);
            if (p.keep != nullptr) held.push_back(p.keep);
            if (!layout_why.empty()) break;
            error = engine_store_release(set_value, holder, ctx, p, [&] {
                const auto until = GetTickCount64() + 50;
                while (read_frame_counters(ctx).vm_count != 0 && GetTickCount64() < until) SwitchToThread();
            });
            if (!error.empty()) break;
            if (p.at_release.vm_count == 0 && p.after_release.vm_count == 0) {
                ++decisive;
                immediate += p.count == 0;
                last = fmt("thread %s at the release; array count right after SetValue(null) %d (0: destroyed at once), page %d -> %d",
                    p.at_release.str().c_str(), p.count, p.before, p.after);
            }
        }
        if (!error.empty()) {
            mf_record(g_regression, MF_CONTROL, false, error);
        } else if (!layout_why.empty() && decisive == 0) {
            mf_skip(g_regression, MF_CONTROL, layout_why);
        } else if (decisive == 0) {
            mf_skip(g_regression, MF_CONTROL, fmt("another thread held an engine frame at each of %d releases", tries));
        } else {
            mf_record(g_regression, MF_CONTROL, immediate > 0, fmt("%d of %d releases made while no thread held a frame destroyed "
                "the array at once (%d tries); last: %s", immediate, decisive, tries, last.c_str()));
        }
    }

    // The API: nesting, balance, an end with no begin left, another thread's context.
    {
        const auto c0 = read_frame_counters(ctx);
        const auto r1 = vmc->begin_managed_frame(ctx);
        const auto c1 = read_frame_counters(ctx);
        const auto r2 = vmc->begin_managed_frame(ctx);
        const auto c2 = read_frame_counters(ctx);
        const auto e2 = vmc->end_managed_frame(ctx);
        const auto c3 = read_frame_counters(ctx);
        const auto e1 = vmc->end_managed_frame(ctx);
        const auto c4 = read_frame_counters(ctx);
        const auto e0 = vmc->end_managed_frame(ctx);
        const auto c5 = read_frame_counters(ctx);
        const bool ok = c0.read && c0.reference_count == 0 && r1 == REFRAMEWORK_ERROR_NONE && r2 == REFRAMEWORK_ERROR_NONE &&
            e2 == REFRAMEWORK_ERROR_NONE && e1 == REFRAMEWORK_ERROR_NONE && e0 == REFRAMEWORK_ERROR_NO_FRAME &&
            c1.read && c1.reference_count == 1 && c1.depth == c0.depth + 1 && c1.vm_count >= 1 &&
            c2.read && c2.reference_count == 2 && c2.depth == c0.depth + 2 &&
            c3.read && c3.reference_count == 1 && c3.depth == c0.depth + 1 &&
            c4.same_thread_state(c0) && c5.same_thread_state(c0);
        mf_record(g_api, MF_NESTING, ok, fmt("results begin %d, begin %d, end %d, end %d, extra end %d; %s -> %s -> %s -> %s -> %s -> %s",
            r1, r2, e2, e1, e0, c0.str().c_str(), c1.str().c_str(), c2.str().c_str(), c3.str().c_str(), c4.str().c_str(), c5.str().c_str()));

        const auto game = g_game_context.load();
        const auto g0 = read_frame_counters(ctx);
        const auto rb = game != nullptr ? vmc->begin_managed_frame(game) : REFRAMEWORK_ERROR_NONE;
        const auto g1 = read_frame_counters(ctx);
        const auto re = game != nullptr ? vmc->end_managed_frame(game) : REFRAMEWORK_ERROR_NONE;
        // A begin with another context counts as none: this thread's own pair still balances.
        const auto rs = vmc->begin_managed_frame(ctx);
        const auto rse = vmc->end_managed_frame(ctx);
        const auto g2 = read_frame_counters(ctx);
        mf_record(g_api, MF_OTHER_CONTEXT, game != nullptr && game != ctx && rb == REFRAMEWORK_ERROR_WRONG_THREAD &&
            re == REFRAMEWORK_ERROR_WRONG_THREAD && rs == REFRAMEWORK_ERROR_NONE && rse == REFRAMEWORK_ERROR_NONE &&
            g1.same_thread_state(g0) && g2.same_thread_state(g0),
            game == nullptr ? std::string{"no game thread context recorded"} : fmt("begin %d, end %d with the game thread's context; "
            "then begin %d, end %d with this thread's; %s -> %s -> %s", rb, re, rs, rse, g0.str().c_str(), g1.str().c_str(), g2.str().c_str()));

        const auto s0 = read_frame_counters(ctx);
        FrameCounters s1{};
        bool opened{};
        {
            API::ManagedFrame frame{};
            opened = frame.opened();
            s1 = read_frame_counters(ctx);
        }
        const auto s2 = read_frame_counters(ctx);
        mf_record(g_api, MF_SCOPE, opened && s1.read && s1.reference_count == s0.reference_count + 1 && s1.depth == s0.depth + 1 &&
            s2.same_thread_state(s0), fmt("opened %d; %s -> %s -> %s", opened, s0.str().c_str(), s1.str().c_str(), s2.str().c_str()));
    }

    // The pair inside a frame: deferred to the frame's end, then carried out.
    if (set_value == nullptr || holder == nullptr) {
        mf_skip(g_regression, MF_DEFERRED, "System.Array.SetValue(System.Object, System.Int32) is not in this game");
    } else {
        EnginePair p{};
        const auto begun = vmc->begin_managed_frame(ctx);
        const auto in_frame = read_frame_counters(ctx);
        auto why = new_engine_pair(object_t, p);
        if (p.keep != nullptr) held.push_back(p.keep);
        const bool layout = why.empty();
        if (layout) why = engine_store_release(set_value, holder, ctx, p, [] {});
        const auto ended = vmc->end_managed_frame(ctx);
        const auto ended_at = GetTickCount64();
        int32_t a_count = layout && why.empty() ? count_at((uintptr_t)p.a) : INT32_MIN;
        while (layout && why.empty() && a_count != 0 && GetTickCount64() - ended_at < RELEASE_BOUND_MS) {
            Sleep(10);
            a_count = count_at((uintptr_t)p.a);
        }
        const auto waited = GetTickCount64() - ended_at;

        if (!layout) {
            mf_skip(g_regression, MF_DEFERRED, why);
        } else {
            const auto detail = fmt("begin %d, end %d; in the frame %s; array count %d once stored, %d right after SetValue(null) (0: "
                "destroyed at once), %d %llu ms after the frame's end; page count %d -> %d",
                begun, ended, in_frame.str().c_str(), p.stored, p.count, a_count, waited, p.before, p.after);
            mf_record(g_regression, MF_DEFERRED, why.empty() && begun == REFRAMEWORK_ERROR_NONE && ended == REFRAMEWORK_ERROR_NONE &&
                in_frame.read && in_frame.reference_count >= 1 && in_frame.vm_count >= 1 && p.stored == 1 && p.before == 2 &&
                p.count == 1 && p.after == 2 && a_count == 0, why.empty() ? detail : why + "; " + detail);
        }
    }

    // The thread's locals: on a thread the game doesn't run no engine transition collects them, so the frame's end must
    // (its LocalFrameGC). LocalFrameGC rewinds the thread's page to its high-water mark (the end of the last add_ref'd
    // object in it) and zero-fills everything above, which collects the locals there (reframework#engine-invariants).
    // keep, add_ref'd, holds the page and sets that mark; second, the next new array in the page, is never stored
    // anywhere: a local (negative count) inside the frame, zeroed (count 0) when the frame ends, while keep stays at 1.
    // Without the collection second stays a local for good, with every other local the thread made.
    {
        EnginePair p{};
        const auto begun = vmc->begin_managed_frame(ctx);
        const auto why = new_engine_pair(object_t, p);
        if (p.keep != nullptr) held.push_back(p.keep);
        const auto local = why.empty() ? count_at((uintptr_t)p.second) : INT32_MIN;
        const auto ended = vmc->end_managed_frame(ctx);
        const auto after = why.empty() ? count_at((uintptr_t)p.second) : INT32_MIN;
        const auto keep_after = why.empty() ? count_at((uintptr_t)p.keep) : INT32_MIN;

        if (!why.empty()) {
            mf_skip(g_regression, MF_LOCALS, why);
        } else {
            mf_record(g_regression, MF_LOCALS, begun == REFRAMEWORK_ERROR_NONE && ended == REFRAMEWORK_ERROR_NONE && local < 0 && after == 0 &&
                keep_after == 1, fmt("begin %d, end %d; unheld array count %d in the frame (negative: a local), %d right after the frame's end "
                "(0: collected); kept array %d; page count %d (array below the kept one %d)", begun, ended, local, after, keep_after,
                count_at(p.page), count_at((uintptr_t)p.a)));
        }
    }

    // Give the kept arrays back inside a frame, so their releases are deferred too.
    vmc->begin_managed_frame(ctx);
    for (const auto obj : held) obj->release();
    vmc->end_managed_frame(ctx);

    g_mf_done = true;

    // A managed exception pending at the frame's end, as managed code leaves it when it throws and nothing catches it:
    // the frame's leave calls the engine's UnhandledException, which takes it out of the context (has_exception false
    // right after the end). The test puts a new System.Exception there itself; the engine's handler logs it. Where the
    // leave doesn't handle it, the test clears it afterwards so the thread's next frame doesn't find it.
    for (int i = 0; i < 6000 && !g_mf_exception_go; ++i) Sleep(10);
    g_mf_exception_result = [&]() -> Result {
        if (!g_mf_exception_go) {
            return {MF_EXCEPTION, "FAIL", "the pending FAIL was not written within 60 s"};
        }
        const auto exception_t = tdb->find_type("System.Exception");
        if (exception_t == nullptr) {
            return {MF_EXCEPTION, "FAIL", "System.Exception not found"};
        }
        uintptr_t object{}, pending_before{1}, pending_after{1};
        if (!copy_guarded((uintptr_t)ctx + CONTEXT_EXCEPTION_OBJECT, &object, sizeof(object)) || object == 0 ||
            !is_readable(object + EXCEPTION_OBJECT_PENDING, sizeof(uintptr_t))) {
            return {MF_EXCEPTION, "FAIL", fmt("the thread context's exception object (+0x50) is %p", (void*)object)};
        }
        const auto begun = vmc->begin_managed_frame(ctx);
        // Made as managed code makes it (the handler prints its message).
        const auto exception = exception_t->create_instance();
        const auto ctor = exception_t->find_method(".ctor(System.String)");
        const auto message = api->create_managed_string(L"rftest: a managed exception left pending at the frame's end");
        if (exception == nullptr || ctor == nullptr || message == nullptr ||
            ctor->invoke(exception, std::vector<void*>{message}).exception_thrown) {
            vmc->end_managed_frame(ctx);
            return {MF_EXCEPTION, "FAIL", fmt("System.Exception %p, .ctor(System.String) %p, message %p, or the .ctor threw", (void*)exception,
                (void*)ctor, (void*)message)};
        }
        // One reference for the pending slot (in case the handler releases it) and one kept by the test.
        exception->add_ref();
        exception->add_ref();
        copy_guarded(object + EXCEPTION_OBJECT_PENDING, &pending_before, sizeof(pending_before));
        const auto target = (uintptr_t)exception;
        const auto armed = pending_before == 0 && write_guarded(object + EXCEPTION_OBJECT_PENDING, &target, sizeof(target));
        const auto pending = armed && vmc->has_exception(ctx);
        const auto ended = vmc->end_managed_frame(ctx);
        copy_guarded(object + EXCEPTION_OBJECT_PENDING, &pending_after, sizeof(pending_after));
        const auto still = armed && vmc->has_exception(ctx);
        if (pending_after != 0 && pending_after == target) {
            const uintptr_t none{};
            write_guarded(object + EXCEPTION_OBJECT_PENDING, &none, sizeof(none));
        }
        vmc->begin_managed_frame(ctx);
        exception->release();
        vmc->end_managed_frame(ctx);
        const auto ok = begun == REFRAMEWORK_ERROR_NONE && ended == REFRAMEWORK_ERROR_NONE && armed && pending && pending_after == 0 && !still;
        return {MF_EXCEPTION, ok ? "PASS" : "FAIL", fmt("begin %d, end %d; pending slot %p before, exception %p put there (has_exception %d), "
            "slot %p right after the frame's end (has_exception %d; 0: handled)", begun, ended, (void*)pending_before, (void*)target,
            pending, (void*)pending_after, still)};
    }();
    g_mf_exception_done = true;
    return 0;
}

bool on_pre_gui_draw(void*, void*) {
    g_gui_draw_frame.sample();
    return true;
}

// Window messages reach plugins on the thread that runs the game window's procedure (not the game thread in RE2). The
// stress from a plugin's on_message crashed RE2 on master. on_pre_update posts WM_NULL to the game window so the
// callback runs in every game.
bool on_message_frame(void*, unsigned int, unsigned long long, long long) {
    g_message_frame.sample();
    return true;
}

// The lines of REFramework's log that contain needle, or -1 when it can't be read. The log is re2_framework_log.txt in
// the game folder, or in %APPDATA%\REFramework\<executable name> where REFramework can't write the game folder;
// REFramework flushes it at every line.
// Calls fn(line) for each line of REFramework's log and returns true, or returns false when it can't be read.
template <typename Fn>
bool for_each_log_line(std::filesystem::path& path, Fn&& fn) {
    std::vector<std::filesystem::path> candidates{game_dir() / "re2_framework_log.txt"};
    wchar_t exe[MAX_PATH]{}, appdata[MAX_PATH]{};
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    if (const auto n = GetEnvironmentVariableW(L"APPDATA", appdata, MAX_PATH); n > 0 && n < MAX_PATH) {
        candidates.push_back(std::filesystem::path{appdata} / "REFramework" / std::filesystem::path{exe}.stem() / "re2_framework_log.txt");
    }
    for (const auto& candidate : candidates) {
        std::ifstream f{candidate};
        if (!f) {
            continue;
        }
        path = candidate;
        for (std::string line; std::getline(f, line);) {
            fn(line);
        }
        return true;
    }
    return false;
}

int count_log_lines(const std::string& needle, std::filesystem::path& path) {
    int count{};
    return for_each_log_line(path, [&](const std::string& line) { count += line.find(needle) != std::string::npos; }) ? count : -1;
}

std::vector<std::string> find_log_lines(const std::string& needle, bool& found) {
    std::vector<std::string> lines{};
    std::filesystem::path path{};
    found = for_each_log_line(path, [&](const std::string& line) {
        if (line.find(needle) != std::string::npos) {
            lines.push_back(line);
        }
    });
    return lines;
}

// ----------------------------------------------------------------------------------------------------------------
// The game's teardown (#1910). A frame a plugin thread held while the game's teardown entries released objects made
// the engine defer those releases to FinalizeVM, which destroyed them after the systems they use were gone (Kunitsu-Gami
// crashed at exit). From the first Terminate* / Finalize* application entry REFramework opens no frame: begin returns
// NOT_AVAILABLE. TerminateScene is the first teardown entry in every supported game, and REFramework's trigger runs
// before the entry's pre callbacks. The test can only run at the game's exit, after the runner has every other result:
// it is pre-recorded as a FAIL ("at shutdown:") that the result replaces, so a game that exits without running the
// entry leaves it red. The runner reads the results once the game has exited.
// The callback only makes the calls and records what it sees; a worker thread counts the log lines and writes the
// result. Holding the game thread in TerminateScene for ~20 ms let RE4 present again after its close's device reset,
// and the game's Present then failed (Fatal D3D error 22). The exit can't do the work: REFramework turns the process's
// exit into TerminateProcess, so no DLL detach or atexit handler of the plugin runs. A game that ends before the worker
// is done leaves the pre-recorded FAIL.
// ----------------------------------------------------------------------------------------------------------------
const char* const MF_SHUTDOWN = "from the game's first teardown entry (TerminateScene) begin_managed_frame refuses with NOT_AVAILABLE and opens no frame";

struct ShutdownSeen {
    bool missing{}; // begin_managed_frame / end_managed_frame are missing
    DWORD thread{};
    int begun{}, ended{}, extra{};
    FrameCounters before{}, in_frame{}, after{};
    double callback_ms{};
};
ShutdownSeen g_shutdown_seen{};
HANDLE g_shutdown_seen_event{}; // set once the callback has filled g_shutdown_seen

DWORD WINAPI shutdown_result_thread(LPVOID) {
    WaitForSingleObject(g_shutdown_seen_event, INFINITE);
    const auto& s = g_shutdown_seen;
    if (s.missing) {
        g_regression.set(MF_SHUTDOWN, "FAIL", "begin_managed_frame / end_managed_frame are missing");
        g_regression.write();
        return 0;
    }

    std::filesystem::path log{};
    const auto lines = count_log_lines("[ManagedFrame] The game shuts down (TerminateScene)", log);
    const auto ok = s.begun == REFRAMEWORK_ERROR_NOT_AVAILABLE && s.ended == REFRAMEWORK_ERROR_NONE && s.extra == REFRAMEWORK_ERROR_NO_FRAME &&
        s.in_frame.same_thread_state(s.before) && s.after.same_thread_state(s.before) && lines == 1;
    g_regression.set(MF_SHUTDOWN, ok ? "PASS" : "FAIL", fmt("game thread %lu: begin %d (want %d NOT_AVAILABLE), end %d, extra end %d (want %d); "
        "%s before, %s after the begin, %s after the ends; log lines for the trigger at TerminateScene: %d (want 1; %s); callback %.3f ms",
        s.thread, s.begun, REFRAMEWORK_ERROR_NOT_AVAILABLE, s.ended, s.extra, REFRAMEWORK_ERROR_NO_FRAME, s.before.str().c_str(),
        s.in_frame.str().c_str(), s.after.str().c_str(), lines, lines < 0 ? "no log found" : log.string().c_str(), s.callback_ms));
    g_regression.write();
    return 0;
}

void on_pre_terminate_scene() {
    LARGE_INTEGER t0{}, t1{}, freq{};
    QueryPerformanceCounter(&t0);
    static bool ran{};
    if (ran) {
        return;
    }
    ran = true;

    auto& s = g_shutdown_seen;
    s.thread = GetCurrentThreadId();
    const auto vmc = g_param->sdk->vm_context;
    if (vmc->begin_managed_frame == nullptr || vmc->end_managed_frame == nullptr) {
        s.missing = true;
    } else {
        const auto ctx = (REFrameworkVMContextHandle)g_param->sdk->functions->get_vm_context();
        s.before = read_frame_counters(ctx);
        s.begun = vmc->begin_managed_frame(ctx);
        s.in_frame = read_frame_counters(ctx);
        s.ended = vmc->end_managed_frame(ctx); // a refused begin still counts as one: its end ends nothing
        s.extra = vmc->end_managed_frame(ctx);
        s.after = read_frame_counters(ctx);
    }
    QueryPerformanceCounter(&t1);
    QueryPerformanceFrequency(&freq);
    s.callback_ms = (double)(t1.QuadPart - t0.QuadPart) * 1000.0 / (double)freq.QuadPart;
    SetEvent(g_shutdown_seen_event);
}

// ----------------------------------------------------------------------------------------------------------------
// A begin_managed_frame a callback leaves open (#1910). It keeps the VM's global frame count above 0, so the engine
// carries out no thread's deferred releases, and a thread that keeps running (the game thread) is never logged at its
// exit. REFramework's dispatch logs it when it ends, once per thread. The game thread's post-UpdateBehavior callback
// begins a frame in LEFT_OPEN_BEGINS consecutive frames without ending it (a plugin that forgets its end every frame),
// then ends them all in the next one, so the rest of the run has its deferred releases again. Then it counts the log
// lines that name the game thread: exactly one. It starts once the Lua suites and the managed frame thread are done
// (their tests read the VM's global frame count); on_present records the result.
// ----------------------------------------------------------------------------------------------------------------
const char* const MF_LEFT_OPEN = "a begin_managed_frame a callback leaves open is logged when the dispatch ends, once per thread";
constexpr int LEFT_OPEN_BEGINS = 5;
std::atomic<bool> g_lo_done{false};
bool g_lo_recorded{false}; // on_present's
Result g_lo_result{};

// One step per post-UpdateBehavior call on the game thread.
void left_open_step() {
    static int step{};
    static FrameCounters before{};
    static std::string begins{};
    static bool begins_ok{true};

    const auto vmc = g_param->sdk->vm_context;
    const auto ctx = (REFrameworkVMContextHandle)g_param->sdk->functions->get_vm_context();
    if (vmc->begin_managed_frame == nullptr || vmc->end_managed_frame == nullptr) {
        g_lo_result = Result{MF_LEFT_OPEN, "FAIL", "begin_managed_frame / end_managed_frame are missing"};
        g_lo_done = true;
        return;
    }

    if (step < LEFT_OPEN_BEGINS) {
        if (step == 0) {
            before = read_frame_counters(ctx);
        }
        const auto r = vmc->begin_managed_frame(ctx);
        begins += fmt("%s%d", step == 0 ? "" : ", ", r);
        begins_ok = begins_ok && r == REFRAMEWORK_ERROR_NONE;
        ++step;
        return;
    }

    std::string ends{};
    bool ends_ok{true};
    for (int i = 0; i < LEFT_OPEN_BEGINS; ++i) {
        const auto r = vmc->end_managed_frame(ctx);
        ends += fmt("%s%d", i == 0 ? "" : ", ", r);
        ends_ok = ends_ok && r == REFRAMEWORK_ERROR_NONE;
    }
    const auto extra = vmc->end_managed_frame(ctx);
    const auto after = read_frame_counters(ctx);
    std::filesystem::path log{};
    const auto lines = count_log_lines(fmt("[ManagedFrame] Thread %lu left ", GetCurrentThreadId()), log);
    const auto ok = begins_ok && ends_ok && extra == REFRAMEWORK_ERROR_NO_FRAME && after.same_thread_state(before) && lines == 1;
    g_lo_result = Result{MF_LEFT_OPEN, ok ? "PASS" : "FAIL", fmt("begins in %d callbacks: %s; then ends %s, extra end %d; game thread %s before, "
        "%s after; log lines naming game thread %lu as having left a begin open: %d (want 1; %s)", LEFT_OPEN_BEGINS, begins.c_str(), ends.c_str(),
        extra, before.str().c_str(), after.str().c_str(), GetCurrentThreadId(), lines, lines < 0 ? "no log found" : log.string().c_str())};
    g_lo_done = true;
}

void on_pre_update() {
    ++g_pre_update;
    g_pre_update_frame.sample();
    g_game_context = g_param->sdk->functions->get_vm_context();

    static const HWND game_wnd = [] {
        DXGI_SWAP_CHAIN_DESC desc{};
        const auto swapchain = (IDXGISwapChain*)g_param->renderer_data->swapchain;
        return swapchain != nullptr && SUCCEEDED(swapchain->GetDesc(&desc)) ? desc.OutputWindow : HWND{};
    }();
    if (game_wnd != nullptr && g_message_frame.samples < 60) {
        PostMessageW(game_wnd, WM_NULL, 0, 0);
    }

    if (g_runtime_requested) {
        g_runtime_requested = false;
        api_runtime_tests();
        regression_retype_tests();
        api_hook_install();
    }

    // g_ms_done is set only once the test has recorded its result: on_present writes the file as soon as it sees it.
    if (!g_ms_done && g_stage.load() == Stage::WaitLua) {
        multistate_step();
    }

    // g_ts_done is set only once the test has recorded its result: on_present writes the file as soon as it sees it.
    if (!g_ts_done && g_stage.load() == Stage::TwoStates) {
        two_states_step();
    }

    if (!g_avr_done && g_avr_before_done.load() && g_lua_created.load() > 0) {
        av_reset_after();
    }
}

bool lua_suites_done();

void on_post_update() {
    ++g_post_update;
    g_post_update_frame.sample();

    // add_hook installs immediately; exercise it from the game thread a few frames after installing.
    // g_hooks_tested is set only once the test has recorded its results: on_present writes the file as soon as it sees it.
    static bool started = false;
    if (!started && g_stage.load() == Stage::WaitLua && g_stage_frame > 5) {
        started = true;
        api_hook_test();
        api_init_hook_test();
        g_hooks_tested = true;
    }

    // The managed frame thread, once the Lua suites are done (its frame counts in the VM's global frame count, which
    // their tests read).
    if (!g_mf_started && g_stage.load() == Stage::WaitLua && (lua_suites_done() || g_stage_frame > 3000)) {
        g_mf_started = true;
        CreateThread(nullptr, 0, managed_frame_thread, nullptr, 0, nullptr);
    }

    // A begin left open by a callback, once the pending FAIL is written (WaitLua in on_present).
    if (!g_lo_done && g_stage.load() >= Stage::LuaCreated) {
        left_open_step();
    }
}

bool lua_suites_done() {
    std::error_code ec{};
    return std::filesystem::exists(results_dir() / "api.json", ec) && std::filesystem::exists(results_dir() / "regression.json", ec);
}

void on_present() {
    const auto frame = ++g_presents;
    ++g_stage_frame;

    // Progress trail for runs that stall: what the plugin is waiting on and whether the game thread is still updating.
    if (frame % 300 == 0 && g_stage.load() != Stage::Done) {
        g_param->functions->log_info("[rftest] plugin: frame %d stage %d (%d frames in) pre_update %d post_update %d lua_done %d hooks_tested %d multistate_done %d",
            frame, (int)g_stage.load(), g_stage_frame.load(), g_pre_update.load(), g_post_update.load(), (int)lua_suites_done(),
            (int)g_hooks_tested.load(), (int)g_ms_done.load());
    }

    // The pending-exception test's result, once its pending FAIL is written (WaitLua below) and the thread is done.
    if (g_mf_exception_go && g_mf_exception_done && !g_mf_exception_recorded) {
        g_mf_exception_recorded = true;
        g_regression.set(g_mf_exception_result.name, g_mf_exception_result.status.c_str(), g_mf_exception_result.detail);
        g_regression.write();
    }

    // The script reset dump test's result, once the game thread has run its fault after the reset.
    if (g_avr_done && !g_avr_recorded) {
        g_avr_recorded = true;
        g_regression.set(g_avr_result.name, g_avr_result.status.c_str(), g_avr_result.detail);
    }

    // The left-open test's result, once the game thread is done with it.
    if (g_lo_done && !g_lo_recorded) {
        g_lo_recorded = true;
        g_regression.set(g_lo_result.name, g_lo_result.status.c_str(), g_lo_result.detail);
        g_regression.write();
    }

    switch (g_stage.load()) {
    case Stage::WaitGame:
        if (frame >= 30) {
            g_runtime_requested = true;
            g_stage = Stage::Runtime;
            g_stage_frame = 0;
        }
        break;

    case Stage::Runtime:
        if (!g_runtime_requested) {
            g_stage = Stage::WaitLua;
            g_stage_frame = 0;
        }
        break;

    case Stage::WaitLua:
        // Wait for the Lua suites (so a hang below cannot cost their results), at most ~3000 frames, for the game's
        // first GUI element (MH Wilds draws none for 480 to 540 frames after the scripts load), at most 1800 frames, and
        // for the managed frame thread, at most MANAGED_FRAME_BOUND frames after that.
        if (g_hooks_tested && g_ms_done && (lua_suites_done() || g_stage_frame > 3000) &&
            (g_gui_draw_frame.samples > 0 || g_stage_frame > 1800) && (g_mf_done || g_stage_frame > 3000 + MANAGED_FRAME_BOUND)) {
            if (g_mf_done) {
                for (const auto& [suite, r] : g_mf_results) suite->set(r.name, r.status.c_str(), r.detail);
            } else {
                const auto why = fmt("the plugin-owned thread did not finish within %d frames", 3000 + MANAGED_FRAME_BOUND);
                for (const auto name : {MF_EXISTS, MF_NESTING, MF_OTHER_CONTEXT, MF_SCOPE}) g_api.record(name, false, why);
                for (const auto name : {MF_DEFERRED, MF_CONTROL, MF_LOCALS}) g_regression.record(name, false, why);
            }

            auto& S = g_api;
            // Late, not in api_runtime_tests: by now the game has created most of its managed singletons, which is
            // when a fixed-size buffer in the wrapper runs out.
            const auto managed = API::get()->get_managed_singletons();
            const auto managed_count = full_count<REFrameworkManagedSingleton>(g_param->sdk->functions->get_managed_singletons);
            S.record("get_managed_singletons returns every managed singleton", managed_count > 0 && managed.size() == managed_count,
                fmt("API.hpp %zu, C API %u", managed.size(), managed_count));
            S.record("on_present fires", g_presents > 0, fmt("%d", g_presents.load()));
            S.record("on_pre_application_entry(UpdateBehavior) fires", g_pre_update > 0, fmt("%d", g_pre_update.load()));
            S.record("on_post_application_entry(UpdateBehavior) fires", g_post_update > 0, fmt("%d", g_post_update.load()));
            S.record("on_lua_state_created fires", g_lua_created > 0, fmt("%d", g_lua_created.load()));
            S.record("on_imgui_frame fires", g_imgui_frames > 0, fmt("%d", g_imgui_frames.load()));
            g_param->functions->lock_lua();
            g_param->functions->unlock_lua();
            S.record("lock_lua / unlock_lua", true);
            S.write();

            g_pre_update_frame.record("on_pre_application_entry(UpdateBehavior) callbacks run inside an engine frame");
            g_post_update_frame.record("on_post_application_entry(UpdateBehavior) callbacks run inside an engine frame");
            g_gui_draw_frame.record("on_pre_gui_draw_element callbacks run inside an engine frame");
            g_message_frame.record("on_message callbacks run inside an engine frame");

            g_regression.set(REENTRANT_LUA_CREATED, "FAIL", "pending: did not finish (deadlock?)");
            g_regression.set(REENTRANT_PRESENT, "FAIL", "pending: did not finish (deadlock?)");
            g_regression.set(TWO_STATES, "FAIL", "pending: did not finish (crashed or hung the game?)");
            g_regression.set(FOREIGN_SWAPCHAIN, "FAIL", "pending: did not finish (crashed or hung the game?)");
            g_regression.set(SWAPCHAIN_LOCK_CYCLE, "FAIL", "pending: did not finish (deadlock?)");
            g_regression.set(SWAPCHAIN_RESET_CYCLE, "FAIL", "pending: did not finish (deadlock?)");
            g_regression.set(WINDOW_FILTER_LATE, "FAIL", "pending: did not finish (crashed or hung the game?)");
            g_regression.set(WINDOW_FILTER_NO_MESSAGES, "FAIL", "pending: did not finish (deadlock?)");
            g_regression.set(PRESENT_CYCLE, "FAIL", "pending: did not finish (deadlock?)");
            g_regression.set(DC_HID, "FAIL", "pending: did not finish");
            g_regression.set(DC_OTHER, "FAIL", "pending: did not finish");
            g_regression.set(MF_EXCEPTION, "FAIL", "pending: did not finish (crashed or hung the game?)");
            g_regression.set(MF_LEFT_OPEN, "FAIL", "pending: did not finish (crashed or hung the game?)");
            if (!g_avr_recorded) {
                g_regression.set(AV_RESET, "FAIL", "pending: the fault after the first script reset did not run (on_lua_state_created never fired?)");
            }
            g_regression.set(MF_SHUTDOWN, "FAIL", "at shutdown: not run (the game exited without running its TerminateScene entry, "
                "REFramework did not call on_pre_application_entry(TerminateScene), or the game ended before the result was written)");
            g_regression.write();
            g_mf_exception_go = true;

            // Registering on_lua_state_created after the state exists calls the callback immediately; it then
            // registers another callback. Run on a separate thread: without the fix it deadlocks holding the lock.
            CreateThread(nullptr, 0, [](LPVOID) -> DWORD {
                g_param->functions->on_lua_state_created(on_lua_created_registers);
                return 0;
            }, nullptr, 0, nullptr);
            g_stage = Stage::LuaCreated;
            g_stage_frame = 0;
        }
        break;

    case Stage::LuaCreated:
        if (g_lua_created_cb_done || g_stage_frame > 120) {
            g_regression.record(REENTRANT_LUA_CREATED, g_lua_created_cb_done, g_lua_created_cb_done ? "" : "callback did not run");
            g_regression.write();
            g_stage = Stage::Present;
            g_stage_frame = 0;
        }
        break;

    case Stage::Present: {
        // Inside the on_present dispatch: without the fix this blocks the render thread forever.
        const auto ok = g_param->functions->on_imgui_frame(on_imgui_frame_late);
        g_stage = ok ? Stage::Finish : Stage::TwoStates;
        g_stage_frame = 0;
        if (!ok) {
            g_regression.record(REENTRANT_PRESENT, false, "on_imgui_frame returned false");
            g_regression.write();
        }
        break;
    }

    case Stage::Finish:
        if (g_reentrant_imgui_fired || g_stage_frame > 300) {
            g_regression.record(REENTRANT_PRESENT, g_reentrant_imgui_fired,
                g_reentrant_imgui_fired ? "" : "registered, but the callback never ran");
            g_regression.write();
            g_stage = Stage::TwoStates;
            g_stage_frame = 0;
        }
        break;

    case Stage::TwoStates:
        if (g_ts_done) {
            g_regression.write();
            fs_start();
            g_stage = Stage::ForeignSwapchain;
            g_stage_frame = 0;
        }
        break;

    case Stage::ForeignSwapchain:
        if (fs_step(g_stage_frame)) {
            // Written before the lock-cycle test, which hangs the game without the fix.
            g_regression.write();
            cycle_start();
            g_stage = Stage::SwapchainCycle;
            g_stage_frame = 0;
        }
        break;

    case Stage::SwapchainCycle:
        if (cycle_step(g_stage_frame)) {
            // Written before the reset-cycle test, which hangs the game without the fix.
            g_regression.write();
            reset_cycle_start();
            g_stage = Stage::SwapchainResetCycle;
            g_stage_frame = 0;
        }
        break;

    case Stage::SwapchainResetCycle:
        if (reset_cycle_step(g_stage_frame)) {
            // Written before the window filter tests, which leave REFramework presenting another window's swap chain
            // for a moment without the fix.
            g_regression.write();
            wf_start(g_wf_late);
            g_stage = Stage::WindowFilterLate;
            g_stage_frame = 0;
        }
        break;

    case Stage::WindowFilterLate:
        if (wf_present_step(g_stage_frame)) {
            // Written before the next window filter test, which hangs the game with a classification that sends the
            // window a message.
            g_regression.write();
            wf_start(g_wf_no_messages);
            g_stage = Stage::WindowFilterNoMessages;
            g_stage_frame = 0;
        }
        break;

    case Stage::WindowFilterNoMessages:
        if (wf_present_step(g_stage_frame)) {
            // Written before the present-cycle test, which hangs the game without the fix.
            g_regression.write();
            pc_start();
            g_stage = Stage::PresentCycle;
            g_stage_frame = 0;
        }
        break;

    case Stage::PresentCycle:
        if (pc_present_step(g_stage_frame)) {
            g_regression.write();
            CreateThread(nullptr, 0, dc_thread, nullptr, 0, nullptr);
            g_stage = Stage::DeviceChange;
            g_stage_frame = 0;
        }
        break;

    case Stage::DeviceChange:
        if (dc_present_step(g_stage_frame)) {
            g_regression.write();
            g_stage = Stage::Done;
        }
        break;

    case Stage::Done:
        break;
    }
}
} // namespace

extern "C" __declspec(dllexport) void reframework_plugin_required_version(REFrameworkPluginVersion* version) {
    version->major = REFRAMEWORK_PLUGIN_VERSION_MAJOR;
    version->minor = REFRAMEWORK_PLUGIN_VERSION_MINOR;
    version->patch = REFRAMEWORK_PLUGIN_VERSION_PATCH;
}

extern "C" __declspec(dllexport) bool reframework_plugin_initialize(const REFrameworkPluginInitializeParam* param) {
    g_param = param;
    API::initialize(param);

    std::error_code ec{};
    std::filesystem::remove(results_dir() / "plugin_api.json", ec);
    std::filesystem::remove(results_dir() / "plugin_regression.json", ec);

    g_param->functions->log_info("[rftest] plugin: starting");
    api_init_tests();
    api_init_hook_install();
    regression_init_tests();
    {
        const auto c = read_frame_counters(param->sdk->functions->get_vm_context());
        g_regression.record(PI_FRAME, c.read && c.reference_count >= 1 && c.vm_count >= 1, c.str());
    }
    regression_job_validation_tests();

    const auto f = param->functions;
    g_api.record("register callbacks", f->on_present(on_present) && f->on_lua_state_created(on_lua_state_created) &&
        f->on_pre_application_entry("UpdateBehavior", on_pre_update) && f->on_post_application_entry("UpdateBehavior", on_post_update) &&
        f->on_imgui_frame(on_imgui_frame));
    g_api.record("on_pre_application_entry rejects an empty name", !f->on_pre_application_entry("", on_pre_update));
    g_reset_cb_registered = f->on_device_reset(on_device_reset_counted);
    f->on_pre_gui_draw_element((REFOnPreGuiDrawElementCb)on_pre_gui_draw);
    f->on_message(on_message_frame);
    av_reset_before();
    g_shutdown_seen_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (const auto t = CreateThread(nullptr, 0, shutdown_result_thread, nullptr, 0, nullptr)) {
        CloseHandle(t);
    }
    if (!f->on_pre_application_entry("TerminateScene", on_pre_terminate_scene)) {
        g_regression.record(MF_SHUTDOWN, false, "on_pre_application_entry(TerminateScene) returned false");
    }
    return true;
}
