#pragma once

#include "Zenith/Compiler/Lowerer.h"

class LowerStep
{
public:
    struct Result
    {
        Zenith::AstView ast{};
        float timeMs = 0.0f;
    };

    Result Run(Zenith::AstView ast);

private:
    Zenith::Lowerer m_Lowerer;
};
