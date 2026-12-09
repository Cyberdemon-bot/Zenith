#pragma once

#include "Zenith/Compiler/Ast.h"

#include <cstdint>
#include <vector>

namespace Zenith {

    enum class LoweringKind : uint8_t
    {
        None = 0,
        Intrinsic,
        ShortCircuit,
        StructuralEq,
    };

    class Lowerer
    {
    public:
        Lowerer() = default;

        void Clear();
        AstView Lower(AstView ast);

    private:
        std::vector<LoweringKind> m_Lowerings;
    };

}
