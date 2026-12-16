#include "Zenith/Compiler/Constraint.h"
#include "Zenith/Compiler/TypeTable.h"
#include "Zenith/Compiler/Utils.h"
#include "Zenith/Core/Assert.h"

namespace Zenith {

    CTType ConstraintSolver::Fresh(bool is_pattern)
    {
        uint32_t id = m_NextVar++;
        m_Parents.push_back(CTType::Var(id));
        m_IsPatternVar.push_back(is_pattern);
        return m_Parents.back();
    }

    void ConstraintSolver::Emit(Constraint c)
    {
        if (c.kind == Constraint::Kind::Eq && c.lhs == c.rhs) return;
        m_Constraints.push_back(std::move(c));
    }

    void ConstraintSolver::Reset(TypeTable* types)
    {
        m_NextVar = 0;
        m_Types = types;
        m_Constraints.clear();
        m_Resolved.clear();
        m_Parents.clear();
        m_IsPatternVar.clear();
        m_Done.clear();
        m_Failed.clear();
    }

    CTType ConstraintSolver::Resolve(CTType t)
    {
        CTType curr = t;
        while (curr.IsVar())
        {
            ZN_CORE_ASSERT(curr.id < m_Parents.size(), "Type variable id out of bounds");
            if (m_Parents[curr.id] == curr) break;
            curr = m_Parents[curr.id];
        }

        if (curr.IsTuple())
        {
            ZN_CORE_ASSERT(m_Types != nullptr, "TypeTable not set");
            const size_t count = m_Types->GetTuple(curr).size();
            const size_t base = m_Resolved.size();
            bool changed = false;

            for (size_t i = 0; i < count; ++i)
            {
                CTType orig = m_Types->GetTuple(curr)[i];
                CTType elem = Resolve(orig);
                if (elem != orig && !changed)
                {
                    m_Resolved.reserve(base + count);
                    for (size_t j = 0; j < i; ++j)
                        m_Resolved.push_back(m_Types->GetTuple(curr)[j]);
                    changed = true;
                }
                if (changed) m_Resolved.push_back(elem);
            }

            if (changed)
            {
                curr = m_Types->InternTuple({ m_Resolved.data() + base, count });
                m_Resolved.resize(base);
            }
        }

        // path-compression
        CTType temp = t;
        while (temp.IsVar() && m_Parents[temp.id] != temp)
        {
            CTType next = m_Parents[temp.id];
            m_Parents[temp.id] = curr;
            temp = next;
        }

        return curr;
    }

    
    bool ConstraintSolver::HasUnresolvedVar(CTType type) const
    {
        while (type.IsVar())
        {
            ZN_CORE_ASSERT(type.id < m_Parents.size(), "Type variable id out of bounds");
            if (m_Parents[type.id] == type) return true;
            type = m_Parents[type.id];
        }

        if (type.IsTuple())
        {
            ZN_CORE_ASSERT(m_Types != nullptr, "TypeTable not set");
            for (CTType elem : m_Types->GetTuple(type))
                if (HasUnresolvedVar(elem))
                    return true;
        }

        return false;
    }

    bool ConstraintSolver::HasUnresolvedPatternVar(CTType type) const
    {
        while (type.IsVar())
        {
            ZN_CORE_ASSERT(type.id < m_Parents.size(), "Type variable id out of bounds");
            if (m_Parents[type.id] == type) return m_IsPatternVar[type.id];
            type = m_Parents[type.id];
        }

        if (type.IsTuple())
        {
            ZN_CORE_ASSERT(m_Types != nullptr, "TypeTable not set");
            for (CTType elem : m_Types->GetTuple(type))
                if (HasUnresolvedPatternVar(elem))
                    return true;
        }

        return false;
    }

    bool ConstraintSolver::HasError(CTType type) const
    {
        while (type.IsVar())
        {
            ZN_CORE_ASSERT(type.id < m_Parents.size(), "Type variable id out of bounds");
            if (m_Parents[type.id] == type) return false;
            type = m_Parents[type.id];
        }

        if (type.IsError()) return true;
        if (type.IsTuple())
        {
            ZN_CORE_ASSERT(m_Types != nullptr, "TypeTable not set");
            for (CTType elem : m_Types->GetTuple(type))
                if (HasError(elem))
                    return true;
        }
        return false;
    }

