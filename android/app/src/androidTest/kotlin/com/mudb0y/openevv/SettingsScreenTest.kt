package com.mudb0y.openevv

import android.app.UiModeManager
import android.content.Context
import android.graphics.Bitmap
import android.graphics.Canvas
import android.graphics.Color
import android.os.ParcelFileDescriptor
import androidx.lifecycle.Lifecycle
import androidx.test.core.app.ActivityScenario
import androidx.test.ext.junit.runners.AndroidJUnit4
import androidx.test.platform.app.InstrumentationRegistry
import org.junit.Assert.assertTrue
import org.junit.Assume.assumeTrue
import org.junit.Test
import org.junit.runner.RunWith

/** That the settings screen builds itself without falling over.
 *
 *  It reads the engine's own voices to fill itself in, and the eight settings
 *  are driven off one list of keys where seven are sliders and gender is a
 *  choice of two, so it is a screen that can fail before it is ever seen:
 *  casting the gender control to a slider, or writing a number into a control
 *  that stores text, both throw where nobody is looking.
 *
 *  ActivityScenario.launch throws if anything in onCreate does, which is the
 *  whole of the check. What state it settles in afterwards is the device's
 *  business -- an activity does not resume behind a locked screen -- so this
 *  asks only that it got past being created. */
@RunWith(AndroidJUnit4::class)
class SettingsScreenTest {

	@Test
	fun itBuildsItself() {
		ActivityScenario.launch(SettingsActivity::class.java).use { scenario ->
			assertTrue(
				"the screen never got past being created, it is ${scenario.state}",
				scenario.state.isAtLeast(Lifecycle.State.CREATED)
			)
		}
	}

	/** Dark where the phone is dark. The window behind the screen followed the
	 *  phone all along while what is drawn over it stayed light, so this looks
	 *  at what is drawn. */
	@Test
	fun itIsAsLightOrAsDarkAsThePhone() {
		val context = InstrumentationRegistry.getInstrumentation().targetContext
		val was = (context.getSystemService(Context.UI_MODE_SERVICE) as UiModeManager).nightMode
		try {
			night("no")
			val light = brightness()
			night("yes")
			val dark = brightness()
			assertTrue("the screen is $light in the light theme", light > 0.8f)
			assertTrue("the screen is $dark in the dark one", dark < 0.2f)
		} finally {
			night(
				when (was) {
					UiModeManager.MODE_NIGHT_YES -> "yes"
					UiModeManager.MODE_NIGHT_AUTO -> "auto"
					else -> "no"
				}
			)
		}
	}

	private fun night(mode: String) {
		val out = InstrumentationRegistry.getInstrumentation().uiAutomation
			.executeShellCommand("cmd uimode night $mode")
		// Read to its end, which is when the command has finished.
		ParcelFileDescriptor.AutoCloseInputStream(out).use { it.readBytes() }
	}

	/** How bright the settings are on the whole, from nought to one. */
	private fun brightness(): Float {
		var mean = 0f
		ActivityScenario.launch(SettingsActivity::class.java).use { scenario ->
			assumeTrue("the screen is locked", scenario.state == Lifecycle.State.RESUMED)
			InstrumentationRegistry.getInstrumentation().waitForIdleSync()
			scenario.onActivity { activity ->
				val view = activity.findViewById<android.view.View>(android.R.id.content)
				val drawn = Bitmap.createBitmap(view.width, view.height, Bitmap.Config.ARGB_8888)
				view.draw(Canvas(drawn))
				var sum = 0f
				var looked = 0
				for (y in 0 until drawn.height step 16) for (x in 0 until drawn.width step 16) {
					sum += Color.luminance(drawn.getPixel(x, y))
					looked++
				}
				mean = sum / looked
			}
		}
		return mean
	}
}
