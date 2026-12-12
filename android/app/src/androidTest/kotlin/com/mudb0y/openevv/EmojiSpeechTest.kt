package com.mudb0y.openevv

import android.speech.tts.TextToSpeech
import android.speech.tts.UtteranceProgressListener
import android.text.SpannableString
import android.text.Spanned
import android.text.style.TtsSpan
import androidx.test.ext.junit.runners.AndroidJUnit4
import androidx.test.platform.app.InstrumentationRegistry
import org.junit.After
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNotEquals
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertTrue
import org.junit.Before
import org.junit.Test
import org.junit.runner.RunWith
import java.io.File
import java.util.Locale
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit

/**
 * Emoji named out of the package and heard, where EmojiTest holds the naming
 * itself with no Android in it.
 */
@RunWith(AndroidJUnit4::class)
class EmojiSpeechTest {

	private class Report : UtteranceProgressListener() {
		val done = CountDownLatch(1)

		override fun onStart(id: String) = Unit

		override fun onDone(id: String) {
			done.countDown()
		}

		@Deprecated("the framework still calls it")
		override fun onError(id: String) = Unit
	}

	private val context = InstrumentationRegistry.getInstrumentation().targetContext
	private lateinit var settings: Settings
	private var was = true

	@Before
	fun setUp() {
		settings = Settings(context)
		was = settings.emoji
	}

	@After
	fun tearDown() {
		settings.emoji = was
	}

	/** A language with no file of names would leave them silent, and nothing
	 *  else would say so. The name has to survive the language's code set too,
	 *  which is what the engine is asked to prove. */
	@Test
	fun everyLanguageHasNamesAndCanSayThem() {
		for (language in EvvEngine.available) {
			val name = Emoji.of(context.assets, language).inWords(GRINNING)
			assertNotEquals("0x%08x has no names".format(language), GRINNING, name)
			val engine = EvvEngine.open(language)
			assertNotNull("eciNewEx refused 0x%08x".format(language), engine)
			engine!!.applyVoice(0)
			assertTrue("the engine refused $name", engine.speak(name))
			val buffer = ByteArray(4096)
			var bytes = 0
			while (true) {
				val n = engine.read(buffer)
				if (n <= 0) break
				bytes += n
			}
			engine.close()
			assertTrue("0x%08x gave only %d bytes for %s".format(language, bytes, name), bytes > 8000)
		}
	}

	/** The whole way through Android: what a screen reader sends with an emoji
	 *  in it comes back as long as its name spelled out, and with the setting
	 *  off as long as if the emoji had not been there. */
	@Test
	fun theServiceReadsThemUnlessToldNotTo() {
		val ready = CountDownLatch(1)
		val tts = TextToSpeech(context, { status ->
			if (status == TextToSpeech.SUCCESS) ready.countDown()
		}, context.packageName)
		try {
			assertTrue("the engine never connected", ready.await(20, TimeUnit.SECONDS))
			tts.language = Locale.US
			val spelled = length(tts, "Hello grinning face")
			val without = length(tts, "Hello ")
			settings.emoji = true
			assertEquals("the name was not read", spelled, length(tts, "Hello $GRINNING"))
			settings.emoji = false
			assertEquals("the name was read with the setting off", without, length(tts, "Hello $GRINNING"))
			assertTrue("the two are the same length", spelled > without)
		} finally {
			tts.shutdown()
		}
	}

	/** And as TalkBack sends it, with a span on the emoji that says the emoji
	 *  and then the word emoji: the parrot is a parrot and not a parrot emoji. */
	@Test
	fun theServiceDoesNotReadTalkBacksWordForThem() {
		val ready = CountDownLatch(1)
		val tts = TextToSpeech(context, { status ->
			if (status == TextToSpeech.SUCCESS) ready.countDown()
		}, context.packageName)
		try {
			assertTrue("the engine never connected", ready.await(20, TimeUnit.SECONDS))
			tts.language = Locale.US
			settings.emoji = true
			val sent = SpannableString("Hello $GRINNING")
			sent.setSpan(
				TtsSpan.TextBuilder("$GRINNING emoji").build(),
				6, sent.length, Spanned.SPAN_EXCLUSIVE_EXCLUSIVE
			)
			assertEquals(length(tts, "Hello grinning face"), length(tts, sent))
		} finally {
			tts.shutdown()
		}
	}

	private fun length(tts: TextToSpeech, text: CharSequence): Long {
		val report = Report()
		tts.setOnUtteranceProgressListener(report)
		val file = File.createTempFile("emoji", ".wav", context.cacheDir)
		try {
			tts.synthesizeToFile(text, null, file, "emoji")
			assertTrue("nothing came back for $text", report.done.await(20, TimeUnit.SECONDS))
			return file.length()
		} finally {
			file.delete()
		}
	}

	private companion object {
		const val GRINNING = "\uD83D\uDE00"
	}
}
