package com.mudb0y.openevv

import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test
import java.io.File

/**
 * Emoji put into words, out of the files the package carries.
 *
 * They are written as code points here where what is in them matters, since
 * half of what an emoji is made of cannot be seen in an editor.
 */
class EmojiTest {

	private fun say(text: String) = ENGLISH.inWords(text)

	@Test
	fun anEmojiIsReadByItsName() {
		assertEquals("grinning face", say("\uD83D\uDE00"))
		assertEquals("Hello grinning face world", say("Hello \uD83D\uDE00 world"))
	}

	@Test
	fun theWordsAroundOneStayApartFromIt() {
		assertEquals("hi grinning face there", say("hi\uD83D\uDE00there"))
		assertEquals("grinning face fire 5", say("\uD83D\uDE00\uD83D\uDD255"))
	}

	/** A full stop or a bracket after one closes the name as it would a word. */
	@Test
	fun whatClosesASentenceStaysAgainstTheName() {
		assertEquals("Great grinning face! Bye.", say("Great\uD83D\uDE00! Bye."))
		assertEquals("Great! grinning face.", say("Great!\uD83D\uDE00."))
		assertEquals("ok ( grinning face)", say("ok (\uD83D\uDE00)"))
	}

	/** What is one picture is one name, however many characters it took. */
	@Test
	fun aSequenceIsOneEmoji() {
		assertEquals("thumbs up: medium skin tone", say("\uD83D\uDC4D\uD83C\uDFFD"))
		assertEquals("family: man, woman, girl, boy", say("\uD83D\uDC68\u200D\uD83D\uDC69\u200D\uD83D\uDC67\u200D\uD83D\uDC66"))
		assertEquals("flag: United States flag: Poland", say("\uD83C\uDDFA\uD83C\uDDF8\uD83C\uDDF5\uD83C\uDDF1"))
		assertEquals(
			"flag: Scotland",
			say("\uD83C\uDFF4\uDB40\uDC67\uDB40\uDC62\uDB40\uDC73\uDB40\uDC63\uDB40\uDC74\uDB40\uDC7F")
		)
		assertEquals("keycap: 1 2", say("1\uFE0F\u20E3 2"))
	}

	/** Half of what sends a heart sends it without the selector that says it
	 *  is an emoji, and the engine cannot say it either way. */
	@Test
	fun theSelectorMakesNoDifferenceToAHeart() {
		assertEquals("red heart", say("\u2764\uFE0F"))
		assertEquals("red heart", say("\u2764"))
		assertEquals("red heart", say("\u2764\uFE0E"))
	}

	/** An arrow, a bullet and a copyright sign are text until it says so, and
	 *  a figure is a figure. */
	@Test
	fun textThatCouldBeAnEmojiIsLeftAsText() {
		for (text in listOf("\u00A9 2026 IBM\u2122", "\u25AA one", "Home \u25B6 Settings", "2 \u2194 3", "Wow\u203C", "caf\u00E9 1 2 #3 *")) {
			assertEquals(text, say(text))
		}
		assertEquals("left-right arrow", say("\u2194\uFE0F"))
		assertEquals("copyright 2026", say("\u00A9\uFE0F 2026"))
	}

	/** Two that Unicode does not join, and a skin tone on what has no skin,
	 *  are read one after the other rather than not at all. */
	@Test
	fun whatHasNoNameOfItsOwnIsReadInParts() {
		assertEquals("fire rocket", say("\uD83D\uDD25\u200D\uD83D\uDE80"))
		assertEquals("rocket medium skin tone", say("\uD83D\uDE80\uD83C\uDFFD"))
		// One newer than the names is left where it is.
		assertEquals("a \uD83E\uDEFF b", say("a \uD83E\uDEFF b"))
	}

