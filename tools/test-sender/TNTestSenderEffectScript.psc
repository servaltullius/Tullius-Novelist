Scriptname TNTestSenderEffectScript extends ActiveMagicEffect
{Tullius Novelist test tool. Sends TulliusNovelist_Event payloads once, then removes its ability.}

Spell Property SenderAbility Auto

String Function Fields(String a_id, Int a_version = 1)
	Return "\"v\":" + a_version + ",\"kind\":\"custom\",\"occurrenceId\":\"" + a_id + "\",\"rating\":\"general\",\"certainty\":\"fact\",\"source\":\"TulliusNovelistTest\""
EndFunction

String Function Repeat(String a_text, Int a_count)
	String result = ""
	Int i = 0
	While i < a_count
		result += a_text
		i += 1
	EndWhile
	Return result
EndFunction

Event OnEffectStart(Actor akTarget, Actor akCaster)
	String stamp = "tn-test-" + ((Utility.GetCurrentRealTime() * 1000.0) as Int)
	String accepted = "TulliusNovelist_Event"

	; Accepted: valid payload with JSON-escaped Korean text.
	akTarget.SendModEvent(accepted, "{" + Fields(stamp + "-ok") + ",\"text\":\"\\uC2DC\\uD5D8 \\uC0AC\\uAC74\"}", 1.0)
	; Accepted: the engine string pool matches the event name without regard to case.
	; The compiler merges literals that differ only in case, so build this name at run time.
	String lowerPrefix = "tulliusnovelist"
	akTarget.SendModEvent(lowerPrefix + "_event", "{" + Fields(stamp + "-case") + "}", 1.0)
	; Ignored: a different event name is neither recorded nor counted.
	akTarget.SendModEvent("TulliusNovelist_Other", "{" + Fields(stamp + "-other") + "}", 1.0)

	; badVersion: format version in numArg, then in the v field.
	akTarget.SendModEvent(accepted, "{" + Fields(stamp + "-num") + "}", 2.0)
	akTarget.SendModEvent(accepted, "{" + Fields(stamp + "-v2", 2) + "}", 1.0)
	; badJson: malformed text, then nesting depth 33.
	akTarget.SendModEvent(accepted, "{not json", 1.0)
	akTarget.SendModEvent(accepted, "{" + Fields(stamp + "-deep") + ",\"deep\":" + Repeat("[", 32) + "0" + Repeat("]", 32) + "}", 1.0)
	; badSchema: missing source, then text of 201 code points.
	akTarget.SendModEvent(accepted, "{\"v\":1,\"kind\":\"custom\",\"occurrenceId\":\"" + stamp + "-nosource\",\"rating\":\"general\",\"certainty\":\"fact\"}", 1.0)
	akTarget.SendModEvent(accepted, "{" + Fields(stamp + "-long") + ",\"text\":\"" + Repeat("a", 201) + "\"}", 1.0)
	; oversize: more than 4,096 bytes. The recorder also writes an oversize gap.
	akTarget.SendModEvent(accepted, "{" + Fields(stamp + "-big") + ",\"pad\":\"" + Repeat("abcdefghijklmnopqrstuvwxyz012345", 130) + "\"}", 1.0)

	Debug.Notification("Tullius Novelist test: 10 mod events sent")
	akTarget.RemoveSpell(SenderAbility)
EndEvent
