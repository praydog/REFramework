#include "../REFramework.hpp"
#include "utility/String.hpp"

#include "REFrameworkConfig.hpp"

std::shared_ptr<REFrameworkConfig>& REFrameworkConfig::get() {
     static std::shared_ptr<REFrameworkConfig> instance{std::make_shared<REFrameworkConfig>()};
     return instance;
}

std::optional<std::string> REFrameworkConfig::on_initialize() {
    namespace fs = std::filesystem;
    fonts.clear();
    fonts.push_back("DEFAULT");

    const auto fonts_path = REFramework::get_persistent_dir() / "reframework" / "fonts";
    fs::create_directories(fonts_path);

    // Non-throwing overloads: an entry that can't be read (e.g. a link whose target is denied) would otherwise throw
    // out of on_initialize() and fail mod initialization entirely. Skip it and keep scanning.
    std::error_code ec{};
    for (auto it = fs::directory_iterator(fonts_path, ec); !ec && it != fs::directory_iterator{}; it.increment(ec)) {
        const auto& entry = *it;
        std::error_code entry_ec{};
        if (entry.is_regular_file(entry_ec)) {
            const auto ext = entry.path().extension();
            if (ext == ".otf" || ext == ".ttf") {
                // Fonts are listed, saved and loaded by their ANSI code page names; path::string() throws for a name
                // that has no mapping there, which stopped REFramework's initialization (#1916). Skip such a font.
                try {
                    fonts.push_back(entry.path().filename().string());
                } catch (const std::system_error&) {
                    spdlog::error("[REFrameworkConfig] Skipping font {}: its name has characters the ANSI code page can't represent", utility::narrow(entry.path().wstring()));
                }
            }
        } else if (entry_ec) {
            spdlog::error("[REFrameworkConfig] Skipping font {}: {}", utility::narrow(entry.path().wstring()), entry_ec.message());
        }
    }

    if (ec) {
        spdlog::error("[REFrameworkConfig] Could not scan fonts directory {}: {}", utility::narrow(fonts_path.wstring()), ec.message());
    }

    m_font_file = ModComboString::create(generate_name("FontFile"), fonts, "DEFAULT");

    g_framework->set_font(m_font_file->value());

    m_options.push_back(*m_font_file);

    return Mod::on_initialize();
}

void REFrameworkConfig::on_draw_ui() {
    if (!ImGui::CollapsingHeader("Configuration")) {
        return;
    }

    ImGui::TreePush("Configuration");

    bool changed = false;

    changed |= m_menu_key->draw("Menu Key");
    changed |= m_show_cursor_key->draw("Show Cursor Key");
    changed |= m_remember_menu_state->draw("Remember Menu Open/Closed State");
    changed |= m_always_show_cursor->draw("Draw Cursor With Menu Open");

    if (m_font_file->draw("Font")) {
        g_framework->set_font(m_font_file->value());
        changed = true;
    }

    if (m_font_size->draw("Font Size")) {
        g_framework->set_font_size(m_font_size->value());

        const auto display_size = g_framework->get_main_window_display_size();
        if (display_size.x > 0.0f && display_size.y > 0.0f) {
            set_ui_layout_state(
                static_cast<int32_t>(display_size.x),
                static_cast<int32_t>(display_size.y),
                g_framework->get_font_size());
        }

        changed = true;
    }

    if (changed) {
        g_framework->request_save_config();
    }

    ImGui::TreePop();
}

void REFrameworkConfig::on_frame() {
    if (m_show_cursor_key->is_key_down_once()) {
        m_always_show_cursor->toggle();
    }
}

void REFrameworkConfig::on_config_load(const utility::Config& cfg) {
    for (IModValue& option : m_options) {
        option.config_load(cfg);
    }

    if (m_remember_menu_state->value()) {
        g_framework->set_draw_ui(m_menu_open->value(), false);
    }
    
    g_framework->set_font(m_font_file->value());
    const auto saved_font_size = m_ui_font_size->value() > 0.0f
        ? m_ui_font_size->value()
        : static_cast<float>(m_font_size->value());
    g_framework->set_font_size_for_display(saved_font_size, static_cast<float>(m_ui_monitor_height->value()));
}

void REFrameworkConfig::on_config_save(utility::Config& cfg) {
    for (IModValue& option : m_options) {
        option.config_save(cfg);
    }
}
