package com.example.testkey;

import android.annotation.SuppressLint;
import android.app.Activity;
import android.graphics.Color;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.util.Log;
import android.view.View;
import android.widget.Button;
import android.widget.ScrollView;
import android.widget.TextView;

import com.example.extern_led8_display_for_sc200_gc111.R;

import java.text.SimpleDateFormat;
import java.util.Date;
import java.util.Locale;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;
import java.util.concurrent.atomic.AtomicBoolean;

import hdx.wiegand.WiegandEvent;
import hdx.wiegand.WiegandNative;

/**
 * Wiegand 读卡测试 Activity
 * 后台线程循环调用 nativeWaitEvent() 阻塞读取，
 * 每次读取结果追加到 UI 日志列表，显示数据属性及奇偶校验状态。
 */
@SuppressLint("NewApi")
public class MainActivity extends Activity {

    private static final String TAG = "WiegandTest";

    /** UI 最多保留行数，超出后清掉前半段 */
    private static final int MAX_LOG_LINES = 200;

    private TextView tvStatus;
    private TextView tvLog;
    private ScrollView scrollView;
    private Button btnStart;
    private Button btnStop;
    private Button btnClear;

    private final Handler mainHandler = new Handler(Looper.getMainLooper());
    private ExecutorService executor;

    /** JNI 返回的 native handle，0 表示未打开 */
    private volatile long nativeHandle = 0;

    /** 标记读取线程是否应继续运行 */
    private final AtomicBoolean running = new AtomicBoolean(false);

    /** 日志内容缓冲 */
    private final StringBuilder logBuilder = new StringBuilder();
    private int logLineCount = 0;

    @SuppressLint("SimpleDateFormat")
    private final SimpleDateFormat sdf =
            new SimpleDateFormat("HH:mm:ss.SSS", Locale.getDefault());

    // -----------------------------------------------------------------------
    // Activity 生命周期
    // -----------------------------------------------------------------------

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        setContentView(R.layout.activity_wiegand);

        tvStatus   = (TextView)    findViewById(R.id.tv_wiegand_status);
        tvLog      = (TextView)    findViewById(R.id.tv_wiegand_log);
        scrollView = (ScrollView)  findViewById(R.id.scroll_wiegand);
        btnStart   = (Button)      findViewById(R.id.btn_wiegand_start);
        btnStop    = (Button)      findViewById(R.id.btn_wiegand_stop);
        btnClear   = (Button)      findViewById(R.id.btn_wiegand_clear);

        btnStop.setEnabled(false);

        // 检查 native 库是否加载成功
        if (!WiegandNative.isLibLoaded()) {
            setStatus(getString(R.string.status_lib_load_failed), Color.RED);
            btnStart.setEnabled(false);
        }

        btnStart.setOnClickListener(new View.OnClickListener() {
            @Override
            public void onClick(View v) {
                startReading();
            }
        });

        btnStop.setOnClickListener(new View.OnClickListener() {
            @Override
            public void onClick(View v) {
                stopReading();
            }
        });

        btnClear.setOnClickListener(new View.OnClickListener() {
            @Override
            public void onClick(View v) {
                clearLog();
            }
        });

