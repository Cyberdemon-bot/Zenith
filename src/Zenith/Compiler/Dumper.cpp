#include "Zenith/Compiler/Dumper.h"
#include "Zenith/Compiler/Diagnostic.h"
#include "Zenith/Compiler/Utils.h"

#include <algorithm>
#include <format>
#include <iomanip>
#include <sstream>
#include <string>
#include <string_view>

namespace Zenith {

    namespace {

        std::string_view LabelName(std::string_view lit)
        {
            if (!lit.empty() && lit.front() == '\'') lit.remove_prefix(1);
            if (!lit.empty() && lit.back() == ':')    lit.remove_suffix(1);
            return lit;
        }

        std::string FmtF64(double v) { return std::format("{}", v); }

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

        void AppendSourceSnippet(
            std::ostringstream& out,
            AstView ast,
            uint32_t token_idx,
            uint32_t node_idx,
            bool use_node_span)
        {
            if (ast.tokens.empty()) return;

            uint32_t target_tok_idx = token_idx;
            if (target_tok_idx >= ast.tokens.size())
                target_tok_idx = static_cast<uint32_t>(ast.tokens.size()) - 1;

            const Token& tok = ast.tokens[target_tok_idx];
            out << std::format("  --> Line {}:{}\n", tok.line, tok.column);
            if (tok.literal.empty())
            {
                out << "\n";
                return;
            }

            size_t highlight_len = std::max<size_t>(1, tok.literal.size());
            if (use_node_span && node_idx != ERROR_NODE && node_idx < ast.nodes.size())
            {
                const auto& node = ast.nodes[node_idx];
                if (node.start_token < ast.tokens.size() && node.end_token < ast.tokens.size())
                {
                    const char* start_ptr = ast.tokens[node.start_token].literal.data();
                    const char* end_ptr   = ast.tokens[node.end_token].literal.data()
                                          + ast.tokens[node.end_token].literal.size();
                    if (end_ptr >= start_ptr)
                        highlight_len = std::max<size_t>(1, static_cast<size_t>(end_ptr - start_ptr));
                }
            }

            const char* src_begin = ast.source.data();
            const char* src_end   = src_begin + ast.source.size();
            const char* tok_begin = tok.literal.data();

            const char* line_start = tok_begin;
            while (line_start > src_begin && line_start[-1] != '\n' && line_start[-1] != '\r')
                --line_start;

            const char* line_end = tok_begin;
            while (line_end < src_end && *line_end != '\n' && *line_end != '\r')
                ++line_end;

            std::string_view line_snippet(line_start, static_cast<size_t>(line_end - line_start));
            size_t indent_cols     = static_cast<size_t>(tok_begin - line_start);
            size_t max_line_remain = static_cast<size_t>(line_end - tok_begin);
            highlight_len = std::max<size_t>(1, std::min(highlight_len, max_line_remain));

            out << "   |\n";
            out << std::format("{:>3} | {}\n", tok.line, line_snippet);
            out << std::format("   | {}{}\n",
                std::string(indent_cols, ' '),
                std::string(highlight_len, '^'));
        }

        uint32_t FindProgramRoot(AstView ast, uint32_t root_idx)
        {
            if (root_idx != ERROR_NODE && root_idx < ast.nodes.size() && ast.nodes[root_idx].type == NodeType::Program)
                return root_idx;

            for (int32_t i = static_cast<int32_t>(ast.nodes.size()) - 1; i >= 1; --i)
            {
                if (ast.nodes[i].type == NodeType::Program)
                    return static_cast<uint32_t>(i);
            }
            return ERROR_NODE;
        }

        void DumpTreeNode(
            std::ostringstream& out,
            AstView ast,
            std::span<const CTType> node_types,
            const TypeTable* types,
            uint32_t idx,
            int depth);

        void DumpTreeList(
            std::ostringstream& out,
            AstView ast,
            std::span<const CTType> node_types,
            const TypeTable* types,
            uint32_t start,
            uint32_t count,
            int depth)
        {
            for (uint32_t i = 0; i < count; ++i)
                DumpTreeNode(out, ast, node_types, types, ast.extra[start + i], depth);
        }

