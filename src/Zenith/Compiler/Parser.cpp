#include <charconv>
#include "Zenith/Core/Base.h"
#include "Zenith/Compiler/Parser.h"

namespace Zenith {

    namespace {
        constexpr Operator TokenToBinaryOp(TokenType type) noexcept
        {
            switch (type)
            {
                case TokenType::PLUS:     return Operator::Add;
                case TokenType::MINUS:    return Operator::Sub;
                case TokenType::ASTERISK: return Operator::Mul;
                case TokenType::SLASH:    return Operator::Div;
                case TokenType::MODULUS:  return Operator::Mod;
                case TokenType::EE:       return Operator::Eq;
                case TokenType::NE:       return Operator::Ne;
                case TokenType::LT:       return Operator::Lt;
                case TokenType::LTE:      return Operator::Lte;
                case TokenType::GT:       return Operator::Gt;
                case TokenType::GTE:      return Operator::Gte;
                case TokenType::AND:      return Operator::And;
                case TokenType::OR:       return Operator::Or;
                default:                  return Operator::Add;
            }
        }

        constexpr bool TokenToCompoundOp(TokenType type, Operator& out) noexcept
        {
            switch (type)
            {
                case TokenType::PLUS_EQ:     out = Operator::Add; return true;
                case TokenType::MINUS_EQ:    out = Operator::Sub; return true;
                case TokenType::ASTERISK_EQ: out = Operator::Mul; return true;
                case TokenType::SLASH_EQ:    out = Operator::Div; return true;
                case TokenType::MODULUS_EQ:  out = Operator::Mod; return true;
                default:                     return false;
            }
        }
    }

    Parser::Parser()
    {
        m_Tokens.reserve(256);
        m_Nodes.reserve(256);
        m_Extra.reserve(128);
        m_Scratch.reserve(64);
    }

    void Parser::Clear()
    {
        m_Source = {};
        m_Cursor = 0;
        m_Depth = 0;
        m_NoStructLit = false;
        m_Nodes.clear();
        m_Tokens.clear();
        m_Extra.clear();
        m_Scratch.clear();
        m_Errors.Clear();
        m_Lexer.Reset({});
    }

    AstView Parser::ParseProgram(std::string_view source)
    {
        Clear();
        m_Source = source;
        m_Lexer.Reset(source);
        m_Nodes.push_back({});
        Token token;
        do
        {
            token = m_Lexer.NextToken();
            m_Tokens.push_back(token);
        } while (token.type != TokenType::END_OF_FILE);
        m_Errors.SetOverflowToken(m_Tokens.empty() ? 0 : static_cast<uint32_t>(m_Tokens.size() - 1));

        size_t marker = GetScratchMarker();
        uint32_t start = CurrToken(), end;

        while (!CurrTokenIs(TokenType::END_OF_FILE))
        {
            if (CurrTokenIs(TokenType::RBRACE))
            {
                AddError("Unexpected '}' at top level", ERROR_NODE, ErrorScope::Token, DiagType::UnexpectedToken);
                NextToken();
                continue;
            }

            uint32_t stmt = ParseStatement();
            if (stmt == ERROR_NODE) Synchronize();
            else PushScratch(stmt);
        }

        end = CurrToken();
        auto list = CommitList(marker);
        auto root = PushNode(NodeType::Program, start, end, { .list = { .start = list.start, .count = list.count } });
        return AstView
        {
            .source = m_Source,
            .nodes = m_Nodes,
            .tokens = m_Tokens,
            .extra = m_Extra,
            .root = root
        };
    }

    // expression parsing
    uint32_t Parser::ParseExpr(PrecedenceType precedence)
    {
        DepthGuard guard(m_Depth);
        if (m_Depth > MAX_DEPTH) return AddError({}, ERROR_NODE, ErrorScope::Token, DiagType::NestingTooDeep);
        uint32_t left = ParsePrefixExpr();
        if (left == ERROR_NODE) return ERROR_NODE;
        while (precedence < GetPrecedence(GetCurrToken().type))
        {
            left = ParseInfixExpr(left);
            if (left == ERROR_NODE) return ERROR_NODE;
        }
        return left;
    }

