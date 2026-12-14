#pragma once

#include "Zenith/Compiler/Ast.h"
#include "Zenith/Compiler/Diagnostic.h"
#include "Zenith/Tools/Disassembler.h"
#include "Zenith/VM/Proto.h"

#include <cstdint>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

struct ErrorInfo
{
    uint32_t line = 0;
    uint32_t col = 0;
    std::string message;
};

namespace StepUtils {

    inline std::string NormalizeNewlines(std::string_view s)
    {
        std::string out;
        out.reserve(s.size());
        for (size_t i = 0; i < s.size(); ++i)
        {
            if (s[i] == '\r')
            {
                if (i + 1 < s.size() && s[i + 1] == '\n') ++i;
                out.push_back('\n');
            }
            else
            {
                out.push_back(s[i]);
            }
        }
        return out;
    }

    inline std::string Trim(std::string_view s)
    {
        size_t begin = 0;
        while (begin < s.size() && (s[begin] == ' ' || s[begin] == '\t' || s[begin] == '\n' || s[begin] == '\r'))
            ++begin;
        size_t end = s.size();
        while (end > begin && (s[end - 1] == ' ' || s[end - 1] == '\t' || s[end - 1] == '\n' || s[end - 1] == '\r'))
            --end;
        return std::string(s.substr(begin, end - begin));
    }

    inline std::vector<std::string> SplitLines(std::string_view s)
    {
        std::vector<std::string> lines;
        size_t start = 0;
        while (start <= s.size())
        {
            size_t nl = s.find('\n', start);
            if (nl == std::string_view::npos)
            {
                lines.emplace_back(s.substr(start));
                break;
            }
            lines.emplace_back(s.substr(start, nl - start));
            start = nl + 1;
        }
        return lines;
    }

    inline std::vector<ErrorInfo> CollectDiagnostics(
        Zenith::AstView ast,
        std::span<const Zenith::Diagnostic> diagnostics)
    {
        std::vector<ErrorInfo> out;
        out.reserve(diagnostics.size());
        for (const auto& diag : diagnostics)
        {
            uint32_t line = 0, col = 0;
            if (!ast.tokens.empty())
            {
                uint32_t tok = diag.token;
                if (tok >= ast.tokens.size())
                    tok = static_cast<uint32_t>(ast.tokens.size()) - 1;
                line = ast.tokens[tok].line;
                col = ast.tokens[tok].column;
            }
            out.push_back({ line, col, Zenith::FormatDiagnostic(diag, ast.types) });
        }
        return out;
    }

    inline std::string DumpDisasm(const Zenith::Module& mod)
    {
        std::ostringstream os;
        for (uint16_t id = 0; id < mod.GetNumProtos(); ++id)
        {
            if (id > 0) os << '\n';
            Zenith::Disassembler::Dump(mod, id, os);
        }
        return Trim(NormalizeNewlines(os.str()));
    }

}
