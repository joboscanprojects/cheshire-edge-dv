// Copyright 2026 Joboscan Projects SL
// SPDX-License-Identifier: Apache-2.0
//
// ArduCAM Mini 5MP Plus (OV5642) -> deteccion de ojos y ojos abiertos/cerrados en el CVA6.  v14
//
// Por frame: captura JPEG 320x240 por SPI -> TJpgDec en gris -> 96x96 (como to_96 de PIL)
// -> detector EyeNet INT8 -> pareja de ojos -> franja 64x32 (como crop_strip) -> clasificador
// INT8 -> VGA 640x480 con la imagen, los ojos, la franja ampliada y el estado.
// Al arrancar comprueba las dos redes con sus vectores golden (bit a bit).
//
// Se ejecuta desde DRAM (no cabe en los 64 KB de la SPM):  ./mk_dram_sd.sh sw/tests/arducam_eyes
//
// Ficheros: sw/tests/arducam_eyes.c (este), sw/tests/ov5642/ov5642_jpeg_regs.h,
//   sw/tests/tjpgd/{tjpgd.c, tjpgd.h, tjpgdcnf.h}, sw/tests/eyes/{eyes_cls.*, eyes_cls_test.c,
//   eyes_params.h, eyes_golden.h, eyenet.*, eyenet_test.c, eyenet_params.h, eyenet_golden.h,
//   img_resample.c, font5x7.h}

// v15 (P3): igual que v14 (pantalla con escrituras de 64 bits y remuestreo desenrollado), con el detector y el clasificador en el coprocesador CV-X-IF edge_cvxif
// (dot8 / requant). Con -DP3_CVXIF=0 se compila la version de P1 para comparar.
#define FB_IDMA 0
#define FB_IDMA_LLEN 0
#include "regs/cheshire.h"
#include "regs/axi_vga.h"
#include "dif/clint.h"
#include "dif/uart.h"
#include "params.h"
#include "util.h"
#include "printf.h"
#include "dif/dma.h"
#include "sw/device/lib/dif/dif_spi_host.h"
#include "sw/device/lib/dif/dif_i2c.h"
#include "i2c_regs.h"
#include "spi_host_regs.h"

#include "ov5642/ov5642_jpeg_regs.h"
// TJpgDec en escala de grises (1 byte por pixel): se salta la IDCT de color y la conversion RGB
#define JD_FORMAT 2
#include "tjpgd/tjpgd.c"   // build de un solo fichero, como el driver del VL53L5CX

// Redes y preprocesado (buffers en DRAM, por encima del programa)
#define EYES_PRINTF printf
#define EYES_NO_MAIN
#ifndef P3_CVXIF
#define P3_CVXIF 1                      // 1 = detector y clasificador con el coprocesador edge_cvxif
#endif
#if P3_CVXIF
#define EYES_CVXIF                      // clasificador: conv con dot8 / requant
#define EYENET_CVXIF                    // detector: 1x1 kernels B, 3x3 kernels A (eyenet_use_cvxif = 7)
#endif
#define EYES_BUF_ADDR   0x80D00000UL    // clasificador: 36 KB
#ifndef P2_NPU
#define P2_NPU 1                        // 1 = capas 1x1 del detector en el acelerador edge_npu (P2)
#endif
#if P2_NPU
#define EYENET_NPU
#endif
#define EYENET_BUF_ADDR 0x80E00000UL    // detector: 112 KB
#include "eyes/eyes_cls.c"
#include "eyes/eyes_cls_test.c"
#include "eyes/eyenet.c"
#include "eyes/eyenet_test.c"
#include "eyes/img_resample.c"
#include "eyes/font5x7.h"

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
#define FB_ADDR2        0x81200000UL    // segundo framebuffer (doble buffer), 600 KiB
#ifndef FB_DBUF
#define FB_DBUF 1                       // 1 = doble buffer en la VGA
#endif
#define FB_BYTES        (SCR_W * SCR_H * 2)
#define JPG_ADDR        0x80C00000UL    // JPEG frame read from the FIFO
#define JPG_MAX         (256 * 1024)

#ifndef CAM_BW
#define CAM_BW          1               // 1 = sensor en blanco y negro (menos datos de color)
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

// ---------------- VGA ----------------

