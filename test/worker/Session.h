#pragma once

#include "JsonWriter.h"

#include "Zenith/Compiler/Ast.h"
#include "Zenith/Compiler/CodeGen.h"
#include "Zenith/Compiler/Lowerer.h"
#include "Zenith/Compiler/Parser.h"
#include "Zenith/Compiler/TypeChecker.h"
#include "Zenith/Core/Base.h"
#include "Zenith/VM/Proto.h"
#include "Zenith/VM/State.h"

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
        uint64_t timeUs = 0;
        std::vector<ErrorInfo> errors;
        std::string fatal;
    };

    struct InspectReply
    {
        bool ok = false;
        bool isVm = false;
        uint64_t timeUs = 0;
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
    struct VmResult
    {
        bool trapped = false;
        std::string trapMessage;
        std::vector<uint64_t> regs;
    };

    InputKind m_Kind = InputKind::None;
    std::string m_Input;

    Zenith::Parser m_Parser;
    Zenith::TypeChecker m_Checker;
    Zenith::Lowerer m_Lowerer;
    Zenith::CodeGen m_CodeGen;
    Zenith::State m_State;

    bool m_HasAst = false;
    bool m_HasTypedAst = false;
    bool m_HasLoweredAst = false;
    Zenith::AstView m_Ast{};

    Zenith::Ref<const Zenith::Module> m_Module;

    bool m_HasVmResult = false;
    VmResult m_VmResult;
};
