/**
 * @file gui.c
 * @brief Реализация графического интерфейса RFID-терминала.
 *
 * @details
 * Модуль отвечает за инициализацию TFT-дисплея ST7789V, SPI-подключения,
 * LVGL и отображение состояния терминала.
 *
 * Интерфейс статичный, без анимаций: круглая иконка и одна строка текста
 * под ней. Цвет иконки и текста соответствует состоянию. Для текста
 * используется сгенерированный шрифт rfid_font_18 с кириллицей.
 *
 * Поддерживаемые состояния:
 * - GUI_STATE_WAITING — ожидание карты;
 * - GUI_STATE_READING — проверка карты;
 * - GUI_STATE_SUCCESS — успешная обработка;
 * - GUI_STATE_ERROR — ошибка обработки;
 * - GUI_STATE_INPUT — ввод ИСУ (6 цифр) неизвестной картой, сенсорная
 *   клавиатура на контроллере XPT2046.
 *
 * Публичные функции изменения состояния синхронизируют доступ к LVGL
 * посредством lvgl_port_lock() и lvgl_port_unlock().
 *
 * @note Параметры GPIO, разрешение экрана и частота SPI задаются ниже
 *       через макросы.
 */

#include "gui.h"

#include <stdint.h>
#include <stdbool.h>
#include <string.h>

#include "esp_log.h"
#include "driver/spi_master.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_vendor.h"

#include "driver/gpio.h"
#include "esp_lcd_touch.h"
#include "esp_lcd_touch_xpt2046.h"

#include "esp_lvgl_port.h"
#include "lvgl.h"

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

/**
 * @brief GPIO выбора тачскрина XPT2046 (T_CS).
 *
 * @warning Должен быть физически подключён. T_CLK, T_DIN и T_DO тачскрина
 *          подключаются к тем же линиям, что SCK, MOSI и MISO дисплея
 *          (GPIO13, GPIO12, GPIO14). Значение 33 выбрано как свободный GPIO.
 */
#define PIN_NUM_TOUCH_CS   33
/** @brief GPIO прерывания тачскрина (T_IRQ); GPIO_NUM_NC — не используется. */
#define PIN_NUM_TOUCH_IRQ  GPIO_NUM_NC

/** @brief Поменять оси X и Y тачскрина местами (подбирается по месту). */
#define TOUCH_SWAP_XY   false
/** @brief Зеркалировать ось X тачскрина (подбирается по месту). */
#define TOUCH_MIRROR_X  true
/** @brief Зеркалировать ось Y тачскрина (подбирается по месту). */
#define TOUCH_MIRROR_Y  false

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
/** @brief Цвет внутреннего диска иконки и ячеек ввода. */
#define COLOR_PANEL    0x151F35
/** @brief Цвет кнопок клавиатуры и пустых ячеек. */
#define COLOR_PANEL2   0x243453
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

/** @brief Количество цифр ИСУ. */
#define ISU_LEN          6
/** @brief Через сколько миллисекунд без нажатий экран ввода закрывается. */
#define INPUT_TIMEOUT_MS 30000
/** @brief Код клавиши «стереть» (0–9 — цифры). */
#define KEY_BACK         10
/** @brief Код клавиши «готово». */
#define KEY_OK           11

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
/** @brief Текст экрана успеха; задаётся перед переходом в GUI_STATE_SUCCESS. */
static const char *success_text = "Успешно";
/** @brief Единственная текстовая метка статуса. */
static lv_obj_t *status_label;

/** @brief Контейнер экрана ввода ИСУ (заголовок, поле и клавиатура). */
static lv_obj_t *input_cont;


/** @brief Ячейки поля ввода ИСУ. */
static lv_obj_t *isu_cells[ISU_LEN];
/** @brief Метки с цифрами внутри ячеек. */
static lv_obj_t *isu_cell_lbl[ISU_LEN];
/** @brief Кнопки цифр 0–9. */
static lv_obj_t *digit_btns[10];
/** @brief Кнопка «стереть». */
static lv_obj_t *back_btn;
/** @brief Кнопка «готово». */
static lv_obj_t *ok_btn;

/** @brief Введённые цифры ИСУ (строка с нулевым терминатором). */
static char isu_buf[ISU_LEN + 1];
/** @brief Сколько цифр ИСУ уже введено. */
static uint8_t isu_len;
/** @brief Обработчик результата ввода ИСУ. */
static gui_isu_cb_t input_cb;

/** @brief Таймер автоматического возврата к экрану ожидания. */
static lv_timer_t *return_timer;