static uintptr_t vga_front = FB_ADDR;          // buffer que esta mostrando la VGA
static uint64_t fb_swap_t = 0;                  // cuando se cambio por ultima vez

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
    *reg32(b, AXI_VGA_START_ADDR_LOW_REG_OFFSET) = (uint32_t)vga_front;
    *reg32(b, AXI_VGA_START_ADDR_HIGH_REG_OFFSET) = (uint32_t)((uint64_t)vga_front >> 32);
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

// ---------------- JPEG -> gris 320x240 (TJpgDec, JD_FORMAT 2) ----------------

typedef struct {
    const uint8_t *data;
    uint32_t size, pos;
    uint8_t *gray;
} jpg_src_t;

static uint8_t jd_work[TJPGD_WORKSPACE_SIZE] __attribute__((aligned(8)));
static uint8_t gray[CAM_W * CAM_H];

static size_t jd_in(JDEC *jd, uint8_t *buf, size_t n) {
    jpg_src_t *s = (jpg_src_t *)jd->device;
    if (n > s->size - s->pos) n = s->size - s->pos;
    if (buf) memcpy(buf, s->data + s->pos, n);
    s->pos += n;
    return n;
}

static int jd_out(JDEC *jd, void *bitmap, JRECT *r) {
    jpg_src_t *s = (jpg_src_t *)jd->device;
    const uint8_t *src = (const uint8_t *)bitmap;
    int w = r->right - r->left + 1;
    for (int y = r->top; y <= r->bottom; ++y, src += w)
        memcpy(s->gray + y * CAM_W + r->left, src, w);
    return 1;
}

static int jpeg_gray(const uint8_t *buf, uint32_t len, uint8_t *out) {
    uint32_t start = 0;
    while (start + 1 < len && !(buf[start] == 0xFF && buf[start + 1] == 0xD8)) ++start;
    if (start + 1 >= len) return -10;
    jpg_src_t src = {.data = buf + start, .size = len - start, .pos = 0, .gray = out};
    JDEC jd;
    JRESULT r = jd_prepare(&jd, jd_in, jd_work, sizeof(jd_work), &src);
    if (r != JDR_OK) return -(int)r;
    if (jd.width != CAM_W || jd.height != CAM_H) return -20;
    r = jd_decomp(&jd, jd_out, 0);
    return r == JDR_OK ? 0 : -(int)r;
}

// ---------------- Dibujo en la VGA (RGB565, 640x480) ----------------

#define RGB(r, g, b) (uint16_t)((((r) >> 3) << 11) | (((g) >> 2) << 5) | ((b) >> 3))
#define C_GREEN RGB(0, 230, 0)
#define C_RED   RGB(255, 40, 40)
#define C_YEL   RGB(255, 220, 0)
#define C_GRAY  RGB(110, 110, 110)
#define C_WHITE RGB(255, 255, 255)
#define C_BLACK RGB(0, 0, 0)

static uint32_t gray2fb[256];               // gris -> 2 pixeles RGB565 en una palabra

static void fb_init_lut(void) {
    for (int g = 0; g < 256; ++g) {
        uint32_t p = RGB(g, g, g);
        gray2fb[g] = p | (p << 16);
    }
}

// imagen gris 320x240 ampliada x2 a toda la pantalla
// Imagen gris 320x240 ampliada x2 en el framebuffer 640x480. Cada escritura al framebuffer
// (DRAM, cache write-through) es una transaccion: con sd van 4 pixeles por escritura (antes sw, 2).
static void fb_gray2x(volatile uint16_t *fb, const uint8_t *g) {
    uint64_t *fb64 = (uint64_t *)(uintptr_t)fb;
    for (int y = 0; y < CAM_H; ++y) {
        uint64_t *d0 = fb64 + (2 * y) * (SCR_W / 4), *d1 = d0 + SCR_W / 4;
        const uint8_t *s = g + y * CAM_W;
        for (int x = 0; x < CAM_W / 2; ++x) {
            const uint64_t w = (uint64_t)gray2fb[s[2 * x]] | (uint64_t)gray2fb[s[2 * x + 1]] << 32;
            d0[x] = w;
            d1[x] = w;
        }
    }
}

// Filas completas [y0, y1] de un color, con sd (4 pixeles por escritura)
// ---- framebuffer con iDMA (P2 paso 7)
#ifndef FB_IDMA
#define FB_IDMA 1
#endif
#define FB_ROW_B   (SCR_W * 2)                  // 1280 B por fila de pantalla
#define FB_RB_ROWS 8                            // filas de camara por bloque
#define FB_RB_UNC  0x14008000UL                 // 2 bloques de 10 KB en la SPM, alias sin cache
static int fb_dma_ok = 0;

