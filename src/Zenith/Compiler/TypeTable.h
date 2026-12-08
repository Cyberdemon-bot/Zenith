#pragma once

#include <cstdint>
#include <span>
#include <vector>
#include "Zenith/Compiler/CTType.h"

namespace Zenith {
    class TypeTable
    {
    public:
        TypeTable() = default;

        CTType InternTuple(std::span<const CTType> tuple);
        std::span<const CTType> GetTuple(CTType type) const;
        
        void Clear();
        size_t TupleCount() const;
        uint16_t SlotCount(CTType type) const;

        //TODO: support Struct
    private:
        void Rehash(size_t new_cap);

        struct TupleInfo
        {
            uint64_t hash;
            uint32_t start, count;
        };

        std::vector<CTType> m_Elems;
        std::vector<uint32_t> m_Buckets;
        std::vector<TupleInfo> m_Tuples;
    };
}
