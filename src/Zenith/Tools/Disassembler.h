#pragma once

#include <cstdint>
#include <iosfwd>
#include <string>

namespace Zenith {

    class Module;

    class Disassembler
    {
    public:
        Disassembler() = delete;

        static void Disassemble(const Module& module, std::ostream& os);
        static std::string Disassemble(const Module& module);
        static void DisassembleProto(const Module& module, uint16_t proto_id,
                                     std::ostream& os);
    };

}
