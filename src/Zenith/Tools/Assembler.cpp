#include "Zenith/Tools/Assembler.h"

#include "Zenith/VM/Instruction.h"
#include "Zenith/VM/Opcode.h"
#include "Zenith/VM/Proto.h"

#include <algorithm>
#include <bit>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace Zenith {
namespace {

    std::string_view Trim(std::string_view s)
    {
        size_t start = s.find_first_not_of(" \t\r\n");
        if (start == std::string_view::npos) return "";
        size_t end = s.find_last_not_of(" \t\r\n");
        return s.substr(start, end - start + 1);
    }

    std::string_view StripComment(std::string_view s)
    {
        size_t pos = s.find(';');
        if (pos != std::string_view::npos) s = s.substr(0, pos);
        pos = s.find("//");
        if (pos != std::string_view::npos) s = s.substr(0, pos);
        return Trim(s);
    }

    std::vector<std::string_view> SplitTokens(std::string_view s)
    {
        std::vector<std::string_view> tokens;
        size_t i = 0;
        while (i < s.size())
        {
            while (i < s.size() && (s[i] == ' ' || s[i] == '\t' || s[i] == ',')) ++i;
            if (i >= s.size()) break;
            size_t start = i;
            while (i < s.size() && s[i] != ' ' && s[i] != '\t' && s[i] != ',') ++i;
            tokens.push_back(s.substr(start, i - start));
        }
        return tokens;
    }

    std::string_view StripLeadingPlus(std::string_view tok)
    {
        if (tok.size() >= 2 && tok[0] == '+' && tok[1] >= '0' && tok[1] <= '9')
            tok.remove_prefix(1);
        return tok;
    }

    bool ParseRegister(std::string_view tok, uint8_t& outReg)
    {
        if (tok.empty()) return false;
        if (tok[0] == 'R' || tok[0] == 'r') tok.remove_prefix(1);
        if (tok.empty()) return false;
        int val = 0;
        auto [ptr, ec] = std::from_chars(tok.data(), tok.data() + tok.size(), val);
        if (ec != std::errc() || ptr != tok.data() + tok.size() || val < 0 || val >= INVALID_REG) return false;
        outReg = static_cast<uint8_t>(val);
        return true;
    }

    bool ParseU16(std::string_view tok, uint16_t& outVal)
    {
        if (tok.empty()) return false;
        if (tok[0] == 'K' || tok[0] == 'k') tok.remove_prefix(1);
        if (tok.starts_with("Proto#")) tok.remove_prefix(6);
        if (tok.empty()) return false;
        int val = 0;
        auto [ptr, ec] = std::from_chars(tok.data(), tok.data() + tok.size(), val);
        if (ec != std::errc() || ptr != tok.data() + tok.size() || val < 0 || val > 65535) return false;
        outVal = static_cast<uint16_t>(val);
        return true;
    }

    bool ParseI16(std::string_view tok, int16_t& outVal)
    {
        tok = StripLeadingPlus(tok);
        if (tok.empty()) return false;
        int val = 0;
        auto [ptr, ec] = std::from_chars(tok.data(), tok.data() + tok.size(), val);
        if (ec != std::errc() || ptr != tok.data() + tok.size() || val < -32768 || val > 32767) return false;
        outVal = static_cast<int16_t>(val);
        return true;
    }

    bool ParseU64Hex(std::string_view tok, uint64_t& outVal)
    {
        if (tok.size() <= 2 || tok[0] != '0' || (tok[1] != 'x' && tok[1] != 'X'))
            return false;
        tok.remove_prefix(2);
        auto [ptr, ec] = std::from_chars(tok.data(), tok.data() + tok.size(), outVal, 16);
        return ec == std::errc() && ptr == tok.data() + tok.size();
    }

