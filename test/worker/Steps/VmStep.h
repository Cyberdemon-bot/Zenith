#pragma once

#include "StepUtils.h"

#include "Zenith/Core/Base.h"
#include "Zenith/VM/Proto.h"
#include "Zenith/VM/State.h"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

class VmStep
{
public:
    struct AssembleResult
    {
        Zenith::Ref<const Zenith::Module> module;
        std::string errorMessage;
        bool success = false;
        float timeMs = 0.0f;
    };

    struct ExecResult
    {
        std::vector<uint64_t> regs;
        std::string trapMessage;
        std::string errorMessage;
        bool trapped = false;
        bool success = false;
        float timeMs = 0.0f;
    };

    AssembleResult Assemble(std::string_view asmSource);
    ExecResult Execute(const Zenith::Ref<const Zenith::Module>& module);

private:
    Zenith::State m_State;
};
