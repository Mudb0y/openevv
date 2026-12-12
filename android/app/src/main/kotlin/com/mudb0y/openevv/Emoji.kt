package com.mudb0y.openevv

import android.content.res.AssetManager
import android.util.Log
import java.io.Reader

/**
 * Emoji, put into words in one language.
 *
 * The engine reads a byte a character in a set from before there were any, so
 * an emoji it is handed is a space. On Windows NVDA has named each one before
 * the add-on sees the text. Android hands a voice the character itself, so
 * this names them, and by the names NVDA has: Unicode's own, in the language
 * being spoken. tools/android/emoji.py writes them into `assets/emoji`, a file
 * a language, and says which characters count as an emoji and which are left
 * to the engine as text.
 *
 * [names] is keyed by the emoji without its presentation selectors, and holds
 * an empty name for everything an emoji begins with and is not one by itself,
 * which is what says that a longer one may be coming.
 */
class Emoji private constructor(private val names: Map<String, String>) {

	private class Found(val end: Int, val name: String)

	/** [text] with each emoji replaced by its name, set apart from the words
	 *  around it. What closes a sentence or a bracket stays against the name,
	 *  as it would against a word. */
	fun inWords(text: String): String {
		val out = StringBuilder(text.length)
		var at = 0
		while (at < text.length) {
			val found = longestAt(text, at)
			if (found == null) {
				val one = Character.charCount(text.codePointAt(at))
				out.append(text, at, at + one)
				at += one
				continue
			}
			if (out.isNotEmpty() && !out.last().isWhitespace()) out.append(' ')
			out.append(found.name)
			at = found.end
			if (at < text.length && !text[at].isWhitespace() && text[at] !in CLOSING) out.append(' ')
		}
		return out.toString()
	}

	/** The longest emoji starting at [from]. A family is several people joined
	 *  together, a flag two letters and a skin tone a character after the hand
	 *  it colours, and each begins with something that is an emoji itself. */
	private fun longestAt(text: String, from: Int): Found? {
		val key = StringBuilder()
		var best: Found? = null
		var at = from
		while (at < text.length) {
			val point = text.codePointAt(at)
			key.appendCodePoint(point)
			at += Character.charCount(point)
			var asEmoji = false
			while (at < text.length && (text[at] == AS_EMOJI || text[at] == AS_TEXT)) {
				if (text[at] == AS_EMOJI) asEmoji = true
				at++
			}
			var name = names[key.toString()] ?: break
			// An arrow or a copyright sign is text until it is marked as not.
			if (name.isEmpty() && asEmoji) name = names["$key$AS_EMOJI"].orEmpty()
			if (name.isNotEmpty()) best = Found(at, name)
		}
		// A joiner left over was holding this one to another that Unicode does
		// not join it to, and the two are read one after the other.
		if (best != null && best.end < text.length && text[best.end] == JOINER) {
			return Found(best.end + 1, best.name)
		}
		return best
	}

	companion object {
		private const val TAG = "openevv"

		/** U+FE0F and U+FE0E, which ask for the character before them in
		 *  colour or as text, and U+200D, which makes one emoji of two. */
		private const val AS_EMOJI = '\uFE0F'
		private const val AS_TEXT = '\uFE0E'
		private const val JOINER = '\u200D'

		private const val CLOSING = ".,:;?!…)]}»”’\"'、。，．：；？！）」』"

		/** The names in [language], or none at all for a language that has no
		 *  file of them, whose emoji stay silent. */
		fun of(assets: AssetManager, language: Int): Emoji {
			val locale = Eci.localeOf(language) ?: return Emoji(emptyMap())
			val file = "emoji/${locale.first}-${locale.second}.txt"
			return try {
				assets.open(file).bufferedReader().use { read(it) }
			} catch (missing: java.io.IOException) {
				Log.e(TAG, "no emoji names in $file", missing)
				Emoji(emptyMap())
			}
		}

		/** Reads a file of them: code points in hexadecimal, a tab, a name. */
		fun read(from: Reader): Emoji {
			val names = HashMap<String, String>()
			from.forEachLine { line ->
				val tab = line.indexOf('\t')
				if (tab <= 0 || line.startsWith("#")) return@forEachLine
				val key = StringBuilder()
				for (point in line.substring(0, tab).split(' ')) {
					val start = key.toString()
					if (start.isNotEmpty() && start !in names) names[start] = ""
					key.appendCodePoint(point.toInt(16))
				}
				names[key.toString()] = line.substring(tab + 1)
			}
			return Emoji(names)
		}
	}
}
