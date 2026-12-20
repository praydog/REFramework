#include <windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <tuple>
#include <vector>
#include <spdlog/spdlog.h>
#include <bdshemu.h>

#include "utility/Scan.hpp"
#include "utility/Emulation.hpp"
#include "utility/Module.hpp"

#include "ReClass.hpp"
#include "REContext.hpp"

namespace sdk {
    // Managed frame (#1910): the engine's native->managed transition, for REFramework's own callback dispatches.
    //
    // The engine wraps every call from native code into managed code like this (RE4 0xDEBAC0 and its siblings):
    //   ctx = GetThreadContext(vm, -1); if (ctx->referenceCount == 0) BeginGlobalFrame(ctx); ++ctx->referenceCount;
    //   ++local frame depth; ... managed code ...; --local frame depth (LocalFrameGC when 0 and locals exist);
    //   if (--ctx->referenceCount == 0) { UnhandledException if pending; LocalFrameGC; EndGlobalFrame }.
    // BeginGlobalFrame/EndGlobalFrame move the VM's global frame count; while it is not 0 the engine's release
    // defers a last release to EndGlobalFrame instead of destroying the object at once.
    //
    // Everything is resolved from the engine's own transitions, which differ in layout per compiler (MSVC, clang)
    // and are partly inlined (DRDR): their code after a GetThreadContext call is emulated with a fake thread context
    // (calls stepped over, stores kept away from the game), and the ordered effects tell which call is
    // BeginGlobalFrame, which fields count, and which calls leave. Sites come from, in this order:
    //   1. string references: functions using L"awake" (the engine invoking a behavior's managed awake);
    //   2. anchors: every call of GetThreadContext (already resolved in VM::update_pointers);
    //   3. signatures: the leave sequence VMContext::update_pointers scans for, and the matching enter sequence.
    // UnhandledException is also found from its handler's strings. Every result is checked by emulating the
    // functions themselves, against the existing resolution, and live on first use (validate_managed_frame).
    namespace {
    enum class FrameRung { StringReference, Anchor, Signature };

    const char* to_string(FrameRung rung) {
        switch (rung) {
        case FrameRung::StringReference: return "string reference";
        case FrameRung::Anchor: return "anchor (GetThreadContext callers)";
        case FrameRung::Signature: return "signature";
        }

        return "?";
    }

    // Functions: the engine's BeginGlobalFrame/EndGlobalFrame are called. Helpers: where the engine inlined those
    // everywhere (DRDR), its own scope helpers are called instead: one that gets the context, begins the global frame
    // when needed and counts the reference (enter), and the full leave (--referenceCount; UnhandledException,
    // LocalFrameGC and the inlined EndGlobalFrame at 0).
    enum class FrameMode { Functions, Helpers };

    enum class FrameState { Unresolved, Resolved, Validated, Unavailable };

    using ContextFn = void* (*)(::REThreadContext*);
    using EnterHelperFn = ::REThreadContext** (*)(sdk::VM*, ::REThreadContext**);

    struct ManagedFrame {
        std::atomic<FrameState> state{FrameState::Unresolved};
        FrameMode mode{FrameMode::Functions};
        ContextFn begin_global_frame{};
        ContextFn end_global_frame{};
        ContextFn local_frame_gc{};
        ContextFn unhandled_exception{}; // optional: inlined in some games
        EnterHelperFn enter_helper{};
        ContextFn leave_helper{};
        int32_t reference_count_offset{-1};
        int32_t local_frame_depth_offset{-1};
        int32_t vm_offset{-1};
        int32_t vm_global_frame_count_offset{-1};
        // validate_managed_frame: the Begin/End pair was seen to move the VM's count by exactly +1/-1
        bool pair_checked{false};
        uint32_t pair_attempts{0};
    };

    ManagedFrame s_frame{};

    // The game's teardown (begin_shutdown). From then on no frame opens; s_open_frames counts the frames open now
    // (open_managed_frame up, close_managed_frame down) so the teardown can wait for them.
    std::atomic<bool> s_shutting_down{false};
    std::atomic<int32_t> s_open_frames{0};

    // How long begin_shutdown waits, on the game thread, for the frames open when the teardown starts. Measured in
    // RE4, RE9 and Kunitsu-Gami (#1910): a plugin thread's frame is held 0.05-5 ms (median), 147 ms at most; the wait
    // took 0.006-1.3 ms when the teardown started; a normal close (WM_CLOSE to exit) takes 3.7-5.3 s. 1 s is ~7x the
    // longest hold seen and under a third of the shortest close. A frame held longer is held through the teardown (a
    // plugin that does not end it): waiting longer would only delay the exit, so the wait ends and is logged.
    constexpr auto SHUTDOWN_FRAME_WAIT = std::chrono::milliseconds{1000};

    // Effects of running engine code against a fake thread context (trace_frame_code).
    struct FrameEvent {
        // ContextStored: a scope helper stored the fake context into the slot it was given.
        enum class Kind { ContextCall, ContextWrite, ObjectWrite, ContextStored };

        Kind kind{};
        uintptr_t target{}; // ContextCall: the function called (or tail-jumped to) with the fake context in rcx
        int32_t field{};    // ContextWrite: offset in the context; ObjectWrite: the context field pointing at the object
        int32_t offset{};   // ObjectWrite: offset in the object
        uint32_t value{};   // ContextWrite, ObjectWrite: the dword stored
    };

    struct FrameTrace {
        std::vector<FrameEvent> events{};
        uint64_t qword_reads{}; // bit i: the context's qword i was read
        bool complete{};        // reached a return or a tail call
        uintptr_t tail_call{};  // the function the trace ended by jumping to, if it did
    };

    constexpr size_t FAKE_CONTEXT_SIZE = 0x200;
    constexpr size_t FAKE_OBJECT_SIZE = 0x1000;
    constexpr size_t FAKE_OBJECT_COUNT = FAKE_CONTEXT_SIZE / sizeof(void*);
    constexpr size_t TRACE_MAX_INSTRUCTIONS = 1000;
    constexpr size_t TRACE_WINDOW = 0x40000; // emulated code window on each side of the start
    constexpr uint8_t ARMED_OBJECT_FILL = 0x11; // fake objects' bytes when a pending exception is wanted: any non-zero
    constexpr uint32_t COUNT_DOWN = 0xFFFFFFFF; // a counted dword stored as -1: one count down from 0
    constexpr size_t SITE_DECODE_BUDGET = 3000;  // instructions decoded per function holding a string reference
    constexpr uintptr_t MAX_THUNK_SIZE = 64;     // bytes scanned back from a tail jump for a thunk's start

    // Memory the traced code sees instead of the game's: the context, one object per context qword (so a pointer
    // field read from the context leads to memory whose writes are seen too) and a slot for scope helpers.
    struct FakeFrameMemory {
        alignas(16) uint8_t context[FAKE_CONTEXT_SIZE];
        alignas(16) uint8_t objects[FAKE_OBJECT_COUNT][FAKE_OBJECT_SIZE];
        uintptr_t slot;
    };

    struct FrameTraceSetup {
        uintptr_t get_thread_context{}; // calls to it return the fake context
        uint64_t object_fields{};       // bit i: the context's qword i points at fake object i
        bool arm_exception{};           // fake objects are non-zero, so a pending-exception test finds one
        bool context_in_rcx{};          // the traced code is a function taking the context
        bool slot_in_rdx{};             // the traced code is a scope helper storing the context into its slot
        int32_t context_dword{-1};      // a context dword set before the trace (the reference count, for leaves)...
        int32_t context_dword_value{1}; // ...to this value
    };

    struct TraceAccess {
        FakeFrameMemory* memory{};
        FrameTrace* trace{};
    };