static int fb_dma_checked = 0;                   // el primer marco por iDMA se comprueba entero

// Espera al trabajo 'id' (terminan en orden; IDs de 32 bits). 0 = listo, -1 = tiempo agotado.
static int fb_dma_wait(uint64_t id) {
    for (uint32_t n = 0; n < 2000000; ++n)
        if ((int32_t)((uint32_t)*sys_dma_done_ptr() - (uint32_t)id) >= 0) return 0;
    printf("iDMA: tiempo agotado esperando id %d (done %d): se vuelve a la CPU\r\n", (int)id,
           (int)*sys_dma_done_ptr());
    fb_dma_ok = 0;
    return -1;
}

// variante D de fb_stress: nada de SPM (el iDMA leyendo de la SPM cuelga el sistema con la VGA activa)
#ifndef FB_VGA_RESYNC
#define FB_VGA_RESYNC 0                         // 1: reiniciar la VGA despues de cada marco por iDMA
#endif
#ifndef FB_IDMA_LLEN
#define FB_IDMA_LLEN 2                          // rafagas de 2^2 = 4 beats (32 B): la VGA no se queda sin datos
#endif
#define FB_IDMA_CONF ((1u << IDMA_REG64_2D_CONF_SRC_REDUCE_LEN_BIT) |                \
                      (1u << IDMA_REG64_2D_CONF_DST_REDUCE_LEN_BIT) |                \
                      ((uint64_t)FB_IDMA_LLEN << IDMA_REG64_2D_CONF_SRC_MAX_LLEN_OFFSET) | \
                      ((uint64_t)FB_IDMA_LLEN << IDMA_REG64_2D_CONF_DST_MAX_LLEN_OFFSET))
static uint64_t fb_dma_dup_rows(volatile uint16_t *fb, int nrows) {
    return sys_dma_2d_memcpy((uintptr_t)fb + FB_ROW_B, (uintptr_t)fb, FB_ROW_B, 2 * FB_ROW_B,
                             2 * FB_ROW_B, nrows, FB_IDMA_CONF);
}

static int fb_dma_init(volatile uint16_t *fb) {
    if (!FB_IDMA || !CHS_REGS->hw_features.f.dma) return 0;
    fb_dma_ok = 1;
    uint64_t *f64 = (uint64_t *)(uintptr_t)fb;
    for (int i = 0; i < 2 * SCR_W / 4; ++i) f64[i] = 0x5A5A000000000000ull | i;   // filas 0 y 1
    fence();
    if (fb_dma_wait(fb_dma_dup_rows(fb, 1))) return 0;
    fence();
    for (int i = 0; i < SCR_W / 4; ++i)
        if (f64[SCR_W / 4 + i] != (0x5A5A000000000000ull | i)) return 0;
    return 1;
}

static void fb_gray2x(volatile uint16_t *fb, const uint8_t *g);
static void fb_gray2x_dma(volatile uint16_t *fb, const uint8_t *g) {
    uint64_t *fb64 = (uint64_t *)(uintptr_t)fb;
    for (int y = 0; y < CAM_H; ++y) {              // solo las filas pares: la mitad de escrituras
        uint64_t *d = fb64 + (2 * y) * (SCR_W / 4);
        const uint8_t *s = g + y * CAM_W;
        for (int x = 0; x < CAM_W / 2; ++x)
            d[x] = (uint64_t)gray2fb[s[2 * x]] | (uint64_t)gray2fb[s[2 * x + 1]] << 32;
    }
    fence();
    if (fb_dma_wait(fb_dma_dup_rows(fb, CAM_H))) { fb_gray2x(fb, g); return; }
    fence();                                       // el dibujo de encima va despues
    static int vga_resynced = 0;                   // axi_vga no se realinea sola si pierde un dato
    if (FB_VGA_RESYNC || !vga_resynced) { vga_init(); vga_resynced = 1; }
    if (!fb_dma_checked) {                         // primer marco: comparar con fb_gray2x
        fb_dma_checked = 1;
        int bad = 0, first = -1;
        for (int y = 0; y < SCR_H; ++y)
            for (int x = 0; x < SCR_W / 4; ++x) {
                const uint8_t *s = g + (y / 2) * CAM_W + 2 * x;
                uint64_t w = (uint64_t)gray2fb[s[0]] | (uint64_t)gray2fb[s[1]] << 32;
                if (fb64[y * (SCR_W / 4) + x] != w) { if (first < 0) first = y * (SCR_W / 4) + x; ++bad; }
            }
        printf("iDMA: primer marco %s", bad ? "DISTINTO" : "identico a fb_gray2x\r\n");
        if (bad) {
            printf(" (%d palabras, la primera en fila %d col %d): se vuelve a la CPU\r\n", bad,
                   first / (SCR_W / 4), 4 * (first % (SCR_W / 4)));
            fb_dma_ok = 0;
            fb_gray2x(fb, g);
        }
    }
}

