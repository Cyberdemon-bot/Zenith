#include "Zenith/Compiler/CTType.h"
#include "Zenith/Compiler/CodeGen.h"
#include "Zenith/Compiler/Lowerer.h"
#include "Zenith/Compiler/Node.h"
#include "Zenith/Compiler/SignatureTable.h"
#include "Zenith/Compiler/TypeTable.h"
#include "Zenith/Compiler/Utils.h"
#include "Zenith/Core/Assert.h"
#include "Zenith/Core/Base.h"
#include "Zenith/VM/Format.h"
#include "Zenith/VM/Instruction.h"
#include "Zenith/VM/Opcode.h"

#include <algorithm>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

namespace Zenith {

    namespace {

        constexpr Type ToVMType(CTType type) noexcept
        {
            switch (type.kind)
            {
                case CTType::Kind::I8:
                case CTType::Kind::I16:
                case CTType::Kind::I32:  return Type::I32;
                case CTType::Kind::U8:
                case CTType::Kind::U16:
                case CTType::Kind::U32:  return Type::U32;
                case CTType::Kind::I64:  return Type::I64;
                case CTType::Kind::U64:
                case CTType::Kind::Bool: return Type::U64;
                case CTType::Kind::F32:  return Type::F32;
                case CTType::Kind::F64:  return Type::F64;
                default:                 return Type::None;
            }
        }

        constexpr std::optional<CastKind> FindNumericCast(Type src, Type dst) noexcept
        {
            if (src == dst) return std::nullopt;

            if (src == Type::I32 && (dst == Type::I64 || dst == Type::U64)) return CastKind::I32ToI64;
            if ((src == Type::I64 || src == Type::U64) && (dst == Type::I32 || dst == Type::U32)) return CastKind::I64ToI32;

            if (src == Type::I32) return (dst == Type::F32) ? std::optional(CastKind::I32ToF32) : (dst == Type::F64 ? std::optional(CastKind::I32ToF64) : std::nullopt);
            if (src == Type::U32) return (dst == Type::F32) ? std::optional(CastKind::U32ToF32) : (dst == Type::F64 ? std::optional(CastKind::U32ToF64) : std::nullopt);
            if (src == Type::I64) return (dst == Type::F32) ? std::optional(CastKind::I64ToF32) : (dst == Type::F64 ? std::optional(CastKind::I64ToF64) : std::nullopt);
            if (src == Type::U64) return (dst == Type::F32) ? std::optional(CastKind::U64ToF32) : (dst == Type::F64 ? std::optional(CastKind::U64ToF64) : std::nullopt);

            if (src == Type::F32)
            {
                switch (dst)
                {
                    case Type::I32: return CastKind::F32ToI32;
                    case Type::U32: return CastKind::F32ToU32;
                    case Type::I64: return CastKind::F32ToI64;
                    case Type::U64: return CastKind::F32ToU64;
                    case Type::F64: return CastKind::F32ToF64;
                    default:        return std::nullopt;
                }
            }
            if (src == Type::F64)
            {
                switch (dst)
                {
                    case Type::I32: return CastKind::F64ToI32;
                    case Type::U32: return CastKind::F64ToU32;
                    case Type::I64: return CastKind::F64ToI64;
                    case Type::U64: return CastKind::F64ToU64;
                    case Type::F32: return CastKind::F64ToF32;
                    default:        return std::nullopt;
                }
            }
            return std::nullopt;
        }

    }

