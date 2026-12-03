
/**
 * @file gui.c
 * @brief Реализация графического интерфейса RFID-терминала.
 *
 * @details
 * Модуль отвечает за инициализацию TFT-дисплея ST7789V,
 * SPI-подключения, LVGL и отображение состояния терминала.
 *
 * Интерфейс статичный, без анимаций: круглая иконка и одна строка текста.
 * Цвет иконки и текста соответствует состоянию.
 * Для текста используется сгенерированный шрифт rfid_font_18
 * с поддержкой кириллицы.
 *
 * Поддерживаемые состояния:
 * - GUI_STATE_WAITING — ожидание карты;
 * - GUI_STATE_READING — проверка карты;
 * - GUI_STATE_SUCCESS — успешная обработка;
 * - GUI_STATE_ERROR — ошибка обработки.
 *
 * Публичные функции изменения состояния синхронизируют доступ к LVGL
 * посредством lvgl_port_lock() и lvgl_port_unlock().
 */

#include "gui.h"

#include <stdint.h>
#include <stdbool.h>

#include "esp_log.h"
#include "driver/spi_master.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_vendor.h"

#include "esp_lvgl_port.h"
#include "lvgl.h"

#include <string.h>

/** @brief Объявление сгенерированного LVGL-шрифта с поддержкой кириллицы. */
LV_FONT_DECLARE(rfid_font_18);

/** @brief Тег ESP-LOG для сообщений графического модуля. */
static const char *TAG = "GUI";

// --------------------------------------------------
// Hardware and display configuration
// --------------------------------------------------

/** @brief SPI-контроллер, используемый для подключения TFT-дисплея. */
#define LCD_HOST SPI3_HOST

/** @brief GPIO выбора микросхемы дисплея (Chip Select). */
#define PIN_NUM_CS      15

/** @brief GPIO выбора режима команды/данные дисплея (Data/Command). */
#define PIN_NUM_DC      2

/** @brief GPIO аппаратного сброса дисплея. */
#define PIN_NUM_RST     4

/** @brief GPIO линии MOSI интерфейса SPI дисплея. */
#define PIN_NUM_MOSI    12

/** @brief GPIO линии SCLK интерфейса SPI дисплея. */
#define PIN_NUM_SCLK    13

/** @brief GPIO линии MISO интерфейса SPI дисплея. */
#define PIN_NUM_MISO    14

/** @brief Горизонтальное разрешение дисплея в пикселях. */
#define LCD_H_RES       240

/** @brief Вертикальное разрешение дисплея в пикселях. */
#define LCD_V_RES       320

/** @brief Частота тактового сигнала SPI дисплея, 20 МГц. */
#define LCD_PIXEL_CLOCK_HZ (20 * 1000 * 1000)

// --------------------------------------------------
// UI appearance configuration
// --------------------------------------------------

/** @brief Верхний цвет фонового градиента интерфейса. */
#define COLOR_BG_TOP   0x0E1530

/** @brief Нижний цвет фонового градиента интерфейса. */
#define COLOR_BG_BOT   0x070B16

/** @brief Цвет внутреннего диска иконки. */
#define COLOR_PANEL    0x151F35

/** @brief Основной цвет текста. */
#define COLOR_WHITE    0xF2F6FF

/** @brief Вторичный цвет текста. */
#define COLOR_GRAY     0x8493AD

/** @brief Акцентный цвет состояния ожидания. */
#define COLOR_CYAN     0x35D6F5

/** @brief Акцентный цвет состояния проверки. */
#define COLOR_BLUE     0x4C8DFF

/** @brief Акцентный цвет успешной обработки. */
#define COLOR_GREEN    0x36E69A

/** @brief Акцентный цвет ошибки. */
#define COLOR_RED      0xFF536B

/** @brief Диаметр круглой иконки состояния в пикселях. */
#define ICON_SIZE      120

/** @brief Количество дуг бесконтактного RFID-значка. */
#define WAVE_COUNT     3

/** @brief Время показа экрана успеха в миллисекундах. */
#define SUCCESS_SHOW_MS 5000

/** @brief Время показа экрана ошибки в миллисекундах. */
#define ERROR_SHOW_MS   3000

// --------------------------------------------------
// QR code configuration
// --------------------------------------------------