    bool read_game_memory(uintptr_t src, void* dst, size_t size) {
        __try {
            memcpy(dst, (const void*)src, size);
            return true;
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            return false;
        }
    }

    // bdshemu's access to anything outside the code window and its own stack. Stores never reach the game.
    ND_BOOL access_fake_frame_memory(void* shemu, ND_UINT64 gla, ND_SIZET size, ND_UINT8* buffer, ND_BOOL store) {
        auto& access = *(TraceAccess*)((SHEMU_CONTEXT*)shemu)->AuxData;
        auto& m = *access.memory;
        auto& trace = *access.trace;

        const auto within = [&](const void* base, size_t length) {
            return gla >= (uintptr_t)base && gla + size <= (uintptr_t)base + length;
        };

        if (within(m.context, sizeof(m.context))) {
            const auto offset = (size_t)(gla - (uintptr_t)m.context);

            if (store) {
                memcpy(m.context + offset, buffer, size);

                if (size == sizeof(uint32_t)) {
                    trace.events.push_back({FrameEvent::Kind::ContextWrite, 0, (int32_t)offset, 0, *(uint32_t*)buffer});
                }
            } else {
                memcpy(buffer, m.context + offset, size);

                if (size == sizeof(void*) && offset % sizeof(void*) == 0) {
                    trace.qword_reads |= 1ull << (offset / sizeof(void*));
                }
            }

            return true;
        }

        if (within(m.objects, sizeof(m.objects))) {
            const auto offset = (size_t)(gla - (uintptr_t)m.objects);

            if (store) {
                memcpy((uint8_t*)m.objects + offset, buffer, size);

                if (size == sizeof(uint32_t)) {
                    const auto field = (int32_t)(offset / FAKE_OBJECT_SIZE * sizeof(void*));
                    trace.events.push_back({FrameEvent::Kind::ObjectWrite, 0, field, (int32_t)(offset % FAKE_OBJECT_SIZE), *(uint32_t*)buffer});
                }
            } else {
                memcpy(buffer, (uint8_t*)m.objects + offset, size);
            }

            return true;
        }

        if (within(&m.slot, sizeof(m.slot))) {
            if (store) {
                memcpy(&m.slot, buffer, size);

                if (m.slot == (uintptr_t)m.context) {
                    trace.events.push_back({FrameEvent::Kind::ContextStored});
                }
            } else {
                memcpy(buffer, &m.slot, size);
            }

            return true;
        }

        if (!store && !read_game_memory(gla, buffer, size)) {
            memset(buffer, 0, size);
        }

        return true;
    }

    // A jump to the start of another function (not to a chunk of the current one) is a tail call.
    bool is_function_start(uintptr_t addr) {
        const auto module = (uintptr_t)utility::get_executable();
        const auto entry = utility::find_function_entry(addr);

        if (!entry) {
            return true; // no unwind data: a leaf function, e.g. a thunk
        }

        if (module + entry->BeginAddress != addr) {
            return false;
        }

        if (entry->original == nullptr || entry->UnwindData == 0) {
            return true;
        }

        const auto flags = *(uint8_t*)(module + entry->UnwindData) >> 3;
        return (flags & UNW_FLAG_CHAININFO) == 0;
    }

    // Emulates the code at ip with the fake memory. Calls are stepped over (rax = the fake context for
    // GetThreadContext, else 0) and recorded when rcx holds the fake context; the trace ends at a return, a tail
    // call, an indirect jump or a branch out of the window.
    FrameTrace trace_frame_code(uintptr_t ip, const FrameTraceSetup& setup, FakeFrameMemory& m) {
        FrameTrace trace{};
        TraceAccess access{&m, &trace};

        memset(m.context, 0, sizeof(m.context));
        memset(m.objects, setup.arm_exception ? ARMED_OBJECT_FILL : 0, sizeof(m.objects));
        m.slot = 0;

        for (size_t i = 0; i < FAKE_OBJECT_COUNT; ++i) {
            if (setup.object_fields & (1ull << i)) {
                *(uintptr_t*)(m.context + i * sizeof(void*)) = (uintptr_t)m.objects[i];
            }
        }

        if (setup.context_dword >= 0) {
            *(int32_t*)(m.context + setup.context_dword) = setup.context_dword_value;
        }

        // The code window: the memory region holding ip (one protection), at most TRACE_WINDOW on each side.
        MEMORY_BASIC_INFORMATION mbi{};

        if (VirtualQuery((void*)ip, &mbi, sizeof(mbi)) == 0 || mbi.State != MEM_COMMIT || (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) != 0) {
            return trace;
        }

        const auto region_start = (uintptr_t)mbi.BaseAddress;
        const auto region_end = region_start + mbi.RegionSize;
        const auto window_start = std::max<uintptr_t>(region_start, ip - std::min<uintptr_t>(ip, TRACE_WINDOW));
        const auto window_end = std::min<uintptr_t>(region_end, ip + TRACE_WINDOW);

        utility::ShemuContext emu{window_start, window_end - window_start};
        emu.ctx->AuxData = &access;
        emu.ctx->AccessMemory = access_fake_frame_memory;
        emu.ctx->MemThreshold = 100000;
        emu.ctx->Options = SHEMU_OPT_BYPASS_SELF_WRITES;
        emu.ctx->Registers.RegRip = ip;
        emu.ctx->Registers.RegRax = (uintptr_t)m.context;

        if (setup.context_in_rcx) {
            emu.ctx->Registers.RegRcx = (uintptr_t)m.context;
        }

        if (setup.slot_in_rdx) {
            emu.ctx->Registers.RegRdx = (uintptr_t)&m.slot;
        }

        for (size_t i = 0; i < TRACE_MAX_INSTRUCTIONS; ++i) {
            const auto rip = (uintptr_t)emu.ctx->Registers.RegRip;

            if (rip < window_start || rip + ND_MAX_INSTRUCTION_LENGTH > window_end) {
                break;
            }

            const auto ix = utility::decode_one((uint8_t*)rip);

            if (!ix || ix->Instruction == ND_INS_INT3) {
                break;
            }

            if (ix->Category == ND_CAT_RET) {
                trace.complete = true;
                break;
            }

            const auto is_call = ix->Instruction == ND_INS_CALLNR || ix->Instruction == ND_INS_CALLNI;
            const auto is_jump = ix->Instruction == ND_INS_JMPNR || ix->Instruction == ND_INS_JMPNI;

            if (is_call || is_jump) {
                const auto target = ix->BranchInfo.IsIndirect ? 0 : utility::resolve_displacement(rip, &*ix).value_or(0);

                if (is_call || (target != 0 && is_function_start(target))) {
                    if (target != 0 && emu.ctx->Registers.RegRcx == (uintptr_t)m.context) {
                        trace.events.push_back({FrameEvent::Kind::ContextCall, target});
                    }

                    if (!is_call) {
                        trace.complete = true;
                        trace.tail_call = target;
                        break;
                    }

                    emu.ctx->Registers.RegRax = target != 0 && target == setup.get_thread_context ? (uintptr_t)m.context : 0;
                    emu.ctx->Registers.RegRip = rip + ix->Length;
                    continue;
                }

                if (ix->BranchInfo.IsIndirect) {
                    break;
                }
            }

            if (emu.emulate() != SHEMU_SUCCESS) {
                // An instruction bdshemu does not handle: step over it, as utility::emulate does, unless it branches.
                if (ix->BranchInfo.IsBranch) {
                    break;
                }

                emu.ctx->Registers.RegRip = rip + ix->Length;
            }
        }

        return trace;
    }

