// Copyright 2026 Joboscan Projects SL
// SPDX-License-Identifier: Apache-2.0
//
// ArduCAM Mini 5MP Plus (OV5642) -> Cheshire VGA, live video in JPEG mode.  v13
//
// v13: DUMP_EVERY_MS > 0 sends one JPEG frame over the UART every DUMP_EVERY_MS, as hex
// between "JPEG_BEGIN <len>" and "JPEG_END" lines. On the PC, jpeg_from_uart.py rebuilds
// the .jpg files (captures for the eye detector). Set DUMP_EVERY_MS to 0 for plain video.
//
// Same camera sequence as the official ArduCAM_Mini_5MP_OV5642_Plus_Functions example
// that works on an Arduino UNO: JPEG 320x240, ~5 KB per frame over SPI. Each frame is
// decoded on the CVA6 with TJpgDec and drawn 2x (640x480) on the VGA framebuffer.
//
// Hardware (Genesys 2, bitstream with USE_ARDUCAM):
//   camera SPI on SPI host CS1 (PMOD JC7..JC10), camera SCCB on the shared I2C bus (JC1/JC2)
//
// Files: sw/tests/arducam_vga.c (this), sw/tests/ov5642/ov5642_jpeg_regs.h,
//        sw/tests/tjpgd/{tjpgd.c,tjpgd.h,tjpgdcnf.h}

#include "regs/cheshire.h"
#include "regs/axi_vga.h"
#include "dif/clint.h"
#include "dif/uart.h"
#include "params.h"
#include "util.h"
#include "printf.h"
#include "sw/device/lib/dif/dif_spi_host.h"
#include "sw/device/lib/dif/dif_i2c.h"
#include "i2c_regs.h"
#include "spi_host_regs.h"

#include "ov5642/ov5642_jpeg_regs.h"
#include "tjpgd/tjpgd.c"   // single-file build, like the VL53L5CX driver

// ---------------- Configuration ----------------

#define CAM_CSID        1               // SPI host CS1 = ArduCAM
#define CAM_SPI_HZ      4000000         // lowered from 6 MHz to test signal integrity
#define I2C_SCL_HZ      100000
#define OV5642_ADDR     0x3C            // 7-bit SCCB address (0x78/0x79)

#define CAM_W           320
#define CAM_H           240
#define SCR_W           640
#define SCR_H           480
#define SCALE           2

#define FB_ADDR         0x81000000UL    // RGB565 framebuffer, 600 KiB
#define FB_BYTES        (SCR_W * SCR_H * 2)
#define JPG_ADDR        0x80C00000UL    // JPEG frame read from the FIFO
#define JPG_MAX         (256 * 1024)

#ifndef DUMP_EVERY_MS
#define DUMP_EVERY_MS   3000            // 0 = no JPEG dump over the UART
#endif

// ArduCHIP registers
#define ARDUCHIP_TEST1  0x00
#define ARDUCHIP_FRAMES 0x01
#define ARDUCHIP_TIM    0x03
#define VSYNC_LEVEL_MASK 0x02
#define ARDUCHIP_FIFO   0x04
#define FIFO_CLEAR_MASK 0x01
#define FIFO_START_MASK 0x02
#define FIFO_RDPTR_RST  0x10
#define FIFO_WRPTR_RST  0x20
#define ARDUCHIP_RESET  0x07
#define BURST_FIFO_READ 0x3C
#define ARDUCHIP_TRIG   0x41
#define CAP_DONE_MASK   0x08
#define VSYNC_MASK      0x01
#define FIFO_SIZE1      0x42
#define FIFO_SIZE2      0x43
#define FIFO_SIZE3      0x44

static dif_spi_host_t spih;
static dif_i2c_t i2c;
static uint64_t core_freq;
static uint64_t rtc_freq;

static void delay_ms(uint64_t ms) { clint_spin_ticks(rtc_freq / 1000 * ms); }
static inline void ign(dif_result_t r) { (void)r; }