	/** The way TalkBack hands one over: a span on each character of it, saying
	 *  the character again with the word emoji beside it. The word is not read,
	 *  and what several characters make together is still one thing. */
	@Test
	fun talkBacksWordForAnEmojiIsNotRead() {
		for (pattern in listOf("%s emoji", "Emoji de %s", "%s-Emoji", "Emoji: %s")) {
			fun heard(text: String) = say(asTalkBackSends(text, pattern))
			assertEquals("Look parrot", heard("Look \uD83E\uDD9C"))
			assertEquals("red heart!", heard("\u2764\uFE0F!"))
			assertEquals("thumbs up: medium skin tone", heard("\uD83D\uDC4D\uD83C\uDFFD"))
			assertEquals("flag: Poland", heard("\uD83C\uDDF5\uD83C\uDDF1"))
		}
		// And nothing is left of one where they are not read at all.
		assertEquals("Look \uD83E\uDD9C", asTalkBackSends("Look \uD83E\uDD9C", "%s emoji"))
	}

	/** A run of the same one it counts instead, and the count is worth having. */
	@Test
	fun talkBacksCountOfARunIsRead() {
		val laugh = "\uD83D\uDE02"
		val run = laugh.repeat(5)
		val sent = TalkBackSpans.expandSpans(run, listOf(TalkBackSpans.SpokenSpan(0, run.length, " 5 $laugh")))
		assertEquals("5 face with tears of joy", say(sent!!).trim())
	}

	/** Asked for more punctuation, it names some of the characters an emoji is
	 *  made of, the sign that makes a person a woman among them. */
	@Test
	fun talkBacksNameForPartOfAnEmojiIsNotRead() {
		fun heard(text: String, at: Int, name: String) =
			say(TalkBackSpans.expandSpans(text, listOf(TalkBackSpans.SpokenSpan(at, at + 1, name))) ?: text)
		assertEquals("woman raising hand", heard("\uD83D\uDE4B\u200D\u2640\uFE0F", 3, "female sign"))
		assertEquals("keycap: #", heard("#\uFE0F\u20E3", 0, "pound"))
		// Standing alone it is the listener's punctuation and is read as such.
		assertEquals("a black heart b", heard("a \u2665 b", 2, "black heart"))
	}

	/** Every language the app offers has a file, every file names the same
	 *  emoji, and each line of each is read back as the name it gives. */
	@Test
	fun everyLanguageNamesEveryEmoji() {
		var first: Set<String>? = null
		for (locale in LOCALES) {
			val file = File(NAMES, "$locale.txt")
			val names = file.readLines().filter { !it.startsWith("#") }.associate { line ->
				val (points, name) = line.split('\t')
				points.split(' ').joinToString("") { String(Character.toChars(it.toInt(16))) } to name
			}
			assertTrue("$locale has only ${names.size}", names.size > 3900)
			assertEquals("$locale names other emoji", first ?: names.keys, names.keys)
			first = names.keys
			val emoji = Emoji.read(file.reader())
			for ((one, name) in names) {
				assertEquals(locale, name, emoji.inWords(one))
				assertEquals(locale, name, emoji.inWords(asTalkBackSends(one, "%s emoji")))
			}
		}
	}

	/** What TalkBack's CompositorUtils.enhanceEmojiFeedback does to a text,
	 *  with the same idea of which characters are an emoji, and then what
	 *  becomes of it here. */
	private fun asTalkBackSends(text: String, pattern: String): String {
		val spans = ArrayList<TalkBackSpans.SpokenSpan>()
		var at = 0
		while (at < text.length) {
			val point = text.codePointAt(at)
			val end = at + Character.charCount(point)
			if (point in 0x1F000..0x1FFFF || point in 0x2600..0x27BF) {
				spans.add(TalkBackSpans.SpokenSpan(at, end, pattern.replace("%s", text.substring(at, end))))
			}
			at = end
		}
		return TalkBackSpans.expandSpans(text, spans) ?: text
	}

	private companion object {
		val NAMES = File("src/main/assets/emoji")
		val ENGLISH = Emoji.read(File(NAMES, "eng-USA.txt").reader())
		val LOCALES = listOf(
			"eng-USA", "eng-GBR", "spa-ESP", "spa-MEX", "fra-FRA", "fra-CAN",
			"deu-DEU", "ita-ITA", "por-BRA", "jpn-JPN", "fin-FIN", "pol-POL"
		)
	}
}
