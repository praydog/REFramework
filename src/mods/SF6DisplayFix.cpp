#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <span>
#include <stdexcept>

#include <imgui.h>
#include <json.hpp>
#include <reframework/API.hpp>
#include <spdlog/spdlog.h>

#include <sdk/GameIdentity.hpp>
#include <sdk/REString.hpp>
#include <sdk/RETypeDB.hpp>
#include <sdk/SceneManager.hpp>
#include <sdk/types/REComponent.hpp>
#include <sdk/types/REGameObject.hpp>
#include <sdk/types/RETransform.hpp>

#include "REFramework.hpp"
#include "SF6DisplayFix.hpp"

namespace {
using Obj = ::REManagedObject*;
using V4 = SF6DisplayFix::V4;
using Sz = SF6DisplayFix::Sz;

constexpr float WIDE_RATIO = 16.0f / 9.0f + 0.01f;
constexpr std::string_view CONNECTION_ASSET = "Product/GUI/cmn/ui00800/ui00800";

struct Color { uint8_t r, g, b, a; };

std::unordered_map<std::string, sdk::REMethodDefinition*> g_method_cache{};

sdk::REMethodDefinition* find_method(sdk::RETypeDefinition* t, std::string_view name) {
    if (t == nullptr) {
        return nullptr;
    }

    std::string key{name};
    key += '@';
    key += std::to_string((uintptr_t)t);

    if (auto it = g_method_cache.find(key); it != g_method_cache.end()) {
        return it->second;
    }

    auto m = t->get_method(name);
    g_method_cache[key] = m;
    return m;
}

template <size_t N = 0>
reframework::InvokeRet invoke_t(sdk::RETypeDefinition* t, void* obj, std::string_view name, std::array<void*, N> args = {}) {
    auto m = find_method(t, name);

    if (m == nullptr) {
        throw std::runtime_error(std::string{"method not found: "} + std::string{name} + " on " + (t != nullptr ? t->get_full_name() : std::string{"unknown type"}));
    }

    auto ret = m->invoke(obj, std::span<void*>(args.data(), args.size()));

    if (ret.exception_thrown) {
        throw std::runtime_error(std::string{"exception in "} + std::string{name});
    }

    return ret;
}

template <size_t N = 0>
reframework::InvokeRet invoke(Obj o, std::string_view name, std::array<void*, N> args = {}) {
    if (o == nullptr) {
        throw std::runtime_error("null object");
    }

    return invoke_t<N>(o->get_type_definition(), o, name, args);
}

Obj call_obj(Obj o, std::string_view name) { return (Obj)invoke(o, name).ptr; }
bool call_bool(Obj o, std::string_view name) { return invoke(o, name).byte != 0; }

// Tree links (get_Child / get_Next): an object whose type has no such method has no link.
Obj call_link(Obj o, std::string_view name) {
    if (o == nullptr || find_method(o->get_type_definition(), name) == nullptr) {
        return nullptr;
    }

    return call_obj(o, name);
}

std::string to_string(void* managed_string) {
    if (managed_string == nullptr) {
        return {};
    }

    return utility::re_string::get_string((SystemString*)managed_string);
}

std::string name_of(Obj o) { return o != nullptr && find_method(o->get_type_definition(), "get_Name") != nullptr ? to_string(invoke(o, "get_Name").ptr) : std::string{}; }

V4 get_v4(Obj o, std::string_view name) {
    auto ret = invoke(o, name);
    V4 v{};
    std::memcpy(&v, ret.bytes.data(), sizeof(V4));
    return v;
}

void set_v4(Obj o, std::string_view name, V4 v) {
    invoke<1>(o, name, {(void*)&v});
}

Sz get_size(Obj o) {
    auto ret = invoke(o, "get_Size");
    Sz s{};
    std::memcpy(&s, ret.bytes.data(), sizeof(Sz));
    return s;
}

void set_size(Obj o, Sz s) {
    invoke<1>(o, "set_Size", {(void*)&s});
}

Color get_color(Obj o) {
    auto ret = invoke(o, "get_ColorMixed");
    Color c{};
    std::memcpy(&c, ret.bytes.data(), sizeof(Color));
    return c;
}

std::string type_name(Obj o) {
    auto t = o != nullptr ? o->get_type_definition() : nullptr;
    return t != nullptr ? t->get_full_name() : std::string{};
}

Obj child_named(Obj parent, std::string_view name) {
    if (parent == nullptr) {
        return nullptr;
    }

    auto item = call_link(parent, "get_Child");

    for (int i = 0; i < 64 && item != nullptr; ++i) {
        if (name_of(item) == name) {
            return item;
        }

        item = call_link(item, "get_Next");
    }

    return nullptr;
}

// Depth-first search by name, children first at each level (as the Lua scripts did).
Obj find_named(Obj o, std::string_view name, int depth, int max_depth) {
    if (o == nullptr) {
        return nullptr;
    }

    auto child = call_link(o, "get_Child");

    for (int guard = 0; child != nullptr && guard < 256; ++guard) {
        if (name_of(child) == name) {
            return child;
        }

        if (depth < max_depth) {
            if (auto found = find_named(child, name, depth + 1, max_depth); found != nullptr) {
                return found;
            }
        }

        child = call_link(child, "get_Next");
    }

    return nullptr;
}

SF6DisplayFix::Ref make_ref(Obj o) { return SF6DisplayFix::Ref{(sdk::ManagedObject*)o}; }

Obj gui_view(REComponent* el, Obj* gui_out = nullptr) {
    auto go = el->get_game_object();

    if (go == nullptr || go->get_transform() == nullptr) {
        return nullptr;
    }

    auto gui = go->get_transform()->find<REComponent>("via.gui.GUI");

    if (gui == nullptr) {
        return nullptr;
    }

    if (gui_out != nullptr) {
        *gui_out = gui;
    }

    return call_obj(gui, "get_View");
}

SF6DisplayFix* g_instance{nullptr};
}

std::shared_ptr<SF6DisplayFix>& SF6DisplayFix::get() {
    static auto mod = std::make_shared<SF6DisplayFix>();
    g_instance = mod.get();
    return mod;
}

