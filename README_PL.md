# fb_st7796s

Sterownik framebuffer dla wyświetlacza ST7796S na Luckfox Pico Mini A/B, z mi metodami częściowej aktualizacji obrazu przez SPI oraz ograniczeniem liczby klatek na sekundę.

## Połączenia

### Pełne połączenie
**Luckfox Pico Mini A/B ↔ Waveshare 3.5\" LCD ST7796S**

| Pin Luckfox Pico Mini A/B | Pin LCD ST7796S | Funkcja |
|---|---|---|
| 3 `3V3 (OUT)` | 2 `3V3` | Zasilanie 3,3 V |
| 2 `GND` | 3 `GND` | Masa |
| 6 `GPIO1_C0_d / SPI0_CS0_M0` | 8 `LCD_CS` | Chip select LCD |
| 7 `GPIO1_C1_d / SPI0_CLK_M0` | 6 `SCLK` | Zegar SPI |
| 8 `GPIO1_C2_d / SPI0_MOSI_M0` | 5 `MOSI` | Dane SPI do LCD / microSD |
| 9 `GPIO1_C3_d / SPI0_MISO_M0` | 4 `MISO` | Dane SPI z microSD |
| 12 `GPIO1_D0_d` | 14 `TP_INT` | Przerwanie panelu dotykowego |
| 13 `GPIO1_D1_0` | 15 `TP_RST` | Reset panelu dotykowego |
| 14 `GPIO1_D2_d / I2C3_SDA_M1` | 12 `TP_SDA` | I2C SDA panelu dotykowego |
| 15 `GPIO1_D3_0 / I2C3_SCL_M1` | 13 `TP_SCL` | I2C SCL panelu dotykowego |
| 16 `GPIO1_C6_0` | 9 `LCD_DC` | Data/command |
| 17 `GPIO1_C7_0` | 10 `LCD_RST` | Reset LCD |
| 18 `GPIO0_A4_d` | 11 `LCD_BL` | Podświetlenie |
| 20 `GPIO4_C1_z` | 7 `SD_CS` | Chip select microSD |
| — | 1 `VCC` | **Nie podłączać** |

### Tylko wyświetlacz SPI
**Luckfox Pico Mini A/B ↔ Waveshare 3.5\" LCD ST7796S**

| Pin Luckfox Pico Mini A/B | Pin LCD ST7796S | Funkcja |
|---|---|---|
| 3 `3V3 (OUT)` | 2 `3V3` | Zasilanie 3,3 V |
| 2 `GND` | 3 `GND` | Masa |
| 6 `GPIO1_C0_d / SPI0_CS0_M0` | 8 `LCD_CS` | Chip select LCD |
| 7 `GPIO1_C1_d / SPI0_CLK_M0` | 6 `SCLK` | Zegar SPI |
| 8 `GPIO1_C2_d / SPI0_MOSI_M0` | 5 `MOSI` | Dane SPI do LCD |
| 16 `GPIO1_C6_0` | 9 `LCD_DC` | Data/command |
| 17 `GPIO1_C7_0` | 10 `LCD_RST` | Reset LCD |
| 18 `GPIO0_A4_d` | 11 `LCD_BL` | Podświetlenie |
| — | 1 `VCC` | **Nie podłączać** |

## Wyświetlanie obrazu na LCD

Jeżeli obraz wejściowy już pasuje do rozdzielczości framebufferu, przekonwertuj go do surowego formatu RGB565 little-endian i zapisz bezpośrednio do `/dev/fb0`:

```sh
ffmpeg -i photo.png -f rawvideo -pix_fmt rgb565le photo.raw
cat photo.raw > /dev/fb0
```

## Parametry modułu

### `debug`
Tryb debugowania.

Wartości:
- `0` — debug wyłączony
- `1` — tylko status online
- `2` — tylko czerwona ramka na LCD
- `3` — status online + czerwona ramka

Stan domyślny:
- `debug=0`

### `fps_max`
Maksymalna liczba klatek na sekundę wysyłanych do LCD.

Wartości:
- `0` — brak limitu FPS
- dowolna dodatnia liczba całkowita — limit maksymalnej częstotliwości flushu

Stan domyślny:
- `fps_max=60`

