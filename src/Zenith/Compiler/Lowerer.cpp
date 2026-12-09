#include "Zenith/Compiler/Lowerer.h"
#include "Zenith/Core/Assert.h"

namespace Zenith {

    void Lowerer::Clear()
    {
        m_Lowerings.clear();
    }

    AstView Lowerer::Lower(AstView ast)
    {
        ZN_CORE_ASSERT(ast.node_types.size() == ast.nodes.size(), "AstView node_types size mismatch");
        m_Lowerings.assign(ast.nodes.size(), LoweringKind::None);

        for (uint32_t i = 1; i < ast.nodes.size(); ++i)
        {
            if (ast.node_types[i].IsError()) continue;

            const Node& n = ast.nodes[i];
            switch (n.type)
            {
                case NodeType::BinaryExpr:
                {
                    const auto& bin = n.data.binary;
                    if (bin.op == Operator::And || bin.op == Operator::Or)
                    {
                        m_Lowerings[i] = LoweringKind::ShortCircuit;
                    }
                    else if (bin.op == Operator::Eq || bin.op == Operator::Ne)
                    {
                        ZN_CORE_ASSERT(bin.lhs < ast.node_types.size(), "Invalid binary lhs node");
                        CTType lhs_ct = ast.node_types[bin.lhs];
                        m_Lowerings[i] = (lhs_ct == CTType::Unit() || lhs_ct.IsTuple())
                            ? LoweringKind::StructuralEq
                            : LoweringKind::Intrinsic;
                    }
                    else
                    {
                        m_Lowerings[i] = LoweringKind::Intrinsic;
                    }
                    break;
                }
                case NodeType::UnaryExpr:
                case NodeType::CastExpr:
                    m_Lowerings[i] = LoweringKind::Intrinsic;
                    break;
                case NodeType::AssignStmt:
                    if (n.data.assign.is_compound)
                        m_Lowerings[i] = LoweringKind::Intrinsic;
                    break;
                default:
                    break;
            }
        }

        ast.lowerings = m_Lowerings;
        return ast;
    }

}
