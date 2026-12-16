#include "Zenith/Core/Assert.h"
#include "Zenith/Compiler/CTType.h"
#include "Zenith/Compiler/Constraint.h"
#include "Zenith/Compiler/Diagnostic.h"
#include "Zenith/Compiler/Utils.h"
#include "Zenith/Compiler/Node.h"
#include "Zenith/Compiler/TypeChecker.h"

#include <algorithm>
#include <string>
#include <string_view>

#define ACTUAL(type) { actual = (type); break; }
#define ERROR() { ACTUAL(CTType::Error()); }
#define COMMIT_ERROR(...) { AddError(node, { __VA_ARGS__ }); ERROR(); }

namespace Zenith {

    AstView TypeChecker::Validate(AstView ast)
    {
        Clear();
        m_Ast = ast;

        m_NodeTypes.assign(m_Ast.nodes.size(), CTType::Unknown());
        CollectSignature();

        m_Table.ForEach([this](const FuncView& func)
        {
            if (func.decl_node == ERROR_NODE) return;
            const auto& decl = m_Ast.nodes[func.decl_node];
            if (m_NodeTypes[func.decl_node] == CTType::Error()) return;

            m_Solver.Reset(&m_Types);
            m_Targets.clear();
            m_PendingNodes.clear();

            const auto& sign = m_Ast.nodes[decl.data.func_decl.sign];
            m_CurrentFunc = { .ret_type = func.ret_type, .reachable = true };
            PushScope();

            uint32_t params_cnt = ListCount(sign.data.func_sign.params);
            for (uint32_t j = 0; j < params_cnt; ++j)
            {
                const uint32_t param_idx = ListItem(sign.data.func_sign.params, j);
                const auto& param = m_Ast.nodes[param_idx].data.param;
                CTType param_type = func.params[j];

                if (m_Ast.nodes[param.name].type == NodeType::Wildcard)
                {
                    SetNodeType(param_idx, param_type);
                    SetNodeType(param.name, param_type);
                    continue;
                }

                std::string_view param_name = GetName(param.name);
                if (!AddSymbol({
                    .name = param_name,
                    .depth = m_CurrentDepth,
                    .type = param_type,
                    .is_mut = (param.is_mut != 0)
                })) AddError(param.name, { DiagType::RedeclaredIdentifier, param_name });

                SetNodeType(param_idx, param_type);
                SetNodeType(param.name, param_type);
            }

            CheckBlock(decl.data.func_decl.body, CTType::Unit(), "", false);
            PopScope();
            ZN_CORE_ASSERT(m_CurrentDepth == 0, "Unbalanced scope depth after function check");
            ZN_CORE_ASSERT(m_Targets.empty(), "Unbalanced control target stack after function check");

            if (m_CurrentFunc.ret_type != CTType::Unit() &&
                m_CurrentFunc.ret_type != CTType::Error() &&
                m_CurrentFunc.reachable)
            {
                AddError(sign.data.func_sign.name, { DiagType::MissingReturn, func.name });
                SetNodeType(func.decl_node, CTType::Error());
            }

            m_Solver.Solve([this](Diagnostic&& d) {
                m_Errors.Push(std::move(d));
            });

            std::sort(m_PendingNodes.begin(), m_PendingNodes.end());
            m_PendingNodes.erase(std::unique(m_PendingNodes.begin(), m_PendingNodes.end()), m_PendingNodes.end());
            for (uint32_t idx : m_PendingNodes)
            {
                if (!m_NodeTypes[idx].IsVar() && !m_NodeTypes[idx].IsTuple()) continue;
                CTType resolved = m_Solver.Resolve(m_NodeTypes[idx]);
                if (m_Solver.HasUnresolvedVar(resolved))
                {
                    AddError(idx, { DiagType::CannotInferType });
                    m_NodeTypes[idx] = CTType::Error();
                }
                else m_NodeTypes[idx] = resolved;
            }
        });

        m_Ast.node_types = m_NodeTypes;
        m_Ast.signatures = &m_Table;
        m_Ast.types = &m_Types;
        m_Ast.main_proto_id = m_MainProtoId;
        return m_Ast;
    }