    std::optional<Opcode> ParseOpcode(std::string_view name)
    {
        if (name == "LoadConst") return Opcode::LoadConst;
        if (name == "LoadImm")   return Opcode::LoadImm;
        if (name == "Mov")       return Opcode::Mov;
        if (name == "MovN")      return Opcode::MovN;
        if (name == "Add")       return Opcode::Add;
        if (name == "Sub")       return Opcode::Sub;
        if (name == "Mul")       return Opcode::Mul;
        if (name == "Div")       return Opcode::Div;
        if (name == "DivS")      return Opcode::DivS;
        if (name == "DivS8")     return Opcode::DivS8;
        if (name == "DivS16")    return Opcode::DivS16;
        if (name == "DivU")      return Opcode::DivU;
        if (name == "RemS")      return Opcode::RemS;
        if (name == "RemS8")     return Opcode::RemS8;
        if (name == "RemS16")    return Opcode::RemS16;
        if (name == "RemU")      return Opcode::RemU;
        if (name == "Neg")       return Opcode::Neg;
        if (name == "Eq")        return Opcode::Eq;
        if (name == "Ne")        return Opcode::Ne;
        if (name == "Lt")        return Opcode::Lt;
        if (name == "Le")        return Opcode::Le;
        if (name == "LNot")      return Opcode::LNot;
        if (name == "Cast")      return Opcode::Cast;
        if (name == "Jmp")       return Opcode::Jmp;
        if (name == "Jz")        return Opcode::Jz;
        if (name == "Jnz")       return Opcode::Jnz;
        if (name == "Call")      return Opcode::Call;
        if (name == "Ret")       return Opcode::Ret;
        if (name == "RetN")      return Opcode::RetN;
        if (name == "Halt")      return Opcode::Halt;
        return std::nullopt;
    }

    Type ParseType(std::string_view name)
    {
        if (name == "U32") return Type::U32;
        if (name == "I32") return Type::I32;
        if (name == "F32") return Type::F32;
        if (name == "U64") return Type::U64;
        if (name == "I64") return Type::I64;
        if (name == "F64") return Type::F64;
        if (name == "REF") return Type::REF;
        return Type::None;
    }

    std::optional<CastKind> ParseCastKind(std::string_view name)
    {
        if (name == "TruncI8")  return CastKind::TruncI8;
        if (name == "TruncI16") return CastKind::TruncI16;
        if (name == "TruncU8")  return CastKind::TruncU8;
        if (name == "TruncU16") return CastKind::TruncU16;
        if (name == "I32ToI64") return CastKind::I32ToI64;
        if (name == "I64ToI32") return CastKind::I64ToI32;
        if (name == "I32ToF32") return CastKind::I32ToF32;
        if (name == "I32ToF64") return CastKind::I32ToF64;
        if (name == "U32ToF32") return CastKind::U32ToF32;
        if (name == "U32ToF64") return CastKind::U32ToF64;
        if (name == "I64ToF32") return CastKind::I64ToF32;
        if (name == "I64ToF64") return CastKind::I64ToF64;
        if (name == "U64ToF32") return CastKind::U64ToF32;
        if (name == "U64ToF64") return CastKind::U64ToF64;
        if (name == "F32ToI8")  return CastKind::F32ToI8;
        if (name == "F32ToU8")  return CastKind::F32ToU8;
        if (name == "F32ToI16") return CastKind::F32ToI16;
        if (name == "F32ToU16") return CastKind::F32ToU16;
        if (name == "F32ToI32") return CastKind::F32ToI32;
        if (name == "F32ToU32") return CastKind::F32ToU32;
        if (name == "F32ToI64") return CastKind::F32ToI64;
        if (name == "F32ToU64") return CastKind::F32ToU64;
        if (name == "F64ToI8")  return CastKind::F64ToI8;
        if (name == "F64ToU8")  return CastKind::F64ToU8;
        if (name == "F64ToI16") return CastKind::F64ToI16;
        if (name == "F64ToU16") return CastKind::F64ToU16;
        if (name == "F64ToI32") return CastKind::F64ToI32;
        if (name == "F64ToU32") return CastKind::F64ToU32;
        if (name == "F64ToI64") return CastKind::F64ToI64;
        if (name == "F64ToU64") return CastKind::F64ToU64;
        if (name == "F32ToF64") return CastKind::F32ToF64;
        if (name == "F64ToF32") return CastKind::F64ToF32;
        if (name == "ToBool")   return CastKind::ToBool;
        return std::nullopt;
    }

