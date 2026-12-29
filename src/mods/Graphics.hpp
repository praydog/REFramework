#pragma once

#include <chrono>
#include <unordered_map>

#include <sdk/GameIdentity.hpp>
#include <sdk/intrusive_ptr.hpp>
#include <sdk/ManagedObject.hpp>
#include <sdk/renderer/PipelineState.hpp>

#include "Mod.hpp"

class REManagedObject;
class REComponent;

class Graphics : public Mod {
public:
    static std::shared_ptr<Graphics>& get();

public:
    std::optional<std::string> on_initialize() override;

    std::string_view get_name() const override { return "Graphics"; };

    void on_lua_state_created(sol::state& lua) override;
    void on_config_load(const utility::Config& cfg) override;
    void on_config_save(utility::Config& cfg) override;

    void on_frame() override;
    void on_draw_ui() override;
    void on_present() override;

    void on_pre_application_entry(void* entry, const char* name, size_t hash) override;
    void on_application_entry(void* entry, const char* name, size_t hash) override;

    bool on_pre_gui_draw_element(REComponent* gui_element, void* primitive_context) override;
    void on_view_get_size(REManagedObject* scene_view, float* result) override;

    void on_scene_layer_update(sdk::renderer::layer::Scene* layer, void* render_context) override;

    bool is_ultrawide_fix_enabled() const {
        return m_ultrawide_fix->value();
    }

#if defined(REFRAMEWORK_UNIVERSAL) || defined(MHWILDS)
    uint32_t get_mhwilds_ultrawide_correction_value() const {
        return (uint32_t)m_ultrawide_ui_correction->value();
    }

    void set_mhwilds_ultrawide_correction_value(uint32_t value) {
        m_ultrawide_ui_correction->value() = (float)value;
        g_framework->request_save_config();
    }
#endif

private:
    void fix_ui_element(REComponent* gui_element);
    void do_scope_tweaks(sdk::renderer::layer::Scene* layer);
    void do_ultrawide_fix();
    void do_ultrawide_fov_restore(bool force = false);
    void set_ultrawide_fov(bool enable);

#if defined(REFRAMEWORK_UNIVERSAL) || defined(MHWILDS)
    void fix_mhwilds_resolution_reset();

    enum class MHWildsResolutionState : uint8_t {
        WAITING_FOR_RESET,
        WAITING_FOR_RESTORE,
        DONE
    };

    struct {
        MHWildsResolutionState state{ MHWildsResolutionState::WAITING_FOR_RESET };
        std::optional<Vector2f> initial{};
        Vector2f target{};
        std::optional<std::chrono::steady_clock::time_point> deadline{};
    } m_mhwilds_resolution{};
#endif

#if defined(REFRAMEWORK_UNIVERSAL) || TDB_VER >= 69
    void setup_path_trace_hook();
    void setup_shader_interception_hook();
    void setup_rt_component();
    void apply_ray_tracing_tweaks();

    static void* rt_draw_hook(REComponent* rt, void* draw_context, void* r8, void* r9);
    static void* rt_draw_impl_hook(void* rt_impl, void* draw_context, void* r8, void* r9, void* unk);
    static sdk::renderer::PipelineState* find_pipeline_state_hook(void* shader_resource, uint32_t murmur_hash, void* unk);

    static inline std::string make_replacement_shader() {
        std::string result{};
        result.resize(1024);
        return result;
    }

    enum ShaderDispatchMode {
        Dispatch,
        Dispatch32BitConstant,
        DispatchRay
    };

    static const inline std::array<const char*, 3> s_shader_dispatch_modes {
        "Dispatch",
        "Dispatch32BitConstant",
        "DispatchRay"
    };

    struct ReplacementShader {
        std::string shader{[]() {
            std::string result{};
            result.resize(1024);
            return result;
        }()};

        uint32_t hash{ 0 };
        ShaderDispatchMode dispatch_mode{ Dispatch };

        uint32_t thread_group_x{ 2560 };
        uint32_t thread_group_y{ 1440 };
        uint32_t thread_group_z{ 1 };
        uint32_t constant{0};

        bool valid_hash{false};
    };

    struct InterceptedShader {
        std::array<ReplacementShader, 8> replacement_shaders{};

        std::string name = []() {
            std::string result{};
            result.resize(1024);
            return result;
        }();

        uint32_t hash{ 0 };

        std::string replace_with_name = []() {
            std::string result{};
            result.resize(1024);
            return result;
        }();

        uint32_t replace_with_hash{ 0 };
    };

    std::array<InterceptedShader, 8> m_intercepted_shaders{};
    bool is_intercepted(uint32_t hash) {
        for (const auto& shader : m_intercepted_shaders) {
            if (shader.hash == hash) {
                return true;
            }
        }

        return false;
    }

