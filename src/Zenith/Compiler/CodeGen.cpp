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
#include <cstdint>
#include <limits>
#include <ranges>
#include <string_view>

namespace Zenith {

    void CodeGen::Clear()
    {
        m_Ast = {};
        m_Builder.Clear();
        m_Errors.Clear();
        m_Context.Reset();
        m_Func = {};
        m_Scopes.clear();
        m_ConstCache.clear();
    }

    bool CodeGen::Generate(AstView ast, Module& out)
    {
        ZN_CORE_ASSERT(ast.signatures != nullptr, "AstView signatures cannot be null");
        ZN_CORE_ASSERT(ast.types != nullptr, "AstView types cannot be null");
        ZN_CORE_ASSERT(ast.lowerings.size() == ast.nodes.size(), "AstView lowerings size mismatch");
        Clear(); out.Clear(); m_Ast = ast;
        out.Reserve(static_cast<uint16_t>(m_Ast.signatures->Count()));

        bool is_valid = true;
        m_Ast.signatures->ForEach([this, &out, &is_valid](const FuncView& view)
        {
            CompileFunc(view);
            if (m_Func.failed) { is_valid = false; return; }
            out.Fill(view.protoId, m_Builder);
        });

        if (!is_valid || HasErrors()) return false;
        if (m_Ast.main_proto_id != INVALID_PROTO)
            out.SetEntry(m_Ast.main_proto_id);
        out.Freeze();
        return true;
    }

    const Node& CodeGen::GetNode(uint32_t idx) const
    {
        ZN_CORE_ASSERT(idx < m_Ast.nodes.size(), "Node index out of bounds");
        return m_Ast.nodes[idx];
    }

    CTType CodeGen::TypeOf(uint32_t idx) const
    {
        ZN_CORE_ASSERT(idx < m_Ast.node_types.size(), "Node type index out of bounds");
        return m_Ast.node_types[idx];
    }

    LoweringKind CodeGen::LoweringOf(uint32_t idx) const
    {
        ZN_CORE_ASSERT(idx < m_Ast.lowerings.size(), "Node lowering index out of bounds");
        return m_Ast.lowerings[idx];
    }

    std::string_view CodeGen::GetName(uint32_t node) const
    {
        std::string_view name;
        [[maybe_unused]] bool ok = Utils::GetName(m_Ast, node, name);
        ZN_CORE_ASSERT(ok, "Expected valid Identifier or Label node");
        return name;
    }

    uint32_t CodeGen::ListCount(uint32_t list_node) const
    {
        uint32_t count = 0;
        [[maybe_unused]] bool ok = Utils::ListCount(m_Ast, list_node, count);
        ZN_CORE_ASSERT(ok, "Invalid list node");
        return count;
    }

    uint32_t CodeGen::ListItem(uint32_t list_node, uint32_t i) const
    {
        uint32_t item = 0;
        [[maybe_unused]] bool ok = Utils::ListItem(m_Ast, list_node, i, item);
        ZN_CORE_ASSERT(ok, "Invalid list node or index out of bounds");
        return item;
    }

    void CodeGen::PushScope()
    {
        m_Context.scope_tops.push_back({m_Context.local_top,
                                        m_Context.reg_top });
        m_Context.local_top = m_Context.reg_top;
        ++m_Context.depth;
    }

    void CodeGen::PopScope()
    {
        ZN_CORE_ASSERT(m_Context.depth > 0 && !m_Context.scope_tops.empty(), "Scope underflow");
        while (!m_Context.locals.empty() &&
               m_Context.locals.back().depth == m_Context.depth)
            m_Context.locals.pop_back();
        const auto saved = m_Context.scope_tops.back();        
        m_Context.scope_tops.pop_back();
        m_Context.local_top = saved.local_top;
        m_Context.reg_top = saved.reg_top;
        --m_Context.depth;
    }

    uint16_t CodeGen::SlotCount(CTType type) const
    {
        return m_Ast.types->SlotCount(type);
    }

