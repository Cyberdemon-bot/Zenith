#include "Zenith/Tools/Dumper.h"
#include "Zenith/Compiler/Utils.h"

#include <format>
#include <string>
#include <string_view>

namespace Zenith {
namespace {

    std::string_view NodeTypeName(NodeType type)
    {
        switch (type)
        {
            case NodeType::Integer:         return "Integer";
            case NodeType::Decimal:         return "Decimal";
            case NodeType::String:          return "String";
            case NodeType::Bool:            return "Bool";
            case NodeType::Null:            return "Null";
            case NodeType::Tuple:           return "Tuple";
            case NodeType::Identifier:      return "Identifier";
            case NodeType::IdentPattern:    return "IdentPattern";
            case NodeType::TuplePattern:    return "TuplePattern";
            case NodeType::Wildcard:        return "Wildcard";
            case NodeType::Label:           return "Label";
            case NodeType::UnaryExpr:       return "UnaryExpr";
            case NodeType::BinaryExpr:      return "BinaryExpr";
            case NodeType::CastExpr:        return "CastExpr";
            case NodeType::DerefExpr:       return "DerefExpr";
            case NodeType::ParenExpr:       return "ParenExpr";
            case NodeType::CallExpr:        return "CallExpr";
            case NodeType::ArgList:         return "ArgList";
            case NodeType::IndexExpr:       return "IndexExpr";
            case NodeType::FieldAccess:     return "FieldAccess";
            case NodeType::BorrowExpr:      return "BorrowExpr";
            case NodeType::NewExpr:         return "NewExpr";
            case NodeType::StructInit:      return "StructInit";
            case NodeType::FieldInit:       return "FieldInit";
            case NodeType::FieldInitList:   return "FieldInitList";
            case NodeType::WhereExpr:       return "WhereExpr";
            case NodeType::BindingList:     return "BindingList";
            case NodeType::Binding:         return "Binding";
            case NodeType::LabeledExpr:     return "LabeledExpr";
            case NodeType::BlockExpr:       return "BlockExpr";
            case NodeType::IfExpr:          return "IfExpr";
            case NodeType::ForExpr:         return "ForExpr";
            case NodeType::ForInExpr:       return "ForInExpr";
            case NodeType::MatchExpr:       return "MatchExpr";
            case NodeType::MatchArm:        return "MatchArm";
            case NodeType::ExprStmt:        return "ExprStmt";
            case NodeType::LetStmt:         return "LetStmt";
            case NodeType::ReturnStmt:      return "ReturnStmt";
            case NodeType::BreakStmt:       return "BreakStmt";
            case NodeType::ContinueStmt:    return "ContinueStmt";
            case NodeType::AssignStmt:      return "AssignStmt";
            case NodeType::NamedType:       return "NamedType";
            case NodeType::DynType:         return "DynType";
            case NodeType::RefType:         return "RefType";
            case NodeType::TupleType:       return "TupleType";
            case NodeType::TypeArgList:     return "TypeArgList";
            case NodeType::FuncDecl:        return "FuncDecl";
            case NodeType::FuncSign:        return "FuncSign";
            case NodeType::Param:           return "Param";
            case NodeType::StructDecl:      return "StructDecl";
            case NodeType::FieldDecl:       return "FieldDecl";
            case NodeType::ClassDecl:       return "ClassDecl";
            case NodeType::Program:         return "Program";
            default:                        return "Unknown";
        }
    }