// ---------------- SPI (ArduCHIP) ----------------

static int spi_init(void) {
    mmio_region_t base = (mmio_region_t){.base = (void *)&__spih_base_addr__};
    CHECK_CALL(dif_spi_host_init(base, &spih))
    dif_spi_host_reset(&spih);
    dif_spi_host_config_t cfg = {.cpha = 0, .cpol = 0, .full_cycle = false,
                                 .peripheral_clock_freq_hz = core_freq,
                                 .spi_clock = CAM_SPI_HZ};
    CHECK_CALL(dif_spi_host_configure_cs(&spih, cfg, CAM_CSID))
    dif_spi_host_enable(&spih, 1);
    CHECK_CALL(dif_spi_host_output_set_enabled(&spih, 1))
    return 0;
}

static void ac_write(uint8_t reg, uint8_t val) {
    uint8_t tx[2] = {(uint8_t)(reg | 0x80), val};
    dif_spi_host_segment_t seg = {kDifSpiHostSegmentTypeTx,
        {.tx = {.width = kDifSpiHostWidthStandard, .buf = tx, .length = 2}}};
    dif_spi_host_transaction(&spih, CAM_CSID, &seg, 1);
}

static uint8_t ac_read(uint8_t reg) {
    uint8_t tx = reg & 0x7F, rx = 0;
    dif_spi_host_segment_t seg[2] = {
        {kDifSpiHostSegmentTypeTx, {.tx = {.width = kDifSpiHostWidthStandard, .buf = &tx, .length = 1}}},
        {kDifSpiHostSegmentTypeRx, {.rx = {.width = kDifSpiHostWidthStandard, .buf = &rx, .length = 1}}}};
    dif_spi_host_transaction(&spih, CAM_CSID, seg, 2);
    return rx;
}

// ---------------- I2C / SCCB (same approach as the VL53L5CX driver) ----------------

static int i2c_init(void) {
    mmio_region_t base = (mmio_region_t){.base = (void *)&__i2c_base_addr__};
    CHECK_CALL(dif_i2c_init(base, &i2c))
    CHECK_CALL(dif_i2c_host_set_enabled(&i2c, kDifToggleDisabled))
    CHECK_CALL(dif_i2c_reset_fmt_fifo(&i2c))
    CHECK_CALL(dif_i2c_reset_rx_fifo(&i2c))
    dif_i2c_timing_config_t t = {.clock_period_nanos = (uint64_t)(1e9) / core_freq,
                                 .lowest_target_device_speed = kDifI2cSpeedFast,
                                 .scl_period_nanos = 1000000000u / I2C_SCL_HZ,
                                 .sda_fall_nanos = 100,
                                 .sda_rise_nanos = 120};
    dif_i2c_config_t cfg;
    CHECK_CALL(dif_i2c_compute_timing(t, &cfg))
    CHECK_CALL(dif_i2c_configure(&i2c, cfg))
    CHECK_CALL(dif_i2c_host_set_enabled(&i2c, kDifToggleEnabled))
    return 0;
}

static int i2c_wait_idle(void) {
    uint64_t deadline = clint_get_mtime() + rtc_freq / 20;
    dif_i2c_status_t st;
    do {
        if (dif_i2c_get_status(&i2c, &st)) return -1;
        if (st.fmt_fifo_empty && st.host_idle) return 0;
    } while (clint_get_mtime() < deadline);
    return -2;
}

static int i2c_check_nak(void) {
    bool nak = false;
    if (dif_i2c_irq_is_pending(&i2c, kDifI2cIrqNak, &nak)) return -1;
    if (!nak) return 0;
    ign(dif_i2c_host_set_enabled(&i2c, kDifToggleDisabled));
    ign(dif_i2c_reset_fmt_fifo(&i2c));
    ign(dif_i2c_reset_rx_fifo(&i2c));
    ign(dif_i2c_irq_acknowledge(&i2c, kDifI2cIrqNak));
    ign(dif_i2c_host_set_enabled(&i2c, kDifToggleEnabled));
    return -3;
}

