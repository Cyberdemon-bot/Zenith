#include "VmStep.h"

#include "Zenith/Core/ProfileTimer.h"
#include "Zenith/Tools/Assembler.h"
#include "Zenith/VM/Executor.h"

#include <sstream>

using namespace Zenith;

namespace {

    bool HasCodeOrDirective(const std::string& block)
    {
        for (const auto& raw : StepUtils::SplitLines(block))
        {
            std::string trimmed = StepUtils::Trim(raw);
            if (trimmed.empty() || trimmed.starts_with(";") || trimmed.starts_with("//")) continue;
            return true;
        }
        return false;
    }

    std::vector<std::string> SplitProtos(std::string_view asmSource)
    {
        std::vector<std::string> blocks;
        std::string current;
        bool hasExplicitProto = false;

        std::istringstream ss{ std::string(asmSource) };
        std::string line;
        while (std::getline(ss, line))
        {
            std::string trimmed = StepUtils::Trim(line);
            if (trimmed.starts_with(".proto"))
            {
                if (hasExplicitProto || HasCodeOrDirective(current))
                {
                    blocks.push_back(current);
                    current.clear();
                }
                else
                {
                    current.clear();
                }
                hasExplicitProto = true;
                continue;
            }
            current += line + "\n";
        }
        if (HasCodeOrDirective(current) || blocks.empty())
            blocks.push_back(current);

        return blocks;
    }

} // namespace

VmStep::AssembleResult VmStep::Assemble(std::string_view asmSource)
{
    AssembleResult res;
    auto protoBlocks = SplitProtos(asmSource);
    auto mod = CreateRef<Module>();
    uint16_t entryId = 0;

    {
        ZN_PROFILE_SCOPE(&res.timeMs);
        for (size_t i = 0; i < protoBlocks.size(); ++i)
        {
            ProtoBuilder builder;
            std::string err;
            if (!Assembler::Assemble(builder, protoBlocks[i], &err))
            {
                res.success = false;
                res.errorMessage = "Assembler error (Proto #" + std::to_string(i) + "): " + err;
                return res;
            }
            entryId = mod->Add(builder);
        }
        mod->SetEntry(entryId);
        mod->Freeze();
    }

    res.module = std::move(mod);
    res.success = true;
    return res;
}

VmStep::ExecResult VmStep::Execute(const Ref<const Module>& module)
{
    ExecResult res;
    if (!module || !module->HasEntry())
    {
        res.success = false;
        res.errorMessage = "VM execution error: no entry proto in module";
        return res;
    }

    uint16_t entryId = module->GetEntry();
    uint8_t entryMaxRegs = module->GetProto(entryId).MaxRegs;

    m_State.Reset();
    m_State.SetModule(module);
    m_State.Prepare(entryId);

    bool ok = true;
    try
    {
        ZN_PROFILE_SCOPE(&res.timeMs);
        ok = Executor::Execute(m_State);
    }
    catch (const std::exception& e)
    {
        res.success = false;
        res.errorMessage = "VM execution exception: " + std::string(e.what());
        return res;
    }

    if (!ok)
    {
        const RuntimeError& err = m_State.GetError();
        std::ostringstream trapOut;
        trapOut << "TRAP: " << RuntimeErrorToString(err.code)
                << " at Proto#" << err.proto_id << "[" << err.pc << "]";
        res.trapped = true;
        res.trapMessage = trapOut.str();
        res.success = true;
        return res;
    }

    res.regs.resize(entryMaxRegs);
    for (uint8_t i = 0; i < entryMaxRegs; ++i)
        res.regs[i] = m_State.Reg(i).u64;

    res.success = true;
    return res;
}
