package hdx.wiegand;

/**
 * Wiegand 事件数据类
 * JNI 构造器签名: (IJJJJI)V
 * 对应 C 结构体 wiegand_event 字段
 */
public class WiegandEvent {
    /** 数据位数，26 或 34 */
    public final int bits;
    /** 解析后的数据值（去掉奇偶校验位之后） */
    public final long data;
    /** 原始数据（含奇偶校验位） */
    public final long raw;
    /** 事件序号 */
    public final long sequence;
    /** 事件时间戳，单位纳秒 */
    public final long timestampNs;
    /**
     * 标志位：
     *   bit0 = WIEGAND_FLAG_PARITY_VALID  (奇偶校验通过)
     *   bit1 = WIEGAND_FLAG_PARITY_CHECKED (已进行校验)
     */
    public final int flags;

    /** 校验位标志常量 */
    public static final int FLAG_PARITY_VALID   = 0x01;
    public static final int FLAG_PARITY_CHECKED = 0x02;

    /**
     * 由 JNI 层调用，参数顺序与签名 (IJJJJI)V 一一对应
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

    /** 是否已进行奇偶校验 */
    public boolean isParityChecked() {
        return (flags & FLAG_PARITY_CHECKED) != 0;
    }

    /** 奇偶校验是否通过 */
    public boolean isParityValid() {
        return (flags & FLAG_PARITY_VALID) != 0;
    }

    @Override
    public String toString() {
        return "WiegandEvent{bits=" + bits
                + ", data=0x" + Long.toHexString(data)
                + ", raw=0x" + Long.toHexString(raw)
                + ", seq=" + sequence
                + ", flags=0x" + Integer.toHexString(flags) + "}";
    }
}
