# fb_st7796s

Framebuffer driver for the ST7796S display on Luckfox Pico Mini A/B, with SPI partial update methods and a configurable frames-per-second limiter.

## Wiring

### Full wiring
**Luckfox Pico Mini A/B ↔ Waveshare 3.5\" LCD ST7796S**

| Luckfox Pico Mini A/B pin | LCD ST7796S pin | Function |
|---|---|---|
| 3 `3V3 (OUT)` | 2 `3V3` | 3.3 V power |
| 2 `GND` | 3 `GND` | Ground |
| 6 `GPIO1_C0_d / SPI0_CS0_M0` | 8 `LCD_CS` | LCD chip select |
| 7 `GPIO1_C1_d / SPI0_CLK_M0` | 6 `SCLK` | SPI clock |
| 8 `GPIO1_C2_d / SPI0_MOSI_M0` | 5 `MOSI` | SPI data to LCD / microSD |
| 9 `GPIO1_C3_d / SPI0_MISO_M0` | 4 `MISO` | SPI data from microSD |
| 12 `GPIO1_D0_d` | 14 `TP_INT` | Touch panel interrupt |
| 13 `GPIO1_D1_0` | 15 `TP_RST` | Touch panel reset |
| 14 `GPIO1_D2_d / I2C3_SDA_M1` | 12 `TP_SDA` | Touch panel I2C SDA |
| 15 `GPIO1_D3_0 / I2C3_SCL_M1` | 13 `TP_SCL` | Touch panel I2C SCL |
| 16 `GPIO1_C6_0` | 9 `LCD_DC` | Data/command |
| 17 `GPIO1_C7_0` | 10 `LCD_RST` | LCD reset |
| 18 `GPIO0_A4_d` | 11 `LCD_BL` | Backlight |
| 20 `GPIO4_C1_z` | 7 `SD_CS` | microSD chip select |
| — | 1 `VCC` | **Do not connect** |

### SPI display only
**Luckfox Pico Mini A/B ↔ Waveshare 3.5\" LCD ST7796S**

| Luckfox Pico Mini A/B pin | LCD ST7796S pin | Function |
|---|---|---|
| 3 `3V3 (OUT)` | 2 `3V3` | 3.3 V power |
| 2 `GND` | 3 `GND` | Ground |
| 6 `GPIO1_C0_d / SPI0_CS0_M0` | 8 `LCD_CS` | LCD chip select |
| 7 `GPIO1_C1_d / SPI0_CLK_M0` | 6 `SCLK` | SPI clock |
| 8 `GPIO1_C2_d / SPI0_MOSI_M0` | 5 `MOSI` | SPI data to LCD |
| 16 `GPIO1_C6_0` | 9 `LCD_DC` | Data/command |
| 17 `GPIO1_C7_0` | 10 `LCD_RST` | LCD reset |
| 18 `GPIO0_A4_d` | 11 `LCD_BL` | Backlight |
| — | 1 `VCC` | **Do not connect** |

## Displaying an image on the LCD

If the input image already matches the framebuffer resolution, convert it to raw RGB565 little-endian format and write it directly to `/dev/fb0`:

```sh
ffmpeg -i photo.png -f rawvideo -pix_fmt rgb565le photo.raw
cat photo.raw > /dev/fb0
```

## Module parameters

### `debug`
Debug mode.

Values:
- `0` — debug disabled
- `1` — online status only
- `2` — red border on LCD only
- `3` — online status + red border

Default:
- `debug=0`

### `fps_max`
Maximum number of frames per second sent to the LCD.

Values:
- `0` — no FPS limit
- any positive integer — maximum flush rate

Default:
- `fps_max=60`

Examples:
```sh
insmod fb_st7796s.ko fps_max=60
insmod fb_st7796s.ko fps_max=30
insmod fb_st7796s.ko fps_max=0
```

Notes:
- the FPS limiter controls how often data is sent to the LCD
- multiple X11 changes may be aggregated into one frame
- time fields in `debug_status` do not include waiting time caused by the `fps_max` limiter

### `bbox_chunk_bytes`
Maximum bytes per SPI transfer inside one BBOX SPI message.

Default:
- `bbox_chunk_bytes=16384`

Notes:
- used only by the optimized BBOX path
- one BBOX update is still sent as one `spi_message`
- this value controls the size of individual `spi_transfer` segments inside that message
- segments are aligned to full framebuffer rows when possible


### `update_method`
Update method.

Values:
- `0` — `DEFAULT`
- `1` — `BBOX`
- `2` — **`SPLIT`**

Default:
- `update_method=2`

Meaning:
- `DEFAULT` — default driver behavior
- `BBOX` — one rectangle covering all changes; the pixel payload for this rectangle is sent as one SPI message composed of safe-sized transfers
 - `SPLIT` — multiple rectangles: changed regions separated by at least 64 pixels horizontally or vertically are transferred as separate rectangles.  This can reduce tearing when there are far‑apart updates, at the cost of sending more than one rectangle per frame.

## Online status

Current status:
```sh
cat /sys/module/fb_st7796s/parameters/debug_status
```

The status is updated when:
- `debug=1`
- `debug=3`

## Meaning of `debug_status` fields

Example:
```text
method=SPLIT mode=PARTIAL fps=58 avgupd=0.982ms update=1.136ms analyze=0.408ms lcd=0.727ms bytes=2520B msgs=1 rect=30x42px
```

### `method`
Active method:
- `DEFAULT`
- `BBOX`
- `SPLIT`

### `mode`
Type of the last actual transfer:
- `NONE`
- `PARTIAL`
- `FULL`

### `fps`
Current number of `fbtft` update callbacks per second, measured as a rolling one-second count.

### `avgupd`
Average `update` time from the last minute.

### `update`
Total time spent handling the last flush by the driver. 
Does not include waiting time caused by the `fps_max` limit or time spent drawing the red debug border.

### `analyze`
Time spent analyzing RAM-side changes. 
Does not include LCD transfer.

### `lcd`
Time spent on the actual LCD update:
- address window setup
- image data transfer

Does not include time spent drawing the red debug border.

### `bytes`
Number of image data bytes sent to the LCD.

For RGB565:
- 1 pixel = 2 bytes

### `msgs`
Number of separate data messages used for the last update. In this package it is especially useful for the vertical BBOX path.

### `rect`
Present for:
- `DEFAULT`
- `BBOX`

Format:
- `rect=WxHpx`

## `fbstat` script

A simple online status viewer is included with the driver:

```
Live framebuffer status
┌─────────────────────┐
│ method  : SPLIT     │
│ mode    : PARTIAL   │
│ fps     : 10        │
│ avgupd  : 6.615ms   │
│ update  : 5.527ms   │
│ analyze : 2.807ms   │
│ lcd     : 2.720ms   │
│ bytes   : 6632B     │
│ msgs    : 2         │
│ rect    : 108x31px  │
└─────────────────────┘
```
Run it with:
```sh
chmod +x fbstat
./fbstat
```

## Examples

### Default (SPLIT)
```sh
insmod fb_st7796s.ko
```

### BBOX, online status, 60 FPS
```sh
insmod fb_st7796s.ko debug=1 update_method=1 fps_max=60
```

