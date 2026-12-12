#include <windows.h>

#include <atomic>
#include <iterator>
#include <shared_mutex>
#include <string>

#include <spdlog/spdlog.h>
#include <utility/ScopeGuard.hpp>

#include "ReClass.hpp"

#include "RETypeDB.hpp"
#include "RETypeDefinition.hpp"
#include "REType.hpp"

using namespace utility::re_type_accessor;

#include "GameIdentity.hpp"

namespace sdk::retype_layout {
std::atomic<State> g_state{State::UNKNOWN};

namespace {
struct Candidate {
    State state;
    uint32_t size;
    uint32_t super_offset;
    uint32_t fields_offset;
    uint32_t class_info_offset;
};

constexpr Candidate CANDIDATES[] {
    {State::UNSHIFTED, 0x60, 0x38, 0x50, 0x58},
    {State::SHIFTED, 0x68, 0x40, 0x58, 0x60},
};

// Types every RE Engine game has. A layout must fit at least two of them. (Not System.Object: its REType is the
// engine's via.clr.ManagedObject, so its name never matches.)
constexpr const char* ANCHORS[] { "System.String", "via.Component", "via.Transform", "via.GameObject" };

constexpr size_t MAX_SUPER_DEPTH = 32;

uintptr_t read_ptr(const ::REType* t, uint32_t offset) {
    return *(const uintptr_t*)((uintptr_t)t + offset);
}

// t is readable as the larger layout and has a non-empty name.
const char* readable_name(const ::REType* t) {
    if (t == nullptr || ((uintptr_t)t & (sizeof(void*) - 1)) != 0 || IsBadReadPtr(t, 0x68)) {
        return nullptr;
    }

    const auto name = t->get_type_name();

    if (name == nullptr || IsBadReadPtr(name, 1) || *name == '\0') {
        return nullptr;
    }

    return name;
}

// classInfo points back at the type definition t came from, and the super chain
// is a chain of named types that ends in null.
bool fits(const Candidate& c, const sdk::RETypeDefinition* tdef, const ::REType* t) {
    if (read_ptr(t, c.class_info_offset) != (uintptr_t)tdef) {
        return false;
    }

    auto cur = t;

    for (size_t i = 0; i < MAX_SUPER_DEPTH; ++i) {
        const auto super = (const ::REType*)read_ptr(cur, c.super_offset);

        if (super == nullptr) {
            return true;
        }

        if (super == cur || readable_name(super) == nullptr) {
            return false;
        }

        cur = super;
    }

    return false;
}

std::string describe(const Candidate& c) {
    return fmt::format("0x{:x} (super +0x{:x}, fields +0x{:x}, classInfo +0x{:x})", c.size, c.super_offset, c.fields_offset, c.class_info_offset);
}

thread_local bool t_detecting{false};
std::atomic_flag g_warned_early = ATOMIC_FLAG_INIT;
} // namespace

bool detect_retype_layout() {
    const auto fallback = game_id_says_shifted() ? State::SHIFTED : State::UNSHIFTED;

    // The TDB lookups below must not depend on the layout; if one ever does, answer like before.
    if (t_detecting) {
        return fallback == State::SHIFTED;
    }

    t_detecting = true;
    utility::ScopeGuard sg{[]() { t_detecting = false; }};

    const auto tdb = sdk::RETypeDB::get();

    if (tdb == nullptr) {
        if (!g_warned_early.test_and_set()) {
            spdlog::warn("[REType layout] Asked before the TDB exists; using the game-id answer {} until it does",
                describe(CANDIDATES[fallback == State::SHIFTED]));
        }

        return fallback == State::SHIFTED;
    }

    std::string evidence{};
    size_t anchors_used = 0;
    size_t fit_counts[std::size(CANDIDATES)]{};

    for (const auto anchor : ANCHORS) {
        const auto tdef = tdb->find_type(anchor);
        const auto t = tdef != nullptr ? (const ::REType*)tdef->get_type() : nullptr;
        const auto name = readable_name(t);

        evidence += fmt::format(" {}: tdef {:x}, REType {:x}", anchor, (uintptr_t)tdef, (uintptr_t)t);

        if (name == nullptr || std::string_view{name} != anchor) {
            evidence += " (not used: no REType with that name);";
            continue;
        }

        evidence += fmt::format(", +0x38..+0x60 = {:x} {:x} {:x} {:x} {:x} {:x};",
            read_ptr(t, 0x38), read_ptr(t, 0x40), read_ptr(t, 0x48), read_ptr(t, 0x50), read_ptr(t, 0x58), read_ptr(t, 0x60));
        ++anchors_used;

        for (size_t i = 0; i < std::size(CANDIDATES); ++i) {
            if (fits(CANDIDATES[i], tdef, t)) {
                ++fit_counts[i];
            }
        }
    }

    const Candidate* detected{nullptr};
    size_t num_fitting = 0;

    for (size_t i = 0; i < std::size(CANDIDATES); ++i) {
        if (anchors_used >= 2 && fit_counts[i] == anchors_used) {
            detected = &CANDIDATES[i];
            ++num_fitting;
        }
    }

    const auto result = num_fitting == 1 ? detected->state : fallback;
    auto expected = State::UNKNOWN;

    if (g_state.compare_exchange_strong(expected, result)) {
        const auto& chosen = CANDIDATES[result == State::SHIFTED];

        if (num_fitting != 1) {
            spdlog::error("[REType layout] Detection failed: {} of {} layouts fit all {} usable anchors. Falling back to the game-id answer {}.{}",
                num_fitting, std::size(CANDIDATES), anchors_used, describe(chosen), evidence);
        } else if (result != fallback) {
            spdlog::warn("[REType layout] Detected {}; the game-id table would have said {}.{}",
                describe(chosen), describe(CANDIDATES[fallback == State::SHIFTED]), evidence);
        } else {
            spdlog::info("[REType layout] Detected {} from {} anchors (matches the game-id table).{}", describe(chosen), anchors_used, evidence);
        }
    }

    return g_state.load() == State::SHIFTED;
}
} // namespace sdk::retype_layout