    // Traces the code at ip three times: once to learn which context qwords are pointers, once with those pointing at
    // fake objects (the normal path), once with the objects non-zero (a pending exception).
    std::pair<FrameTrace, FrameTrace> trace_frame_code_both(uintptr_t ip, FrameTraceSetup setup, FakeFrameMemory& m) {
        setup.object_fields = trace_frame_code(ip, setup, m).qword_reads;
        auto normal = trace_frame_code(ip, setup, m);
        setup.arm_exception = true;
        auto exceptional = trace_frame_code(ip, setup, m);
        return {std::move(normal), std::move(exceptional)};
    }

    // What one transition's trace shows.
    struct SiteFrame {
        int32_t reference_count_offset{-1}; // the first context dword set to 1
        int32_t local_frame_depth_offset{-1}; // the next one
        uintptr_t begin_global_frame{};     // the context call right before it; 0 if the begin was inlined
        int32_t vm_offset{-1};              // inlined begin: the context field of the object counted...
        int32_t vm_global_frame_count_offset{-1}; // ...and the counted dword in it
        uintptr_t local_frame_gc{};         // the first two context calls after the reference count went back to 0
        uintptr_t end_global_frame{};
        uintptr_t leave_helper{};           // the reference count never went back to 0: the last context call
    };

    std::optional<SiteFrame> interpret_frame_trace(const FrameTrace& trace) {
        SiteFrame site{};
        std::optional<size_t> last_call{};
        std::optional<size_t> inline_begin{};
        std::optional<size_t> back_to_zero{};

        for (size_t i = 0; i < trace.events.size(); ++i) {
            const auto& e = trace.events[i];

            if (site.reference_count_offset < 0) {
                if (e.kind == FrameEvent::Kind::ContextCall) {
                    last_call = i;
                    inline_begin.reset();
                } else if (e.kind == FrameEvent::Kind::ObjectWrite && e.value == 1) {
                    inline_begin = i;
                } else if (e.kind == FrameEvent::Kind::ContextWrite && e.value == 1) {
                    site.reference_count_offset = e.field;

                    if (inline_begin) {
                        site.vm_offset = trace.events[*inline_begin].field;
                        site.vm_global_frame_count_offset = trace.events[*inline_begin].offset;
                    } else if (last_call) {
                        site.begin_global_frame = trace.events[*last_call].target;
                    } else {
                        return std::nullopt;
                    }
                }

                continue;
            }

            if (e.kind != FrameEvent::Kind::ContextWrite) {
                continue;
            }

            if (e.value == 1 && e.field != site.reference_count_offset && site.local_frame_depth_offset < 0) {
                site.local_frame_depth_offset = e.field;
            } else if (e.value == 0 && e.field == site.reference_count_offset) {
                back_to_zero = i;
            }
        }

        if (site.reference_count_offset < 0) {
            return std::nullopt;
        }

        std::vector<uintptr_t> calls_after{};

        for (size_t i = back_to_zero.value_or(0); i < trace.events.size(); ++i) {
            if (trace.events[i].kind == FrameEvent::Kind::ContextCall) {
                calls_after.push_back(trace.events[i].target);
            }
        }

        if (back_to_zero && calls_after.size() >= 2) {
            site.local_frame_gc = calls_after[0];
            site.end_global_frame = calls_after[1];
        } else if (!back_to_zero && !calls_after.empty()) {
            site.leave_helper = calls_after.back();
        } else {
            return std::nullopt;
        }

        return site;
    }

    // Context calls the exceptional trace makes more often than the normal one: UnhandledException.
    std::vector<uintptr_t> exception_only_calls(const FrameTrace& normal, const FrameTrace& exceptional) {
        std::map<uintptr_t, int32_t> counts{};

        for (const auto& e : normal.events) {
            if (e.kind == FrameEvent::Kind::ContextCall) {
                --counts[e.target];
            }
        }

        for (const auto& e : exceptional.events) {
            if (e.kind == FrameEvent::Kind::ContextCall) {
                ++counts[e.target];
            }
        }

        std::vector<uintptr_t> out{};

        for (const auto& [target, n] : counts) {
            if (n > 0) {
                out.push_back(target);
            }
        }

        return out;
    }

    struct FrameVotes {
        std::map<std::tuple<int32_t, uintptr_t, uintptr_t, uintptr_t>, uint32_t> functions{}; // (rc, begin, lfgc, end)
        std::map<std::tuple<int32_t, int32_t, int32_t, uintptr_t>, uint32_t> helpers{};       // (rc, vm, count, leave helper)
        std::map<int32_t, uint32_t> local_frame_depth{}; // depth candidates that count up and back
        std::map<uintptr_t, uint32_t> unhandled_exception{};
        uint32_t traces{};
        uint32_t depth_candidates{}; // traces that showed a depth candidate, whether it counted up and back or not
    };

    template <typename K>
    std::optional<std::pair<K, uint32_t>> top_vote(const std::map<K, uint32_t>& votes) {
        std::optional<std::pair<K, uint32_t>> best{};

        for (const auto& [k, n] : votes) {
            if (!best || n > best->second) {
                best = {k, n};
            }
        }

        return best;
    }

    // The winning key of an emulated vote, when enough traced transitions agree on it: at least MIN_AGREEING_TRACES,
    // and more than half of the traces (so no tie). Otherwise none.
    constexpr uint32_t MIN_AGREEING_TRACES = 2;

    template <typename K>
    std::optional<std::pair<K, uint32_t>> agreed_vote(const std::map<K, uint32_t>& votes, uint32_t traces) {
        const auto best = top_vote(votes);

        if (!best || best->second < MIN_AGREEING_TRACES || best->second * 2 <= traces) {
            return std::nullopt;
        }

        return best;
    }

    // The local frame depth is a counter the transition raises by one and puts back. Traced again with the field at
    // DEPTH_PROBE, the transition must store DEPTH_PROBE + 1 into it first, and later DEPTH_PROBE: itself (RE2, RE4), or
    // in a function it calls with the context (RE9, DRDR and most newer builds call a small leave function doing
    // --depth and LocalFrameGC at 0, some through a jump thunk). A field the transition only sets (a flag set to 1) or
    // never puts back is not the depth, whatever the first trace's order suggests.
    constexpr int32_t DEPTH_PROBE = 5;
    constexpr uint32_t MAX_TAIL_HOPS = 2; // jump thunks followed from a called function to the code that stores

    // The first dword fn stores into the context field `offset`, called with the context in rcx and the field at
    // `value`. A function that stores nothing there but tail-jumps on with the context is followed.
    std::optional<uint32_t> first_store_of_callee(uintptr_t fn, int32_t offset, int32_t value, FakeFrameMemory& m) {
        FrameTraceSetup setup{};
        setup.context_in_rcx = true;
        setup.context_dword = offset;
        setup.context_dword_value = value;

        for (uint32_t hop = 0; hop <= MAX_TAIL_HOPS; ++hop) {
            setup.object_fields = trace_frame_code(fn, setup, m).qword_reads;
            const auto trace = trace_frame_code(fn, setup, m);

            for (const auto& e : trace.events) {
                if (e.kind == FrameEvent::Kind::ContextWrite && e.field == offset) {
                    return e.value;
                }
            }

            const auto passes_context_on = !trace.events.empty() && trace.events.back().kind == FrameEvent::Kind::ContextCall &&
                trace.events.back().target == trace.tail_call;

            if (trace.tail_call == 0 || !passes_context_on) {
                return std::nullopt;
            }

            fn = trace.tail_call;
        }

        return std::nullopt;
    }

    bool counts_up_and_back(uintptr_t ip, FrameTraceSetup setup, int32_t offset, FakeFrameMemory& m) {
        setup.context_dword = offset;
        setup.context_dword_value = DEPTH_PROBE;
        setup.object_fields = trace_frame_code(ip, setup, m).qword_reads;
        const auto trace = trace_frame_code(ip, setup, m);
        bool up{};

        for (const auto& e : trace.events) {
            if (e.kind == FrameEvent::Kind::ContextWrite && e.field == offset) {
                if (!up) {
                    if (e.value != DEPTH_PROBE + 1) {
                        return false;
                    }

                    up = true;
                } else if (e.value == DEPTH_PROBE) {
                    return true;
                }
            } else if (up && e.kind == FrameEvent::Kind::ContextCall && first_store_of_callee(e.target, offset, DEPTH_PROBE + 1, m) == (uint32_t)DEPTH_PROBE) {
                return true;
            }
        }

        return false;
    }