    uint32_t Parser::ParsePrefixExpr()
    {
        const auto& curr = GetCurrToken();
        if (IsBlockLikeStart(GetCurrToken().type)) return ParseBlockLikeExpr();
        switch (curr.type) 
        {
            case TokenType::INTEGER: 
            {
                Token tok = GetCurrToken();
                uint64_t val = 0;
                auto [ptr, ec] = std::from_chars(tok.literal.data(), tok.literal.data() + tok.literal.size(), val);
                if (ec != std::errc{}) return AddError("Integer literal out of range", ERROR_NODE, ErrorScope::Token, DiagType::InvalidLiteral);
                uint32_t idx = PushNode(NodeType::Integer, CurrToken(), { .u64 = val });
                NextToken(); 
                return idx;
            }
            case TokenType::DECIMAL: 
            {
                Token tok = GetCurrToken();
                double val = 0.0;
                auto [ptr, ec] = std::from_chars(tok.literal.data(), tok.literal.data() + tok.literal.size(), val);
                if (ec == std::errc::result_out_of_range)
                {
                    std::string_view lit = tok.literal;
                    size_t exp_pos = lit.find_first_of("eE");
                    if (exp_pos == std::string_view::npos) exp_pos = lit.size();
                    std::string_view mant = lit.substr(0, exp_pos);
                    size_t dot_pos = mant.find('.');
                    if (dot_pos == std::string_view::npos) dot_pos = mant.size();

                    size_t first_nz = std::string_view::npos;
                    for (size_t i = 0; i < mant.size(); ++i)
                    {
                        if (mant[i] >= '1' && mant[i] <= '9') { first_nz = i; break; }
                    }

                    bool is_underflow = (first_nz == std::string_view::npos);
                    if (!is_underflow)
                    {
                        int64_t mag10 = (first_nz < dot_pos)
                            ? static_cast<int64_t>(dot_pos - first_nz - 1)
                            : -static_cast<int64_t>(first_nz - dot_pos);
                        if (exp_pos < lit.size())
                        {
                            std::string_view exp_str = lit.substr(exp_pos + 1);
                            bool neg_exp = false;
                            if (!exp_str.empty() && (exp_str[0] == '-' || exp_str[0] == '+'))
                            {
                                neg_exp = (exp_str[0] == '-');
                                exp_str.remove_prefix(1);
                            }
                            int64_t exp_val = 0;
                            for (char ch : exp_str)
                            {
                                if (exp_val < 100000) exp_val = exp_val * 10 + (ch - '0');
                            }
                            mag10 += neg_exp ? -exp_val : exp_val;
                        }
                        is_underflow = (mag10 < 0);
                    }

                    if (!is_underflow)
                        return AddError("Decimal literal out of range", ERROR_NODE, ErrorScope::Token, DiagType::InvalidLiteral);
                    val = 0.0;
                }
                else if (ec != std::errc{})
                {
                    return AddError("Invalid decimal literal", ERROR_NODE, ErrorScope::Token, DiagType::InvalidLiteral);
                }
                uint32_t idx = PushNode(NodeType::Decimal, CurrToken(), { .f64 = val });
                NextToken(); 
                return idx;
            }
            case TokenType::STRING: 
            {
                uint32_t idx = PushNode(NodeType::String, CurrToken()); 
                NextToken(); 
                return idx;
            }
            case TokenType::TRUE:
            {
                uint32_t idx = PushNode(NodeType::Bool, CurrToken(), { .u64 = 1 });
                NextToken();
                return idx;
            }
            case TokenType::FALSE:
            {
                uint32_t idx = PushNode(NodeType::Bool, CurrToken(), { .u64 = 0 });
                NextToken();
                return idx;
            }
            case TokenType::NULL_LIT:
            {
                uint32_t idx = PushNode(NodeType::Null, CurrToken());
                NextToken();
                return idx;
            }
            case TokenType::BANG:
            case TokenType::MINUS: 
            {
                uint32_t op_tok = CurrToken();
                Operator op = (curr.type == TokenType::BANG) ? Operator::Not : Operator::Neg;
                NextToken(); 
                uint32_t expr = ParseExpr(PrecedenceType::P_UNARY);
                if (expr == ERROR_NODE) return ERROR_NODE;
                return PushNode(NodeType::UnaryExpr, op_tok, GetNode(expr).end_token,
                    { .unary = { .op = op, .operand = expr } });
            }
            case TokenType::ASTERISK:
            {
                uint32_t op_tok = CurrToken();
                NextToken();
                uint32_t expr = ParseExpr(PrecedenceType::P_UNARY);
                if (expr == ERROR_NODE) return ERROR_NODE;
                uint32_t end = GetNode(expr).end_token;
                uint32_t node = PushNode(NodeType::DerefExpr, op_tok, end, { .child = expr });
                return node;
            }
            case TokenType::LPAREN: return ParseParenExpr();
            case TokenType::IDENT:
            {
                if (PeekTokenIs(TokenType::LBRACE) && !m_NoStructLit && IsStructInitAhead())
                    return ParseStructInit();
                return ParseIdentifier();
            }
            case TokenType::AMPERSAND: return ParseBorrowExpr(CurrToken());
            case TokenType::MUT: return ParseMutExpr();
            case TokenType::NEW: return ParseNewExpr(CurrToken(), 0);
            default: return AddError("Unexpected token in prefix expression", ERROR_NODE, ErrorScope::Token, DiagType::UnexpectedToken);
        }
    }

    uint32_t Parser::ParseInfixExpr(uint32_t left)
    {
        const auto& op_token = GetCurrToken();

        switch (op_token.type)
        {
            case TokenType::PLUS:
            case TokenType::MINUS:
            case TokenType::ASTERISK:
            case TokenType::SLASH:
            case TokenType::MODULUS:
            case TokenType::EE:
            case TokenType::NE:
            case TokenType::LT:
            case TokenType::GT:
            case TokenType::LTE:
            case TokenType::GTE:
            case TokenType::AND:
            case TokenType::OR: return ParseNumericExpr(left);
            case TokenType::WHERE: return ParseWhereExpr(left);
            case TokenType::AS: return ParseCastExpr(left);
            case TokenType::DOT: return ParseFieldAccessExpr(left);
            case TokenType::LPAREN:  return ParseCallExpr(left);
            case TokenType::LBRACKET: return ParseIndexExpr(left);
            default: return AddError("Unexpected token in binary/infix expression", left, ErrorScope::Token, DiagType::UnexpectedToken);
        }
    }

    uint32_t Parser::ParseBlockLikeExpr()
    {
        switch (GetCurrToken().type)
        {
            case TokenType::LBRACE: return ParseBlockExpr();
            case TokenType::IF:     return ParseIfExpr();
            case TokenType::FOR:    return ParseForExpr();
            case TokenType::LABEL:  return ParseLabeledExpr();
            default:                return ERROR_NODE; 
        }
    }

    uint32_t Parser::ParseLabeledExpr()
    {
        uint32_t start = CurrToken(), end; NextToken();
        if (!CurrTokenIs(TokenType::COLON)) 
            return AddError("Expected ':' after label");
        NextToken();

        if (CurrTokenIs(TokenType::LABEL) || !IsBlockLikeStart(GetCurrToken().type))
            return AddError("A label must be followed by a block, 'if', or 'for'", ERROR_NODE, ErrorScope::Token, DiagType::InvalidSyntax);
        uint32_t body = ParseBlockLikeExpr();
        if (body == ERROR_NODE) return ERROR_NODE;

        end = GetNode(body).end_token;
        uint32_t label = PushNode(NodeType::Label, start);
        return PushNode(NodeType::LabeledExpr, start, end,
            { .labeled = { .label = label, .body = body } });
    }

