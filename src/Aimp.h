#pragma once

#include <atomic>
#include <string>
#include <string_view>

#include <windows.h>
#include <unknwn.h>
#include <wrl/client.h>

#include "apiCore.h"
#include "apiObjects.h"

// Reference counting for objects handed to AIMP. They start with one reference, the creator's.
class ComBase {
public:
    virtual ~ComBase() = default;

    ULONG AddRefImpl() { return ++refCount_; }
    ULONG ReleaseImpl() {
        const ULONG value = --refCount_;
        if (value == 0) {
            delete this;
        }
        return value;
    }

private:
    std::atomic<ULONG> refCount_{1};
};

// IUnknown for an object that implements a single AIMP interface.
template <typename Interface>
class ComObject : public Interface, public ComBase {
public:
    explicit ComObject(REFIID iid) : iid_(iid) {}

    HRESULT WINAPI QueryInterface(REFIID riid, void** object) override {
        if (!object) {
            return E_POINTER;
        }
        if (riid == IID_IUnknown || riid == iid_) {
            *object = static_cast<Interface*>(this);
            AddRef();
            return S_OK;
        }
        *object = nullptr;
        return E_NOINTERFACE;
    }
    ULONG WINAPI AddRef() override { return AddRefImpl(); }
    ULONG WINAPI Release() override { return ReleaseImpl(); }

private:
    REFIID iid_;
};

// AIMP objects are reference-counted COM objects; ComPtr releases them when it goes out of scope.
using Microsoft::WRL::ComPtr;

// The interface `iid` of an object, or null. AIMP's interfaces carry no __uuidof, so ComPtr::As cannot be used.
template <typename T>
ComPtr<T> As(IUnknown* object, REFIID iid) {
    ComPtr<T> result;
    if (!object || FAILED(object->QueryInterface(iid, &result))) {
        result.Detach(); // whatever a failed call left there is not ours
    }
    return result;
}

// A new AIMP object, or null.
template <typename T>
ComPtr<T> Create(IAIMPCore* core, REFIID iid) {
    ComPtr<T> result;
    if (!core || FAILED(core->CreateObject(iid, &result))) {
        result.Detach();
    }
    return result;
}

inline ComPtr<IAIMPString> MakeAimpString(IAIMPCore* core, std::wstring_view value) {
    auto result = Create<IAIMPString>(core, IID_IAIMPString);
    if (result) {
        result->SetData(const_cast<TChar*>(value.data()), static_cast<int>(value.size()));
    }
    return result;
}

inline std::wstring FromAimpString(IAIMPString* value) {
    if (!value || !value->GetData() || value->GetLength() <= 0) {
        return {};
    }
    return std::wstring(value->GetData(), value->GetData() + value->GetLength());
}

// A string property of a file, playlist item, menu item, field..., or empty.
inline std::wstring PropertyString(IAIMPPropertyList* list, int propertyId) {
    ComPtr<IAIMPString> value;
    if (!list || FAILED(list->GetValueAsObject(propertyId, IID_IAIMPString, &value))) {
        value.Detach();
    }
    return FromAimpString(value.Get());
}

inline void SetPropertyString(IAIMPCore* core, IAIMPPropertyList* list, int propertyId, std::wstring_view value) {
    if (const auto text = MakeAimpString(core, value)) {
        list->SetValueAsObject(propertyId, text.Get());
    }
}