    bool ConstraintSolver::Unify(CTType a, CTType b)
    {
        a = Resolve(a);
        b = Resolve(b);

        if (a == b) return true;
        if (a.IsError() || b.IsError())
        {
            PoisonVars(a);
            PoisonVars(b);
            return true;
        }
        if (a.IsVar())
        {
            if (ContainsVar(a.id, b)) return false;
            m_Parents[a.id] = b; return true;
        }
        if (b.IsVar())
        {
            if (ContainsVar(b.id, a)) return false;
            m_Parents[b.id] = a; return true;
        }
        if (a.IsTuple() && b.IsTuple())
        {
            ZN_CORE_ASSERT(m_Types != nullptr, "TypeTable not set");
            const size_t count = m_Types->GetTuple(a).size();
            if (count != m_Types->GetTuple(b).size()) return false;
            for (size_t i = 0; i < count; ++i)
            {
                CTType ea = m_Types->GetTuple(a)[i];
                CTType eb = m_Types->GetTuple(b)[i];
                if (!Unify(ea, eb)) return false;
            }
            return true;
        }

        return false;
    }

    void ConstraintSolver::SolveImpl()
    {
        const uint32_t count = static_cast<uint32_t>(m_Constraints.size());
        m_Done.assign(count, false);
        m_Failed.clear();

        // resolve all eq constraint
        for (uint32_t i = 0; i < count; ++i)
        {
            Constraint& c = m_Constraints[i];
            if (c.kind != Constraint::Kind::Eq) continue;

            m_Done[i] = true;
            if (!Unify(c.lhs, c.rhs))
            {
                c.diag.expected = Resolve(c.lhs);
                c.diag.actual = Resolve(c.rhs);
                if (c.diag.diag == DiagType::PatternMismatch ||
                    (c.diag.expected.IsTuple() && HasUnresolvedPatternVar(c.diag.expected)))
                {
                    if (c.diag.expected.IsTuple() && c.diag.diag != DiagType::PatternMismatch)
                    {
                        c.diag.diag = DiagType::PatternMismatch;
                        c.diag.args = std::to_string(m_Types->GetTuple(c.diag.expected).size()) + "-element tuple pattern";
                    }
                    if (HasUnresolvedPatternVar(c.lhs)) PoisonVars(c.lhs);
                    if (HasUnresolvedPatternVar(c.rhs)) PoisonVars(c.rhs);
                }
                m_Failed.push_back(i);
            }
        }

        // fixed-point propagation and numeric literal fallback
        bool outer_progress = true;
        while (outer_progress)
        {
            bool changed = true; outer_progress = false;
            while (changed)
            {
                changed = false;
                for (uint32_t i = 0; i < count; ++i)
                {
                    if (m_Done[i]) continue;
                    Constraint& c = m_Constraints[i];

                    switch (c.kind)
                    {
                        case Constraint::Kind::UnaryOp: changed |= SolveUnaryOp(i);  break;
                        case Constraint::Kind::BinaryOp: changed |= SolveBinaryOp(i); break;
                        case Constraint::Kind::Cast: changed |= SolveCast(i);     break;
                        case Constraint::Kind::IntLit:
                        case Constraint::Kind::FloatLit: changed |= SolveLiteral(i);  break;
                        default:
                            m_Done[i] = true;
                            break;
                    }
                }
            }

            // Default one unresolved numeric literal per outer pass, then re-propagate
            // so linked constraints converge before defaulting remaining literals.
            for (uint32_t i = 0; i < count; ++i)
            {
                if (m_Done[i]) continue;
                Constraint& c = m_Constraints[i];
                if (c.kind != Constraint::Kind::IntLit && c.kind != Constraint::Kind::FloatLit) continue;

                CTType target = Resolve(c.lhs);
                if (target.IsVar())
                {
                    CTType def = (c.kind == Constraint::Kind::IntLit) ? CTType::I64() : CTType::F64();
                    Unify(target, def);
                    outer_progress = true;
                    break;
                }
            }
        }

        for (uint32_t i = 0; i < count; ++i)
        {
            if (m_Done[i]) continue;
            Constraint& c = m_Constraints[i];
            m_Done[i] = true;
            c.diag.diag = DiagType::CannotInferType;
            m_Failed.push_back(i);
        }

        for (uint32_t idx : m_Failed)
        {
            Diagnostic& d = m_Constraints[idx].diag;
            if (d.expected.IsVar() || d.expected.IsTuple()) d.expected = Resolve(d.expected);
            if (d.actual.IsVar() || d.actual.IsTuple())     d.actual = Resolve(d.actual);
        }
    }

