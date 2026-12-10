#include "GameData.h"
#include "FormKey.h"
#include "Text.h"

#include <cmath>
#include <cstring>

namespace recorder::plugin
{
	std::string Key(const RE::TESForm& a_form)
	{
#if TN_MENU_TRACE
		MenuSubTimer format(&MenuTraceSignals::keyFormatNs);
#endif
		const auto id = a_form.GetFormID();
		if (static_cast<const RE::TESForm*>(RE::PlayerCharacter::GetSingleton()) == &a_form) {
			return "player";
		}
		if (a_form.IsDynamicForm()) {
			return FormKey("dyn", id, true);
		}
		const auto* file = a_form.GetFile(0);
		if (!file) {
			return FormKey("id", id, true);
		}
		// TESFile addresses and names stay valid until exit. Keep published prefixes alive
		// even during static teardown, when sinks can still read them.
		static auto& fileKeys = *new FileKeyCache<8192>;
		const auto localId = a_form.GetLocalFormID();
		std::string fallback;
		const auto prefix = fileKeys.Get(file, fallback, [file] {
#if TN_MENU_TRACE
			MenuSubTimer fileTime(&MenuTraceSignals::keyFileNs, &MenuTraceSignals::keyFormatNs);
#endif
			const auto fileName = CopyText(file->fileName, sizeof(file->fileName));
#if TN_MENU_TRACE
			fileTime.Finish();
#endif
			return probe::text::KeyText(fileName);
		});
		return FormKey(prefix, localId);
	}

	std::string CopyText(const char* a_pointer, std::size_t a_limit)
	{
		std::string text;
#if TN_MENU_TRACE
		if (auto* trace = g_menuTraceSignals) {
			++trace->copyCount;
		}
		MenuSubTimer copy(&MenuTraceSignals::copyNs);
#endif
		const auto read = probe::text::CopyCString(a_pointer, a_limit, text);
#if TN_MENU_TRACE
		copy.Finish();
#endif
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
#if TN_MENU_TRACE
		MenuSubTimer entity(&MenuTraceSignals::entityNs);
		if (auto* trace = g_menuTraceSignals) {
			++trace->entityCount;
		}
#endif
		auto key = Key(a_form);
		if (const auto* actor = a_form.As<RE::Actor>(); actor && key != "player") {
			if (const auto* base = actor->GetActorBase()) {
				key = std::format("ref={};base={}", key, Key(*base));
			}
		}
		const auto* ref = a_form.AsReference();
#if TN_MENU_TRACE
		Object body;
		body.Text("key", key);
		MenuSubTimer name(&MenuTraceSignals::nameNs);
		const auto text = CopyText(ref ? ref->GetName() : a_form.GetName());
		name.Finish();
		return body.Text("name", text).Finish();
#else
		return Object{}.Text("key", key).Text("name", CopyText(ref ? ref->GetName() : a_form.GetName())).Finish();
#endif
	}

	double GameDays()
	{
		const auto* calendar = RE::Calendar::GetSingleton();
		return calendar ? calendar->GetDaysPassed() : 0.0;
	}

	void Object::Field(std::string_view a_key)
	{
		if (_json.size() > 1) {
			_json += ',';
		}
		AppendQuoted(_json, a_key);
		_json += ':';
	}

	Object& Object::Raw(std::string_view a_key, std::string_view a_json)
	{
		Field(a_key);
		_json += a_json;
		return *this;
	}

	Object& Object::Text(std::string_view a_key, std::string_view a_value)
	{
		Field(a_key);
		AppendQuoted(_json, a_value);
		return *this;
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
		if (!std::isfinite(a_value)) {
			return Raw(a_key, "null");
		}
		Field(a_key);
		std::format_to(std::back_inserter(_json), "{}", a_value);
		return *this;
	}

	std::string Object::Finish()
	{
		_json += '}';
		return std::move(_json);
	}
}
