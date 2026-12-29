#pragma once

#include "Zenith/Core/Base.h"
#include "Zenith/Compiler/Ast.h"
#include "Zenith/Compiler/CTType.h"
#include "Zenith/Compiler/Diagnostic.h"
#include "Zenith/Compiler/SignatureTable.h"
#include "Zenith/Compiler/TypeTable.h"
#include "Zenith/Compiler/Constraint.h"

#include <cstdint>
#include <optional>
#include <span>
#include <string_view>
#include <vector>


namespace Zenith {

    struct Symbol
    {
        std::string_view name;
        uint32_t depth;
        CTType type;
        bool is_mut;
    };

    struct FuncContext
    {
        CTType ret_type = CTType::Unit();
        bool reachable = true;
    };

    struct ControlTarget
    {
        std::string_view label;
        uint32_t node = ERROR_NODE;
        CTType expected;
        bool is_loop = false;
        bool has_break = false;
        bool has_reachable_break = false;
    };

    class TypeChecker
    {
    public:
        TypeChecker() = default;

        void Clear();
        AstView Validate(AstView ast);

        bool HasErrors() const { return m_Errors.HasErrors(); }
        std::span<const Diagnostic> Diagnostics() const { return m_Errors.View(); }

    private:
        AstView m_Ast{};
        SignatureTable m_Table;
        TypeTable m_Types;
        ConstraintSolver m_Solver;
        uint32_t m_CurrentDepth = 0;
        uint32_t m_NextProtoId = 0;
        uint16_t m_MainProtoId = INVALID_PROTO;
        FuncContext m_CurrentFunc;

        ErrorStack m_Errors;
        std::vector<Symbol> m_Symbols;
        std::vector<ControlTarget> m_Targets;
        std::vector<CTType> m_Scratch;
        std::vector<CTType> m_NodeTypes;
        std::vector<uint32_t> m_JumpTargets;
        std::vector<uint32_t> m_PendingNodes;

        // checker
        CTType CheckBlock(uint32_t node, CTType expected, std::string_view label = "", bool push_target = false);
        CTType CheckIf(uint32_t node, CTType expected, std::string_view label = "",
                       bool inherited_label = false, bool* out_produced_value = nullptr);
        CTType CheckFor(uint32_t node, CTType expected, std::string_view label = "");
        bool CheckPattern(uint32_t pattern_node, CTType type, bool allow_mut);
        void CheckStmt(uint32_t node);
        void CheckLoopJmp(uint32_t node, bool is_break);

        // scope management
        void PushScope();
        void PopScope();
        bool AddSymbol(const Symbol& sb);
        std::optional<Symbol> FindSymbols(std::string_view name);

        // control flow management
        void PushTarget(const ControlTarget& target);
        ControlTarget PopTarget();
        ControlTarget* FindLabel(uint32_t label);
        ControlTarget* FindInnermostLoop();

        // collect phase
        void CollectSignature();
        uint32_t CollectParams(std::vector<CTType>& buffer, uint32_t params_list_node);
        CTType CollectRet(uint32_t ret_type_node);

        // helpers
        CTType SetNodeType(uint32_t node, CTType type);
        CTType ResolveTypeNode(uint32_t type_node);
        CTType ValidateIntLiteral(uint32_t node, uint64_t mag, bool is_neg, CTType expected, DiagType diag);
        CTType ValidateExpr(uint32_t node, CTType expected, DiagType diag = DiagType::TypeMismatch);

        std::string_view GetName(uint32_t node) const;
        uint32_t ListCount(uint32_t list_node) const;
        uint32_t ListItem(uint32_t list_node, uint32_t i) const;

        void AddError(uint32_t node, Error err);
    };
}