    void CodeGen::CompileFunc(const FuncView& func)
    {
        m_Builder.Clear();
        m_Context.Reset();
        m_Scopes.clear();
        m_ConstCache.clear();
        m_Func = { 
            .name = func.name, 
            .failed = false, 
            .ret_type = func.ret_type 
        };

        if (func.decl_node == ERROR_NODE) return;

        uint16_t param_slots = 0;
        for (CTType p : func.params)
            param_slots += SlotCount(p);
        uint16_t ret_slots = SlotCount(func.ret_type);

        if (param_slots > INVALID_REG || ret_slots > INVALID_REG)
        {
            AddError(func.decl_node, DiagType::RegisterOverflow);
            return;
        }

        const auto& decl = GetNode(func.decl_node).data.func_decl;
        const auto& sign = GetNode(decl.sign).data.func_sign;

        PushScope();
        uint16_t offset = 0;
        for (uint32_t i = 0; i < func.params.size(); ++i)
        {
            const uint32_t param_node = ListItem(sign.params, i);
            const uint32_t name_node = GetNode(param_node).data.param.name;
            uint16_t slots = SlotCount(func.params[i]);
            if (GetNode(name_node).type != NodeType::Wildcard)
            {
                m_Context.locals.push_back(LocalVar
                {
                    .name = GetName(name_node),
                    .depth = m_Context.depth,
                    .reg = (slots == 0) ? uint8_t(0) : static_cast<uint8_t>(offset),
                    .type = func.params[i],
                });
            }
            offset += slots;
        }
        m_Context.local_top = m_Context.reg_top = param_slots;
        m_Context.max_regs = std::max(param_slots, ret_slots);

        CompileBlock(decl.body, 0, "", false);
        if (m_Func.failed) return;

        if (func.ret_type == CTType::Unit())
            m_Builder.CommitInstruction(
                Instruction::Make<Format::iABC>(
                    Opcode::Ret, uint8_t(0), uint8_t(0), uint8_t(0)));

        PopScope();
        ZN_CORE_ASSERT(m_Context.depth == 0 && m_Context.scope_tops.empty() && m_Scopes.empty(),
                       "Unbalanced scope after function");

        m_Builder.SetNumParams(static_cast<uint8_t>(param_slots));
        m_Builder.SetNumReturn(static_cast<uint8_t>(ret_slots));
        m_Builder.SetMaxRegs(static_cast<uint8_t>(m_Context.max_regs));
    }

    void CodeGen::BindPattern(uint32_t pattern_node, uint8_t base_reg, CTType type)
    {
        const auto& n = GetNode(pattern_node);
        switch (n.type)
        {
            case NodeType::IdentPattern:
            {
                const uint32_t ident_node = n.data.ident_pattern.ident;
                m_Context.locals.push_back(LocalVar
                {
                    .name = GetName(ident_node),
                    .depth = m_Context.depth,
                    .reg = (SlotCount(type) == 0) ? uint8_t(0) : base_reg,
                    .type = type,
                });
                break;
            }
            case NodeType::Wildcard:
                break;
            case NodeType::TuplePattern:
            {
                const uint32_t count = ListCount(pattern_node);
                uint16_t offset = 0;
                for (uint32_t i = 0; i < count; ++i)
                {
                    CTType elem_type = m_Ast.types->GetTuple(type)[i];
                    BindPattern(ListItem(pattern_node, i), static_cast<uint8_t>(base_reg + offset), elem_type);
                    offset += SlotCount(elem_type);
                }
                break;
            }
            default:
                ZN_CORE_ASSERT(false, "Unsupported binding pattern");
                break;
        }
    }

    void CodeGen::CompilePattern(uint32_t pattern_node, uint32_t value_node, CTType value_type, uint32_t diag_node)
    {
        if (m_Func.failed) return;

        const auto& n = GetNode(pattern_node);
        uint16_t slots = SlotCount(value_type);

        switch (n.type)
        {
            case NodeType::IdentPattern:
            case NodeType::TuplePattern:
            {
                uint8_t base_reg = AllocLocal(diag_node, slots);
                if (m_Func.failed) return;
                if (value_node != ERROR_NODE)
                {
                    CompileExpr(value_node, base_reg);
                    if (m_Func.failed) return;
                }
                BindPattern(pattern_node, base_reg, value_type);
                break;
            }
            case NodeType::Wildcard:
            {
                if (value_node != ERROR_NODE)
                {
                    if (slots == 0) CompileExpr(value_node, 0);
                    else
                    {
                        TempGuard guard(m_Context.reg_top);
                        uint8_t tmp = AllocTemp(value_node, slots);
                        if (m_Func.failed) return;
                        CompileExpr(value_node, tmp);
                    }
                }
                break;
            }
            default:
                ZN_CORE_ASSERT(false, "Unsupported binding pattern");
                break;
        }
    }