        void DumpTreeNode(
            std::ostringstream& out,
            AstView ast,
            std::span<const CTType> node_types,
            const TypeTable* types,
            uint32_t idx,
            int depth)
        {
            std::string pad(depth * 2, ' ');

            if (idx == ERROR_NODE || idx >= ast.nodes.size())
            {
                out << pad << "(Error)\n";
                return;
            }

            const auto& node = ast.nodes[idx];
            const auto& tok  = ast.tokens[node.start_token];

            out << pad << "(" << NodeTypeName(node.type);
            switch (node.type)
            {
                case NodeType::Integer:    out << " " << node.data.i64; break;
                case NodeType::Decimal:    out << " " << FmtF64(node.data.f64); break;
                case NodeType::String:     out << " \"" << tok.literal << "\""; break;
                case NodeType::Bool:       out << " " << (node.data.i64 ? "true" : "false"); break;
                case NodeType::Identifier: out << " \"" << tok.literal << "\""; break;
                case NodeType::Label:      out << " \"" << LabelName(tok.literal) << "\""; break;
                default: break;
            }

            bool has_children = false;
            auto print_child = [&](uint32_t child_idx)
            {
                if (child_idx != ERROR_NODE)
                {
                    if (!has_children) { out << "\n"; has_children = true; }
                    DumpTreeNode(out, ast, node_types, types, child_idx, depth + 1);
                }
            };

            auto print_list = [&](uint32_t start, uint32_t count)
            {
                if (count > 0)
                {
                    if (!has_children) { out << "\n"; has_children = true; }
                    DumpTreeList(out, ast, node_types, types, start, count, depth + 1);
                }
            };

            auto append_type_attr = [&]()
            {
                if (!node_types.empty() && idx < node_types.size() && node_types[idx] != CTType::Unknown())
                    out << " :type " << Utils::FormatType(node_types[idx], types);
            };

            switch (node.type)
            {
                case NodeType::UnaryExpr:
                    out << " :op \"" << OperatorToString(node.data.unary.op) << "\"";
                    append_type_attr();
                    print_child(node.data.unary.operand);
                    break;
                case NodeType::BinaryExpr:
                    out << " :op \"" << OperatorToString(node.data.binary.op) << "\"";
                    append_type_attr();
                    print_child(node.data.binary.lhs);
                    print_child(node.data.binary.rhs);
                    break;
                case NodeType::AssignStmt:
                    if (node.data.assign.is_compound)
                        out << " :op \"" << OperatorToString(node.data.assign.op) << "=\"";
                    append_type_attr();
                    print_child(node.data.assign.target);
                    print_child(node.data.assign.value);
                    break;
                case NodeType::CastExpr:
                    append_type_attr();
                    print_child(node.data.cast.expr);
                    print_child(node.data.cast.type);
                    break;
                case NodeType::FieldAccess:
                case NodeType::IndexExpr:
                    append_type_attr();
                    print_child(node.data.access.target);
                    print_child(node.data.access.member);
                    break;
                case NodeType::BorrowExpr:
                    out << " :mut " << (node.data.borrow.is_mut ? "true" : "false");
                    append_type_attr();
                    print_child(node.data.borrow.operand);
                    break;
                case NodeType::DerefExpr:
                case NodeType::ParenExpr:
                case NodeType::DynType:
                case NodeType::ExprStmt:
                case NodeType::ReturnStmt:
                    append_type_attr();
                    print_child(node.data.child);
                    break;
                case NodeType::CallExpr:
                    append_type_attr();
                    print_child(node.data.call.callee);
                    print_child(node.data.call.args);
                    break;
                case NodeType::IfExpr:
                    append_type_attr();
                    print_child(node.data.if_expr.cond);
                    print_child(node.data.if_expr.then_branch);
                    print_child(node.data.if_expr.else_branch);
                    break;
                case NodeType::ForExpr:
                    append_type_attr();
                    print_child(node.data.for_expr.cond);
                    print_child(node.data.for_expr.body);
                    break;
                case NodeType::ForInExpr:
                    append_type_attr();
                    print_child(node.data.for_in.var);
                    print_child(node.data.for_in.iterable);
                    print_child(node.data.for_in.body);
                    break;
                case NodeType::LetStmt:
                    append_type_attr();
                    print_child(node.data.let.pattern);
                    print_child(node.data.let.type);
                    print_child(node.data.let.value);
                    break;
                case NodeType::Param:
                    if (node.data.param.is_mut) out << " :mut true";
                    append_type_attr();
                    print_child(node.data.param.name);
                    print_child(node.data.param.type);
                    break;
                case NodeType::FieldDecl:
                    if (node.data.field_decl.is_pub) out << " :pub true";
                    append_type_attr();
                    print_child(node.data.field_decl.name);
                    print_child(node.data.field_decl.type);
                    break;
                case NodeType::IdentPattern:
                    out << " :mut " << (node.data.ident_pattern.is_mut ? "true" : "false");
                    append_type_attr();
                    print_child(node.data.ident_pattern.ident);
                    break;
                case NodeType::FuncDecl:
                    if (node.data.func_decl.is_pub) out << " :pub true";
                    append_type_attr();
                    print_child(node.data.func_decl.sign);
                    print_child(node.data.func_decl.body);
                    break;
                case NodeType::FuncSign:
                    append_type_attr();
                    print_child(node.data.func_sign.name);
                    print_child(node.data.func_sign.params);
                    print_child(node.data.func_sign.ret_type);
                    break;
                case NodeType::StructDecl:
                    if (node.data.struct_decl.is_pub) out << " :pub true";
                    append_type_attr();
                    print_child(node.data.struct_decl.name);
                    print_child(node.data.struct_decl.fields);
                    break;
                case NodeType::NewExpr:
                    out << " :mut " << (node.data.new_expr.is_mut ? "true" : "false");
                    append_type_attr();
                    print_child(node.data.new_expr.type);
                    print_child(node.data.new_expr.args);
                    break;
                case NodeType::StructInit:
                    append_type_attr();
                    print_child(node.data.struct_init.name);
                    print_child(node.data.struct_init.fields);
                    break;
                case NodeType::FieldInit:
                    append_type_attr();
                    print_child(node.data.field_init.name);
                    print_child(node.data.field_init.value);
                    break;
                case NodeType::WhereExpr:
                    append_type_attr();
                    print_child(node.data.where_expr.expr);
                    print_child(node.data.where_expr.bindings);
                    break;
                case NodeType::Binding:
                    append_type_attr();
                    print_child(node.data.binding.pattern);
                    print_child(node.data.binding.type);
                    print_child(node.data.binding.value);
                    break;
                case NodeType::BreakStmt:
                    append_type_attr();
                    if (node.data.break_stmt.label != ERROR_NODE || node.data.break_stmt.value != ERROR_NODE)
                    {
                        print_child(node.data.break_stmt.label);
                        print_child(node.data.break_stmt.value);
                    }
                    break;
                case NodeType::ContinueStmt:
                    append_type_attr();
                    if (node.data.continue_stmt.label != ERROR_NODE)
                        print_child(node.data.continue_stmt.label);
                    break;
                case NodeType::LabeledExpr:
                    append_type_attr();
                    print_child(node.data.labeled.label);
                    print_child(node.data.labeled.body);
                    break;
                case NodeType::MatchArm:
                    append_type_attr();
                    print_child(node.data.match_arm.pattern);
                    print_child(node.data.match_arm.guard);
                    print_child(node.data.match_arm.body);
                    break;
                case NodeType::Program:
                case NodeType::BlockExpr:
                case NodeType::ArgList:
                case NodeType::FieldInitList:
                case NodeType::BindingList:
                case NodeType::Tuple:
                case NodeType::TupleType:
                case NodeType::TuplePattern:
                case NodeType::TypeArgList:
                    append_type_attr();
                    print_list(node.data.list.start, node.data.list.count);
                    break;
                case NodeType::NamedType:
                    out << " \"" << ast.tokens[node.data.named_type.ident].literal << "\"";
                    append_type_attr();
                    print_child(node.data.named_type.args);
                    break;
                case NodeType::RefType:
                    out << " :mut " << (node.data.ref_type.is_mut ? "true" : "false");
                    append_type_attr();
                    print_child(node.data.ref_type.inner);
                    break;
                default:
                    append_type_attr();
                    break;
            }

            if (has_children) out << pad;
            out << ")\n";
        }

    }

