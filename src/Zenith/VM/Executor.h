#pragma once

#include "Zenith/Core/Base.h"
#include "Zenith/VM/Opcode.h"

#include <array>
#include <cstddef>
#include <cstdint>

namespace Zenith {

    class State;
    struct Instruction;
    struct Value;
    enum class RuntimeErrorCode : uint8_t;

    class Executor 
    {
    public:
        static bool Execute(State& state) noexcept;

    private:
        struct DispatchTable;
        using StepFn = StepRet(*)(State*, const Instruction*, Value*, const Value*, const DispatchTable*);

        struct DispatchTable
        {
            std::array<StepFn, DISPATCH_SIZE> entries;
        };

        static bool EnsureStack(State* state, size_t needed) noexcept;
        static RuntimeErrorCode PushFrame(State* state, uint8_t reg_offset, uint16_t proto_id,
                                          uint8_t max_regs, const Instruction* ip, const Value* consts) noexcept;
        static bool TryPushFrame(State* state, uint8_t reg_offset, uint16_t proto_id,
                                 uint8_t max_regs, const Instruction* ip, const Value* consts) noexcept;

        ZN_NOINLINE ZN_COLD static StepRet StepCallSlow(State* state, const Instruction* ip, Value* regs,
                                                        const Value* consts, const DispatchTable* table);

        template<uint32_t Slot>
        static StepRet Step(State*, const Instruction*, Value*, const Value*, const DispatchTable*);

        static const DispatchTable STEP_TABLE;
    };
}
