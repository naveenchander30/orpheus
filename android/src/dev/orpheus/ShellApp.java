package dev.orpheus;

import android.annotation.SuppressLint;
import android.content.pm.ApplicationInfo;
import android.os.Looper;
import android.os.Process;
import android.system.ErrnoException;
import android.system.Os;

import java.lang.reflect.Constructor;
import java.lang.reflect.Field;

/**
 * Makes a bare app_process look enough like an app for AudioTrack.
 *
 * <p>The audio server checks that the package name a client reports belongs to its uid. A process
 * started over adb has no package, so this one reports the shell's own. The approach is the one
 * scrcpy uses (Apache-2.0, github.com/Genymobile/scrcpy).
 */
@SuppressLint({"PrivateApi", "DiscouragedPrivateApi"})
final class ShellApp {
    private static final int SHELL_UID = 2000;
    private static final String SHELL_PACKAGE = "com.android.shell";

    private ShellApp() {}

    static void prepare() throws ReflectiveOperationException, ErrnoException {
        // With "Rooted debugging" on, adb hands out root, which owns no package.
        if (Process.myUid() == 0) {
            Os.setgid(SHELL_UID);
            Os.setuid(SHELL_UID);
        }

        Looper.prepareMainLooper();

        Class<?> threadClass = Class.forName("android.app.ActivityThread");
        Constructor<?> constructor = threadClass.getDeclaredConstructor();
        constructor.setAccessible(true);
        Object thread = constructor.newInstance();
        set(threadClass, null, "sCurrentActivityThread", thread);
        set(threadClass, thread, "mSystemThread", true);

        Class<?> bindDataClass = Class.forName("android.app.ActivityThread$AppBindData");
        Constructor<?> bindDataConstructor = bindDataClass.getDeclaredConstructor();
        bindDataConstructor.setAccessible(true);
        Object bindData = bindDataConstructor.newInstance();
        ApplicationInfo info = new ApplicationInfo();
        info.packageName = SHELL_PACKAGE;
        set(bindDataClass, bindData, "appInfo", info);
        set(threadClass, thread, "mBoundApplication", bindData);
    }

    private static void set(Class<?> owner, Object target, String name, Object value)
            throws ReflectiveOperationException {
        Field field = owner.getDeclaredField(name);
        field.setAccessible(true);
        field.set(target, value);
    }
}