    uint32_t Parser::ParseWhereExpr(uint32_t left)
    {
        if (GetNode(left).type == NodeType::WhereExpr)
            return AddError("Chained 'where' clauses are not allowed; wrap the expression in parentheses", ERROR_NODE, ErrorScope::Token, DiagType::InvalidSyntax);

        NextToken(); // consume 'where'
        if (!CurrTokenIs(TokenType::LBRACKET))
            return AddError("Expected '[' after 'where'", left);

        StructLitScope allow(m_NoStructLit, false);
        uint32_t bindings = ParseDelimitedList(
            NodeType::BindingList,
            TokenType::RBRACKET,
            TokenType::COMMA,
            [this]() { return ParseBinding(); },
            "Expected ',' or ']' in where bindings"
        );
        if (bindings == ERROR_NODE) return ERROR_NODE;

        if (CurrTokenIs(TokenType::WHERE))
            return AddError("Chained 'where' clauses are not allowed; wrap the expression in parentheses", ERROR_NODE, ErrorScope::Token, DiagType::InvalidSyntax);
        if (GetPrecedence(GetCurrToken().type) > PrecedenceType::P_LOWEST)
            return AddError("Operators cannot follow a 'where' clause; wrap the expression in parentheses", ERROR_NODE, ErrorScope::Token, DiagType::InvalidSyntax);

        return PushNode(NodeType::WhereExpr, GetNode(left).start_token, GetNode(bindings).end_token,
            { .where_expr = { .expr = left, .bindings = bindings } });
    }

    uint32_t Parser::ParseBinding()
    {
        uint32_t pattern = ParsePattern(false);
        if (pattern == ERROR_NODE) return ERROR_NODE;

        uint32_t type_annot = ERROR_NODE;
        if (CurrTokenIs(TokenType::COLON))
        {
            NextToken();
            type_annot = ParseTypeAnnotation();
            if (type_annot == ERROR_NODE) return ERROR_NODE;
        }

        uint32_t ref_node = (type_annot != ERROR_NODE) ? type_annot : pattern;
        if (!CurrTokenIs(TokenType::EQ))
            return AddError("Expected '=' in where binding", ref_node);
        NextToken(); // consume '='

        uint32_t value = ParseExpr(PrecedenceType::P_LOWEST);
        if (value == ERROR_NODE) return ERROR_NODE;

        return PushNode(NodeType::Binding, GetNode(pattern).start_token, GetNode(value).end_token,
            { .binding = { .pattern = pattern, .type = type_annot, .value = value } });
    }

    uint32_t Parser::ParsePattern(bool allow_mut)
    {
        DepthGuard guard(m_Depth);
        if (m_Depth > MAX_DEPTH) return AddError({}, ERROR_NODE, ErrorScope::Token, DiagType::NestingTooDeep);

        if (CurrTokenIs(TokenType::LPAREN))
        {
            return ParseTupleOrGroup(
                NodeType::TuplePattern,
                [this, allow_mut]() { return ParsePattern(allow_mut); },
                "Expected ',' or ')' in tuple pattern",
                EmptyParenMode::DisallowEmpty,
                "Empty tuple pattern '()' is not allowed"
            );
        }

        if (CurrTokenIs(TokenType::MUT))
        {
            if (!allow_mut)
                return AddError("'mut' is not allowed in this pattern", ERROR_NODE, ErrorScope::Token, DiagType::InvalidSyntax);
            uint32_t mut_tok = CurrToken(); NextToken();
            if (!CurrTokenIs(TokenType::IDENT))
                return AddError("Expected identifier after 'mut'");
            if (GetCurrToken().literal == "_")
                return AddError("'mut' cannot be applied to wildcard '_'", ERROR_NODE, ErrorScope::Token, DiagType::InvalidSyntax);
            uint32_t ident = ParseIdentifier();
            return PushNode(NodeType::IdentPattern, mut_tok, GetNode(ident).end_token,
                { .ident_pattern = { .ident = ident, .is_mut = 1 } });
        }

        if (CurrTokenIs(TokenType::IDENT))
        {
            if (GetCurrToken().literal == "_")
            {
                uint32_t tok = CurrToken(); NextToken();
                return PushNode(NodeType::Wildcard, tok);
            }
            uint32_t ident = ParseIdentifier();
            return PushNode(NodeType::IdentPattern, GetNode(ident).start_token, GetNode(ident).end_token,
                { .ident_pattern = { .ident = ident, .is_mut = 0 } });
        }

        return AddError("Expected pattern");
    }

    uint32_t Parser::ParseNumericExpr(uint32_t left)
    {
        const auto& token = GetCurrToken();
        Operator op = TokenToBinaryOp(token.type);
        NextToken();
        PrecedenceType precedence = GetPrecedence(token.type);
        
        uint32_t right = ParseExpr(precedence);
        if (right == ERROR_NODE) return ERROR_NODE;

        uint32_t start = GetNode(left).start_token, end = GetNode(right).end_token;
        return PushNode(NodeType::BinaryExpr, start, end,
            { .binary = { .lhs = left, .op = op, .rhs = right } });
    }

    uint32_t Parser::ParseCastExpr(uint32_t left)
    {
        NextToken();
        uint32_t targetType = ParseTypeAnnotation();
        if (targetType == ERROR_NODE) return ERROR_NODE;

        uint32_t start = GetNode(left).start_token, end = GetNode(targetType).end_token;
        return PushNode(NodeType::CastExpr, start, end,
            { .cast = { .expr = left, .type = targetType } });
    }

    uint32_t Parser::ParseFieldAccessExpr(uint32_t left)
    {
        NextToken();
        if (!CurrTokenIs(TokenType::IDENT)) return AddError("Expected field identifier after '.'", left);
        uint32_t field = ParseIdentifier();
        if (field == ERROR_NODE) return ERROR_NODE;
        uint32_t start = GetNode(left).start_token, end = GetNode(field).end_token;
        return PushNode(NodeType::FieldAccess, start, end,
            { .access = { .target = left, .member = field } });
    }

