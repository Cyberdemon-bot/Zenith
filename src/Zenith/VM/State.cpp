#include "Zenith/VM/State.h"

#include "Zenith/Core/Assert.h"
#include "Zenith/Core/Base.h"
#include "Zenith/VM/Proto.h"

#include <algorithm>
#include <utility>

namespace Zenith {

    State::State()
    {
        m_Stack.resize(DEFAULT_STACK_SIZE);
    }

    void State::SetModule(Ref<const Module> module)
    {
        ZN_CORE_ASSERT(module != nullptr, "Cannot set null module");
        ZN_CORE_ASSERT(module->IsFrozen(), "Module must be frozen");
        ZN_CORE_ASSERT(m_FrameCount == 0, "Cannot swap module while frames active");
        m_Module = std::move(module);
    }

    void State::Prepare(uint16_t entryProtoId)
    {
        ZN_CORE_ASSERT(m_Module != nullptr, "Module not set");
        ZN_CORE_ASSERT(entryProtoId < m_Module->GetNumProtos(), "Invalid entry proto");
        m_FrameCount = 0;
        m_Error = {};

        size_t max_regs = m_Module->GetProto(entryProtoId).MaxRegs;
        if (max_regs > m_Stack.size()) [[unlikely]]
        {
            [[maybe_unused]] bool ok = GrowStack(max_regs);
            ZN_CORE_ASSERT(ok, "Entry proto exceeds MAX_STACK_SIZE");
        }
        if (max_regs > 0)
            std::fill_n(m_Stack.data(), max_regs, Value{});

        m_FrameConsts[0] = m_Module->GetConsts(entryProtoId).data();
        m_Frames[m_FrameCount++] = CallFrame
        {
            .IP = m_Module->GetCode(entryProtoId).data(),
            .StackOffset = 0,
            .ProtoId = entryProtoId,
        };
    }

    void State::Reset()
    {
        m_FrameCount = 0;
        m_Error = {};
    }

    Value& State::Reg(uint8_t idx) noexcept
    {
        ZN_CORE_ASSERT(m_FrameCount > 0, "Reg() called after all frames popped");
        return m_Stack[m_Frames[m_FrameCount - 1].StackOffset + idx];
    }

    const Value& State::Reg(uint8_t idx) const noexcept
    {
        ZN_CORE_ASSERT(m_FrameCount > 0, "Reg() called after all frames popped");
        return m_Stack[m_Frames[m_FrameCount - 1].StackOffset + idx];
    }

    bool State::GrowStack(size_t needed) noexcept
    {
        if (needed > MAX_STACK_SIZE) [[unlikely]]
            return false;

        size_t new_size = m_Stack.size() ? m_Stack.size() : DEFAULT_STACK_SIZE;
        while (new_size < needed)
            new_size = (new_size > MAX_STACK_SIZE / 2) ? MAX_STACK_SIZE : (new_size * 2);

        m_Stack.resize(new_size);
        return true;
    }

    void State::Trap(RuntimeErrorCode code, const Instruction* fault_ip) noexcept
    {
        ZN_CORE_ASSERT(m_FrameCount > 0, "Trap() called without active frame");
        CallFrame& cur = m_Frames[m_FrameCount - 1];
        auto code_span = m_Module->GetCode(cur.ProtoId);
        uint32_t pc = 0;
        if (fault_ip >= code_span.data() && fault_ip < code_span.data() + code_span.size())
            pc = static_cast<uint32_t>(fault_ip - code_span.data());

        cur.IP = fault_ip;
        m_Error = RuntimeError{ .code = code, .proto_id = cur.ProtoId, .pc = pc };
    }
}