    void CodeGen::CompileStmt(uint32_t node)
    {
        if (m_Func.failed) return;

        const auto& n = GetNode(node);
        switch (n.type)
        {
            case NodeType::LetStmt:
            {
                const auto& ls = n.data.let;
                CompilePattern(ls.pattern, ls.value, TypeOf(node), node);
                break;
            }
            case NodeType::AssignStmt:
            {
                const auto& as = n.data.assign;
                const LocalVar* var = FindLocal(GetName(as.target));
                ZN_CORE_ASSERT(var != nullptr, "Undefined local variable");
                if (as.is_compound)
                {
                    ZN_CORE_ASSERT(LoweringOf(node) == LoweringKind::Intrinsic, "Unexpected lowering for compound assign");
                    TempGuard guard(m_Context.reg_top);
                    uint8_t rhs = CompileOperand(as.value);
                    if (m_Func.failed) return;
                    EmitBinaryOp(as.op, var->type, var->reg, var->reg, rhs);
                }
                else
                {
                    const uint16_t slots = SlotCount(var->type);
                    if (slots == 0)
                        CompileExpr(as.value, 0);
                    else if (!IsDirectAssignSafe(as.value))
                    {
                        TempGuard guard(m_Context.reg_top);
                        uint8_t tmp = AllocTemp(as.value, slots);
                        if (m_Func.failed) return;
                        CompileExpr(as.value, tmp);
                        if (m_Func.failed) return;
                        EmitCopy(var->reg, tmp, slots);
                    }
                    else
                    {
                        CompileExpr(as.value, var->reg);
                    }
                }
                break;
            }
            case NodeType::ReturnStmt:
            {
                uint16_t ret_slots = SlotCount(m_Func.ret_type);
                if (ret_slots == 0)
                {
                    if (n.data.child != ERROR_NODE)
                    {
                        CompileExpr(n.data.child, 0);
                        if (m_Func.failed) return;
                    }
                    m_Builder.CommitInstruction(
                        Instruction::Make<Format::iABC>(
                            Opcode::Ret, uint8_t(0), uint8_t(0), uint8_t(0)));
                }
                else
                {
                    TempGuard guard(m_Context.reg_top);
                    uint8_t ret_reg = CompileOperand(n.data.child);
                    if (m_Func.failed) return;
                    if (ret_slots == 1)
                        m_Builder.CommitInstruction(
                            Instruction::Make<Format::iABC>(
                                Opcode::Ret, ret_reg, uint8_t(0), uint8_t(0)));
                    else
                        m_Builder.CommitInstruction(
                            Instruction::Make<Format::iABC>(
                                Opcode::RetN, ret_reg, static_cast<uint8_t>(ret_slots), uint8_t(0)));
                }
                break;
            }
            case NodeType::BreakStmt:
            {
                const auto& br = n.data.break_stmt;
                const size_t idx = FindBreak(br.label);
                const uint8_t target_dst = m_Scopes[idx].dst;
                if (br.value != ERROR_NODE)
                {
                    CompileExpr(br.value, target_dst);
                    if (m_Func.failed) return;
                }
                uint32_t jmp_pc = EmitJump(Opcode::Jmp, 0);
                m_Scopes[idx].break_jmps.push_back(jmp_pc);
                break;
            }
            case NodeType::ContinueStmt:
            {
                const size_t idx = FindContinue(n.data.continue_stmt.label);
                uint32_t jmp_pc = EmitJump(Opcode::Jmp, 0);
                PatchJump(jmp_pc, m_Scopes[idx].loop_start_pc, node);
                break;
            }
            case NodeType::ExprStmt:
            {
                const uint32_t expr = n.data.child;
                uint16_t slots = SlotCount(TypeOf(expr));
                if (slots == 0) CompileExpr(expr, 0);
                else
                {
                    TempGuard guard(m_Context.reg_top);
                    uint8_t tmp = AllocTemp(expr, slots);
                    if (m_Func.failed) return;
                    CompileExpr(expr, tmp);
                }
                break;
            }
            default: ZN_CORE_ASSERT(false, "Unexpected statement node"); break;
        }
    }

    void CodeGen::CompileBlock(uint32_t node, uint8_t dst, std::string_view label, bool push_target)
    {
        if (m_Func.failed) return;

        PushScope();
        if (push_target) PushControl(ControlScope
        {
            .label = label,
            .dst = dst,
            .is_loop = false
        });

        const uint32_t count = ListCount(node);
        for (uint32_t i = 0; i < count; ++i)
        {
            CompileStmt(ListItem(node, i));
            if (m_Func.failed) break;
        }

        if (push_target) PopControl(node);
        PopScope();
    }

    void CodeGen::CompileBranch(uint32_t node, uint8_t dst)
    {
        if (GetNode(node).type == NodeType::BlockExpr) CompileBlock(node, dst);
        else CompileExpr(node, dst);
    }

