#pragma once

#include "Steps/StepUtils.h"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <iostream>
#include <string>
#include <string_view>
#include <vector>

namespace JsonWriter {

    inline void WriteEscaped(std::string& out, std::string_view s)
    {
        out.push_back('"');
        for (unsigned char c : s)
        {
            switch (c)
            {
                case '"':  out += "\\\""; break;
                case '\\': out += "\\\\"; break;
                case '\b': out += "\\b";  break;
                case '\f': out += "\\f";  break;
                case '\n': out += "\\n";  break;
                case '\r': out += "\\r";  break;
                case '\t': out += "\\t";  break;
                default:
                    if (c < 0x20)
                    {
                        char buf[8];
                        std::snprintf(buf, sizeof(buf), "\\u%04x", c);
                        out += buf;
                    }
                    else
                    {
                        out.push_back(static_cast<char>(c));
                    }
                    break;
            }
        }
        out.push_back('"');
    }

    inline void FlushLine(const std::string& line)
    {
        std::cout << line << '\n' << std::flush;
    }

    inline uint64_t MsToUs(float ms)
    {
        if (ms <= 0.0f) return 0;
        return static_cast<uint64_t>(std::llround(static_cast<double>(ms) * 1000.0));
    }

    inline void WriteOk()
    {
        FlushLine("{\"ok\":true}");
    }

    inline void WriteFatal(std::string_view message)
    {
        std::string out = "{\"ok\":false,\"fatal\":";
        WriteEscaped(out, message);
        out += '}';
        FlushLine(out);
    }

    inline void WriteStage(float timeMs, const std::vector<ErrorInfo>& errors)
    {
        std::string out = "{\"ok\":true,\"us\":";
        out += std::to_string(MsToUs(timeMs));
        out += ",\"errors\":[";
        for (size_t i = 0; i < errors.size(); ++i)
        {
            if (i > 0) out.push_back(',');
            out += "{\"line\":";
            out += std::to_string(errors[i].line);
            out += ",\"col\":";
            out += std::to_string(errors[i].col);
            out += ",\"msg\":";
            WriteEscaped(out, errors[i].message);
            out.push_back('}');
        }
        out += "]}";
        FlushLine(out);
    }

    inline void WriteInspectText(float timeMs, std::string_view data)
    {
        std::string out = "{\"ok\":true,\"us\":";
        out += std::to_string(MsToUs(timeMs));
        out += ",\"data\":";
        WriteEscaped(out, data);
        out.push_back('}');
        FlushLine(out);
    }

    inline void WriteInspectVm(bool trapped, std::string_view trapMessage, const std::vector<uint64_t>& regs)
    {
        std::string out = "{\"ok\":true,\"trapped\":";
        out += (trapped ? "true" : "false");
        out += ",\"trap\":";
        WriteEscaped(out, trapMessage);
        out += ",\"regs\":[";
        for (size_t i = 0; i < regs.size(); ++i)
        {
            if (i > 0) out.push_back(',');
            out += std::to_string(regs[i]);
        }
        out += "]}";
        FlushLine(out);
    }

} // namespace JsonWriter
