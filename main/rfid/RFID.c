
/**
 * @file RFID.c
 * @brief Реализация работы с RFID-считывателем RC522.
 *
 * @details
 * Модуль настраивает SPI-соединение с RC522, запускает считыватель,
 * обрабатывает события обнаружения PICC-карты и передаёт UID карты
 * сетевой подсистеме. Результат обработки отображается через GUI.
 *
 * Текущий сценарий обработки карты:
 * 1. Проверить, что карта перешла в состояние ACTIVE.
 * 2. Вывести информацию о карте и показать экран проверки.
 * 3. Убедиться, что тип карты совместим с MIFARE Classic.
 * 4. Попытаться прочитать блок 1 и выполнить деавторизацию.
 * 5. Скопировать UID карты в структуру RFIDCard.
 * 6. Отправить UID на сервер и показать результат в GUI.
 *
 * Сенсорный ввод ИСУ удалён.
 */

#include "RFID.h"
#include "../web-client/web.h"

#include <esp_log.h>
#include <esp_check.h>
#include <stdbool.h>
#include <stdint.h>

#include "gui.h"
#include "rc522.h"
#include "driver/rc522_spi.h"
#include "picc/rc522_mifare.h"

/** Тег ESP-IDF для сообщений журнала RFID-подсистемы. */
static const char *TAG = "rc522-project";

// --------------------------------------------------------------------------
// Конфигурация подключения RC522
// --------------------------------------------------------------------------

/** GPIO MISO шины SPI2, подключённый к RC522. */
#define RC522_SPI_BUS_GPIO_MISO    (19)

/** GPIO MOSI шины SPI2, подключённый к RC522. */
#define RC522_SPI_BUS_GPIO_MOSI    (23)

/** GPIO SCLK шины SPI2, подключённый к RC522. */
#define RC522_SPI_BUS_GPIO_SCLK    (18)

/** GPIO выбора SPI-устройства RC522 (SDA/SS/CS). */
#define RC522_SPI_SCANNER_GPIO_SDA (21)

/** GPIO линии сброса RC522. */
#define RC522_SCANNER_GPIO_RST     (22)

/**
 * @brief Конфигурация SPI-подключения RFID-считывателя.
 */
static rc522_spi_config_t driver_config = {
    .host_id = SPI2_HOST,

    .bus_config = &(spi_bus_config_t){
        .miso_io_num = RC522_SPI_BUS_GPIO_MISO,
        .mosi_io_num = RC522_SPI_BUS_GPIO_MOSI,
        .sclk_io_num = RC522_SPI_BUS_GPIO_SCLK,
    },

    .dev_config = {
        .spics_io_num = RC522_SPI_SCANNER_GPIO_SDA,
    },

    .rst_io_num = RC522_SCANNER_GPIO_RST,
};

/** Дескриптор установленного SPI-драйвера RC522. */
static rc522_driver_handle_t driver;

/** Дескриптор экземпляра RFID-считывателя RC522. */
static rc522_handle_t scanner;

// --------------------------------------------------------------------------
// Вспомогательные функции
// --------------------------------------------------------------------------

/**
 * @brief Авторизуется и считывает указанный блок MIFARE-карты.
 *
 * @param[in]  scanner       Дескриптор RFID-считывателя.
 * @param[in]  picc          Дескриптор обнаруженной карты.
 * @param[in]  block_address Адрес блока памяти карты для чтения.
 * @param[out] buffer        Буфер для прочитанных данных.
 *
 * @retval ESP_OK       Блок успешно прочитан.
 * @retval прочая ошибка Код ошибки авторизации или чтения.
 */
static esp_err_t read_block(
    rc522_handle_t scanner,
    rc522_picc_t *picc,
    uint8_t block_address,
    uint8_t buffer[RC522_MIFARE_BLOCK_SIZE])
{
    rc522_mifare_key_t key = {
        .value = { RC522_MIFARE_KEY_VALUE_DEFAULT },
    };

    ESP_RETURN_ON_ERROR(
        rc522_mifare_auth(
            scanner,
            picc,
            block_address,
            &key
        ),
        TAG,
        "auth fail"
    );

    ESP_RETURN_ON_ERROR(
        rc522_mifare_read(
            scanner,
            picc,
            block_address,
            buffer
        ),
        TAG,
        "read fail"
    );

    ESP_LOGI(
        TAG,
        "Block %u contents:",
        block_address
    );

    ESP_LOG_BUFFER_HEX(
        TAG,
        buffer,
        RC522_MIFARE_BLOCK_SIZE
    );

    return ESP_OK;
}

/**
 * @brief Показывает экран успеха в зависимости от действия сервера.
 *
 * @param[in] action Выдача, возврат или неизвестное действие.
 */
static void show_success_for(CardAction action)
{
    switch (action) {
        case CARD_ACTION_ISSUED:
            gui_show_issued();
            break;

        case CARD_ACTION_RETURNED:
            gui_show_returned();
            break;

        default:
            gui_show_success();
            break;
    }
}

// --------------------------------------------------------------------------
// Обработка событий RC522
// --------------------------------------------------------------------------

