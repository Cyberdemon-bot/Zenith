#pragma once

#include "Zenith/Core/Base.h"
#include "Zenith/VM/Value.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

namespace Zenith {

    class Module;
    struct Instruction;

    enum class RuntimeErrorCode : uint8_t
    {
        None = 0,
        DivisionByZero,
        IntegerOverflow,
        CallStackOverflow,
        RegisterStackOverflow,
    };

    constexpr std::string_view RuntimeErrorToString(RuntimeErrorCode code) noexcept
    {
        switch (code)
        {
            case RuntimeErrorCode::None:                  return "None";
            case RuntimeErrorCode::DivisionByZero:        return "Division by zero";
            case RuntimeErrorCode::IntegerOverflow:       return "Signed integer division overflow";
            case RuntimeErrorCode::CallStackOverflow:     return "Call stack overflow";
            case RuntimeErrorCode::RegisterStackOverflow: return "Register stack overflow";
            default:                                      return "Unknown runtime error";
        }
    }

    struct RuntimeError
    {
        RuntimeErrorCode code = RuntimeErrorCode::None;
        uint16_t proto_id = INVALID_PROTO;
        uint32_t pc = 0;

        constexpr bool Ok() const noexcept { return code == RuntimeErrorCode::None; }
    };

    struct CallFrame
    {
        const Instruction* IP;
        uint32_t StackOffset;
        uint16_t ProtoId;
    };

    class State
    {
    public:
        State();

        void SetModule(Ref<const Module> module);
        void Prepare(uint16_t entryProtoId = 0);
        void Reset();

        Value& Reg(uint8_t idx) noexcept;
        const Value& Reg(uint8_t idx) const noexcept;

        const Module& GetModule() const noexcept { return *m_Module; }
        bool HasError() const noexcept { return !m_Error.Ok(); }
        const RuntimeError& GetError() const noexcept { return m_Error; }
        std::span<const CallFrame> Frames() const noexcept { return { m_Frames.data(), m_FrameCount }; }
    private:
        std::vector<Value> m_Stack;
        Ref<const Module> m_Module;
        RuntimeError m_Error;
        uint32_t m_FrameCount = 0;
        std::array<const Value*, MAX_CALL_FRAMES> m_FrameConsts{};
        std::array<CallFrame, MAX_CALL_FRAMES> m_Frames{};

        CallFrame& CurrentFrame() noexcept { return m_Frames[m_FrameCount - 1]; }
        const CallFrame& CurrentFrame() const noexcept { return m_Frames[m_FrameCount - 1]; }

        Value* CurrentRegs() noexcept { return m_Stack.data() + m_Frames[m_FrameCount - 1].StackOffset; }
        const Value* CurrentConsts() const noexcept { return m_FrameConsts[m_FrameCount - 1]; }
        bool GrowStack(size_t needed) noexcept;

        void PopFrame() noexcept { --m_FrameCount; }
        void Trap(RuntimeErrorCode code, const Instruction* fault_ip) noexcept;

        size_t GetFrameDepth() const noexcept { return m_FrameCount; }
        bool IsFramesEmpty() const noexcept { return m_FrameCount == 0; }

        friend class Executor;
    };
}