    uint32_t Parser::ParseCallExpr(uint32_t left)
    {
        StructLitScope allow(m_NoStructLit, false);
        uint32_t args = ParseDelimitedList(
            NodeType::ArgList,
            TokenType::RPAREN,
            TokenType::COMMA,
            [this]() { return ParseExpr(PrecedenceType::P_LOWEST); },
            "Expected ',' or ')' in function call argument list"
        );
        if (args == ERROR_NODE) return ERROR_NODE;

        uint32_t start = GetNode(left).start_token, end = GetNode(args).end_token;
        return PushNode(NodeType::CallExpr, start, end,
            { .call = { .callee = left, .args = args } });
    }

    uint32_t Parser::ParseIndexExpr(uint32_t left)
    {
        StructLitScope allow(m_NoStructLit, false);
        NextToken();
        uint32_t index_expr = ParseExpr(PrecedenceType::P_LOWEST);
        if (index_expr == ERROR_NODE) return ERROR_NODE;
        if (!CurrTokenIs(TokenType::RBRACKET)) return AddError("Expected ']' after index expression", index_expr); 
        
        uint32_t start = GetNode(left).start_token, end = CurrToken();
        NextToken();

        return PushNode(NodeType::IndexExpr, start, end,
            { .access = { .target = left, .member = index_expr } });
    }

    uint32_t Parser::ParseBorrowExpr(uint32_t start)
    {
        NextToken();
        uint8_t is_mut = 0;
        if (CurrTokenIs(TokenType::MUT))
        {
            is_mut = 1;
            NextToken();
        }

        uint32_t expr = ParseExpr(PrecedenceType::P_UNARY);
        if (expr == ERROR_NODE) return ERROR_NODE;

        return PushNode(NodeType::BorrowExpr, start, GetNode(expr).end_token,
            { .borrow = { .operand = expr, .is_mut = is_mut } });
    }

    uint32_t Parser::ParseMutExpr()
    {
        uint32_t mut_tok = CurrToken(); NextToken();
        if (CurrTokenIs(TokenType::AMPERSAND))
            return AddError("Write '&mut x' instead of 'mut &x'", ERROR_NODE, ErrorScope::Token, DiagType::InvalidSyntax);
        if (CurrTokenIs(TokenType::NEW))
            return ParseNewExpr(mut_tok, 1);
        return AddError("Expected 'new' after 'mut'");
    }

    uint32_t Parser::ParseNewExpr(uint32_t start, uint8_t is_mut)
    {
        NextToken();
        uint32_t type = ParseNamedType();
        if (type == ERROR_NODE) return ERROR_NODE;

        uint32_t args;
        if (CurrTokenIs(TokenType::LPAREN))
        {
            StructLitScope allow(m_NoStructLit, false);
            args = ParseDelimitedList(
                NodeType::ArgList,
                TokenType::RPAREN,
                TokenType::COMMA,
                [this]() { return ParseExpr(PrecedenceType::P_LOWEST); },
                "Expected ',' or ')' in constructor argument list"
            );
        }
        else if (CurrTokenIs(TokenType::LBRACE))
        {
            if (m_NoStructLit)
                return AddError("Struct initializer is not allowed here; wrap the expression in parentheses", ERROR_NODE, ErrorScope::Token, DiagType::InvalidSyntax);
            StructLitScope allow(m_NoStructLit, false);
            args = ParseDelimitedList(
                NodeType::FieldInitList,
                TokenType::RBRACE,
                TokenType::COMMA,
                [this]() { return ParseFieldInit(); },
                "Expected ',' or '}' in field initializer list"
            );
        }
        else return AddError("Expected '(' or '{' after type in new expression", type);

        if (args == ERROR_NODE) return ERROR_NODE;
        return PushNode(NodeType::NewExpr, start, GetNode(args).end_token,
            { .new_expr = { .type = type, .args = args, .is_mut = is_mut } });
    }

    uint32_t Parser::ParseParenExpr()
    {
        StructLitScope allow(m_NoStructLit, false);
        return ParseTupleOrGroup(
            NodeType::Tuple,
            [this]() { return ParseExpr(PrecedenceType::P_LOWEST); },
            "Expected ',' or ')' in tuple expression",
            EmptyParenMode::AllowEmptyTuple,
            "Expected ')' after expression",
            true
        );
    }

    uint32_t Parser::ParseStructInit()
    {
        uint32_t name = ParseIdentifier();
        if (name == ERROR_NODE) return ERROR_NODE;
        StructLitScope allow(m_NoStructLit, false);

        uint32_t fields = ParseDelimitedList(
            NodeType::FieldInitList,
            TokenType::RBRACE,
            TokenType::COMMA,
            [this]() { return ParseFieldInit(); },
            "Expected ',' or '}' in field initializer list"
        );
        if (fields == ERROR_NODE) return ERROR_NODE;

        return PushNode(NodeType::StructInit, GetNode(name).start_token, GetNode(fields).end_token,
            { .struct_init = { .name = name, .fields = fields } });
    }

    uint32_t Parser::ParseFieldInit()
    {
        if (!CurrTokenIs(TokenType::IDENT)) return AddError("Expected field name in initializer");
        uint32_t name = ParseIdentifier();
        if (name == ERROR_NODE) return ERROR_NODE;
        uint32_t value = name; // shorthand 'x' means 'x: x'
        if (CurrTokenIs(TokenType::COLON))
        {
            NextToken();
            value = ParseExpr(PrecedenceType::P_LOWEST);
            if (value == ERROR_NODE) return ERROR_NODE;
        }

        return PushNode(NodeType::FieldInit, GetNode(name).start_token, GetNode(value).end_token,
            { .field_init = { .name = name, .value = value } });
    }

    uint32_t Parser::ParseArrowBody()
    {
        NextToken(); // consume '=>'
        if (CurrTokenIs(TokenType::LBRACE))
            return AddError("'=>' takes a single expression; use '{ }' or '=>', not both", ERROR_NODE, ErrorScope::Token, DiagType::InvalidSyntax);
        return ParseExpr(PrecedenceType::P_WHERE);
    }

