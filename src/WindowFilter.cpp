#include <spdlog/spdlog.h>
#include <utility/String.hpp>

#include "WindowFilter.hpp"

// To prevent usage of statics (TLS breaks the present thread...?)
std::unique_ptr<WindowFilter> g_window_filter{};

WindowFilter& WindowFilter::get() {
    if (g_window_filter == nullptr) {
        g_window_filter = std::make_unique<WindowFilter>();
    }

    return *g_window_filter;
}

WindowFilter::WindowFilter() {
    // We create a job thread because reading a window's title can actually deadlock inside
    // the present thread (GetWindowTextA sends the window a message); it uses InternalGetWindowText.
    m_job_thread = std::make_unique<std::jthread>([this](std::stop_token s){
        while (!s.stop_requested()) {
            std::this_thread::sleep_for(std::chrono::milliseconds{100});

            std::scoped_lock _{m_mutex};

            m_last_job_tick = std::chrono::steady_clock::now();

            if (m_window_jobs.empty()) {
                continue;
            }

            for (const auto hwnd : m_window_jobs) {
                // InternalGetWindowText reads the title without a message to the window's thread. GetWindowText sends
                // WM_GETTEXT and waits for that thread, which may be presenting the window and waiting for m_mutex in
                // is_filtered.
                wchar_t window_name[256]{};
                if (InternalGetWindowText(hwnd, window_name, (int)std::size(window_name)) != 0) {
                    spdlog::info("[WindowFilter] Encountered new window: {}", utility::narrow(window_name));
                }

                if (is_filtered_nocache(hwnd)) {
                    filter_window(hwnd);
                }
            }

            m_window_jobs.clear();
        }
    });
}

WindowFilter::~WindowFilter() {
    m_job_thread->request_stop();
    m_job_thread->join();
}

bool WindowFilter::is_filtered(HWND hwnd) {
    if (hwnd == nullptr) {
        return true;
    }
    
    std::scoped_lock _{m_mutex};

    if (m_filtered_windows.find(hwnd) != m_filtered_windows.end()) {
        return true;
    }

    // If there is a job for this window, filter it until the job is done
    if (m_window_jobs.find(hwnd) != m_window_jobs.end()) {
        // If the thread is dead for some reason, do not filter it.
        return std::chrono::steady_clock::now() - m_last_job_tick <= std::chrono::seconds{2};
    }

    // if we havent even seen this window yet, add it to the job queue
    // and return true;
    if (m_seen_windows.find(hwnd) == m_seen_windows.end()) {
        m_seen_windows.insert(hwnd);
        m_window_jobs.insert(hwnd);
        return true;
    }

    return false;
}

bool WindowFilter::is_filtered_nocache(HWND hwnd) {
    // get window name (without a message to the window's thread, see the job thread)
    wchar_t window_name[256]{};
    InternalGetWindowText(hwnd, window_name, (int)std::size(window_name));

    const auto sv = std::wstring_view{window_name};

    if (sv.find(L"UE4SS") != std::wstring_view::npos) {
        return true;
    }

    if (sv.find(L"PimaxXR") != std::wstring_view::npos) {
        return true;
    }

    // TODO: more problematic windows
    return false;
}