// --- ВСТАВИТЬ ОТСЮДА ---
static lv_indev_t *touch_indev = NULL;
static esp_lcd_panel_io_handle_t touch_io = NULL;

static void touch_debug_timer(lv_timer_t *t)
{
    (void)t;
    if (touch_indev != NULL &&
        lv_indev_get_state(touch_indev) == LV_INDEV_STATE_PRESSED) {
        lv_point_t p;
        lv_indev_get_point(touch_indev, &p);
        ESP_LOGI(TAG, "LVGL Touch: x=%d, y=%d", (int)p.x, (int)p.y);
    }

    if (touch_io != NULL) {
        uint8_t rx[2] = {0}, rz1[2] = {0}, rz2[2] = {0};
        esp_lcd_panel_io_rx_param(touch_io, 0xD0, rx, 2);
        esp_lcd_panel_io_rx_param(touch_io, 0xB0, rz1, 2);
        esp_lcd_panel_io_rx_param(touch_io, 0xC0, rz2, 2);
        uint16_t raw_x  = ((rx[0] << 8) | rx[1]) >> 3;
        uint16_t raw_z1 = ((rz1[0] << 8) | rz1[1]) >> 3;
        uint16_t raw_z2 = ((rz2[0] << 8) | rz2[1]) >> 3;
        ESP_LOGI(TAG, "XPT2046 raw: X=%u Z1=%u Z2=%u", raw_x, raw_z1, raw_z2);
    }
}
// --- ДО СЮДА ---

/** @brief Текущее состояние графического интерфейса. */
static GUI_State current_state;
/** @brief Показывает, было ли уже установлено первое состояние интерфейса. */
static bool state_valid = false;

// --------------------------------------------------
// Icon geometry (внутри бокса 60x60)
// --------------------------------------------------

/** @brief Координаты точек, формирующих галочку. */
static const lv_point_precise_t check_pts[] = {
    {10, 31}, {24, 45}, {50, 17}
};
/** @brief Координаты первой диагонали крестика. */
static const lv_point_precise_t cross_pts1[] = {
    {14, 14}, {46, 46}
};
/** @brief Координаты второй диагонали крестика. */
static const lv_point_precise_t cross_pts2[] = {
    {46, 14}, {14, 46}
};

/** @brief Наконечник стрелки кнопки «стереть» (бокс 30x24). */
static const lv_point_precise_t back_head_pts[] = {
    {12, 2}, {3, 12}, {12, 22}
};
/** @brief Хвост стрелки кнопки «стереть». */
static const lv_point_precise_t back_shaft_pts[] = {
    {3, 12}, {27, 12}
};
/** @brief Галочка кнопки «готово» (бокс 30x24). */
static const lv_point_precise_t ok_pts[] = {
    {2, 13}, {10, 21}, {28, 3}
};

// --------------------------------------------------
// UI helper functions
// --------------------------------------------------

/**
 * @brief Создаёт прозрачный контейнер без прокрутки и рамки.
 * @param[in] parent Родительский объект LVGL.
 * @param[in] w Ширина контейнера в пикселях.
 * @param[in] h Высота контейнера в пикселях.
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
 * @param[in] parent Родительский объект линии.
 * @param[in] pts Массив координат точек линии.
 * @param[in] count Количество точек в массиве.
 * @return Дескриптор созданного объекта линии (изначально скрыт).
 *
 * @warning Массив pts должен оставаться доступным всё время жизни линии.
 */