    InterceptedShader* get_intercepted(uint32_t hash) {
        for (auto& shader : m_intercepted_shaders) {
            if (shader.hash == hash) {
                return &shader;
            }
        }

        return nullptr;
    }

    bool m_disable_path_space{false};

    std::unique_ptr<FunctionHook> m_rt_draw_hook{};
    std::unique_ptr<FunctionHook> m_rt_draw_impl_hook{};
    std::unique_ptr<FunctionHook> m_find_pipeline_state_hook{};
    bool m_attempted_path_trace_hook{ false };
    bool m_attempted_shader_interception_hook{ false };

    std::optional<size_t> m_rt_type_offset{};
    sdk::intrusive_ptr<sdk::ManagedObject> m_rt_component{};
    sdk::intrusive_ptr<sdk::ManagedObject> m_rt_cloned_component{};
    sdk::intrusive_ptr<sdk::ManagedObject> m_rt_recreated_component{};
    void* m_pt_pipeline_resource{nullptr};
    void* m_dxr_shader_resource{nullptr};

    struct {
        void* impl;
        void* context;
        void* r8;
        void* r9;
        void* unk;
    } m_rt_draw_args{};

    bool m_within_rt_draw{ false };
    bool m_cloning_dispatch{false};
#endif

    std::recursive_mutex m_fov_mutex{};
    std::unordered_map<::REManagedObject*, float> m_fov_map{};
    std::unordered_map<::REManagedObject*, bool> m_vertical_fov_map{};

    struct {
        std::shared_mutex time_mtx{};
        std::chrono::steady_clock::time_point last_inventory_open{};
    } m_re4;
    
    const ModToggle::Ptr m_ultrawide_fix{ ModToggle::create(generate_name("UltrawideFix"), false) };
    const ModToggle::Ptr m_ultrawide_16_10_mode{ ModToggle::create(generate_name("Ultrawide16x10Mode"), false) };
#if defined(REFRAMEWORK_UNIVERSAL) || defined(MHWILDS)
    const ModToggle::Ptr m_ultrawide_vertical_fov{ ModToggle::create(generate_name("UltrawideFixVerticalFOV_V2"), true) };
    const ModSlider::Ptr m_ultrawide_ui_correction{ ModSlider::create(generate_name("UltrawideUICorrection"), 0.0f, 100.0f, 100.0f) };
    const ModToggle::Ptr m_mhwilds_fix_resolution_reset{ ModToggle::create(generate_name("MHWildsFixResolutionReset"), false) };
#else
    const ModToggle::Ptr m_ultrawide_vertical_fov{ ModToggle::create(generate_name("UltrawideFixVerticalFOV_V2"), false) };
#endif

    // There is a trend with newer games where there actually is Ultrawide support, so we don't want to actually touch the FOV by default
    // And sometimes messing with the FOV causes permanent issues with the UI, so don't touch it by default
#ifdef REFRAMEWORK_UNIVERSAL
    const ModToggle::Ptr m_ultrawide_custom_fov{ModToggle::create(generate_name("UltrawideCustomFOV"), sdk::GameIdentity::get().tdb_ver() >= 73)};
#else
#if TDB_VER >= 73
    const ModToggle::Ptr m_ultrawide_custom_fov{ModToggle::create(generate_name("UltrawideCustomFOV"), true)};
#else
    const ModToggle::Ptr m_ultrawide_custom_fov{ModToggle::create(generate_name("UltrawideCustomFOV"), false)};
#endif
#endif

    const ModToggle::Ptr m_ultrawide_constrain_ui{ModToggle::create(generate_name("UltrawideConstrainUI"), false)};
    const ModToggle::Ptr m_ultrawide_constrain_child_ui{ModToggle::create(generate_name("UltrawideConstrainChildUI"), false)};
    const ModSlider::Ptr m_ultrawide_fov_multiplier{ ModSlider::create(generate_name("UltrawideFOVMultiplier_V2"), 0.01f, 3.0f, 1.0f) };
    const ModToggle::Ptr m_disable_gui{ ModToggle::create(generate_name("DisableGUI"), false) };
    const ModToggle::Ptr m_force_render_res_to_window{ ModToggle::create(generate_name("ForceRenderResToWindow"), false) };
    const ModKey::Ptr m_disable_gui_key{ ModKey::create(generate_name("DisableGUIKey")) };

#if defined(REFRAMEWORK_UNIVERSAL) || TDB_VER >= 69
    const ModToggle::Ptr m_shader_playground { ModToggle::create(generate_name("ShaderPlayground"), false) };
    const ModToggle::Ptr m_ray_tracing_tweaks { ModToggle::create(generate_name("RayTracingTweaks"), false) };

    /*enum class RayTraceType : uint8_t {
        Disabled = 0,
        AmbientOcclusion = 1,
        Hybrid = 2,
        Pure = 3,
        PathSpaceFilter = 4,
        ScreenSpacePhotonMapping = 5,
        Debug = 6,
        ASVGF = 7,
    };*/