    uint32_t Parser::ParseBlockExpr()
    {
        DepthGuard guard(m_Depth);
        if (m_Depth > MAX_DEPTH) return AddError({}, ERROR_NODE, ErrorScope::Token, DiagType::NestingTooDeep);
        StructLitScope allow(m_NoStructLit, false);
        uint32_t start = CurrToken(), end; NextToken(); // consume '{'
        size_t marker = GetScratchMarker();

        while (!CurrTokenIs(TokenType::RBRACE) && !CurrTokenIs(TokenType::END_OF_FILE))
        {
            uint32_t stmt = ParseStatement();
            if (stmt == ERROR_NODE) Synchronize();
            else PushScratch(stmt);
        }

        if (!CurrTokenIs(TokenType::RBRACE))
        {
            RollbackScratch(marker);
            return AddError("Expected '}' at end of block expression");
        }
        end = CurrToken(); NextToken(); // consume '}'

        auto list = CommitList(marker);
        return PushNode(NodeType::BlockExpr, start, end,
            { .list = { .start = list.start, .count = list.count } });
    }

    uint32_t Parser::ParseIfExpr()
    {
        DepthGuard guard(m_Depth);
        if (m_Depth > MAX_DEPTH) return AddError({}, ERROR_NODE, ErrorScope::Token, DiagType::NestingTooDeep);
        uint32_t start = CurrToken(), end, cond; NextToken(); // consume 'if'
        {
            StructLitScope restrict_literals(m_NoStructLit, true);
            cond = ParseExpr(PrecedenceType::P_LOWEST);
        }
        if (cond == ERROR_NODE) return ERROR_NODE;

        uint32_t then_branch = ERROR_NODE;
        if (CurrTokenIs(TokenType::FATARROW)) then_branch = ParseArrowBody();
        else if (CurrTokenIs(TokenType::LBRACE)) then_branch = ParseBlockExpr();
        else return AddError("Expected '=>' or '{' after if condition", cond);

        if (then_branch == ERROR_NODE) return ERROR_NODE;

        uint32_t else_branch = ERROR_NODE;
        if (CurrTokenIs(TokenType::ELSE))
        {
            NextToken(); // consume 'else'
            if (CurrTokenIs(TokenType::IF)) else_branch = ParseIfExpr();
            else if (CurrTokenIs(TokenType::LBRACE)) else_branch = ParseBlockExpr();
            else if (CurrTokenIs(TokenType::FATARROW)) else_branch = ParseArrowBody();
            else return AddError("Expected 'if', '=>', or '{' after 'else'");

            if (else_branch == ERROR_NODE) return ERROR_NODE;
        }

        end = (else_branch != ERROR_NODE) ? GetNode(else_branch).end_token : GetNode(then_branch).end_token;
        return PushNode(NodeType::IfExpr, start, end,
            { .if_expr = { .cond = cond, .then_branch = then_branch, .else_branch = else_branch } });
    }

    uint32_t Parser::ParseForExpr()
    {
        uint32_t start = CurrToken(), end, cond; NextToken(); // consume 'for'

        // form: for {}
        if (CurrTokenIs(TokenType::LBRACE)) // parse body
        {
            uint32_t body = ParseBlockExpr();
            if (body == ERROR_NODE) return ERROR_NODE;
            end = GetNode(body).end_token;
            return PushNode(NodeType::ForExpr, start, end,
                { .for_expr = { .cond = ERROR_NODE, .body = body } });
        }

        // form: for item in items {}
        if (CurrTokenIs(TokenType::IDENT) && PeekTokenIs(TokenType::IN))
        {
            uint32_t ident = ERROR_NODE;
            if (GetCurrToken().literal == "_")
            {
                ident = PushNode(NodeType::Wildcard, CurrToken());
                NextToken();
            }
            else
            {
                ident = ParseIdentifier();
                if (ident == ERROR_NODE) return ERROR_NODE;
            }
            uint32_t iterable = ERROR_NODE;
            NextToken(); // consume 'in'

            { //parse iterable
                StructLitScope restrict_literals(m_NoStructLit, true);
                iterable = ParseExpr(PrecedenceType::P_LOWEST);
            }
            if (iterable == ERROR_NODE) return ERROR_NODE;

            if (!CurrTokenIs(TokenType::LBRACE))
                return AddError("Expected '{' to begin body block of 'for' expression", iterable);

            uint32_t body = ParseBlockExpr();
            if (body == ERROR_NODE) return ERROR_NODE;
            end = GetNode(body).end_token;

            return PushNode(NodeType::ForInExpr, start, end,
                { .for_in = { .var = ident, .iterable = iterable, .body = body } });
        }

        // form: for cond {}
        { // parse condition
            StructLitScope restrict_literals(m_NoStructLit, true);
            cond = ParseExpr(PrecedenceType::P_LOWEST);
        }
        if (cond == ERROR_NODE) return ERROR_NODE;
        if (!CurrTokenIs(TokenType::LBRACE))
            return AddError("Expected '{' to begin body block of 'for' expression", cond);
        uint32_t body = ParseBlockExpr(); // parse body
        if (body == ERROR_NODE) return ERROR_NODE;
        end = GetNode(body).end_token;
        return PushNode(NodeType::ForExpr, start, end,
            { .for_expr = { .cond = cond, .body = body } });
    }

