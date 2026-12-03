#include "Localization.hpp"
#include <optional>
#include <tuple>

#include <DirectxColors.h>

#include <imgui.h>
#include <ImGuizmo.h>

#include "REFramework.hpp"
#include "utility/ImGui.hpp"
#include "sdk/SceneManager.hpp"
#include "sdk/RETypeDB.hpp"
#include "sdk/REManagedObject.hpp"
#include "sdk/Renderer.hpp"
#include "sdk/REGameObject.hpp"
#include <sdk/GameIdentity.hpp>

// Chain struct includes. CollisionData offset differs:
//   TDB < 71 (RE2/RE3/DMC5): 0x58
//   TDB >= 71 (MHRise/SF6/DD2/etc): 0x60
// We include both but access CollisionData via runtime offset dispatch.
#include "sdk/regenny/re2_tdb70/via/motion/Chain.hpp"
#include "sdk/regenny/re2_tdb70/via/motion/ChainCollisionTop.hpp"
#include "sdk/regenny/re2_tdb70/via/motion/ChainCollisions.hpp"

namespace {
    inline bool is_legacy_chain() { return sdk::GameIdentity::get().tdb_ver() < 69; }

    // ChainCollisionArray: stable layout across all versions.
    // collisions (ChainCollisionTop*) @ 0x0, num (int32) @ 0x8
    struct ChainCollisionArrayAccessor {
        uintptr_t addr;
        ChainCollisionArrayAccessor(void* p) : addr((uintptr_t)p) {}
        void* collisions_ptr() const { return *(void**)(addr + 0x0); }
        int32_t num()           const { return *(int32_t*)(addr + 0x8); }
    };

    inline ChainCollisionArrayAccessor get_chain_collision_data(void* chain) {
        const auto offset = sdk::GameIdentity::get().tdb_ver() >= 71 ? 0x60 : 0x58;
        return ChainCollisionArrayAccessor((void*)((uintptr_t)chain + offset));
    }

    // ChainCollisionTop: stable layout. collisions (ChainCollisions*) @ 0x0, num_collisions @ 0x8
    // Size: 0x100
    inline int32_t get_collision_top_num(void* top_ptr, int i) {
        auto* top = (uint8_t*)top_ptr + i * 0x100;
        return *(int32_t*)(top + 0x8);
    }
    inline void* get_collision_top_collisions(void* top_ptr, int i) {
        auto* top = (uint8_t*)top_ptr + i * 0x100;
        return *(void**)(top + 0x0);
    }

    // ChainCollisions field offsets differ between re3 (DMC5, TDB<69) and re2_tdb70 (TDB>=69).
    // re3:       sphere@0x00, capsule@0x10, offset@0x60, joint@0xA0, pair_joint@0xA8, radius@0xC0, size=0xE0
    // re2_tdb70: sphere@0x10, capsule@0x20, offset@0xD0, joint@0x130, pair_joint@0x138, radius@0x150, size=0x180
    struct CollisionAccessor {
        uintptr_t addr;

        CollisionAccessor(void* p) : addr((uintptr_t)p) {}

        regenny::via::Sphere& sphere()       const { return *(regenny::via::Sphere*)(addr + (is_legacy_chain() ? 0x00 : 0x10)); }
        regenny::via::Capsule& capsule()     const { return *(regenny::via::Capsule*)(addr + (is_legacy_chain() ? 0x10 : 0x20)); }
        regenny::via::vec4& offset()         const { return *(regenny::via::vec4*)(addr + (is_legacy_chain() ? 0x60 : 0xD0)); }
        regenny::via::vec4& pair_offset()    const { return *(regenny::via::vec4*)(addr + (is_legacy_chain() ? 0x70 : 0xE0)); }
        regenny::via::Joint* joint()         const { return *(regenny::via::Joint**)(addr + (is_legacy_chain() ? 0xA0 : 0x130)); }
        regenny::via::Joint* pair_joint()    const { return *(regenny::via::Joint**)(addr + (is_legacy_chain() ? 0xA8 : 0x138)); }
        float& radius()                      const { return *(float*)(addr + (is_legacy_chain() ? 0xC0 : 0x150)); }
        uint32_t& flags()                    const { return *(uint32_t*)(addr + (is_legacy_chain() ? 0xD4 : 0x164)); }
    };

