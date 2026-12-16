#include "JsonWriter.h"
#include "Session.h"

#include <charconv>
#include <cstddef>
#include <iostream>
#include <optional>
#include <sstream>
#include <string>

#ifdef _WIN32
    #include <cstdio>
    #include <fcntl.h>
    #include <io.h>
#endif

int main()
{
#ifdef _WIN32
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
#endif
    std::ios::sync_with_stdio(false);
    std::cin.tie(nullptr);

    std::optional<Session> session;
    std::string line;

    while (std::getline(std::cin, line))
    {
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        if (line.empty())
            continue;

        std::istringstream iss(line);
        std::string cmd;
        iss >> cmd;

        if (cmd == "BEGIN")
        {
            session.emplace();
            JsonWriter::WriteOk();
        }
        else if (cmd == "END")
        {
            session.reset();
            JsonWriter::WriteOk();
        }
        else if (cmd == "QUIT")
        {
            session.reset();
            JsonWriter::WriteOk();
            break;
        }
        else if (cmd == "LOAD")
        {
            std::string kind;
            std::string lenStr;
            if (!(iss >> kind >> lenStr))
            {
                JsonWriter::WriteFatal("Usage: LOAD <source|asm> <byte_len>");
                continue;
            }

            size_t byteLen = 0;
            auto [ptr, ec] = std::from_chars(lenStr.data(), lenStr.data() + lenStr.size(), byteLen);
            if (ec != std::errc{} || ptr != lenStr.data() + lenStr.size())
            {
                JsonWriter::WriteFatal("Invalid byte length in LOAD: " + lenStr);
                continue;
            }

            std::string payload(byteLen, '\0');
            if (byteLen > 0)
            {
                std::cin.read(payload.data(), static_cast<std::streamsize>(byteLen));
                if (static_cast<size_t>(std::cin.gcount()) != byteLen)
                {
                    JsonWriter::WriteFatal("Unexpected EOF while reading LOAD payload");
                    break;
                }
            }

            if (!session.has_value())
            {
                JsonWriter::WriteFatal("No active session (call BEGIN first)");
                continue;
            }

            std::string fatal;
            if (!session->Load(kind, std::move(payload), fatal))
                JsonWriter::WriteFatal(fatal);
            else
                JsonWriter::WriteOk();
        }
        else if (cmd == "STAGE")
        {
            std::string stageName;
            if (!(iss >> stageName))
            {
                JsonWriter::WriteFatal("Usage: STAGE <name>");
                continue;
            }
            if (!session.has_value())
            {
                JsonWriter::WriteFatal("No active session (call BEGIN first)");
                continue;
            }

            auto reply = session->RunStage(stageName);
            if (!reply.ok)
                JsonWriter::WriteFatal(reply.fatal);
            else
                JsonWriter::WriteStage(reply.timeUs, reply.errors);
        }
        else if (cmd == "INSPECT")
        {
            std::string target;
            if (!(iss >> target))
            {
                JsonWriter::WriteFatal("Usage: INSPECT <ast|types|disasm|vm>");
                continue;
            }
            if (!session.has_value())
            {
                JsonWriter::WriteFatal("No active session (call BEGIN first)");
                continue;
            }

            auto reply = session->Inspect(target);
            if (!reply.ok)
                JsonWriter::WriteFatal(reply.fatal);
            else if (reply.isVm)
                JsonWriter::WriteInspectVm(reply.trapped, reply.trapMessage, reply.regs);
            else
                JsonWriter::WriteInspectText(reply.timeUs, reply.data);
        }
        else
        {
            JsonWriter::WriteFatal("Unknown command: " + cmd);
        }
    }

    return 0;
}