    // We will replace this dynamically with reflected data upon loading
    static inline std::vector<std::string> s_ray_trace_type {
        "Disabled",
        "Ambient Occlusion",
        "Hybrid Path Tracing",
        "Pure Path Tracing",
        "Path Space Filter",
        "Screen Space Photon Mapping",
        "Debug",
        "A S V G F",
    };

    static std::string_view get_ray_trace_type_name(uint8_t type) {
        if (type >= s_ray_trace_type.size()) {
            return "Unknown";
        }

        return s_ray_trace_type[type];
    }

    static bool is_pt_type(uint8_t type) {
        const auto name = get_ray_trace_type_name(type);

        if (name == "Hybrid Path Tracing" || name == "Pure Path Tracing") {
            return true;
        }

        // Added in TDB73, post dragon's dogma 2
        if (name == "Prototype Reference") {
            return true;
        }

        return false;
    }

    static bool is_pure_pt_type(uint8_t type) {
        const auto name = get_ray_trace_type_name(type);

        if (name == "Pure Path Tracing" || name == "Prototype Reference") {
            return true;
        }

        return false;
    }

    static const inline std::vector<std::string> s_bounce_count {
        "0",
        "1",
        "2",
        "3",
        "7"
    };

    static const inline std::vector<std::string> s_samples_per_pixel {
        "1",
        "2",
        "4"
    };

    const ModCombo::Ptr m_ray_trace_type{ ModCombo::create(generate_name("RayTraceType"), s_ray_trace_type) };
    const ModToggle::Ptr m_ray_trace_disable_raster_shadows{ ModToggle::create(generate_name("RayTraceDisableRasterShadowsWithPT"), true) };
    const ModToggle::Ptr m_ray_trace_always_recreate_rt_component{ ModToggle::create(generate_name("RayTraceAlwaysRecreateRTComponent"), false) };
    bool m_was_shadows_disabled{ false };
    const ModCombo::Ptr m_ray_trace_clone_type_true{ ModCombo::create(generate_name("RayTraceTrueCloneType"), s_ray_trace_type) };
    const ModCombo::Ptr m_ray_trace_clone_type_pre{ ModCombo::create(generate_name("RayTraceCloneTypePre"), s_ray_trace_type) };
    const ModCombo::Ptr m_ray_trace_clone_type_post{ ModCombo::create(generate_name("RayTraceCloneTypePost"), s_ray_trace_type) };

    const ModCombo::Ptr m_bounce_count{ ModCombo::create(generate_name("BounceCount"), s_bounce_count, 1) };
    const ModCombo::Ptr m_samples_per_pixel{ ModCombo::create(generate_name("SamplesPerPixel"), s_samples_per_pixel, 1) };
#endif

#if defined(REFRAMEWORK_UNIVERSAL) || defined(RE4)
    const ModToggle::Ptr m_scope_tweaks{ ModToggle::create(generate_name("ScopeTweaks"), false) };
    const ModToggle::Ptr m_scope_interlaced_rendering{ ModToggle::create(generate_name("ScopeInterlacedRendering"), false) };
    const ModSlider::Ptr m_scope_image_quality{ ModSlider::create(generate_name("ScopeImageQuality"), 0.01f, 2.0f, 1.0f) };
#endif

    std::optional<std::array<uint32_t, 2>> m_backbuffer_size{};

    ValueList m_options{
        *m_ultrawide_fix,
        *m_ultrawide_16_10_mode,
        *m_ultrawide_vertical_fov,
        *m_ultrawide_custom_fov,
        *m_ultrawide_constrain_ui,
        *m_ultrawide_constrain_child_ui,
#if defined(REFRAMEWORK_UNIVERSAL) || defined(MHWILDS)
        *m_ultrawide_ui_correction,
        *m_mhwilds_fix_resolution_reset,
#endif


        *m_ultrawide_fov_multiplier,
        *m_disable_gui,
        *m_force_render_res_to_window,
        *m_disable_gui_key,

#if defined(REFRAMEWORK_UNIVERSAL) || TDB_VER >= 69
        *m_shader_playground,
        *m_ray_tracing_tweaks,
        *m_ray_trace_type,
        *m_ray_trace_disable_raster_shadows,
        *m_ray_trace_always_recreate_rt_component,
        *m_ray_trace_clone_type_true,
        *m_ray_trace_clone_type_pre,
        *m_ray_trace_clone_type_post,
        *m_bounce_count,
        *m_samples_per_pixel,
#endif

#if defined(REFRAMEWORK_UNIVERSAL) || defined(RE4)
        *m_scope_tweaks,
        *m_scope_interlaced_rendering,
        *m_scope_image_quality,
#endif
    };
};