    uint8_t CodeGen::AllocLocal(uint32_t node, uint16_t slots)
    {
        if (slots == 0) return 0;
        if (static_cast<uint32_t>(m_Context.local_top) + slots > INVALID_REG)
            return AddError(node, DiagType::RegisterOverflow);
        uint8_t base = static_cast<uint8_t>(m_Context.local_top);
        m_Context.local_top += slots;
        m_Context.reg_top = std::max(m_Context.reg_top, m_Context.local_top);
        m_Context.max_regs = std::max(m_Context.max_regs, m_Context.reg_top);
        return base;
    }

    uint8_t CodeGen::AllocTemp(uint32_t node, uint16_t slots)
    {
        if (slots == 0) return 0;
        if (static_cast<uint32_t>(m_Context.reg_top) + slots > INVALID_REG)
            return AddError(node, DiagType::RegisterOverflow);
        uint8_t base = static_cast<uint8_t>(m_Context.reg_top);
        m_Context.reg_top += slots;
        m_Context.max_regs = std::max(m_Context.max_regs, m_Context.reg_top);
        return base;
    }

    const LocalVar* CodeGen::FindLocal(std::string_view name) const
    {
        for (const auto& var : m_Context.locals | std::views::reverse)
            if (var.name == name) return &var;
        return nullptr;
    }

    void CodeGen::PushControl(const ControlScope& scope)
    {
        m_Scopes.push_back(scope);
    }

    void CodeGen::PopControl(uint32_t node)
    {
        ZN_CORE_ASSERT(!m_Scopes.empty(), "Control stack is empty");
        const uint32_t end_pc = m_Builder.GetCodeSize();
        for (uint32_t jmp_pc : m_Scopes.back().break_jmps)
        {
            PatchJump(jmp_pc, end_pc, node);
            if (m_Func.failed) break;
        }
        m_Scopes.pop_back();
    }

    size_t CodeGen::FindBreak(uint32_t label) const
    {
        std::string_view name = (label == ERROR_NODE) ? "" : GetName(label);
        for (size_t i = m_Scopes.size(); i > 0; --i)
        {
            const size_t idx = i - 1;
            const auto& scope = m_Scopes[idx];
            if (label == ERROR_NODE && scope.is_loop) return idx;
            if (label != ERROR_NODE && scope.label == name) return idx;
        }
        ZN_CORE_ASSERT(false, "Cannot find valid break target");
        return m_Scopes.size();
    }

    size_t CodeGen::FindContinue(uint32_t label) const
    {
        if (label == ERROR_NODE)
        {
            for (size_t i = m_Scopes.size(); i > 0; --i)
            {
                const size_t idx = i - 1;
                if (m_Scopes[idx].is_loop) return idx;
            }
            ZN_CORE_ASSERT(false, "Cannot find valid continue target");
            return m_Scopes.size();
        }

        std::string_view name = GetName(label);
        for (size_t i = m_Scopes.size(); i > 0; --i)
        {
            const size_t idx = i - 1;
            const auto& scope = m_Scopes[idx];
            if (scope.label == name)
            {
                ZN_CORE_ASSERT(scope.is_loop, "Continue target is not a loop");
                return idx;
            }
        }
        ZN_CORE_ASSERT(false, "Cannot find valid continue target");
        return m_Scopes.size();
    }

    void CodeGen::EmitTruncIfNeeded(uint8_t reg, CTType type)
    {
        CastKind kind;
        switch (type.kind)
        {
            case CTType::Kind::I8:  kind = CastKind::TruncI8;  break;
            case CTType::Kind::I16: kind = CastKind::TruncI16; break;
            case CTType::Kind::U8:  kind = CastKind::TruncU8;  break;
            case CTType::Kind::U16: kind = CastKind::TruncU16; break;
            default: return;
        }
        m_Builder.CommitInstruction(
            Instruction::Make<Format::iABC>(
                Opcode::Cast, reg, reg, static_cast<uint8_t>(kind)));
    }

    void CodeGen::EmitLoadConst(uint8_t dst, Value val, uint32_t node)
    {
        uint16_t idx = 0;
        if (auto it = m_ConstCache.find(val.u64); it != m_ConstCache.end()) idx = it->second;
        else
        {
            if (m_Builder.GetConstSize() > MAX_Bx)
            {
                AddError(node, DiagType::ConstantPoolOverflow);
                return;
            }
            idx = m_Builder.PushConstant(val);
            m_ConstCache.emplace(val.u64, idx);
        }
        m_Builder.CommitInstruction(
            Instruction::Make<Format::iABx>(
                Opcode::LoadConst, dst, idx));
    }

