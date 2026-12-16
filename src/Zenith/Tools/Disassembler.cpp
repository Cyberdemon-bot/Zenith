#include "Zenith/Tools/Disassembler.h"

#include "Zenith/VM/Instruction.h"
#include "Zenith/VM/Opcode.h"
#include "Zenith/VM/Proto.h"

#include <cstddef>
#include <cstdint>
#include <format>
#include <ostream>
#include <sstream>
#include <string>
#include <string_view>

namespace Zenith {
namespace {

    std::string_view OpcodeName(Opcode op)
    {
        switch (op)
        {
            case Opcode::LoadConst: return "LoadConst";
            case Opcode::LoadImm:   return "LoadImm";
            case Opcode::Mov:       return "Mov";
            case Opcode::MovN:      return "MovN";
            case Opcode::Add:       return "Add";
            case Opcode::Sub:       return "Sub";
            case Opcode::Mul:       return "Mul";
            case Opcode::Div:       return "Div";
            case Opcode::DivS:      return "DivS";
            case Opcode::DivS8:     return "DivS8";
            case Opcode::DivS16:    return "DivS16";
            case Opcode::DivU:      return "DivU";
            case Opcode::RemS:      return "RemS";
            case Opcode::RemS8:     return "RemS8";
            case Opcode::RemS16:    return "RemS16";
            case Opcode::RemU:      return "RemU";
            case Opcode::Neg:       return "Neg";
            case Opcode::Eq:        return "Eq";
            case Opcode::Ne:        return "Ne";
            case Opcode::Lt:        return "Lt";
            case Opcode::Le:        return "Le";
            case Opcode::LNot:      return "LNot";
            case Opcode::Cast:      return "Cast";
            case Opcode::Jmp:       return "Jmp";
            case Opcode::Jz:        return "Jz";
            case Opcode::Jnz:       return "Jnz";
            case Opcode::Call:      return "Call";
            case Opcode::Ret:       return "Ret";
            case Opcode::RetN:      return "RetN";
            case Opcode::Halt:      return "Halt";
            default:                return "Unknown";
        }
    }

    std::string_view TypeSuffix(Type ty)
    {
        switch (ty)
        {
            case Type::U32:  return ".U32";
            case Type::I32:  return ".I32";
            case Type::F32:  return ".F32";
            case Type::U64:  return ".U64";
            case Type::I64:  return ".I64";
            case Type::F64:  return ".F64";
            case Type::REF:  return ".REF";
            case Type::None: return "";
            default:         return "";
        }
    }

    std::string_view CastKindName(uint8_t raw)
    {
        switch (static_cast<CastKind>(raw))
        {
            case CastKind::TruncI8:  return "TruncI8";
            case CastKind::TruncI16: return "TruncI16";
            case CastKind::TruncU8:  return "TruncU8";
            case CastKind::TruncU16: return "TruncU16";
            case CastKind::I32ToI64: return "I32ToI64";
            case CastKind::I64ToI32: return "I64ToI32";
            case CastKind::I32ToF32: return "I32ToF32";
            case CastKind::I32ToF64: return "I32ToF64";
            case CastKind::U32ToF32: return "U32ToF32";
            case CastKind::U32ToF64: return "U32ToF64";
            case CastKind::I64ToF32: return "I64ToF32";
            case CastKind::I64ToF64: return "I64ToF64";
            case CastKind::U64ToF32: return "U64ToF32";
            case CastKind::U64ToF64: return "U64ToF64";
            case CastKind::F32ToI8:  return "F32ToI8";
            case CastKind::F32ToU8:  return "F32ToU8";
            case CastKind::F32ToI16: return "F32ToI16";
            case CastKind::F32ToU16: return "F32ToU16";
            case CastKind::F32ToI32: return "F32ToI32";
            case CastKind::F32ToU32: return "F32ToU32";
            case CastKind::F32ToI64: return "F32ToI64";
            case CastKind::F32ToU64: return "F32ToU64";
            case CastKind::F64ToI8:  return "F64ToI8";
            case CastKind::F64ToU8:  return "F64ToU8";
            case CastKind::F64ToI16: return "F64ToI16";
            case CastKind::F64ToU16: return "F64ToU16";
            case CastKind::F64ToI32: return "F64ToI32";
            case CastKind::F64ToU32: return "F64ToU32";
            case CastKind::F64ToI64: return "F64ToI64";
            case CastKind::F64ToU64: return "F64ToU64";
            case CastKind::F32ToF64: return "F32ToF64";
            case CastKind::F64ToF32: return "F64ToF32";
            case CastKind::ToBool:   return "ToBool";
            default:                 return "UnknownCast";
        }
    }