    inline size_t chain_collisions_stride() {
        return is_legacy_chain() ? 0xE0 : 0x180;
    }

    inline CollisionAccessor get_collision(ChainCollisionArrayAccessor& cdata, int i, int j, bool has_top) {
        if (has_top) {
            auto* sub_collisions = get_collision_top_collisions(cdata.collisions_ptr(), i);
            return CollisionAccessor((uint8_t*)sub_collisions + j * chain_collisions_stride());
        } else {
            return CollisionAccessor((uint8_t*)cdata.collisions_ptr() + i * chain_collisions_stride());
        }
    }
}

#include "../BackBufferRenderer.hpp"
#include "ObjectExplorer.hpp"
#include "ChainViewer.hpp"

std::optional<std::string> ChainViewer::on_initialize() {
    // OK
    return Mod::on_initialize();
}

std::optional<std::string> ChainViewer::on_initialize_d3d_thread() {
    return initialize_d3d_resources();
}

std::optional<std::string> ChainViewer::initialize_d3d_resources() {
    if (!m_enabled->value()) {
        if (m_d3d12.initialized) {
            m_d3d12 = {};
        }

        return std::nullopt;
    }

    if (g_framework->is_dx12()) {
        m_d3d12 = {};

        DirectX::EffectPipelineStateDescription psd(
            &DirectX::DX12::GeometricPrimitive::VertexType::InputLayout,
            DirectX::DX12::CommonStates::AlphaBlend,
            DirectX::DX12::CommonStates::DepthNone,
            DirectX::DX12::CommonStates::CullCounterClockwise,
            BackBufferRenderer::get()->get_default_rt_state()
        );

        auto device = g_framework->get_d3d12_hook()->get_device();

        m_d3d12.effect = std::make_unique<DirectX::DX12::BasicEffect>(device, DirectX::EffectFlags::None, psd);
        m_d3d12.effect->SetWorld(DirectX::SimpleMath::Matrix::Identity);
        m_d3d12.effect->SetView(DirectX::SimpleMath::Matrix::Identity);
        m_d3d12.effect->SetProjection(DirectX::SimpleMath::Matrix::Identity);
        m_d3d12.effect->SetDiffuseColor(DirectX::Colors::Blue);
        m_d3d12.effect->SetAlpha(m_effect_alpha);

        m_d3d12.cylinder = DirectX::GeometricPrimitive::CreateCylinder();
        m_d3d12.sphere = DirectX::GeometricPrimitive::CreateSphere();

        m_d3d12.initialized = true;
        spdlog::info("ChainViewer D3D12 initialized");
    } else {
        // TODO
        spdlog::info("ChainViewer D3D11 initialized");
    }

    m_needs_d3d_init = false;

    return std::nullopt;
}

void ChainViewer::on_config_load(const utility::Config& cfg) {
    for (IModValue& option : m_options) {
        option.config_load(cfg);
    }
}

void ChainViewer::on_config_save(utility::Config& cfg) {
    for (IModValue& option : m_options) {
        option.config_save(cfg);
    }
}


void ChainViewer::on_draw_dev_ui() {
    ImGui::SetNextItemOpen(false, ImGuiCond_::ImGuiCond_Once);

    if (!ImGui::CollapsingHeader(reframework::localization::label(get_name()).c_str())) {
        return;
    }

    if (m_enabled->draw("Enabled") && !m_enabled->value()) {
        // todo
    }

    if (ImGui::SliderFloat(reframework::localization::label("Effect Alpha").c_str(), &m_effect_alpha, 0.0f, 1.0f)) {
        m_effect_dirty = true;
    }
}

