#pragma once

#include "Zenith/Compiler/Ast.h"

#include <string>

namespace Zenith {

    class Dumper
    {
    public:
        Dumper() = delete;

        static std::string DumpAst(AstView ast, bool include_types = false);
    };

}
