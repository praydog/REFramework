#pragma once

#include "UnifiedObject.hpp"
#include "TypeDefinition.hpp"

namespace REFrameworkNET {
public ref class ValueType : public UnifiedObject {
public:
    ValueType(TypeDefinition^ t) 
    {
        // Allocate on the Pinned Object Heap so Ptr()/GetAddress() remains valid across GC compaction.
        m_data = System::GC::AllocateArray<uint8_t>(static_cast<int32_t>(t->ValueTypeSize), true);
        m_type = t;
    }

    /// <returns>The type of the object</returns>
    virtual TypeDefinition^ GetTypeDefinition() override {
        return m_type;
    }

    /// <returns>The address of the object as a void* pointer</returns>
    virtual void* Ptr() override {
        // m_data lives on the Pinned Object Heap, so this address stays fixed for its lifetime.
        pin_ptr<uint8_t> data = &m_data[0];
        return data;
    }

    /// <returns>The address of the object</returns>
    virtual uintptr_t GetAddress() override  {
        return (uintptr_t)Ptr();
    }

    virtual void AddProxy(System::Type^ type, IProxy^ proxy) override {
        // Nothing, don't bother
    }

    generic <typename T>
    virtual T As() override;

    generic <typename T>
    where T : ref class
    static T New();

private:
    array<uint8_t>^ m_data{};
    TypeDefinition^ m_type{};
};
}