void ChainViewer::on_present() {
    if (m_needs_d3d_init) {
        initialize_d3d_resources();
    }

    if (g_framework->is_dx12()) {
        if (m_effect_dirty) {
            m_d3d12.effect->SetAlpha(m_effect_alpha);
            m_effect_dirty = false;
        }
    } else {
        // TODO
    }
}

void ChainViewer::on_frame() {
    if (!m_enabled->value() || m_needs_d3d_init) {
        return;
    }

    auto scene = sdk::get_current_scene();

    if (scene == nullptr) {
        return;
    }

    auto context = sdk::get_thread_context();

    static auto scene_def = sdk::find_type_definition("via.Scene");
    auto first_transform = sdk::call_native_func_easy<RETransform*>(scene, scene_def, "get_FirstTransform");

    if (first_transform == nullptr) {
        return;
    }

    m_delta_time.update();

    static auto transform_def = first_transform->get_type_definition();
    static auto folder_def = sdk::find_type_definition("via.Folder");
    static auto gameobject_def = sdk::find_type_definition("via.GameObject");
    static auto next_transform_method = transform_def->get_method("get_Next");
    static auto child_transform_method = transform_def->get_method("get_Child");
    static auto get_gameobject_method = transform_def->get_method("get_GameObject");
    static auto get_folder_path_method = folder_def->get_method("get_Path");
    static auto get_folder_method = gameobject_def->get_method("get_Folder");

    auto camera = sdk::get_primary_camera();

    if (camera == nullptr) {
        return;
    }

    auto camera_gameobject = get_gameobject_method->call<::REGameObject*>(sdk::get_thread_context(), camera);

    if (camera_gameobject == nullptr) {
        return;
    }

    auto camera_transform = camera_gameobject->get_transform();

    if (camera_transform == nullptr) {
        return;
    }

    auto camera_joints = sdk::call_object_func_easy<sdk::SystemArray*>(camera_transform, "get_Joints");

    if (camera_joints == nullptr) {
        return;
    }

    auto camera_joint = (::REJoint*)camera_joints->get_element(0);

    if (camera_joint == nullptr) {
        return;
    }

    __declspec(align(16)) Matrix4x4f proj{}, view{};

    const auto camera_origin = sdk::get_transform_position(camera_transform);

    sdk::call_object_func<void*>(camera, "get_ProjectionMatrix", &proj, context, camera);
    sdk::call_object_func<void*>(camera, "get_ViewMatrix", &view, context, camera);

    auto proj_directx = DirectX::SimpleMath::Matrix{&proj[0][0]};
    auto view_directx = DirectX::SimpleMath::Matrix{&view[0][0]};

    std::vector<BackBufferRenderer::D3D12RenderWorkFn> d3d12_work{};

    // Set the view and projection matrices for the effect once per frame
    d3d12_work.emplace_back([this, proj_directx, view_directx](const BackBufferRenderer::RenderWorkData& data) {
        m_d3d12.effect->SetProjection(proj_directx);
        m_d3d12.effect->SetView(view_directx);
    });

    /*view = view * Matrix4x4f {
        -1, 0, 0, 0,
        0, 1, 0, 0,
        0, 0, -1, 0,
        0, 0, 0, 1
    };*/

    IMGUIZMO_NAMESPACE::SetImGuiContext(ImGui::GetCurrentContext());
    IMGUIZMO_NAMESPACE::SetDrawlist(ImGui::GetBackgroundDrawList());
    IMGUIZMO_NAMESPACE::SetRect(0, 0, ImGui::GetIO().DisplaySize.x, ImGui::GetIO().DisplaySize.y);

    ImGui::Begin("Chains");

    static auto chain_type = sdk::find_type_definition("via.motion.Chain");
    static auto chain_runtime_type = chain_type->get_runtime_type();
    static auto chain_re_type = chain_type->get_type();

    const auto& gi = sdk::GameIdentity::get();
    const bool has_collision_top = gi.tdb_ver() >= 69 && !(gi.is_mhrise() && gi.tdb_ver() == 70);
    auto attempt_display_chains = [&](RETransform* transform) {
        auto chain = transform->find<regenny::via::motion::Chain>(chain_re_type);
        bool made = false;

        if (chain == nullptr) {
            return;
        }

        auto owner = get_gameobject_method->call<REGameObject*>(context, transform);

        if (owner == nullptr) {
            return;
        }

        auto owner_name = owner->get_name();

        if (owner_name.empty()) {
            owner_name = "";
        }

        ImGui::PushID(chain);
        made = ImGui::TreeNode(chain, "%s", owner_name.data());

        const auto is_hovering_node = ImGui::IsItemHovered();
        auto col = ImVec4(66.0f / 255.0f, 105.0f / 255.0f, 245.0f / 255.0f, 0.25f);

        // If we're hovering over the node, highlight it red and pulsate the alpha value
        if (is_hovering_node) {
            m_pulse_time += m_delta_time;

            col.w = glm::abs(glm::cos(m_pulse_time * glm::pi<float>()));
        }

        const auto owner_folder = get_folder_method->call<::REManagedObject*>(context, owner);

        if (owner_folder != nullptr) {
            const auto folder_path = get_folder_path_method->call<::SystemString*>(context, owner_folder);

            if (folder_path != nullptr) {       
                ImGui::SameLine();
                ImGui::TextColored(ImVec4{100.0f / 255.0f, 149.0f / 255.0f, 237.0f / 255.0f, 255 / 255.0f}, " [%s]", utility::re_string::get_string(folder_path).data());
            }
        }

        if (made) {
            ObjectExplorer::get()->handle_address(chain);
        }

        auto collision_data = get_chain_collision_data(chain);
        if (chain != nullptr && collision_data.num() > 0 && collision_data.collisions_ptr() != nullptr) {
            for (auto i = 0; i < collision_data.num(); ++i) {
                const auto num_sub = has_collision_top ? get_collision_top_num(collision_data.collisions_ptr(), i) : 1;
                for (auto j = 0; j < num_sub; ++j) {
                    auto collider = get_collision(collision_data, i, j, has_collision_top);
                    auto adjusted_pos1 = collider.pair_joint() == nullptr ? *(Vector3f*)&collider.sphere().pos : *(Vector3f*)&collider.capsule().p0;
                    auto adjusted_pos2 = collider.pair_joint() == nullptr ? Vector3f{} : *(Vector3f*)&collider.capsule().p1;

                    const auto joint_pos = collider.joint() != nullptr ? (Vector3f)sdk::get_joint_position((::REJoint*)collider.joint()) : Vector3f{};
                    const auto joint_rot = collider.joint() != nullptr ? sdk::get_joint_rotation((::REJoint*)collider.joint()) : glm::identity<glm::quat>();
                    const auto pair_joint_pos = collider.pair_joint() != nullptr ? (Vector3f)sdk::get_joint_position((::REJoint*)collider.pair_joint()) : Vector3f{};
                    const auto predicted_pos = joint_pos + (joint_rot * *(Vector3f*)&collider.offset());
                    const auto offset_length = glm::length(*(Vector3f*)&collider.offset());

                    if (offset_length != 0.0f && collider.joint() != nullptr && glm::length(predicted_pos - adjusted_pos1) >= (offset_length * 2.0f)) {
                        if (collider.pair_joint() != nullptr) {
                            const auto rot = sdk::get_joint_rotation((::REJoint*)collider.joint());
                            const auto rot2 = sdk::get_joint_rotation((::REJoint*)collider.pair_joint());
                            adjusted_pos1 = (Vector3f)sdk::get_transform_position(sdk::get_joint_owner((::REJoint*)collider.joint())) + (*(Vector3f*)&collider.capsule().p0);
                            adjusted_pos2 = (Vector3f)sdk::get_transform_position(sdk::get_joint_owner((::REJoint*)collider.pair_joint())) + (*(Vector3f*)&collider.capsule().p1);
                        } else {
                            adjusted_pos1 = (Vector3f)sdk::get_transform_position(sdk::get_joint_owner((::REJoint*)collider.joint())) + (*(Vector3f*)&collider.sphere().pos);
                        }
                    }

                    if (!ImGui::GetIO().MouseDown[0]) {
                        ImGuizmo::Enable(false);
                        ImGuizmo::Enable(true);
                    }

                    const auto additional_rad = 2.0f;

                    // Draw spheres/capsules and imguizmo widgets
                    if (collider.pair_joint() == nullptr) {

                        Matrix4x4f mat = glm::scale(Vector3f{collider.sphere().r, collider.sphere().r, collider.sphere().r});
                        mat[3] = Vector4f{adjusted_pos1, 1.0f};

                        if (g_framework->is_dx12()) {
                            const auto radius = collider.sphere().r;
                            DirectX::SimpleMath::Matrix world = DirectX::SimpleMath::Matrix::CreateScale(radius) * DirectX::SimpleMath::Matrix::CreateTranslation(adjusted_pos1.x, adjusted_pos1.y, adjusted_pos1.z);

                            d3d12_work.emplace_back([this, world](const BackBufferRenderer::RenderWorkData& data){
                                m_d3d12.effect->SetWorld(world);

                                m_d3d12.effect->Apply(data.command_list);
                                m_d3d12.sphere->Draw(data.command_list);
                            });
                        } else {
                            // TODO
                            imgui::draw_sphere(adjusted_pos1, collider.sphere().r, ImGui::GetColorU32(col), true);
                        }

                        const auto screen_pos1 = sdk::renderer::world_to_screen(adjusted_pos1);
                        const auto screen_pos1_top = sdk::renderer::world_to_screen(adjusted_pos1 + Vector3f{0.0f, collider.sphere().r, 0.0f});
                        const auto cursor_pos = *(Vector2f*)&ImGui::GetIO().MousePos;
                        const auto can_use1 = (screen_pos1 && screen_pos1_top && glm::length(cursor_pos - *screen_pos1) <= glm::abs(screen_pos1_top->y - screen_pos1->y) * additional_rad) || ImGuizmo::IsUsing();

                        using OP = ImGuizmo::OPERATION;

                        if (can_use1) {
                            ImGuizmo::SetID((intptr_t)&collider.sphere());
                            if (ImGuizmo::Manipulate((float*)&view, (float*)&proj, OP::TRANSLATE | OP::SCALEU, ImGuizmo::MODE::WORLD, (float*)&mat)) {
                                const auto delta = *(Vector3f*)&mat[3] - *(Vector3f*)&collider.sphere().pos;
                                *(Vector3f*)&collider.offset() += glm::inverse(sdk::get_joint_rotation((::REJoint*)collider.joint())) * delta;
                                collider.radius() += ((glm::length(mat[0]) + glm::length(mat[1]) + glm::length(mat[2])) / 3.0f) - collider.sphere().r;
                            }
                        }
                    } else {
                        // Capsule
                        if (g_framework->is_dx12()) {
                            const auto radius = collider.capsule().r;
                            const auto delta = adjusted_pos2 - adjusted_pos1;
                            const auto dir = glm::normalize(delta);
                            const auto length = glm::length(delta) + (radius * 2.0f);
                            const auto center = (adjusted_pos1 + adjusted_pos2) * 0.5f;
                            DirectX::SimpleMath::Matrix world = 
                                DirectX::SimpleMath::Matrix::CreateScale(radius * 2.0f, radius * 2.0f, length) *
                                DirectX::SimpleMath::Matrix::CreateLookAt(DirectX::SimpleMath::Vector3::Zero, DirectX::SimpleMath::Vector3(dir.x, dir.y, dir.z), DirectX::SimpleMath::Vector3::Up).Invert() *
                                DirectX::SimpleMath::Matrix::CreateTranslation(center.x, center.y, center.z);


                            d3d12_work.emplace_back([this, world](const BackBufferRenderer::RenderWorkData& data){
                                m_d3d12.effect->SetWorld(world);

                                m_d3d12.effect->Apply(data.command_list);
                                m_d3d12.sphere->Draw(data.command_list);
                            });
                        } else {
                            // TODO
                            imgui::draw_capsule(adjusted_pos1, adjusted_pos2, collider.capsule().r, ImGui::GetColorU32(col), true);
                        }


                        const auto screen_pos1 = sdk::renderer::world_to_screen(adjusted_pos1);
                        const auto screen_pos1_top = sdk::renderer::world_to_screen(adjusted_pos1 + Vector3f{0.0f, collider.capsule().r, 0.0f});
                        const auto cursor_pos = *(Vector2f*)&ImGui::GetIO().MousePos;
                        const auto can_use1 = (screen_pos1 && screen_pos1_top && glm::length(cursor_pos - *screen_pos1) <= glm::abs(screen_pos1_top->y - screen_pos1->y) * additional_rad) || ImGuizmo::IsUsing();

                        Matrix4x4f mat = glm::scale(Vector3f{collider.capsule().r, collider.capsule().r, collider.capsule().r});
                        using OP = ImGuizmo::OPERATION;

                        if (can_use1) {
                            mat[3] = Vector4f{adjusted_pos1, 1.0f};

                            ImGui::PushID(&collider.capsule().p0);
                            ImGuizmo::SetID((intptr_t)&collider.capsule().p0);
                            if (ImGuizmo::Manipulate((float*)&view, (float*)&proj, OP::TRANSLATE | OP::SCALEU, ImGuizmo::MODE::WORLD, (float*)&mat)) {
                                const auto delta = *(Vector3f*)&mat[3] - adjusted_pos1;
                                *(Vector3f*)&collider.offset() += glm::inverse(sdk::get_joint_rotation((::REJoint*)collider.joint())) * delta;
                                //collider.radius = (glm::length(mat[0]) + glm::length(mat[1]) + glm::length(mat[2])) / 3.0f;
                                collider.radius() += ((glm::length(mat[0]) + glm::length(mat[1]) + glm::length(mat[2])) / 3.0f) - collider.capsule().r;
                            }
                            ImGui::PopID();
                        }

                        const auto screen_pos2 = sdk::renderer::world_to_screen(adjusted_pos2);
                        const auto screen_pos2_top = sdk::renderer::world_to_screen(adjusted_pos2 + Vector3f{0.0f, collider.capsule().r, 0.0f});
                        const auto can_use2 = (screen_pos2 && screen_pos2_top && glm::length(cursor_pos - *screen_pos2) <= glm::abs(screen_pos2_top->y - screen_pos2->y) * additional_rad) || ImGuizmo::IsUsing();

                        if (can_use2) {
                            mat[3] = Vector4f{adjusted_pos2, 1.0f};

                            ImGui::PushID(&collider.capsule().p1);
                            ImGuizmo::SetID((intptr_t)&collider.capsule().p1);
                            if (ImGuizmo::Manipulate((float*)&view, (float*)&proj, OP::TRANSLATE | OP::SCALEU, ImGuizmo::MODE::WORLD, (float*)&mat)) {
                                const auto delta = *(Vector3f*)&mat[3] - adjusted_pos2;
                                *(Vector3f*)&collider.pair_offset() += glm::inverse(sdk::get_joint_rotation((::REJoint*)collider.pair_joint())) * delta;
                                //collider.radius = (glm::length(mat[0]) + glm::length(mat[1]) + glm::length(mat[2])) / 3.0f;
                                collider.radius() += ((glm::length(mat[0]) + glm::length(mat[1]) + glm::length(mat[2])) / 3.0f) - collider.capsule().r;
                            }
                            ImGui::PopID();
                        }
                    }

                    //world_to_screen_methods[1]->call<void*>(&screen_pos, context, &pos, &view, &proj, &screen_size);
                    //draw_list->AddText(ImVec2(screen_pos.x, screen_pos.y), ImGui::GetColorU32(ImVec4(1.0f, 1.0f, 1.0f, 1.0f)), "Collision");

                    if (made) {
                        ImGui::PushID(&collider);
                        
                        ImGui::SetNextItemOpen(true, ImGuiCond_::ImGuiCond_Once);

                    const bool tree_open = has_collision_top
                        ? ImGui::TreeNode((void*)collider.addr, "Collision %d %d", i, j)
                        : ImGui::TreeNode((void*)collider.addr, "Collision %d", i);
                    if (tree_open) {
                            auto made_joint_node = ImGui::TreeNode((void*)(collider.addr + 0x100), "Joint");

                            const auto col = ImVec4{100.0f / 255.0f, 149.0f / 255.0f, 237.0f / 255.0f, 255 / 255.0f};

                            if (collider.joint() != nullptr) {
                                ImGui::SameLine();
                                ImGui::TextColored(col, "%s", sdk::get_joint_name((::REJoint*)collider.joint()).c_str());
                            }

                            if (made_joint_node) {
                                ObjectExplorer::get()->handle_address(collider.joint());
                                ImGui::TreePop();
                            }

                            made_joint_node = ImGui::TreeNode((void*)(collider.addr + 0x108), "Pair Joint");

                            if (collider.pair_joint() != nullptr) {
                                ImGui::SameLine();
                                ImGui::TextColored(col, "%s", sdk::get_joint_name((::REJoint*)collider.pair_joint()).c_str());
                            }

                            if (made_joint_node) {
                                ObjectExplorer::get()->handle_address(collider.pair_joint());
                                ImGui::TreePop();
                            }

                            ImGui::DragFloat(reframework::localization::label("Radius").c_str(), &collider.radius(), 0.01f, 0.0f, 0.0f);
                            ImGui::DragInt(reframework::localization::label("Flags").c_str(), (int*)&collider.flags(), 1, 0, 0);

                            ImGui::DragFloat3("Offset", (float*)&collider.offset(), 0.01f, 0.0f, 0.0f);
                            ImGui::DragFloat3("Pair Offset", (float*)&collider.pair_offset(), 0.01f, 0.0f, 0.0f);
                            ImGui::TreePop();
                        }

                        ImGui::PopID();
                    }
                }
            }
        }

        if (made) {
            ImGui::TreePop();
        }

        ImGui::PopID();
    };

    static auto scene_find_components_method = scene_def->get_method("findComponents(System.Type)");

    if (scene_find_components_method != nullptr && chain_runtime_type != nullptr) {
        const auto components = scene_find_components_method->call<sdk::SystemArray*>(context, scene, chain_runtime_type);
        
        if (components != nullptr && !components->empty()) {
            for (auto v : *components) {
                if (v == nullptr) {
                    continue;
                }

                const auto component = (::REComponent*)v;
                const auto owner = get_gameobject_method->call<::REGameObject*>(context, component);

                if (owner == nullptr) {
                    continue;
                }

                const auto transform = owner->get_transform();

                if (transform == nullptr) {
                    continue;
                }

                attempt_display_chains(transform);
            }
        }
    } else {
        for (auto transform = first_transform; 
            transform != nullptr; 
            transform = next_transform_method->call<RETransform*>(context, transform)) 
        {
            attempt_display_chains(transform);

            for (auto t = child_transform_method->call<RETransform*>(context, transform); t != nullptr; t = next_transform_method->call<RETransform*>(context, t)) {
                attempt_display_chains(t);

                for (auto t2 = child_transform_method->call<RETransform*>(context,t); t2 != nullptr; t2 = next_transform_method->call<RETransform*>(context, t2)) {
                    attempt_display_chains(t2);
                }
            }
        }
    }

    ImGui::End();

    if (g_framework->is_dx12()) {
        BackBufferRenderer::get()->submit_work_d3d12(std::move(d3d12_work));
    }
}

