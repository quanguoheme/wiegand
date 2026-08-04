package hdx.wiegand;

import android.util.Log;

/**
 * Wiegand JNI 接口类
 *
 * 对应的 so 文件位于系统 /vendor/lib64/ 目录下，无需打包进 APK。
 * Android 系统会自动在 /vendor/lib64 中搜索 vendor 提供的共享库。
 *
 * JNI 注册信息（来自 WiegandJni.cpp）：
 *   Native 类名：hdx/wiegand/WiegandNative
 *   Event  类名：hdx/wiegand/WiegandEvent
 *   Event 构造器签名：(IJJJJI)V
 *
 * 方法映射：
 *   nativeOpen()              -> ()J
 *   nativeWaitEvent(long)     -> (J)Lhdx/wiegand/WiegandEvent;
 *   nativeStop(long)          -> (J)V
 *   nativeClose(long)         -> (J)V
 */
public class WiegandNative {

    private static final String TAG = "WiegandNative";

    /**
     * so 库名称（不含 lib 前缀和 .so 后缀）
     * 对应 /vendor/lib64/libhdxwiegand.so
     * 如实际库名不同，请修改此处
     */
    private static final String LIB_NAME = "hdxwiegand";

    /** 标记 native 库是否加载成功 */
    private static boolean sLibLoaded = false;

    static {
        try {
            System.loadLibrary(LIB_NAME);
            sLibLoaded = true;
            Log.i(TAG, "lib" + LIB_NAME + ".so 加载成功");
        } catch (UnsatisfiedLinkError e) {
            sLibLoaded = false;
            Log.e(TAG, "lib" + LIB_NAME + ".so 加载失败，请确认 /vendor/lib64/lib"
                    + LIB_NAME + ".so 存在且具有访问权限: " + e.getMessage());
        }
    }

    /**
     * 查询 native 库是否已成功加载
     *
     * @return true 表示加载成功
     */
    public static boolean isLibLoaded() {
        return sLibLoaded;
    }

    // -----------------------------------------------------------------------
    // Native 方法声明（与 WiegandJni.cpp kMethods 注册完全对应）
    // -----------------------------------------------------------------------

    /**
     * 打开 /dev/wiegand 设备，返回 native 句柄
     *
     * @return native handle（非 0 表示成功）
     * @throws java.io.IOException 打开设备失败时抛出
     */
    public static native long nativeOpen();

    /**
     * 阻塞等待一个 Wiegand 事件
     * 若收到 stop 信号或设备关闭，则返回 null
     *
     * @param nativeHandle {@link #nativeOpen()} 返回的 handle
     * @return WiegandEvent 对象；null 表示已停止
     * @throws java.io.IOException 读取出错时抛出
     */
    public static native WiegandEvent nativeWaitEvent(long nativeHandle);

    /**
     * 向 native 层发送停止信号，使 {@link #nativeWaitEvent(long)} 返回 null
     * 可在任意线程调用
     *
     * @param nativeHandle {@link #nativeOpen()} 返回的 handle
     */
    public static native void nativeStop(long nativeHandle);

    /**
     * 关闭设备文件描述符并释放 native 内存
     * 调用后 nativeHandle 不可再使用
     *
     * @param nativeHandle {@link #nativeOpen()} 返回的 handle
     */
    public static native void nativeClose(long nativeHandle);
}