    std::string Dumper::DumpDiagnostics(AstView ast, std::span<const Diagnostic> diagnostics, std::string_view phase, const TypeTable* types)
    {
        if (diagnostics.empty())
            return std::format("[{}] No errors found.\n", phase);

        std::ostringstream out;
        out << std::format("=== [{}] Found {} Diagnostic(s) ===\n", phase, diagnostics.size());

        for (size_t i = 0; i < diagnostics.size(); ++i)
        {
            const auto& diag = diagnostics[i];
            const DiagDef& def = GetDiagDef(diag.diag);
            out << std::format("[Error #{} E{:04}] {}\n", i + 1, def.code, FormatDiagnostic(diag, types));
            AppendSourceSnippet(out, ast, diag.token, diag.node, diag.use_node_span);
        }
        return out.str();
    }

    std::string Dumper::DumpTreeAst(AstView ast, uint32_t root_idx)
    {
        std::ostringstream out;
        uint32_t resolved_root = FindProgramRoot(ast, root_idx);
        if (resolved_root == ERROR_NODE)
            return "(Error: No Program node found)\n";

        DumpTreeNode(out, ast, {}, nullptr, resolved_root, 0);
        return out.str();
    }

    std::string Dumper::DumpTypedAst(AstView ast, std::span<const CTType> node_types, const TypeTable* types, uint32_t root_idx)
    {
        std::ostringstream out;
        uint32_t resolved_root = FindProgramRoot(ast, root_idx);
        if (resolved_root == ERROR_NODE)
            return "(Error: No Program node found)\n";

        DumpTreeNode(out, ast, node_types, types, resolved_root, 0);
        return out.str();
    }