    CTType TypeChecker::ValidateIntLiteral(uint32_t node, uint64_t mag, bool is_neg, CTType expected, DiagType diag)
    {
        if (expected && !expected.IsVar())
        {
            if (!Utils::IsInteger(expected)) return CTType::I64();
            if (!Utils::CheckIntRange(mag, is_neg, expected))
            {
                AddError(node, { DiagType::LiteralOutOfRange, {}, expected, CTType::I64() });
                return CTType::Error();
            }
            return expected;
        }

        CTType v = m_Solver.Fresh();
        m_Solver.Emit({
            .kind = Constraint::Kind::IntLit,
            .lhs = v,
            .lit = { .int_lit = { mag, is_neg } },
            .diag = { .node = node, .token = m_Ast.nodes[node].start_token, .diag = diag }
        });
        return v;
    }

    CTType TypeChecker::ValidateExpr(uint32_t node, CTType expected, DiagType diag)
    {
        if (node == ERROR_NODE || node >= m_Ast.nodes.size()) return CTType::Error();
        const auto& n = m_Ast.nodes[node];
        CTType actual = CTType::Error();
        switch (n.type)
        {
            case NodeType::Integer: ACTUAL(ValidateIntLiteral(node, n.data.u64, false, expected, diag));
            case NodeType::Decimal:
            {
                if (expected && !expected.IsVar())
                {
                    if (!Utils::IsFloat(expected)) ACTUAL(CTType::F64());
                    if (!Utils::CheckFloatRange(n.data.f64, expected))
                        COMMIT_ERROR(DiagType::LiteralOutOfRange, {}, expected, CTType::F64());
                    ACTUAL(expected);
                }

                CTType v = m_Solver.Fresh();
                m_Solver.Emit({
                    .kind = Constraint::Kind::FloatLit,
                    .lhs = v,
                    .lit = { .f64 = n.data.f64 },
                    .diag = { .node = node, .token = n.start_token, .diag = diag }
                });
                ACTUAL(v);
            }
            case NodeType::Bool: ACTUAL(CTType::Bool());
            case NodeType::ParenExpr: ACTUAL(ValidateExpr(n.data.child, expected, diag));
            case NodeType::Identifier:
            {
                auto name = GetName(node);
                auto symbol = FindSymbols(name);
                if (symbol.has_value()) ACTUAL(symbol->type);
                COMMIT_ERROR(DiagType::UnknownIdentifier, name);
            }
            case NodeType::Tuple:
            {
                uint32_t count = ListCount(node);
                if (count == 0) ACTUAL(CTType::Unit());

                bool propagate = expected.IsTuple() && m_Types.GetTuple(expected).size() == count;
                const size_t base = m_Scratch.size();
                bool has_error = false;
                for (uint32_t i = 0; i < count; ++i)
                {
                    CTType elem_expected = propagate ? m_Types.GetTuple(expected)[i] : CTType::Unknown();
                    CTType elem_type = ValidateExpr(ListItem(node, i), elem_expected, diag);
                    if (elem_type.IsError()) has_error = true;
                    m_Scratch.push_back(elem_type);
                }
                CTType tup = has_error
                    ? CTType::Error()
                    : m_Types.InternTuple({ m_Scratch.data() + base, count });
                m_Scratch.resize(base);
                ACTUAL(tup);
            }
            case NodeType::CallExpr:
            {
                if (n.data.call.callee == ERROR_NODE || n.data.call.callee >= m_Ast.nodes.size()) ERROR();
                // TODO: support general callable expr
                auto callee = m_Ast.nodes[n.data.call.callee].type;
                if (callee != NodeType::Identifier)
                    COMMIT_ERROR(DiagType::UnsupportedFeature, "indirect function calls");

                auto name = GetName(n.data.call.callee);
                auto sig = m_Table.Find(name);
                if (!sig.has_value())
                    COMMIT_ERROR(DiagType::UnknownIdentifier, name);

                if (n.data.call.args == ERROR_NODE || n.data.call.args >= m_Ast.nodes.size()) ERROR();
                uint32_t count = ListCount(n.data.call.args);
                if (count != sig->params.size())
                {
                    std::string args = std::to_string(sig->params.size()) + '\x1f' + std::to_string(count);
                    COMMIT_ERROR(DiagType::WrongArgCount, args);
                }

                bool has_error = false;
                for (size_t i = 0; i < count; ++i)
                {
                    uint32_t arg = ListItem(n.data.call.args, i);
                    if (ValidateExpr(arg, sig->params[i],
                                DiagType::ArgTypeMismatch) == CTType::Error()) has_error = true;
                }
                if (has_error) ERROR();
                ACTUAL(sig->ret_type);
            }
            case NodeType::UnaryExpr:
            {
                uint32_t opnd_idx = n.data.unary.operand;
                // Fold unary '-' with integer literals so signed min bounds (e.g. -128 for i8) pass range checks.
                if (n.data.unary.op == Operator::Neg &&
                    opnd_idx != ERROR_NODE && opnd_idx < m_Ast.nodes.size() &&
                    m_Ast.nodes[opnd_idx].type == NodeType::Integer)
                {
                    CTType t = ValidateIntLiteral(node, m_Ast.nodes[opnd_idx].data.u64, true, expected, diag);
                    SetNodeType(opnd_idx, t);
                    ACTUAL(t);
                }

                auto operand = ValidateExpr(opnd_idx, CTType::Unknown());
                if (operand == CTType::Error()) ERROR();

                CTType res = m_Solver.Fresh();
                m_Solver.Emit({
                    .kind = Constraint::Kind::UnaryOp,
                    .lhs = operand,
                    .result = res,
                    .op = n.data.unary.op,
                    .diag = { .node = node, .token = n.start_token, .diag = diag }
                });
                ACTUAL(res);
            }
            case NodeType::BinaryExpr:
            {
                auto lhs = ValidateExpr(n.data.binary.lhs, CTType::Unknown());
                CTType rhs_expected = (lhs.kind == CTType::Kind::Error ||
                                       lhs.kind == CTType::Kind::Unknown)
                    ? CTType::Unknown() : lhs;
                auto rhs = ValidateExpr(n.data.binary.rhs, rhs_expected);
                if (lhs == CTType::Error() || rhs == CTType::Error()) ERROR();

                CTType res = m_Solver.Fresh();
                m_Solver.Emit({
                    .kind = Constraint::Kind::BinaryOp,
                    .lhs = lhs,
                    .rhs = rhs,
                    .result = res,
                    .op = n.data.binary.op,
                    .diag = { .node = node, .token = n.start_token, .diag = diag }
                });
                ACTUAL(res);
            }
            case NodeType::CastExpr:
            {
                auto src = ValidateExpr(n.data.cast.expr, CTType::Unknown());
                auto dst = ResolveTypeNode(n.data.cast.type);
                if (src == CTType::Error() || dst == CTType::Error()) ERROR();

                if (!m_Solver.HasUnresolvedVar(src))
                {
                    if (Utils::ValidatePrimitiveCast(src, dst)) ACTUAL(dst);
                    COMMIT_ERROR(DiagType::CoerceFailure, {}, dst, src);
                }

                m_Solver.Emit({
                    .kind = Constraint::Kind::Cast,
                    .lhs = src,
                    .rhs = dst,
                    .diag = { .node = node, .token = n.start_token, .diag = DiagType::CoerceFailure }
                });
                ACTUAL(dst);
            }
            case NodeType::WhereExpr:
            {
                uint32_t expr = n.data.where_expr.expr;
                uint32_t bindings = n.data.where_expr.bindings;
                uint32_t count = (bindings != ERROR_NODE) ? ListCount(bindings) : 0;

                if (count == 0)
                {
                    if (bindings != ERROR_NODE) SetNodeType(bindings, CTType::Unit());
                    ACTUAL(ValidateExpr(expr, expected, diag));
                }

                PushScope();
                for (uint32_t i = 0; i < count; ++i)
                {
                    uint32_t b_idx = ListItem(bindings, i);
                    const auto& b = m_Ast.nodes[b_idx].data.binding;

                    if (b.pattern == ERROR_NODE)
                    {
                        ValidateExpr(b.value, CTType::Unknown());
                        SetNodeType(b_idx, CTType::Error());
                        continue;
                    }

                    CTType ann_type = (b.type != ERROR_NODE) ? ResolveTypeNode(b.type) : CTType::Unknown();
                    CTType val_type = ValidateExpr(b.value, ann_type, DiagType::LetTypeMismatch);
                    CTType bind_type = (b.type != ERROR_NODE) ? ann_type : val_type;

                    bool ok = CheckPattern(b.pattern, bind_type, false);
                    SetNodeType(b_idx, ok ? bind_type : CTType::Error());
                }
                SetNodeType(bindings, CTType::Unit());

                CTType res = ValidateExpr(expr, expected, diag);
                PopScope();
                ACTUAL(res);
            }
            case NodeType::BlockExpr: ACTUAL(CheckBlock(node, expected, "", true));
            case NodeType::IfExpr:    ACTUAL(CheckIf(node, expected));
            case NodeType::ForExpr:   ACTUAL(CheckFor(node, expected));
            case NodeType::LabeledExpr:
            {
                uint32_t label = n.data.labeled.label;
                uint32_t body  = n.data.labeled.body;
                if (label == ERROR_NODE || body == ERROR_NODE || body >= m_Ast.nodes.size()) ERROR();

                std::string_view name = GetName(label);
                const auto& expr = m_Ast.nodes[body];
                if (!IsLabelableNode(expr.type))
                    COMMIT_ERROR(DiagType::UnsupportedFeature, "labeled expression body");
                switch (expr.type)
                {
                    case NodeType::BlockExpr: ACTUAL(CheckBlock(body, expected, name, true));
                    case NodeType::IfExpr:    ACTUAL(CheckIf(body, expected, name));
                    case NodeType::ForExpr:   ACTUAL(CheckFor(body, expected, name));
                    case NodeType::ForInExpr: COMMIT_ERROR(DiagType::UnsupportedFeature, "for-in loops");
                    default:                  ERROR();
                }
                break;
            }

            default: COMMIT_ERROR(DiagType::UnsupportedFeature, "expression");
        }

        if (actual == CTType::Error() || expected == CTType::Error())
            return SetNodeType(node, CTType::Error());

        if (expected != CTType::Unknown())
        {
            bool exp_has_var = m_Solver.HasUnresolvedVar(expected);
            bool act_has_var = m_Solver.HasUnresolvedVar(actual);
            if (exp_has_var || act_has_var)
            {
                m_Solver.Emit({
                    .kind = Constraint::Kind::Eq,
                    .lhs = expected,
                    .rhs = actual,
                    .diag = {
                        .node = node,
                        .token = n.start_token,
                        .diag = diag
                    }
                });

                return SetNodeType(node, act_has_var ? expected : actual);
            }
            if (actual != expected)
            {
                AddError(node, { diag, {}, expected, actual });
                return SetNodeType(node, CTType::Error());
            }
            return SetNodeType(node, expected);
        }

        return SetNodeType(node, actual);
    }