    bool ParseTypedConst(Type ty, std::string_view valStr, Value& outVal)
    {
        if (valStr.empty()) return false;
        switch (ty)
        {
            case Type::I32:
            {
                auto s = StripLeadingPlus(valStr);
                int32_t v = 0;
                auto [ptr, ec] = std::from_chars(s.data(), s.data() + s.size(), v);
                if (ec != std::errc() || ptr != s.data() + s.size()) return false;
                outVal.SetAs<Type::I32>(v);
                return true;
            }
            case Type::U32:
            {
                auto s = StripLeadingPlus(valStr);
                uint32_t v = 0;
                auto [ptr, ec] = std::from_chars(s.data(), s.data() + s.size(), v);
                if (ec != std::errc() || ptr != s.data() + s.size()) return false;
                outVal.SetAs<Type::U32>(v);
                return true;
            }
            case Type::I64:
            {
                auto s = StripLeadingPlus(valStr);
                int64_t v = 0;
                auto [ptr, ec] = std::from_chars(s.data(), s.data() + s.size(), v);
                if (ec != std::errc() || ptr != s.data() + s.size()) return false;
                outVal.SetAs<Type::I64>(v);
                return true;
            }
            case Type::U64:
            case Type::REF:
            {
                uint64_t v = 0;
                if (valStr.size() > 2 && valStr[0] == '0' && (valStr[1] == 'x' || valStr[1] == 'X'))
                {
                    if (!ParseU64Hex(valStr, v)) return false;
                }
                else
                {
                    auto s = StripLeadingPlus(valStr);
                    auto [ptr, ec] = std::from_chars(s.data(), s.data() + s.size(), v);
                    if (ec != std::errc() || ptr != s.data() + s.size()) return false;
                }
                outVal.SetAs<Type::U64>(v);
                return true;
            }
            case Type::F32:
            {
                auto s = StripLeadingPlus(valStr);
                float v = 0.0f;
                auto [ptr, ec] = std::from_chars(s.data(), s.data() + s.size(), v);
                if (ec != std::errc() || ptr != s.data() + s.size()) return false;
                outVal.SetAs<Type::F32>(v);
                return true;
            }
            case Type::F64:
            {
                auto s = StripLeadingPlus(valStr);
                double v = 0.0;
                auto [ptr, ec] = std::from_chars(s.data(), s.data() + s.size(), v);
                if (ec != std::errc() || ptr != s.data() + s.size()) return false;
                outVal.SetAs<Type::F64>(v);
                return true;
            }
            default:
                return false;
        }
    }

    struct PendingJump
    {
        uint32_t instIdx;
        std::string label;
        size_t lineNo;
    };

    struct PendingNumericJump
    {
        uint32_t instIdx;
        int16_t sbx;
        size_t lineNo;
    };

    struct PendingConstRef
    {
        uint16_t bx;
        size_t lineNo;
    };

    struct PendingCallRef
    {
        uint16_t protoId;
        size_t lineNo;
    };