static void fb_gray2x_any(volatile uint16_t *fb, const uint8_t *g) {
    if (fb_dma_ok) fb_gray2x_dma(fb, g);
    else fb_gray2x(fb, g);
}

// ---- doble buffer (P2 paso 8)
// buffer donde dibujar la siguiente imagen: el que no se ve
static volatile uint16_t *fb_back(void) {
    return (volatile uint16_t *)(FB_DBUF && vga_front == FB_ADDR ? FB_ADDR2 : FB_ADDR);
}
// la VGA sigue leyendo el buffer anterior hasta acabar el marco en curso (<= 16,7 ms)
static void fb_wait_free(void) {
    if (FB_DBUF) while (get_mcycle() - fb_swap_t < core_freq / 40) {}
}
// muestra 'fb': axi_vga toma la direccion nueva al empezar el siguiente marco
static void fb_present(volatile uint16_t *fb) {
    if (!FB_DBUF) return;
    fence();                                    // todo lo dibujado ya esta en memoria
    vga_front = (uintptr_t)fb;
    *reg32((void *)&__vga_base_addr__, AXI_VGA_START_ADDR_LOW_REG_OFFSET) = (uint32_t)vga_front;
    fb_swap_t = get_mcycle();
}

static void fill_rows(volatile uint16_t *fb, int y0, int y1, uint16_t c) {
    uint64_t *d = (uint64_t *)(uintptr_t)fb + y0 * (SCR_W / 4);
    const uint64_t w = 0x0001000100010001ull * c;
    for (int i = 0; i < (y1 - y0 + 1) * (SCR_W / 4); ++i) d[i] = w;
}

static inline void px(volatile uint16_t *fb, int x, int y, uint16_t c) {
    if ((unsigned)x < SCR_W && (unsigned)y < SCR_H) fb[y * SCR_W + x] = c;
}

static void rect(volatile uint16_t *fb, int x0, int y0, int x1, int y1, uint16_t c, int t) {
    for (int k = 0; k < t; ++k) {
        for (int x = x0; x <= x1; ++x) px(fb, x, y0 + k, c), px(fb, x, y1 - k, c);
        for (int y = y0; y <= y1; ++y) px(fb, x0 + k, y, c), px(fb, x1 - k, y, c);
    }
}

static void fill(volatile uint16_t *fb, int x0, int y0, int x1, int y1, uint16_t c) {
    for (int y = y0; y <= y1; ++y)
        for (int x = x0; x <= x1; ++x) px(fb, x, y, c);
}

static void cross(volatile uint16_t *fb, int x, int y, uint16_t c) {
    for (int k = -7; k <= 7; ++k)
        for (int t = -1; t <= 1; ++t) px(fb, x + k, y + t, c), px(fb, x + t, y + k, c);
}

// texto 5x7 escalado s veces
static void text(volatile uint16_t *fb, int x, int y, const char *str, uint16_t c, int s) {
    for (; *str; ++str, x += 6 * s) {
        const glyph_t *g = 0;
        for (unsigned i = 0; i < sizeof(FONT) / sizeof(FONT[0]); ++i)
            if (FONT[i].c == *str) g = &FONT[i];
        if (!g) continue;
        for (int r = 0; r < 7; ++r)
            for (int col = 0; col < 5; ++col)
                if (g->row[r] >> (4 - col) & 1)
                    fill(fb, x + col * s, y + r * s, x + col * s + s - 1, y + r * s + s - 1, c);
    }
}

// entero -> texto (sin sprintf)
static char *itoa10(int v, char *p) {
    char tmp[12];
    int n = 0;
    if (v < 0) *p++ = '-', v = -v;
    do tmp[n++] = '0' + v % 10, v /= 10; while (v);
    while (n) *p++ = tmp[--n];
    *p = 0;
    return p;
}