void SF6DisplayFix::on_config_load(const utility::Config& cfg) {
    for (IModValue& option : m_options) {
        option.config_load(cfg);
    }
}

void SF6DisplayFix::on_config_save(utility::Config& cfg) {
    for (IModValue& option : m_options) {
        option.config_save(cfg);
    }
}

template <typename Fn>
void SF6DisplayFix::guard(Feature f, Fn&& fn) {
    auto& err = m_errors[(size_t)f];

    if (!err.empty()) {
        return;
    }

    try {
        fn();
    } catch (const std::exception& e) {
        err = e.what();
        spdlog::error("[SF6DisplayFix] feature {} stopped: {}", (int)f, err);
    } catch (...) {
        err = "unknown exception";
        spdlog::error("[SF6DisplayFix] feature {} stopped: unknown exception", (int)f);
    }
}

bool SF6DisplayFix::enabled(Feature f) const {
    switch (f) {
    case Feature::FADE: return m_fade_fix->value();
    case Feature::CONNECTION: return m_connection_fix->value();
    case Feature::MENUS: return m_menus_fix->value();
    case Feature::CAPTURE: return m_capture_fix->value();
    case Feature::CURSOR: return m_cursor_fix->value();
    case Feature::DISPLAY: return m_display_fix->value();
    case Feature::PHOTON: return m_photon_fix->value();
    default: return false;
    }
}

SF6DisplayFix::Layout SF6DisplayFix::compute_layout(float w, float h) const {
    Layout l{};
    l.canvas = (std::max)(1920.0f, 1080.0f * w / h);
    l.wide = l.canvas + 4.0f;
    l.bg_h = std::floor(1080.0f * l.wide / 1920.0f + 0.5f);
    l.shadow_x = l.wide / 2.0f;
    l.shadow_k = l.canvas / 1920.0f;
    l.vs_shift = (l.canvas - 1920.0f) / 2.0f;
    l.fade_k = (std::max)(1.0f, l.canvas / 2580.0f);
    return l;
}

// ---------------------------------------------------------------------------------------------
// Frame

void SF6DisplayFix::on_frame() {
    if (!sdk::GameIdentity::get().is_sf6()) {
        return;
    }

    std::scoped_lock _{m_mtx};
    ++m_frame;

    const auto& io = ImGui::GetIO();
    m_display_w = io.DisplaySize.x;
    m_display_h = io.DisplaySize.y;
    m_mouse_x = io.MousePos.x;

    // Game image size (the scene), not the window: with a 16:9 resolution on a wider
    // borderless window the game shows gray side bars and its UI stays 16:9.
    float w = 0.0f, h = 0.0f;

    try {
        if (auto view = sdk::get_main_view(); view != nullptr) {
            const auto s = get_size(view);
            w = s.w;
            h = s.h;
        }
    } catch (...) {
    }

    if (!(w > 0.0f && h > 0.0f)) {
        w = m_display_w;
        h = m_display_h;
    }

    m_scene_ready = w > 0.0f && h > 0.0f;

    if (!m_scene_ready) {
        release_fade();
        return;
    }

    m_scene_w = w;
    m_scene_h = h;

    const auto next = compute_layout(w, h);
    const bool wide = w / h > WIDE_RATIO;

    if (next.fade_k != m_layout.fade_k) {
        release_fade(); // redone with the new size
    }

    if (wide != m_wide || next.canvas != m_layout.canvas) {
        restore_vs_portraits();
    }

    m_layout = next;
    m_wide = wide;

    // Hold the fade only while it is visible.
    if (m_fade_held) {
        try {
            if (get_color(m_fade_held->img.get()).a == 0) {
                release_fade();
            }
        } catch (...) {
            m_fade_held.reset();
        }
    }

    if (!m_fade_fix->value()) {
        release_fade();
    }

    if (!m_wide || !m_capture_fix->value()) {
        restore_capture();
    }

    if (!m_menus_fix->value()) {
        restore_vs_portraits();
    }

    // Drop caches of GUIs that are no longer drawn.
    if (m_frame % 600 == 0) {
        for (auto* cache : {&m_bg_cache, &m_backdrop_cache}) {
            std::erase_if(*cache, [&](const auto& kv) { return m_frame - kv.second.seen > 600; });
        }
    }

    guard(Feature::PHOTON, [&] { photon(false); });
}

void SF6DisplayFix::on_pre_application_entry(void* entry, const char* name, size_t hash) {
    if (name == nullptr || std::strcmp(name, "BeginRendering") != 0 || !sdk::GameIdentity::get().is_sf6()) {
        return;
    }

    // REFramework's Graphics forces the RT component on in its frame callback, so the
    // value is written again right before rendering.
    std::scoped_lock _{m_mtx};
    guard(Feature::PHOTON, [&] { photon(true); });
}

void SF6DisplayFix::on_application_entry(void* entry, const char* name, size_t hash) {
    if (name == nullptr || std::strcmp(name, "LockScene") != 0 || !sdk::GameIdentity::get().is_sf6()) {
        return;
    }

    std::scoped_lock _{m_mtx};

    if (!m_display_hook_tried) {
        m_display_hook_tried = true;
        display_load();
        guard(Feature::DISPLAY, [&] { display_install_hook(); });
    }

    ++m_display_tick;
    // Every 15 calls while native, every 3 otherwise (fast reaction after Options).
    const auto every = m_display_status == DisplayStatus::NATIVE ? 15u : 3u;

    if (m_display_tick % every != 0) {
        return;
    }

    if (!m_display_fix->value()) {
        display_restore();
        m_display_status = DisplayStatus::WAITING;
        return;
    }

    guard(Feature::DISPLAY, [&] { display_update(); });

    if (!m_errors[(size_t)Feature::DISPLAY].empty()) {
        m_display_status = DisplayStatus::ERROR_STOPPED;
    }
}

// ---------------------------------------------------------------------------------------------
// GUI draw