    bool ConstraintSolver::SolveUnaryOp(uint32_t idx)
    {
        Constraint& c = m_Constraints[idx];
        CTType opnd = Resolve(c.lhs);
        if (HasError(opnd))
        {
            m_Done[idx] = true;
            Unify(c.result, CTType::Error());
            return false;
        }

        if (!HasUnresolvedVar(opnd))
        {
            m_Done[idx] = true;
            CTType res_type = Utils::CheckUnaryOp(c.op, opnd);
            if (!res_type)
            {
                c.diag.diag = (c.op == Operator::Not || c.op == Operator::Neg)
                    ? DiagType::OperandTypeMismatch
                    : DiagType::InvalidUnaryOp;
                c.diag.args = std::string(OperatorToString(c.op));
                c.diag.actual = opnd;
                Unify(c.result, CTType::Error());
                m_Failed.push_back(idx);
            }
            else if (!Unify(c.result, res_type))
            {
                CTType exp = Resolve(c.result);
                if (exp.IsTuple() && HasUnresolvedPatternVar(exp))
                {
                    c.diag.diag = DiagType::PatternMismatch;
                    c.diag.args = std::to_string(m_Types->GetTuple(exp).size()) + "-element tuple pattern";
                    c.diag.actual = res_type;
                    PoisonVars(exp);
                }
                else
                {
                    c.diag.expected = exp;
                    c.diag.actual = res_type;
                }
                m_Failed.push_back(idx);
            }
            return true;
        }

        if (c.op == Operator::Not)
        {
            // '!' requires bool operand and yields bool
            m_Done[idx] = true;
            Unify(opnd, CTType::Bool());
            if (!Unify(c.result, CTType::Bool()))
            {
                CTType exp = Resolve(c.result);
                if (exp.IsTuple() && HasUnresolvedPatternVar(exp))
                {
                    c.diag.diag = DiagType::PatternMismatch;
                    c.diag.args = std::to_string(m_Types->GetTuple(exp).size()) + "-element tuple pattern";
                    c.diag.actual = CTType::Bool();
                    PoisonVars(exp);
                }
                else
                {
                    c.diag.expected = exp;
                    c.diag.actual = CTType::Bool();
                }
                m_Failed.push_back(idx);
            }
            return true;
        }

        if (c.op == Operator::Neg)
        {
            CTType res = Resolve(c.result);
            if (!res.IsVar() && res != CTType::Error())
            {
                if (Unify(opnd, res))
                    return true;
            }
        }

        return false;
    }

    bool ConstraintSolver::SolveBinaryOp(uint32_t idx)
    {
        Constraint& c = m_Constraints[idx];
        CTType l = Resolve(c.lhs);
        CTType r = Resolve(c.rhs);
        if (HasError(l) || HasError(r))
        {
            m_Done[idx] = true;
            Unify(c.result, CTType::Error());
            return false;
        }

        bool unified_vars = (l != r);
        if (!Unify(l, r))
        {
            m_Done[idx] = true;
            c.diag.diag = DiagType::InvalidBinaryOp;
            c.diag.args = std::string(OperatorToString(c.op));
            c.diag.expected = l;
            c.diag.actual = r;
            Unify(c.result, CTType::Error());
            m_Failed.push_back(idx);
            return false;
        }

        l = Resolve(c.lhs);
        r = Resolve(c.rhs);
        if (!HasUnresolvedVar(l) && !HasUnresolvedVar(r))
        {
            m_Done[idx] = true;
            CTType res_type = Utils::CheckBinaryOp(c.op, l, r, m_Types);
            if (!res_type)
            {
                c.diag.diag = DiagType::OperandTypeMismatch;
                c.diag.args = std::string(OperatorToString(c.op));
                c.diag.expected = l;
                c.diag.actual = r;
                Unify(c.result, CTType::Error());
                m_Failed.push_back(idx);
            }
            else if (!Unify(c.result, res_type))
            {
                CTType exp = Resolve(c.result);
                if (exp.IsTuple() && HasUnresolvedPatternVar(exp))
                {
                    c.diag.diag = DiagType::PatternMismatch;
                    c.diag.args = std::to_string(m_Types->GetTuple(exp).size()) + "-element tuple pattern";
                    c.diag.actual = res_type;
                    PoisonVars(exp);
                }
                else
                {
                    c.diag.expected = exp;
                    c.diag.actual = res_type;
                }
                m_Failed.push_back(idx);
            }
            return true;
        }

        if (Utils::IsArithmeticOp(c.op))
        {
            CTType res = Resolve(c.result);
            if (!res.IsVar() && res != CTType::Error() && (l != res || r != res))
            {
                if (Unify(l, res) && Unify(r, res))
                    return true;
            }
        }

        return unified_vars;
    }

