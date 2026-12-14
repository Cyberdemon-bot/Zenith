#include "Session.h"

#include <utility>

bool Session::Load(std::string_view kindStr, std::string payload, std::string& outFatal)
{
    if (kindStr == "source")
    {
        m_Kind = InputKind::Source;
    }
    else if (kindStr == "asm")
    {
        m_Kind = InputKind::Asm;
    }
    else
    {
        outFatal = "Unsupported input kind: " + std::string(kindStr);
        return false;
    }

    m_Input = std::move(payload);
    m_HasAst = false;
    m_HasTypedAst = false;
    m_HasLoweredAst = false;
    m_Ast = {};
    m_Module.reset();
    m_HasVmResult = false;
    m_VmResult = {};
    return true;
}

Session::StageReply Session::RunStage(std::string_view stageName)
{
    StageReply reply;

    if (stageName == "Parse")
    {
        if (m_Kind != InputKind::Source)
        {
            reply.fatal = "Stage Parse requires loaded 'source' input";
            return reply;
        }
        auto res = m_AstStep.Run(m_Input);
        m_Ast = res.ast;
        m_HasAst = true;
        m_HasTypedAst = false;
        m_HasLoweredAst = false;
        reply.ok = true;
        reply.timeMs = res.timeMs;
        reply.errors = std::move(res.errors);
        return reply;
    }

    if (stageName == "TypeCheck")
    {
        if (!m_HasAst)
        {
            reply.fatal = "Stage TypeCheck requires AST from Parse";
            return reply;
        }
        auto res = m_TypeCheckerStep.Run(m_Ast);
        m_Ast = res.ast;
        m_HasTypedAst = true;
        m_HasLoweredAst = false;
        reply.ok = true;
        reply.timeMs = res.timeMs;
        reply.errors = std::move(res.errors);
        return reply;
    }

    if (stageName == "Lower")
    {
        if (!m_HasTypedAst)
        {
            reply.fatal = "Stage Lower requires TypedAST from TypeCheck";
            return reply;
        }
        auto res = m_LowerStep.Run(m_Ast);
        m_Ast = res.ast;
        m_HasLoweredAst = true;
        reply.ok = true;
        reply.timeMs = res.timeMs;
        return reply;
    }

    if (stageName == "CodeGen")
    {
        if (!m_HasLoweredAst)
        {
            reply.fatal = "Stage CodeGen requires LoweredAST from Lower";
            return reply;
        }
        auto res = m_CompileStep.Run(m_Ast);
        if (!res.hasErrors)
            m_Module = std::move(res.module);
        reply.ok = true;
        reply.timeMs = res.timeMs;
        reply.errors = std::move(res.errors);
        return reply;
    }

    if (stageName == "Assemble")
    {
        if (m_Kind != InputKind::Asm)
        {
            reply.fatal = "Stage Assemble requires loaded 'asm' input";
            return reply;
        }
        auto res = m_VmStep.Assemble(m_Input);
        if (!res.success)
        {
            reply.fatal = std::move(res.errorMessage);
            return reply;
        }
        m_Module = std::move(res.module);
        reply.ok = true;
        reply.timeMs = res.timeMs;
        return reply;
    }

    if (stageName == "Execute")
    {
        if (!m_Module)
        {
            reply.fatal = "Stage Execute requires compiled or assembled Module";
            return reply;
        }
        auto res = m_VmStep.Execute(m_Module);
        if (!res.success)
        {
            reply.fatal = std::move(res.errorMessage);
            return reply;
        }
        reply.ok = true;
        reply.timeMs = res.timeMs;
        m_VmResult = std::move(res);
        m_HasVmResult = true;
        return reply;
    }

    reply.fatal = "Unknown stage: " + std::string(stageName);
    return reply;
}

Session::InspectReply Session::Inspect(std::string_view target)
{
    InspectReply reply;

    if (target == "ast")
    {
        if (!m_HasAst)
        {
            reply.fatal = "Inspect ast requires AST artifact";
            return reply;
        }
        reply.data = AstStep::Dump(m_Ast, &reply.timeMs);
        reply.ok = true;
        return reply;
    }

    if (target == "types")
    {
        if (!m_HasTypedAst)
        {
            reply.fatal = "Inspect types requires TypedAST artifact";
            return reply;
        }
        reply.data = TypeCheckerStep::Dump(m_Ast, &reply.timeMs);
        reply.ok = true;
        return reply;
    }

    if (target == "disasm")
    {
        if (!m_Module)
        {
            reply.fatal = "Inspect disasm requires Module artifact";
            return reply;
        }
        reply.data = CompileStep::DumpDisasm(*m_Module, &reply.timeMs);
        reply.ok = true;
        return reply;
    }

    if (target == "vm")
    {
        if (!m_HasVmResult)
        {
            reply.fatal = "Inspect vm requires Execute result";
            return reply;
        }
        reply.ok = true;
        reply.isVm = true;
        reply.trapped = m_VmResult.trapped;
        reply.trapMessage = m_VmResult.trapMessage;
        reply.regs = m_VmResult.regs;
        return reply;
    }

    reply.fatal = "Unknown inspect target: " + std::string(target);
    return reply;
}