    void CodeGen::EmitIntConst(uint8_t dst, uint64_t bits, CTType type, uint32_t node)
    {
        const int64_t sval = static_cast<int64_t>(bits);
        const bool fits_i16 = (sval >= -32768 && sval <= 32767);
        if ((type == CTType::I64() && fits_i16) || (bits <= 32767ull))
        {
            m_Builder.CommitInstruction(
                Instruction::Make<Format::iAsBx>(
                    Opcode::LoadImm, dst, static_cast<int16_t>(bits)));
            return;
        }

        Value v{};
        switch (type.kind)
        {
            case CTType::Kind::I8:
            case CTType::Kind::I16:
            case CTType::Kind::I32: v.SetAs<Type::I32>(static_cast<int32_t>(bits)); break;
            case CTType::Kind::U8:
            case CTType::Kind::U16:
            case CTType::Kind::U32: v.SetAs<Type::U32>(static_cast<uint32_t>(bits)); break;
            case CTType::Kind::I64: v.SetAs<Type::I64>(sval); break;
            case CTType::Kind::U64: v.SetAs<Type::U64>(bits); break;
            default: ZN_CORE_ASSERT(false, "Unexpected integer constant type"); break;
        }
        EmitLoadConst(dst, v, node);
    }

    void CodeGen::EmitFloatConst(uint8_t dst, double val, CTType type, uint32_t node)
    {
        Value v{};
        if (type == CTType::F32()) v.SetAs<Type::F32>(static_cast<float>(val));
        else v.SetAs<Type::F64>(val);
        EmitLoadConst(dst, v, node);
    }

    void CodeGen::EmitCopy(uint8_t dst, uint8_t src, uint16_t slots)
    {
        if (slots == 0 || dst == src) return;
        ZN_CORE_ASSERT(static_cast<uint32_t>(dst) + slots <= INVALID_REG &&
                       static_cast<uint32_t>(src) + slots <= INVALID_REG,
                       "Copy register range out of bounds");
        if (slots == 1)
            m_Builder.CommitInstruction(
                Instruction::Make<Format::iABC>(Opcode::Mov, dst, src, uint8_t(0)));
        else
            m_Builder.CommitInstruction(
                Instruction::Make<Format::iABC>(Opcode::MovN, dst, src, static_cast<uint8_t>(slots)));
    }

    uint8_t CodeGen::AddError(uint32_t node, DiagType diag)
    {
        ZN_CORE_ASSERT(node < m_Ast.nodes.size(), "Invalid node index");
        const uint32_t token = m_Ast.nodes[node].start_token;
        ZN_CORE_ASSERT(token < m_Ast.tokens.size(), "Invalid token index");

        m_Errors.Push(Diagnostic
        {
            .args = std::string(m_Func.name),
            .node = node,
            .token = token,
            .severity = GetDiagDef(diag).severity,
            .diag = diag,
        });
        m_Func.failed = true;

        return INVALID_REG;
    }

    uint32_t CodeGen::EmitJump(Opcode op, uint8_t reg)
    {
        ZN_CORE_ASSERT(op == Opcode::Jmp || op == Opcode::Jz || op == Opcode::Jnz,
                       "Expected jump opcode");
        return m_Builder.CommitInstruction(
            Instruction::Make<Format::iAsBx>(
                op, reg, int16_t(0)));
    }

    void CodeGen::PatchJump(uint32_t jmp_pc, uint32_t target_pc, uint32_t node)
    {
        int64_t diff = static_cast<int64_t>(target_pc) - static_cast<int64_t>(jmp_pc + 1);
        if (diff < std::numeric_limits<int16_t>::min() ||
            diff > std::numeric_limits<int16_t>::max())
        {
            AddError(node, DiagType::JumpOffsetOverflow);
            return;
        }

        m_Builder.PatchJmp(jmp_pc, static_cast<int16_t>(diff));
    }

}
