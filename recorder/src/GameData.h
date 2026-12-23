#pragma once

#include "FormCheck.h"
#include "Plugin.h"

#include <format>
#include <iterator>

namespace recorder::plugin
{
	inline constexpr std::size_t kTextLimit = 1024;
	std::string CopyText(const char* a_pointer, std::size_t a_limit = kTextLimit);
	std::string CopyText(const RE::BSFixedString& a_text, std::size_t a_limit = kTextLimit);
	const char* StringAddress(const RE::BSFixedString& a_text) noexcept;
	std::string RawValue(std::uintptr_t a_value);
	const RE::TESForm* LiveForm(const void* a_pointer);

	template <class T>
	const T* Checked(const void* a_pointer)
	{
		return CheckedForm<T>(a_pointer, LiveForm);
	}

	void AppendEntity(std::string& a_out, const RE::TESForm& a_form);
	std::string Entity(const RE::TESForm& a_form);
	std::string Key(const RE::TESForm& a_form);
	void RecheckEntityNames();
	void SamplePlayerName(const RE::PlayerCharacter& a_player);
	double GameDays();

	class Object
	{
	public:
		// Event sinks pass the expected size so that the body seldom has to grow.
		explicit Object(std::size_t a_reserve = 0) { _json.reserve(a_reserve); }

		Object& Raw(std::string_view a_key, std::string_view a_json);
		Object& Text(std::string_view a_key, std::string_view a_value);
		Object& RawPointer(std::string_view a_key, const void* a_pointer);
		Object& Form(std::string_view a_key, const RE::TESForm* a_form, const void* a_pointer = nullptr);
		Object& FormId(std::string_view a_key, RE::FormID a_id, const RE::TESForm* a_form);
		Object& Flag(std::string_view a_key, bool a_value);
		Object& Number(std::string_view a_key, double a_value);

		template <std::integral T>
		Object& Number(std::string_view a_key, T a_value)
		{
			Field(a_key);
			std::format_to(std::back_inserter(_json), "{}", a_value);
			return *this;
		}

		std::string Finish();

	private:
		void Field(std::string_view a_key);
		std::string _json{ "{" };
	};
}
