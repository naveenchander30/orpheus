package dev.orpheus;

import android.content.Context;
import android.media.AudioDeviceInfo;
import android.media.AudioManager;
import android.os.Build;
import android.util.Log;

import java.lang.reflect.Method;

/** The media volume of the built-in speaker, through whatever this Android version offers. */
final class MediaVolume implements VolumeKeeper.Speaker {
    private static final String TAG = "Orpheus";
    private static final int STREAM = AudioManager.STREAM_MUSIC;
    private static final int DEVICE_OUT_SPEAKER = 0x2; // AudioSystem's name for it
    private static final int ROLE_OUTPUT = 2;

    private final AudioManager audio;
    private final Output output;

    // Android keeps one volume per output. From Android 14 on, the speaker's can be reached while
    // something else is in use. Before that, only the one of the output in use can.
    private Object perDevice;
    private Object speaker;
    private Method getDeviceVolume;
    private Method setDeviceVolume;

    /** The output tells where the sound goes. It may be null. */
    MediaVolume(Context context, Output output) throws ReflectiveOperationException {
        this.output = output;
        audio = AudioManager.class.getConstructor(Context.class).newInstance(context);
        if (Build.VERSION.SDK_INT >= 34) {
            try {
                findPerDevice(context);
            } catch (ReflectiveOperationException | RuntimeException e) {
                Log.w(TAG, "no volume per device, using the one of the current output", e);
                perDevice = null;
            }
        }
    }

    private void findPerDevice(Context context) throws ReflectiveOperationException {
        Class<?> manager = Class.forName("android.media.AudioDeviceVolumeManager");
        Class<?> info = Class.forName("android.media.VolumeInfo");
        Class<?> device = Class.forName("android.media.AudioDeviceAttributes");
        speaker =
                device.getConstructor(int.class, int.class, String.class)
                        .newInstance(ROLE_OUTPUT, AudioDeviceInfo.TYPE_BUILTIN_SPEAKER, "");
        getDeviceVolume = manager.getMethod("getDeviceVolume", info, device);
        setDeviceVolume = manager.getMethod("setDeviceVolume", info, device);
        perDevice = manager.getConstructor(Context.class).newInstance(context);
        get(); // fails here rather than later
    }

    /** What to ask for, or with a volume of 0 or more, what to set. */
    private static Object volumeInfo(int volume) throws ReflectiveOperationException {
        Class<?> builder = Class.forName("android.media.VolumeInfo$Builder");
        Object request = builder.getConstructor(int.class).newInstance(STREAM);
        if (volume >= 0) {
            builder.getMethod("setVolumeIndex", int.class).invoke(request, volume);
        }
        return builder.getMethod("build").invoke(request);
    }

    @Override
    public boolean isInUse() {
        if (output != null && !output.isOnSpeaker()) {
            return false;
        }
        try {
            Method devices = AudioManager.class.getMethod("getDevicesForStream", int.class);
            return (int) devices.invoke(audio, STREAM) == DEVICE_OUT_SPEAKER;
        } catch (ReflectiveOperationException e) {
            Log.w(TAG, "cannot tell where media plays", e);
            return false;
        }
    }

    @Override
    public boolean isReachable() {
        return perDevice != null || isInUse();
    }

    @Override
    public int get() {
        if (perDevice == null) {
            return audio.getStreamVolume(STREAM);
        }
        try {
            Object info = getDeviceVolume.invoke(perDevice, volumeInfo(-1), speaker);
            return (int) info.getClass().getMethod("getVolumeIndex").invoke(info);
        } catch (ReflectiveOperationException e) {
            throw new IllegalStateException(e);
        }
    }

    @Override
    public void set(int volume) {
        try {
            // Android skips the call per device for the output that is in use.
            if (perDevice == null || isInUse()) {
                audio.setStreamVolume(STREAM, volume, 0);
            } else {
                setDeviceVolume.invoke(perDevice, volumeInfo(volume), speaker);
            }
        } catch (ReflectiveOperationException | RuntimeException e) {
            Log.w(TAG, "cannot set the volume", e); // whoever asked looks at the result
        }
    }

    @Override
    public int max() {
        return audio.getStreamMaxVolume(STREAM);
    }

    @Override
    public int inUse() {
        return audio.getStreamVolume(STREAM);
    }
}
