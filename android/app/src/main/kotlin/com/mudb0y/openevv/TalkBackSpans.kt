package com.mudb0y.openevv

import android.text.Spanned
import android.text.style.TtsSpan

/**
 * What TalkBack has already put into words.
 *
 * TalkBack names punctuation itself when it is asked to, at its own "most" and
 * "all", by putting a text span on each mark that says what to read for it,
 * and it describes a run of dashes or a symbol the same way. Those words are
 * what the listener asked for, so they are read in the mark's place. Nothing
 * else in a text is named here: below those levels a mark reaches the engine
 * as it stands and is read as the engine reads it, as it is on Linux and in
 * NVDA. An emoji is the exception: TalkBack marks each one whatever the level
 * and has no name for it, and those go to [Emoji] as they stand.
 */
object TalkBackSpans {

	/** A stretch of the text that whoever sent it has already put into words. */
	data class SpokenSpan(val start: Int, val end: Int, val text: String)

	/**
	 * [charSequence] with its text spans replaced by what they say, or null if
	 * it has none. Only [TtsSpan.TYPE_TEXT] is a replacement; a verbatim span
	 * asks for its text to be spelled, and the others carry no text at all.
	 */
	fun expand(charSequence: CharSequence?): String? {
		if (charSequence !is Spanned) return null
		val spans = charSequence.getSpans(0, charSequence.length, TtsSpan::class.java)
		if (spans.isNullOrEmpty()) return null
		val spoken = spans.mapNotNull { span ->
			if (span.type != TtsSpan.TYPE_TEXT) return@mapNotNull null
			val text = span.args?.getString(TtsSpan.ARG_TEXT)
			if (text.isNullOrEmpty()) null
			else SpokenSpan(charSequence.getSpanStart(span), charSequence.getSpanEnd(span), text)
		}
		return expandSpans(charSequence, spoken)
	}

	/** The part of [expand] that needs nothing from Android. */
	fun expandSpans(text: CharSequence, spans: List<SpokenSpan>): String? {
		val usable = spans
			.filter { it.start >= 0 && it.start < it.end && it.end <= text.length && it.text.isNotEmpty() }
			.filterNot { isPartOfAnEmoji(text, it) }
			.sortedBy { it.start }
		if (usable.isEmpty()) return null

		val sb = StringBuilder()
		var cursor = 0
		for (span in usable) {
			if (span.start < cursor) continue
			sb.append(text, cursor, span.start)
			sb.append(' ').append(span.text)
			// A phrase or sentence mark stays behind its name, so the engine
			// still pauses and inflects on it.
			val single = if (span.end - span.start == 1) text[span.start] else null
			if (single != null && single in KEPT) sb.append(single)
			sb.append(' ')
			cursor = span.end
		}
		sb.append(text, cursor, text.length)
		return SPACES.replace(sb.toString(), " ")
	}

	/**
	 * Whether [span] is on an emoji and names nothing.
	 *
	 * TalkBack puts one on every character of an emoji, which says the same
	 * character again and the word emoji with it: "Emoji de" before it in
	 * Spanish, "-Emoji" after it in German. Read as they come, a parrot is
	 * "parrot emoji". And there is one on each half of a flag, and one on a
	 * hand and another on its skin tone, so reading them would also take apart
	 * what [Emoji] has to see whole.
	 *
	 * The other way about, a mark TalkBack does have a name for can be part of
	 * an emoji: the female sign that a joiner makes of a person a woman with,
	 * or the number sign of a keycap. The selector after it or the joiner
	 * before it is what says so.
	 */
	private fun isPartOfAnEmoji(text: CharSequence, span: SpokenSpan): Boolean {
		val marks = text.subSequence(span.start, span.end)
		if (marks.none { it.code < 0x80 || it.isLetterOrDigit() } && span.text.contains(marks)) return true
		return marks.length == 1 &&
			(text.getOrNull(span.end) == AS_EMOJI || text.getOrNull(span.start - 1) == JOINER)
	}

	private const val AS_EMOJI = '\uFE0F'
	private const val JOINER = '\u200D'

	/** Marks that keep their place behind their names. */
	private const val KEPT = ".,:;?!"

	private val SPACES = Regex("""[ \t]+""")
}