        setStatus(getString(R.string.status_ready_hint), Color.GRAY);
    }

    @Override
    protected void onDestroy() {
        super.onDestroy();
        stopReading();
    }

    // -----------------------------------------------------------------------
    // 读取控制
    // -----------------------------------------------------------------------

    /**
     * 启动后台读取线程
     */
    private void startReading() {
        if (running.get()) {
            return;
        }
        running.set(true);
        btnStart.setEnabled(false);
        btnStop.setEnabled(true);
        setStatus(getString(R.string.status_reading), Color.parseColor("#2196F3"));

        executor = Executors.newSingleThreadExecutor();
        executor.execute(new Runnable() {
            @Override
            public void run() {
                readLoop();
            }
        });
    }

    /**
     * 停止读取，发送 stop 信号给 native 层
     */
    private void stopReading() {
        if (!running.get()) {
            return;
        }
        running.set(false);

        // 通知 native 层中断阻塞等待
        final long h = nativeHandle;
        if (h != 0) {
            try {
                WiegandNative.nativeStop(h);
            } catch (Exception e) {
                Log.e(TAG, "nativeStop 异常: " + e.getMessage());
            }
        }

        if (executor != null) {
            executor.shutdownNow();
            executor = null;
        }

        mainHandler.post(new Runnable() {
            @Override
            public void run() {
                btnStart.setEnabled(true);
                btnStop.setEnabled(false);
                setStatus(getString(R.string.status_stopped), Color.GRAY);
            }
        });
    }

    // -----------------------------------------------------------------------
    // 后台读取循环（运行在子线程）
    // -----------------------------------------------------------------------

    /**
     * 打开设备并循环读取 Wiegand 事件，直到 running 变为 false 或出错
     */
    private void readLoop() {
        long handle = 0;
        try {
            handle = WiegandNative.nativeOpen();
            nativeHandle = handle;
            Log.i(TAG, "nativeOpen handle=" + handle);
            appendUiLog(getString(R.string.msg_device_open_ok) + handle,
                    Color.parseColor("#4CAF50"));
        } catch (Exception e) {
            Log.e(TAG, "nativeOpen 失败: " + e.getMessage());
            final String msg = getString(R.string.msg_open_failed) + e.getMessage();
            mainHandler.post(new Runnable() {
                @Override
                public void run() {
                    setStatus(msg, Color.RED);
                    btnStart.setEnabled(true);
                    btnStop.setEnabled(false);
                }
            });
            running.set(false);
            return;
        }

        try {
            while (running.get()) {
                WiegandEvent event;
                try {
                    // 阻塞等待，直到有事件或收到 stop 信号
                    event = WiegandNative.nativeWaitEvent(handle);
                } catch (Exception e) {
                    if (!running.get()) {
                        // 正常停止期间的异常，忽略
                        break;
                    }
                    Log.e(TAG, "nativeWaitEvent 异常: " + e.getMessage());
                    appendUiLog("[错误] " + e.getMessage(), Color.RED);
                    break;
                }

                if (event == null) {
                    // null 表示收到 stop 信号或设备关闭，正常退出
                    break;
                }

                onEventReceived(event);
            }
        } finally {
            // 确保资源释放
            try {
                WiegandNative.nativeClose(handle);
                nativeHandle = 0;
                Log.i(TAG, "nativeClose 完成");
            } catch (Exception e) {
                Log.e(TAG, "nativeClose 异常: " + e.getMessage());
            }
        }

        running.set(false);
        mainHandler.post(new Runnable() {
            @Override
            public void run() {
                btnStart.setEnabled(true);
                btnStop.setEnabled(false);
                setStatus(getString(R.string.status_stopped), Color.GRAY);
            }
        });
    }

    // -----------------------------------------------------------------------
    // 事件处理
    // -----------------------------------------------------------------------

    /**
     * 将一个 Wiegand 事件格式化后显示到 UI
     *
     * 驱动 flags 语义（来自 wiegand.c）：
     *   flags = 0x00                          → 长度合法 + 奇偶校验通过（正常）
     *   flags & FLAG_PARITY_ERROR  != 0       → 奇偶校验失败
     *   flags & FLAG_FIFO_OVERFLOW != 0       → FIFO 溢出，有数据被丢弃
     *
     * 格式：[时间] W位数 | data=十进制(0x十六进制) | raw=0x原始 | seq=序号 | 校验状态 | flags
     *
     * @param event JNI 返回的事件对象
     */
    private void onEventReceived(WiegandEvent event) {
        // 奇偶校验状态
        // 驱动只在失败时设置 FLAG_PARITY_ERROR，flags=0x00 即表示通过
        String parityText;
        int parityColor;
        if (event.isParityOk()) {
            parityText  = getString(R.string.parity_ok);
            parityColor = Color.parseColor("#4CAF50"); // 绿色：通过
        } else {
            parityText  = getString(R.string.parity_ng);
            parityColor = Color.parseColor("#F44336"); // 红色：失败
        }

        // FIFO 溢出提示（有事件被驱动丢弃）
        String overflowText = event.isFifoOverflow() ? getString(R.string.fifo_overflow) : "";

        // 将 native 纳秒时间戳转为可读时间
        String time = sdf.format(new Date(event.timestampNs / 1000000L));

        // 拼接一行日志
        String line = String.format(Locale.getDefault(),
                "[%s] W%d | data=%d(0x%X) | raw=0x%X | seq=%d | %s | flags=0x%02X%s",
                time,
                event.bits,
                event.data,
                event.data,
                event.raw,
                event.sequence,
                parityText,
                event.flags,
                overflowText);

        Log.i(TAG, line);
        appendUiLog(line, parityColor);
    }

    // -----------------------------------------------------------------------
    // UI 辅助方法
    // -----------------------------------------------------------------------

    /**
     * 在主线程向日志区追加一行文字
     *
     * @param line      要追加的文本
     * @param lineColor 文字颜色（暂统一用 tvLog 默认色，颜色参数留作扩展）
     */
    private void appendUiLog(final String line, final int lineColor) {
        mainHandler.post(new Runnable() {
            @Override
            public void run() {
                // 超过最大行数时清掉前半段，避免内存无限增长
                if (logLineCount >= MAX_LOG_LINES) {
                    logBuilder.delete(0, logBuilder.length() / 2);
                    logLineCount = MAX_LOG_LINES / 2;
                }
                logBuilder.append(line).append('\n');
                logLineCount++;
                tvLog.setText(logBuilder.toString());
                // 自动滚动到底部
                scrollView.post(new Runnable() {
                    @Override
                    public void run() {
                        scrollView.fullScroll(ScrollView.FOCUS_DOWN);
                    }
                });
            }
        });
    }

    /**
     * 设置顶部状态栏文字和颜色
     *
     * @param text  状态文字
     * @param color 文字颜色
     */
    private void setStatus(String text, int color) {
        tvStatus.setText(text);
        tvStatus.setTextColor(color);
    }

    /**
     * 清除日志区内容
     */
    private void clearLog() {
        logBuilder.setLength(0);
        logLineCount = 0;
        tvLog.setText("");
    }
}