    void CodeGen::CompileIf(uint32_t node, uint8_t dst, std::string_view label)
    {
        if (m_Func.failed) return;

        const auto& ie = GetNode(node).data.if_expr;
        uint32_t jz_else = 0;
        {
            TempGuard guard(m_Context.reg_top);
            uint8_t cond_reg = CompileOperand(ie.cond);
            if (m_Func.failed) return;
            jz_else = EmitJump(Opcode::Jz, cond_reg);
        }

        if (!label.empty())
            PushControl(ControlScope
            { 
                .label = label, 
                .dst = dst, 
                .is_loop = false
            });

        CompileBranch(ie.then_branch, dst);
        if (m_Func.failed) return;

        if (ie.else_branch != ERROR_NODE)
        {
            uint32_t jmp_end = EmitJump(Opcode::Jmp, 0);
            PatchJump(jz_else, m_Builder.GetCodeSize(), node);
            if (m_Func.failed) return;

            CompileBranch(ie.else_branch, dst);
            if (m_Func.failed) return;

            PatchJump(jmp_end, m_Builder.GetCodeSize(), node);
        }
        else PatchJump(jz_else, m_Builder.GetCodeSize(), node);

        if (!label.empty()) PopControl(node);
    }

    void CodeGen::CompileFor(uint32_t node, uint8_t dst, std::string_view label)
    {
        if (m_Func.failed) return;

        const auto& fe = GetNode(node).data.for_expr;
        const uint32_t loop_start = m_Builder.GetCodeSize();

        PushControl(ControlScope
        {
            .label = label,
            .loop_start_pc = loop_start,
            .dst = dst,
            .is_loop = true,
        });

        if (fe.cond != ERROR_NODE)
        {
            TempGuard guard(m_Context.reg_top);
            uint8_t cond_reg = CompileOperand(fe.cond);
            if (m_Func.failed) return;
            uint32_t jz_exit = EmitJump(Opcode::Jz, cond_reg);
            m_Scopes.back().break_jmps.push_back(jz_exit);
        }

        CompileBlock(fe.body, dst, "", false);
        if (m_Func.failed) return;

        uint32_t back_pc = EmitJump(Opcode::Jmp, 0);
        PatchJump(back_pc, loop_start, node);
        if (m_Func.failed) return;

        PopControl(node);
    }

    void CodeGen::CompileExpr(uint32_t node, uint8_t dst)
    {
        if (m_Func.failed) return;

        const auto& n = GetNode(node);
        switch (n.type)
        {
            case NodeType::Bool:
            {
                m_Builder.CommitInstruction(
                    Instruction::Make<Format::iAsBx>(
                        Opcode::LoadImm, dst, static_cast<int16_t>(n.data.u64 ? 1 : 0)));
                break;
            }
            case NodeType::Identifier:
            {
                const auto* var = FindLocal(GetName(node));
                ZN_CORE_ASSERT(var != nullptr, "Undefined local variable");
                EmitCopy(dst, var->reg, SlotCount(var->type));
                break;
            }
            case NodeType::Tuple: CompileTuple(node, dst); break;
            case NodeType::Decimal:    EmitFloatConst(dst, n.data.f64, TypeOf(node), node); break;
            case NodeType::Integer:    EmitIntConst(dst, n.data.u64, TypeOf(node), node); break;
            case NodeType::ParenExpr:  CompileExpr(n.data.child, dst); break;
            case NodeType::BinaryExpr: CompileBinary(node, dst); break;
            case NodeType::UnaryExpr:  CompileUnary(node, dst); break;
            case NodeType::CastExpr:   CompileCast(node, dst); break;
            case NodeType::CallExpr:   CompileCall(node, dst); break;
            case NodeType::WhereExpr:  CompileWhere(node, dst); break;
            
            case NodeType::BlockExpr:  CompileBlock(node, dst, "", true); break;
            case NodeType::IfExpr:     CompileIf(node, dst); break;
            case NodeType::ForExpr:    CompileFor(node, dst); break;
            case NodeType::LabeledExpr:
            {
                std::string_view label = GetName(n.data.labeled.label);
                uint32_t body = n.data.labeled.body;
                switch (GetNode(body).type)
                {
                    case NodeType::BlockExpr: CompileBlock(body, dst, label, true); break;
                    case NodeType::IfExpr:    CompileIf(body, dst, label); break;
                    case NodeType::ForExpr:   CompileFor(body, dst, label); break;
                    default: ZN_CORE_ASSERT(false, "Invalid labeled target"); break;
                }
                break;
            }
            default: ZN_CORE_ASSERT(false, "Unexpected expression node"); return;
        }
    }

    void CodeGen::CompileTuple(uint32_t node, uint8_t dst)
    {
        const uint32_t count = ListCount(node);
        uint16_t offset = 0;
        for (uint32_t i = 0; i < count; ++i)
        {
            uint32_t elem = ListItem(node, i);
            uint16_t elem_slots = SlotCount(TypeOf(elem));
            CompileExpr(elem, (elem_slots == 0) ? uint8_t(0) : static_cast<uint8_t>(dst + offset));
            if (m_Func.failed) return;
            offset += elem_slots;
        }
    }