Przykłady:
```sh
insmod fb_st7796s.ko fps_max=60
insmod fb_st7796s.ko fps_max=30
insmod fb_st7796s.ko fps_max=0
```

Uwagi:
- limit FPS ogranicza częstotliwość wysyłania danych do LCD
- wiele zmian z X11 może zostać zebranych do jednej klatki
- pola czasowe w `debug_status` nie obejmują samego oczekiwania na slot FPS

### `bbox_chunk_bytes`
Maksymalna liczba bajtów w jednym transferze SPI wewnątrz jednej wiadomości SPI dla BBOX.

Stan domyślny:
- `bbox_chunk_bytes=16384`

Uwagi:
- parametr jest używany tylko przez zoptymalizowaną ścieżkę BBOX
- jedna aktualizacja BBOX nadal jest wysyłana jako jedna `spi_message`
- ta wartość steruje rozmiarem pojedynczych segmentów `spi_transfer` wewnątrz tej wiadomości
- segmenty są w miarę możliwości wyrównywane do pełnych wierszy framebufferu


### `update_method`
Metoda aktualizacji obrazu.

Wartości:
- `0` — `DEFAULT`
- `1` — `BBOX`
- `2` — **`SPLIT`**

Stan domyślny:
- `update_method=2`

Znaczenie:
- `DEFAULT` — domyślne zachowanie sterownika
- `BBOX` — jeden prostokąt obejmujący wszystkie zmiany; ładunek pikseli tego prostokąta jest wysyłany jako jedna wiadomość SPI złożona z bezpiecznych segmentów
 - `SPLIT` — wiele prostokątów: obszary zmian oddalone o co najmniej 64 piksele w pionie lub poziomie są przesyłane jako osobne prostokąty. Zmniejsza to efekt rozrywania obrazu przy odległych aktualizacjach, kosztem wysyłania więcej niż jednego prostokąta na klatkę.

## Status online

Aktualny status:
```sh
cat /sys/module/fb_st7796s/parameters/debug_status
```

Status jest aktualizowany, gdy:
- `debug=1`
- `debug=3`

## Znaczenie pól `debug_status`

Przykład:
```text
method=SPLIT mode=PARTIAL fps=58 avgupd=0.982ms update=1.136ms analyze=0.408ms lcd=0.727ms bytes=2520B msgs=1 rect=30x42px
```

### `method`
Aktywna metoda:
- `DEFAULT`
- `BBOX`
- `SPLIT`

### `mode`
Rodzaj ostatniego faktycznego transferu:
- `NONE`
- `PARTIAL`
- `FULL`

### `fps`
Bieżąca liczba callbacków aktualizacji `fbtft` na sekundę, liczona w ruchomym oknie jednej sekundy.

### `avgupd`
Średni czas `update` z ostatniej minuty.

### `update`
Całkowity czas obsługi ostatniego flushu przez sterownik. 
Nie obejmuje czasu oczekiwania wynikającego z limitu `fps_max` ani czasu rysowania czerwonej ramki debugowej.

### `analyze`
Czas analizy zmian w RAM. 
Nie obejmuje transferu do LCD.

### `lcd`
Czas samej aktualizacji LCD:
- ustawienie okna
- wysłanie danych obrazu

Nie obejmuje czasu rysowania czerwonej ramki debugowej.

### `bytes`
Liczba bajtów obrazu wysłanych do LCD.

Dla RGB565:
- 1 piksel = 2 bajty

### `msgs`
Liczba osobnych wiadomości danych użytych przy ostatniej aktualizacji. W tej paczce jest to szczególnie przydatne dla pionowej ścieżki BBOX.

### `rect`
Występuje dla:
- `DEFAULT`
- `BBOX`

Format:
- `rect=WxHpx`

## Skrypt `fbstat`

W katalogu ze sterownikiem znajduje się prosty skrypt do podglądu statusu online:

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
Uruchomienie:
```sh
chmod +x fbstat
./fbstat
```

## Przykłady

### Domyślnie (SPLIT)
```sh
insmod fb_st7796s.ko
```

### BBOX, status online, 60 FPS
```sh
insmod fb_st7796s.ko debug=1 update_method=1 fps_max=60
```