bool SF6DisplayFix::on_pre_gui_draw_element(REComponent* el, void* primitive_context) {
    if (el == nullptr || !sdk::GameIdentity::get().is_sf6()) {
        return true;
    }

    std::scoped_lock _{m_mtx};

    if (!m_scene_ready) {
        return true;
    }

    auto go = el->get_game_object();

    if (go == nullptr) {
        return true;
    }

    std::string id{};

    try {
        id = go->get_name();
    } catch (...) {
        return true;
    }

    const bool wants_fade = id == "fade" && (m_fade_fix->value() || m_connection_fix->value() || m_fade_held);
    const bool wants_wide = m_wide && (m_menus_fix->value() || m_capture_fix->value() || m_cursor_fix->value());

    if (!wants_fade && !wants_wide) {
        return true;
    }

    Obj gui{};
    Obj view{};

    try {
        view = gui_view(el, &gui);
    } catch (...) {
        return true;
    }

    if (view == nullptr) {
        return true;
    }

    if (wants_fade) {
        guard(Feature::FADE, [&] { fade(el, gui, view); });
    }

    if (m_wide) {
        if (m_menus_fix->value()) {
            guard(Feature::MENUS, [&] { menus(el, id, view); });
        }

        if (m_capture_fix->value() && id == "MatchingSetting") {
            guard(Feature::CAPTURE, [&] { capture(view); });
        }

        if (m_cursor_fix->value() && id == "UICursor") {
            guard(Feature::CURSOR, [&] { cursor(el, view); });
        }
    }

    return true;
}

void SF6DisplayFix::on_gui_draw_element(REComponent* el, void* primitive_context) {
    if (el == nullptr || !sdk::GameIdentity::get().is_sf6()) {
        return;
    }

    std::scoped_lock _{m_mtx};

    auto it = m_after_draw.find(el);

    if (it == m_after_draw.end()) {
        return;
    }

    auto restore = std::move(it->second);
    m_after_draw.erase(it);

    // Undo in reverse order of application.
    for (auto r = restore.scales.rbegin(); r != restore.scales.rend(); ++r) {
        try { set_v4(r->first.get(), "set_Scale", r->second); } catch (...) {}
    }

    for (auto r = restore.positions.rbegin(); r != restore.positions.rend(); ++r) {
        try { set_v4(r->first.get(), "set_Position", r->second); } catch (...) {}
    }

    for (auto r = restore.sizes.rbegin(); r != restore.sizes.rend(); ++r) {
        try { set_size(r->first.get(), r->second); } catch (...) {}
    }
}

// ---------------------------------------------------------------------------------------------
// Black fade (any resolution) and connection artwork
//
// The shared black fade (fade > Image, 1920x1080 at X 960) is drawn with its left edge at the
// screen centre, covering only the right half. It is widened to 3600 at X -840 with the view
// scaled 125% horizontally; wider than 21:9 the width grows with the screen. The correction is
// held between draws (loading hitches can present the GUI without the draw callbacks) and
// released when the fade is transparent, for the white connection artwork and on resize.

void SF6DisplayFix::fade(REComponent* el, Obj gui, Obj view) {
    auto img = call_link(view, "get_Child");

    if (img == nullptr || name_of(img) != "Image") {
        return;
    }

    const auto color = get_color(img);
    const bool white = color.r == 255 && color.g == 255 && color.b == 255 &&
                       to_string(invoke(gui, "get_AssetPath").ptr) == CONNECTION_ASSET;

    if (white) {
        release_fade();

        if (m_connection_fix->value()) {
            guard(Feature::CONNECTION, [&] { connection(el, view, img); });
        }

        return;
    }

    if (!m_fade_fix->value()) {
        return;
    }

    auto pos = get_v4(img, "get_Position");

    if (m_fade_held) {
        if (m_fade_held->img.get() == img) {
            const auto held_size = get_size(img);

            if (pos.x == m_fade_held->applied_x && held_size.w == m_fade_held->applied_w) {
                return; // still corrected
            }
        }

        // the game reset the fade: put the saved values back and correct it again
        release_fade();
        pos = get_v4(img, "get_Position");
    }

    if (pos.x != 960.0f || pos.y != 540.0f) {
        return;
    }

    const float width = std::floor(3600.0f * m_layout.fade_k + 0.5f);
    const float height = 1080.0f;

    FadeHold hold{};
    hold.img = make_ref(img);
    hold.view = make_ref(view);
    hold.pos = pos;
    hold.scale = get_v4(view, "get_Scale");

    const auto size = get_size(img);

    if (size.w != width || size.h != height) {
        hold.size = size;
        set_size(img, Sz{width, height});
    }

    auto moved = pos;
    moved.x = pos.x - width / 2.0f;
    set_v4(img, "set_Position", moved);

    // The image size alone did not change the visible edges.
    auto scale = hold.scale;
    scale.x *= 1.25f;
    set_v4(view, "set_Scale", scale);

    hold.applied_x = get_v4(img, "get_Position").x;
    hold.applied_w = get_size(img).w;
    m_fade_held = std::move(hold);
}

void SF6DisplayFix::release_fade() {
    if (!m_fade_held) {
        return;
    }

    auto h = std::move(*m_fade_held);
    m_fade_held.reset();

    try {
        if (h.size) {
            set_size(h.img.get(), *h.size);
        }

        set_v4(h.img.get(), "set_Position", h.pos);
        set_v4(h.view.get(), "set_Scale", h.scale);
    } catch (...) {
    }
}

// The connection artwork is a white-tinted texture on the shared fade GUI. Centered at any
// resolution: the width is 1920 divided by the view's horizontal scale. Only while drawn.
void SF6DisplayFix::connection(REComponent* el, Obj view, Obj img) {
    if (m_after_draw.contains(el)) {
        return;
    }

    const auto pos = get_v4(img, "get_Position");
    const auto size = get_size(img);

    if (pos.x != 960.0f || pos.y != 540.0f || size.w != 1920.0f || size.h != 1080.0f) {
        return;
    }

    auto ret = invoke(view, "get_WorldMatrix");
    float sx{};
    std::memcpy(&sx, ret.bytes.data(), sizeof(float));

    if (!(sx >= 0.3f && sx <= 1.01f)) {
        return;
    }

    const float width = std::floor(1920.0f / sx + 0.5f);
    auto& restore = after_draw(el);

    if (width != 1920.0f) {
        restore.sizes.emplace_back(make_ref(img), size);
        set_size(img, Sz{width, 1080.0f});
    }

    auto target = pos;
    target.x = 960.0f - width / 2.0f;
    restore.positions.emplace_back(make_ref(img), pos);
    set_v4(img, "set_Position", target);
}