    void EmitInstruction(const Instruction& inst, std::ostream& os)
    {
        uint8_t slot = inst.Slot();
        if (slot >= DISPATCH_SIZE)
        {
            os << "InvalidSlot " << static_cast<int>(slot);
            return;
        }
        const SlotInfo& info = SLOT_INFO[slot];
        os << OpcodeName(info.op) << TypeSuffix(info.ty);

        switch (info.format)
        {
            case Format::iNone:
                break;

            case Format::iABC:
            {
                auto [a, b, c] = inst.Extract<Format::iABC>();
                if (info.op == Opcode::Mov || info.op == Opcode::Neg || info.op == Opcode::LNot)
                    os << " R" << static_cast<int>(a) << ", R" << static_cast<int>(b);
                else if (info.op == Opcode::MovN)
                    os << " R" << static_cast<int>(a) << ", R" << static_cast<int>(b)
                       << ", " << static_cast<int>(c);
                else if (info.op == Opcode::Ret)
                    os << " R" << static_cast<int>(a);
                else if (info.op == Opcode::RetN)
                    os << " R" << static_cast<int>(a) << ", " << static_cast<int>(b);
                else if (info.op == Opcode::Cast)
                    os << " R" << static_cast<int>(a) << ", R" << static_cast<int>(b)
                       << ", " << CastKindName(c);
                else
                    os << " R" << static_cast<int>(a) << ", R" << static_cast<int>(b)
                       << ", R" << static_cast<int>(c);
                break;
            }

            case Format::iABx:
            {
                auto [a, bx] = inst.Extract<Format::iABx>();
                if (info.op == Opcode::LoadConst)
                    os << " R" << static_cast<int>(a) << ", K" << bx;
                else if (info.op == Opcode::Call)
                    os << " R" << static_cast<int>(a) << ", Proto#" << bx;
                else
                    os << " R" << static_cast<int>(a) << ", " << bx;
                break;
            }

            case Format::iAsBx:
            {
                auto [a, sbx] = inst.Extract<Format::iAsBx>();
                if (info.op == Opcode::LoadImm)
                    os << " R" << static_cast<int>(a) << ", " << sbx;
                else if (info.op == Opcode::Jmp)
                    os << ' ' << (sbx >= 0 ? "+" : "") << sbx;
                else if (info.op == Opcode::Jz || info.op == Opcode::Jnz)
                    os << " R" << static_cast<int>(a) << ", " << (sbx >= 0 ? "+" : "") << sbx;
                else
                    os << " R" << static_cast<int>(a) << ", " << sbx;
                break;
            }

            case Format::iAx:
            {
                auto [ax] = inst.Extract<Format::iAx>();
                os << ' ' << ax;
                break;
            }
        }
    }

} // namespace

void Disassembler::DisassembleProto(const Module& module, uint16_t proto_id, std::ostream& os)
{
    if (proto_id >= module.GetNumProtos()) return;

    const Proto& p = module.GetProto(proto_id);
    auto consts = module.GetConsts(proto_id);
    auto code = module.GetCode(proto_id);

    os << ".proto " << proto_id;
    if (module.HasEntry() && module.GetEntry() == proto_id)
        os << " entry";
    os << '\n';
    os << ".params " << static_cast<int>(p.NumParams) << '\n';
    os << ".returns " << static_cast<int>(p.NumReturn) << '\n';
    os << ".regs " << static_cast<int>(p.MaxRegs) << '\n';

    for (const Value& v : consts)
        os << std::format(".const 0x{:016x}\n", v.u64);

    for (const Instruction& inst : code)
    {
        EmitInstruction(inst, os);
        os << '\n';
    }
}

void Disassembler::Disassemble(const Module& module, std::ostream& os)
{
    const uint16_t count = module.GetNumProtos();
    for (uint16_t id = 0; id < count; ++id)
    {
        if (id > 0) os << '\n';
        DisassembleProto(module, id, os);
    }
}

std::string Disassembler::Disassemble(const Module& module)
{
    std::ostringstream ss;
    Disassemble(module, ss);
    return ss.str();
}

} // namespace Zenith