    void CodeGen::CompileWhere(uint32_t node, uint8_t dst)
    {
        const auto& w = GetNode(node).data.where_expr;
        uint32_t count = (w.bindings != ERROR_NODE) ? ListCount(w.bindings) : 0;
        if (count == 0)
        {
            CompileExpr(w.expr, dst);
            return;
        }

        PushScope();
        for (uint32_t i = 0; i < count; ++i)
        {
            uint32_t b_idx = ListItem(w.bindings, i);
            const auto& b = GetNode(b_idx).data.binding;
            CompilePattern(b.pattern, b.value, TypeOf(b_idx), b_idx);
            if (m_Func.failed) break;
        }
        if (!m_Func.failed) CompileExpr(w.expr, dst);
        PopScope();
    }

    void CodeGen::CompileCast(uint32_t node, uint8_t dst)
    {
        ZN_CORE_ASSERT(LoweringOf(node) == LoweringKind::Intrinsic, "Unexpected lowering for cast");
        const auto& cast = GetNode(node).data.cast;
        CTType src_ct = TypeOf(cast.expr);
        CTType dst_ct = TypeOf(node);

        CompileExpr(cast.expr, dst);
        if (m_Func.failed || src_ct == dst_ct) return;

        if (src_ct == CTType::Bool()) return; 
        if (dst_ct == CTType::Bool())
        {
            m_Builder.CommitInstruction(
                Instruction::Make<Format::iABC>(
                    Opcode::Cast, dst, dst, static_cast<uint8_t>(CastKind::ToBool)));
            return;
        }
        if (Utils::IsFloat(src_ct))
        {
            const bool is_f32 = (src_ct == CTType::F32());
            std::optional<CastKind> narrow;
            switch (dst_ct.kind)
            {
                case CTType::Kind::I8:  narrow = is_f32 ? CastKind::F32ToI8  : CastKind::F64ToI8;  break;
                case CTType::Kind::U8:  narrow = is_f32 ? CastKind::F32ToU8  : CastKind::F64ToU8;  break;
                case CTType::Kind::I16: narrow = is_f32 ? CastKind::F32ToI16 : CastKind::F64ToI16; break;
                case CTType::Kind::U16: narrow = is_f32 ? CastKind::F32ToU16 : CastKind::F64ToU16; break;
                default: break;
            }
            if (narrow)
            {
                m_Builder.CommitInstruction(
                    Instruction::Make<Format::iABC>(
                        Opcode::Cast, dst, dst, static_cast<uint8_t>(*narrow)));
                return;
            }
        }
        if (auto kind = FindNumericCast(ToVMType(src_ct), ToVMType(dst_ct)))
            m_Builder.CommitInstruction(
                Instruction::Make<Format::iABC>(
                    Opcode::Cast, dst, dst, static_cast<uint8_t>(*kind)));
        EmitTruncIfNeeded(dst, dst_ct);
    }

    void CodeGen::CompileCall(uint32_t node, uint8_t dst)
    {
        const auto& call = GetNode(node).data.call;
        std::string_view callee_name = GetName(call.callee);
        auto callee = m_Ast.signatures->Find(callee_name);
        ZN_CORE_ASSERT(callee.has_value(), "Unknown function");

        const uint32_t arg_count = ListCount(call.args);
        uint16_t total_arg_slots = 0;
        for (CTType p : callee->params)
            total_arg_slots += SlotCount(p);
        const uint16_t ret_slots = SlotCount(callee->ret_type);
        const uint16_t window_size = std::max(total_arg_slots, ret_slots);

        const uint16_t base = m_Context.reg_top;
        if (base >= INVALID_REG || static_cast<uint32_t>(base) + window_size > INVALID_REG)
        {
            AddError(node, DiagType::RegisterOverflow);
            return;
        }
        m_Context.max_regs = std::max<uint16_t>(m_Context.max_regs, base + window_size);

        TempGuard guard(m_Context.reg_top);
        uint16_t offset = 0;
        for (uint32_t i = 0; i < arg_count; ++i)
        {
            uint32_t arg = ListItem(call.args, i);
            uint16_t arg_slots = SlotCount(callee->params[i]);
            uint8_t arg_reg = (arg_slots == 0) ? uint8_t(0) : static_cast<uint8_t>(base + offset);
            m_Context.reg_top = static_cast<uint16_t>(base + offset + arg_slots);
            CompileExpr(arg, arg_reg);
            if (m_Func.failed) return;
            offset += arg_slots;
        }

        m_Builder.CommitInstruction(
            Instruction::Make<Format::iABx>(
                Opcode::Call, static_cast<uint8_t>(base), callee->protoId));

        EmitCopy(dst, static_cast<uint8_t>(base), ret_slots);
    }