    // statements
    uint32_t Parser::ParseStatement()
    {
        while (CurrTokenIs(TokenType::SEMICOLON)) NextToken(); // consume all leftover ';'
        if (CurrTokenIs(TokenType::END_OF_FILE) || CurrTokenIs(TokenType::RBRACE)) return ERROR_NODE;

        switch (GetCurrToken().type)
        {
            case TokenType::LET: return ParseLetStmt();
            case TokenType::RETURN: return ParseReturnStmt();
            case TokenType::BREAK: return ParseBreakStmt();
            case TokenType::CONTINUE: return ParseContinueStmt();
            case TokenType::FUNC: return ParseFuncDecl(CurrToken(), 0);
            case TokenType::STRUCT: return ParseStructDecl(CurrToken(), 0);
            case TokenType::PUB:
            {
                uint32_t start = CurrToken();
                NextToken();
                if (CurrTokenIs(TokenType::FUNC))   return ParseFuncDecl(start, 1);
                if (CurrTokenIs(TokenType::STRUCT)) return ParseStructDecl(start, 1);
                return AddError("Expected 'func' or 'struct' after 'pub'");
            }
            default: return DefaultParser();
        }
    }

    uint32_t Parser::DefaultParser()
    {
        bool block_like = IsBlockLikeStart(GetCurrToken().type);
        uint32_t expr = block_like ? ParseBlockLikeExpr() : ParseExpr(PrecedenceType::P_LOWEST);
        if (expr == ERROR_NODE) return ERROR_NODE;
        if (block_like && CurrTokenIs(TokenType::WHERE))
        {
            expr = ParseWhereExpr(expr);
            if (expr == ERROR_NODE) return ERROR_NODE;
        }
        if (!block_like)
        {
            Operator compound_op = Operator::Add;
            if (CurrTokenIs(TokenType::EQ) || TokenToCompoundOp(GetCurrToken().type, compound_op))
                return ParseAssignStmt(expr);
        }

        if (!block_like && m_Nodes[expr].type != NodeType::CallExpr)
            return AddError("Expression is not valid as a statement; only calls can be used as statements", expr, ErrorScope::NodeStart, DiagType::InvalidStatement);

        uint32_t start = GetNode(expr).start_token, end = GetNode(expr).end_token;
        bool closed_by_brace = block_like && m_Tokens[end].type == TokenType::RBRACE;

        if (CurrTokenIs(TokenType::SEMICOLON)) { end = CurrToken(); NextToken(); }
        else if (!closed_by_brace)
            return AddError("Expected ';' after expression statement", expr, ErrorScope::TokenBefore);

        return PushNode(NodeType::ExprStmt, start, end, { .child = expr });
    }

    uint32_t Parser::ParseAssignStmt(uint32_t lhs)
    {
        if (!IsAssignTarget(m_Nodes[lhs].type))
            return AddError("Invalid assignment target", lhs, ErrorScope::NodeStart, DiagType::InvalidStatement);

        Operator op = Operator::Add;
        uint8_t is_compound = TokenToCompoundOp(GetCurrToken().type, op) ? 1 : 0;
        NextToken();
        uint32_t rhs = ParseExpr(PrecedenceType::P_LOWEST);
        if (rhs == ERROR_NODE) return ERROR_NODE;
        if (!CurrTokenIs(TokenType::SEMICOLON))
            return AddError("Expected ';' after assignment statement", rhs, ErrorScope::TokenBefore);

        uint32_t start = GetNode(lhs).start_token, end = CurrToken(); NextToken();
        return PushNode(NodeType::AssignStmt, start, end,
            { .assign = { .target = lhs, .value = rhs, .op = op, .is_compound = is_compound } });
    }

    uint32_t Parser::ParseLetStmt()
    {
        uint32_t start = CurrToken(), end; NextToken();
        uint32_t pattern = ParsePattern(true);
        if (pattern == ERROR_NODE) return ERROR_NODE;

        uint32_t type_annot = ERROR_NODE;
        if (CurrTokenIs(TokenType::COLON))
        {
            NextToken();
            type_annot = ParseTypeAnnotation();
            if (type_annot == ERROR_NODE) return ERROR_NODE;
        }

        uint32_t ref_node = (type_annot != ERROR_NODE) ? type_annot : pattern;
        if (!CurrTokenIs(TokenType::EQ))
            return AddError("Expected '=' in variable declaration", ref_node);
        NextToken(); // consume '='

        uint32_t value = ParseExpr(PrecedenceType::P_LOWEST);
        if (value == ERROR_NODE) return ERROR_NODE;

        if (!CurrTokenIs(TokenType::SEMICOLON))
            return AddError("Expected ';' after let statement", value, ErrorScope::TokenBefore);
        end = CurrToken(); NextToken();
        return PushNode(NodeType::LetStmt, start, end,
            { .let = { .pattern = pattern, .type = type_annot, .value = value } });
    }
    
    uint32_t Parser::ParseReturnStmt()
    {
        uint32_t ret_tok = CurrToken(), end; NextToken();
        uint32_t expr = ERROR_NODE;

        if (!CurrTokenIs(TokenType::SEMICOLON))
        {
            expr = ParseExpr(PrecedenceType::P_LOWEST);
            if (expr == ERROR_NODE) return ERROR_NODE;
        }

        if (!CurrTokenIs(TokenType::SEMICOLON))
            return AddError("Expected ';' after return statement", expr, ErrorScope::TokenBefore);
        end = CurrToken(); NextToken();

        return PushNode(NodeType::ReturnStmt, ret_tok, end, { .child = expr });
    }

    uint32_t Parser::ParseBreakStmt()
    {   
        uint32_t break_tok = CurrToken(); NextToken(); // consume 'break'
        uint32_t label = ERROR_NODE, value = ERROR_NODE;

        if (CurrTokenIs(TokenType::LABEL))
        {
            label = PushNode(NodeType::Label, CurrToken());
            NextToken();
        }

        if (!CurrTokenIs(TokenType::SEMICOLON))
        {
            value = ParseExpr(PrecedenceType::P_LOWEST);
            if (value == ERROR_NODE) return ERROR_NODE;
        }

        if (!CurrTokenIs(TokenType::SEMICOLON)) 
        {
            uint32_t ref = (value != ERROR_NODE) ? value : label;
            return AddError("Expected ';' after break statement", ref, ErrorScope::TokenBefore);
        }

        uint32_t end = CurrToken(); NextToken(); // consume ';'

        return PushNode(NodeType::BreakStmt, break_tok, end,
            { .break_stmt = { .label = label, .value = value } });
    }