static int sccb_write(uint16_t reg, uint8_t val) {
    int s;
    if ((s = i2c_wait_idle())) return s;
    ign(dif_i2c_host_set_enabled(&i2c, kDifToggleDisabled));
    ign(dif_i2c_write_byte(&i2c, OV5642_ADDR << 1, kDifI2cFmtStart, false));
    ign(dif_i2c_write_byte(&i2c, reg >> 8, kDifI2cFmtTx, false));
    ign(dif_i2c_write_byte(&i2c, reg & 0xFF, kDifI2cFmtTx, false));
    ign(dif_i2c_write_byte(&i2c, val, kDifI2cFmtTxStop, false));
    ign(dif_i2c_host_set_enabled(&i2c, kDifToggleEnabled));
    if ((s = i2c_wait_idle())) return s;
    s = i2c_check_nak();
    delay_ms(1);  // as ArduCAM wrSensorReg16_8()
    return s;
}

// STOP after the register address, then a new START for the read (as Arduino Wire)
static int sccb_read(uint16_t reg, uint8_t *val) {
    int s;
    if ((s = i2c_wait_idle())) return s;
    ign(dif_i2c_host_set_enabled(&i2c, kDifToggleDisabled));
    ign(dif_i2c_write_byte(&i2c, OV5642_ADDR << 1, kDifI2cFmtStart, false));
    ign(dif_i2c_write_byte(&i2c, reg >> 8, kDifI2cFmtTx, false));
    ign(dif_i2c_write_byte(&i2c, reg & 0xFF, kDifI2cFmtTxStop, false));
    ign(dif_i2c_host_set_enabled(&i2c, kDifToggleEnabled));
    if ((s = i2c_wait_idle())) return s;
    if ((s = i2c_check_nak())) return s;
    ign(dif_i2c_host_set_enabled(&i2c, kDifToggleDisabled));
    ign(dif_i2c_write_byte(&i2c, (OV5642_ADDR << 1) | 1, kDifI2cFmtStart, false));
    ign(dif_i2c_write_byte(&i2c, 1, kDifI2cFmtRxStop, false));
    ign(dif_i2c_host_set_enabled(&i2c, kDifToggleEnabled));
    uint64_t deadline = clint_get_mtime() + rtc_freq / 20;
    uint8_t lfmt, lrx, ltx, lacq;
    do {
        if (dif_i2c_get_fifo_levels(&i2c, &lfmt, &lrx, &ltx, &lacq)) return -1;
        if ((s = i2c_check_nak())) return s;
        if (clint_get_mtime() > deadline) return -2;
    } while (lrx < 1);
    return dif_i2c_read_byte(&i2c, val) == kDifOk ? 0 : -1;
}

static void vsync_probe(uint32_t ms);

static int sccb_write_table(const ov5642_reg_t *t) {
    int naks = 0;
    for (; !(t->reg == 0xFFFF && t->val == 0xFF); ++t) naks += sccb_write(t->reg, t->val) ? 1 : 0;
    return naks;
}

// ---------------- Camera: same sequence as the working Arduino example ----------------

