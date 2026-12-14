// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2025-2026 ZioZoni95
//
// Part of ZoniStation One, a PlayStation 1 emulator.
// See LICENSE for the full licence text and THIRD-PARTY.md for the
// components of this project that have other authors.
package io.github.ziozoni95.zonistation;

import android.database.Cursor;
import android.net.Uri;
import android.provider.OpenableColumns;
import android.view.HapticFeedbackConstants;
import android.view.View;

import org.libsdl.app.SDLActivity;

/**
 * The app's activity: SDL's, with the emulator's library named and one helper
 * the native side calls.
 *
 * Everything else — the window, input, audio, the file picker — is SDL's, and
 * the emulator itself runs in libmain.so from its own main() (renamed SDL_main
 * by SDL_main.h). Started without arguments it opens the start screen, exactly
 * as a double-click does on a desktop.
 */
public class ZoniStationActivity extends SDLActivity {

    @Override
    protected String[] getLibraries() {
        return new String[] { "SDL3", "main" };
    }

    /**
     * The file name the user sees for a content:// URI the file picker returned,
     * or null. Called from android_host.c over JNI when a picked BIOS or disc is
     * copied into the app's folder: the URI's own text often carries no name
     * (the Downloads provider hands out "msf:1234").
     */
    public static String displayNameOf(String uri) {
        try (Cursor c = getContext().getContentResolver().query(
                Uri.parse(uri), new String[] { OpenableColumns.DISPLAY_NAME }, null, null, null)) {
            if (c != null && c.moveToFirst()) {
                return c.getString(0);
            }
        } catch (Exception e) {
            // No name to be had: the native side falls back to the URI's last segment.
        }
        return null;
    }

    /**
     * One short vibration tick for a touch-pad press, called from
     * android_host.c over JNI on the emulator's thread. The view's haptic
     * feedback needs no VIBRATE permission and follows the system's "touch
     * vibration" setting, as the Pixel's own keyboard does.
     */
    public static void hapticTick() {
        final SDLActivity a = mSingleton;
        if (a == null) {
            return;
        }
        a.runOnUiThread(new Runnable() {
            @Override
            public void run() {
                View v = a.getWindow().getDecorView();
                v.performHapticFeedback(HapticFeedbackConstants.VIRTUAL_KEY);
            }
        });
    }
}