    bool ConstraintSolver::SolveCast(uint32_t idx)
    {
        Constraint& c = m_Constraints[idx];
        CTType src = Resolve(c.lhs);
        CTType dst = Resolve(c.rhs);
        if (HasError(src) || HasError(dst)) { m_Done[idx] = true; return false; }

        if (!HasUnresolvedVar(src) && !HasUnresolvedVar(dst))
        {
            m_Done[idx] = true;
            if (!Utils::ValidatePrimitiveCast(src, dst))
            {
                c.diag.diag = DiagType::CoerceFailure;
                c.diag.expected = dst;
                c.diag.actual = src;
                m_Failed.push_back(idx);
            }
            return true;
        }

        return false;
    }

    bool ConstraintSolver::SolveLiteral(uint32_t idx)
    {
        Constraint& c = m_Constraints[idx];
        CTType target = Resolve(c.lhs);
        if (target == CTType::Error()) { m_Done[idx] = true; return false; }

        if (!target.IsVar())
        {
            m_Done[idx] = true;
            bool is_ok = (c.kind == Constraint::Kind::IntLit)
                ? Utils::CheckIntRange(c.lit.int_lit.mag, c.lit.int_lit.is_neg, target)
                : Utils::CheckFloatRange(c.lit.f64, target);
            if (!is_ok)
            {
                CTType lit_type = (c.kind == Constraint::Kind::IntLit) ? CTType::I64() : CTType::F64();
                if (target.IsTuple() && HasUnresolvedPatternVar(target))
                {
                    c.diag.diag = DiagType::PatternMismatch;
                    c.diag.args = std::to_string(m_Types->GetTuple(target).size()) + "-element tuple pattern";
                    c.diag.actual = lit_type;
                    PoisonVars(target);
                }
                else
                {
                    bool is_expected_kind = (c.kind == Constraint::Kind::IntLit)
                        ? Utils::IsInteger(target)
                        : Utils::IsFloat(target);
                    if (is_expected_kind)
                        c.diag.diag = DiagType::LiteralOutOfRange;
                    c.diag.expected = target;
                    c.diag.actual = lit_type;
                }
                m_Failed.push_back(idx);
            }
            return true;
        }

        return false;
    }

    bool ConstraintSolver::ContainsVar(uint32_t id, CTType type) const
    {
        while (type.IsVar())
        {
            if (type.id == id) return true;
            ZN_CORE_ASSERT(type.id < m_Parents.size(), "Type variable id out of bounds");
            if (m_Parents[type.id] == type) return false;
            type = m_Parents[type.id];
        }

        if (type.IsTuple())
        {
            ZN_CORE_ASSERT(m_Types != nullptr, "TypeTable not set");
            for (CTType elem : m_Types->GetTuple(type))
                if (ContainsVar(id, elem))
                    return true;
        }

        return false;
    }

    void ConstraintSolver::PoisonVars(CTType type)
    {
        while (type.IsVar())
        {
            ZN_CORE_ASSERT(type.id < m_Parents.size(), "Type variable id out of bounds");
            if (m_Parents[type.id] == type)
            {
                m_Parents[type.id] = CTType::Error();
                return;
            }
            type = m_Parents[type.id];
        }

        if (type.IsTuple())
        {
            ZN_CORE_ASSERT(m_Types != nullptr, "TypeTable not set");
            const size_t count = m_Types->GetTuple(type).size();
            for (size_t i = 0; i < count; ++i)
                PoisonVars(m_Types->GetTuple(type)[i]);
        }
    }
}