static int cam_init(void) {
    ac_write(ARDUCHIP_RESET, 0x80); delay_ms(100);   // reset CPLD
    ac_write(ARDUCHIP_RESET, 0x00); delay_ms(100);

    ac_write(ARDUCHIP_TEST1, 0x55);
    uint8_t t = ac_read(ARDUCHIP_TEST1);
    printf("SPI test:  0x%02x %s\r\n", t, t == 0x55 ? "OK" : "FALLO");
    if (t != 0x55) return 1;

    uint8_t vid = 0, pid = 0;
    sccb_write(0xFF, 0x01);
    sccb_read(0x300A, &vid);
    sccb_read(0x300B, &pid);
    printf("OV5642 ID: 0x%02x%02x %s\r\n", vid, pid, (vid == 0x56 && pid == 0x42) ? "OK" : "FALLO");
    if (vid != 0x56 || pid != 0x42) return 2;

    // set_format(JPEG); InitCAM();
    int naks = 0;
    naks += sccb_write(0x3008, 0x80) ? 1 : 0;
    naks += sccb_write_table(ov5642_qvga_preview);
    delay_ms(200);
    naks += sccb_write_table(ov5642_jpeg_capture_qsxga);
    naks += sccb_write_table(ov5642_jpeg_320x240);
    delay_ms(100);
    sccb_write(0x3818, 0xA8);
    sccb_write(0x3621, 0x10);
    sccb_write(0x3801, 0xB0);
    sccb_write(0x4407, 0x08);   // OV5642_MINI_5MP_PLUS
    sccb_write(0x5888, 0x00);
    sccb_write(0x5000, 0xFF);

    ac_write(ARDUCHIP_TIM, VSYNC_LEVEL_MASK);            // VSYNC active high (JPEG)
    naks += sccb_write_table(ov5642_jpeg_320x240);       // OV5642_set_JPEG_size(320x240)
    delay_ms(1000);
    ac_write(ARDUCHIP_FIFO, FIFO_CLEAR_MASK);            // clear_fifo_flag()
    ac_write(ARDUCHIP_FRAMES, 0x00);
    printf("OV5642 en JPEG 320x240 (%d NAK)\r\n", naks);
    vsync_probe(2000);
    return 0;
}

// Measure the sensor frame rate on the live VSYNC pin (ARDUCHIP_TRIG bit 0)
static void vsync_probe(uint32_t ms) {
    uint64_t end = get_mcycle() + core_freq / 1000 * ms;
    uint32_t samples = 0, high = 0, rises = 0;
    uint8_t last = ac_read(ARDUCHIP_TRIG) & VSYNC_MASK;
    while (get_mcycle() < end) {
        uint8_t v = ac_read(ARDUCHIP_TRIG) & VSYNC_MASK;
        samples++; high += v; rises += (v && !last); last = v;
    }
    printf("VSYNC en %d ms: %u frames (%u.%u fps), alto %u%%\r\n", (int)ms, (unsigned)rises,
           (unsigned)(rises * 1000 / ms), (unsigned)(rises * 10000 / ms % 10),
           (unsigned)(high * 100 / (samples ? samples : 1)));
}

static uint32_t cam_fifo_length(void) {
    uint32_t l1 = ac_read(FIFO_SIZE1), l2 = ac_read(FIFO_SIZE2), l3 = ac_read(FIFO_SIZE3) & 0x7F;
    return ((l3 << 16) | (l2 << 8) | l1) & 0x07FFFFF;
}

// Start a capture (flush_fifo, clear_fifo_flag, start_capture)
static void cam_start(void) {
    ac_write(ARDUCHIP_FIFO, FIFO_CLEAR_MASK);
    ac_write(ARDUCHIP_FIFO, FIFO_CLEAR_MASK);
    ac_write(ARDUCHIP_FIFO, FIFO_START_MASK);
}

// Wait for the capture started earlier; returns the FIFO length (0 on timeout)
static uint32_t cam_wait(uint64_t timeout_cycles) {
    uint64_t tmax = get_mcycle() + timeout_cycles;
    while (!(ac_read(ARDUCHIP_TRIG) & CAP_DONE_MASK))
        if (get_mcycle() > tmax) return 0;
    return cam_fifo_length();
}

#define CHUNK 256  // fits the SPI host RX FIFO

