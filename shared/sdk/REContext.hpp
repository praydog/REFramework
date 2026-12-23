class REThreadContext;
class SystemString;

namespace sdk {
typedef void (*InvokeMethod)(void* stack_frame, void* context);

struct REStaticTbl;
class VM;
class VMContext;

VMContext* get_thread_context(int32_t unk = -1);
InvokeMethod* get_invoke_table();
}


#pragma once

#include <cstdint>
#include <string_view>
#include <optional>
#include <functional>
#include <exception>

#include "TDBVer.hpp"
#include "RETypeDB.hpp"

#if TDB_VER <= 49
#include "regenny/re7/via/clr/VM.hpp"
#endif

namespace sdk {
struct SystemArray;
struct Delegate;
    
struct REStaticTbl {
    uint8_t** elements;
    uint32_t size;
};

// AKA via.clr.VM
#if TDB_VER <= 49
class VM : public regenny::via::clr::VM {
#else
class VM {
#endif
public:
    static inline uint32_t s_tdb_version{0};
    static VM* get();

public:
    REThreadContext* get_thread_context(int32_t unk = -1);
    sdk::RETypeDB* get_type_db();
    REStaticTbl& get_static_tbl();

    uint8_t* get_static_tbl_for_type(uint32_t type_index);

    static sdk::InvokeMethod* get_invoke_table();
    static SystemString* create_managed_string(std::wstring_view str); // System.String
    static sdk::SystemArray* create_managed_array(::REManagedObject* runtime_type, uint32_t length); // System.Array
    static sdk::Delegate* create_delegate(sdk::RETypeDefinition* t, uint32_t num_methods); // System.Delegate
    static sdk::Delegate* create_delegate(::REManagedObject* runtime_type, uint32_t num_methods); // System.Delegate

    static ::REManagedObject* create_sbyte(int8_t value); // System.SByte
    static ::REManagedObject* create_byte(uint8_t value); // System.Byte
    static ::REManagedObject* create_int16(int16_t value); // System.Int16
    static ::REManagedObject* create_uint16(uint16_t value); // System.UInt16
    static ::REManagedObject* create_int32(int32_t value); // System.Int32
    static ::REManagedObject* create_uint32(uint32_t value); // System.UInt32
    static ::REManagedObject* create_int64(int64_t value); // System.Int64
    static ::REManagedObject* create_uint64(uint64_t value); // System.UInt64
    static ::REManagedObject* create_single(float value); // System.Single
    static ::REManagedObject* create_double(double value); // System.Double

    friend class VMContext; // resolve_managed_frame starts from the GetThreadContext function

private:
    using ThreadContextFn = REThreadContext* (*)(VM*, int32_t);
    static void update_pointers();

    static VM** s_global_context;
    static sdk::InvokeMethod* s_invoke_tbl;
    static ThreadContextFn s_get_thread_context;

    static bool s_fully_updated_pointers;
    static int32_t s_static_tbl_offset;
    static int32_t s_type_db_offset;
};

class VMContext : public ::REThreadContext {
public:
    void* unhandled_exception();
    void* local_frame_gc();
    void* end_global_frame();

    // old_local_frame_depth: the local frame depth before the call (ScopedTranslator), put back when the call left a
    // transition open; none where the depth's offset is not known.
    void cleanup_after_exception(int32_t old_reference_count, std::optional<int32_t> old_local_frame_depth = std::nullopt);
    static void safe_wrap(std::string_view function_name, std::function<void()> func);

    // The local frame depth the engine's transitions count (resolved with the managed frame, #1910); nullptr where it
    // is not known.
    int32_t* local_frame_depth();

    // Resolves the engine functions this class calls now, instead of on first use: the managed frame's resolution
    // (#1910) is up to 2 s of static analysis and emulation of the game's code, best done while the game is frozen.
    // Needs the VM: without it, resolves nothing and returns false (first use resolves, as before). Returns whether the
    // managed frame was resolved: false also when its resolution failed (logged as NOT AVAILABLE).
    static bool resolve_while_frozen();

    // What begin_managed_frame and end_managed_frame did.
    enum class ManagedFrameResult {
        Opened,       // begin: a frame was opened
        Ended,        // end: the thread's latest begin was ended (its frame closed, if it opened one)
        NotAvailable, // begin: the frame is not available in this game (logged), or the game shuts down; the matching end ends nothing
        OtherThread,  // this is not the calling thread's context: nothing was done
        NoBegin,      // end: the thread has no begin left to end: nothing was done
    };

