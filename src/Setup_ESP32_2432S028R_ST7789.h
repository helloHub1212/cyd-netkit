// TFT_eSPI user setup for the ESP32-2432S028R ("CYD") v3 board (ST7789 240x320 + XPT2046).
//
// Authored for this project from the publicly documented CYD pinout
// (kafkar.com article "Understanding connectors and pinout").
// Only the macros this project needs are defined; everything else keeps the
// library defaults. Injected through build_flags with -D USER_SETUP_LOADED=1.

#define USER_SETUP_INFO "CYD_2432S028R_ST7789"

// ---- panel -------------------------------------------------------------
#define ST7789_DRIVER
#define TFT_RGB_ORDER TFT_BGR
#define TFT_INVERSION_OFF
#define TFT_WIDTH  240
#define TFT_HEIGHT 320

// ---- display SPI (HSPI / SPI2 on the CYD) ------------------------------
#define TFT_MISO 12
#define TFT_MOSI 13
#define TFT_SCLK 14
#define TFT_CS   15
#define TFT_DC    2
#define TFT_RST  -1
#define TFT_BL   21
#define TFT_BACKLIGHT_ON HIGH

// ---- touch controller chip select (XPT2046 on a second SPI bus) -------
#define TOUCH_CS 33

// ---- fonts -------------------------------------------------------------
#define LOAD_GLCD
#define LOAD_FONT2

// ---- SPI speeds --------------------------------------------------------
#define SPI_FREQUENCY        55000000
#define SPI_READ_FREQUENCY   20000000
#define SPI_TOUCH_FREQUENCY   2500000

// The CYD wires the panel to HSPI; VSPI is left for the SD card.
#define USE_HSPI_PORT