    bool AssembleProtoImpl(ProtoBuilder& builder, std::string_view source, size_t baseLine,
                           std::vector<PendingCallRef>* outCalls, std::string* outError)
    {
        builder.Clear();

        std::unordered_map<std::string, uint32_t> labelTable;
        std::vector<PendingJump> pendingJumps;
        std::vector<PendingNumericJump> numericJumps;
        std::vector<PendingConstRef> constRefs;

        size_t  pos             = 0;
        size_t  lineNo          = baseLine;
        uint8_t highestReg      = 0;
        bool    usedAnyReg      = false;
        bool    hasExplicitRegs = false;

        auto fail = [&](const std::string& msg) -> bool {
            if (outError) *outError = "Line " + std::to_string(lineNo) + ": " + msg;
            return false;
        };

        auto noteReg = [&](uint8_t r) {
            usedAnyReg = true;
            highestReg = std::max(highestReg, r);
        };

        while (pos < source.size())
        {
            size_t nextLine = source.find('\n', pos);
            if (nextLine == std::string_view::npos) nextLine = source.size();
            std::string_view rawLine = source.substr(pos, nextLine - pos);
            pos = nextLine + 1;
            ++lineNo;

            std::string_view line = StripComment(rawLine);
            if (line.empty()) continue;

            if (line.back() == ':')
            {
                std::string label(Trim(line.substr(0, line.size() - 1)));
                if (label.empty()) return fail("Empty label");
                if (labelTable.contains(label)) return fail("Duplicate label '" + label + "'");
                labelTable[label] = builder.GetCodeSize();
                continue;
            }

            auto tokens = SplitTokens(line);
            if (tokens.empty()) continue;
            std::string_view head = tokens[0];

            // Directives
            if (head == ".params")
            {
                if (tokens.size() != 2) return fail(".params requires <count>");
                int p = 0;
                auto [ptr, ec] = std::from_chars(tokens[1].data(), tokens[1].data() + tokens[1].size(), p);
                if (ec != std::errc() || ptr != tokens[1].data() + tokens[1].size() || p < 0 || p > INVALID_REG)
                    return fail("Invalid .params count '" + std::string(tokens[1]) + "'");
                builder.SetNumParams(static_cast<uint8_t>(p));
                continue;
            }
            if (head == ".returns")
            {
                if (tokens.size() != 2) return fail(".returns requires <count>");
                int r = 0;
                auto [ptr, ec] = std::from_chars(tokens[1].data(), tokens[1].data() + tokens[1].size(), r);
                if (ec != std::errc() || ptr != tokens[1].data() + tokens[1].size() || r < 0 || r > INVALID_REG)
                    return fail("Invalid .returns count '" + std::string(tokens[1]) + "'");
                builder.SetNumReturn(static_cast<uint8_t>(r));
                continue;
            }
            if (head == ".regs")
            {
                if (tokens.size() != 2) return fail(".regs requires <count>");
                int r = 0;
                auto [ptr, ec] = std::from_chars(tokens[1].data(), tokens[1].data() + tokens[1].size(), r);
                if (ec != std::errc() || ptr != tokens[1].data() + tokens[1].size() || r < 0 || r > 255)
                    return fail("Invalid .regs count '" + std::string(tokens[1]) + "'");
                builder.SetMaxRegs(static_cast<uint8_t>(r));
                hasExplicitRegs = true;
                continue;
            }
            if (head == ".const")
            {
                Value val{};
                if (tokens.size() == 2)
                {
                    uint64_t rawBits = 0;
                    if (!ParseU64Hex(tokens[1], rawBits))
                        return fail("Invalid raw hex .const value '" + std::string(tokens[1]) + "'");
                    val = Value(rawBits);
                }
                else if (tokens.size() == 3)
                {
                    Type ty = ParseType(tokens[1]);
                    if (ty == Type::None)
                        return fail("Unknown .const type '" + std::string(tokens[1]) + "'");
                    if (!ParseTypedConst(ty, tokens[2], val))
                        return fail("Invalid .const value '" + std::string(tokens[2]) + "'");
                }
                else
                {
                    return fail(".const requires <0xhex> or <type> <value>");
                }

                if (builder.GetConstSize() > MAX_Bx)
                    return fail("Constant pool overflow (max 65536)");
                builder.PushConstant(val);
                continue;
            }

            // Opcode + optional .Type suffix
            std::string_view opStr = head;
            Type ty = Type::None;
            size_t dotPos = head.find('.');
            if (dotPos != std::string_view::npos)
            {
                opStr = head.substr(0, dotPos);
                ty = ParseType(head.substr(dotPos + 1));
            }

            auto opOpt = ParseOpcode(opStr);
            if (!opOpt) return fail("Unknown opcode '" + std::string(opStr) + "'");

            Opcode op = *opOpt;
            uint32_t oi = static_cast<uint32_t>(op);
            if (dotPos != std::string_view::npos && OPCODE_INFO[oi].variants == 1)
                return fail("Type suffix not supported for opcode '" + std::string(opStr) + "'");

            uint32_t slot = (OPCODE_INFO[oi].variants == 1)
                          ? OPCODE_BASE[oi]
                          : OPCODE_DISPATCH[oi][static_cast<uint32_t>(ty)];
            if (slot == INVALID_HANDLER)
                return fail("Type not supported for opcode '" + std::string(opStr) + "'");

            Format fmt = SLOT_INFO[slot].format;
            Instruction inst;

            switch (fmt)
            {
            case Format::iNone:
                if (tokens.size() != 1)
                    return fail("Opcode '" + std::string(opStr) + "' takes no operands");
                inst.raw = slot << 24;
                break;

            case Format::iABC:
            {
                uint8_t a = 0, b = 0, c = 0;
                if (op == Opcode::Ret)
                {
                    if (tokens.size() > 2)
                        return fail("Ret takes at most 1 register operand (use RetN for multi-register returns)");
                    if (tokens.size() == 2)
                    {
                        if (!ParseRegister(tokens[1], a))
                            return fail("Invalid register '" + std::string(tokens[1]) + "'");
                        noteReg(a);
                    }
                }
                else if (op == Opcode::RetN)
                {
                    if (tokens.size() != 3)
                        return fail("RetN requires base register and slot count");
                    if (!ParseRegister(tokens[1], a))
                        return fail("Invalid register '" + std::string(tokens[1]) + "'");
                    int count = 0;
                    auto [ptr, ec] = std::from_chars(tokens[2].data(), tokens[2].data() + tokens[2].size(), count);
                    if (ec != std::errc() || ptr != tokens[2].data() + tokens[2].size() || count < 0 || count > 255)
                        return fail("Invalid return count '" + std::string(tokens[2]) + "'");
                    if (static_cast<uint16_t>(a) + count > INVALID_REG)
                        return fail("RetN register range exceeds limit");
                    b = static_cast<uint8_t>(count);
                    if (b > 0)
                    {
                        noteReg(static_cast<uint8_t>(a + b - 1));
                        noteReg(static_cast<uint8_t>(b - 1));
                    }
                    else
                    {
                        noteReg(a);
                    }
                }
                else if (op == Opcode::MovN)
                {
                    if (tokens.size() != 4)
                        return fail("MovN requires dst register, src register, and slot count");
                    if (!ParseRegister(tokens[1], a))
                        return fail("Invalid register '" + std::string(tokens[1]) + "'");
                    if (!ParseRegister(tokens[2], b))
                        return fail("Invalid register '" + std::string(tokens[2]) + "'");
                    int count = 0;
                    auto [ptr, ec] = std::from_chars(tokens[3].data(), tokens[3].data() + tokens[3].size(), count);
                    if (ec != std::errc() || ptr != tokens[3].data() + tokens[3].size() || count < 0 || count > 255)
                        return fail("Invalid slot count '" + std::string(tokens[3]) + "'");
                    if (static_cast<uint16_t>(a) + count > INVALID_REG ||
                        static_cast<uint16_t>(b) + count > INVALID_REG)
                        return fail("MovN register range exceeds limit");
                    c = static_cast<uint8_t>(count);
                    if (c > 0)
                    {
                        noteReg(static_cast<uint8_t>(a + c - 1));
                        noteReg(static_cast<uint8_t>(b + c - 1));
                    }
                    else
                    {
                        noteReg(a);
                        noteReg(b);
                    }
                }
                else if (op == Opcode::Cast)
                {
                    if (tokens.size() != 4)
                        return fail("Cast requires dst register, src register, and CastKind");
                    if (!ParseRegister(tokens[1], a))
                        return fail("Invalid register '" + std::string(tokens[1]) + "'");
                    if (!ParseRegister(tokens[2], b))
                        return fail("Invalid register '" + std::string(tokens[2]) + "'");
                    auto kindOpt = ParseCastKind(tokens[3]);
                    if (!kindOpt)
                        return fail("Unknown CastKind '" + std::string(tokens[3]) + "'");
                    c = static_cast<uint8_t>(*kindOpt);
                    noteReg(a);
                    noteReg(b);
                }
                else if (op == Opcode::Mov || op == Opcode::Neg || op == Opcode::LNot)
                {
                    if (tokens.size() != 3)
                        return fail("Opcode '" + std::string(opStr) + "' requires 2 register operands");
                    if (!ParseRegister(tokens[1], a))
                        return fail("Invalid register '" + std::string(tokens[1]) + "'");
                    if (!ParseRegister(tokens[2], b))
                        return fail("Invalid register '" + std::string(tokens[2]) + "'");
                    noteReg(a);
                    noteReg(b);
                }
                else
                {
                    if (tokens.size() != 4)
                        return fail("Opcode '" + std::string(opStr) + "' requires 3 register operands");
                    if (!ParseRegister(tokens[1], a))
                        return fail("Invalid register '" + std::string(tokens[1]) + "'");
                    if (!ParseRegister(tokens[2], b))
                        return fail("Invalid register '" + std::string(tokens[2]) + "'");
                    if (!ParseRegister(tokens[3], c))
                        return fail("Invalid register '" + std::string(tokens[3]) + "'");
                    noteReg(a);
                    noteReg(b);
                    noteReg(c);
                }
                inst.raw = (slot << 24)
                         | (uint32_t(a) << 16)
                         | (uint32_t(b) << 8)
                         |  uint32_t(c);
                break;
            }

            case Format::iABx:
            {
                if (tokens.size() != 3)
                    return fail("Opcode '" + std::string(opStr) + "' requires register and index operand");
                uint8_t  a  = 0;
                uint16_t bx = 0;
                if (!ParseRegister(tokens[1], a))
                    return fail("Invalid register '" + std::string(tokens[1]) + "'");
                if (!ParseU16(tokens[2], bx))
                    return fail("Invalid constant or proto id '" + std::string(tokens[2]) + "'");
                noteReg(a);
                if (op == Opcode::LoadConst)
                    constRefs.push_back({ bx, lineNo });
                else if (op == Opcode::Call && outCalls)
                    outCalls->push_back({ bx, lineNo });
                inst.raw = (slot << 24) | (uint32_t(a) << 16) | uint32_t(bx);
                break;
            }

            case Format::iAsBx:
            {
                uint8_t a = 0;
                int16_t sbx = 0;
                size_t  labelTokIdx = 0;

                if (op == Opcode::Jmp)
                {
                    if (tokens.size() != 2)
                        return fail("Jmp requires a single target operand");
                    labelTokIdx = 1;
                }
                else if (op == Opcode::LoadImm)
                {
                    if (tokens.size() != 3)
                        return fail("LoadImm requires a register and an immediate value");
                    if (!ParseRegister(tokens[1], a))
                        return fail("Invalid register '" + std::string(tokens[1]) + "'");
                    if (!ParseI16(tokens[2], sbx))
                        return fail("Invalid immediate value '" + std::string(tokens[2]) + "'");
                    noteReg(a);
                }
                else
                {
                    if (tokens.size() != 3)
                        return fail("Conditional jump requires condition register and target");
                    if (!ParseRegister(tokens[1], a))
                        return fail("Invalid register '" + std::string(tokens[1]) + "'");
                    noteReg(a);
                    labelTokIdx = 2;
                }

                if (op != Opcode::LoadImm)
                {
                    std::string_view target = tokens[labelTokIdx];
                    if (ParseI16(target, sbx))
                    {
                        numericJumps.push_back({ builder.GetCodeSize(), sbx, lineNo });
                    }
                    else
                    {
                        pendingJumps.push_back({ builder.GetCodeSize(), std::string(target), lineNo });
                        sbx = 0;
                    }
                }
                inst.raw = (slot << 24)
                         | (uint32_t(a) << 16)
                         | static_cast<uint32_t>(std::bit_cast<uint16_t>(sbx));
                break;
            }

            case Format::iAx:
            {
                if (tokens.size() != 2)
                    return fail("Opcode '" + std::string(opStr) + "' requires 1 operand");
                int v = 0;
                auto [ptr, ec] = std::from_chars(tokens[1].data(), tokens[1].data() + tokens[1].size(), v);
                if (ec != std::errc() || ptr != tokens[1].data() + tokens[1].size() || v < 0)
                    return fail("Invalid Ax operand '" + std::string(tokens[1]) + "'");
                uint32_t ax = static_cast<uint32_t>(v);
                inst.raw = (slot << 24) | (ax & 0xFFFFFFu);
                break;
            }
            }

            builder.CommitInstruction(inst);
        }

        const uint32_t codeSize = builder.GetCodeSize();
        if (codeSize == 0)
        {
            if (outError) *outError = "Line " + std::to_string(baseLine + 1) + ": Proto must contain at least one instruction";
            return false;
        }

        // Validate constant references
        const uint32_t constCount = builder.GetConstSize();
        for (const auto& ref : constRefs)
        {
            if (ref.bx >= constCount)
            {
                if (outError) *outError = "Line " + std::to_string(ref.lineNo)
                                          + ": Constant index K" + std::to_string(ref.bx) + " out of bounds";
                return false;
            }
        }

        // Validate numeric jump bounds
        for (const auto& jmp : numericJumps)
        {
            int64_t target = static_cast<int64_t>(jmp.instIdx) + 1 + jmp.sbx;
            if (target < 0 || target >= static_cast<int64_t>(codeSize))
            {
                if (outError) *outError = "Line " + std::to_string(jmp.lineNo)
                                          + ": Jump target out of bounds";
                return false;
            }
        }

        // Patch forward/backward label jumps
        for (const auto& jmp : pendingJumps)
        {
            auto it = labelTable.find(jmp.label);
            if (it == labelTable.end())
            {
                if (outError) *outError = "Line " + std::to_string(jmp.lineNo)
                                          + ": Undefined label '" + jmp.label + "'";
                return false;
            }
            if (it->second >= codeSize)
            {
                if (outError) *outError = "Line " + std::to_string(jmp.lineNo)
                                          + ": Label '" + jmp.label + "' points past end of code";
                return false;
            }
            int32_t diff = static_cast<int32_t>(it->second)
                         - static_cast<int32_t>(jmp.instIdx + 1);
            if (diff < -32768 || diff > 32767)
            {
                if (outError) *outError = "Line " + std::to_string(jmp.lineNo)
                                          + ": Jump offset out of 16-bit range (" + std::to_string(diff) + ")";
                return false;
            }
            builder.PatchJmp(jmp.instIdx, static_cast<int16_t>(diff));
        }

        const uint16_t requiredRegs = std::max<uint16_t>({
            builder.GetNumParams(),
            builder.GetNumReturn(),
            static_cast<uint16_t>(usedAnyReg ? (highestReg + 1) : 0)
        });

        if (!hasExplicitRegs)
        {
            builder.SetMaxRegs(static_cast<uint8_t>(requiredRegs));
        }
        else if (builder.GetMaxRegs() < requiredRegs)
        {
            if (outError) *outError = "MaxRegs (.regs) is smaller than required registers";
            return false;
        }

        return true;
    }

} // namespace