/**
 * @brief Обрабатывает изменение состояния обнаруженной PICC-карты.
 *
 * @param[in] arg      Пользовательский контекст обработчика.
 * @param[in] base     База события.
 * @param[in] event_id Идентификатор события.
 * @param[in] data     Данные события RC522.
 *
 * @details
 * Обработчик вызывается библиотекой RC522 при изменении состояния карты.
 *
 * Для активной карты:
 * - выводит сведения о карте;
 * - переводит GUI в состояние проверки;
 * - проверяет совместимость типа карты с MIFARE Classic;
 * - пытается прочитать блок 1;
 * - выполняет деавторизацию;
 * - копирует UID карты;
 * - отправляет UID на сервер;
 * - отображает результат обработки.
 *
 * Если сервер возвращает ESP_ERR_NOT_FOUND, карта считается неизвестной.
 * Сетевой модуль отображает QR-код по registration_url,
 * полученному от сервера, для перехода к регистрации карты.
 */
static void on_picc_state_changed(
    void *arg,
    esp_event_base_t base,
    int32_t event_id,
    void *data)
{
    (void)arg;
    (void)base;
    (void)event_id;

    if (data == NULL) {
        ESP_LOGW(TAG, "Received empty PICC event");
        return;
    }

    rc522_picc_state_changed_event_t *event =
        (rc522_picc_state_changed_event_t *)data;

    rc522_picc_t *picc = event->picc;

    if (picc == NULL) {
        ESP_LOGW(TAG, "Received event without PICC");
        return;
    }

    if (picc->state != RC522_PICC_STATE_ACTIVE) {
        return;
    }

    ESP_LOGI(TAG, "Detected active card");

    // Вывод информации о карте и обновление GUI.
    rc522_picc_print(picc);
    gui_show_reading();

    // Проверка совместимости карты с MIFARE Classic.
    if (!rc522_mifare_type_is_classic_compatible(picc->type)) {
        ESP_LOGW(
            TAG,
            "Card is not supported by this example"
        );

        gui_show_error();
        return;
    }

    // Чтение блока 1 для диагностического сценария.
    uint8_t block[RC522_MIFARE_BLOCK_SIZE];

    if (read_block(scanner, picc, 1, block) == ESP_OK) {
        ESP_LOGI(
            TAG,
            "Successfully read block 1"
        );
    } else {
        ESP_LOGE(
            TAG,
            "Failed to read block 1"
        );
    }

    // Завершение MIFARE-сеанса после попытки чтения.
    if (rc522_mifare_deauth(scanner, picc) != ESP_OK) {
        ESP_LOGW(TAG, "Deauth failed");
    }

    // Формирование структуры UID для отправки на сервер.
    RFIDCard uid = {0};

    uint8_t uid_length = picc->uid.length;

    // Проверка размера UID.
    if (uid_length > sizeof(uid.bytes)) {
        ESP_LOGW(
            TAG,
            "UID too long: %u",
            uid_length
        );

        gui_show_error();
        return;
    }

    uid.size = uid_length;

    // Копирование UID карты.
    for (uint8_t i = 0; i < uid_length; i++) {
        uid.bytes[i] = picc->uid.value[i];
    }

    // Отправка UID на сервер.
    CardAction action = CARD_ACTION_UNKNOWN;

    esp_err_t result = sendRequest(uid, &action);

    if (result == ESP_OK) {
        ESP_LOGI(
            TAG,
            "Card successfully accepted"
        );

        show_success_for(action);
    }
    else if (result == ESP_ERR_NOT_FOUND) {
        ESP_LOGW(
            TAG,
            "Unknown card: registration required"
        );

        ESP_LOG_BUFFER_HEX(
            TAG,
            uid.bytes,
            uid.size
        );

        // QR-код регистрации уже отображён в sendRequest().
        // Не переключаем GUI, чтобы QR-код оставался на экране.
    }
    else {
        ESP_LOGW(
            TAG,
            "Card was not accepted: %s",
            esp_err_to_name(result)
        );

        gui_show_error();
    }
}

// --------------------------------------------------------------------------
// Публичная инициализация RFID-подсистемы
// --------------------------------------------------------------------------

/**
 * @brief Создаёт, настраивает и запускает RFID-считыватель RC522.
 *
 * @details
 * Последовательность инициализации:
 * 1. Создаёт SPI-драйвер RC522.
 * 2. Устанавливает драйвер.
 * 3. Создаёт экземпляр считывателя.
 * 4. Регистрирует обработчик события PICC_STATE_CHANGED.
 * 5. Запускает считыватель.
 */
void RFIDinit(void)
{
    ESP_ERROR_CHECK(
        rc522_spi_create(
            &driver_config,
            &driver
        )
    );

    ESP_ERROR_CHECK(
        rc522_driver_install(driver)
    );

    rc522_config_t scanner_config = {
        .driver = driver,
    };

    ESP_ERROR_CHECK(
        rc522_create(
            &scanner_config,
            &scanner
        )
    );

    ESP_ERROR_CHECK(
        rc522_register_events(
            scanner,
            RC522_EVENT_PICC_STATE_CHANGED,
            on_picc_state_changed,
            NULL
        )
    );

    ESP_ERROR_CHECK(
        rc522_start(scanner)
    );

    ESP_LOGI(
        TAG,
        "RFID reader initialized"
    );
}