    FrameVotes vote_frame_sites(const std::vector<uintptr_t>& call_sites, uintptr_t get_thread_context, FakeFrameMemory& m) {
        FrameVotes votes{};

        for (const auto site : call_sites) try {
            FrameTraceSetup setup{};
            setup.get_thread_context = get_thread_context;

            // Start right after the call, with the fake context as its result.
            const auto ix = utility::decode_one((uint8_t*)site);

            if (!ix) {
                continue;
            }

            const auto [normal, exceptional] = trace_frame_code_both(site + ix->Length, setup, m);
            const auto frame = interpret_frame_trace(normal);

            if (!frame) {
                continue;
            }

            ++votes.traces;

            if (frame->begin_global_frame != 0 && frame->end_global_frame != 0) {
                ++votes.functions[{frame->reference_count_offset, frame->begin_global_frame, frame->local_frame_gc, frame->end_global_frame}];
            } else if (frame->vm_offset >= 0 && frame->leave_helper != 0) {
                ++votes.helpers[{frame->reference_count_offset, frame->vm_offset, frame->vm_global_frame_count_offset, frame->leave_helper}];
            }

            if (const auto depth = frame->local_frame_depth_offset; depth >= 0) {
                ++votes.depth_candidates;

                if (counts_up_and_back(site + ix->Length, setup, depth, m)) {
                    ++votes.local_frame_depth[depth];
                }
            }

            for (const auto target : exception_only_calls(normal, exceptional)) {
                ++votes.unhandled_exception[target];
            }
        } catch (...) {
            // A site whose code faults when read or decoded: skip it.
        }

        return votes;
    }

    // The (vm field, count offset, delta) a function taking the context applies to the VM's global frame count.
    struct CountEffect {
        int32_t vm_offset{-1};
        int32_t count_offset{-1};
        int32_t delta{};
    };

    std::optional<CountEffect> trace_count_effect(uintptr_t fn, FakeFrameMemory& m, int32_t reference_count_offset = -1) {
        FrameTraceSetup setup{};
        setup.context_in_rcx = true;
        setup.context_dword = reference_count_offset;
        setup.object_fields = trace_frame_code(fn, setup, m).qword_reads;
        const auto trace = trace_frame_code(fn, setup, m);
        std::optional<CountEffect> effect{};

        for (const auto& e : trace.events) {
            if (e.kind != FrameEvent::Kind::ObjectWrite) {
                continue;
            }

            if (effect) {
                return std::nullopt; // more than one counted dword: not the shape we know
            }

            effect = CountEffect{e.field, e.offset, e.value == 1 ? 1 : e.value == COUNT_DOWN ? -1 : 0};
        }

        return effect;
    }

    // The direct calls (opcode 0xE8) or jumps (0xE9) to `target`: the instruction addresses. Scanned on this thread
    // only: the resolution runs while every other thread of the game is frozen (resolve_while_frozen), and kananlib's
    // scan_relative_references splits its scan over a ConcRT parallel_for, whose first use creates threads and loads
    // advapi32. A hook on LoadLibraryExW (the Steam overlay's) then waits for a lock that a frozen game thread holds:
    // DRDR hung this way (Part 6). No other thread and no loader call during the freeze.
    std::vector<uintptr_t> find_branches_to(uintptr_t target, uint8_t opcode) {
        const auto module = (uintptr_t)utility::get_executable();
        const auto size = utility::get_module_size(utility::get_executable()).value_or(0);
        std::vector<uintptr_t> out{};

        if (size <= sizeof(void*)) {
            return out;
        }

        const auto start = module + 1; // the filter reads the opcode byte before each reference
        const auto end = module + size - sizeof(void*);
        const auto filter = [opcode](uintptr_t ref) { return *(uint8_t*)(ref - 1) == opcode; };

        for (auto ref = utility::scan_relative_reference(start, end - start, target, filter); ref && *ref < end;
             ref = utility::scan_relative_reference(*ref + 1, end - (*ref + 1), target, filter)) {
            out.push_back(*ref - 1);
        }

        return out;
    }

    // Direct calls of `target` (the call instructions).
    std::vector<uintptr_t> find_call_sites(uintptr_t target) {
        return find_branches_to(target, 0xE8);
    }

    // Calls of `target` inside the functions referencing the wide string `str`.
    std::vector<uintptr_t> find_call_sites_near_string(std::wstring_view str, uintptr_t target) {
        const auto module = utility::get_executable();
        std::vector<uintptr_t> out{};
        std::set<uintptr_t> functions{};

        for (const auto s : utility::scan_strings(module, std::wstring{str}, true)) {
            for (const auto ref : utility::scan_displacement_references(module, s)) {
                if (const auto fn = utility::find_function_start_unwind(ref); fn) {
                    functions.insert(*fn);
                }
            }
        }

        for (const auto fn : functions) {
            utility::exhaustive_decode((uint8_t*)fn, SITE_DECODE_BUDGET, [&](utility::ExhaustionContext& ctx) {
                if (ctx.instrux.Instruction == ND_INS_CALLNR) {
                    if (!ctx.instrux.BranchInfo.IsIndirect && utility::resolve_displacement(ctx.addr, &ctx.instrux).value_or(0) == target) {
                        out.push_back(ctx.addr);
                    }

                    return utility::ExhaustionResult::STEP_OVER;
                }

                return utility::ExhaustionResult::CONTINUE;
            });
        }

        return out;
    }

    // Tiny functions that tail-jump into `handler` (UnhandledException's shape: take the context's pending
    // exception, clear it, jmp to the VM's handler).
    std::vector<uintptr_t> find_jump_thunks(uintptr_t handler) {
        std::vector<uintptr_t> out{};

        for (const auto jmp : find_branches_to(handler, 0xE9)) {
            for (uintptr_t back = 1; back < MAX_THUNK_SIZE; ++back) {
                const auto start = jmp - back;
                const auto before = *(uint8_t*)(start - 1);

                if (before != 0xCC && before != 0xC3) {
                    continue;
                }

                auto ip = start;

                while (ip < jmp) {
                    const auto ix = utility::decode_one((uint8_t*)ip);

                    if (!ix) {
                        break;
                    }

                    ip += ix->Length;
                }

                if (ip == jmp) {
                    out.push_back(start);
                    break;
                }
            }
        }

        return out;
    }

    // UnhandledException from its handler's strings: the handler prints "Unhandled exception. %ls\n" (RE4, SF6, MH Wilds,
    // AA Trilogy, DRDR) or "Module:%hs Method:%hs ILCode:%04x\n" (RE2, RE3, RE7, RE8, DMC5, MH Rise, GnG R), itself or
    // through a function it calls.
    std::vector<uintptr_t> find_unhandled_exception_by_string() {
        const auto module = utility::get_executable();
        std::set<uintptr_t> handlers{};

        for (const auto str : {L"Unhandled exception. %ls\n", L"Unhandled exception. %hs\n"}) {
            for (const auto s : utility::scan_strings(module, std::wstring{str}, true)) {
                for (const auto ref : utility::scan_displacement_references(module, s)) {
                    if (const auto fn = utility::find_function_start_unwind(ref); fn) {
                        handlers.insert(*fn);
                    }
                }
            }
        }

        for (const auto s : utility::scan_strings(module, std::wstring{L"Module:%hs Method:%hs ILCode:%04x\n"}, true)) {
            for (const auto ref : utility::scan_displacement_references(module, s)) {
                const auto printer = utility::find_function_start_unwind(ref);

                if (!printer) {
                    continue;
                }
                handlers.insert(*printer);

                for (const auto call : find_call_sites(*printer)) {
                    if (const auto fn = utility::find_function_start_unwind(call); fn) {
                        handlers.insert(*fn);
                    }
                }
            }
        }

        std::vector<uintptr_t> out{};

        for (const auto handler : handlers) {
            for (const auto thunk : find_jump_thunks(handler)) {
                out.push_back(thunk);
            }
        }

        return out;
    }