// ---------------- Main ----------------

#define PREVIEW_X (SCR_W - 4 * 64 - 8)   // franja 64x32 ampliada x4 arriba a la derecha
_Static_assert(PREVIEW_X % 4 == 0, "la vista x4 se escribe con sd: PREVIEW_X multiplo de 4");
#define PREVIEW_Y 8
#define CLOSED_ALERT 3                    // frames seguidos con ojos cerrados para la alerta

static uint8_t in96[96 * 96];
static uint8_t strip[64 * 32];
static int32_t det_out[3 * 12 * 12];

int main(void) {
    rtc_freq = CHS_REGS->rtc_freq.f.ref_freq;
    core_freq = clint_get_core_freq(rtc_freq, 2500);
    uart_init(&__uart_base_addr__, core_freq, __BOOT_BAUDRATE);
    printf("\r\n== OV5642 -> ojos abiertos/cerrados en CVA6, v18 (P3 edge_cvxif: %s, P2 edge_npu: %s) ==  core %d MHz\r\n",
           P3_CVXIF ? "SI" : "NO", P2_NPU ? "SI" : "NO", (int)(core_freq / 1000000));

    volatile uint16_t *fb = (volatile uint16_t *)FB_ADDR;
    uint8_t *jpg = (uint8_t *)JPG_ADDR;
    fb_init_lut();
    fb_bars(fb);
    vga_init();
    fb_dma_ok = fb_dma_init(fb);
    printf("framebuffer: %s\r\n", fb_dma_ok ? "iDMA (CPU filas pares, iDMA 2D duplica, rafagas cortas)"
                                             : "CPU (fb_gray2x)");
    fb_bars(fb);
    // 1) las dos redes, bit a bit contra sus vectores golden
    int bad = eyes_cls_selftest() + eyenet_selftest();
    printf("%s\r\n", bad ? "REDES: FALLO en los vectores golden" : "REDES: OK (bit a bit)");
    printf("VGA: %s\r\n", FB_DBUF ? "doble buffer (0x81000000 / 0x81200000)" : "un buffer");
#if P2_NPU
    printf("edge_npu: %d capas 1x1 del detector en el acelerador%s\r\n", eyenet_npu_init(),
           eyenet_npu_init() ? "" : " (NO PRESENTE: todo en CPU/edge_cvxif)");
#endif

    // 2) camara
    if (spi_init() || i2c_init()) { printf("Fallo al iniciar SPI/I2C\r\n"); return 1; }
    int err = cam_init();
    if (err) { printf("Camara no inicializada (error %d)\r\n", err); return err; }
#if CAM_BW
    sccb_write(0x5001, 0xFF);   // efecto especial "BW" de la libreria ArduCAM
    sccb_write(0x5580, 0x18);
    sccb_write(0x5585, 0x80);
    sccb_write(0x5586, 0x80);
    printf("sensor en blanco y negro\r\n");
#endif

    const uint64_t ms = core_freq / 1000;
    uint32_t frame = 0, n_fail = 0, closed_run = 0;
    uint64_t t_prev = get_mcycle();
    cam_start();
    while (1) {
        // captura (la siguiente se lanza nada mas leer esta: se solapa con el procesado)
        uint64_t t0 = get_mcycle();
        uint32_t len = cam_wait(core_freq * 3 / 10);
        uint64_t tw = get_mcycle();
        if (len == 0 || len > JPG_MAX) {
            if (++n_fail < 5) printf("captura fallida: FIFO %u bytes\r\n", (unsigned)len);
            ac_write(ARDUCHIP_FIFO, FIFO_WRPTR_RST | FIFO_RDPTR_RST);
            cam_start();
            continue;
        }
        cam_read_fifo(jpg, len);
        cam_start();
        uint64_t t1 = get_mcycle();
        int r = jpeg_gray(jpg, len, gray);
        uint64_t t2 = get_mcycle();
        if (r) {
            if (++n_fail < 5) printf("JPEG no valido (%d), %u bytes\r\n", r, (unsigned)len);
            continue;
        }

        // detector
        pre_map_t map;
        pre_to96(gray, in96, &map);
        uint64_t t3 = get_mcycle();
        eyenet_run(in96, det_out, 0);
        eyenet_det_t dets[16], e[2];
        int nd = eyenet_decode(det_out, dets, 16);
        int pair = eyenet_pick_pair(dets, nd, e);
        uint64_t t4 = get_mcycle();

        // franja + clasificador
        float ex[2], ey[2];
        int box[4] = {0, 0, 0, 0}, cls = -1;
        float p_close = 0.0f;
        if (pair) {
            for (int k = 0; k < 2; ++k) pre_back(&map, e[k].x, e[k].y, &ex[k], &ey[k]);
            if (pre_strip(gray, ex[0], ey[0], ex[1], ey[1], strip, box) == 0)
                cls = eyes_cls_run(strip, &p_close, 0);
        }
        uint64_t t5 = get_mcycle();
        closed_run = cls == 1 ? closed_run + 1 : 0;

        // pantalla
        fb = fb_back();                     // se dibuja en el buffer que no se ve
        fb_wait_free();
        fb_gray2x_any(fb, gray);
        uint16_t st = cls < 0 ? C_GRAY : cls == 1 ? (closed_run >= CLOSED_ALERT ? C_RED : C_YEL) : C_GREEN;
        for (int k = 0; k < nd; ++k)       // todas las detecciones (gris), la pareja en color
            cross(fb, (int)(((dets[k].x * map.k + map.l) * 2) * 2), (int)(((dets[k].y * map.k + map.t) * 2) * 2), C_GRAY);
        if (pair) {
            for (int k = 0; k < 2; ++k) cross(fb, (int)(ex[k] * 2), (int)(ey[k] * 2), st);
            if (cls >= 0) {
                rect(fb, box[0] * 2, box[1] * 2, box[2] * 2 - 1, box[3] * 2 - 1, st, 2);
                uint64_t *pv = (uint64_t *)(uintptr_t)fb + PREVIEW_Y * (SCR_W / 4) + PREVIEW_X / 4;
                for (int y = 0; y < 32; ++y)  // lo que ve el clasificador, x4: un sd por bloque y fila
                    for (int x = 0; x < 64; ++x) {
                        const uint64_t w = (uint64_t)gray2fb[strip[y * 64 + x]] * 0x0000000100000001ull;
                        uint64_t *q = pv + (4 * y) * (SCR_W / 4) + x;
                        q[0] = w; q[SCR_W / 4] = w; q[2 * (SCR_W / 4)] = w; q[3 * (SCR_W / 4)] = w;
                    }
                rect(fb, PREVIEW_X - 2, PREVIEW_Y - 2, PREVIEW_X + 257, PREVIEW_Y + 129, st, 2);
            }
        }
        fill_rows(fb, SCR_H - 44, SCR_H - 1, C_BLACK);
        const char *msg = cls < 0 ? "SIN OJOS" : cls == 0 ? "ABIERTOS" : closed_run >= CLOSED_ALERT ? "CERRADOS - ALERTA" : "CERRADOS";
        text(fb, 10, SCR_H - 38, msg, st, 4);
        uint64_t t6 = get_mcycle();
        fence();

        // tiempos
        uint64_t per = t6 - t_prev;
        t_prev = t6;
        char line[64], *q = line;
        q = itoa10((int)(10 * core_freq / per / 10), q); *q++ = '.';
        q = itoa10((int)(10 * core_freq / per % 10), q);
        *q++ = ' '; *q++ = 'F'; *q++ = 'P'; *q++ = 'S'; *q = 0;
        text(fb, SCR_W - 6 * 3 * 7 - 10, SCR_H - 32, line, C_WHITE, 3);
        fb_present(fb);                     // se muestra la imagen completa
        printf("f%u %d.%d FPS | espera %d, SPI %d, JPEG %d, pre %d, det %d, cls %d, vga %d ms | %d ojos",
               (unsigned)frame++, (int)(10 * core_freq / per / 10), (int)(10 * core_freq / per % 10),
               (int)((tw - t0) / ms), (int)((t1 - tw) / ms), (int)((t2 - t1) / ms), (int)((t3 - t2) / ms),
               (int)((t4 - t3) / ms), (int)((t5 - t4) / ms), (int)((t6 - t5) / ms), nd);
        if (pair)
            printf(" (%d,%d)(%d,%d)", (int)ex[0], (int)ey[0], (int)ex[1], (int)ey[1]);
        if (cls >= 0)
            printf(" | %s p=%d%%", cls ? "CERRADOS" : "abiertos", (int)(p_close * 100 + 0.5f));
        printf("\r\n");
    }
    return 0;
}