    CTType TypeChecker::CheckBlock(uint32_t node, CTType expected, std::string_view label, bool push_target)
    {
        if (node == ERROR_NODE || node >= m_Ast.nodes.size()) return CTType::Error();
        if (expected == CTType::Error()) return CTType::Error();

        CTType target_type = (expected != CTType::Unknown()) ? expected : m_Solver.Fresh();

        PushScope();
        if (push_target) PushTarget({
            .label = label,
            .expected = target_type,
            .is_loop = false,
            .has_break = false
        });

        uint32_t stmt_cnt = ListCount(node);
        for (size_t i = 0; i < stmt_cnt; ++i)
            CheckStmt(ListItem(node, i));

        bool end_reachable = m_CurrentFunc.reachable;
        bool has_break = false;
        if (push_target)
        {
            auto target = PopTarget();
            has_break = target.has_break;
            if (target.has_reachable_break) m_CurrentFunc.reachable = true;
        }
        PopScope();

        if (push_target && (!has_break || end_reachable))
        {
            if (m_Solver.HasUnresolvedVar(target_type))
                m_Solver.Emit({
                    .kind = Constraint::Kind::Eq,
                    .lhs = target_type,
                    .rhs = CTType::Unit(),
                    .diag = {
                        .node = node,
                        .token = m_Ast.nodes[node].start_token,
                        .diag = has_break ? DiagType::BreakTypeMismatch : DiagType::BlockMissingBreak
                    }
                });
            else if (target_type != CTType::Unit())
            {
                AddError(node, { DiagType::BlockMissingBreak });
                return SetNodeType(node, CTType::Error());
            }
        }

        return SetNodeType(node, target_type);
    }