// ---------------------------------------------------------------------------------------------
// Ultrawide menus: menu art that stops at the 16:9 band. Sizes come from the game image: the UI
// canvas is 1080 units high, so its visible width is 1080 * width / height, plus two units of
// bleed per side.

void SF6DisplayFix::menus(REComponent* el, const std::string& id, Obj view) {
    const auto& l = m_layout;

    if (id == "UIFlowFGTitleVisual") {
        // Fighting Ground title gradient: c_main > c_grad > e_rect_black / e_tex_black_B / e_tex_black_T (2200 wide).
        auto grad = child_named(child_named(view, "c_main"), "c_grad");

        if (grad == nullptr) {
            return;
        }

        auto item = call_link(grad, "get_Child");

        for (int i = 0; i < 16 && item != nullptr; ++i) {
            const auto n = name_of(item);

            if (n == "e_rect_black" || n == "e_tex_black_B" || n == "e_tex_black_T") {
                const auto size = get_size(item);

                if (size.w == 2200.0f && l.wide > size.w) {
                    after_draw(el).sizes.emplace_back(make_ref(item), size);
                    set_size(item, Sz{l.wide, size.h});
                }
            }

            item = call_link(item, "get_Next");
        }

        return; // the title GUI has no menu art or backdrop to widen
    }

    if (id == "GUI_FacialEmote_RTT") {
        // VS screen portraits: c_main > e_mat_left (top-left at X 0) and e_tex_right (top-right at X 1920).
        // Persistent while the GUI exists, because a Material ignores changes made only during the draw.
        if (l.vs_shift >= 1.0f) {
            if (auto main = child_named(view, "c_main"); main != nullptr) {
                const std::array<std::pair<std::string_view, float>, 2> targets{{{"e_mat_left", 0.0f}, {"e_tex_right", 1920.0f}}};

                for (const auto& [name, base] : targets) {
                    auto item = child_named(main, name);

                    if (item == nullptr) {
                        continue;
                    }

                    auto pos = get_v4(item, "get_Position");

                    if (std::abs(pos.x - base) < 1.0f) {
                        m_vs_saved.emplace_back(make_ref(item), base);
                        pos.x = base == 0.0f ? -l.vs_shift : 1920.0f + l.vs_shift;
                        set_v4(item, "set_Position", pos);
                    }
                }
            }
        }
    }

    if (id == "UIFlowSelectFighterInformation") {
        // Character select side shadows: c_main > p_Group_0_h > e_tex_shadowL/R at X -960/+960.
        if (auto group = child_named(child_named(view, "c_main"), "p_Group_0_h"); group != nullptr) {
            const std::array<std::pair<std::string_view, float>, 2> sides{{{"e_tex_shadowL", -1.0f}, {"e_tex_shadowR", 1.0f}}};

            for (const auto& [name, side] : sides) {
                auto tex = child_named(group, name);

                if (tex == nullptr) {
                    continue;
                }

                auto pos = get_v4(tex, "get_Position");
                const auto size = get_size(tex);

                if (std::abs(pos.x - 960.0f * side) < 1.0f) {
                    auto& restore = after_draw(el);
                    restore.positions.emplace_back(make_ref(tex), pos);
                    restore.sizes.emplace_back(make_ref(tex), size);
                    pos.x = l.shadow_x * side;
                    set_v4(tex, "set_Position", pos);
                    set_size(tex, Sz{size.w * l.shadow_k, size.h});
                }
            }
        }
    }

    if (id == "fade") {
        return;
    }

    const auto stagger = ((uintptr_t)el / 16) % 60;

    // Menu art backgrounds: c_main > c_bg > e_bg_tex (centered) and
    // c_bg > c_effects > c_plane_N > Effect2DTexture (top-left). Zoomed uniformly to the screen width.
    {
        auto& cache = m_bg_cache[el];
        cache.seen = m_frame;

        if (m_frame >= cache.until) {
            cache.items.clear();
            cache.until = m_frame + 120 + stagger;

            if (auto bg = child_named(child_named(view, "c_main"), "c_bg"); bg != nullptr) {
                if (auto tex = child_named(bg, "e_bg_tex"); tex != nullptr) {
                    cache.items.emplace_back(make_ref(tex), false);
                }

                auto effects = child_named(bg, "c_effects");
                auto plane = effects != nullptr ? call_link(effects, "get_Child") : nullptr;

                for (int i = 0; i < 8 && plane != nullptr; ++i) {
                    auto item = call_link(plane, "get_Child");

                    for (int j = 0; j < 8 && item != nullptr; ++j) {
                        if (type_name(item) == "via.gui.Effect2DTexture") {
                            cache.items.emplace_back(make_ref(item), true);
                        }

                        item = call_link(item, "get_Next");
                    }

                    plane = call_link(plane, "get_Next");
                }
            }
        }

        for (const auto& [ref, top_left] : cache.items) {
            auto item = ref.get();
            const auto size = get_size(item);

            if (size.w != 1920.0f || size.h != 1080.0f) {
                continue;
            }

            auto& restore = after_draw(el);
            const auto pos = get_v4(item, "get_Position");
            restore.sizes.emplace_back(ref, size);
            restore.positions.emplace_back(ref, pos);
            set_size(item, Sz{l.wide, l.bg_h});

            if (top_left) {
                auto moved = pos;
                moved.x = pos.x - (l.wide - 1920.0f) / 2.0f;
                moved.y = pos.y - (l.bg_h - 1080.0f) / 2.0f;
                set_v4(item, "set_Position", moved);
            }
        }
    }

    // Full-screen dim backdrops: any black 1920x1080 Rect up to depth 4 of a GUI (pause menu,
    // dialogs, matching dialogs). Widened only while drawn.
    {
        auto& cache = m_backdrop_cache[el];
        cache.seen = m_frame;

        if (m_frame >= cache.until) {
            cache.items.clear();
            cache.until = m_frame + 120 + stagger;
            int visited = 0;

            const auto walk = [&](auto&& self, Obj o, int depth) -> void {
                auto child = call_link(o, "get_Child");

                while (child != nullptr && visited < 400) {
                    ++visited;

                    if (type_name(child) == "via.gui.Rect") {
                        cache.items.emplace_back(make_ref(child), false);
                    } else if (depth < 4) {
                        self(self, child, depth + 1);
                    }

                    child = call_link(child, "get_Next");
                }
            };

            walk(walk, view, 1);
        }

        for (const auto& [ref, unused] : cache.items) {
            auto rect = ref.get();
            const auto size = get_size(rect);

            if (size.w != 1920.0f || size.h != 1080.0f) {
                continue;
            }

            const auto c = get_color(rect);

            if (c.r != 0 || c.g != 0 || c.b != 0) {
                continue;
            }

            after_draw(el).sizes.emplace_back(ref, size);
            set_size(rect, Sz{l.wide, size.h});
        }
    }
}

