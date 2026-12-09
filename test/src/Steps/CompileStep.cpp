#include "CompileStep.h"
#include "StepUtils.h"

#include "Zenith/Core/ProfileTimer.h"

CompileStep::Result CompileStep::Run(Zenith::AstView ast)
{
    Result res;
    auto mod = Zenith::CreateRef<Zenith::Module>();
    bool ok = false;
    {
        ZN_PROFILE_SCOPE(&res.timeMs);
        ast = m_Lowerer.Lower(ast);
        ok = m_CodeGen.Generate(ast, *mod);
    }
    res.hasErrors = !ok || m_CodeGen.HasErrors();
    res.errors = StepUtils::CollectDiagnostics(ast, m_CodeGen.Diagnostics());
    if (!res.hasErrors)
        res.module = std::move(mod);
    return res;
}

std::string CompileStep::DumpDisasm(const Zenith::Module& mod, float* outTimeMs)
{
    float elapsed = 0.0f;
    std::string dumped;
    {
        ZN_PROFILE_SCOPE(&elapsed);
        dumped = StepUtils::DumpDisasm(mod);
    }
    if (outTimeMs) *outTimeMs = elapsed;
    return dumped;
}
