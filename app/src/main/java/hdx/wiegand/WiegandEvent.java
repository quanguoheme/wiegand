package hdx.wiegand;

/**
 * Wiegand 事件数据类
 *
 * JNI 构造器签名：(IJJJJI)V，参数顺序：
 *   int  bits        -- 数据位数（26 或 34）
 *   long data        -- 解析后的卡号数据（去掉奇偶校验位）
 *   long raw         -- 原始数据（含奇偶校验位）
 *   long sequence    -- 事件序号
 *   long timestampNs -- 事件时间戳（纳秒）
 *   int  flags       -- 标志位
 *
 * flags 定义（来自内核 linux/wiegand.h，驱动 wiegand.c 第 217-218 行）：
 *   flags = 0x00                          → 校验通过（正常）
 *   flags & WIEGAND_EVENT_FLAG_PARITY_ERROR != 0 → 奇偶校验失败
 *   flags & WIEGAND_EVENT_FLAG_FIFO_OVERFLOW != 0 → FIFO 溢出，有数据丢失
 */
public class WiegandEvent {

    /**
     * 奇偶校验失败标志
     * 驱动代码：if (!parity_valid) event.flags |= WIEGAND_EVENT_FLAG_PARITY_ERROR;
     * flags=0x00 时表示校验通过；该位被置位时表示校验失败
     */
    public static final int FLAG_PARITY_ERROR   = 0x01;

    /**
     * FIFO 溢出标志：上层读取速度落后，有事件被丢弃
     * 驱动代码：event.flags |= WIEGAND_EVENT_FLAG_FIFO_OVERFLOW;
     */
    public static final int FLAG_FIFO_OVERFLOW  = 0x02;

    /** 数据位数，26（Wiegand26）或 34（Wiegand34） */
    public final int bits;

    /** 解析后的卡号数据（去掉首尾奇偶校验位后的有效位） */
    public final long data;

    /** 原始数据（含奇偶校验位的完整位流） */
    public final long raw;

    /** 事件序号，从 1 开始递增，重启后重置 */
    public final long sequence;

    /** 事件时间戳，单位纳秒，来自 ktime_get_ns() */
    public final long timestampNs;

    /**
     * 标志位原始值
     * 正常情况下为 0x00（长度合法 + 奇偶校验通过）
     */
    public final int flags;

    /**
     * 由 JNI 层调用，参数顺序与签名 (IJJJJI)V 严格对应
     */
    public WiegandEvent(int bits, long data, long raw, long sequence,
                        long timestampNs, int flags) {
        this.bits        = bits;
        this.data        = data;
        this.raw         = raw;
        this.sequence    = sequence;
        this.timestampNs = timestampNs;
        this.flags       = flags;
    }

    /**
     * 奇偶校验是否通过
     * 驱动只在校验失败时才设置 FLAG_PARITY_ERROR，
     * 因此 flags=0x00 即代表校验通过。
     *
     * @return true 表示奇偶校验通过
     */
    public boolean isParityOk() {
        return (flags & FLAG_PARITY_ERROR) == 0;
    }

    /**
     * 是否发生了 FIFO 溢出（有事件被驱动丢弃）
     *
     * @return true 表示本事件之前有事件因 FIFO 满而被丢弃
     */
    public boolean isFifoOverflow() {
        return (flags & FLAG_FIFO_OVERFLOW) != 0;
    }

    @Override
    public String toString() {
        return "WiegandEvent{bits=" + bits
                + ", data=0x" + Long.toHexString(data)
                + ", raw=0x" + Long.toHexString(raw)
                + ", seq=" + sequence
                + ", parityOk=" + isParityOk()
                + ", flags=0x" + Integer.toHexString(flags) + "}";
    }
}