static lv_obj_t *make_line(lv_obj_t *parent, const lv_point_precise_t *pts,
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
 * @param[in] obj Объект LVGL.
 * @param[in] show true — показать; false — скрыть.
 */
static void set_visible(lv_obj_t *obj, bool show)
{
    if (show) lv_obj_remove_flag(obj, LV_OBJ_FLAG_HIDDEN);
    else      lv_obj_add_flag(obj, LV_OBJ_FLAG_HIDDEN);
}

/**
 * @brief Показывает бесконтактный значок (точка и дуги) или скрывает его.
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
 * @param[in] color Цвет в формате 0xRRGGBB.
 */
static void set_accent_color(uint32_t color)
{
    lv_color_t c = lv_color_hex(color);

    lv_obj_set_style_border_color(disc, c, 0);
    lv_obj_set_style_bg_color(dot, c, 0);

    for (int i = 0; i < WAVE_COUNT; i++) {
        lv_obj_set_style_arc_color(waves[i], c, LV_PART_MAIN);
    }

    lv_obj_set_style_line_color(check_line, c, 0);
    lv_obj_set_style_line_color(cross_line1, c, 0);
    lv_obj_set_style_line_color(cross_line2, c, 0);

    lv_obj_set_style_text_color(status_label, c, 0);
}

/**
 * @brief Включает или отключает кнопку.
 * @param[in] obj Кнопка LVGL.
 * @param[in] enabled true — кнопка активна; false — серая и не нажимается.
 */
static void set_enabled(lv_obj_t *obj, bool enabled)
{
    if (enabled) lv_obj_remove_state(obj, LV_STATE_DISABLED);
    else         lv_obj_add_state(obj, LV_STATE_DISABLED);
}

/**
 * @brief Перерисовывает поле ввода ИСУ и доступность кнопок.
 *
 * @details
 * Заполненные ячейки показывают цифру и имеют голубую рамку, следующая
 * ячейка подсвечена белой. Когда введено 6 цифр, кнопки цифр отключаются,
 * а «готово» включается. Пока цифр меньше шести, «готово» отключена.
 */
static void update_field(void)
{
    for (int i = 0; i < ISU_LEN; i++) {
        char txt[2] = {0, 0};
        uint32_t border = COLOR_PANEL2;

        if (i < isu_len) {
            txt[0] = isu_buf[i];
            border = COLOR_CYAN;
        } else if (i == isu_len) {
            border = COLOR_WHITE;
        }
        lv_label_set_text(isu_cell_lbl[i], txt);
        lv_obj_set_style_border_color(isu_cells[i], lv_color_hex(border), 0);
    }

    bool full = (isu_len == ISU_LEN);
    for (int d = 0; d < 10; d++) {
        set_enabled(digit_btns[d], !full);
    }
    set_enabled(back_btn, isu_len > 0);
    set_enabled(ok_btn, full);
}

// --------------------------------------------------
// GUI state management
// --------------------------------------------------

/** @brief Внутренняя функция переключения состояния интерфейса. */
static void set_state(GUI_State state);

/**
 * @brief Callback автоматического возврата интерфейса к ожиданию карты.
 * @param[in] timer Таймер LVGL, вызвавший callback.
 *
 * @details Таймер одноразовый (repeat_count = 1) и удаляется LVGL сам
 *          после срабатывания, поэтому здесь достаточно сбросить указатель.
 */
static void return_to_waiting(lv_timer_t *timer)
{
    (void)timer;
    return_timer = NULL;
    set_state(GUI_STATE_WAITING);
}

/**
 * @brief Запускает одноразовый таймер возврата к экрану ожидания.
 * @param[in] ms Через сколько миллисекунд вернуться к ожиданию.
 */
static void schedule_return(uint32_t ms)
{
    return_timer = lv_timer_create(return_to_waiting, ms, NULL);
    lv_timer_set_repeat_count(return_timer, 1);
}

/**
 * @brief Callback закрытия экрана ввода по бездействию.
 * @param[in] timer Таймер LVGL, вызвавший callback.
 *
 * @details Возвращает экран ожидания и сообщает обработчику, что ввод
 *          отменён (вызов с NULL).
 */
static void input_timeout_cb(lv_timer_t *timer)
{
    (void)timer;
    return_timer = NULL;

    gui_isu_cb_t cb = input_cb;
    input_cb = NULL;

    set_state(GUI_STATE_WAITING);
    if (cb != NULL) {
        cb(NULL);
    }
}

/**
 * @brief Переключает интерфейс в указанное состояние.
 * @param[in] state Новое состояние GUI_State.
 *
 * @details
 * Удаляет активный таймер возврата, переключает иконку, цвет и текст.
 *
 * Состояния:
 * - WAITING: голубой значок, «Приложите карту»;
 * - READING: синий значок, «Проверяем...»;
 * - SUCCESS: зелёная галочка, «Успешно», возврат через SUCCESS_SHOW_MS;
 * - ERROR: красный крестик, «Ошибка», возврат через ERROR_SHOW_MS;
 * - INPUT: экран ввода ИСУ, закрывается через INPUT_TIMEOUT_MS без нажатий.
 *
 * Повторный запрос WAITING или READING при том же состоянии ничего не делает.
 *
 * @note Вызывать только при захваченной блокировке LVGL.
 */
static void set_state(GUI_State state)
{
    if (state_valid && state == current_state &&
        (state == GUI_STATE_WAITING || state == GUI_STATE_READING)) {
        return;
    }
    current_state = state;
    state_valid = true;

    if (return_timer != NULL) {
        lv_timer_delete(return_timer);
        return_timer = NULL;
    }

    bool input = (state == GUI_STATE_INPUT);
    set_visible(input_cont, input);
    set_visible(disc, !input);
    set_visible(status_label, !input);

    switch (state) {

        case GUI_STATE_INPUT:
            isu_len = 0;
            isu_buf[0] = '\0';
            update_field();
            return_timer = lv_timer_create(input_timeout_cb, INPUT_TIMEOUT_MS, NULL);
            lv_timer_set_repeat_count(return_timer, 1);
            break;

        case GUI_STATE_WAITING:
            show_waves(true);
            set_visible(check_line, false);
            set_visible(cross_line1, false);
            set_visible(cross_line2, false);
            set_accent_color(COLOR_CYAN);
            lv_label_set_text(status_label, "Приложите карту");
            break;

        case GUI_STATE_READING:
            show_waves(true);
            set_visible(check_line, false);
            set_visible(cross_line1, false);
            set_visible(cross_line2, false);
            set_accent_color(COLOR_BLUE);
            lv_label_set_text(status_label, "Проверяем...");
            break;

        case GUI_STATE_SUCCESS:
            show_waves(false);
            set_visible(check_line, true);
            set_visible(cross_line1, false);
            set_visible(cross_line2, false);
            set_accent_color(COLOR_GREEN);
            lv_label_set_text(status_label, success_text);
            schedule_return(SUCCESS_SHOW_MS);
            break;

        case GUI_STATE_ERROR:
            show_waves(false);
            set_visible(check_line, false);
            set_visible(cross_line1, true);
            set_visible(cross_line2, true);
            set_accent_color(COLOR_RED);
            lv_label_set_text(status_label, "Ошибка");
            schedule_return(ERROR_SHOW_MS);
            break;
    }
}

// --------------------------------------------------
// UI construction
// --------------------------------------------------

/**
 * @brief Обработчик нажатий клавиатуры ввода ИСУ.
 * @param[in] e Событие LVGL; user_data содержит код клавиши.
 *
 * @details
 * Цифры добавляются, пока введено меньше ISU_LEN; «стереть» удаляет
 * последнюю цифру; «готово» работает только при ровно ISU_LEN цифрах и
 * передаёт ИСУ обработчику, переключив экран в «Проверяем...». Каждое
 * нажатие сбрасывает таймер бездействия.
 */
static void key_event_cb(lv_event_t *e)
{
    int key = (int)(intptr_t)lv_event_get_user_data(e);

    if (current_state != GUI_STATE_INPUT) {
        return;
    }
    if (return_timer != NULL) {
        lv_timer_reset(return_timer);
    }

    if (key >= 0 && key <= 9) {
        if (isu_len < ISU_LEN) {
            isu_buf[isu_len++] = (char)('0' + key);
            isu_buf[isu_len] = '\0';
        }
    } else if (key == KEY_BACK) {
        if (isu_len > 0) {
            isu_buf[--isu_len] = '\0';
        }
    } else if (key == KEY_OK) {
        if (isu_len != ISU_LEN) {
            return;
        }
        char isu[ISU_LEN + 1];
        memcpy(isu, isu_buf, sizeof(isu));

        gui_isu_cb_t cb = input_cb;
        input_cb = NULL;

        set_state(GUI_STATE_READING);
        if (cb != NULL) {
            cb(isu);
        }
        return;
    }
    update_field();
}

/**
 * @brief Создаёт кнопку клавиатуры.
 * @param[in] parent Контейнер клавиатуры.
 * @param[in] key Код клавиши (0–9, KEY_BACK, KEY_OK).
 * @return Дескриптор кнопки.
 */
static lv_obj_t *make_key(lv_obj_t *parent, int key)
{
    lv_obj_t *b = lv_button_create(parent);
    lv_obj_set_size(b, 66, 44);
    lv_obj_set_style_radius(b, 10, 0);
    lv_obj_set_style_bg_color(b, lv_color_hex(COLOR_PANEL2), 0);
    lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(b, lv_color_hex(COLOR_CYAN), LV_STATE_PRESSED);
    lv_obj_set_style_shadow_width(b, 0, 0);
    lv_obj_set_style_border_width(b, 0, 0);
    lv_obj_set_style_opa(b, LV_OPA_40, LV_STATE_DISABLED);
    lv_obj_add_event_cb(b, key_event_cb, LV_EVENT_CLICKED, (void *)(intptr_t)key);
    return b;
}

/**
 * @brief Добавляет в кнопку значок из линий, не перехватывающий нажатия.
 * @param[in] btn Кнопка.
 * @param[in] pts1 Точки первой линии.
 * @param[in] n1 Число точек первой линии.
 * @param[in] pts2 Точки второй линии или NULL.
 * @param[in] n2 Число точек второй линии.
 * @param[in] color Цвет линий.
 */
static void add_key_icon(lv_obj_t *btn,
                         const lv_point_precise_t *pts1, uint32_t n1,
                         const lv_point_precise_t *pts2, uint32_t n2,
                         uint32_t color)
{
    lv_obj_t *box = make_box(btn, 30, 24);
    lv_obj_center(box);
    lv_obj_remove_flag(box, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t *l1 = make_line(box, pts1, n1);
    lv_obj_remove_flag(l1, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_style_line_width(l1, 4, 0);
    lv_obj_set_style_line_color(l1, lv_color_hex(color), 0);

    if (pts2 != NULL) {
        lv_obj_t *l2 = make_line(box, pts2, n2);
        lv_obj_remove_flag(l2, LV_OBJ_FLAG_HIDDEN);
        lv_obj_set_style_line_width(l2, 4, 0);
        lv_obj_set_style_line_color(l2, lv_color_hex(color), 0);
    }
}

/**
 * @brief Создаёт экран ввода ИСУ: надписи, поле из 6 ячеек и клавиатуру.
 * @param[in] screen Активный экран LVGL.
 *
 * @details Контейнер создаётся скрытым; показывается в GUI_STATE_INPUT.
 */
static void create_input_ui(lv_obj_t *screen)
{
    input_cont = make_box(screen, LCD_H_RES, LCD_V_RES);
    lv_obj_align(input_cont, LV_ALIGN_TOP_LEFT, 0, 0);
    lv_obj_add_flag(input_cont, LV_OBJ_FLAG_HIDDEN);

    lv_obj_t *t1 = lv_label_create(input_cont);
    lv_label_set_text(t1, "Вас нет в базе.");
    lv_obj_set_style_text_font(t1, &rfid_font_18, 0);
    lv_obj_set_style_text_color(t1, lv_color_hex(COLOR_WHITE), 0);
    lv_obj_align(t1, LV_ALIGN_TOP_MID, 0, 8);

    lv_obj_t *t2 = lv_label_create(input_cont);
    lv_label_set_text(t2, "Введите свой ИСУ.");
    lv_obj_set_style_text_font(t2, &rfid_font_18, 0);
    lv_obj_set_style_text_color(t2, lv_color_hex(COLOR_GRAY), 0);
    lv_obj_align(t2, LV_ALIGN_TOP_MID, 0, 30);

    // Поле ввода: 6 ячеек
    lv_obj_t *field = make_box(input_cont, 210, 44);
    lv_obj_align(field, LV_ALIGN_TOP_MID, 0, 62);
    lv_obj_set_flex_flow(field, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(field, 6, 0);

    for (int i = 0; i < ISU_LEN; i++) {
        lv_obj_t *c = lv_obj_create(field);
        lv_obj_set_size(c, 30, 44);
        lv_obj_remove_flag(c, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_remove_flag(c, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_style_pad_all(c, 0, 0);
        lv_obj_set_style_radius(c, 8, 0);
        lv_obj_set_style_bg_color(c, lv_color_hex(COLOR_PANEL), 0);
        lv_obj_set_style_bg_opa(c, LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(c, 2, 0);
        lv_obj_set_style_border_color(c, lv_color_hex(COLOR_PANEL2), 0);
        lv_obj_set_style_shadow_width(c, 0, 0);

        lv_obj_t *l = lv_label_create(c);
        lv_label_set_text(l, "");
        lv_obj_set_style_text_font(l, &rfid_font_18, 0);
        lv_obj_set_style_text_color(l, lv_color_hex(COLOR_WHITE), 0);
        lv_obj_center(l);

        isu_cells[i] = c;
        isu_cell_lbl[i] = l;
    }

    // Клавиатура 3x4: 1..9, стереть, 0, готово
    lv_obj_t *pad = make_box(input_cont, 214, 194);
    lv_obj_align(pad, LV_ALIGN_TOP_MID, 0, 118);
    lv_obj_set_flex_flow(pad, LV_FLEX_FLOW_ROW_WRAP);
    lv_obj_set_style_pad_row(pad, 6, 0);
    lv_obj_set_style_pad_column(pad, 8, 0);

    static const int order[12] = {1, 2, 3, 4, 5, 6, 7, 8, 9, KEY_BACK, 0, KEY_OK};
    for (int i = 0; i < 12; i++) {
        int key = order[i];
        lv_obj_t *b = make_key(pad, key);

        if (key == KEY_BACK) {
            add_key_icon(b, back_head_pts, 3, back_shaft_pts, 2, COLOR_WHITE);
            back_btn = b;
        } else if (key == KEY_OK) {
            add_key_icon(b, ok_pts, 3, NULL, 0, COLOR_GREEN);
            ok_btn = b;
        } else {
            lv_obj_t *l = lv_label_create(b);
            lv_label_set_text_fmt(l, "%d", key);
            lv_obj_set_style_text_font(l, &rfid_font_18, 0);
            lv_obj_set_style_text_color(l, lv_color_hex(COLOR_WHITE), 0);
            lv_obj_center(l);
            digit_btns[key] = b;
        }
    }
}

/**
 * @brief Создаёт элементы пользовательского интерфейса.
 *
 * @details
 * Фон с вертикальным градиентом, круглая иконка по центру (бесконтактный
 * значок, галочка, крестик) и одна текстовая метка под ней. В конце
 * устанавливается состояние GUI_STATE_WAITING.
 *
 * @note Вызывать после регистрации дисплея в LVGL при захваченной
 *       блокировке lvgl_port.
 */
static void create_ui(void)
{
    lv_obj_t *screen = lv_screen_active();

    // Background: vertical gradient
    lv_obj_remove_flag(screen, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(screen, lv_color_hex(COLOR_BG_TOP), 0);
    lv_obj_set_style_bg_grad_color(screen, lv_color_hex(COLOR_BG_BOT), 0);
    lv_obj_set_style_bg_grad_dir(screen, LV_GRAD_DIR_VER, 0);
    lv_obj_set_style_bg_opa(screen, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(screen, 0, 0);

    // Icon disc (static)
    disc = make_box(screen, ICON_SIZE, ICON_SIZE);
    lv_obj_align(disc, LV_ALIGN_CENTER, 0, -30);
    lv_obj_set_style_radius(disc, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(disc, lv_color_hex(COLOR_PANEL), 0);
    lv_obj_set_style_bg_opa(disc, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(disc, 4, 0);
    lv_obj_set_style_border_color(disc, lv_color_hex(COLOR_CYAN), 0);

    // Contactless icon: dot + 3 arcs
    const int wave_sizes[WAVE_COUNT] = {34, 54, 74};
    for (int i = 0; i < WAVE_COUNT; i++) {
        lv_obj_t *w = lv_arc_create(disc);
        lv_obj_set_size(w, wave_sizes[i], wave_sizes[i]);
        lv_obj_align(w, LV_ALIGN_CENTER, -15, 0);
        lv_arc_set_bg_angles(w, 315, 45);
        lv_obj_remove_style(w, NULL, LV_PART_KNOB);
        lv_obj_remove_flag(w, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_style_bg_opa(w, LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_width(w, 0, 0);
        lv_obj_set_style_arc_width(w, 4, LV_PART_MAIN);
        lv_obj_set_style_arc_rounded(w, true, LV_PART_MAIN);
        lv_obj_set_style_arc_color(w, lv_color_hex(COLOR_CYAN), LV_PART_MAIN);
        lv_obj_set_style_arc_opa(w, LV_OPA_TRANSP, LV_PART_INDICATOR);
        waves[i] = w;
    }

    dot = make_box(disc, 10, 10);
    lv_obj_align(dot, LV_ALIGN_CENTER, -15, 0);
    lv_obj_set_style_radius(dot, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(dot, lv_color_hex(COLOR_CYAN), 0);
    lv_obj_set_style_bg_opa(dot, LV_OPA_COVER, 0);

    // Check / cross icons
    lv_obj_t *icon_box = make_box(disc, 60, 60);
    lv_obj_center(icon_box);

    check_line  = make_line(icon_box, check_pts, 3);
    cross_line1 = make_line(icon_box, cross_pts1, 2);
    cross_line2 = make_line(icon_box, cross_pts2, 2);

    // Single status label
    status_label = lv_label_create(screen);
    lv_obj_set_width(status_label, 220);
    lv_obj_set_style_text_font(status_label, &rfid_font_18, 0);
    lv_obj_set_style_text_align(status_label, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(status_label, LV_ALIGN_CENTER, 0, 70);

    create_input_ui(screen);

    set_state(GUI_STATE_WAITING);
    lv_timer_create(touch_debug_timer, 500, NULL);
}

// --------------------------------------------------
// Display initialization
// --------------------------------------------------

/**
 * @brief Инициализирует тачскрин XPT2046 и регистрирует его в LVGL.
 * @param[in] display Дисплей LVGL, к которому привязывается тачскрин.
 *
 * @details
 * Тачскрин подключается к той же шине SPI3, что и дисплей, со своим
 * сигналом выбора PIN_NUM_TOUCH_CS. Ошибка не фатальна: интерфейс продолжит
 * работать без касаний, о проблеме сообщит журнал.
 */
static void init_touch(lv_display_t *display)
{
    esp_lcd_panel_io_handle_t tp_io = NULL;
    esp_lcd_panel_io_spi_config_t tp_io_config =
        ESP_LCD_TOUCH_IO_SPI_XPT2046_CONFIG(PIN_NUM_TOUCH_CS);

    esp_err_t ret = esp_lcd_new_panel_io_spi(
        (esp_lcd_spi_bus_handle_t)LCD_HOST, &tp_io_config, &tp_io);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Touch IO initialization failed: %s", esp_err_to_name(ret));
        return;
    }

    touch_io = tp_io;  // <-- ДОБАВИТЬ ЭТУ СТРОКУ

    esp_lcd_touch_config_t tp_config = {
        .x_max = LCD_H_RES,
        .y_max = LCD_V_RES,
        .rst_gpio_num = GPIO_NUM_NC,
        .int_gpio_num = PIN_NUM_TOUCH_IRQ,
        .levels = {
            .reset = 0,
            .interrupt = 0,
        },
        .flags = {
            .swap_xy = TOUCH_SWAP_XY,
            .mirror_x = TOUCH_MIRROR_X,
            .mirror_y = TOUCH_MIRROR_Y,
        },
    };

    esp_lcd_touch_handle_t tp = NULL;
    ret = esp_lcd_touch_new_spi_xpt2046(tp_io, &tp_config, &tp);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Touch controller creation failed: %s", esp_err_to_name(ret));
        return;
    }

    const lvgl_port_touch_cfg_t touch_cfg = {
        .disp = display,
        .handle = tp,
    };
    touch_indev = lvgl_port_add_touch(&touch_cfg);  // <-- ИЗМЕНИТЬ
    if (touch_indev == NULL) {                      // <-- ИЗМЕНИТЬ
        ESP_LOGE(TAG, "LVGL touch registration failed");
        return;
    }

    ESP_LOGI(TAG, "Touch initialized");
}

/**
 * @brief Инициализирует SPI, TFT-панель, порт LVGL и пользовательский интерфейс.
 * @return Дескриптор панели дисплея при успехе; NULL при ошибке.
 *
 * @details
 * Последовательно выполняет следующие действия:
 * 1. Инициализирует SPI3 и настраивает линии подключения дисплея.
 * 2. Создаёт SPI-интерфейс esp_lcd.
 * 3. Создаёт и инициализирует панель ST7789.
 * 4. Устанавливает ориентацию дисплея и включает его.
 * 5. Инициализирует esp_lvgl_port.
 * 6. Регистрирует дисплей в LVGL с разрешением LCD_H_RES x LCD_V_RES.
 * 7. Захватывает блокировку LVGL и создаёт элементы интерфейса.
 *
 * @note Для рендеринга используется буфер размером LCD_H_RES * 40 пикселей.
 * @warning При любой ошибке инициализации возвращается NULL. Вызывающий
 *          код должен проверить результат до использования интерфейса.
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
        .max_transfer_sz = LCD_H_RES * 40 * sizeof(uint16_t)
    };

    ret = spi_bus_initialize(LCD_HOST, &buscfg, SPI_DMA_CH_AUTO);

    if (ret != ESP_OK && ret != ESP_ERR_INVALID_STATE) {
        ESP_LOGE(TAG, "SPI initialization failed: %s", esp_err_to_name(ret));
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
        (esp_lcd_spi_bus_handle_t)LCD_HOST, &io_config, &io_handle);

    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "LCD IO initialization failed: %s", esp_err_to_name(ret));
        return NULL;
    }

    esp_lcd_panel_handle_t panel_handle = NULL;

    esp_lcd_panel_dev_config_t panel_config = {
        .reset_gpio_num = PIN_NUM_RST,
        .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB,
        .bits_per_pixel = 16,
        .data_endian = LCD_RGB_DATA_ENDIAN_LITTLE
    };

    ret = esp_lcd_new_panel_st7789(io_handle, &panel_config, &panel_handle);

    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Panel creation failed: %s", esp_err_to_name(ret));
        return NULL;
    }

    if (esp_lcd_panel_reset(panel_handle) != ESP_OK) {
        ESP_LOGE(TAG, "Panel reset failed");
        return NULL;
    }

    if (esp_lcd_panel_init(panel_handle) != ESP_OK) {
        ESP_LOGE(TAG, "Panel initialization failed");
        return NULL;
    }

    esp_lcd_panel_mirror(panel_handle, true, false);
    esp_lcd_panel_disp_on_off(panel_handle, true);

    lvgl_port_cfg_t lvgl_config = ESP_LVGL_PORT_INIT_CONFIG();

    lvgl_config.task_priority = 5;
    lvgl_config.task_max_sleep_ms = 20;
    lvgl_config.timer_period_ms = 5;

    ret = lvgl_port_init(&lvgl_config);

    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "LVGL initialization failed: %s", esp_err_to_name(ret));
        return NULL;
    }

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
            .swap_bytes = false   // если цвета перепутаны, поставьте true
        }
    };

    lv_display_t *display = lvgl_port_add_disp(&display_config);

    if (display == NULL) {
        ESP_LOGE(TAG, "LVGL display creation failed");
        return NULL;
    }

    init_touch(display);

    if (lvgl_port_lock(0)) {
        create_ui();
        lvgl_port_unlock();
    } else {
        ESP_LOGE(TAG, "LVGL lock failed");
        return NULL;
    }

    ESP_LOGI(TAG, "GUI initialized successfully ggfgfgfgfgff");
    
    return panel_handle;
}

// --------------------------------------------------
// Public GUI functions
// --------------------------------------------------

/**
 * @brief Устанавливает состояние ожидания карты.
 *
 * @details Захватывает блокировку LVGL, переводит GUI в GUI_STATE_WAITING
 *          и освобождает блокировку после обновления интерфейса.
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
 *
 * @details Захватывает блокировку LVGL, переводит GUI в GUI_STATE_READING
 *          и освобождает блокировку после обновления интерфейса.
 */
void gui_show_reading(void)
{
    if (lvgl_port_lock(0)) {
        set_state(GUI_STATE_READING);
        lvgl_port_unlock();
    }
}

static void show_success_with(const char *text);

/**
 * @brief Отображает успешную обработку карты.
 *
 * @details Захватывает блокировку LVGL, переводит GUI в GUI_STATE_SUCCESS.
 *          Через SUCCESS_SHOW_MS интерфейс автоматически вернётся к ожиданию.
 */
void gui_show_success(void)
{
    show_success_with("Успешно");
}

/**
 * @brief Показывает успех с заданным текстом.
 * @param[in] text Текст надписи (строка должна жить вечно, например литерал).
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
 *
 * @details Зелёная галочка, через SUCCESS_SHOW_MS возврат к ожиданию.
 */
void gui_show_issued(void)
{
    show_success_with("Можете забирать плату");
}

/**
 * @brief Отображает возврат платы: «Спасибо, что вернули».
 *
 * @details Зелёная галочка, через SUCCESS_SHOW_MS возврат к ожиданию.
 */
void gui_show_returned(void)
{
    show_success_with("Спасибо, что вернули");
}

/**
 * @brief Отображает ошибку обработки карты.
 *
 * @details Захватывает блокировку LVGL, переводит GUI в GUI_STATE_ERROR.
 *          Через ERROR_SHOW_MS интерфейс автоматически вернётся к ожиданию.
 */
void gui_show_error(void)
{
    if (lvgl_port_lock(0)) {
        set_state(GUI_STATE_ERROR);
        lvgl_port_unlock();
    }
}

/**
 * @brief Показывает экран ввода ИСУ.
 * @param[in] cb Обработчик результата ввода.
 *
 * @details Захватывает блокировку LVGL и переводит GUI в GUI_STATE_INPUT.
 *          Обработчик вызывается из задачи LVGL: с 6 цифрами после нажатия
 *          «готово» (экран при этом уже показывает «Проверяем...») или с NULL
 *          при закрытии по бездействию.
 */
void gui_show_isu_input(gui_isu_cb_t cb)
{
    if (lvgl_port_lock(0)) {
        input_cb = cb;
        set_state(GUI_STATE_INPUT);
        lvgl_port_unlock();
    }
}