    uint32_t Parser::ParseContinueStmt()
    {
        uint32_t cont_tok = CurrToken(), end; NextToken();
        uint32_t label = ERROR_NODE;

        if (CurrTokenIs(TokenType::LABEL))
        {
            label = PushNode(NodeType::Label, CurrToken());
            NextToken();
        }

        if (!CurrTokenIs(TokenType::SEMICOLON)) 
        {
            return AddError("Expected ';' after continue statement", label, ErrorScope::TokenBefore);
        }
        end = CurrToken(); NextToken();
        return PushNode(NodeType::ContinueStmt, cont_tok, end,
            { .continue_stmt = { .label = label } });
    }

    // declarations
    uint32_t Parser::ParseFuncDecl(uint32_t start, uint8_t is_pub)
    {
        NextToken(); // consume 'func'
        if (!CurrTokenIs(TokenType::IDENT)) return AddError("Expected function name after 'func'");
        uint32_t name = ParseIdentifier();
        if (name == ERROR_NODE) return ERROR_NODE;

        if (!CurrTokenIs(TokenType::LPAREN)) return AddError("Expected '(' after function name", name);

        uint32_t params = ParseDelimitedList(
            NodeType::ArgList,
            TokenType::RPAREN,
            TokenType::COMMA,
            [this]() { return ParseParam(); },
            "Expected ',' or ')' in parameter list"
        );
        if (params == ERROR_NODE) return ERROR_NODE;
        uint32_t rparen = GetNode(params).end_token;

        uint32_t ret_type = ERROR_NODE;
        if (CurrTokenIs(TokenType::ARROW))
        {
            NextToken(); // consume '->'
            ret_type = ParseTypeAnnotation();
            if (ret_type == ERROR_NODE) return ERROR_NODE;
        }

        uint32_t sign_end = (ret_type != ERROR_NODE) ? GetNode(ret_type).end_token : rparen;
        uint32_t sign = PushNode(NodeType::FuncSign,
            GetNode(name).start_token, sign_end,
            { .func_sign = { .name = name, .params = params, .ret_type = ret_type } });

        if (!CurrTokenIs(TokenType::LBRACE))
            return AddError("Expected '{' for function body", sign);

        uint32_t body = ParseBlockExpr();
        if (body == ERROR_NODE) return ERROR_NODE;

        uint32_t end = GetNode(body).end_token;
        return PushNode(NodeType::FuncDecl, start, end,
            { .func_decl = { .sign = sign, .body = body, .is_pub = is_pub } });
    }

    uint32_t Parser::ParseStructDecl(uint32_t start, uint8_t is_pub)
    {
        NextToken(); // consume 'struct'
        if (!CurrTokenIs(TokenType::IDENT)) return AddError("Expected struct name after 'struct'");
        uint32_t name = ParseIdentifier();
        if (name == ERROR_NODE) return ERROR_NODE;

        // unit form
        if (CurrTokenIs(TokenType::SEMICOLON))
        {
            uint32_t end = CurrToken(); NextToken();
            return PushNode(NodeType::StructDecl, start, end,
                { .struct_decl = { .name = name, .fields = ERROR_NODE, .is_pub = is_pub } });
        }

        if (!CurrTokenIs(TokenType::LBRACE))
            return AddError("Expected '{' or ';' after struct name", name);

        uint32_t fields = ParseDelimitedList(
            NodeType::ArgList,
            TokenType::RBRACE,
            TokenType::COMMA,
            [this]() { return ParseFieldDecl(); },
            "Expected ',' or '}' in struct body"
        );
        if (fields == ERROR_NODE) return ERROR_NODE;

        return PushNode(NodeType::StructDecl, start, GetNode(fields).end_token,
            { .struct_decl = { .name = name, .fields = fields, .is_pub = is_pub } });
    }

    bool Parser::ParseNameType(std::string_view missing_name_msg, uint32_t& out_name, uint32_t& out_type)
    {
        if (!CurrTokenIs(TokenType::IDENT)) { AddError(missing_name_msg); return false; }
        out_name = ParseIdentifier();
        if (out_name == ERROR_NODE) return false;

        if (!CurrTokenIs(TokenType::COLON)) { AddError("Expected ':' after name", out_name); return false; }
        NextToken();

        out_type = ParseTypeAnnotation();
        return out_type != ERROR_NODE;
    }

    uint32_t Parser::ParseParam()
    {
        uint32_t name = ERROR_NODE, type = ERROR_NODE;
        if (CurrTokenIs(TokenType::IDENT) && GetCurrToken().literal == "_")
        {
            name = PushNode(NodeType::Wildcard, CurrToken());
            NextToken();
            if (!CurrTokenIs(TokenType::COLON)) return AddError("Expected ':' after name", name);
            NextToken();
            type = ParseTypeAnnotation();
            if (type == ERROR_NODE) return ERROR_NODE;
        }
        else if (!ParseNameType("Expected parameter name", name, type))
        {
            return ERROR_NODE;
        }
        return PushNode(NodeType::Param,
            GetNode(name).start_token, GetNode(type).end_token,
            { .param = { .name = name, .type = type, .is_mut = 0 } });
    }

    uint32_t Parser::ParseFieldDecl()
    {
        uint32_t name = ERROR_NODE, type = ERROR_NODE;
        if (!ParseNameType("Expected field name in struct body", name, type)) return ERROR_NODE;
        return PushNode(NodeType::FieldDecl,
            GetNode(name).start_token, GetNode(type).end_token,
            { .field_decl = { .name = name, .type = type, .is_pub = 0 } });
    }

    // helpers
    uint32_t Parser::ParseIdentifier()
    {
        if (GetCurrToken().literal == "_")
            return AddError("Wildcard '_' cannot be used as an identifier", ERROR_NODE, ErrorScope::Token, DiagType::InvalidSyntax);
        uint32_t node = PushNode(NodeType::Identifier, CurrToken());
        NextToken(); 
        return node;
    }

