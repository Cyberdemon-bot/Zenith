#pragma once

#include "Zenith/Core/Base.h"
#include "Zenith/Compiler/CTType.h"
#include "Zenith/Compiler/Node.h"
#include "Zenith/Compiler/Token.h"

#include <cstdint>
#include <span>
#include <string_view>

namespace Zenith {

    class SignatureTable;
    class TypeTable;
    enum class LoweringKind : uint8_t;

    struct AstView
    {
        // Parser
        std::string_view source;
        std::span<const Node> nodes;
        std::span<const Token> tokens;
        std::span<const uint32_t> extra;
        uint32_t root = ERROR_NODE;

        // TypeChecker
        std::span<const CTType> node_types;
        std::span<const uint32_t> jump_targets;
        const SignatureTable* signatures = nullptr;
        const TypeTable* types = nullptr;
        uint16_t main_proto_id = INVALID_PROTO;

        // Lowerer
        std::span<const LoweringKind> lowerings;
    };

}
