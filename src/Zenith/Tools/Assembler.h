#pragma once

#include <string>
#include <string_view>

namespace Zenith {

    class Module;
    class ProtoBuilder;

    class Assembler
    {
    public:
        Assembler() = delete;

        static bool Assemble(Module& out, std::string_view source,
                             std::string* outError = nullptr);
        static bool AssembleProto(ProtoBuilder& builder, std::string_view source,
                                  std::string* outError = nullptr);
    };

}