// Burst-read len bytes of the FIFO into dst (as read_fifo_burst(): CS held low)
static void cam_read_fifo(uint8_t *dst, uint32_t len) {
    uint8_t cmd = BURST_FIFO_READ;
    dif_spi_host_segment_t s_cmd = {kDifSpiHostSegmentTypeTx,
        {.tx = {.width = kDifSpiHostWidthStandard, .buf = &cmd, .length = 1}}};
    dif_spi_host_transaction_csaat(&spih, CAM_CSID, &s_cmd, 1);
    for (uint32_t done = 0; done < len; done += CHUNK) {
        uint32_t n = MIN(CHUNK, len - done);
        dif_spi_host_segment_t s_rx = {kDifSpiHostSegmentTypeRx,
            {.rx = {.width = kDifSpiHostWidthStandard, .buf = dst + done, .length = n}}};
        if (done + n < len) dif_spi_host_transaction_csaat(&spih, CAM_CSID, &s_rx, 1);
        else                dif_spi_host_transaction(&spih, CAM_CSID, &s_rx, 1);
    }
    ac_write(ARDUCHIP_FIFO, FIFO_CLEAR_MASK);   // clear_fifo_flag()
}

// ---------------- JPEG decode (TJpgDec) ----------------

typedef struct {
    const uint8_t *data;
    uint32_t size, pos;
    volatile uint16_t *fb;
} jpg_src_t;

static uint8_t jd_work[TJPGD_WORKSPACE_SIZE] __attribute__((aligned(8)));

static size_t jd_in(JDEC *jd, uint8_t *buf, size_t n) {
    jpg_src_t *s = (jpg_src_t *)jd->device;
    if (n > s->size - s->pos) n = s->size - s->pos;
    if (buf) memcpy(buf, s->data + s->pos, n);
    s->pos += n;
    return n;
}

// Each decoded block (RGB565) is drawn 2x on the 640x480 framebuffer.
// One 32-bit store writes two horizontally doubled pixels; a fence follows the frame.
static int jd_out(JDEC *jd, void *bitmap, JRECT *r) {
    jpg_src_t *s = (jpg_src_t *)jd->device;
    const uint16_t *src = (const uint16_t *)bitmap;
    uint32_t *fb32 = (uint32_t *)(uintptr_t)s->fb;
    for (uint32_t y = r->top; y <= r->bottom; ++y) {
        uint32_t *d0 = &fb32[(y * SCALE) * (SCR_W / 2) + r->left];
        uint32_t *d1 = d0 + SCR_W / 2;
        for (uint32_t x = r->left; x <= r->right; ++x) {
            uint32_t p = *src++;
            p |= p << 16;
            *d0++ = p;
            *d1++ = p;
        }
    }
    return 1;
}

static int jpeg_draw(const uint8_t *buf, uint32_t len, volatile uint16_t *fb, uint32_t *w, uint32_t *h) {
    // The FIFO may start with dummy bytes: look for the SOI marker FF D8
    uint32_t start = 0;
    while (start + 1 < len && !(buf[start] == 0xFF && buf[start + 1] == 0xD8)) ++start;
    if (start + 1 >= len) return -10;
    jpg_src_t src = {.data = buf + start, .size = len - start, .pos = 0, .fb = fb};
    JDEC jd;
    JRESULT r = jd_prepare(&jd, jd_in, jd_work, sizeof(jd_work), &src);
    if (r != JDR_OK) return -(int)r;
    *w = jd.width; *h = jd.height;
    if (jd.width > CAM_W || jd.height > CAM_H) return -20;
    r = jd_decomp(&jd, jd_out, 0);
    fence();
    return r == JDR_OK ? 0 : -(int)r;
}

// ---------------- JPEG dump over the UART ----------------

