#pragma once

#include "Zenith/Compiler/Ast.h"
#include "Zenith/Compiler/CTType.h"
#include "Zenith/Compiler/Node.h"
#include "Zenith/Compiler/TypeTable.h"

#include <cmath>
#include <cstdint>
#include <limits>
#include <string>
#include <string_view>

namespace Zenith {
    namespace Utils {
        constexpr std::string_view TypeToString(CTType type) noexcept
        {
            switch (type.kind)
            {
                case CTType::Kind::Error:   return "<error>";
                case CTType::Kind::Unknown: return "<unknown>";
                case CTType::Kind::Var:     return "<var>";
                case CTType::Kind::Unit:    return "unit";
                case CTType::Kind::Bool:    return "bool";
                case CTType::Kind::I8:      return "i8";
                case CTType::Kind::I16:     return "i16";
                case CTType::Kind::I32:     return "i32";
                case CTType::Kind::I64:     return "i64";
                case CTType::Kind::U8:      return "u8";
                case CTType::Kind::U16:     return "u16";
                case CTType::Kind::U32:     return "u32";
                case CTType::Kind::U64:     return "u64";
                case CTType::Kind::F32:     return "f32";
                case CTType::Kind::F64:     return "f64";
                default:                    return "<unknown>";
            }
        }



        inline void AppendType(std::string& out, CTType type, const TypeTable* types)
        {
            if (!type.IsTuple())
            {
                out += TypeToString(type);
                return;
            }
            if (!types)
            {
                out += "<tuple>";
                return;
            }

            auto elems = types->GetTuple(type);
            out += '(';
            for (size_t i = 0; i < elems.size(); ++i)
            {
                if (i > 0) out += ", ";
                AppendType(out, elems[i], types);
            }
            if (elems.size() == 1) out += ',';
            out += ')';
        }

        inline std::string FormatType(CTType type, const TypeTable* types = nullptr)
        {
            std::string out;
            AppendType(out, type, types);
            return out;
        }

        constexpr bool IsSignedInteger(CTType type) noexcept
        {
            switch (type.kind)
            {
                case CTType::Kind::I8:
                case CTType::Kind::I16:
                case CTType::Kind::I32:
                case CTType::Kind::I64:
                    return true;
                default:
                    return false;
            }
        }

        constexpr bool IsUnsignedInteger(CTType type) noexcept
        {
            switch (type.kind)
            {
                case CTType::Kind::U8:
                case CTType::Kind::U16:
                case CTType::Kind::U32:
                case CTType::Kind::U64:
                    return true;
                default:
                    return false;
            }
        }

        constexpr bool IsInteger(CTType type) noexcept
        {
            return IsSignedInteger(type) || IsUnsignedInteger(type);
        }

        constexpr bool IsFloat(CTType type) noexcept
        {
            return type == CTType::F32() || type == CTType::F64();
        }

        constexpr bool IsNumeric(CTType type) noexcept
        {
            return IsInteger(type) || IsFloat(type);
        }

        constexpr bool IsSignedNumeric(CTType type) noexcept
        {
            return IsSignedInteger(type) || IsFloat(type);
        }

        constexpr bool ValidatePrimitiveCast(CTType src, CTType dst) noexcept
        {
            if (src.IsUnit() || dst.IsUnit()) return false;
            if (src.IsTuple() || dst.IsTuple()) return false;
            if (src == dst) return true;
            if (IsNumeric(src) && IsNumeric(dst)) return true;
            if (src == CTType::Bool() && IsInteger(dst)) return true;
            if (IsInteger(src) && dst == CTType::Bool()) return true;
            return false;
        }

        constexpr bool CheckIntRange(uint64_t mag, bool is_neg, CTType target) noexcept
        {
            if (is_neg && mag > 0)
            {
                switch (target.kind)
                {
                    case CTType::Kind::I8:  return mag <= (uint64_t(1) << 7);
                    case CTType::Kind::I16: return mag <= (uint64_t(1) << 15);
                    case CTType::Kind::I32: return mag <= (uint64_t(1) << 31);
                    case CTType::Kind::I64: return mag <= (uint64_t(1) << 63);
                    default:                return false;
                }
            }
            switch (target.kind)
            {
                case CTType::Kind::I8:  return mag <= static_cast<uint64_t>(std::numeric_limits<int8_t>::max());
                case CTType::Kind::I16: return mag <= static_cast<uint64_t>(std::numeric_limits<int16_t>::max());
                case CTType::Kind::I32: return mag <= static_cast<uint64_t>(std::numeric_limits<int32_t>::max());
                case CTType::Kind::I64: return mag <= static_cast<uint64_t>(std::numeric_limits<int64_t>::max());
                case CTType::Kind::U8:  return mag <= std::numeric_limits<uint8_t>::max();
                case CTType::Kind::U16: return mag <= std::numeric_limits<uint16_t>::max();
                case CTType::Kind::U32: return mag <= std::numeric_limits<uint32_t>::max();
                case CTType::Kind::U64: return true;
                default:                return false;
            }
        }