    CTType TypeChecker::CheckIf(uint32_t node, CTType expected, std::string_view label,
                                bool inherited_label, bool* out_produced_value)
    {
        if (node == ERROR_NODE || node >= m_Ast.nodes.size()) return CTType::Error();
        if (expected == CTType::Error()) return CTType::Error();

        const auto& ie = m_Ast.nodes[node].data.if_expr;
        ValidateExpr(ie.cond, CTType::Bool(), DiagType::TypeMismatch);

        const bool has_else = (ie.else_branch != ERROR_NODE);
        const bool is_check = (expected != CTType::Unknown());
        const bool has_label = !label.empty() || inherited_label;
        CTType res_type = has_else ? (is_check ? expected : m_Solver.Fresh()) : CTType::Unit();

        if (!has_else && inherited_label && is_check)
        {
            if (m_Solver.HasUnresolvedVar(expected))
            {
                m_Solver.Emit({
                    .kind = Constraint::Kind::Eq,
                    .lhs = expected,
                    .rhs = CTType::Unit(),
                    .diag = {
                        .node = node,
                        .token = m_Ast.nodes[node].start_token,
                        .diag = DiagType::TypeMismatch
                    }
                });
            }
            else if (expected != CTType::Unit())
            {
                AddError(node, { DiagType::TypeMismatch, {}, expected, CTType::Unit() });
            }
        }

        if (!label.empty())
            PushTarget({
                .label = label,
                .expected = res_type,
                .is_loop = false, .has_break = false
            });

        bool produced_value = false;
        auto check_branch = [&](uint32_t br, bool is_else_branch) -> CTType
        {
            const auto& bn = m_Ast.nodes[br];
            if (bn.type == NodeType::BlockExpr)
            {
                CTType bt = CheckBlock(br, CTType::Unit(), "", false);
                if (m_CurrentFunc.reachable)
                {
                    if (m_Solver.HasUnresolvedVar(res_type))
                    {
                        m_Solver.Emit({
                            .kind = Constraint::Kind::Eq,
                            .lhs = res_type,
                            .rhs = CTType::Unit(),
                            .diag = {
                                .node = br,
                                .token = bn.start_token,
                                .diag = DiagType::BreakTypeMismatch
                            }
                        });
                    }
                    else if (res_type != CTType::Unit() && res_type != CTType::Error())
                    {
                        AddError(br, { DiagType::BlockMissingBreak });
                        return CTType::Error();
                    }
                }
                return bt;
            }

            if (is_else_branch && bn.type == NodeType::IfExpr)
            {
                bool inner_produced = false;
                CTType it = CheckIf(br, res_type, "", has_label, &inner_produced);
                if (inner_produced) produced_value = true;
                return it;
            }

            produced_value = true;
            return ValidateExpr(br, res_type);
        };

        const bool entry_reachable = m_CurrentFunc.reachable;

        CTType then_type = check_branch(ie.then_branch, false);
        const bool then_reachable = m_CurrentFunc.reachable;

        bool else_reachable = entry_reachable;
        CTType else_type = CTType::Unit();
        if (has_else)
        {
            m_CurrentFunc.reachable = entry_reachable;
            else_type = check_branch(ie.else_branch, true);
            else_reachable = m_CurrentFunc.reachable;
        }

        bool broke = false;
        bool has_break = false;
        if (!label.empty())
        {
            auto target = PopTarget();
            has_break = target.has_break;
            broke = target.has_reachable_break;
        }
        m_CurrentFunc.reachable = then_reachable || else_reachable || broke;

        if (has_break) produced_value = true;
        if (out_produced_value) *out_produced_value = produced_value;

        if (then_type == CTType::Error() || else_type == CTType::Error())
            return SetNodeType(node, CTType::Error());

        if (has_else && !inherited_label && !produced_value)
        {
            if (m_Solver.HasUnresolvedVar(res_type))
            {
                m_Solver.Emit({
                    .kind = Constraint::Kind::Eq,
                    .lhs = res_type,
                    .rhs = CTType::Unit(),
                    .diag = {
                        .node = node,
                        .token = m_Ast.nodes[node].start_token,
                        .diag = DiagType::BlockMissingBreak
                    }
                });
            }
            else if (res_type != CTType::Unit() && res_type != CTType::Error())
            {
                AddError(node, { DiagType::BlockMissingBreak });
                return SetNodeType(node, CTType::Error());
            }
        }

        return SetNodeType(node, res_type);
    }