bool Assembler::AssembleProto(ProtoBuilder& builder, std::string_view source, std::string* outError)
{
    return AssembleProtoImpl(builder, source, 0, nullptr, outError);
}

bool Assembler::Assemble(Module& out, std::string_view source, std::string* outError)
{
    out.Clear();

    struct ProtoChunk
    {
        size_t startLine = 0;
        std::string body;
    };

    std::vector<ProtoChunk> chunks;
    bool inExplicitProto = false;
    bool hasExplicitEntry = false;
    uint16_t explicitEntryId = INVALID_PROTO;
    ProtoChunk current{};
    bool currentHasCode = false;

    size_t pos = 0;
    size_t lineNo = 0;

    auto failLine = [&](size_t ln, const std::string& msg) -> bool {
        if (outError) *outError = "Line " + std::to_string(ln) + ": " + msg;
        return false;
    };

    while (pos < source.size())
    {
        size_t nextLine = source.find('\n', pos);
        if (nextLine == std::string_view::npos) nextLine = source.size();
        std::string_view rawLine = source.substr(pos, nextLine - pos);
        pos = nextLine + 1;
        ++lineNo;

        std::string_view stripped = StripComment(rawLine);
        if (!stripped.empty())
        {
            auto tokens = SplitTokens(stripped);
            if (!tokens.empty() && tokens[0] == ".proto")
            {
                if (inExplicitProto || currentHasCode)
                {
                    chunks.push_back(std::move(current));
                    current = {};
                    currentHasCode = false;
                }
                const uint32_t expectedId = static_cast<uint32_t>(chunks.size());
                if (expectedId >= INVALID_PROTO)
                    return failLine(lineNo, "Module exceeds maximum proto limit (65535)");

                if (tokens.size() > 3)
                    return failLine(lineNo, "Invalid .proto directive");

                bool sawEntry = false;
                bool sawId = false;
                for (size_t i = 1; i < tokens.size(); ++i)
                {
                    if (tokens[i] == "entry")
                    {
                        if (sawEntry) return failLine(lineNo, "Duplicate 'entry' modifier");
                        sawEntry = true;
                    }
                    else
                    {
                        if (sawId) return failLine(lineNo, "Unexpected token '" + std::string(tokens[i]) + "' in .proto");
                        uint16_t id = 0;
                        if (!ParseU16(tokens[i], id) || id != expectedId)
                            return failLine(lineNo, "Expected sequential proto id " + std::to_string(expectedId));
                        sawId = true;
                    }
                }

                if (sawEntry)
                {
                    if (hasExplicitEntry)
                        return failLine(lineNo, "Multiple entry protos specified");
                    hasExplicitEntry = true;
                    explicitEntryId = static_cast<uint16_t>(expectedId);
                }

                inExplicitProto = true;
                current.startLine = lineNo;
                continue;
            }
            if (!tokens.empty() && tokens[0] == ".entry")
            {
                if (tokens.size() != 2)
                    return failLine(lineNo, ".entry requires <proto_id>");
                uint16_t id = 0;
                if (!ParseU16(tokens[1], id))
                    return failLine(lineNo, "Invalid .entry proto id '" + std::string(tokens[1]) + "'");
                if (hasExplicitEntry)
                    return failLine(lineNo, "Multiple entry protos specified");
                hasExplicitEntry = true;
                explicitEntryId = id;
                continue;
            }

            if (!inExplicitProto && !currentHasCode)
                current.startLine = lineNo - 1;
            currentHasCode = true;
        }

        if (inExplicitProto || currentHasCode)
        {
            current.body.append(rawLine);
            current.body.push_back('\n');
        }
    }

    if (inExplicitProto || currentHasCode)
        chunks.push_back(std::move(current));

    if (chunks.empty())
    {
        if (outError) *outError = "Module contains no protos";
        return false;
    }

    std::vector<PendingCallRef> allCalls;
    for (size_t i = 0; i < chunks.size(); ++i)
    {
        ProtoBuilder builder;
        std::string err;
        if (!AssembleProtoImpl(builder, chunks[i].body, chunks[i].startLine, &allCalls, &err))
        {
            if (outError) *outError = "Proto #" + std::to_string(i) + ": " + err;
            return false;
        }
        out.Add(builder);
    }

    const uint16_t numProtos = out.GetNumProtos();
    for (const auto& call : allCalls)
    {
        if (call.protoId >= numProtos)
        {
            if (outError) *outError = "Line " + std::to_string(call.lineNo)
                                      + ": Call target Proto#" + std::to_string(call.protoId) + " out of bounds";
            return false;
        }
    }

    uint16_t entryId = hasExplicitEntry ? explicitEntryId : static_cast<uint16_t>(numProtos - 1);
    if (entryId >= numProtos)
    {
        if (outError) *outError = "Entry proto id " + std::to_string(entryId) + " out of bounds";
        return false;
    }

    out.SetEntry(entryId);
    out.Freeze();
    return true;
}

} // namespace Zenith
