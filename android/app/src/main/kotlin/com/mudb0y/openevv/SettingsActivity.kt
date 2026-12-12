package com.mudb0y.openevv

import android.os.Bundle
import androidx.activity.ComponentActivity
import androidx.activity.compose.setContent
import androidx.activity.enableEdgeToEdge
import androidx.compose.foundation.isSystemInDarkTheme
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Surface
import androidx.compose.material3.darkColorScheme
import androidx.compose.material3.lightColorScheme

/** The engine's own settings, reached from the system's text-to-speech screen
 *  and from the launcher. */
class SettingsActivity : ComponentActivity() {

	private var model: SettingsModel? = null

	override fun onCreate(savedInstanceState: Bundle?) {
		super.onCreate(savedInstanceState)
		// The clock and the battery are drawn over this screen, and this is what
		// makes them dark on a light one and light on a dark one.
		enableEdgeToEdge()
		val state = SettingsModel(this).also { model = it }
		setContent {
			// Light or dark as the phone is. Compose does not ask: a theme given
			// no colours of its own is the light one, whatever the window
			// behind it is doing.
			MaterialTheme(if (isSystemInDarkTheme()) darkColorScheme() else lightColorScheme()) {
				Surface {
					SettingsScreen(state)
				}
			}
		}
	}

	override fun onResume() {
		super.onResume()
		// Coming back from one of Android's own screens, which may have changed
		// how the phone treats the engine.
		model?.refreshStability()
		model?.resumeUpdate()
	}

	override fun onStop() {
		super.onStop()
		// Leaving the screen should not leave a sample talking over whatever
		// comes next.
		model?.stopSpeaking()
	}

	override fun onDestroy() {
		super.onDestroy()
		model?.close()
		model = null
	}
}