    CTType TypeChecker::CheckFor(uint32_t node, CTType expected, std::string_view label)
    {
        if (node == ERROR_NODE || node >= m_Ast.nodes.size()) return CTType::Error();
        if (expected == CTType::Error()) return CTType::Error();

        const auto& fe = m_Ast.nodes[node].data.for_expr;
        bool has_cond = (fe.cond != ERROR_NODE);
        if (has_cond)
            ValidateExpr(fe.cond, CTType::Bool(), DiagType::TypeMismatch);

        CTType target_type = has_cond
            ? CTType::Unit()
            : ((expected != CTType::Unknown()) ? expected : m_Solver.Fresh());
        PushTarget({
            .label = label,
            .expected = target_type,
            .is_loop = true,
            .has_break = false
        });

        bool entry_reachable = m_CurrentFunc.reachable;
        CheckBlock(fe.body, CTType::Unit(), "", false);
        auto target = PopTarget();
        bool has_break = target.has_break;
        m_CurrentFunc.reachable = entry_reachable && (has_cond || target.has_reachable_break);


        if (!has_cond && !has_break)
        {
            if (m_Solver.HasUnresolvedVar(target_type))
                m_Solver.Emit({
                    .kind = Constraint::Kind::Eq,
                    .lhs = target_type,
                    .rhs = CTType::Unit(),
                    .diag = {
                        .node = node,
                        .token = m_Ast.nodes[node].start_token,
                        .diag = DiagType::BreakTypeMismatch
                    }
                });
            else if (target_type != CTType::Unit())
            {
                AddError(node, { DiagType::BlockMissingBreak });
                return SetNodeType(node, CTType::Error());
            }
        }

        return SetNodeType(node, target_type);
    }

