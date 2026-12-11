#pragma once

#include <cstddef>
#include <cstdint>

namespace recorder
{
	struct FormHeader
	{
		std::uintptr_t vtable;
		std::uint32_t id;
	};

	// Copy the header before trusting its contents. The registry must still own this address.
	template <class CopyHeader, class Lookup>
	auto RegisteredForm(const void* a_raw, std::uintptr_t a_rdata, std::size_t a_rdataSize,
		CopyHeader a_copyHeader, Lookup a_lookup) -> decltype(a_lookup(std::uint32_t{}))
	{
		if (!a_raw || (reinterpret_cast<std::uintptr_t>(a_raw) & 7u) != 0) {
			return nullptr;
		}
		const auto header = a_copyHeader(a_raw);
		if (!header || (header->vtable & 7u) != 0 || header->vtable < a_rdata ||
			header->vtable - a_rdata >= a_rdataSize || !header->id) {
			return nullptr;
		}
		auto* form = a_lookup(header->id);
		return form == a_raw ? form : nullptr;
	}

	template <class T, class Lookup>
	const T* CheckedForm(const void* a_raw, Lookup a_liveForm)
	{
		const auto* form = a_liveForm(a_raw);
		return form && form->Is(T::FORMTYPE) ? form->template As<T>() : nullptr;
	}

	// Let the form report whether it is a reference after confirming its registry address.
	template <class Lookup>
	auto CheckedReferenceForm(const void* a_raw, Lookup a_liveForm)
	{
		const auto* form = a_liveForm(a_raw);
		return form ? form->AsReference() : nullptr;
	}
}
