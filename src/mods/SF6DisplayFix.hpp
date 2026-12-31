#pragma once

// Street Fighter 6 display fixes, ported from the "SF6 Display Fix" Lua scripts:
// black fade, connection artwork, ultrawide menus, character preview, mouse cursor,
// native resolution keeper and Super Art lighting with Screen Space Photon Mapping.
// Visual only. Ultrawide fixes do nothing when the game image is 16:9.

#include <array>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include <sdk/intrusive_ptr.hpp>
#include <sdk/ManagedObject.hpp>
#include <utility/FunctionHook.hpp>

#include "Mod.hpp"

class REComponent;

class SF6DisplayFix : public Mod {
public:
    static std::shared_ptr<SF6DisplayFix>& get();

    std::string_view get_name() const override { return "SF6DisplayFix"; }

    void on_config_load(const utility::Config& cfg) override;
    void on_config_save(utility::Config& cfg) override;

    void on_frame() override;
    void on_draw_ui() override;

    void on_pre_application_entry(void* entry, const char* name, size_t hash) override;
    void on_application_entry(void* entry, const char* name, size_t hash) override;

    bool on_pre_gui_draw_element(REComponent* gui_element, void* primitive_context) override;
    void on_gui_draw_element(REComponent* gui_element, void* primitive_context) override;

public:
    struct V4 { float x{}, y{}, z{}, w{}; };
    struct Sz { float w{}, h{}; };
    using Ref = sdk::intrusive_ptr<sdk::ManagedObject>;

private:
    enum class Feature : uint8_t { FADE, CONNECTION, MENUS, CAPTURE, CURSOR, DISPLAY, PHOTON, COUNT };

    struct Restore {
        std::vector<std::pair<Ref, Sz>> sizes{};
        std::vector<std::pair<Ref, V4>> positions{};
        std::vector<std::pair<Ref, V4>> scales{};
    };

    struct FadeHold {
        Ref img{};
        Ref view{};
        V4 pos{};
        V4 scale{};
        std::optional<Sz> size{};
        float applied_x{};
        float applied_w{};
    };

    struct CachedList {
        std::vector<std::pair<Ref, bool>> items{};
        uint64_t until{};
        uint64_t seen{};
    };

    struct CaptureSaved {
        Ref panel{};
        V4 scale{};
        V4 pos{};
    };

    struct Layout {
        float canvas{1920.0f};
        float wide{1924.0f};
        float bg_h{1082.0f};
        float shadow_x{962.0f};
        float shadow_k{1.0f};
        float vs_shift{0.0f};
        float fade_k{1.0f};
    };

    enum class DisplayStatus : uint8_t { WAITING, NOT_WIDE, NATIVE, UNKNOWN_NATIVE, OTHER_RESOLUTION, SETTLING, PAUSED, CHECKING, APPLYING, ERROR_STOPPED };

    template <typename Fn> void guard(Feature f, Fn&& fn);
    bool enabled(Feature f) const;

    // features
    void fade(REComponent* el, ::REManagedObject* gui, ::REManagedObject* view);
    void connection(REComponent* el, ::REManagedObject* view, ::REManagedObject* img);
    void release_fade();
    void menus(REComponent* el, const std::string& id, ::REManagedObject* view);
    void restore_vs_portraits();
    void capture(::REManagedObject* view);
    void restore_capture();
    void cursor(REComponent* el, ::REManagedObject* view);
    bool in_cinematic() const;
    void photon(bool render_stage);
    void restore_photon();

    // native resolution keeper
    void display_install_hook();
    void display_update();
    std::optional<uint32_t> display_native(const Sz& win, uint32_t count);
    std::optional<Sz> display_mode_size(uint32_t index, uint32_t count);
    void display_discover(uint32_t count);
    void display_load();
    void display_save();
    void display_restore();
    static void set_display_mode_hook(void* ctx, uintptr_t value);
    static void set_display_mode_hook_instance(void* ctx, void* obj, uintptr_t value);
    static uintptr_t display_rewrite(uintptr_t value);

