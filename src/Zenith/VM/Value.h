#pragma once

#include "Zenith/Core/Base.h"

#include <bit>
#include <cstdint>
#include <type_traits>

namespace Zenith {

    enum class Type : uint8_t 
    {
        U32, I32, F32,
        U64, I64, F64,
        REF,

        None, Count
    };

    constexpr uint32_t TYPE_COUNT = static_cast<uint32_t>(Type::Count);

    struct Value 
    {
        uint64_t u64 = 0;

        constexpr Value() noexcept = default;
        constexpr explicit Value(uint64_t raw) noexcept : u64(raw) {}

        template<Type T>
        constexpr auto GetAs() const noexcept 
        {  
            if      constexpr (T == Type::U32) return static_cast<uint32_t>(u64);
            else if constexpr (T == Type::I32) return std::bit_cast<int32_t>(static_cast<uint32_t>(u64));
            else if constexpr (T == Type::F32) return std::bit_cast<float>(static_cast<uint32_t>(u64));
            else if constexpr (T == Type::U64) return u64;
            else if constexpr (T == Type::I64) return std::bit_cast<int64_t>(u64);
            else if constexpr (T == Type::F64) return std::bit_cast<double>(u64);
            else if constexpr (T == Type::REF) return static_cast<uintptr_t>(u64);
            else static_assert(always_false_v<T>, "Unsupported Value Type");
        }

        // 32-bit writes zero-extend into u64 so Jz/Jnz/LNot can uniformly test u64 == 0.
        template<Type T, typename V>
        constexpr void SetAs(V val) noexcept 
        {
            if constexpr (T == Type::U32) 
            {
                u64 = static_cast<uint32_t>(val);
            } 
            else if constexpr (T == Type::I32) 
            {
                u64 = std::bit_cast<uint32_t>(static_cast<int32_t>(val));
            } 
            else if constexpr (T == Type::F32) 
            {
                u64 = std::bit_cast<uint32_t>(static_cast<float>(val));
            } 
            else if constexpr (T == Type::U64 || T == Type::REF) 
            {
                u64 = static_cast<uint64_t>(val);
            } 
            else if constexpr (T == Type::I64) 
            {
                u64 = std::bit_cast<uint64_t>(static_cast<int64_t>(val));
            } 
            else if constexpr (T == Type::F64) 
            {
                u64 = std::bit_cast<uint64_t>(static_cast<double>(val));
            } 
            else 
            {
                static_assert(always_false_v<T>, "Unsupported Value Type");
            }
        }
    };

    static_assert(sizeof(Value)  == 8, "Value must be exactly 8 bytes");
    static_assert(alignof(Value) == 8, "Value must be 8-byte aligned");
    static_assert(std::is_trivially_copyable_v<Value>, "Value must be trivially copyable");
}