size_t REType::runtime_size() {
    return retype_has_shifted_pointers() ? 0x68 : 0x60;
}

sdk::RETypeDefinition* utility::re_type::get_type_definition(REType* type) {
    if (type == nullptr || get_classInfo(type) == nullptr) {
        return nullptr;
    }

#if TDB_VER > 49
    return (sdk::RETypeDefinition*)get_classInfo(type);
#else
    return (sdk::RETypeDefinition*)get_classInfo(type)->classInfo;
#endif
}

uint32_t utility::re_type::get_vm_type(::REType* t) {
    if (t == nullptr || get_classInfo(t) == nullptr) {
        return (uint32_t)via::clr::VMObjType::NULL_;
    }

    const auto tdef = get_type_definition(t);

    if (tdef == nullptr) {
        return (uint32_t)via::clr::VMObjType::NULL_;
    }

    return (uint32_t)tdef->get_vm_obj_type();
}

uint32_t utility::re_type::get_value_type_size(::REType* t) {
    if (t == nullptr || get_classInfo(t) == nullptr) {
        return 0;
    }

    if (get_vm_type(t) != (uint32_t)via::clr::VMObjType::ValType) {
        return get_size(t);
    }

    const auto tdef = get_type_definition(t);

    if (tdef == nullptr) {
        return 0;
    }

    return tdef->get_valuetype_size();
}

bool utility::re_type::is_clr_type(::REType* t) {
    return (t->get_flags() & (int16_t)via::dti::decl::Script) != 0;
}

bool utility::re_type::is_singleton(::REType* t) {
    return (t->get_flags() & (uint16_t)via::dti::decl::Singleton) != 0;
}

void* utility::re_type::get_singleton_instance(::REType* t) {
    if (!is_singleton(t)) {
        return nullptr;
    }

    using SingletonFunc = void (*)(::REType*, void**, void*);

    auto f = (*(SingletonFunc**)t)[1];

    void* out = nullptr;
    f(t, &out, nullptr);

    return out;
}

void* utility::re_type::create_instance(::REType* t) {
    using InstanceFunc = void (*)(::REType*, void**, void*);

    auto f = (*(InstanceFunc**)t)[1];

    void* out = nullptr;
    f(t, &out, nullptr);

    return out;
}

static std::shared_mutex insertion_mutex{};
static std::unordered_map<std::string, VariableDescriptor*> var_map{};

VariableDescriptor* utility::re_type::get_field_desc(::REType* t, std::string_view field) {
    if (t == nullptr) {
        return nullptr;
    }

    auto full_name = std::string{t->get_type_name()} + "." + field.data();

    {
        std::shared_lock _{ insertion_mutex };

        if (var_map.find(full_name) != var_map.end()) {
            return var_map[full_name];
        }
    }

    for (; t != nullptr; t = get_super(t)) {
        auto vars = get_variables(t);

        if (vars == nullptr) {
            continue;
        }

        for (auto i = 0; i < vars->get_num(); ++i) {
            auto& var = vars->data->descriptors[i];

            if (var == nullptr || var->get_name() == nullptr) {
                continue;
            }

            if (field == var->get_name()) {
                std::unique_lock _{insertion_mutex};
                var_map[full_name] = var;
                return var;
            }
        }
    }

    return nullptr;
}

REVariableList* utility::re_type::get_variables(::REType* t) {
    if (t == nullptr || get_fields(t) == nullptr || get_fields(t)->get_variables() == nullptr) {
        return nullptr;
    }

    auto vars = get_fields(t)->get_variables();

    if (vars->data == nullptr || vars->get_num() <= 0) {
        return nullptr;
    }

    return vars;
}

static std::shared_mutex method_insertion_mutex{};
static std::unordered_map<std::string, FunctionDescriptor*> method_map{};

FunctionDescriptor* utility::re_type::get_method_desc(::REType* t, std::string_view name) {
    if (t == nullptr) {
        return nullptr;
    }

    auto full_name = std::string{t->get_type_name()} + "." + name.data();

    {
        std::shared_lock _{ method_insertion_mutex };

        if (method_map.find(full_name) != method_map.end()) {
            return method_map[full_name];
        }
    }

    for (; t != nullptr; t = get_super(t)) {
        auto fields = get_fields(t);

        if (fields == nullptr || fields->get_methods() == nullptr) {
            continue;
        }

        auto methods = fields->get_methods();

        for (auto i = 0; i < fields->get_num(); ++i) {
            auto top = (*methods)[i];

            if (top == nullptr || *top == nullptr) {
                continue;
            }

            auto& holder = **top;

            if (holder.descriptor == nullptr || holder.descriptor->get_name() == nullptr) {
                continue;
            }

            if (name == holder.descriptor->get_name()) {
                std::unique_lock _{ method_insertion_mutex};
                method_map[full_name] = holder.descriptor;
                return holder.descriptor;
            }
        }
    }

    return nullptr;
}