    void CodeGen::CompileUnary(uint32_t node, uint8_t dst)
    {
        ZN_CORE_ASSERT(LoweringOf(node) == LoweringKind::Intrinsic, "Unexpected lowering for unary");
        const auto& un = GetNode(node).data.unary;
        if (un.op == Operator::Neg && GetNode(un.operand).type == NodeType::Integer)
        {
            uint64_t neg = 0ull - GetNode(un.operand).data.u64;
            EmitIntConst(dst, neg, TypeOf(node), node);
            return;
        }

        CompileExpr(un.operand, dst);
        if (m_Func.failed) return;

        switch (un.op)
        {
            case Operator::Neg:
            {
                CTType ty = TypeOf(node);
                m_Builder.CommitInstruction(
                    Instruction::Make<Format::iABC>(
                        Opcode::Neg, ToVMType(ty), dst, dst, uint8_t(0)));
                EmitTruncIfNeeded(dst, ty);
                break;
            }
            case Operator::Not:
            {
                m_Builder.CommitInstruction(
                    Instruction::Make<Format::iABC>(
                        Opcode::LNot, dst, dst, uint8_t(0)));
                break;
            }
            default: break;
        }
    }

    void CodeGen::EmitBinaryOp(Operator op, CTType op_ct, uint8_t dst, uint8_t lhs, uint8_t rhs)
    {
        if (op == Operator::Div && (op_ct == CTType::I8() || op_ct == CTType::I16()))
        {
            Opcode narrow_op = (op_ct == CTType::I8()) ? Opcode::DivS8 : Opcode::DivS16;
            m_Builder.CommitInstruction(Instruction::Make<Format::iABC>(narrow_op, dst, lhs, rhs));
            return;
        }
        if (op == Operator::Mod && (op_ct == CTType::I8() || op_ct == CTType::I16()))
        {
            Opcode narrow_op = (op_ct == CTType::I8()) ? Opcode::RemS8 : Opcode::RemS16;
            m_Builder.CommitInstruction(Instruction::Make<Format::iABC>(narrow_op, dst, lhs, rhs));
            return;
        }

        Type vm_ty = ToVMType(op_ct);
        Opcode vm_op = Opcode::Add;
        bool is_arith = true;

        switch (op)
        {
            case Operator::Add: vm_op = Opcode::Add; break;
            case Operator::Sub: vm_op = Opcode::Sub; break;
            case Operator::Mul: vm_op = Opcode::Mul; break;
            case Operator::Div:
                vm_op = Utils::IsFloat(op_ct)
                      ? Opcode::Div
                      : (Utils::IsSignedInteger(op_ct) ? Opcode::DivS : Opcode::DivU);
                break;
            case Operator::Mod:
                vm_op = Utils::IsSignedInteger(op_ct) ? Opcode::RemS : Opcode::RemU;
                break;

            case Operator::Eq:  vm_op = Opcode::Eq; is_arith = false; break;
            case Operator::Ne:  vm_op = Opcode::Ne; is_arith = false; break;
            case Operator::Lt:  vm_op = Opcode::Lt; is_arith = false; break;
            case Operator::Lte: vm_op = Opcode::Le; is_arith = false; break;
            case Operator::Gt:  vm_op = Opcode::Lt; std::swap(lhs, rhs); is_arith = false; break;
            case Operator::Gte: vm_op = Opcode::Le; std::swap(lhs, rhs); is_arith = false; break;

            default: ZN_CORE_ASSERT(false, "Unexpected binary operator"); return;
        }

        m_Builder.CommitInstruction(
            Instruction::Make<Format::iABC>(vm_op, vm_ty, dst, lhs, rhs));

        if (is_arith)
            EmitTruncIfNeeded(dst, op_ct);
    }

