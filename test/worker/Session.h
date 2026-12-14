#pragma once

#include "Steps/AstStep.h"
#include "Steps/CompileStep.h"
#include "Steps/LowerStep.h"
#include "Steps/StepUtils.h"
#include "Steps/TypeCheckerStep.h"
#include "Steps/VmStep.h"

#include "Zenith/Core/Base.h"
#include "Zenith/VM/Proto.h"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

class Session
{
public:
    enum class InputKind
    {
        None,
        Source,
        Asm,
    };

    struct StageReply
    {
        bool ok = false;
        float timeMs = 0.0f;
        std::vector<ErrorInfo> errors;
        std::string fatal;
    };

    struct InspectReply
    {
        bool ok = false;
        bool isVm = false;
        float timeMs = 0.0f;
        std::string data;
        bool trapped = false;
        std::string trapMessage;
        std::vector<uint64_t> regs;
        std::string fatal;
    };

    bool Load(std::string_view kindStr, std::string payload, std::string& outFatal);
    StageReply RunStage(std::string_view stageName);
    InspectReply Inspect(std::string_view target);

private:
    InputKind m_Kind = InputKind::None;
    std::string m_Input;

    AstStep m_AstStep;
    TypeCheckerStep m_TypeCheckerStep;
    LowerStep m_LowerStep;
    CompileStep m_CompileStep;
    VmStep m_VmStep;

    bool m_HasAst = false;
    bool m_HasTypedAst = false;
    bool m_HasLoweredAst = false;
    Zenith::AstView m_Ast{};

    Zenith::Ref<const Zenith::Module> m_Module;

    bool m_HasVmResult = false;
    VmStep::ExecResult m_VmResult;
};