    uint32_t Parser::ParseTypeAnnotation()
    {
        DepthGuard guard(m_Depth);
        if (m_Depth > MAX_DEPTH) return AddError({}, ERROR_NODE, ErrorScope::Token, DiagType::NestingTooDeep);
        uint32_t start = CurrToken();

        switch (GetCurrToken().type)
        {
            case TokenType::MUT:
            {
                NextToken();
                if (CurrTokenIs(TokenType::AMPERSAND))
                    return AddError("Write '&mut T' instead of 'mut &T'", ERROR_NODE, ErrorScope::Token, DiagType::InvalidSyntax);
                return AddError("Expected '&' after 'mut' in type; 'mut' only applies to references");
            }
            case TokenType::AMPERSAND:
            {
                NextToken(); // consume '&'
                uint8_t is_mut = 0;
                if (CurrTokenIs(TokenType::MUT))
                {
                    is_mut = 1;
                    NextToken(); // consume 'mut'
                }
                return ParseRefType(start, is_mut);
            }
            case TokenType::LPAREN: return ParseTupleType();
            case TokenType::DYN:    return ParseDynType(); 
            case TokenType::IDENT:  return ParseNamedType();
            default: return AddError("Expected type annotation");
        }
    }

    uint32_t Parser::ParseRefType(uint32_t start, uint8_t is_mut)
    {
        uint32_t inner = ParseTypeAnnotation();
        if (inner == ERROR_NODE) return ERROR_NODE;

        return PushNode(NodeType::RefType, start, GetNode(inner).end_token,
            { .ref_type = { .inner = inner, .is_mut = is_mut } });
    }

    uint32_t Parser::ParseNamedType()
    {
        if (!CurrTokenIs(TokenType::IDENT)) return AddError("Expected type identifier in type annotation");
        if (GetCurrToken().literal == "_")
            return AddError("Wildcard '_' cannot be used as a type", ERROR_NODE, ErrorScope::Token, DiagType::InvalidSyntax);

        uint32_t ident_tok = CurrToken(), end = ident_tok;
        NextToken();

        uint32_t args = ERROR_NODE;
        if (CurrTokenIs(TokenType::LT))
        {
            args = ParseDelimitedList(
                NodeType::TypeArgList,
                TokenType::GT,
                TokenType::COMMA,
                [this]() { return ParseTypeAnnotation(); },
                "Expected ',' or '>' in type arguments"
            );
            if (args == ERROR_NODE) return ERROR_NODE;
            end = GetNode(args).end_token;
        }

        return PushNode(NodeType::NamedType, ident_tok, end,
            { .named_type = { .ident = ident_tok, .args = args } });
    }

    uint32_t Parser::ParseDynType()
    {
        uint32_t start = CurrToken();
        NextToken(); // consume 'dyn'

        if (!CurrTokenIs(TokenType::IDENT))
            return AddError("Expected trait/class name after 'dyn'");

        uint32_t inner = ParseNamedType();
        if (inner == ERROR_NODE) return ERROR_NODE;

        return PushNode(NodeType::DynType, start, GetNode(inner).end_token,
            { .child = inner });
    }

    uint32_t Parser::ParseTupleType()
    {
        return ParseTupleOrGroup(
            NodeType::TupleType,
            [this]() { return ParseTypeAnnotation(); },
            "Expected ',' or ')' in tuple type"
        );
    }

    // other
    bool Parser::IsStructInitAhead() const
    {
        TokenType first = PeekType(2);
        if (first == TokenType::RBRACE) return true;
        if (first != TokenType::IDENT) return false;

        TokenType second = PeekType(3);
        return second == TokenType::COLON || second == TokenType::COMMA || second == TokenType::RBRACE;
    }

    void Parser::Synchronize()
    {
        uint32_t depth = 0;
        while (!CurrTokenIs(TokenType::END_OF_FILE))
        {
            TokenType t = GetCurrToken().type;
            if (t == TokenType::LBRACE) ++depth;
            else if (t == TokenType::RBRACE)
            {
                if (depth == 0) return; 
                --depth;
            }
            else if (depth == 0)
            {
                if (t == TokenType::SEMICOLON) { NextToken(); return; }
                if (t == TokenType::LET      || t == TokenType::RETURN || t == TokenType::BREAK ||
                    t == TokenType::CONTINUE || t == TokenType::FUNC   || t == TokenType::STRUCT ||
                    t == TokenType::PUB) return;
            }
            NextToken();
        }
    }

    uint32_t Parser::AddError(std::string_view message, uint32_t node, ErrorScope scope, DiagType diag)
    {
        uint32_t pos = CurrToken();
        switch (scope)
        {
            case ErrorScope::NodeStart:
                if (node != ERROR_NODE && node < m_Nodes.size()) pos = m_Nodes[node].start_token;
                break;
            case ErrorScope::TokenBefore:
                if (m_Cursor > 0) pos = m_Cursor - 1;
                break;
            case ErrorScope::Token:
            default: break;
        }
        if (pos >= m_Tokens.size()) pos = static_cast<uint32_t>(m_Tokens.size()) - 1;

        m_Errors.Push(Diagnostic
        {
            .args = std::string(message),
            .node = node,
            .token = pos,
            .severity = GetDiagDef(diag).severity,
            .diag = diag,
            .use_node_span = (scope == ErrorScope::NodeStart && node != ERROR_NODE),
        });
        return ERROR_NODE;
    }

    ListHeader Parser::CommitList(size_t marker)
    {
        ZN_CORE_ASSERT(marker <= m_Scratch.size(), "Invalid scratch marker");
        uint32_t count = static_cast<uint32_t>(m_Scratch.size() - marker);
        uint32_t start = static_cast<uint32_t>(m_Extra.size());
        m_Extra.insert(m_Extra.end(), m_Scratch.begin() + marker, m_Scratch.end());
        m_Scratch.resize(marker);
        return { .start = start, .count = count };
    }
}
