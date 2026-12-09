#pragma once

#include <reframework/API.h>

#pragma managed

#include <msclr/marshal_cppstd.h>

#include "TypeInfo.hpp"
#include "ManagedObject.hpp"
#include "TDB.hpp"
#include "ManagedSingleton.hpp"
#include "NativeSingleton.hpp"
#include "NativeObject.hpp"
#include "ResourceManager.hpp"

#include "Callbacks.hpp"
#include "Collections.hpp"

namespace reframework {
class API;
}

using namespace System;

namespace REFrameworkNET {
public enum LogLevel {
    Info = 0,
    Warning = 1,
    Error = 2,
};

public ref class API
{
public:
    API(const REFrameworkPluginInitializeParam* param);
    API(uintptr_t param);
    ~API();

    ref class APINotInitializedException : public System::InvalidOperationException {
    public:
        APINotInitializedException() : System::InvalidOperationException("API is not initialized.") {}
    };

    static reframework::API* GetNativeImplementation();
    static REFrameworkNET::TDB^ GetTDB();
    static REFrameworkNET::ResourceManager^ GetResourceManager();

    static System::Collections::Generic::List<REFrameworkNET::ManagedSingleton^>^ GetManagedSingletons();
    static System::Collections::Generic::List<REFrameworkNET::NativeSingleton^>^ GetNativeSingletons();
    static REFrameworkNET::ManagedObject^ GetManagedSingleton(System::String^ name);
    static NativeObject^ GetNativeSingleton(System::String^ name);

    static void LocalFrameGC() {
        s_api->get_vm_context()->local_frame_gc();
    }

    static bool IsDrawingUI() {
        return s_api->reframework()->is_drawing_ui();
    }

    generic <typename T> where T : ref class
    static T GetNativeSingletonT() {
        auto fullName = T::typeid->FullName;

        auto no = GetNativeSingleton(fullName);
        if (no == nullptr) {
            return T(); // nullptr basically
        }

        return no->As<T>();
    }

    generic <typename T> where T : ref class
    static T GetManagedSingletonT() {
        auto fullName = T::typeid->FullName;
        auto mo = GetManagedSingleton(fullName);
        if (mo == nullptr) {
            return T(); // nullptr basically
        }
        
        return mo->As<T>();
    }

    static LogLevel LogLevel{LogLevel::Info};
    static bool LogToConsole{true};

    static void LogError(System::String^ message);
    static void LogWarning(System::String^ message);

    static void LogInfo(System::String^ message);

    // Returns the directory containing the plugin's source file (.cs) or DLL (.dll).
    // Pass your own assembly, e.g. API.GetPluginDirectory(typeof(MyPlugin).Assembly)
    static System::String^ GetPluginDirectory(System::Reflection::Assembly^ assembly);


protected:
    void Init_Internal(const REFrameworkPluginInitializeParam* param);

    static reframework::API* s_api;
};

/// <summary>
/// An engine managed frame around a unit of work on a thread the game does not run: a thread, Task or timer callback
/// of your own (plugin API 1.17, begin_managed_frame / end_managed_frame). Callbacks and hooks REFramework calls already
/// run inside one.
/// <para>
/// Outside a frame the engine destroys an object at its last release at once, while the thread may still allocate from
/// the object's page (a use-after-free); inside one it defers that to the frame's end, as on its own threads. When the
/// thread's last frame ends, the objects created inside that nothing holds are destroyed: Globalize what must outlive it.
/// </para>
/// <code>using (new ManagedFrame()) { ...calls into the game... }</code>
/// <para>
/// Frames nest. Dispose it on the thread that created it (no <c>await</c> inside the <c>using</c>), and before the thread
/// ends: a frame left open keeps the engine's deferred releases from ever being carried out. A Dispose on another thread
/// is refused with an InvalidOperationException; a ManagedFrame that is never disposed is logged as an error when it is
/// finalized. When the game shuts down (its first Terminate* / Finalize* application entry), no new frame opens (Opened is false) and
/// REFramework waits up to 1 s for the open ones: a frame open during the teardown can crash the game at exit, so end
/// frames promptly and stop calling into the game once it shuts down.
/// </para>
/// </summary>
public ref class ManagedFrame {
public:
    ManagedFrame();
    ~ManagedFrame();
    !ManagedFrame();

    /// <summary>False where the frame is not available in this game (REFramework logs why) or the game shuts down.</summary>
    property bool Opened {
        bool get() { return m_opened; }
    }

private:
    ::REFrameworkVMContextHandle m_context; // the creating thread's
    int m_thread_id; // the creating thread's managed thread id
    bool m_opened;
    bool m_ended;
};
}