        inline bool CheckFloatRange(double val, CTType target) noexcept
        {
            switch (target.kind)
            {
                case CTType::Kind::F32:
                    return !std::isfinite(val) || std::abs(val) <= static_cast<double>(std::numeric_limits<float>::max());
                case CTType::Kind::F64:
                    return true;
                default:
                    return false;
            }
        }

        constexpr CTType CheckUnaryOp(Operator op, CTType operand) noexcept
        {
            switch (op)
            {
                case Operator::Not:
                    return (operand == CTType::Bool()) ? CTType::Bool() : CTType::Error();
                case Operator::Neg:
                    return IsSignedNumeric(operand) ? operand : CTType::Error();
                default:
                    return CTType::Error();
            }
        }

        inline bool CanCompareEq(CTType type, const TypeTable* types) noexcept
        {
            if (IsNumeric(type) || type == CTType::Bool() || type == CTType::Unit())
                return true;
            if (type.IsTuple())
            {
                if (!types) return false;
                for (CTType elem : types->GetTuple(type))
                    if (!CanCompareEq(elem, types))
                        return false;
                return true;
            }
            return false;
        }

        inline CTType CheckBinaryOp(Operator op, CTType lhs, CTType rhs, const TypeTable* types = nullptr) noexcept
        {
            if (lhs != rhs) return CTType::Error();

            switch (op)
            {
                case Operator::Add:
                case Operator::Sub:
                case Operator::Mul:
                case Operator::Div:
                    return IsNumeric(lhs) ? lhs : CTType::Error();
                case Operator::Mod:
                    return IsInteger(lhs) ? lhs : CTType::Error();
                case Operator::Eq:
                case Operator::Ne:
                    return CanCompareEq(lhs, types) ? CTType::Bool() : CTType::Error();
                case Operator::Lt:
                case Operator::Lte:
                case Operator::Gt:
                case Operator::Gte:
                    return IsNumeric(lhs) ? CTType::Bool() : CTType::Error();
                case Operator::And:
                case Operator::Or:
                    return (lhs == CTType::Bool()) ? CTType::Bool() : CTType::Error();
                default:
                    return CTType::Error();
            }
        }

        constexpr bool IsArithmeticOp(Operator op) noexcept
        {
            switch (op)
            {
                case Operator::Add:
                case Operator::Sub:
                case Operator::Mul:
                case Operator::Div:
                case Operator::Mod:
                    return true;
                default:
                    return false;
            }
        }



        constexpr bool GetName(const AstView& ast, uint32_t node, std::string_view& out) noexcept
        {
            if (node >= ast.nodes.size()) return false;
            const Node& n = ast.nodes[node];
            if (n.type != NodeType::Identifier && n.type != NodeType::Label) return false;
            if (n.start_token >= ast.tokens.size()) return false;
            out = ast.tokens[n.start_token].literal;
            return true;
        }

        constexpr bool ListCount(const AstView& ast, uint32_t list_node, uint32_t& out) noexcept
        {
            if (list_node >= ast.nodes.size() || !IsListNode(ast.nodes[list_node].type)) return false;
            out = ast.nodes[list_node].data.list.count;
            return true;
        }

        constexpr bool ListItem(const AstView& ast, uint32_t list_node, uint32_t i, uint32_t& out) noexcept
        {
            if (list_node >= ast.nodes.size() || !IsListNode(ast.nodes[list_node].type)) return false;
            size_t idx = static_cast<size_t>(ast.nodes[list_node].data.list.start) + i;
            if (idx >= ast.extra.size()) return false;
            out = ast.extra[idx];
            return true;
        }

        constexpr uint64_t Mix64(uint64_t x) noexcept
        {
            x ^= x >> 30;
            x *= 0xbf58476d1ce4e5b9ULL;
            x ^= x >> 27;
            x *= 0x94d049bb133111ebULL;
            x ^= x >> 31;
            return x;
        }

        constexpr uint64_t HashTypes(std::span<const CTType> elems) noexcept
        {
            uint64_t h = Mix64(elems.size());
            for (CTType t : elems)
            {
                uint64_t word = (static_cast<uint64_t>(t.kind) << 32) | t.id;
                h = Mix64(h ^ (word + 0x9e3779b97f4a7c15ULL));
            }
            return h;
        }
    }
}