    // The managed frame (ScopedManagedFrame below) as a begin/end pair, for a unit of work on a thread the engine does
    // not run (plugin API 1.17). Per thread and nesting-safe: each end ends what the thread's latest begin opened.
    // this must be the calling thread's context. A thread that exits with begins left is logged: its frames stay open
    // for good.
    ManagedFrameResult begin_managed_frame();
    ManagedFrameResult end_managed_frame();

    // The game's teardown starts (its first Terminate* or Finalize* application entry, on the game thread, before the
    // entry runs; TerminateScene in every supported game).
    // The engine destroys the objects whose last release it deferred only when FinalizeVM ends the VM, after the
    // systems their destructors use are gone; a frame open on any thread during the teardown defers its releases. So
    // from here on no frame opens (ScopedManagedFrame opens none, begin_managed_frame returns NotAvailable), and this
    // waits up to 1 s for the frames open now to end; frames still open then are logged.
    static void begin_shutdown(std::string_view entry);

    // Clears the per-site history ScopedTranslator::translator uses to dump each faulting RIP + caller once, so a fault
    // from before a script reset is dumped again if it recurs after it.
    static void clear_access_violation_dumps();

    class Exception : public std::exception {
    public:
        const char* what() const override {
            return "VMContext::Exception";
        }
    };

    class ScopedTranslator {
    public:
        ScopedTranslator(VMContext* context)
            : m_context{context},
            m_prev_reference_count{context->referenceCount},
            m_old_translator{_set_se_translator(ScopedTranslator::translator)}
        {
            if (const auto depth = context->local_frame_depth(); depth != nullptr) {
                m_prev_local_frame_depth = *depth;
            }
        }
        ~ScopedTranslator() {
            _set_se_translator(m_old_translator);
        }

        auto get_prev_reference_count() const {
            return m_prev_reference_count;
        }

        auto get_prev_local_frame_depth() const {
            return m_prev_local_frame_depth;
        }

        auto get_context() const {
            return m_context;
        }

    private:
        static void translator(unsigned int, struct ::_EXCEPTION_POINTERS*);

        const ::_se_translator_function m_old_translator;
        VMContext* m_context{};
        int32_t m_prev_reference_count{};
        std::optional<int32_t> m_prev_local_frame_depth{};
    };

    // The engine's native->managed transition around REFramework's own callback dispatches (#1910), entered and left
    // exactly as the engine's transitions do: BeginGlobalFrame when the thread holds no frame, the reference count
    // and the local frame depth up; on leave UnhandledException when one is pending, LocalFrameGC and EndGlobalFrame
    // when the last frame closes. While it is open the engine defers last releases to EndGlobalFrame instead of
    // destroying objects (and their local pages) at once. Opens nothing where the functions and offsets it needs
    // were not resolved and validated (resolve_managed_frame, validate_managed_frame); that is logged.
    // Its end also logs (once per thread) a begin_managed_frame the dispatch made and left open.
    class ScopedManagedFrame {
    public:
        ScopedManagedFrame();
        ~ScopedManagedFrame();

        ScopedManagedFrame(const ScopedManagedFrame&) = delete;
        ScopedManagedFrame& operator=(const ScopedManagedFrame&) = delete;

    private:
        VMContext* m_context{};
        size_t m_begun_frames{}; // the thread's begin_managed_frame calls not yet ended, when the scope opened
    };

private:
    using ContextFunction = void* (*)(::REThreadContext*);

    // The functions update_pointers found (nullptr where it found none), which resolve_managed_frame checks its own
    // results against.
    struct ExistingFunctions {
        ContextFunction unhandled_exception{};
        ContextFunction local_frame_gc{};
        ContextFunction end_global_frame{};
        ContextFunction full_cleanup{};
    };

    static void update_pointers();
    static void resolve_managed_frame(const ExistingFunctions& existing);

    // The enter and leave of ScopedManagedFrame: open returns the context it opened a frame on, or nullptr.
    static VMContext* open_managed_frame();
    static void close_managed_frame(VMContext* context);
};
}