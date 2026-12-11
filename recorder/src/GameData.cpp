#include "GameData.h"
#include "GameData.Number.h"
#include "EntityCache.h"
#include "FormKey.h"
#include "Text.h"

#include <cstring>

namespace recorder::plugin
{
	namespace
	{
		auto& g_entityCachePoll = *new EntityCachePoll(Clock::now());

		bool TryCopyText(const char* a_pointer, std::size_t a_limit, std::string& a_text)
		{
#if TN_MENU_TRACE
			if (auto* trace = g_menuTraceSignals) {
				++trace->copyCount;
			}
			MenuSubTimer copy(&MenuTraceSignals::copyNs);
#endif
			const auto read = probe::text::CopyCString(a_pointer, a_limit, a_text);
#if TN_MENU_TRACE
			copy.Finish();
#endif
			if (read == probe::text::Read::unreadable || read == probe::text::Read::unterminated) {
				return false;
			}
			if (read == probe::text::Read::tooLong) {
				a_text.resize(probe::text::WithoutCutSequence(a_text).size());
			}
			return true;
		}
		struct FormKeyResult
		{
			std::string text;
			bool fallback{};
		};

		FormKeyResult ReadKey(const RE::TESForm& a_form)
		{
#if TN_MENU_TRACE
			MenuSubTimer format(&MenuTraceSignals::keyFormatNs);
#endif
			const auto id = a_form.GetFormID();
			if (static_cast<const RE::TESForm*>(RE::PlayerCharacter::GetSingleton()) == &a_form) {
				return { "player" };
			}
			if (a_form.IsDynamicForm()) {
				return { FormKey("dyn", id, true) };
			}
			const auto* file = a_form.GetFile(0);
			if (!file) {
				return { FormKey("id", id, true), true };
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
			return { FormKey(prefix, localId), prefix.empty() };
		}
	}

	std::string Key(const RE::TESForm& a_form)
	{
		return ReadKey(a_form).text;
	}

	void ExpireEntityCachePeriodically()
	{
		g_entityCachePoll.ExpirePeriodically(Clock::now());
	}

	void SamplePlayerName(const RE::PlayerCharacter& a_player)
	{
		const auto* name = a_player.GetName();
		std::string text;
		if (TryCopyText(name, kTextLimit, text)) {
			g_entityCachePoll.ObservePlayerName(name, std::move(text));
		}
	}

	std::string CopyText(const char* a_pointer, std::size_t a_limit)
	{
		std::string text;
		if (!TryCopyText(a_pointer, a_limit, text)) {
			return {};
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
		const auto rdata = REL::Module::get().segment(REL::Segment::rdata);
		return RegisteredForm(a_pointer, rdata.address(), rdata.size(),
			[](const void* a_raw) -> std::optional<FormHeader> {
				std::array<std::byte, sizeof(RE::TESForm)> bytes;
				if (!probe::text::CopyExact(a_raw, bytes.data(), bytes.size())) {
					return {};
				}
				FormHeader header{};
				std::memcpy(&header.vtable, bytes.data(), sizeof(header.vtable));
				std::memcpy(&header.id, bytes.data() + offsetof(RE::TESForm, formID), sizeof(header.id));
				return header;
			},
			[](RE::FormID a_id) { return RE::TESForm::LookupByID(a_id); });
	}

	std::string Entity(const RE::TESForm& a_form)
	{
#if TN_MENU_TRACE
		MenuSubTimer entity(&MenuTraceSignals::entityNs);
		auto* trace = g_menuTraceSignals;
		if (trace) {
			++trace->entityCount;
		}
#endif
		thread_local EntityCache<128> cache;
		const auto generation = EntityCacheGeneration();
		const auto* actor = a_form.As<RE::Actor>();
		const auto* base = actor ? actor->GetActorBase() : nullptr;
		const auto* ref = a_form.AsReference();
#if TN_MENU_TRACE
		MenuSubTimer nameLookup(&MenuTraceSignals::nameNs);
#endif
		const auto* name = ref ? ref->GetName() : a_form.GetName();
#if TN_MENU_TRACE
		nameLookup.Finish();
#endif
		const EntityIdentity identity{ &a_form, a_form.GetFormID(), base ? base->GetFormID() : 0, base, name, generation };
		if (const auto* cached = cache.Find(identity)) {
#if TN_MENU_TRACE
			if (trace) {
				++trace->entityCacheHits;
			}
#endif
			return *cached;
		}
#if TN_MENU_TRACE
		if (trace) {
			++trace->entityCacheMisses;
		}
#endif
		auto key = ReadKey(a_form);
		if (base && key.text != "player") {
			const auto baseKey = ReadKey(*base);
			key.text = std::format("ref={};base={}", key.text, baseKey.text);
			key.fallback |= baseKey.fallback;
		}
#if TN_MENU_TRACE
		MenuSubTimer nameCopy(&MenuTraceSignals::nameNs);
#endif
		std::string text;
		const bool copied = TryCopyText(name, kTextLimit, text);
#if TN_MENU_TRACE
		nameCopy.Finish();
#endif
		auto json = FormatEntity(key.text, copied ? std::string_view(text) : std::string_view{});
		cache.Store(identity, json, copied, key.fallback);
		return json;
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

	Object& Object::FormId(std::string_view a_key, RE::FormID a_id, const RE::TESForm* a_form)
	{
		if (a_form) {
			return Form(a_key, a_form);
		}
		return a_id ? Number(std::string(a_key) + "Id", a_id) : *this;
	}

	Object& Object::Flag(std::string_view a_key, bool a_value)
	{
		return Raw(a_key, a_value ? "true" : "false");
	}

	Object& Object::Number(std::string_view a_key, double a_value)
	{
		Field(a_key);
		AppendJsonNumber(_json, a_value);
		return *this;
	}

	std::string Object::Finish()
	{
		_json += '}';
		return std::move(_json);
	}
}