void SF6DisplayFix::restore_vs_portraits() {
    for (auto& [ref, base] : m_vs_saved) {
        try {
            auto pos = get_v4(ref.get(), "get_Position");
            pos.x = base;
            set_v4(ref.get(), "set_Position", pos);
        } catch (...) {
        }
    }

    m_vs_saved.clear();
}

// ---------------------------------------------------------------------------------------------
// Character preview in Battle Settings: MatchingSetting > p_BattleSettingFighterCapture_ >
// e_texture_rtt (a Material) looks stretched. Scaling the parent panel persistently restores its
// proportions. Calibrated at 3440x1440 and scaled to the current aspect as
// scale^(ln r / ln 1.344), r = aspect / (16:9). The character centre is kept.

void SF6DisplayFix::capture(Obj view) {
    auto panel = find_named(view, "p_BattleSettingFighterCapture_", 1, 3);

    if (panel == nullptr) {
        return;
    }

    auto rtt = find_named(panel, "e_texture_rtt", 1, 3);

    if (!m_capture_saved || m_capture_saved->panel.get() != panel) {
        restore_capture();
        m_capture_saved = CaptureSaved{make_ref(panel), get_v4(panel, "get_Scale"), get_v4(panel, "get_Position")};
    }

    static const float reference = std::log((3440.0f / 1440.0f) / (16.0f / 9.0f));
    const float power = std::log((m_scene_w / m_scene_h) / (16.0f / 9.0f)) / reference;
    const float sx = std::pow(m_capture_width->value() * m_capture_overall->value(), power);
    const float sy = std::pow(m_capture_height->value() * m_capture_overall->value(), power);

    auto sc = get_v4(panel, "get_Scale");
    const auto& saved = *m_capture_saved;

    if (std::abs(sc.x - saved.scale.x * sx) <= 0.001f && std::abs(sc.y - saved.scale.y * sy) <= 0.001f) {
        return;
    }

    sc.x = saved.scale.x * sx;
    sc.y = saved.scale.y * sy;
    set_v4(panel, "set_Scale", sc);

    float ex = 1437.0f, ey = 605.0f;

    if (rtt != nullptr) {
        const auto ep = get_v4(rtt, "get_Position");
        ex = ep.x;
        ey = ep.y;
    }

    auto p = get_v4(panel, "get_Position");
    p.x = saved.pos.x + ex * (1.0f - sx);
    p.y = saved.pos.y + ey * (1.0f - sy);
    set_v4(panel, "set_Position", p);
}

void SF6DisplayFix::restore_capture() {
    if (!m_capture_saved) {
        return;
    }

    auto saved = std::move(*m_capture_saved);
    m_capture_saved.reset();

    try {
        set_v4(saved.panel.get(), "set_Scale", saved.scale);
        set_v4(saved.panel.get(), "set_Position", saved.pos);
    } catch (...) {
    }
}

// ---------------------------------------------------------------------------------------------
// Mouse cursor: UICursor maps the mouse into the 16:9 band (c_main at X 246, horizontal scale
// ~0.744). During the UICursor draw only, FreeCursor is moved under the real mouse.

void SF6DisplayFix::cursor(REComponent* el, Obj view) {
    if (m_display_w <= 0.0f) {
        return;
    }

    auto main = find_named(view, "c_main", 1, 4);
    auto cur = main != nullptr ? find_named(main, "FreeCursor", 1, 4) : nullptr;

    if (cur == nullptr) {
        return;
    }

    if (auto it = m_after_draw.find(el); it != m_after_draw.end()) {
        for (const auto& [ref, unused] : it->second.positions) {
            if (ref.get() == cur) {
                return; // already moved for this draw
            }
        }
    }

    const auto mg = get_v4(main, "get_GlobalPosition");
    const auto cg = get_v4(cur, "get_GlobalPosition");
    auto lp = get_v4(cur, "get_Position");

    const float width = 1080.0f * m_scene_w / m_scene_h;
    float k = 1920.0f / width;

    if (std::abs(lp.x) > 50.0f) {
        const float m = (cg.x - mg.x) / lp.x;

        if (m > 0.2f && m < 3.0f) {
            k = m;
        }
    }

    const float nx = std::clamp(m_mouse_x / m_display_w, 0.0f, 1.0f);
    const float target = nx * 1920.0f;

    after_draw(el).positions.emplace_back(make_ref(cur), lp);
    lp.x = (target - mg.x) / k;
    set_v4(cur, "set_Position", lp);
}

// ---------------------------------------------------------------------------------------------
// Battle cinematic camera (Super Arts / Critical Arts): gBattle.Game.mcCamera.camera_exec.

bool SF6DisplayFix::in_cinematic() const {
    static auto gb = sdk::find_type_definition("gBattle");
    static auto game_field = gb != nullptr ? gb->get_field("Game") : nullptr;

    if (game_field == nullptr) {
        return false;
    }

    auto game = *(Obj*)game_field->get_data_raw(nullptr, false);

    if (game == nullptr) {
        return false;
    }

    auto camera = sdk::get_object_field<Obj>(game, "mcCamera", false);

    if (camera == nullptr || *camera == nullptr) {
        return false;
    }

    auto exec = sdk::get_object_field<bool>(*camera, "camera_exec", false);
    return exec != nullptr && *exec;
}

