package com.wacup.mobile;

import android.content.Context;
import android.content.SharedPreferences;
import android.util.Log;

import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.InputStreamReader;
import java.io.OutputStreamWriter;
import java.io.Reader;
import java.io.Writer;
import java.util.concurrent.atomic.AtomicBoolean;

/**
 * Last-resort crash recorder.
 *
 * A crash must not turn into a storage or battery problem. The report is capped,
 * written at most once for an identical report, and kept in the app's private
 * files directory. In particular, it is never appended to external storage and
 * there is no background writer left running after the process is closed.
 */
public final class CrashLog {

    private static final String PREFS = "wacup_crash";
    private static final String KEY_LAST = "last_crash";
    private static final String TAG = "WacupCrash";
    private static final String FILE_NAME = "last-crash.txt";
    private static final int MAX_REPORT_CHARS = 12000;
    private static final int MAX_CAUSES = 8;

    /* Several threads can fail while Android is tearing the process down. */
    private static final AtomicBoolean RECORDING = new AtomicBoolean(false);

    private CrashLog() { }

    static void install(final Context context) {
        final Thread.UncaughtExceptionHandler previous =
                Thread.getDefaultUncaughtExceptionHandler();

        Thread.setDefaultUncaughtExceptionHandler(new Thread.UncaughtExceptionHandler() {
            @Override
            public void uncaughtException(Thread thread, Throwable error) {
                try {
                    record(context, error);
                } catch (Throwable ignored) {
                    // never mask the original crash
                }
                if (previous != null) {
                    previous.uncaughtException(thread, error);
                } else {
                    android.os.Process.killProcess(android.os.Process.myPid());
                    System.exit(10);
                }
            }
        });
    }

    private static void record(Context context, Throwable error) {
        if (!RECORDING.compareAndSet(false, true)) return;
        try {
            String report = boundedReport(error);
            Log.e(TAG, report);

            SharedPreferences prefs = context.getSharedPreferences(PREFS, Context.MODE_PRIVATE);
            if (!report.equals(prefs.getString(KEY_LAST, null))) {
                // commit, rather than apply: when the process is already dying,
                // do not leave an asynchronous preference write queued.
                prefs.edit().putString(KEY_LAST, report).commit();
            }

            // Private internal storage needs no storage permission and cannot
            // grow without bound on a phone's external SD card.
            File file = new File(context.getFilesDir(), FILE_NAME);
            if (!report.equals(readReport(file))) {
                writeReport(file, report);
            }
        } catch (Throwable ignored) {
            // logging must never mask the original crash
        } finally {
            RECORDING.set(false);
        }
    }

    private static String boundedReport(Throwable error) {
        StringBuilder text = new StringBuilder();
        if (error == null) return "unknown error";
        append(text, error.toString() + "\n");
        appendStack(text, error);
        Throwable cause = error.getCause();
        int causes = 0;
        while (cause != null && cause != error && causes < MAX_CAUSES) {
            append(text, "Caused by: " + cause.toString() + "\n");
            appendStack(text, cause);
            cause = cause.getCause();
            causes++;
        }
        if (text.length() >= MAX_REPORT_CHARS) {
            text.setLength(MAX_REPORT_CHARS - 24);
            append(text, "\n[report truncated]\n");
        }
        return text.toString();
    }

    private static void appendStack(StringBuilder text, Throwable error) {
        StackTraceElement[] elements = error.getStackTrace();
        int count = Math.min(elements.length, 80);
        for (int i = 0; i < count; i++) {
            append(text, "    at " + elements[i].toString() + "\n");
        }
        if (elements.length > count) append(text, "    ... " + (elements.length - count) + " more\n");
    }

    private static void append(StringBuilder text, String value) {
        if (text.length() >= MAX_REPORT_CHARS) return;
        int room = MAX_REPORT_CHARS - text.length();
        text.append(value, 0, Math.min(value.length(), room));
    }

    private static String readReport(File file) {
        if (file == null || !file.isFile()) return null;
        Reader reader = null;
        try {
            reader = new InputStreamReader(new FileInputStream(file), "UTF-8");
            StringBuilder text = new StringBuilder();
            char[] buffer = new char[1024];
            int read;
            while ((read = reader.read(buffer)) >= 0) {
                int room = MAX_REPORT_CHARS + 1 - text.length();
                if (room <= 0) break;
                text.append(buffer, 0, Math.min(read, room));
            }
            return text.toString();
        } catch (Exception ignored) {
            return null;
        } finally {
            if (reader != null) try { reader.close(); } catch (Exception ignored) { }
        }
    }

    private static void writeReport(File file, String report) {
        Writer writer = null;
        try {
            // false is important: this is a replacement, never an append.
            writer = new OutputStreamWriter(new FileOutputStream(file, false), "UTF-8");
            writer.write(report);
            writer.flush();
        } catch (Exception ignored) {
            // preferences already hold the report when storage is unavailable
        } finally {
            if (writer != null) try { writer.close(); } catch (Exception ignored) { }
        }
    }

    /** Returns the previous crash and clears it, or null. */
    static String takeLastCrash(Context context) {
        SharedPreferences prefs = context.getSharedPreferences(PREFS, Context.MODE_PRIVATE);
        String report = prefs.getString(KEY_LAST, null);
        File file = new File(context.getFilesDir(), FILE_NAME);
        if (report == null) report = readReport(file);
        if (report != null) {
            prefs.edit().remove(KEY_LAST).commit();
            // The report has been shown; do not leave a stale copy behind.
            if (file.exists()) file.delete();
        }
        return report;
    }
}
