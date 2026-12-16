#include "Session.h"

#include "Zenith/Compiler/Diagnostic.h"
#include "Zenith/Tools/Assembler.h"
#include "Zenith/Tools/Disassembler.h"
#include "Zenith/Tools/Dumper.h"
#include "Zenith/VM/Executor.h"

#include <chrono>
#include <sstream>
#include <utility>

namespace {

    using Clock = std::chrono::steady_clock;

    uint64_t ElapsedUs(Clock::time_point start)
    {
        return static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - start).count());
    }

    std::string TrimTrailingWhitespace(std::string s)
    {
        while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ' || s.back() == '\t'))
            s.pop_back();
        return s;
    }

    std::vector<ErrorInfo> CollectDiagnostics(
        Zenith::AstView ast,
        std::span<const Zenith::Diagnostic> diagnostics)
    {
        std::vector<ErrorInfo> out;
        out.reserve(diagnostics.size());
        for (const auto& diag : diagnostics)
        {
            uint32_t line = 0, col = 0;
            if (!ast.tokens.empty())
            {
                uint32_t tok = diag.token;
                if (tok >= ast.tokens.size())
                    tok = static_cast<uint32_t>(ast.tokens.size()) - 1;
                line = ast.tokens[tok].line;
                col = ast.tokens[tok].column;
            }
            out.push_back({ line, col, Zenith::FormatDiagnostic(diag, ast.types) });
        }
        return out;
    }

} // namespace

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
        auto t0 = Clock::now();
        m_Ast = m_Parser.ParseProgram(m_Input);
        reply.timeUs = ElapsedUs(t0);
        m_HasAst = true;
        m_HasTypedAst = false;
        m_HasLoweredAst = false;
        reply.ok = true;
        reply.errors = CollectDiagnostics(m_Ast, m_Parser.Diagnostics());
        return reply;
    }

    if (stageName == "TypeCheck")
    {
        if (!m_HasAst)
        {
            reply.fatal = "Stage TypeCheck requires AST from Parse";
            return reply;
        }
        auto t0 = Clock::now();
        m_Ast = m_Checker.Validate(m_Ast);
        reply.timeUs = ElapsedUs(t0);
        m_HasTypedAst = true;
        m_HasLoweredAst = false;
        reply.ok = true;
        reply.errors = CollectDiagnostics(m_Ast, m_Checker.Diagnostics());
        return reply;
    }

    if (stageName == "Lower")
    {
        if (!m_HasTypedAst)
        {
            reply.fatal = "Stage Lower requires TypedAST from TypeCheck";
            return reply;
        }
        auto t0 = Clock::now();
        m_Ast = m_Lowerer.Lower(m_Ast);
        reply.timeUs = ElapsedUs(t0);
        m_HasLoweredAst = true;
        reply.ok = true;
        return reply;
    }

    if (stageName == "CodeGen")
    {
        if (!m_HasLoweredAst)
        {
            reply.fatal = "Stage CodeGen requires LoweredAST from Lower";
            return reply;
        }
        auto mod = Zenith::CreateRef<Zenith::Module>();
        auto t0 = Clock::now();
        bool ok = m_CodeGen.Generate(m_Ast, *mod);
        reply.timeUs = ElapsedUs(t0);
        bool hasErrors = !ok || m_CodeGen.HasErrors();
        if (!hasErrors)
            m_Module = std::move(mod);
        reply.ok = true;
        reply.errors = CollectDiagnostics(m_Ast, m_CodeGen.Diagnostics());
        return reply;
    }

    if (stageName == "Assemble")
    {
        if (m_Kind != InputKind::Asm)
        {
            reply.fatal = "Stage Assemble requires loaded 'asm' input";
            return reply;
        }
        auto mod = Zenith::CreateRef<Zenith::Module>();
        std::string err;
        auto t0 = Clock::now();
        bool ok = Zenith::Assembler::Assemble(*mod, m_Input, &err);
        reply.timeUs = ElapsedUs(t0);
        if (!ok)
        {
            reply.fatal = "Assembler error (" + err + ")";
            return reply;
        }
        m_Module = std::move(mod);
        reply.ok = true;
        return reply;
    }

    if (stageName == "Execute")
    {
        if (!m_Module || !m_Module->HasEntry())
        {
            reply.fatal = "Stage Execute requires compiled or assembled Module with entry proto";
            return reply;
        }
        uint16_t entryId = m_Module->GetEntry();
        uint8_t entryMaxRegs = m_Module->GetProto(entryId).MaxRegs;

        m_State.Reset();
        m_State.SetModule(m_Module);
        m_State.Prepare(entryId);

        auto t0 = Clock::now();
        bool ok = Zenith::Executor::Execute(m_State);
        reply.timeUs = ElapsedUs(t0);

        m_VmResult = {};
        if (!ok)
        {
            const Zenith::RuntimeError& err = m_State.GetError();
            std::ostringstream trapOut;
            trapOut << "TRAP: " << Zenith::RuntimeErrorToString(err.code)
                    << " at Proto#" << err.proto_id << "[" << err.pc << "]";
            m_VmResult.trapped = true;
            m_VmResult.trapMessage = trapOut.str();
        }
        else
        {
            m_VmResult.regs.resize(entryMaxRegs);
            for (uint8_t i = 0; i < entryMaxRegs; ++i)
                m_VmResult.regs[i] = m_State.Reg(i).u64;
        }

        m_HasVmResult = true;
        reply.ok = true;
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
        auto t0 = Clock::now();
        reply.data = Zenith::Dumper::DumpAst(m_Ast, false);
        reply.timeUs = ElapsedUs(t0);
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
        auto t0 = Clock::now();
        reply.data = Zenith::Dumper::DumpAst(m_Ast, true);
        reply.timeUs = ElapsedUs(t0);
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
        auto t0 = Clock::now();
        reply.data = TrimTrailingWhitespace(Zenith::Disassembler::Disassemble(*m_Module));
        reply.timeUs = ElapsedUs(t0);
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