// ---------------------------------------------------------------------------------------------
// Super Art lighting: with Screen Space Photon Mapping the fighters turn dark grey during Super
// Art / Critical Art cinematics. Ray tracing is turned off only while the battle's cinematic
// camera runs (gBattle.Game.mcCamera.camera_exec).

void SF6DisplayFix::photon(bool render_stage) {
    constexpr int32_t SCREEN_SPACE_PHOTON_MAPPING = 4;

    if (!m_photon_fix->value()) {
        restore_photon();
        return;
    }

    Obj rt{};

    if (in_cinematic()) {
        auto camera = sdk::get_primary_camera();
        auto go = camera != nullptr ? camera->get_game_object() : nullptr;

        if (go != nullptr && go->get_transform() != nullptr) {
            rt = go->get_transform()->find<REComponent>("via.render.ExperimentalRayTrace");
        }
    }

    if (rt == nullptr || (int32_t)invoke(rt, "get_RaytracingMode").dword != SCREEN_SPACE_PHOTON_MAPPING) {
        restore_photon();
        return;
    }

    if (m_photon_off && m_photon_off.get() != rt) {
        restore_photon();
    }

    if (!m_photon_off) {
        if (!call_bool(rt, "get_Enabled")) {
            return; // someone else turned RT off
        }

        m_photon_off = make_ref(rt);
    }

    if (call_bool(rt, "get_Enabled")) {
        invoke<1>(rt, "set_Enabled", {(void*)(intptr_t)false});
    }
}

void SF6DisplayFix::restore_photon() {
    if (!m_photon_off) {
        return;
    }

    auto rt = std::move(m_photon_off);
    m_photon_off = {};

    try {
        invoke<1>(rt.get(), "set_Enabled", {(void*)(intptr_t)true});
    } catch (...) {
    }
}

// ---------------------------------------------------------------------------------------------
// Native resolution keeper (borderless window). The game sometimes falls back to a 16:9 display
// mode of the same height as the window (2560x1440 on a 3440x1440 window, every time Options is
// closed). The request is rewritten to the native mode, and the native mode is restored if the
// game still ends up on the fallback.

namespace {
constexpr int32_t WINDOW_MODE_BORDERLESS = 2;

sdk::RETypeDefinition* renderer_type() {
    static auto t = sdk::find_type_definition("via.render.Renderer");
    return t;
}

void* renderer() { return sdk::get_native_singleton<void>("via.render.Renderer"); }

uint32_t display_count() { return invoke_t(renderer_type(), renderer(), "getDisplayModeCount").dword; }
bool borderless() { return (int32_t)invoke_t(renderer_type(), renderer(), "get_WindowMode").dword == WINDOW_MODE_BORDERLESS; }
uint32_t display_mode() { return invoke_t(renderer_type(), renderer(), "get_FullScreenDisplayMode").dword; }
void set_display_mode(uint32_t mode) { invoke_t<1>(renderer_type(), renderer(), "set_FullScreenDisplayMode", {(void*)(uintptr_t)mode}); }

bool wider(const Sz& s) { return s.h > 0.0f && s.w / s.h > WIDE_RATIO; }

// A 16:9 mode with the same height as the window: the fallback this fix undoes.
bool fallback(const std::optional<Sz>& size, const Sz& win) {
    return size && size->h == win.h && std::abs(size->w - win.h * 16.0f / 9.0f) <= 2.0f;
}

std::string mode_key(const Sz& win, uint32_t count) {
    return std::to_string((int)win.w) + "x" + std::to_string((int)win.h) + "@" + std::to_string(count);
}

std::optional<Sz> parse_size(const std::string& s) {
    // SF6 returns text such as "3440x1440 84.96Hz  P"
    int w = 0, h = 0;

    for (size_t i = 0; i < s.size(); ++i) {
        if (!std::isdigit((unsigned char)s[i])) {
            continue;
        }

        if (std::sscanf(s.c_str() + i, "%d x %d", &w, &h) == 2 || std::sscanf(s.c_str() + i, "%dX%d", &w, &h) == 2) {
            return Sz{(float)w, (float)h};
        }

        break;
    }

    return std::nullopt;
}

std::filesystem::path learned_path() {
    return REFramework::get_persistent_dir() / "reframework" / "data" / "sf6_display_fix.json";
}
}

void SF6DisplayFix::display_load() {
    if (m_display_loaded) {
        return;
    }

    m_display_loaded = true;

    try {
        std::ifstream f{learned_path()};

        if (!f) {
            return;
        }

        auto j = nlohmann::json::parse(f);

        for (auto& [k, v] : j.value("native", nlohmann::json::object()).items()) {
            m_learned_native[k] = v.get<uint32_t>();
        }

        for (auto& [k, v] : j.value("sizes", nlohmann::json::object()).items()) {
            m_learned_sizes[k] = Sz{v.at(0).get<float>(), v.at(1).get<float>()};
        }
    } catch (...) {
    }
}

void SF6DisplayFix::display_save() {
    try {
        nlohmann::json j{};
        j["native"] = nlohmann::json::object();
        j["sizes"] = nlohmann::json::object();

        for (auto& [k, v] : m_learned_native) {
            j["native"][k] = v;
        }

        for (auto& [k, v] : m_learned_sizes) {
            j["sizes"][k] = {v.w, v.h};
        }

        std::filesystem::create_directories(learned_path().parent_path());
        std::ofstream{learned_path()} << j.dump(1);
    } catch (...) {
    }
}