    void CodeGen::EmitStructuralEq(CTType type, uint8_t dst, uint8_t lhs, uint8_t rhs, bool is_ne, uint32_t node)
    {
        std::vector<std::pair<CTType, uint16_t>> leaves;
        uint16_t cur_offset = 0;

        auto collect = [&](auto& self, CTType ty) -> void
        {
            if (ty == CTType::Unit()) return;
            if (ty.IsTuple())
            {
                for (CTType elem : m_Ast.types->GetTuple(ty))
                    self(self, elem);
                return;
            }
            leaves.emplace_back(ty, cur_offset);
            ++cur_offset;
        };
        collect(collect, type);

        if (leaves.empty())
        {
            m_Builder.CommitInstruction(
                Instruction::Make<Format::iAsBx>(
                    Opcode::LoadImm, dst, static_cast<int16_t>(is_ne ? 0 : 1)));
            return;
        }

        std::vector<uint32_t> early_jmps;
        early_jmps.reserve(leaves.size() - 1);

        const Opcode cmp_op = is_ne ? Opcode::Ne : Opcode::Eq;
        const Opcode jmp_op = is_ne ? Opcode::Jnz : Opcode::Jz;

        for (size_t i = 0; i < leaves.size(); ++i)
        {
            const auto [leaf_ct, offset] = leaves[i];
            const uint8_t l_reg = static_cast<uint8_t>(lhs + offset);
            const uint8_t r_reg = static_cast<uint8_t>(rhs + offset);

            m_Builder.CommitInstruction(
                Instruction::Make<Format::iABC>(
                    cmp_op, ToVMType(leaf_ct), dst, l_reg, r_reg));

            if (i + 1 < leaves.size())
                early_jmps.push_back(EmitJump(jmp_op, dst));
        }

        const uint32_t end_pc = m_Builder.GetCodeSize();
        for (uint32_t jmp_pc : early_jmps)
        {
            PatchJump(jmp_pc, end_pc, node);
            if (m_Func.failed) return;
        }
    }

    void CodeGen::CompileBinary(uint32_t node, uint8_t dst)
    {
        const auto& bin = GetNode(node).data.binary;

        switch (LoweringOf(node))
        {
            case LoweringKind::ShortCircuit:
            {
                CompileExpr(bin.lhs, dst);
                if (m_Func.failed) return;

                Opcode jmp_op = (bin.op == Operator::And) ? Opcode::Jz : Opcode::Jnz;
                uint32_t skip_pc = EmitJump(jmp_op, dst);

                CompileExpr(bin.rhs, dst);
                if (m_Func.failed) return;

                PatchJump(skip_pc, m_Builder.GetCodeSize(), node);
                return;
            }
            case LoweringKind::StructuralEq:
            {
                TempGuard guard(m_Context.reg_top);
                uint8_t lhs = CompileLhsOperand(bin.lhs, bin.rhs);
                uint8_t rhs = CompileOperand(bin.rhs);
                if (m_Func.failed) return;

                EmitStructuralEq(TypeOf(bin.lhs), dst, lhs, rhs, bin.op == Operator::Ne, node);
                return;
            }
            case LoweringKind::Intrinsic:
            {
                TempGuard guard(m_Context.reg_top);
                uint8_t lhs = CompileLhsOperand(bin.lhs, bin.rhs);
                uint8_t rhs = CompileOperand(bin.rhs);
                if (m_Func.failed) return;

                EmitBinaryOp(bin.op, TypeOf(bin.lhs), dst, lhs, rhs);
                return;
            }
            default:
                ZN_CORE_ASSERT(false, "Unlowered binary expression");
                return;
        }
    }

    uint8_t CodeGen::CompileOperand(uint32_t expr)
    {
        if (m_Func.failed) return INVALID_REG;

        while (GetNode(expr).type == NodeType::ParenExpr) // unparen
            expr = GetNode(expr).data.child;

        if (GetNode(expr).type == NodeType::Identifier)
        {
            const auto* var = FindLocal(GetName(expr));
            ZN_CORE_ASSERT(var != nullptr, "Undefined local variable");
            return var->reg;
        }

        uint8_t temp = AllocTemp(expr, SlotCount(TypeOf(expr)));
        if (temp == INVALID_REG) return INVALID_REG;

        CompileExpr(expr, temp);
        return temp;
    }