    uintptr_t rva(uintptr_t addr) {
        return addr == 0 ? 0 : addr - (uintptr_t)utility::get_executable();
    }
    }

    void sdk::VMContext::resolve_managed_frame(const ExistingFunctions& existing) try {
        const auto module = utility::get_executable();
        const auto get_thread_context = (uintptr_t)VM::s_get_thread_context;
        const auto started = std::chrono::steady_clock::now();

        auto unavailable = [](std::string_view why) {
            spdlog::error("[ManagedFrame] NOT AVAILABLE: {}. REFramework's callbacks run outside an engine frame here, as before.", why);
            s_frame.state = FrameState::Unavailable;
        };

        if (get_thread_context == 0) {
            unavailable("GetThreadContext was not resolved");
            return;
        }

        auto memory = std::make_unique<FakeFrameMemory>();
        auto& m = *memory;

        // Rungs 1 and 2: the engine's transitions, emulated.
        constexpr size_t MAX_SITES = 96;
        const auto sites_of = [&](FrameRung r) {
            auto sites = r == FrameRung::StringReference ? find_call_sites_near_string(L"awake", get_thread_context)
                                                         : find_call_sites(get_thread_context);

            if (sites.size() > MAX_SITES) {
                sites.resize(MAX_SITES);
            }

            return sites;
        };

        FrameVotes votes{};
        FrameRung rung{FrameRung::StringReference};
        std::vector<uintptr_t> traced_sites{};

        for (const auto r : {FrameRung::StringReference, FrameRung::Anchor}) {
            traced_sites = sites_of(r);
            votes = vote_frame_sites(traced_sites, get_thread_context, m);
            rung = r;
            spdlog::info("[ManagedFrame] {}: {} GetThreadContext call sites, {} transitions traced, {} showed a local frame depth", to_string(r),
                traced_sites.size(), votes.traces, votes.depth_candidates);

            if (agreed_vote(votes.functions, votes.traces) || agreed_vote(votes.helpers, votes.traces)) {
                break;
            }
        }

        // Not every transition raises the local frame depth (the string sites of AA Trilogy, SF6, DRDR, ... have one or
        // two that do), so when rung 1 has no agreed depth, the depth vote also takes rung 2's transitions.
        if (rung == FrameRung::StringReference && !agreed_vote(votes.local_frame_depth, votes.depth_candidates)) {
            auto more = sites_of(FrameRung::Anchor);
            std::erase_if(more, [&](uintptr_t site) { return std::ranges::find(traced_sites, site) != traced_sites.end(); });
            const auto anchor_votes = vote_frame_sites(more, get_thread_context, m);
            spdlog::info("[ManagedFrame] local frame depth: {} of {} transitions agree in rung 1; adding {} more of the {}: {} showed a depth",
                top_vote(votes.local_frame_depth).value_or(std::pair<int32_t, uint32_t>{-1, 0}).second, votes.depth_candidates, more.size(),
                to_string(FrameRung::Anchor), anchor_votes.depth_candidates);

            for (const auto& [depth, n] : anchor_votes.local_frame_depth) {
                votes.local_frame_depth[depth] += n;
            }

            votes.depth_candidates += anchor_votes.depth_candidates;
        }

        for (const auto& [k, n] : votes.functions) {
            const auto& [rc, b, l, e] = k;
            spdlog::info("[ManagedFrame]  functions vote {}: rc +{:x} begin {:x} lfgc {:x} end {:x}", n, rc, rva(b), rva(l), rva(e));
        }

        for (const auto& [k, n] : votes.helpers) {
            const auto& [rc, vm, count, leave] = k;
            spdlog::info("[ManagedFrame]  inlined-begin vote {}: rc +{:x} vm +{:x} count +{:x} leave helper {:x}", n, rc, vm, count, rva(leave));
        }

        for (const auto& [depth, n] : votes.local_frame_depth) {
            spdlog::info("[ManagedFrame]  local frame depth vote {} of {}: +{:x} (counts up and back)", n, votes.depth_candidates, depth);
        }

        for (const auto& [target, n] : votes.unhandled_exception) {
            spdlog::info("[ManagedFrame]  exception-only call vote {}: {:x}", n, rva(target));
        }

        // Rung 3: the signatures, when the transitions could not be traced at all. The leave comes from
        // VMContext::update_pointers' "Version 2" scan; the enter is its counterpart:
        // cmp dword ptr [rax+rc], 0; jne; mov rcx, rax; call BeginGlobalFrame; inc dword ptr [rbx+rc]; ... inc [rbx+depth]
        if (votes.functions.empty() && votes.helpers.empty() && existing.local_frame_gc != nullptr && existing.end_global_frame != nullptr) {
            rung = FrameRung::Signature;
            const auto enter = utility::scan(module, "83 78 ? 00 75 ? 48 8B C8 E8 ? ? ? ? FF 43");

            if (enter) {
                const auto rc = (int32_t)*(uint8_t*)(*enter + 2);
                const auto begin = utility::calculate_absolute(*enter + 10);
                votes.functions[{rc, begin, (uintptr_t)existing.local_frame_gc, (uintptr_t)existing.end_global_frame}] = 1;

                if (const auto depth = utility::scan(*enter + 17, 0x30, "FF 43 ?"); depth) {
                    votes.local_frame_depth[(int32_t)*(uint8_t*)(*depth + 2)] = 1;
                }
            }
        }

        // The traced votes count only when most transitions agree (the depth: most of those that showed one); the signature
        // rung has one match per vote.
        const auto pick = [&](const auto& v) { return rung == FrameRung::Signature ? top_vote(v) : agreed_vote(v, votes.traces); };
        const auto depth = rung == FrameRung::Signature ? top_vote(votes.local_frame_depth) : agreed_vote(votes.local_frame_depth, votes.depth_candidates);

        if (!depth) {
            unavailable("no transition showed the local frame depth");
            return;
        }

        s_frame.local_frame_depth_offset = depth->first;

        if (const auto functions = pick(votes.functions); functions) {
            const auto& [rc, begin, lfgc, end] = functions->first;
            s_frame.mode = FrameMode::Functions;
            s_frame.reference_count_offset = rc;
            s_frame.begin_global_frame = (ContextFn)begin;
            s_frame.local_frame_gc = (ContextFn)lfgc;
            s_frame.end_global_frame = (ContextFn)end;

            // BeginGlobalFrame and EndGlobalFrame, emulated: +1 and -1 on the same dword of the same context field.
            const auto b = trace_count_effect(begin, m);
            const auto e = trace_count_effect(end, m);

            if (!b || !e || b->delta != 1 || e->delta != -1 || b->vm_offset != e->vm_offset || b->count_offset != e->count_offset) {
                unavailable(fmt::format("BeginGlobalFrame {:x} / EndGlobalFrame {:x} do not count the VM's global frames up and down "
                    "(begin: {}, end: {})", rva(begin), rva(end), b ? fmt::format("+{:x}/+{:x} {}", b->vm_offset, b->count_offset, b->delta) : "none",
                    e ? fmt::format("+{:x}/+{:x} {}", e->vm_offset, e->count_offset, e->delta) : "none"));
                return;
            }

            s_frame.vm_offset = b->vm_offset;
            s_frame.vm_global_frame_count_offset = b->count_offset;

            if (lfgc == begin || lfgc == end) {
                unavailable("LocalFrameGC is the same function as BeginGlobalFrame or EndGlobalFrame");
                return;
            }
        } else if (const auto helpers = pick(votes.helpers); helpers) {
            // The begin is inlined into every transition (DRDR): use the engine's own scope helpers.
            const auto& [rc, vm, count, leave] = helpers->first;
            s_frame.mode = FrameMode::Helpers;
            s_frame.reference_count_offset = rc;
            s_frame.vm_offset = vm;
            s_frame.vm_global_frame_count_offset = count;
            s_frame.leave_helper = (ContextFn)leave;

            // The leave helper, emulated with the reference count at 1: it brings it to 0, calls LocalFrameGC with
            // the context and counts the VM's global frames down.
            FrameTraceSetup setup{};
            setup.context_in_rcx = true;
            setup.context_dword = rc;
            setup.object_fields = trace_frame_code(leave, setup, m).qword_reads;
            const auto leave_trace = trace_frame_code(leave, setup, m);
            bool rc_zero{}, count_down{};

            for (const auto& e : leave_trace.events) {
                if (e.kind == FrameEvent::Kind::ContextWrite && e.field == rc && e.value == 0) {
                    rc_zero = true;
                } else if (e.kind == FrameEvent::Kind::ContextCall && rc_zero && s_frame.local_frame_gc == nullptr) {
                    s_frame.local_frame_gc = (ContextFn)e.target;
                } else if (e.kind == FrameEvent::Kind::ObjectWrite && e.field == vm && e.offset == count && e.value == COUNT_DOWN) {
                    count_down = true;
                }
            }

            if (!rc_zero || !count_down || s_frame.local_frame_gc == nullptr) {
                unavailable(fmt::format("leave helper {:x} does not end the frame (reference count to 0: {}, count down: {}, LocalFrameGC: {:x})",
                    rva(leave), rc_zero, count_down, rva((uintptr_t)s_frame.local_frame_gc)));
                return;
            }

            // The enter helper: a small function that stores GetThreadContext's result into the slot it is given,
            // counts the VM's global frames up (the context's count being 0) and the reference count to 1.
            std::map<uintptr_t, uint32_t> candidates{};

            for (const auto site : find_call_sites(get_thread_context)) {
                const auto entry = utility::find_function_entry(site);
                constexpr uint32_t MAX_HELPER_SIZE = 0x100;

                if (!entry || entry->EndAddress - entry->BeginAddress > MAX_HELPER_SIZE || !is_function_start((uintptr_t)module + entry->BeginAddress)) {
                    continue;
                }

                const auto fn = (uintptr_t)module + entry->BeginAddress;
                FrameTraceSetup enter_setup{};
                enter_setup.get_thread_context = get_thread_context;
                enter_setup.slot_in_rdx = true;
                enter_setup.object_fields = trace_frame_code(fn, enter_setup, m).qword_reads;
                const auto t = trace_frame_code(fn, enter_setup, m);
                bool slot{}, up{}, rc_one{}, other_call{};

                for (const auto& e : t.events) {
                    slot |= e.kind == FrameEvent::Kind::ContextStored;
                    up |= e.kind == FrameEvent::Kind::ObjectWrite && e.field == vm && e.offset == count && e.value == 1;
                    rc_one |= e.kind == FrameEvent::Kind::ContextWrite && e.field == rc && e.value == 1;
                    other_call |= e.kind == FrameEvent::Kind::ContextCall;
                }

                if (t.complete && slot && up && rc_one && !other_call) {
                    candidates[fn] = (uint32_t)find_call_sites(fn).size();
                }
            }

            const auto enter = top_vote(candidates);

            if (!enter) {
                unavailable("the begin is inlined and no enter helper was found");
                return;
            }

            s_frame.enter_helper = (EnterHelperFn)enter->first;
        } else {
            unavailable("no transition could be traced");
            return;
        }

        // REFramework's exception cleanup and ScopedTranslator count the reference count by ReClass's referenceCount:
        // the scope must count the same field. (The live checks can't tell: the scope writes this field itself.)
        if (s_frame.reference_count_offset != (int32_t)offsetof(::REThreadContext, referenceCount)) {
            unavailable(fmt::format("the transitions' reference count +{:x} is not ReClass's referenceCount +{:x}, which the exception cleanup uses",
                s_frame.reference_count_offset, offsetof(::REThreadContext, referenceCount)));
            return;
        }

        // UnhandledException: the call most traced transitions make only with an exception pending, called only when an
        // independent source confirms it: its handler's strings lead to it, the existing resolution's leave sequence
        // calls it, or the existing full cleanup (the engine's leave after a fault) also calls it only with an exception
        // pending. Without a traced candidate: a single thunk from the strings, else the existing resolution's. An
        // unconfirmed candidate is not called (logged): a pending exception then waits for the engine's next
        // transition, as without the frame.
        const auto ue_traced = top_vote(votes.unhandled_exception);
        const auto ue_strings = find_unhandled_exception_by_string();
        std::string ue_source{"none: inlined"};

        if (ue_traced && (ue_traced->second * 2 >= votes.traces || std::ranges::find(ue_strings, ue_traced->first) != ue_strings.end())) {
            const auto candidate = ue_traced->first;
            std::vector<std::string> confirmed_by{};

            if (std::ranges::find(ue_strings, candidate) != ue_strings.end()) {
                confirmed_by.emplace_back("its handler's strings");
            }

            if ((uintptr_t)existing.unhandled_exception == candidate) {
                confirmed_by.emplace_back("the existing leave sequence");
            }

            if (existing.full_cleanup != nullptr) {
                FrameTraceSetup setup{};
                setup.context_in_rcx = true;
                setup.context_dword = s_frame.reference_count_offset;
                const auto [normal, exceptional] = trace_frame_code_both((uintptr_t)existing.full_cleanup, setup, m);
                const auto cleanup_calls = exception_only_calls(normal, exceptional);

                if (std::ranges::find(cleanup_calls, candidate) != cleanup_calls.end()) {
                    confirmed_by.emplace_back("the existing full cleanup");
                }
            }

            const auto found_by = fmt::format("the exception-only call of {} of {} traced transitions", ue_traced->second, votes.traces);

            if (confirmed_by.empty()) {
                ue_source = fmt::format("none: {:x}, {}, is not confirmed", rva(candidate), found_by);
                spdlog::error("[ManagedFrame] UnhandledException {:x} ({}) is confirmed neither by its handler's strings, the existing leave "
                    "sequence nor the existing full cleanup: not called. A pending exception at a scope's boundary waits for the engine's "
                    "next transition.", rva(candidate), found_by);
            } else {
                s_frame.unhandled_exception = (ContextFn)candidate;
                ue_source = found_by + ", confirmed by " + confirmed_by[0];

                for (size_t i = 1; i < confirmed_by.size(); ++i) {
                    ue_source += " and " + confirmed_by[i];
                }
            }
        } else if (votes.unhandled_exception.empty() && ue_strings.size() == 1) {
            s_frame.unhandled_exception = (ContextFn)ue_strings[0];
            ue_source = "its handler's strings (no traced transition calls one)";
        } else if (votes.unhandled_exception.empty() && existing.unhandled_exception != nullptr) {
            s_frame.unhandled_exception = (ContextFn)existing.unhandled_exception;
            ue_source = "the existing leave sequence (no traced transition calls one)";
        }

        const auto ue = (uintptr_t)s_frame.unhandled_exception;

        if (ue != 0 && (ue == (uintptr_t)s_frame.begin_global_frame || ue == (uintptr_t)s_frame.end_global_frame || ue == (uintptr_t)s_frame.local_frame_gc)) {
            unavailable("UnhandledException is the same function as another frame function");
            return;
        }

        // Against the existing resolution (update_pointers above).
        const auto agrees = [](const char* name, ContextFn found, void* (*existing)(::REThreadContext*)) {
            if (existing == nullptr || found == nullptr) {
                spdlog::info("[ManagedFrame] {}: no comparison (existing {:x})", name, rva((uintptr_t)existing));
                return true;
            }

            spdlog::info("[ManagedFrame] {}: {} the existing resolution ({:x})", name, found == existing ? "agrees with" : "DISAGREES with", rva((uintptr_t)existing));
            return found == existing;
        };

        if (!agrees("LocalFrameGC", s_frame.local_frame_gc, existing.local_frame_gc) ||
            !agrees("EndGlobalFrame", s_frame.end_global_frame, existing.end_global_frame) ||
            !agrees("UnhandledException", s_frame.unhandled_exception, existing.unhandled_exception) ||
            !agrees("leave helper (full cleanup)", s_frame.leave_helper, existing.full_cleanup)) {
            unavailable("a function disagrees with the existing resolution");
            return;
        }

        spdlog::info("[ManagedFrame] mode {}, found by {} in {} ms", s_frame.mode == FrameMode::Functions ? "functions" : "engine scope helpers", to_string(rung),
            std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started).count());
        spdlog::info("[ManagedFrame] BeginGlobalFrame {:x}, EndGlobalFrame {:x}, LocalFrameGC {:x}", rva((uintptr_t)s_frame.begin_global_frame),
            rva((uintptr_t)s_frame.end_global_frame), rva((uintptr_t)s_frame.local_frame_gc));
        spdlog::info("[ManagedFrame] UnhandledException {:x} ({})", rva(ue), ue_source);
        spdlog::info("[ManagedFrame] enter helper {:x}, leave helper {:x}", rva((uintptr_t)s_frame.enter_helper), rva((uintptr_t)s_frame.leave_helper));
        spdlog::info("[ManagedFrame] context: reference count +{:x} (ReClass referenceCount +{:x}), local frame depth +{:x}, VM +{:x}; VM global frame count +{:x}",
            s_frame.reference_count_offset, offsetof(::REThreadContext, referenceCount), s_frame.local_frame_depth_offset, s_frame.vm_offset,
            s_frame.vm_global_frame_count_offset);
        s_frame.state = FrameState::Resolved;
    } catch (const std::exception& e) {
        spdlog::error("[ManagedFrame] NOT AVAILABLE: resolution failed: {}", e.what());
        s_frame.state = FrameState::Unavailable;
    }
    catch (...) {
        spdlog::error("[ManagedFrame] NOT AVAILABLE: resolution failed with an exception");
        s_frame.state = FrameState::Unavailable;
    }

    namespace {
    int32_t& frame_field(sdk::VMContext* ctx, int32_t offset) {
        return *(int32_t*)((uintptr_t)ctx + offset);
    }

    bool exception_pending(sdk::VMContext* ctx) {
        return ctx->unkPtr != nullptr && ctx->unkPtr->unkPtr != nullptr;
    }

    void enter_managed_frame(sdk::VMContext* ctx) {
        auto& reference_count = frame_field(ctx, s_frame.reference_count_offset);

        if (s_frame.mode == FrameMode::Functions) {
            if (reference_count == 0) {
                s_frame.begin_global_frame(ctx);
            }

            ++reference_count;
        } else {
            ::REThreadContext* slot{};
            s_frame.enter_helper(sdk::VM::get(), &slot);
        }

        if (s_frame.unhandled_exception != nullptr && exception_pending(ctx)) {
            s_frame.unhandled_exception(ctx);
        }

        ++frame_field(ctx, s_frame.local_frame_depth_offset);
    }

    void leave_managed_frame(sdk::VMContext* ctx) {
        auto& reference_count = frame_field(ctx, s_frame.reference_count_offset);
        auto& local_frame_depth = frame_field(ctx, s_frame.local_frame_depth_offset);

        --local_frame_depth;

        if (s_frame.unhandled_exception != nullptr && exception_pending(ctx)) {
            s_frame.unhandled_exception(ctx);
        }

        // The engine collects the locals when the depth reaches 0; when this also ends the frame, the
        // LocalFrameGC below does it.
        if (local_frame_depth == 0 && reference_count > 1) {
            s_frame.local_frame_gc(ctx);
        }

        if (s_frame.mode == FrameMode::Helpers) {
            s_frame.leave_helper(ctx);
            return;
        }

        if (--reference_count == 0) {
            if (s_frame.unhandled_exception != nullptr && exception_pending(ctx)) {
                s_frame.unhandled_exception(ctx);
            }

            s_frame.local_frame_gc(ctx);
            s_frame.end_global_frame(ctx);
        }
    }

    // Live checks on the first frames, on the thread that opens them. The VM the context points at must be
    // REFramework's; the counters must be small; an open frame on this thread must show in the VM's count; and when
    // the thread holds no frame, one enter/leave pair must move the reference count 0 -> 1 -> 0 and the VM's count by
    // exactly +1 and -1. Other threads move that count too, so an unclear pair is repeated at once, in the same call.
    bool validate_managed_frame(sdk::VMContext* ctx) {
        constexpr uint32_t MAX_PAIR_ATTEMPTS = 120;
        constexpr int32_t MAX_COUNT = 0x10000;

        auto fail = [](std::string_view why) {
            spdlog::error("[ManagedFrame] NOT AVAILABLE: live validation failed: {}. REFramework's callbacks run outside an engine frame here, as before.", why);
            s_frame.state = FrameState::Unavailable;
            return false;
        };

        const auto vm = *(sdk::VM**)((uintptr_t)ctx + s_frame.vm_offset);

        if (vm == nullptr || vm != sdk::VM::get()) {
            return fail(fmt::format("context +{:x} holds {:x}, not the VM {:x}", s_frame.vm_offset, (uintptr_t)vm, (uintptr_t)sdk::VM::get()));
        }

        auto& count = *(volatile int32_t*)((uintptr_t)vm + s_frame.vm_global_frame_count_offset);
        const auto rc0 = frame_field(ctx, s_frame.reference_count_offset);
        const auto depth0 = frame_field(ctx, s_frame.local_frame_depth_offset);
        auto count0 = count;

        if (s_frame.state == FrameState::Resolved && s_frame.pair_attempts == 0) {
            spdlog::info("[ManagedFrame] live, thread {}: reference count {}, local frame depth {}, VM global frame count {}", GetCurrentThreadId(), rc0, depth0, count0);
        }

        if (rc0 < 0 || rc0 > MAX_COUNT || depth0 < 0 || depth0 > MAX_COUNT || count0 < 0 || count0 > MAX_COUNT) {
            return fail(fmt::format("counters out of range (reference count {}, depth {}, VM count {})", rc0, depth0, count0));
        }

        if (rc0 > 0 && count0 == 0) {
            return fail(fmt::format("this thread holds {} frames but the VM counts none", rc0));
        }

        // The engine raises the local frame depth with the reference count in every transition and puts both back: a
        // thread inside none has depth 0, a thread inside one at least 1. These are the values the engine left; the pair
        // below writes both fields itself, so it can't tell a wrong field.
        if ((rc0 == 0) != (depth0 == 0)) {
            return fail(fmt::format("reference count {} with local frame depth {} (+{:x}): the depth does not follow the transitions", rc0, depth0,
                s_frame.local_frame_depth_offset));
        }

        s_frame.state = FrameState::Validated;

        if (s_frame.pair_checked || rc0 > 0) {
            return true; // nesting into an open frame calls neither begin nor end
        }

        // An unclear pair (another thread moved the count) is repeated here rather than on a later open: refused, it
        // left that whole dispatch without a frame, the first one after start-up, which initializes the plugins and
        // loads the scripts (reframework#106).
        for (;;) {
            enter_managed_frame(ctx);
            const auto rc1 = frame_field(ctx, s_frame.reference_count_offset);
            const auto count1 = count;
            leave_managed_frame(ctx);
            const auto rc2 = frame_field(ctx, s_frame.reference_count_offset);
            const auto depth2 = frame_field(ctx, s_frame.local_frame_depth_offset);
            const auto count2 = count;

            if (rc1 != 1 || rc2 != 0 || depth2 != depth0 || count1 < 1) {
                return fail(fmt::format("enter/leave pair: reference count {} -> {} -> {}, depth {} -> {}, VM count {} -> {} -> {}", rc0, rc1, rc2, depth0, depth2, count0, count1, count2));
            }

            if (count1 == count0 + 1 && count2 == count0) {
                s_frame.pair_checked = true;
                spdlog::info("[ManagedFrame] validated after {} pair(s): VM global frame count {} -> {} -> {}", s_frame.pair_attempts + 1, count0, count1, count2);
                return true;
            }

            if (++s_frame.pair_attempts >= MAX_PAIR_ATTEMPTS) {
                return fail(fmt::format("{} enter/leave pairs never moved the VM count by exactly +1/-1 (last {} -> {} -> {})", MAX_PAIR_ATTEMPTS, count0, count1, count2));
            }

            count0 = count;
        }
    }
    }

    sdk::VMContext* sdk::VMContext::open_managed_frame() {
        if (s_shutting_down.load()) {
            return nullptr;
        }

        auto ctx = sdk::get_thread_context();

        if (ctx == nullptr) {
            return nullptr;
        }

        ctx->update_pointers();

        const auto state = s_frame.state.load();

        if (state == FrameState::Unavailable || state == FrameState::Unresolved) {
            return nullptr;
        }

        if (state == FrameState::Resolved || (!s_frame.pair_checked && frame_field(ctx, s_frame.reference_count_offset) == 0)) {
            if (!validate_managed_frame(ctx)) {
                return nullptr;
            }
        }

        // Counted before the teardown flag is read again, and begin_shutdown sets the flag before it reads the count:
        // a frame opening while the teardown starts is either refused here or waited for there.
        ++s_open_frames;

        if (s_shutting_down.load()) {
            --s_open_frames;
            return nullptr;
        }

        enter_managed_frame(ctx);
        return ctx;
    }

    void sdk::VMContext::close_managed_frame(VMContext* context) {
        leave_managed_frame(context);
        --s_open_frames;
    }

    void sdk::VMContext::begin_shutdown(std::string_view entry) {
        if (s_shutting_down.exchange(true)) {
            return;
        }

        const auto open = s_open_frames.load();
        const auto start = std::chrono::steady_clock::now();

        while (s_open_frames.load() > 0 && std::chrono::steady_clock::now() - start < SHUTDOWN_FRAME_WAIT) {
            Sleep(1);
        }

        const auto left = s_open_frames.load();
        const auto waited = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();

        if (left > 0) {
            spdlog::error("[ManagedFrame] The game shuts down ({}): no new frames from here on, but {} frame(s) are still open after {:.3f} ms. "
                "While one is open the engine defers the last releases of the teardown, and destroys those objects only when the VM ends, "
                "after what they use is gone: a plugin or C# thread must end its frames and stop calling into the game when the game shuts down.",
                entry, left, waited);
        } else {
            spdlog::info("[ManagedFrame] The game shuts down ({}): no new frames from here on ({} were open, ended after {:.3f} ms).", entry, open, waited);
        }
    }

    namespace {
    // The frames begin_managed_frame opened on this thread, latest last; nullptr for a begin that opened none. A thread
    // that exits with any left keeps them open for good: the VM's global frame count then never reaches 0 again, so the
    // engine never carries out the deferred releases of any thread. Nothing can end them at the thread's exit (the
    // engine's End there runs under the loader lock); they are logged.
    struct BegunFrames {
        std::vector<sdk::VMContext*> frames{};
        bool reported_left_open{};

        ~BegunFrames() {
            if (frames.empty()) {
                return;
            }

            spdlog::error("[ManagedFrame] Thread {} exits with {} begin_managed_frame call(s) never ended, {} of them holding an engine frame. "
                "Such a frame stays open for good: the VM's global frame count no longer reaches 0, so the engine never carries out the "
                "deferred releases of any thread.", GetCurrentThreadId(), frames.size(), holding());
        }

        size_t holding() const {
            return std::ranges::count_if(frames, [](auto context) { return context != nullptr; });
        }

        // A thread that keeps running logs nothing at its exit: the end of a REFramework dispatch (callbacks, hooks it
        // calls) is where a begin a callback left open shows. Once per thread, not every frame.
        void check_left_open(size_t at_scope_open) {
            if (frames.size() <= at_scope_open || reported_left_open) {
                return;
            }

            reported_left_open = true;
            spdlog::error("[ManagedFrame] Thread {} left {} begin_managed_frame call(s) open at the end of a REFramework callback dispatch, {} of "
                "them holding an engine frame ({} not ended on this thread in all). Until each is ended on this thread, the VM's global frame "
                "count does not reach 0, so the engine carries out no thread's deferred releases. Logged once per thread.",
                GetCurrentThreadId(), frames.size() - at_scope_open, std::ranges::count_if(frames.begin() + at_scope_open, frames.end(),
                    [](auto context) { return context != nullptr; }), frames.size());
        }
    };

    thread_local BegunFrames t_begun_frames{};
    }

    sdk::VMContext::ScopedManagedFrame::ScopedManagedFrame()
        : m_context{open_managed_frame()},
        m_begun_frames{t_begun_frames.frames.size()}
    {
    }

    sdk::VMContext::ScopedManagedFrame::~ScopedManagedFrame() {
        t_begun_frames.check_left_open(m_begun_frames);

        if (m_context != nullptr) {
            close_managed_frame(m_context);
        }
    }

    sdk::VMContext::ManagedFrameResult sdk::VMContext::begin_managed_frame() {
        if (this != sdk::get_thread_context()) {
            return ManagedFrameResult::OtherThread;
        }

        const auto context = open_managed_frame();
        t_begun_frames.frames.push_back(context);

        if (context == nullptr && s_shutting_down.load()) {
            static std::atomic<bool> logged{false};

            if (!logged.exchange(true)) {
                spdlog::warn("[ManagedFrame] begin_managed_frame on thread {} refused: the game shuts down (logged once).", GetCurrentThreadId());
            }
        }

        return context != nullptr ? ManagedFrameResult::Opened : ManagedFrameResult::NotAvailable;
    }

    sdk::VMContext::ManagedFrameResult sdk::VMContext::end_managed_frame() {
        if (this != sdk::get_thread_context()) {
            return ManagedFrameResult::OtherThread;
        }

        if (t_begun_frames.frames.empty()) {
            return ManagedFrameResult::NoBegin;
        }

        const auto context = t_begun_frames.frames.back();
        t_begun_frames.frames.pop_back();

        if (context != nullptr) {
            close_managed_frame(context);
        }

        return ManagedFrameResult::Ended;
    }

    int32_t* sdk::VMContext::local_frame_depth() {
        const auto state = s_frame.state.load();

        if (state != FrameState::Resolved && state != FrameState::Validated) {
            return nullptr;
        }

        return &frame_field(this, s_frame.local_frame_depth_offset);
    }

    bool sdk::VMContext::resolve_while_frozen() {
        if (VM::get() == nullptr) {
            return false;
        }

        update_pointers();

        const auto state = s_frame.state.load();
        return state == FrameState::Resolved || state == FrameState::Validated;
    }
}