void SF6DisplayFix::display_discover(uint32_t count) {
    if (m_discovered.contains(count)) {
        return;
    }

    auto& sizes = m_discovered[count];
    auto t = renderer_type();

    if (t == nullptr) {
        return;
    }

    sdk::REMethodDefinition* width_m{};
    sdk::REMethodDefinition* height_m{};
    sdk::REMethodDefinition* struct_m{};

    for (auto& m : t->get_methods()) {
        const std::string name{m.get_name()};

        if (name.find("DisplayMode") == std::string::npos || name.starts_with("set") || m.get_num_params() != 1) {
            continue;
        }

        if (name.find("Width") != std::string::npos) {
            width_m = width_m != nullptr ? width_m : &m;
        } else if (name.find("Height") != std::string::npos) {
            height_m = height_m != nullptr ? height_m : &m;
        } else if (name.find("Count") == std::string::npos) {
            struct_m = struct_m != nullptr ? struct_m : &m;
        }
    }

    for (uint32_t i = 0; i < count; ++i) {
        std::optional<Sz> s{};

        try {
            std::array<void*, 1> args{(void*)(uintptr_t)i};

            if (width_m != nullptr && height_m != nullptr) {
                const auto w = width_m->invoke(renderer(), std::span<void*>(args)).dword;
                const auto h = height_m->invoke(renderer(), std::span<void*>(args)).dword;
                s = Sz{(float)w, (float)h};
            } else if (struct_m != nullptr) {
                const auto ret_t = struct_m->get_return_type();
                const auto ret = struct_m->invoke(renderer(), std::span<void*>(args));

                if (ret_t != nullptr && ret_t->get_full_name() == "System.String") {
                    s = parse_size(to_string(ret.ptr));
                } else if (ret_t != nullptr && ret_t->get_full_name() == "via.Size") {
                    Sz v{};
                    std::memcpy(&v, ret.bytes.data(), sizeof(Sz));
                    s = v;
                }
            }
        } catch (...) {
        }

        if (s && s->w > 0.0f && s->h > 0.0f) {
            sizes[i] = *s;
        }
    }
}

std::optional<Sz> SF6DisplayFix::display_mode_size(uint32_t index, uint32_t count) {
    const auto key = std::to_string(count) + ":" + std::to_string(index);

    if (auto it = m_learned_sizes.find(key); it != m_learned_sizes.end()) {
        return it->second;
    }

    display_discover(count);
    auto& sizes = m_discovered[count];

    if (auto it = sizes.find(index); it != sizes.end()) {
        return it->second;
    }

    return std::nullopt;
}

// Native display mode for a window: override > learned > discovered (last match).
std::optional<uint32_t> SF6DisplayFix::display_native(const Sz& win, uint32_t count) {
    if (m_display_override->value() >= 0) {
        m_display_native_source = "override";
        return (uint32_t)m_display_override->value();
    }

    if (auto it = m_learned_native.find(mode_key(win, count)); it != m_learned_native.end()) {
        m_display_native_source = "learned";
        return it->second;
    }

    display_discover(count);
    std::optional<uint32_t> best{};

    for (const auto& [i, s] : m_discovered[count]) {
        if (s.w == win.w && s.h == win.h && (!best || i > *best)) {
            best = i;
        }
    }

    if (best) {
        m_display_native_source = "discovered";
    }

    return best;
}

void SF6DisplayFix::set_display_mode_hook(void* ctx, uintptr_t value) {
    auto original = g_instance->m_display_hook->get_original<decltype(set_display_mode_hook)>();
    original(ctx, display_rewrite(value));
}

void SF6DisplayFix::set_display_mode_hook_instance(void* ctx, void* obj, uintptr_t value) {
    auto original = g_instance->m_display_hook->get_original<decltype(set_display_mode_hook_instance)>();
    original(ctx, obj, display_rewrite(value));
}

uintptr_t SF6DisplayFix::display_rewrite(uintptr_t value) {
    auto self = g_instance;

    // Intercept: when the game asks for the 16:9 fallback mode on a wider borderless window,
    // ask for the native mode instead, so the narrow scene is never shown.
    try {
        std::unique_lock lock{self->m_mtx, std::try_to_lock};

        if (lock.owns_lock() && !self->m_display_allow_any && self->m_display_fix->value() &&
            self->m_errors[(size_t)Feature::DISPLAY].empty() && borderless()) {
            const uint32_t requested = (uint32_t)(value & 0xFFFFFFFF);

            if (auto view = sdk::get_main_view(); view != nullptr) {
                const auto ret = invoke(view, "get_WindowSize");
                Sz win{};
                std::memcpy(&win, ret.bytes.data(), sizeof(Sz));

                if (wider(win)) {
                    const auto count = display_count();
                    const auto nat = self->display_native(win, count);

                    if (nat && requested != *nat && fallback(self->display_mode_size(requested, count), win)) {
                        value = *nat;
                        ++self->m_display_rewrites;
                        self->m_display_owned = true;
                        self->m_display_replaced = requested;
                    }
                }
            }
        }
    } catch (...) {
    }

    return value;
}

void SF6DisplayFix::display_install_hook() {
    auto t = renderer_type();
    auto m = t != nullptr ? t->get_method("set_FullScreenDisplayMode") : nullptr;

    if (m == nullptr || m->get_function() == nullptr) {
        throw std::runtime_error("set_FullScreenDisplayMode not found");
    }

    const auto destination = m->is_static() ? (uintptr_t)&set_display_mode_hook : (uintptr_t)&set_display_mode_hook_instance;
    m_display_hook = std::make_unique<FunctionHook>((uintptr_t)m->get_function(), destination);

    if (!m_display_hook->create()) {
        m_display_hook.reset();
        throw std::runtime_error("could not hook set_FullScreenDisplayMode");
    }
}

void SF6DisplayFix::display_restore() {
    if (!m_display_owned || !m_display_replaced) {
        return;
    }

    m_display_owned = false;

    try {
        if (borderless()) {
            m_display_allow_any = true;
            set_display_mode(*m_display_replaced);
            m_display_allow_any = false;
        }
    } catch (...) {
        m_display_allow_any = false;
    }

    m_display_replaced.reset();
}

