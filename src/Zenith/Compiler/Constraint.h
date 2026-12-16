#pragma once

#include <concepts>
#include <cstdint>
#include <utility>
#include <vector>

#include "Zenith/Compiler/CTType.h"
#include "Zenith/Compiler/Diagnostic.h"
#include "Zenith/Compiler/Node.h"

namespace Zenith {

    class TypeTable;
    
    struct Constraint
    {
        enum class Kind : uint8_t
        {
            Eq,
            IntLit,
            FloatLit,
            UnaryOp,
            BinaryOp,
            Cast
        };

        Kind kind;
        CTType lhs = CTType::Error();
        CTType rhs = CTType::Error();
        CTType result = CTType::Error();
        Operator op = Operator::Add;
        union
        {
            struct { uint64_t mag; bool is_neg; } int_lit;
            double f64;
        } lit { .int_lit = { 0, false } };
        Diagnostic diag;
    };

    class ConstraintSolver
    {
    public:
        ConstraintSolver() = default;

        void Reset(TypeTable* types);
        void Emit(Constraint c);

        CTType Fresh(bool is_pattern = false);
        CTType Resolve(CTType t);
        bool HasUnresolvedVar(CTType type) const;
        bool HasUnresolvedPatternVar(CTType type) const;
        bool HasError(CTType type) const;
        bool Unify(CTType a, CTType b);

        template<std::invocable<Diagnostic&&> Fn>
        void Solve(Fn&& on_error)
        {
            SolveImpl();
            for (uint32_t idx : m_Failed)
                on_error(std::move(m_Constraints[idx].diag));
        }

    private:
        void SolveImpl();
        bool SolveUnaryOp(uint32_t idx);
        bool SolveBinaryOp(uint32_t idx);
        bool SolveCast(uint32_t idx);
        bool SolveLiteral(uint32_t idx);
        bool ContainsVar(uint32_t id, CTType type) const;
        void PoisonVars(CTType type);

        uint32_t m_NextVar = 0;
        TypeTable* m_Types = nullptr;
        std::vector<Constraint> m_Constraints;
        std::vector<CTType> m_Resolved;
        std::vector<CTType> m_Parents;
        std::vector<bool> m_IsPatternVar;
        std::vector<bool> m_Done;
        std::vector<uint32_t> m_Failed;
    };
}
