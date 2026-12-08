#include "GameData.h"
#include "Text.h"

#include <cmath>
#include <cstring>

namespace recorder::plugin
{
	std::string Key(const RE::TESForm& a_form)
	{
		const auto id = a_form.GetFormID();
		if (static_cast<const RE::TESForm*>(RE::PlayerCharacter::GetSingleton()) == &a_form) {
			return "player";
		}
		if (a_form.IsDynamicForm()) {
			return std::format("dyn:{:08X}", id);
		}
		const auto* file = a_form.GetFile(0);
		if (!file) {
			return std::format("id:{:08X}", id);
		}
		return std::format("{}:{:X}", probe::text::KeyText(CopyText(file->fileName, sizeof(file->fileName))),
			a_form.GetLocalFormID());
	}

	std::string CopyText(const char* a_pointer, std::size_t a_limit)
	{
		std::string text;
		const auto read = probe::text::CopyCString(a_pointer, a_limit, text);
		if (read == probe::text::Read::unreadable || read == probe::text::Read::unterminated) {
			return {};
		}
		if (read == probe::text::Read::tooLong) {
			text.resize(probe::text::WithoutCutSequence(text).size());
		}
		return text;
	}

	std::string RawValue(std::uintptr_t a_value)
	{
		return std::format("0x{:x}", a_value);
	}

	const char* StringAddress(const RE::BSFixedString& a_text) noexcept
	{
		// Event strings can outlive their pool entry. Copy only the stored address before reading it.
		static_assert(std::is_standard_layout_v<RE::BSFixedString>);
		static_assert(sizeof(RE::BSFixedString) == sizeof(const char*));
		const char* data = nullptr;
		std::memcpy(&data, &a_text, sizeof(data));
		return data;
	}

	std::string CopyText(const RE::BSFixedString& a_text, std::size_t a_limit)
	{
		return CopyText(StringAddress(a_text), a_limit);
	}

	const RE::TESForm* LiveForm(const void* a_pointer)
	{
		static_assert(sizeof(RE::TESForm) == 0x20);
		static_assert(offsetof(RE::TESForm, formID) == 0x14);
		if (!a_pointer || (reinterpret_cast<std::uintptr_t>(a_pointer) & 7u) != 0) {
			return nullptr;
		}
		std::array<std::byte, sizeof(RE::TESForm)> header;
		if (!probe::text::CopyExact(a_pointer, header.data(), header.size())) {
			return nullptr;
		}
		std::uintptr_t vtable = 0;
		std::memcpy(&vtable, header.data(), sizeof(vtable));
		const auto rdata = REL::Module::get().segment(REL::Segment::rdata);
		if ((vtable & 7u) != 0 || vtable < rdata.address() || vtable - rdata.address() >= rdata.size()) {
			return nullptr;
		}
		RE::FormID id = 0;
		std::memcpy(&id, header.data() + offsetof(RE::TESForm, formID), sizeof(id));
		const auto* live = id ? RE::TESForm::LookupByID(id) : nullptr;
		return live == a_pointer ? live : nullptr;
	}

	std::string Entity(const RE::TESForm& a_form)
	{
		auto key = Key(a_form);
		if (const auto* actor = a_form.As<RE::Actor>(); actor && key != "player") {
			if (const auto* base = actor->GetActorBase()) {
				key = std::format("ref={};base={}", key, Key(*base));
			}
		}
		const auto* ref = a_form.AsReference();
		return Object{}.Text("key", key).Text("name", CopyText(ref ? ref->GetName() : a_form.GetName())).Finish();
	}

	double GameDays()
	{
		const auto* calendar = RE::Calendar::GetSingleton();
		return calendar ? calendar->GetDaysPassed() : 0.0;
	}

	Object& Object::Raw(std::string_view a_key, std::string_view a_json)
	{
		if (_json.size() > 1) {
			_json += ',';
		}
		_json += Quote(a_key);
		_json += ':';
		_json += a_json;
		return *this;
	}

	Object& Object::Text(std::string_view a_key, std::string_view a_value)
	{
		return Raw(a_key, Quote(a_value));
	}

	Object& Object::RawPointer(std::string_view a_key, const void* a_pointer)
	{
		if (a_pointer) {
			Text(std::string(a_key) + "Raw", RawValue(reinterpret_cast<std::uintptr_t>(a_pointer)));
		}
		return *this;
	}

	Object& Object::Form(std::string_view a_key, const RE::TESForm* a_form, const void* a_pointer)
	{
		return a_form ? Raw(a_key, Entity(*a_form)) : RawPointer(a_key, a_pointer);
	}

	Object& Object::Flag(std::string_view a_key, bool a_value)
	{
		return Raw(a_key, a_value ? "true" : "false");
	}

	Object& Object::Number(std::string_view a_key, double a_value)
	{
		return Raw(a_key, std::isfinite(a_value) ? std::format("{}", a_value) : "null");
	}

	std::string Object::Finish()
	{
		_json += '}';
		return std::move(_json);
	}
}