void SF6DisplayFix::display_update() {
    auto view = sdk::get_main_view();

    if (view == nullptr || !borderless()) {
        m_display_stable = m_display_misses = 0;
        m_display_status = DisplayStatus::WAITING;
        return;
    }

    Sz scene{}, win{};
    {
        const auto ret = invoke(view, "get_Size");
        std::memcpy(&scene, ret.bytes.data(), sizeof(Sz));
    }
    {
        const auto ret = invoke(view, "get_WindowSize");
        std::memcpy(&win, ret.bytes.data(), sizeof(Sz));
    }

    const auto profile = display_mode();
    const auto count = display_count();
    m_display_profile = profile;

    // Learn what each mode produces (only after two equal readings, so a change in progress is not recorded).
    const auto obs = std::to_string(profile) + ":" + std::to_string((int)scene.w) + "x" + std::to_string((int)scene.h);
    const bool same = obs == m_display_last_obs;
    m_display_last_obs = obs;

    if (same && scene.w > 0.0f && scene.h > 0.0f) {
        const auto key = std::to_string(count) + ":" + std::to_string(profile);
        auto it = m_learned_sizes.find(key);

        if (it == m_learned_sizes.end() || it->second.w != scene.w || it->second.h != scene.h) {
            m_learned_sizes[key] = scene;
            display_save();
        }
    }

    if (!wider(win)) {
        m_display_stable = m_display_misses = 0;
        m_display_status = DisplayStatus::NOT_WIDE;
        return;
    }

    if (scene.w == win.w && scene.h == win.h) {
        m_display_misses = 0;
        ++m_display_stable;
        const auto key = mode_key(win, count);

        if (same) {
            auto it = m_learned_native.find(key);

            if (it == m_learned_native.end() || it->second != profile) {
                m_learned_native[key] = profile;
                display_save();
            }
        }

        // A write that reached native counts as success (closing Options resets the mode).
        if (m_display_stable >= 3) {
            m_display_attempts = 0;
        }

        m_display_status = DisplayStatus::NATIVE;
        return;
    }

    m_display_stable = 0;
    const auto nat = display_native(win, count);
    m_display_native_mode = nat;

    if (!nat) {
        m_display_misses = 0;
        m_display_status = DisplayStatus::UNKNOWN_NATIVE;
        return;
    }

    if (!fallback(scene, win)) {
        m_display_misses = 0;
        m_display_status = DisplayStatus::OTHER_RESOLUTION;
        return;
    }

    if (profile != *nat) {
        m_display_owned = false;
    }

    ++m_display_misses;

    if (m_display_tick < m_display_next_try) {
        m_display_status = DisplayStatus::SETTLING;
        return;
    }

    if (m_display_attempts >= 3) {
        m_display_status = DisplayStatus::PAUSED;
        return;
    }

    if (m_display_misses < 2) {
        m_display_status = DisplayStatus::CHECKING;
        return;
    }

    m_display_allow_any = true;
    set_display_mode(*nat);
    m_display_allow_any = false;

    if (profile != *nat) {
        m_display_owned = true;
        m_display_replaced = profile;
    }

    ++m_display_attempts;
    m_display_misses = 0;
    m_display_next_try = m_display_tick + 60;
    m_display_status = DisplayStatus::APPLYING;
}

// ---------------------------------------------------------------------------------------------
// UI

void SF6DisplayFix::on_draw_ui() {
    if (!sdk::GameIdentity::get().is_sf6()) {
        return;
    }

    ImGui::SetNextItemOpen(false, ImGuiCond_::ImGuiCond_FirstUseEver);

    if (!ImGui::CollapsingHeader("SF6 Display Fix")) {
        return;
    }

    std::scoped_lock _{m_mtx};

    ImGui::TextWrapped("Game image: %.0fx%.0f (%s)", m_scene_w, m_scene_h, m_wide ? "ultrawide" : "16:9");

    m_fade_fix->draw("Fade fix (any resolution)");
    m_connection_fix->draw("Centered boot logo (any resolution)");
    m_photon_fix->draw("Super Art lighting with Screen Space Photon Mapping");
    ImGui::Separator();
    ImGui::TextWrapped("Ultrawide only (do nothing at 16:9):");
    m_display_fix->draw("Keep native resolution (borderless)");
    m_menus_fix->draw("Full-width menus");
    m_capture_fix->draw("Undistorted character preview");
    m_cursor_fix->draw("Mouse cursor follows the mouse");

    if (ImGui::TreeNode("Native resolution")) {
        static const char* statuses[] = {"waiting", "not wide", "native", "unknown native mode", "other resolution",
                                         "settling", "paused", "checking", "applying", "stopped after error"};
        ImGui::Text("Status: %s, mode %u, rewrites %u", statuses[(size_t)m_display_status], m_display_profile, m_display_rewrites);

        if (m_display_native_mode) {
            ImGui::Text("Native mode: %u (%s)", *m_display_native_mode, m_display_native_source.c_str());
        }

        m_display_override->draw("Native mode override (-1 = auto)");
        ImGui::TextWrapped("Override: DisplayModeN in the game's config.ini matching your window.");
        ImGui::TreePop();
    }

    if (ImGui::TreeNode("Character preview")) {
        m_capture_width->draw("Width");
        m_capture_height->draw("Height");
        m_capture_overall->draw("Overall size");

        if (ImGui::Button("Calibrated defaults")) {
            m_capture_width->value() = 1.2f;
            m_capture_height->value() = 1.0f;
            m_capture_overall->value() = 0.73f;
        }

        ImGui::SameLine();

        if (ImGui::Button("Original (1.000)")) {
            m_capture_width->value() = 1.0f;
            m_capture_height->value() = 1.0f;
            m_capture_overall->value() = 1.0f;
        }

        ImGui::TreePop();
    }

    bool any_error = false;
    static const char* names[] = {"fade", "boot logo", "menus", "character preview", "cursor", "native resolution", "Super Art lighting"};

    for (size_t i = 0; i < m_errors.size(); ++i) {
        if (!m_errors[i].empty()) {
            ImGui::TextColored({1.0f, 0.4f, 0.4f, 1.0f}, "%s stopped: %s", names[i], m_errors[i].c_str());
            any_error = true;
        }
    }

    if (any_error && ImGui::Button("Retry stopped fixes")) {
        for (auto& e : m_errors) {
            e.clear();
        }
    }
}