// Sends SOI..EOI as hex, 32 bytes per line. ~5 KB frame = ~1 s at 115200 baud.
static void jpeg_dump(const uint8_t *buf, uint32_t len, uint32_t idx) {
    uint32_t s = 0, e = len;
    while (s + 1 < len && !(buf[s] == 0xFF && buf[s + 1] == 0xD8)) ++s;
    for (uint32_t i = len; i >= s + 2; --i)
        if (buf[i - 2] == 0xFF && buf[i - 1] == 0xD9) { e = i; break; }
    static const char hx[] = "0123456789abcdef";
    char line[2 * 32 + 3];
    printf("JPEG_BEGIN %u %u\r\n", (unsigned)idx, (unsigned)(e - s));
    for (uint32_t i = s; i < e; i += 32) {
        uint32_t n = MIN(32, e - i), k = 0;
        for (uint32_t j = 0; j < n; ++j) {
            line[k++] = hx[buf[i + j] >> 4];
            line[k++] = hx[buf[i + j] & 15];
        }
        line[k++] = '\r'; line[k++] = '\n'; line[k] = 0;
        printf("%s", line);
    }
    printf("JPEG_END\r\n");
}

// ---------------- VGA ----------------

static void vga_init(void) {
    void *b = (void *)&__vga_base_addr__;
    *reg32(b, AXI_VGA_CONTROL_REG_OFFSET) = 0;
    *reg32(b, AXI_VGA_CLK_DIV_REG_OFFSET) = core_freq / 25000000;
    *reg32(b, AXI_VGA_HORI_VISIBLE_SIZE_REG_OFFSET) = 640;
    *reg32(b, AXI_VGA_HORI_FRONT_PORCH_SIZE_REG_OFFSET) = 16;
    *reg32(b, AXI_VGA_HORI_SYNC_SIZE_REG_OFFSET) = 96;
    *reg32(b, AXI_VGA_HORI_BACK_PORCH_SIZE_REG_OFFSET) = 48;
    *reg32(b, AXI_VGA_VERT_VISIBLE_SIZE_REG_OFFSET) = 480;
    *reg32(b, AXI_VGA_VERT_FRONT_PORCH_SIZE_REG_OFFSET) = 10;
    *reg32(b, AXI_VGA_VERT_SYNC_SIZE_REG_OFFSET) = 2;
    *reg32(b, AXI_VGA_VERT_BACK_PORCH_SIZE_REG_OFFSET) = 33;
    *reg32(b, AXI_VGA_START_ADDR_LOW_REG_OFFSET) = (uint32_t)FB_ADDR;
    *reg32(b, AXI_VGA_START_ADDR_HIGH_REG_OFFSET) = (uint32_t)(FB_ADDR >> 32);
    *reg32(b, AXI_VGA_FRAME_SIZE_REG_OFFSET) = FB_BYTES;
    *reg32(b, AXI_VGA_BURST_LEN_REG_OFFSET) = 15;
    *reg32(b, AXI_VGA_CONTROL_REG_OFFSET) = 1u << AXI_VGA_CONTROL_ENABLE_BIT;
}

static void fb_bars(volatile uint16_t *fb) {
    static const uint16_t c[8] = {0xFFFF, 0xFFE0, 0x07FF, 0x07E0, 0xF81F, 0xF800, 0x001F, 0x0000};
    for (int y = 0; y < SCR_H; ++y)
        for (int x = 0; x < SCR_W; ++x) fb[y * SCR_W + x] = c[x / (SCR_W / 8)];
    fence();
}

// ---------------- Main ----------------