/** @brief Размер QR-кода в пикселях. */
#define QR_CODE_SIZE 210

/** @brief Вертикальное смещение QR-кода относительно центра экрана. */
#define QR_CODE_OFFSET_Y 20

// --------------------------------------------------
// LVGL objects and state
// --------------------------------------------------

/** @brief Круглый диск иконки; его рамка окрашивается в цвет состояния. */
static lv_obj_t *disc;

/** @brief Центральная точка бесконтактного значка. */
static lv_obj_t *dot;

/** @brief Три дуги, изображающие бесконтактный сигнал. */
static lv_obj_t *waves[WAVE_COUNT];

/** @brief Линия галочки успешной обработки. */
static lv_obj_t *check_line;

/** @brief Первая линия крестика ошибки. */
static lv_obj_t *cross_line1;

/** @brief Вторая линия крестика ошибки. */
static lv_obj_t *cross_line2;

/** @brief Текст экрана успеха. */
static const char *success_text = "Успешно";

/** @brief Единственная текстовая метка статуса. */
static lv_obj_t *status_label;

/** @brief Таймер автоматического возврата к экрану ожидания. */
static lv_timer_t *return_timer;

/** @brief Текущее состояние графического интерфейса. */
static GUI_State current_state;

/** @brief Показывает, было ли уже установлено первое состояние интерфейса. */
static bool state_valid = false;

/**
 * @brief Объект QR-кода регистрации.
 *
 * @details
 * Создаётся при первом вызове gui_show_registration_qr()
 * и повторно используется для последующих QR-кодов.
 */
static lv_obj_t *qr_obj;

/**
 * @brief Флаг отображения экрана QR-регистрации.
 *
 * @details
 * Используется для предотвращения преждевременного возврата
 * к стандартному интерфейсу при повторном вызове GUI_STATE_WAITING.
 */
static bool qr_active = false;

// --------------------------------------------------
// Icon geometry
// --------------------------------------------------

/** @brief Координаты точек, формирующих галочку. */
static const lv_point_precise_t check_pts[] = {
    {10, 31},
    {24, 45},
    {50, 17}
};

/** @brief Координаты первой диагонали крестика. */
static const lv_point_precise_t cross_pts1[] = {
    {14, 14},
    {46, 46}
};

/** @brief Координаты второй диагонали крестика. */
static const lv_point_precise_t cross_pts2[] = {
    {46, 14},
    {14, 46}
};

// --------------------------------------------------
// UI helper functions
// --------------------------------------------------

/**
 * @brief Создаёт прозрачный контейнер без прокрутки и рамки.
 *
 * @param[in] parent Родительский объект LVGL.
 * @param[in] w Ширина контейнера в пикселях.
 * @param[in] h Высота контейнера в пикселях.
 *
 * @return Дескриптор созданного объекта LVGL.
 */
static lv_obj_t *make_box(lv_obj_t *parent, int w, int h)
{
    lv_obj_t *o = lv_obj_create(parent);

    lv_obj_set_size(o, w, h);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_set_style_pad_all(o, 0, 0);
    lv_obj_set_style_border_width(o, 0, 0);
    lv_obj_set_style_bg_opa(o, LV_OPA_TRANSP, 0);
    lv_obj_set_style_shadow_width(o, 0, 0);

    return o;
}

/**
 * @brief Создаёт линию LVGL по заданному набору точек.
 *
 * @param[in] parent Родительский объект линии.
 * @param[in] pts Массив координат точек линии.
 * @param[in] count Количество точек в массиве.
 *
 * @return Дескриптор созданного объекта линии.
 *
 * @warning Массив pts должен оставаться доступным всё время жизни линии.
 */
static lv_obj_t *make_line(
    lv_obj_t *parent,
    const lv_point_precise_t *pts,
    uint32_t count)
{
    lv_obj_t *l = lv_line_create(parent);

    lv_line_set_points(l, pts, count);

    lv_obj_set_style_line_width(l, 6, 0);
    lv_obj_set_style_line_rounded(l, true, 0);
    lv_obj_set_pos(l, 0, 0);

    lv_obj_add_flag(l, LV_OBJ_FLAG_HIDDEN);

    return l;
}