    std::string Dumper::DumpTypes(AstView ast, std::span<const CTType> node_types, const TypeTable* types)
    {
        if (node_types.size() <= 1)
            return "[TypeChecker] No node types recorded.\n";

        std::ostringstream out;
        out << "\n================ NODE TYPES DUMP ("
            << (node_types.size() - 1) << " nodes) ================\n";
        out << std::left
            << std::setw(10) << "NODE"
            << std::setw(26) << "TOKEN"
            << std::setw(22) << "AST_TYPE"
            << "CT_TYPE\n";
        out << std::string(72, '-') << "\n";

        for (size_t i = 1; i < node_types.size(); ++i)
        {
            const auto& node = ast.nodes[i];
            std::string_view tok_lit = (node.start_token < ast.tokens.size())
                ? ast.tokens[node.start_token].literal
                : std::string_view{};

            std::string node_str = std::format("Node[{:02}]", i);
            std::string tok_str  = std::format("Tok[{:02}]: '{}'", node.start_token, tok_lit);
            std::string ast_str  = "[" + std::string(NodeTypeName(node.type)) + "]";
            std::string ct_str = (node_types[i] == CTType::Unknown())
                ? std::string("<none>")
                : Utils::FormatType(node_types[i], types);

            out << std::left
                << std::setw(10) << node_str
                << std::setw(26) << tok_str << (tok_str.size() >= 26 ? " " : "")
                << std::setw(22) << ast_str
                << ct_str << "\n";
        }
        out << std::string(72, '=') << "\n";
        return out.str();
    }

}