    bool TypeChecker::CheckPattern(uint32_t pattern_node, CTType type, bool allow_mut)
    {
        if (pattern_node == ERROR_NODE || pattern_node >= m_Ast.nodes.size()) return false;
        const auto& n = m_Ast.nodes[pattern_node];

        switch (n.type)
        {
            case NodeType::IdentPattern:
            {
                uint32_t ident = n.data.ident_pattern.ident;
                bool is_mut = allow_mut && (n.data.ident_pattern.is_mut != 0);
                std::string_view name = GetName(ident);

                SetNodeType(pattern_node, type);
                SetNodeType(ident, type);

                if (!AddSymbol({ name, m_CurrentDepth, type, is_mut }))
                {
                    AddError(ident, { DiagType::RedeclaredIdentifier, name });
                    SetNodeType(ident, CTType::Error());
                    SetNodeType(pattern_node, CTType::Error());
                    return false;
                }
                return true;
            }
            case NodeType::Wildcard:
            {
                SetNodeType(pattern_node, type);
                return true;
            }
            case NodeType::TuplePattern:
            {
                uint32_t count = ListCount(pattern_node);

                if (type.IsError())
                {
                    for (uint32_t i = 0; i < count; ++i)
                        CheckPattern(ListItem(pattern_node, i), CTType::Error(), allow_mut);
                    SetNodeType(pattern_node, CTType::Error());
                    return false;
                }

                if (type.IsVar())
                {
                    const size_t base = m_Scratch.size();
                    for (uint32_t i = 0; i < count; ++i)
                        m_Scratch.push_back(m_Solver.Fresh(true));
                    CTType tuple_var = m_Types.InternTuple({ m_Scratch.data() + base, count });
                    m_Scratch.resize(base);

                    m_Solver.Emit({
                        .kind = Constraint::Kind::Eq,
                        .lhs = tuple_var,
                        .rhs = type,
                        .diag = {
                            .args = std::to_string(count) + "-element tuple pattern",
                            .node = pattern_node,
                            .token = n.start_token,
                            .diag = DiagType::PatternMismatch
                        }
                    });

                    bool ok = true;
                    for (uint32_t i = 0; i < count; ++i)
                    {
                        CTType elem_var = m_Types.GetTuple(tuple_var)[i];
                        if (!CheckPattern(ListItem(pattern_node, i), elem_var, allow_mut))
                            ok = false;
                    }
                    SetNodeType(pattern_node, ok ? tuple_var : CTType::Error());
                    return ok;
                }

                if (type.IsTuple() && m_Types.GetTuple(type).size() == count)
                {
                    bool ok = true;
                    for (uint32_t i = 0; i < count; ++i)
                    {
                        CTType elem_type = m_Types.GetTuple(type)[i];
                        if (!CheckPattern(ListItem(pattern_node, i), elem_type, allow_mut))
                            ok = false;
                    }
                    SetNodeType(pattern_node, ok ? type : CTType::Error());
                    return ok;
                }

                std::string desc = std::to_string(count) + "-element tuple pattern";
                if (m_Solver.HasUnresolvedVar(type))
                {
                    m_Solver.Emit({
                        .kind = Constraint::Kind::Eq,
                        .lhs = CTType::Unit(),
                        .rhs = type,
                        .diag = {
                            .args = std::move(desc),
                            .node = pattern_node,
                            .token = n.start_token,
                            .diag = DiagType::PatternMismatch
                        }
                    });
                }
                else
                {
                    AddError(pattern_node, { DiagType::PatternMismatch, desc, CTType::Error(), type });
                }

                for (uint32_t i = 0; i < count; ++i)
                    CheckPattern(ListItem(pattern_node, i), CTType::Error(), allow_mut);
                SetNodeType(pattern_node, CTType::Error());
                return false;
            }
            default:
            {
                AddError(pattern_node, { DiagType::UnsupportedFeature, "binding pattern" });
                SetNodeType(pattern_node, CTType::Error());
                return false;
            }
        }
    }