    Layout compute_layout(float w, float h) const;
    Restore& after_draw(REComponent* el) { return m_after_draw[el]; }

private:
    std::recursive_mutex m_mtx{};

    const ModToggle::Ptr m_fade_fix{ ModToggle::create(generate_name("FadeFix"), true) };
    const ModToggle::Ptr m_connection_fix{ ModToggle::create(generate_name("ConnectionFix"), true) };
    const ModToggle::Ptr m_menus_fix{ ModToggle::create(generate_name("UltrawideMenus"), true) };
    const ModToggle::Ptr m_capture_fix{ ModToggle::create(generate_name("UltrawideCharacterCapture"), true) };
    const ModToggle::Ptr m_cursor_fix{ ModToggle::create(generate_name("UltrawideCursor"), true) };
    const ModToggle::Ptr m_display_fix{ ModToggle::create(generate_name("KeepNativeResolution"), true) };
    const ModToggle::Ptr m_photon_fix{ ModToggle::create(generate_name("SuperArtPhotonFix"), true) };

    const ModSlider::Ptr m_capture_width{ ModSlider::create(generate_name("CaptureWidth"), 0.6f, 1.4f, 1.2f) };
    const ModSlider::Ptr m_capture_height{ ModSlider::create(generate_name("CaptureHeight"), 0.6f, 1.4f, 1.0f) };
    const ModSlider::Ptr m_capture_overall{ ModSlider::create(generate_name("CaptureOverall"), 0.5f, 1.4f, 0.73f) };


    const ModInt32::Ptr m_display_override{ ModInt32::create(generate_name("NativeModeOverride"), (uint32_t)-1) };

    ValueList m_options{
        *m_fade_fix, *m_connection_fix, *m_menus_fix, *m_capture_fix, *m_cursor_fix, *m_display_fix, *m_photon_fix,
        *m_capture_width, *m_capture_height, *m_capture_overall,
        *m_display_override,
    };

    std::array<std::string, (size_t)Feature::COUNT> m_errors{};

    // per frame state
    uint64_t m_frame{0};
    float m_scene_w{0.0f}, m_scene_h{0.0f};
    bool m_scene_ready{false};
    bool m_wide{false};
    Layout m_layout{};
    float m_display_w{0.0f}, m_display_h{0.0f};
    float m_mouse_x{0.0f};

    std::unordered_map<REComponent*, Restore> m_after_draw{};
    std::optional<FadeHold> m_fade_held{};
    std::unordered_map<REComponent*, CachedList> m_bg_cache{};
    std::unordered_map<REComponent*, CachedList> m_backdrop_cache{};
    std::vector<std::pair<Ref, float>> m_vs_saved{};
    std::optional<CaptureSaved> m_capture_saved{};

    // photon
    Ref m_photon_off{};

    // native resolution keeper
    std::unique_ptr<FunctionHook> m_display_hook{};
    bool m_display_hook_tried{false};
    bool m_display_allow_any{false};
    bool m_display_owned{false};
    std::optional<uint32_t> m_display_replaced{};
    uint64_t m_display_tick{0};
    uint32_t m_display_misses{0}, m_display_attempts{0}, m_display_stable{0};
    uint64_t m_display_next_try{0};
    std::string m_display_last_obs{};
    DisplayStatus m_display_status{DisplayStatus::WAITING};
    uint32_t m_display_profile{0};
    std::optional<uint32_t> m_display_native_mode{};
    std::string m_display_native_source{};
    uint32_t m_display_rewrites{0};
    bool m_display_loaded{false};
    std::unordered_map<std::string, uint32_t> m_learned_native{}; // "3440x1440@205" -> mode
    std::unordered_map<std::string, Sz> m_learned_sizes{};       // "205:202" -> size
    std::unordered_map<uint32_t, std::unordered_map<uint32_t, Sz>> m_discovered{}; // count -> index -> size
};
