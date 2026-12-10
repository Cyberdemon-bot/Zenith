#include "LowerStep.h"

#include "Zenith/Core/ProfileTimer.h"

LowerStep::Result LowerStep::Run(Zenith::AstView ast)
{
    Result res;
    {
        ZN_PROFILE_SCOPE(&res.timeMs);
        res.ast = m_Lowerer.Lower(ast);
    }
    return res;
}