/**
 * @brief Показывает или скрывает объект.
 *
 * @param[in] obj Объект LVGL.
 * @param[in] show true — показать; false — скрыть.
 */
static void set_visible(lv_obj_t *obj, bool show)
{
    if (show) {
        lv_obj_remove_flag(obj, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(obj, LV_OBJ_FLAG_HIDDEN);
    }
}

/**
 * @brief Показывает бесконтактный значок или скрывает его.
 *
 * @param[in] show true — показать; false — скрыть.
 */
static void show_waves(bool show)
{
    for (int i = 0; i < WAVE_COUNT; i++) {
        set_visible(waves[i], show);
    }

    set_visible(dot, show);
}

/**
 * @brief Устанавливает акцентный цвет иконки и текста.
 *
 * @param[in] color Цвет в формате 0xRRGGBB.
 */
static void set_accent_color(uint32_t color)
{
    lv_color_t c = lv_color_hex(color);

    lv_obj_set_style_border_color(disc, c, 0);
    lv_obj_set_style_bg_color(dot, c, 0);

    for (int i = 0; i < WAVE_COUNT; i++) {
        lv_obj_set_style_arc_color(
            waves[i],
            c,
            LV_PART_MAIN
        );
    }

    lv_obj_set_style_line_color(check_line, c, 0);
    lv_obj_set_style_line_color(cross_line1, c, 0);
    lv_obj_set_style_line_color(cross_line2, c, 0);

    lv_obj_set_style_text_color(status_label, c, 0);
}

// --------------------------------------------------
// GUI state management
// --------------------------------------------------

/** @brief Внутренняя функция переключения состояния интерфейса. */
static void set_state(GUI_State state);

/**
 * @brief Callback автоматического возврата интерфейса к ожиданию карты.
 *
 * @param[in] timer Таймер LVGL, вызвавший callback.
 */
static void return_to_waiting(lv_timer_t *timer)
{
    (void)timer;

    return_timer = NULL;

    set_state(GUI_STATE_WAITING);
}

/**
 * @brief Запускает одноразовый таймер возврата к экрану ожидания.
 *
 * @param[in] ms Через сколько миллисекунд вернуться к ожиданию.
 */
static void schedule_return(uint32_t ms)
{
    return_timer = lv_timer_create(
        return_to_waiting,
        ms,
        NULL
    );

    lv_timer_set_repeat_count(return_timer, 1);
}

/**
 * @brief Переключает интерфейс в указанное состояние.
 *
 * @param[in] state Новое состояние GUI_State.
 *
 * @details
 * Удаляет активный таймер возврата, переключает иконку, цвет и текст.
 *
 * Состояния:
 * - WAITING: голубой значок, «Приложите карту»;
 * - READING: синий значок, «Проверяем...»;
 * - SUCCESS: зелёная галочка, «Успешно»;
 * - ERROR: красный крестик, «Ошибка».
 *
 * Повторный запрос WAITING или READING при том же состоянии ничего не делает.
 *
 * @note Вызывать только при захваченной блокировке LVGL.
 */
static void set_state(GUI_State state)
{
    if (state_valid &&
        !qr_active &&
        state == current_state &&
        (state == GUI_STATE_WAITING ||
        state == GUI_STATE_READING)) {
        return;
    }

    current_state = state;
    state_valid = true;

    // Close QR registration screen when switching to normal GUI state.
    qr_active = false;

    if (qr_obj != NULL) {
        set_visible(qr_obj, false);
    }

    // Restore the standard status label position.
    lv_obj_align(
        status_label,
        LV_ALIGN_CENTER,
        0,
        70
    );


    if (return_timer != NULL) {
        lv_timer_delete(return_timer);
        return_timer = NULL;
    }

    set_visible(disc, true);
    set_visible(status_label, true);

    switch (state) {

        case GUI_STATE_WAITING:
            show_waves(true);

            set_visible(check_line, false);
            set_visible(cross_line1, false);
            set_visible(cross_line2, false);

            set_accent_color(COLOR_CYAN);

            lv_label_set_text(
                status_label,
                "Приложите карту"
            );
            break;

        case GUI_STATE_READING:
            show_waves(true);

            set_visible(check_line, false);
            set_visible(cross_line1, false);
            set_visible(cross_line2, false);

            set_accent_color(COLOR_BLUE);

            lv_label_set_text(
                status_label,
                "Проверяем..."
            );
            break;

        case GUI_STATE_SUCCESS:
            show_waves(false);

            set_visible(check_line, true);
            set_visible(cross_line1, false);
            set_visible(cross_line2, false);

            set_accent_color(COLOR_GREEN);

            lv_label_set_text(
                status_label,
                success_text
            );

            schedule_return(SUCCESS_SHOW_MS);
            break;

        case GUI_STATE_ERROR:
            show_waves(false);

            set_visible(check_line, false);
            set_visible(cross_line1, true);
            set_visible(cross_line2, true);

            set_accent_color(COLOR_RED);

            lv_label_set_text(
                status_label,
                "Ошибка"
            );

            schedule_return(ERROR_SHOW_MS);
            break;

        default:
            ESP_LOGW(
                TAG,
                "Unknown GUI state: %d",
                (int)state
            );
            break;
    }
}

// --------------------------------------------------
// UI construction
// --------------------------------------------------

/**
 * @brief Создаёт элементы пользовательского интерфейса.
 *
 * @details
 * Фон с вертикальным градиентом, круглая иконка по центру
 * (бесконтактный значок, галочка, крестик) и одна текстовая метка.
 *
 * @note Вызывать после регистрации дисплея в LVGL
 *       при захваченной блокировке lvgl_port.
 */
static void create_ui(void)
{
    lv_obj_t *screen = lv_screen_active();

    // Background: vertical gradient
    lv_obj_remove_flag(screen, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_set_style_bg_color(
        screen,
        lv_color_hex(COLOR_BG_TOP),
        0
    );

    lv_obj_set_style_bg_grad_color(
        screen,
        lv_color_hex(COLOR_BG_BOT),
        0
    );

    lv_obj_set_style_bg_grad_dir(
        screen,
        LV_GRAD_DIR_VER,
        0
    );

    lv_obj_set_style_bg_opa(
        screen,
        LV_OPA_COVER,
        0
    );

    lv_obj_set_style_pad_all(screen, 0, 0);

    // Icon disc
    disc = make_box(
        screen,
        ICON_SIZE,
        ICON_SIZE
    );

    lv_obj_align(
        disc,
        LV_ALIGN_CENTER,
        0,
        -30
    );

    lv_obj_set_style_radius(
        disc,
        LV_RADIUS_CIRCLE,
        0
    );

    lv_obj_set_style_bg_color(
        disc,
        lv_color_hex(COLOR_PANEL),
        0
    );

    lv_obj_set_style_bg_opa(
        disc,
        LV_OPA_COVER,
        0
    );

    lv_obj_set_style_border_width(
        disc,
        4,
        0
    );

    lv_obj_set_style_border_color(
        disc,
        lv_color_hex(COLOR_CYAN),
        0
    );

    // Contactless icon: dot + 3 arcs
    const int wave_sizes[WAVE_COUNT] = {
        34,
        54,
        74
    };

    for (int i = 0; i < WAVE_COUNT; i++) {
        lv_obj_t *w = lv_arc_create(disc);

        lv_obj_set_size(
            w,
            wave_sizes[i],
            wave_sizes[i]
        );

        lv_obj_align(
            w,
            LV_ALIGN_CENTER,
            -15,
            0
        );

        lv_arc_set_bg_angles(
            w,
            315,
            45
        );

        lv_obj_remove_style(
            w,
            NULL,
            LV_PART_KNOB
        );

        lv_obj_remove_flag(
            w,
            LV_OBJ_FLAG_CLICKABLE
        );

        lv_obj_set_style_bg_opa(
            w,
            LV_OPA_TRANSP,
            0
        );

        lv_obj_set_style_border_width(
            w,
            0,
            0
        );

        lv_obj_set_style_arc_width(
            w,
            4,
            LV_PART_MAIN
        );

        lv_obj_set_style_arc_rounded(
            w,
            true,
            LV_PART_MAIN
        );

        lv_obj_set_style_arc_color(
            w,
            lv_color_hex(COLOR_CYAN),
            LV_PART_MAIN
        );

        lv_obj_set_style_arc_opa(
            w,
            LV_OPA_TRANSP,
            LV_PART_INDICATOR
        );

        waves[i] = w;
    }

    // Contactless dot
    dot = make_box(
        disc,
        10,
        10
    );

    lv_obj_align(
        dot,
        LV_ALIGN_CENTER,
        -15,
        0
    );

    lv_obj_set_style_radius(
        dot,
        LV_RADIUS_CIRCLE,
        0
    );

    lv_obj_set_style_bg_color(
        dot,
        lv_color_hex(COLOR_CYAN),
        0
    );

    lv_obj_set_style_bg_opa(
        dot,
        LV_OPA_COVER,
        0
    );

    // Check / cross icons
    lv_obj_t *icon_box = make_box(
        disc,
        60,
        60
    );

    lv_obj_center(icon_box);

    check_line = make_line(
        icon_box,
        check_pts,
        3
    );

    cross_line1 = make_line(
        icon_box,
        cross_pts1,
        2
    );

    cross_line2 = make_line(
        icon_box,
        cross_pts2,
        2
    );

    // Single status label
    status_label = lv_label_create(screen);

    lv_obj_set_width(
        status_label,
        220
    );

    lv_obj_set_style_text_font(
        status_label,
        &rfid_font_18,
        0
    );

    lv_obj_set_style_text_align(
        status_label,
        LV_TEXT_ALIGN_CENTER,
        0
    );

    lv_obj_align(
        status_label,
        LV_ALIGN_CENTER,
        0,
        70
    );

    set_state(GUI_STATE_WAITING);
}

// --------------------------------------------------
// Display initialization
// --------------------------------------------------

/**
 * @brief Инициализирует SPI, TFT-панель, порт LVGL и интерфейс.
 *
 * @return Дескриптор панели дисплея при успехе; NULL при ошибке.
 *
 * @details
 * Последовательно выполняет следующие действия:
 * 1. Инициализирует SPI3.
 * 2. Создаёт SPI-интерфейс esp_lcd.
 * 3. Создаёт и инициализирует панель ST7789.
 * 4. Устанавливает ориентацию дисплея и включает его.
 * 5. Инициализирует esp_lvgl_port.
 * 6. Регистрирует дисплей в LVGL.
 * 7. Захватывает блокировку LVGL и создаёт элементы интерфейса.
 *
 * @note Для рендеринга используется буфер размером LCD_H_RES * 40 пикселей.
 */
esp_lcd_panel_handle_t gui_init(void)
{
    esp_err_t ret;

    spi_bus_config_t buscfg = {
        .sclk_io_num = PIN_NUM_SCLK,
        .mosi_io_num = PIN_NUM_MOSI,
        .miso_io_num = PIN_NUM_MISO,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz =
            LCD_H_RES * 40 * sizeof(uint16_t)
    };

    ret = spi_bus_initialize(
        LCD_HOST,
        &buscfg,
        SPI_DMA_CH_AUTO
    );

    if (ret != ESP_OK &&
        ret != ESP_ERR_INVALID_STATE) {
        ESP_LOGE(
            TAG,
            "SPI initialization failed: %s",
            esp_err_to_name(ret)
        );

        return NULL;
    }

    esp_lcd_panel_io_handle_t io_handle = NULL;

    esp_lcd_panel_io_spi_config_t io_config = {
        .dc_gpio_num = PIN_NUM_DC,
        .cs_gpio_num = PIN_NUM_CS,
        .pclk_hz = LCD_PIXEL_CLOCK_HZ,
        .lcd_cmd_bits = 8,
        .lcd_param_bits = 8,
        .spi_mode = 0,
        .trans_queue_depth = 10
    };

    ret = esp_lcd_new_panel_io_spi(
        (esp_lcd_spi_bus_handle_t)LCD_HOST,
        &io_config,
        &io_handle
    );

    if (ret != ESP_OK) {
        ESP_LOGE(
            TAG,
            "LCD IO initialization failed: %s",
            esp_err_to_name(ret)
        );

        return NULL;
    }

    esp_lcd_panel_handle_t panel_handle = NULL;

    esp_lcd_panel_dev_config_t panel_config = {
        .reset_gpio_num = PIN_NUM_RST,
        .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB,
        .bits_per_pixel = 16,
        .data_endian = LCD_RGB_DATA_ENDIAN_LITTLE
    };

    ret = esp_lcd_new_panel_st7789(
        io_handle,
        &panel_config,
        &panel_handle
    );

    if (ret != ESP_OK) {
        ESP_LOGE(
            TAG,
            "Panel creation failed: %s",
            esp_err_to_name(ret)
        );

        return NULL;
    }

    ret = esp_lcd_panel_reset(panel_handle);

    if (ret != ESP_OK) {
        ESP_LOGE(
            TAG,
            "Panel reset failed: %s",
            esp_err_to_name(ret)
        );

        return NULL;
    }

    ret = esp_lcd_panel_init(panel_handle);

    if (ret != ESP_OK) {
        ESP_LOGE(
            TAG,
            "Panel initialization failed: %s",
            esp_err_to_name(ret)
        );

        return NULL;
    }

    esp_lcd_panel_mirror(
        panel_handle,
        true,
        false
    );

    esp_lcd_panel_disp_on_off(
        panel_handle,
        true
    );

    // LVGL initialization
    lvgl_port_cfg_t lvgl_config =
        ESP_LVGL_PORT_INIT_CONFIG();

    lvgl_config.task_priority = 5;
    lvgl_config.task_max_sleep_ms = 20;
    lvgl_config.timer_period_ms = 5;

    ret = lvgl_port_init(&lvgl_config);

    if (ret != ESP_OK) {
        ESP_LOGE(
            TAG,
            "LVGL initialization failed: %s",
            esp_err_to_name(ret)
        );

        return NULL;
    }

    // LVGL display configuration
    const lvgl_port_display_cfg_t display_config = {
        .io_handle = io_handle,
        .panel_handle = panel_handle,
        .buffer_size = LCD_H_RES * 40,
        .double_buffer = false,
        .hres = LCD_H_RES,
        .vres = LCD_V_RES,
        .monochrome = false,
        .color_format = LV_COLOR_FORMAT_RGB565,

        .rotation = {
            .swap_xy = false,
            .mirror_x = false,
            .mirror_y = false
        },

        .flags = {
            .buff_dma = true,
            .buff_spiram = false,
            .sw_rotate = false,
            .swap_bytes = false
        }
    };

    lv_display_t *display =
        lvgl_port_add_disp(&display_config);

    if (display == NULL) {
        ESP_LOGE(
            TAG,
            "LVGL display creation failed"
        );

        return NULL;
    }

    // Create GUI
    if (lvgl_port_lock(0)) {
        create_ui();
        lvgl_port_unlock();
    } else {
        ESP_LOGE(
            TAG,
            "LVGL lock failed"
        );

        return NULL;
    }

    ESP_LOGI(
        TAG,
        "GUI initialized successfully"
    );

    return panel_handle;
}

// --------------------------------------------------
// Public GUI functions
// --------------------------------------------------

/**
 * @brief Устанавливает состояние ожидания карты.
 */
void gui_show_waiting(void)
{
    if (lvgl_port_lock(0)) {
        set_state(GUI_STATE_WAITING);
        lvgl_port_unlock();
    }
}

/**
 * @brief Устанавливает состояние проверки карты.
 */
void gui_show_reading(void)
{
    if (lvgl_port_lock(0)) {
        set_state(GUI_STATE_READING);
        lvgl_port_unlock();
    }
}

/**
 * @brief Отображает успешную обработку карты.
 *
 * @details Через SUCCESS_SHOW_MS интерфейс автоматически
 *          вернётся к ожиданию.
 */
void gui_show_success(void)
{
    if (lvgl_port_lock(0)) {
        success_text = "Успешно";

        set_state(GUI_STATE_SUCCESS);

        lvgl_port_unlock();
    }
}

/**
 * @brief Показывает успех с заданным текстом.
 *
 * @param[in] text Текст надписи.
 *
 * @note Строка должна жить всё время отображения,
 *       например быть строковым литералом.
 */
static void show_success_with(const char *text)
{
    if (lvgl_port_lock(0)) {
        success_text = text;

        set_state(GUI_STATE_SUCCESS);

        lvgl_port_unlock();
    }
}

/**
 * @brief Отображает выдачу платы: «Можете забирать плату».
 */
void gui_show_issued(void)
{
    show_success_with(
        "Можете забирать плату"
    );
}

/**
 * @brief Отображает возврат платы: «Спасибо, что вернули».
 */
void gui_show_returned(void)
{
    show_success_with(
        "Спасибо, что вернули"
    );
}

/**
 * @brief Отображает ошибку обработки карты.
 *
 * @details Через ERROR_SHOW_MS интерфейс автоматически
 *          вернётся к ожиданию.
 */
void gui_show_error(void)
{
    if (lvgl_port_lock(0)) {
        set_state(GUI_STATE_ERROR);
        lvgl_port_unlock();
    }
}

// --------------------------------------------------
// QR registration screen
// --------------------------------------------------

/**
 * @brief Отображает QR-код для регистрации неизвестной карты.
 *
 * @param[in] url URL страницы регистрации.
 *
 * @return ESP_OK при успешном отображении QR-кода.
 *
 * @details
 * Функция:
 * 1. Проверяет переданный URL.
 * 2. Захватывает блокировку LVGL.
 * 3. Отменяет активный таймер возврата.
 * 4. Скрывает стандартную иконку терминала.
 * 5. Создаёт QR-код или обновляет существующий.
 * 6. Отображает инструкцию и QR-код.
 *
 * Экран остаётся активным до вызова другой функции
 * изменения состояния GUI.
 */
static esp_err_t gui_show_qr(const char *payload, const char *message,uint32_t qr_size)
{
    if (payload == NULL || payload[0] == '\0') {
        ESP_LOGE(TAG, "QR payload is empty");
        return ESP_ERR_INVALID_ARG;
    }

    if (!lvgl_port_lock(0)) {
        ESP_LOGE(TAG, "Failed to acquire LVGL lock");
        return ESP_FAIL;
    }

    // Cancel any active return timer.
    if (return_timer != NULL) {
        lv_timer_delete(return_timer);
        return_timer = NULL;
    }

    lv_obj_t *screen = lv_screen_active();

    // Create QR object only once.
    if (qr_obj == NULL) {
        qr_obj = lv_qrcode_create(screen);
    }

    if (qr_obj == NULL) {
        ESP_LOGE(TAG, "Failed to create QR code object");
        lvgl_port_unlock();
        return ESP_ERR_NO_MEM;
    }

    qr_active = true;

    // Hide standard terminal icon.
    set_visible(disc, false);

    // Configure status label.
    set_visible(status_label, true);
    lv_label_set_text(status_label, message);

    lv_obj_align(
        status_label,
        LV_ALIGN_TOP_MID,
        0,
        15
    );

    // Configure QR code appearance.
    lv_qrcode_set_size(qr_obj, qr_size);
    lv_qrcode_set_dark_color(qr_obj, lv_color_black());
    lv_qrcode_set_light_color(qr_obj, lv_color_white());
    lv_qrcode_set_quiet_zone(qr_obj, true);

    // Generate QR code.
    lv_result_t result = lv_qrcode_update(
        qr_obj,
        payload,
        strlen(payload)
    );

    if (result != LV_RESULT_OK) {
        ESP_LOGE(TAG, "Failed to generate QR code");

        qr_active = false;
        set_visible(qr_obj, false);
        set_state(GUI_STATE_ERROR);

        lvgl_port_unlock();
        return ESP_FAIL;
    }

    // Place QR code.
    lv_obj_align(
        qr_obj,
        LV_ALIGN_CENTER,
        0,
        QR_CODE_OFFSET_Y
    );

    set_visible(qr_obj, true);

    ESP_LOGI(TAG, "QR code displayed");

    lvgl_port_unlock();

    return ESP_OK;

}

esp_err_t gui_show_registration_qr(const char *url)
{
    return gui_show_qr(
        url,
        "Отсканируйте QR\nдля регистрации",
        QR_CODE_SIZE
    );
}

esp_err_t gui_show_wifi_setup_qr(void)
{
    const char *wifi_qr =
        "WIFI:T:WPA;S:RFID-Setup;P:rfidsetup;;";

    return gui_show_qr(
        wifi_qr,
        "Подключитесь к Wi-Fi\n"
        "RFID-Setup\n"
        "Затем откройте:\n"
        "192.168.4.1",
        170
    );
}