    void TypeChecker::CheckStmt(uint32_t node)
    {
        if (node == ERROR_NODE || node >= m_Ast.nodes.size()) return;
        const auto& n = m_Ast.nodes[node];

        switch (n.type)
        {
            case NodeType::LetStmt:
            {
                uint32_t pattern = n.data.let.pattern;
                uint32_t type = n.data.let.type;
                uint32_t value = n.data.let.value;

                if (pattern == ERROR_NODE) { ValidateExpr(value, CTType::Unknown()); SetNodeType(node, CTType::Error()); break; }

                CTType var_type = (type != ERROR_NODE) ? ResolveTypeNode(type) : CTType::Unknown();
                CTType val_type = ValidateExpr(value, var_type, DiagType::LetTypeMismatch);
                if (type == ERROR_NODE) var_type = val_type;

                bool ok = CheckPattern(pattern, var_type, true);
                SetNodeType(node, ok ? var_type : CTType::Error());
                break;
            }
            case NodeType::AssignStmt:
            {
                uint32_t target = n.data.assign.target;
                uint32_t value = n.data.assign.value;

                if (target == ERROR_NODE || target >= m_Ast.nodes.size())
                {
                    ValidateExpr(value, CTType::Unknown());
                    break;
                }

                if (!IsAssignTarget(m_Ast.nodes[target].type))
                {
                    AddError(target, { DiagType::InvalidAssignTarget });
                    ValidateExpr(value, CTType::Unknown());
                    SetNodeType(node, CTType::Error());
                    break;
                }
                if (m_Ast.nodes[target].type != NodeType::Identifier)
                {
                    AddError(target, { DiagType::UnsupportedFeature, "complex assignment target" });
                    ValidateExpr(value, CTType::Unknown());
                    SetNodeType(node, CTType::Error());
                    break;
                }

                std::string_view name = GetName(target);
                auto symbol = FindSymbols(name);
                if (!symbol.has_value())
                {
                    AddError(target, { DiagType::UnknownIdentifier, name });
                    ValidateExpr(value, CTType::Unknown());
                    SetNodeType(target, CTType::Error());
                    SetNodeType(node, CTType::Error());
                    break;
                }

                if (!symbol->is_mut)
                    AddError(target, { DiagType::ImmutableAssignment, name });

                CTType val_type = ValidateExpr(value, symbol->type, DiagType::AssignTypeMismatch);
                if (n.data.assign.is_compound && symbol->type != CTType::Error() && val_type != CTType::Error())
                {
                    m_Solver.Emit({
                        .kind = Constraint::Kind::BinaryOp,
                        .lhs = symbol->type,
                        .rhs = val_type,
                        .result = symbol->type,
                        .op = n.data.assign.op,
                        .diag = { .node = node, .token = n.start_token, .diag = DiagType::AssignTypeMismatch }
                    });
                }
                SetNodeType(target, symbol->type);
                SetNodeType(node, (!symbol->is_mut || val_type == CTType::Error()) ? CTType::Error() : CTType::Unit());
                break;
            }
            case NodeType::ReturnStmt:
            {
                uint32_t expr = n.data.child;
                bool has_err = false;
                if (expr != ERROR_NODE)
                {
                    has_err = (ValidateExpr(expr, m_CurrentFunc.ret_type, DiagType::ReturnTypeMismatch) == CTType::Error());
                }
                else if (m_CurrentFunc.ret_type != CTType::Unit() && m_CurrentFunc.ret_type != CTType::Error())
                {
                    AddError(node, { DiagType::ReturnTypeMismatch, {}, m_CurrentFunc.ret_type, CTType::Unit() });
                    has_err = true;
                }
                m_CurrentFunc.reachable = false;
                SetNodeType(node, has_err ? CTType::Error() : CTType::Unit());
                break;
            }
            case NodeType::BreakStmt:
            {
                uint32_t label = n.data.break_stmt.label;
                uint32_t value = n.data.break_stmt.value;

                ControlTarget* target = FindBreak(label);
                if (!target)
                {
                    if (label != ERROR_NODE)
                        AddError(label, { DiagType::UndeclaredLabel, GetName(label) });
                    else
                        AddError(node, { DiagType::BreakOutsideLoop });

                    if (value != ERROR_NODE) ValidateExpr(value, CTType::Unknown());
                    SetNodeType(node, CTType::Error());
                    break;
                }

                bool has_err = false;
                target->has_break = true;
                if (m_CurrentFunc.reachable) target->has_reachable_break = true;

                if (value != ERROR_NODE)
                    has_err = (ValidateExpr(value, target->expected, DiagType::BreakTypeMismatch) == CTType::Error());
                else if (m_Solver.HasUnresolvedVar(target->expected))
                {
                    m_Solver.Emit({
                        .kind = Constraint::Kind::Eq,
                        .lhs = target->expected,
                        .rhs = CTType::Unit(),
                        .diag = { .node = node, .token = n.start_token, .diag = DiagType::BreakTypeMismatch }
                    });
                }
                else if (target->expected != CTType::Unit() && target->expected != CTType::Error())
                {
                    AddError(node, { DiagType::BreakTypeMismatch, {}, target->expected, CTType::Unit() });
                    has_err = true;
                }
                m_CurrentFunc.reachable = false;
                SetNodeType(node, has_err ? CTType::Error() : CTType::Unit());
                break;
            }
            case NodeType::ContinueStmt:
            {
                uint32_t label = n.data.continue_stmt.label;
                ControlTarget* target = FindContinue(label);
                if (!target)
                {
                    if (label != ERROR_NODE && !FindBreak(label))
                        AddError(label, { DiagType::UndeclaredLabel, GetName(label) });
                    else
                        AddError(node, { DiagType::InvalidContinue });
                    SetNodeType(node, CTType::Error());
                    break;
                }
                m_CurrentFunc.reachable = false;
                SetNodeType(node, CTType::Unit());
                break;
            }
            case NodeType::ExprStmt:
            {
                CTType expr_type = ValidateExpr(n.data.child, CTType::Unknown());
                SetNodeType(node, expr_type == CTType::Error() ? CTType::Error() : CTType::Unit());
                break;
            }
            case NodeType::FuncDecl:
            {
                AddError(node, { DiagType::UnsupportedFeature, "nested functions" });
                SetNodeType(node, CTType::Error());
                break;
            }
            default:
            {
                AddError(node, { DiagType::UnsupportedFeature, "statement" });
                SetNodeType(node, CTType::Error());
                break;
            }
        }
    }
}
