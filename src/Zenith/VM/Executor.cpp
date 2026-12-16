#include "Zenith/VM/Executor.h"

#include "Zenith/Core/Assert.h"
#include "Zenith/Core/Base.h"
#include "Zenith/VM/Instruction.h"
#include "Zenith/VM/Proto.h"
#include "Zenith/VM/State.h"

#include <cstddef>
#include <cstdint>
#include <limits>
#include <type_traits>
#include <utility>

#define ZN_NARGS_IMPL(_1, _2, _3, _4, N, ...) N
#define ZN_NARGS(...) ZN_NARGS_IMPL(__VA_ARGS__, 4, 3, 2, 1)

#define ZN_EXTRACT(fmt, ...)                                                                                 \
    static_assert(fm == Format::fmt, "opcode format mismatch: " #fmt " expected");                           \
    auto [__VA_ARGS__] = inst.Extract<Format::fmt, ZN_NARGS(__VA_ARGS__)>();

#if ZN_HAS_MUSTTAIL
#define ZN_NEXT() ZN_MUSTTAIL return table->entries[ip->Slot()](state, ip, regs, consts, table)
#define ZN_HALT() return
#else
#define ZN_NEXT() return ip
#define ZN_HALT() return nullptr
#endif

#define ZN_TRAP(err_code)                                                                                    \
    do                                                                                                       \
    {                                                                                                        \
        state->Trap(err_code, ip - 1);                                                                       \
        ZN_HALT();                                                                                           \
    } while (0)

namespace Zenith
{

    namespace
    {

        template<typename IntT, typename FloatT>
        inline IntT FloatToIntSat(FloatT val) noexcept
        {
            if (val != val) return IntT(0); // NaN -> 0

            constexpr FloatT lo = []() constexpr -> FloatT {
                if constexpr (std::is_unsigned_v<IntT>) return FloatT(0);
                else if constexpr (sizeof(IntT) == 1)   return -static_cast<FloatT>(0x1p7);
                else if constexpr (sizeof(IntT) == 2)   return -static_cast<FloatT>(0x1p15);
                else if constexpr (sizeof(IntT) == 4)   return -static_cast<FloatT>(0x1p31);
                else                                    return -static_cast<FloatT>(0x1p63);
            }();
            constexpr FloatT hi = []() constexpr -> FloatT {
                if constexpr (std::is_unsigned_v<IntT>)
                {
                    if constexpr (sizeof(IntT) == 1)      return static_cast<FloatT>(0x1p8);
                    else if constexpr (sizeof(IntT) == 2) return static_cast<FloatT>(0x1p16);
                    else if constexpr (sizeof(IntT) == 4) return static_cast<FloatT>(0x1p32);
                    else                                  return static_cast<FloatT>(0x1p64);
                }
                else
                {
                    if constexpr (sizeof(IntT) == 1)      return static_cast<FloatT>(0x1p7);
                    else if constexpr (sizeof(IntT) == 2) return static_cast<FloatT>(0x1p15);
                    else if constexpr (sizeof(IntT) == 4) return static_cast<FloatT>(0x1p31);
                    else                                  return static_cast<FloatT>(0x1p63);
                }
            }();

            if (val <= lo) return std::numeric_limits<IntT>::min();
            if (val >= hi) return std::numeric_limits<IntT>::max();
            return static_cast<IntT>(val);
        }

        inline void ApplyCast(Value& dst, const Value& src, CastKind kind) noexcept
        {
            switch (kind)
            {
            case CastKind::TruncI8:
                dst.SetAs<Type::I32>(static_cast<int32_t>(static_cast<int8_t>(src.u64)));
                break;
            case CastKind::TruncI16:
                dst.SetAs<Type::I32>(static_cast<int32_t>(static_cast<int16_t>(src.u64)));
                break;
            case CastKind::TruncU8:
                dst.SetAs<Type::U32>(static_cast<uint32_t>(static_cast<uint8_t>(src.u64)));
                break;
            case CastKind::TruncU16:
                dst.SetAs<Type::U32>(static_cast<uint32_t>(static_cast<uint16_t>(src.u64)));
                break;
            case CastKind::I32ToI64:
                dst.SetAs<Type::I64>(static_cast<int64_t>(src.GetAs<Type::I32>()));
                break;
            case CastKind::I64ToI32:
                dst.SetAs<Type::I32>(static_cast<int32_t>(src.GetAs<Type::I64>()));
                break;
            case CastKind::I32ToF32:
                dst.SetAs<Type::F32>(static_cast<float>(src.GetAs<Type::I32>()));
                break;
            case CastKind::I32ToF64:
                dst.SetAs<Type::F64>(static_cast<double>(src.GetAs<Type::I32>()));
                break;
            case CastKind::U32ToF32:
                dst.SetAs<Type::F32>(static_cast<float>(src.GetAs<Type::U32>()));
                break;
            case CastKind::U32ToF64:
                dst.SetAs<Type::F64>(static_cast<double>(src.GetAs<Type::U32>()));
                break;
            case CastKind::I64ToF32:
                dst.SetAs<Type::F32>(static_cast<float>(src.GetAs<Type::I64>()));
                break;
            case CastKind::I64ToF64:
                dst.SetAs<Type::F64>(static_cast<double>(src.GetAs<Type::I64>()));
                break;
            case CastKind::U64ToF32:
                dst.SetAs<Type::F32>(static_cast<float>(src.GetAs<Type::U64>()));
                break;
            case CastKind::U64ToF64:
                dst.SetAs<Type::F64>(static_cast<double>(src.GetAs<Type::U64>()));
                break;
            case CastKind::F32ToI8:
                dst.SetAs<Type::I32>(static_cast<int32_t>(FloatToIntSat<int8_t>(src.GetAs<Type::F32>())));
                break;
            case CastKind::F32ToU8:
                dst.SetAs<Type::U32>(static_cast<uint32_t>(FloatToIntSat<uint8_t>(src.GetAs<Type::F32>())));
                break;
            case CastKind::F32ToI16:
                dst.SetAs<Type::I32>(static_cast<int32_t>(FloatToIntSat<int16_t>(src.GetAs<Type::F32>())));
                break;
            case CastKind::F32ToU16:
                dst.SetAs<Type::U32>(static_cast<uint32_t>(FloatToIntSat<uint16_t>(src.GetAs<Type::F32>())));
                break;
            case CastKind::F32ToI32:
                dst.SetAs<Type::I32>(FloatToIntSat<int32_t>(src.GetAs<Type::F32>()));
                break;
            case CastKind::F32ToU32:
                dst.SetAs<Type::U32>(FloatToIntSat<uint32_t>(src.GetAs<Type::F32>()));
                break;
            case CastKind::F32ToI64:
                dst.SetAs<Type::I64>(FloatToIntSat<int64_t>(src.GetAs<Type::F32>()));
                break;
            case CastKind::F32ToU64:
                dst.SetAs<Type::U64>(FloatToIntSat<uint64_t>(src.GetAs<Type::F32>()));
                break;
            case CastKind::F64ToI8:
                dst.SetAs<Type::I32>(static_cast<int32_t>(FloatToIntSat<int8_t>(src.GetAs<Type::F64>())));
                break;
            case CastKind::F64ToU8:
                dst.SetAs<Type::U32>(static_cast<uint32_t>(FloatToIntSat<uint8_t>(src.GetAs<Type::F64>())));
                break;
            case CastKind::F64ToI16:
                dst.SetAs<Type::I32>(static_cast<int32_t>(FloatToIntSat<int16_t>(src.GetAs<Type::F64>())));
                break;
            case CastKind::F64ToU16:
                dst.SetAs<Type::U32>(static_cast<uint32_t>(FloatToIntSat<uint16_t>(src.GetAs<Type::F64>())));
                break;
            case CastKind::F64ToI32:
                dst.SetAs<Type::I32>(FloatToIntSat<int32_t>(src.GetAs<Type::F64>()));
                break;
            case CastKind::F64ToU32:
                dst.SetAs<Type::U32>(FloatToIntSat<uint32_t>(src.GetAs<Type::F64>()));
                break;
            case CastKind::F64ToI64:
                dst.SetAs<Type::I64>(FloatToIntSat<int64_t>(src.GetAs<Type::F64>()));
                break;
            case CastKind::F64ToU64:
                dst.SetAs<Type::U64>(FloatToIntSat<uint64_t>(src.GetAs<Type::F64>()));
                break;
            case CastKind::F32ToF64:
                dst.SetAs<Type::F64>(static_cast<double>(src.GetAs<Type::F32>()));
                break;
            case CastKind::F64ToF32:
                dst.SetAs<Type::F32>(static_cast<float>(src.GetAs<Type::F64>()));
                break;
            case CastKind::ToBool:
                dst.u64 = (src.u64 != 0) ? 1 : 0;
                break;
            default:
                break;
            }
        }

    } 

    inline bool Executor::EnsureStack(State* state, size_t needed) noexcept
    {
        if (needed <= state->m_Stack.size()) [[likely]]
            return true;
        return state->GrowStack(needed);
    }

    inline RuntimeErrorCode Executor::PushFrame(State* state, uint8_t reg_offset, uint16_t proto_id,
                                                uint8_t max_regs, const Instruction* ip, const Value* consts) noexcept
    {
        if (state->m_FrameCount >= MAX_CALL_FRAMES) [[unlikely]]
            return RuntimeErrorCode::CallStackOverflow;

        uint32_t new_offset = state->m_Frames[state->m_FrameCount - 1].StackOffset + reg_offset;
        size_t needed = static_cast<size_t>(new_offset) + max_regs;
        if (!EnsureStack(state, needed)) [[unlikely]]
            return RuntimeErrorCode::RegisterStackOverflow;

        uint32_t count = state->m_FrameCount;
        state->m_FrameConsts[count] = consts;
        state->m_Frames[count] = CallFrame{
            .IP = ip,
            .StackOffset = new_offset,
            .ProtoId = proto_id,
        };
        state->m_FrameCount = count + 1;
        return RuntimeErrorCode::None;
    }

    inline bool Executor::TryPushFrame(State* state, uint8_t reg_offset,
                                       uint16_t proto_id, uint8_t max_regs, const Instruction* ip,
                                       const Value* consts) noexcept
    {
        uint32_t count = state->m_FrameCount;
        if (count >= MAX_CALL_FRAMES) [[unlikely]]
            return false;

        uint32_t new_offset = state->m_Frames[count - 1].StackOffset + reg_offset;
        size_t needed = static_cast<size_t>(new_offset) + max_regs;
        if (needed > state->m_Stack.size()) [[unlikely]]
            return false;

        state->m_FrameConsts[count] = consts;
        state->m_Frames[count] = CallFrame{
            .IP = ip,
            .StackOffset = new_offset,
            .ProtoId = proto_id,
        };
        state->m_FrameCount = count + 1;
        return true;
    }

    ZN_NOINLINE ZN_COLD StepRet Executor::StepCallSlow(State* state, const Instruction* ip, Value* regs,
                                                       const Value* consts, const DispatchTable* table)
    {
        const Instruction inst = *ip++;
        auto [a, Bx] = inst.Extract<Format::iABx, 2>();
        state->CurrentFrame().IP = ip;
        const Instruction* call_ip = ip - 1;
        const Module& module = state->GetModule();
        const Proto& proto = module.GetProto(Bx);
        const Instruction* new_ip = module.GetCode(Bx).data();
        const Value* new_consts = module.GetConsts(Bx).data();

        if (auto err = PushFrame(state, a, Bx, proto.MaxRegs, new_ip, new_consts); err != RuntimeErrorCode::None)
            [[unlikely]]
        {
            state->Trap(err, call_ip);
            ZN_HALT();
        }
        ip = new_ip;
        regs = state->CurrentRegs();
        consts = new_consts;
        ZN_NEXT();
    }

    template <uint32_t Slot>
    StepRet Executor::Step(State* state, const Instruction* ip, Value* regs, const Value* consts,
                           [[maybe_unused]] const DispatchTable* table)
    {
        constexpr SlotInfo info = SLOT_INFO[Slot];
        constexpr Opcode op = info.op;
        constexpr Type ty = info.ty;
        constexpr Format fm = info.format;
        const Instruction inst = *ip++;

        if constexpr (op == Opcode::LoadConst)
        {
            ZN_EXTRACT(iABx, a, bx);
            ZN_CORE_ASSERT(bx < state->GetModule().GetProto(state->CurrentFrame().ProtoId).ConstCount,
                           "Constant index out of bounds");
            regs[a].u64 = consts[bx].u64;
        }
        else if constexpr (op == Opcode::LoadImm)
        {
            ZN_EXTRACT(iAsBx, a, sbx);
            regs[a].SetAs<Type::I64>(static_cast<int64_t>(sbx));
        }
        else if constexpr (op == Opcode::Mov)
        {
            ZN_EXTRACT(iABC, a, b);
            regs[a].u64 = regs[b].u64;
        }
        else if constexpr (op == Opcode::MovN)
        {
            ZN_EXTRACT(iABC, a, b, c);
            ZN_CORE_ASSERT(static_cast<uint16_t>(a) + c <= 256 && static_cast<uint16_t>(b) + c <= 256,
                           "MovN register range out of bounds");
            if (a < b)
                for (uint8_t i = 0; i < c; ++i)
                    regs[a + i] = regs[b + i];
            else if (a > b)
            {
                ZN_NOVEC
                for (uint8_t i = c; i > 0; --i)
                    regs[a + i - 1] = regs[b + i - 1];
            }
        }
        else if constexpr (op == Opcode::Add)
        {
            ZN_EXTRACT(iABC, a, b, c);
            regs[a].SetAs<ty>(regs[b].GetAs<ty>() + regs[c].GetAs<ty>());
        }
        else if constexpr (op == Opcode::Sub)
        {
            ZN_EXTRACT(iABC, a, b, c);
            regs[a].SetAs<ty>(regs[b].GetAs<ty>() - regs[c].GetAs<ty>());
        }
        else if constexpr (op == Opcode::Mul)
        {
            ZN_EXTRACT(iABC, a, b, c);
            regs[a].SetAs<ty>(regs[b].GetAs<ty>() * regs[c].GetAs<ty>());
        }
        else if constexpr (op == Opcode::Div)
        {
            ZN_EXTRACT(iABC, a, b, c);
            regs[a].SetAs<ty>(regs[b].GetAs<ty>() / regs[c].GetAs<ty>());
        }
        else if constexpr (op == Opcode::DivS)
        {
            ZN_EXTRACT(iABC, a, b, c);
            auto lhs = regs[b].GetAs<ty>();
            auto rhs = regs[c].GetAs<ty>();
            if (rhs == 0) [[unlikely]]
                ZN_TRAP(RuntimeErrorCode::DivisionByZero);
            if (lhs == std::numeric_limits<decltype(lhs)>::min() && rhs == -1) [[unlikely]]
                ZN_TRAP(RuntimeErrorCode::IntegerOverflow);
            regs[a].SetAs<ty>(lhs / rhs);
        }
        else if constexpr (op == Opcode::DivS8 || op == Opcode::DivS16)
        {
            ZN_EXTRACT(iABC, a, b, c);
            using NarrowT = std::conditional_t<op == Opcode::DivS8, int8_t, int16_t>;
            int32_t lhs = static_cast<NarrowT>(regs[b].GetAs<Type::I32>());
            int32_t rhs = static_cast<NarrowT>(regs[c].GetAs<Type::I32>());
            if (rhs == 0) [[unlikely]]
                ZN_TRAP(RuntimeErrorCode::DivisionByZero);
            if (lhs == std::numeric_limits<NarrowT>::min() && rhs == -1) [[unlikely]]
                ZN_TRAP(RuntimeErrorCode::IntegerOverflow);
            regs[a].SetAs<Type::I32>(lhs / rhs);
        }
        else if constexpr (op == Opcode::DivU)
        {
            ZN_EXTRACT(iABC, a, b, c);
            auto rhs = regs[c].GetAs<ty>();
            if (rhs == 0) [[unlikely]]
                ZN_TRAP(RuntimeErrorCode::DivisionByZero);
            regs[a].SetAs<ty>(regs[b].GetAs<ty>() / rhs);
        }
        else if constexpr (op == Opcode::RemS)
        {
            ZN_EXTRACT(iABC, a, b, c);
            auto lhs = regs[b].GetAs<ty>();
            auto rhs = regs[c].GetAs<ty>();
            if (rhs == 0) [[unlikely]]
                ZN_TRAP(RuntimeErrorCode::DivisionByZero);
            if (lhs == std::numeric_limits<decltype(lhs)>::min() && rhs == -1) [[unlikely]]
                ZN_TRAP(RuntimeErrorCode::IntegerOverflow);
            regs[a].SetAs<ty>(lhs % rhs);
        }
        else if constexpr (op == Opcode::RemS8 || op == Opcode::RemS16)
        {
            ZN_EXTRACT(iABC, a, b, c);
            using NarrowT = std::conditional_t<op == Opcode::RemS8, int8_t, int16_t>;
            int32_t lhs = static_cast<NarrowT>(regs[b].GetAs<Type::I32>());
            int32_t rhs = static_cast<NarrowT>(regs[c].GetAs<Type::I32>());
            if (rhs == 0) [[unlikely]]
                ZN_TRAP(RuntimeErrorCode::DivisionByZero);
            if (lhs == std::numeric_limits<NarrowT>::min() && rhs == -1) [[unlikely]]
                ZN_TRAP(RuntimeErrorCode::IntegerOverflow);
            regs[a].SetAs<Type::I32>(lhs % rhs);
        }
        else if constexpr (op == Opcode::RemU)
        {
            ZN_EXTRACT(iABC, a, b, c);
            auto rhs = regs[c].GetAs<ty>();
            if (rhs == 0) [[unlikely]]
                ZN_TRAP(RuntimeErrorCode::DivisionByZero);
            regs[a].SetAs<ty>(regs[b].GetAs<ty>() % rhs);
        }
        else if constexpr (op == Opcode::Neg)
        {
            ZN_EXTRACT(iABC, a, b);
            if constexpr (ty == Type::I32)
                regs[a].SetAs<Type::U32>(0u - regs[b].GetAs<Type::U32>());
            else if constexpr (ty == Type::I64)
                regs[a].SetAs<Type::U64>(0ull - regs[b].GetAs<Type::U64>());
            else
                regs[a].SetAs<ty>(-regs[b].GetAs<ty>());
        }
        else if constexpr (op == Opcode::Eq)
        {
            ZN_EXTRACT(iABC, a, b, c);
            regs[a].u64 = static_cast<uint64_t>(regs[b].GetAs<ty>() == regs[c].GetAs<ty>());
        }
        else if constexpr (op == Opcode::Ne)
        {
            ZN_EXTRACT(iABC, a, b, c);
            regs[a].u64 = static_cast<uint64_t>(regs[b].GetAs<ty>() != regs[c].GetAs<ty>());
        }
        else if constexpr (op == Opcode::Lt)
        {
            ZN_EXTRACT(iABC, a, b, c);
            regs[a].u64 = static_cast<uint64_t>(regs[b].GetAs<ty>() < regs[c].GetAs<ty>());
        }
        else if constexpr (op == Opcode::Le)
        {
            ZN_EXTRACT(iABC, a, b, c);
            regs[a].u64 = static_cast<uint64_t>(regs[b].GetAs<ty>() <= regs[c].GetAs<ty>());
        }
        else if constexpr (op == Opcode::LNot)
        {
            ZN_EXTRACT(iABC, a, b);
            regs[a].u64 = (regs[b].u64 == 0) ? 1 : 0;
        }
        else if constexpr (op == Opcode::Cast)
        {
            ZN_EXTRACT(iABC, a, b, c);
            ZN_CORE_ASSERT(c < static_cast<uint8_t>(CastKind::Count), "Invalid CastKind");
            ApplyCast(regs[a], regs[b], static_cast<CastKind>(c));
        }
        else if constexpr (op == Opcode::Jmp)
        {
            ZN_EXTRACT(iAsBx, a, sbx);
            ip += sbx;
            ZN_CORE_ASSERT(ip >= state->GetModule().GetCode(state->CurrentFrame().ProtoId).data() &&
                               ip < state->GetModule().GetCode(state->CurrentFrame().ProtoId).data() +
                                        state->GetModule().GetCode(state->CurrentFrame().ProtoId).size(),
                           "Jump target out of bounds");
        }
        else if constexpr (op == Opcode::Jz)
        {
            ZN_EXTRACT(iAsBx, a, sbx);
            if (regs[a].u64 == 0)
            {
                ip += sbx;
                ZN_CORE_ASSERT(ip >= state->GetModule().GetCode(state->CurrentFrame().ProtoId).data() &&
                                   ip < state->GetModule().GetCode(state->CurrentFrame().ProtoId).data() +
                                            state->GetModule().GetCode(state->CurrentFrame().ProtoId).size(),
                               "Jump target out of bounds");
            }
        }
        else if constexpr (op == Opcode::Jnz)
        {
            ZN_EXTRACT(iAsBx, a, sbx);
            if (regs[a].u64 != 0)
            {
                ip += sbx;
                ZN_CORE_ASSERT(ip >= state->GetModule().GetCode(state->CurrentFrame().ProtoId).data() &&
                                   ip < state->GetModule().GetCode(state->CurrentFrame().ProtoId).data() +
                                            state->GetModule().GetCode(state->CurrentFrame().ProtoId).size(),
                               "Jump target out of bounds");
            }
        }
        else if constexpr (op == Opcode::Call)
        {
            ZN_EXTRACT(iABx, a, Bx);
            state->CurrentFrame().IP = ip;
            const Instruction* call_ip = ip - 1;

            const Module& module = state->GetModule();
            ZN_CORE_ASSERT(Bx < module.GetNumProtos(), "Proto index out of bounds");

            const Proto& proto = module.GetProto(Bx);
            ZN_CORE_ASSERT(proto.CodeCount > 0, "Target proto has empty code");

            // Register window overlap: callee R0 aliases caller R[a].
            const Instruction* new_ip = module.GetCode(Bx).data();
            const Value* new_consts = module.GetConsts(Bx).data();
            if (!TryPushFrame(state, a, Bx, proto.MaxRegs, new_ip, new_consts)) [[unlikely]]
            { ZN_MUSTTAIL return StepCallSlow(state, call_ip, regs, consts, table); }
            ip = new_ip;
            regs = state->CurrentRegs();
            consts = new_consts;
        }
        else if constexpr (op == Opcode::Ret)
        {
            ZN_EXTRACT(iABC, a);
            if (a != 0) regs[0] = regs[a];
            if (state->GetFrameDepth() == 1) [[unlikely]]
            {
                state->CurrentFrame().IP = ip;
                ZN_HALT();
            }

            state->PopFrame();

            const CallFrame& caller = state->CurrentFrame();
            ip = caller.IP;
            regs = state->CurrentRegs();
            consts = state->CurrentConsts();
        }
        else if constexpr (op == Opcode::RetN)
        {
            ZN_EXTRACT(iABC, a, b);
            ZN_CORE_ASSERT(static_cast<uint16_t>(a) + b <= 256, "RetN register range out of bounds");
            // Copy return values to callee R[0..b-1], which aliases caller
            // R[call_a..call_a+b-1].
            if (b != 0 && a != 0)
                for (uint8_t i = 0; i < b; ++i)
                    regs[i] = regs[a + i];
            if (state->GetFrameDepth() == 1) [[unlikely]]
            {
                state->CurrentFrame().IP = ip;
                ZN_HALT();
            }

            state->PopFrame();

            const CallFrame& caller = state->CurrentFrame();
            ip = caller.IP;
            regs = state->CurrentRegs();
            consts = state->CurrentConsts();
        }
        else if constexpr (op == Opcode::Halt)
        {
            state->CurrentFrame().IP = ip;
            ZN_HALT();
        }
        else
            static_assert(always_false_v<Slot>, "unhandled opcode in step");
        ZN_NEXT();
    }

    const Executor::DispatchTable Executor::STEP_TABLE =
        []<std::size_t... Is>(std::index_sequence<Is...>)
    {
        return Executor::DispatchTable{{&Executor::Step<Is>...}};
    }(std::make_index_sequence<DISPATCH_SIZE>{});

    bool Executor::Execute(State& state) noexcept
    {
        ZN_CORE_ASSERT(!state.IsFramesEmpty(), "Execute() called without active frame");
        CallFrame& frame = state.CurrentFrame();
        [[maybe_unused]] const Module& module = state.GetModule();
        ZN_CORE_ASSERT(module.GetProto(frame.ProtoId).CodeCount > 0, "Entry proto has empty code");

        const Instruction* ip = frame.IP;
        ZN_CORE_ASSERT(ip != nullptr, "Null instruction pointer");
        Value* regs = state.CurrentRegs();
        const Value* consts = state.CurrentConsts();

#if ZN_HAS_MUSTTAIL
        STEP_TABLE.entries[ip->Slot()](&state, ip, regs, consts, &STEP_TABLE);
#else
        while (ip != nullptr)
        {
            ip =
                STEP_TABLE.entries[ip->Slot()](&state, ip, state.CurrentRegs(),
                                               state.CurrentConsts(), &STEP_TABLE);
        }
#endif
        return !state.HasError();
    }
} 