int main(void) {
    rtc_freq = CHS_REGS->rtc_freq.f.ref_freq;
    core_freq = clint_get_core_freq(rtc_freq, 2500);
    uart_init(&__uart_base_addr__, core_freq, __BOOT_BAUDRATE);
    printf("\r\n== ArduCAM OV5642 -> VGA v13 (SPI 4 MHz, dump JPEG cada %d ms) ==  core %d MHz\r\n",
           DUMP_EVERY_MS, (int)(core_freq / 1000000));

    volatile uint16_t *fb = (volatile uint16_t *)FB_ADDR;
    uint8_t *jpg = (uint8_t *)JPG_ADDR;
    fb_bars(fb);
    vga_init();
    printf("VGA 640x480 activa (barras de color)\r\n");

    if (spi_init() || i2c_init()) { printf("Fallo al iniciar SPI/I2C\r\n"); return 1; }
    int err = cam_init();
    if (err) { printf("Camara no inicializada (error %d)\r\n", err); return err; }

    uint32_t frames = 0, n_timeout = 0, n_badjpg = 0;
    int first = 1;
    uint64_t t_wait = 0, t_rd = 0, t_dec = 0, t_wmax = 0, t_window = get_mcycle();
    uint64_t t_dump = get_mcycle();
    uint32_t n_dump = 0;
    cam_start();
    while (1) {
        // 1) wait for the frame captured while the previous one was being decoded
        uint64_t t0 = get_mcycle();
        uint32_t len = cam_wait(core_freq * 3 / 10);   // 300 ms = ~4 sensor frames at 12.5 fps
        uint64_t t1 = get_mcycle();
        if (len == 0 || len > JPG_MAX) {
            if (n_timeout + n_badjpg < 5 || first)
                printf("Captura fallida: FIFO %u bytes\r\n", (unsigned)len);
            ++n_timeout;
            // A capture that never completes: reset the FIFO pointers and start again
            ac_write(ARDUCHIP_FIFO, FIFO_WRPTR_RST | FIFO_RDPTR_RST);
            cam_start();
            continue;
        }
        // 2) read it, and start the next capture right away (pipelining)
        cam_read_fifo(jpg, len);
        cam_start();
        uint64_t t2 = get_mcycle();
        // 3) decode + draw while the camera captures the next frame
        uint32_t w = 0, h = 0;
        int r = jpeg_draw(jpg, len, fb, &w, &h);
        uint64_t t3 = get_mcycle();
        if (r) {
            if (n_timeout + n_badjpg < 5 || first)
                printf("JPEG no valido (%d), %u bytes, inicio %02x %02x %02x %02x\r\n",
                       r, (unsigned)len, jpg[0], jpg[1], jpg[2], jpg[3]);
            ++n_badjpg;
            continue;
        }
        if (first) {
            printf("Primer frame: %ux%u, %u bytes\r\n", (unsigned)w, (unsigned)h, (unsigned)len);
            first = 0;
        }
        ++frames;
        if (DUMP_EVERY_MS && t3 - t_dump >= core_freq / 1000 * DUMP_EVERY_MS) {
            jpeg_dump(jpg, len, n_dump++);   // the frame just shown on the VGA
            t_dump = t_window = get_mcycle();
            frames = 0; t_wait = t_rd = t_dec = t_wmax = 0;
            continue;                        // keep the dump time out of the FPS stats
        }
        t_wait += t1 - t0; t_rd += t2 - t1; t_dec += t3 - t2;
        if (t1 - t0 > t_wmax) t_wmax = t1 - t0;
        if (t3 - t_window >= core_freq * 2) {
            uint64_t fps10 = frames * 10 * core_freq / (t3 - t_window);
            printf("%d.%d FPS | espera %d ms (max %d), SPI %d ms, JPEG %d ms | %u B | timeouts %u, JPEG malos %u\r\n",
                   (int)(fps10 / 10), (int)(fps10 % 10),
                   (int)(t_wait * 1000 / core_freq / frames), (int)(t_wmax * 1000 / core_freq), (int)(t_rd * 1000 / core_freq / frames),
                   (int)(t_dec * 1000 / core_freq / frames), (unsigned)len,
                   (unsigned)n_timeout, (unsigned)n_badjpg);
            frames = 0; n_timeout = 0; n_badjpg = 0; t_wait = t_rd = t_dec = t_wmax = 0;
            t_window = t3;
        }
    }
    return 0;
}
