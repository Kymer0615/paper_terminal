/*----------------------------------------------------------------------------/
  Lovyan GFX - Graphics library for embedded devices.

Original Source:
 https://github.com/lovyan03/LovyanGFX/

Licence:
 [FreeBSD](https://github.com/lovyan03/LovyanGFX/blob/master/license.txt)

Author:
 [lovyan03](https://twitter.com/lovyan03)

Contributors:
 [ciniml](https://github.com/ciniml)
 [mongonta0716](https://github.com/mongonta0716)
 [tobozo](https://github.com/tobozo)
/----------------------------------------------------------------------------*/
#pragma once

#include <lgfx/v1/platforms/esp32/Bus_EPD.h>

#if SOC_LCD_I80_SUPPORTED

#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <freertos/queue.h>

#include "lgfx/v1/panel/Panel_HasBuffer.hpp"
#include "lgfx/v1/misc/range.hpp"

namespace lgfx
{
 inline namespace v1
 {
//----------------------------------------------------------------------------

  struct PaperEPD : public Panel_HasBuffer
  {
    PaperEPD(void);
    virtual ~PaperEPD(void);

    struct config_detail_t {
      const uint32_t *lut_quality = nullptr;
      const uint32_t *lut_text = nullptr;
      const uint32_t *lut_fast = nullptr;
      const uint32_t *lut_fastest = nullptr;
      size_t lut_quality_step = 0;
      size_t lut_text_step = 0;
      size_t lut_fast_step = 0;
      size_t lut_fastest_step = 0;
      uint8_t line_padding = 0;

      /// background epd writer task priority
      uint8_t task_priority = 5;  // above the SSH I/O task: frames must not be interrupted

      /// background epd writer task pinned core. (APP_CPU_NUM or PRO_CPU_NUM)
      uint8_t task_pinned_core = -1;
    };

    /// Takes over the bus, touch and geometry of M5GFX's own Panel_EPD after M5.begin() (which
    /// must be idle), so this panel can be installed with M5.Display.setPanel(). The bus is not
    /// re-initialised: it stays owned by the original panel, whose task never runs again.
    bool adopt(Panel_Device* original, uint8_t line_padding);

    /// 4-bit framebuffer in panel orientation, 2 px per byte, high nibble = even x, 0 = black.
    uint8_t* buffer(void) { return _buf; }
    /// 0 or 2 for the two landscape orientations used on the PaperS3 (setRotation 1 / 3).
    uint8_t internal_rotation(void) const { return _internal_rotation; }

    /// Minimum time between the starts of two waveform frames. A pixel keeps the drive voltage
    /// written to it until its row is written again, so this sets how much each frame drives the
    /// ink. Stock M5GFX frames last ~20 ms (all 540 rows scanned); with idle rows skipped a small
    /// update's frame would only take a few ms and leave transitions unfinished (gray).
    void set_frame_period_us(uint32_t us) { _frame_period_us = us; }
    uint32_t frame_period_us(void) const { return _frame_period_us; }

    struct stats_t { uint32_t frames, busy_us, rows_scanned; };
    /// Waveform frames driven, time spent driving them and busy rows processed since the last call.
    stats_t take_stats(void) { stats_t s = { _st_frames, _st_us, _st_rows }; _st_frames = _st_us = _st_rows = 0; return s; }

    const config_detail_t& config_detail(void) const { return _config_detail; }
    void config_detail(const config_detail_t& config_detail) { _config_detail = config_detail; }

    void beginTransaction(void) override;
    void endTransaction(void) override;

    bool init(bool use_reset) override;

    void waitDisplay(void) override;
    bool displayBusy(void) override;
    /// A waveform is running or an update is waiting for the panel task.
    bool working(void) const { return _display_busy || __atomic_load_n(&_queued, __ATOMIC_ACQUIRE) != 0; }
    /// The panel supply is on (it stays on for 2 s after the last frame).
    bool powered(void) const { return _powered; }
    color_depth_t setColorDepth(color_depth_t depth) override;

    void setInvert(bool invert) override;
    void setSleep(bool flg) override;
    void setPowerSave(bool flg) override;

    void display(uint_fast16_t x, uint_fast16_t y, uint_fast16_t w, uint_fast16_t h) override;

    void writeFillRectPreclipped(uint_fast16_t x, uint_fast16_t y, uint_fast16_t w, uint_fast16_t h, uint32_t rawcolor) override;
    void writeImage(uint_fast16_t x, uint_fast16_t y, uint_fast16_t w, uint_fast16_t h, pixelcopy_t* param, bool use_dma) override;
    void writePixels(pixelcopy_t* param, uint32_t len, bool use_dma) override;

    uint32_t readCommand(uint_fast16_t, uint_fast8_t, uint_fast8_t) override { return 0; }
    uint32_t readData(uint_fast8_t, uint_fast8_t) override { return 0; }

    void readRect(uint_fast16_t x, uint_fast16_t y, uint_fast16_t w, uint_fast16_t h, void* dst, pixelcopy_t* param) override;

  private:
    config_detail_t _config_detail;

    size_t _get_buffer_length(void) const override { return 0; }
    uint8_t _read_pixel(uint_fast16_t x, uint_fast16_t y);
    void _draw_pixels(uint_fast16_t x, uint_fast16_t y, const grayscale_t* values, size_t len);
    void _update_transferred_rect(uint_fast16_t &xs, uint_fast16_t &ys, uint_fast16_t &xe, uint_fast16_t &ye);

    bool init_intenal(void);

    Bus_EPD* getBusEPD(void) { return (Bus_EPD*)_bus; }

    struct update_data_t {
      uint16_t x;
      uint16_t y;
      uint16_t w;
      uint16_t h;
      epd_mode_t mode;
      bool constexpr operator==(const update_data_t& other) const {
        return x == other.x && y == other.y && w == other.w && h == other.h && mode == other.mode;
      }
      bool constexpr operator!=(const update_data_t& other) const {
        return !(*this == other);
      }
    };

    static void task_update(PaperEPD* me);

    TaskHandle_t _task_update_handle = nullptr;
    QueueHandle_t _update_queue_handle = nullptr;
  
    uint8_t* _dma_bufs[2] = { 0, 0 };
    uint16_t* _step_framebuf = nullptr;
    uint16_t* _step_table = nullptr;
    uint8_t* _lut_2pixel = nullptr;
  
    uint8_t* _row_busy = nullptr;   // per memory row: some pixel may still be mid-waveform
    uint8_t* _row_g0 = nullptr;     // ...and the range of 16-px groups that may be (inclusive)
    uint8_t* _row_g1 = nullptr;
    uint8_t* _idle_line = nullptr;  // an all-"no operation" scan line (DMA capable)
    volatile uint32_t _st_frames = 0, _st_us = 0, _st_rows = 0;
    volatile uint32_t _frame_period_us = 15000;

    uint8_t _lut_offset_table[6] = { 0, };
    uint8_t _lut_remain_table[6] = { 0, };
    volatile bool _display_busy = false;
    volatile bool _powered = false;
    int _queued = 0;  // updates handed to the queue but not yet taken by the task (atomic)
  };

//----------------------------------------------------------------------------
 }
}
#endif
