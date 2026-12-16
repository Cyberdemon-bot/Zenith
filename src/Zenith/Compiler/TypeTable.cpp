#include <algorithm>
#include <limits>
#include "Zenith/Core/Base.h"
#include "Zenith/Core/Assert.h"
#include "Zenith/Compiler/CTType.h"
#include "Zenith/Compiler/Utils.h"
#include "Zenith/Compiler/TypeTable.h"

namespace Zenith {

    void TypeTable::Clear()
    {
        m_Elems.clear();
        m_Tuples.clear();
        std::fill(m_Buckets.begin(), m_Buckets.end(), EMPTY_BUCKET);
    }

    CTType TypeTable::InternTuple(std::span<const CTType> tuple)
    {
        if (tuple.empty()) return CTType::Unit();
        uint64_t h = Utils::HashTypes(tuple);

        if (m_Buckets.empty()) Rehash(INITIAL_BUCKETS);
        if ((m_Tuples.size() + 1) * LOAD_FACTOR_DEN >= m_Buckets.size() * LOAD_FACTOR_NUM)
            Rehash(m_Buckets.size() * 2);

        size_t mask = m_Buckets.size() - 1;
        size_t slot = static_cast<size_t>(h) & mask;

        while (m_Buckets[slot] != EMPTY_BUCKET)
        {
            const TupleInfo& info = m_Tuples[m_Buckets[slot]];
            if (info.hash == h && info.count == tuple.size() &&
                std::equal(tuple.begin(), tuple.end(), m_Elems.begin() + info.start))
            {
                return CTType::Tuple(m_Buckets[slot]);
            }
            slot = (slot + 1) & mask;
        }

        uint32_t id = static_cast<uint32_t>(m_Tuples.size());
        uint32_t start = static_cast<uint32_t>(m_Elems.size());
        m_Elems.insert(m_Elems.end(), tuple.begin(), tuple.end());
        m_Tuples.push_back({ .hash = h, .start = start, .count = static_cast<uint32_t>(tuple.size()) });
        m_Buckets[slot] = id;

        return CTType::Tuple(id);
    }

    std::span<const CTType> TypeTable::GetTuple(CTType type) const
    {
        ZN_CORE_ASSERT(type.IsTuple(), "Expected tuple type");
        ZN_CORE_ASSERT(type.id < m_Tuples.size(), "Invalid tuple type id");
        const TupleInfo& info = m_Tuples[type.id];
        return { m_Elems.data() + info.start, info.count };
    }

    size_t TypeTable::TupleCount() const
    {
        return m_Tuples.size();
    }

    uint16_t TypeTable::SlotCount(CTType type) const
    {
        switch (type.kind)
        {
            case CTType::Kind::Error:
            case CTType::Kind::Unknown:
            case CTType::Kind::Var:
            case CTType::Kind::Unit:
                return 0;
            case CTType::Kind::Tuple:
            {
                uint32_t total = 0;
                for (CTType elem : GetTuple(type))
                {
                    total += SlotCount(elem);
                    if (total >= std::numeric_limits<uint16_t>::max())
                        return std::numeric_limits<uint16_t>::max();
                }
                return static_cast<uint16_t>(total);
            }
            default: return 1;
        }
    }

    
    void TypeTable::Rehash(size_t new_cap)
    {
        ZN_CORE_ASSERT(new_cap > 0 && (new_cap & (new_cap - 1)) == 0,
                       "Bucket capacity must be a power of two");        
        m_Buckets.assign(new_cap, EMPTY_BUCKET);
        const size_t mask = new_cap - 1;

        for (uint32_t id = 0; id < static_cast<uint32_t>(m_Tuples.size()); ++id)
        {
            size_t slot = static_cast<size_t>(m_Tuples[id].hash) & mask;
            while (m_Buckets[slot] != EMPTY_BUCKET)
                slot = (slot + 1) & mask;
            m_Buckets[slot] = id;
        }
    }
}