    void AppendNode(std::string& out, AstView ast, bool include_types, uint32_t idx)
    {
        if (idx == ERROR_NODE || idx >= ast.nodes.size())
        {
            out += "(Error)";
            return;
        }

        const auto& node = ast.nodes[idx];
        const auto& tok  = ast.tokens[node.start_token];

        out.push_back('(');
        out += NodeTypeName(node.type);

        switch (node.type)
        {
            case NodeType::Integer:    out.push_back(' '); out += std::to_string(node.data.u64); break;
            case NodeType::Decimal:    out.push_back(' '); out += std::format("{}", node.data.f64); break;
            case NodeType::String:     out += " \""; out += tok.literal; out.push_back('"'); break;
            case NodeType::Bool:       out += (node.data.u64 ? " true" : " false"); break;
            case NodeType::Identifier: out += " \""; out += tok.literal; out.push_back('"'); break;
            case NodeType::Label:      out += " \""; out += tok.literal; out.push_back('"'); break;
            case NodeType::NamedType:  out += " \""; out += ast.tokens[node.data.named_type.ident].literal; out.push_back('"'); break;
            default: break;
        }

        switch (node.type)
        {
            case NodeType::UnaryExpr:    out += " :op \""; out += OperatorToString(node.data.unary.op); out.push_back('"'); break;
            case NodeType::BinaryExpr:   out += " :op \""; out += OperatorToString(node.data.binary.op); out.push_back('"'); break;
            case NodeType::AssignStmt:   if (node.data.assign.is_compound) { out += " :op \""; out += OperatorToString(node.data.assign.op); out += "=\""; } break;
            case NodeType::BorrowExpr:   out += (node.data.borrow.is_mut ? " :mut true" : " :mut false"); break;
            case NodeType::Param:        if (node.data.param.is_mut) out += " :mut true"; break;
            case NodeType::FieldDecl:    if (node.data.field_decl.is_pub) out += " :pub true"; break;
            case NodeType::IdentPattern: out += (node.data.ident_pattern.is_mut ? " :mut true" : " :mut false"); break;
            case NodeType::FuncDecl:     if (node.data.func_decl.is_pub) out += " :pub true"; break;
            case NodeType::StructDecl:   if (node.data.struct_decl.is_pub) out += " :pub true"; break;
            case NodeType::NewExpr:      out += (node.data.new_expr.is_mut ? " :mut true" : " :mut false"); break;
            case NodeType::RefType:      out += (node.data.ref_type.is_mut ? " :mut true" : " :mut false"); break;
            default: break;
        }

        if (include_types && idx < ast.node_types.size() && ast.node_types[idx] != CTType::Unknown())
        {
            out += " :type ";
            Utils::AppendType(out, ast.node_types[idx], ast.types);
        }

        auto child = [&](uint32_t child_idx)
        {
            if (child_idx != ERROR_NODE)
            {
                out.push_back(' ');
                AppendNode(out, ast, include_types, child_idx);
            }
        };

        auto list = [&](uint32_t start, uint32_t count)
        {
            for (uint32_t i = 0; i < count; ++i)
            {
                out.push_back(' ');
                AppendNode(out, ast, include_types, ast.extra[start + i]);
            }
        };

        switch (node.type)
        {
            case NodeType::UnaryExpr:     child(node.data.unary.operand); break;
            case NodeType::BinaryExpr:    child(node.data.binary.lhs); child(node.data.binary.rhs); break;
            case NodeType::AssignStmt:    child(node.data.assign.target); child(node.data.assign.value); break;
            case NodeType::CastExpr:      child(node.data.cast.expr); child(node.data.cast.type); break;
            case NodeType::FieldAccess:
            case NodeType::IndexExpr:     child(node.data.access.target); child(node.data.access.member); break;
            case NodeType::BorrowExpr:    child(node.data.borrow.operand); break;
            case NodeType::DerefExpr:
            case NodeType::ParenExpr:
            case NodeType::DynType:
            case NodeType::ExprStmt:
            case NodeType::ReturnStmt:    child(node.data.child); break;
            case NodeType::CallExpr:      child(node.data.call.callee); child(node.data.call.args); break;
            case NodeType::IfExpr:        child(node.data.if_expr.cond); child(node.data.if_expr.then_branch); child(node.data.if_expr.else_branch); break;
            case NodeType::ForExpr:       child(node.data.for_expr.cond); child(node.data.for_expr.body); break;
            case NodeType::ForInExpr:     child(node.data.for_in.var); child(node.data.for_in.iterable); child(node.data.for_in.body); break;
            case NodeType::LetStmt:       child(node.data.let.pattern); child(node.data.let.type); child(node.data.let.value); break;
            case NodeType::Param:         child(node.data.param.name); child(node.data.param.type); break;
            case NodeType::FieldDecl:     child(node.data.field_decl.name); child(node.data.field_decl.type); break;
            case NodeType::IdentPattern:  child(node.data.ident_pattern.ident); break;
            case NodeType::FuncDecl:      child(node.data.func_decl.sign); child(node.data.func_decl.body); break;
            case NodeType::FuncSign:      child(node.data.func_sign.name); child(node.data.func_sign.params); child(node.data.func_sign.ret_type); break;
            case NodeType::StructDecl:    child(node.data.struct_decl.name); child(node.data.struct_decl.fields); break;
            case NodeType::NewExpr:       child(node.data.new_expr.type); child(node.data.new_expr.args); break;
            case NodeType::StructInit:    child(node.data.struct_init.name); child(node.data.struct_init.fields); break;
            case NodeType::FieldInit:     child(node.data.field_init.name); child(node.data.field_init.value); break;
            case NodeType::WhereExpr:     child(node.data.where_expr.expr); child(node.data.where_expr.bindings); break;
            case NodeType::Binding:       child(node.data.binding.pattern); child(node.data.binding.type); child(node.data.binding.value); break;
            case NodeType::BreakStmt:     child(node.data.break_stmt.label); child(node.data.break_stmt.value); break;
            case NodeType::ContinueStmt:  child(node.data.continue_stmt.label); break;
            case NodeType::LabeledExpr:   child(node.data.labeled.label); child(node.data.labeled.body); break;
            case NodeType::MatchArm:      child(node.data.match_arm.pattern); child(node.data.match_arm.guard); child(node.data.match_arm.body); break;
            case NodeType::NamedType:     child(node.data.named_type.args); break;
            case NodeType::RefType:       child(node.data.ref_type.inner); break;
            case NodeType::Program:
            case NodeType::BlockExpr:
            case NodeType::ArgList:
            case NodeType::FieldInitList:
            case NodeType::BindingList:
            case NodeType::Tuple:
            case NodeType::TupleType:
            case NodeType::TuplePattern:
            case NodeType::TypeArgList:   list(node.data.list.start, node.data.list.count); break;
            default: break;
        }

        out.push_back(')');
    }

} // namespace

std::string Dumper::DumpAst(AstView ast, bool include_types)
{
    if (ast.root == ERROR_NODE || ast.root >= ast.nodes.size() || ast.nodes[ast.root].type != NodeType::Program)
        return "(Error)";

    std::string out;
    out.reserve(ast.nodes.size() * 24);
    AppendNode(out, ast, include_types, ast.root);
    return out;
}

} // namespace Zenith