    bool CodeGen::MayMutateVar(uint32_t node, std::string_view name) const
    {
        if (node == ERROR_NODE || node >= m_Ast.nodes.size()) return false;
        const auto& n = GetNode(node);
        switch (n.type)
        {
            case NodeType::AssignStmt:
            {
                const auto& as = n.data.assign;
                if (GetNode(as.target).type != NodeType::Identifier || GetName(as.target) == name)
                    return true;
                return MayMutateVar(as.value, name);
            }
            case NodeType::ParenExpr:
            case NodeType::DerefExpr:
            case NodeType::ExprStmt:
            case NodeType::ReturnStmt:
                return MayMutateVar(n.data.child, name);
            case NodeType::UnaryExpr:
                return MayMutateVar(n.data.unary.operand, name);
            case NodeType::CastExpr:
                return MayMutateVar(n.data.cast.expr, name);
            case NodeType::BorrowExpr:
                return MayMutateVar(n.data.borrow.operand, name);
            case NodeType::BinaryExpr:
                return MayMutateVar(n.data.binary.lhs, name) || MayMutateVar(n.data.binary.rhs, name);
            case NodeType::CallExpr:
                return MayMutateVar(n.data.call.callee, name) || MayMutateVar(n.data.call.args, name);
            case NodeType::FieldAccess:
                return MayMutateVar(n.data.access.target, name);
            case NodeType::IndexExpr:
                return MayMutateVar(n.data.access.target, name) || MayMutateVar(n.data.access.member, name);
            case NodeType::WhereExpr:
                return MayMutateVar(n.data.where_expr.bindings, name) || MayMutateVar(n.data.where_expr.expr, name);
            case NodeType::Binding:
                return MayMutateVar(n.data.binding.value, name);
            case NodeType::IfExpr:
                return MayMutateVar(n.data.if_expr.cond, name)
                    || MayMutateVar(n.data.if_expr.then_branch, name)
                    || MayMutateVar(n.data.if_expr.else_branch, name);
            case NodeType::ForExpr:
                return MayMutateVar(n.data.for_expr.cond, name) || MayMutateVar(n.data.for_expr.body, name);
            case NodeType::ForInExpr:
                return MayMutateVar(n.data.for_in.iterable, name) || MayMutateVar(n.data.for_in.body, name);
            case NodeType::LabeledExpr:
                return MayMutateVar(n.data.labeled.body, name);
            case NodeType::LetStmt:
                return MayMutateVar(n.data.let.value, name);
            case NodeType::BreakStmt:
                return MayMutateVar(n.data.break_stmt.value, name);
            case NodeType::FieldInit:
                return MayMutateVar(n.data.field_init.value, name);
            case NodeType::StructInit:
                return MayMutateVar(n.data.struct_init.fields, name);
            case NodeType::NewExpr:
                return MayMutateVar(n.data.new_expr.args, name);
            case NodeType::ArgList:
            case NodeType::Tuple:
            case NodeType::BlockExpr:
            case NodeType::BindingList:
            case NodeType::FieldInitList:
            {
                const uint32_t count = ListCount(node);
                for (uint32_t i = 0; i < count; ++i)
                    if (MayMutateVar(ListItem(node, i), name))
                        return true;
                return false;
            }
            default:
                return false;
        }
    }

    bool CodeGen::IsDirectAssignSafe(uint32_t expr) const
    {
        while (expr != ERROR_NODE && expr < m_Ast.nodes.size() &&
               GetNode(expr).type == NodeType::ParenExpr)
        {
            expr = GetNode(expr).data.child;
        }
        if (expr == ERROR_NODE || expr >= m_Ast.nodes.size()) return false;

        const auto& n = GetNode(expr);
        switch (n.type)
        {
            case NodeType::Bool:
            case NodeType::Integer:
            case NodeType::Decimal:
            case NodeType::Identifier:
            case NodeType::CallExpr:
                return true;
            case NodeType::BinaryExpr:
                return LoweringOf(expr) != LoweringKind::ShortCircuit;
            case NodeType::UnaryExpr:
                return IsDirectAssignSafe(n.data.unary.operand);
            case NodeType::CastExpr:
                return IsDirectAssignSafe(n.data.cast.expr);
            default:
                return false;
        }
    }

    uint8_t CodeGen::CompileLhsOperand(uint32_t lhs_expr, uint32_t rhs_expr)
    {
        if (m_Func.failed) return INVALID_REG;

        while (GetNode(lhs_expr).type == NodeType::ParenExpr)
            lhs_expr = GetNode(lhs_expr).data.child;

        if (GetNode(lhs_expr).type == NodeType::Identifier)
        {
            const auto* var = FindLocal(GetName(lhs_expr));
            ZN_CORE_ASSERT(var != nullptr, "Undefined local variable");
            const uint16_t slots = SlotCount(var->type);
            if (slots > 0 && MayMutateVar(rhs_expr, var->name))
            {
                uint8_t tmp = AllocTemp(lhs_expr, slots);
                if (tmp == INVALID_REG) return INVALID_REG;
                EmitCopy(tmp, var->reg, slots);
                return tmp;
            }
            return var->reg;
        }

        return CompileOperand(lhs_expr);
    }

}
