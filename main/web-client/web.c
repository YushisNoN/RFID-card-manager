/**
 * @file web.c
 * @brief Реализация Wi-Fi-подключения, веб-настройки и HTTP-клиента.
 *
 * @details
 * Модуль реализует три основные задачи:
 * - запуск Wi-Fi ESP32 в режиме AP + STA;
 * - предоставление HTTP-страницы для ввода SSID и пароля сети;
 * - сохранение параметров сети в NVS и автоматическое подключение
 *   к сохранённой сети после перезагрузки;
 * - отправку UID RFID-карты на сервер посредством HTTP POST.
 *
 * Параметры внешней Wi-Fi сети хранятся в разделе NVS с пространством
 * имён "wifi_cfg" и ключами "ssid" и "password".
 */

#include "web.h"

#include <stdio.h>
#include <string.h>
#include <stdint.h>

#include "esp_log.h"
#include "esp_http_client.h"
#include "esp_wifi.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "esp_http_server.h"
#include "esp_system.h"
#include "nvs.h"
#include "cJSON.h"
#include "gui.h"

#include "freertos/event_groups.h"
#include "freertos/task.h"

/*
 * Неиспользуемые в текущей реализации глобальные переменные WIFI_SSID
 * и WIFI_PASSWORD удалены: параметры внешней сети загружаются из NVS.
 * Это также предотвращает случайную публикацию пароля Wi-Fi в репозитории.
 */

/**
 * @brief URL endpoint, принимающего UID RFID-карты.
 *
 * @note При переносе сервера в другую сеть необходимо изменить адрес.
 */
char* SERVER_URL    = "http://91.92.43.183/api/checkUID";

/**
 * @brief URL endpoint регистрации новой карты (UID + ИСУ).
 *
 * @note Адрес сервера должен совпадать с SERVER_URL.
 */
char* SERVER_NEW_CARD_URL = "http://91.92.43.183/api/cards/new";

/**
 * @brief HTTP-статус, которым сервер сообщает, что UID карты нет в базе.
 *
 * @note Предположение: сервер отвечает 404 на неизвестный UID в /api/checkUID.
 *       Если сервер сообщает об этом иначе, менять нужно здесь.
 */
#define HTTP_STATUS_UNKNOWN_CARD 404

/** @brief Длина ИСУ в цифрах. */
#define ISU_DIGITS 6


/**
 * @brief Загружает сохранённые параметры Wi-Fi из NVS.
 * @return true, если SSID успешно прочитан; иначе false.
 *
 * @details
 * Читает строковые значения из пространства имён "wifi_cfg":
 * - "ssid" — название сети;
 * - "password" — пароль сети.
 * Если пароль отсутствует, используется пустая строка.
 *
 * @note Функция предполагает, что NVS уже инициализирована в main.c.
 */
static bool load_wifi_credentials(void);

/**
 * @brief Извлекает и декодирует значение поля HTML-формы.
 * @param[in] body Тело HTTP-запроса в формате application/x-www-form-urlencoded.
 * @param[in] key Имя искомого поля.
 * @param[out] output Буфер для декодированного значения.
 * @param[in] output_size Размер выходного буфера в байтах.
 * @return true, если поле найдено и успешно декодировано; иначе false.
 *
 * @details
 * Преобразует '+' в пробел и последовательности "%XX" в соответствующие
 * байты. В конце добавляет нулевой терминатор.
 */
static bool get_form_value(
    const char *body,
    const char *key,
    char *output,
    size_t output_size
);


/**
 * @brief HTML-страница настройки Wi-Fi.
 *
 * @details
 * Страница содержит форму, отправляющую SSID и пароль методом POST
 * на URI "/save". HTML и CSS встроены в прошивку как строковый литерал;
 * отдельные файлы фронтенда для этой страницы не требуются.
 */
static const char setup_page[] =
"<!DOCTYPE html>"

"<html lang='ru'>"
    "<head>"
        "<meta charset='UTF-8'>"
        "<meta name='viewport' content='width=device-width, initial-scale=1'>"
        "<title>RFID Setup</title>"
        "<style>"
            "*{box-sizing:border-box}"
            "body{margin:0;min-height:100vh;display:flex;align-items:center;"
            "justify-content:center;background:#0b1020;color:#f2f6ff;"
            "font-family:Arial,sans-serif;padding:20px}"
            ".panel{width:100%;max-width:420px;background:#151f35;"
            "border:1px solid #263b59;border-radius:20px;padding:28px;"
            "box-shadow:0 15px 50px #0008}"
            ".logo{color:#35d6f5;font-size:13px;letter-spacing:3px;"
            "font-weight:bold;margin-bottom:25px}"
            "h1{font-size:25px;margin:0 0 10px}"
            ".sub{color:#91a1bb;font-size:14px;line-height:1.5;"
            "margin-bottom:25px}"
            "label{display:block;font-size:13px;color:#b9c9df;margin:18px 0 8px}"
            "input{width:100%;padding:14px;border-radius:10px;"
            "border:1px solid #344966;background:#0e182b;color:white;"
            "font-size:15px;outline:none}"
            "input:focus{border-color:#35d6f5}"
            "button{width:100%;margin-top:25px;padding:15px;"
            "border:0;border-radius:11px;background:#168db5;"
            "color:white;font-weight:bold;font-size:15px;cursor:pointer}"
            "button:active{transform:scale(.98)}"
            ".note{font-size:12px;color:#8192aa;margin-top:20px;"
            "text-align:center;line-height:1.5}"
            "</style>"
    "</head>"
    "<body>"
        "<main class='panel'>"
            "<div class='logo'>RFID TERMINAL</div>"
                "<h1>Настройка Wi-Fi</h1>"
                "<p class='sub'>Укажите сеть, к которой необходимо подключить терминал.</p>"
                "<form method='POST' action='/save'>"
                    "<label>Название сети (SSID)</label>"
                    "<input name='ssid' maxlength='32' required autocomplete='off' "
                    "placeholder='Название Wi-Fi'>"
                    "<label>Пароль сети</label>"
                    "<input name='password' type='password' maxlength='63' "
                    "autocomplete='new-password' placeholder='Пароль Wi-Fi'>"
                    "<button type='submit'>Сохранить и подключиться</button>"
                "</form>"
            "<div class='note'>Настройки сохраняются в памяти устройства."
            "<br>После сохранения терминал перезапустится.</div>"
        "</main>"
    "</body>"
"</html>";


/** @brief Тег ESP-IDF для сообщений журнала сетевого модуля. */
static const char *TAG = "HTTP_CLIENT";

/**
 * @brief Бит группы событий, означающий, что Wi-Fi STA получила IP-адрес.
 * @details Бит устанавливается при IP_EVENT_STA_GOT_IP и сбрасывается
 *          при WIFI_EVENT_STA_DISCONNECTED.
 */
#define WIFI_CONNECTED_BIT BIT0


/** @brief SSID точки доступа, создаваемой самим терминалом для настройки. */
#define SETUP_AP_SSID      "RFID-Setup"

/**
 * @brief Пароль точки доступа настройки.
 * @warning Это значение является стандартным примером. Перед публикацией
 *          и эксплуатацией устройства следует задать уникальный пароль.
 */
#define SETUP_AP_PASSWORD  "rfidsetup"

/** @brief Признак наличия сохранённых параметров внешней Wi-Fi сети. */
static bool wifi_has_credentials = false;

/** @brief Группа событий FreeRTOS для синхронизации состояния Wi-Fi. */
static EventGroupHandle_t wifi_event_group;

/** @brief Буфер SSID, загружаемый из NVS; максимум 32 байта плюс '\0'. */
static char saved_ssid[33];

/** @brief Буфер пароля, загружаемый из NVS; максимум 63 байта плюс '\0'. */
static char saved_password[65];

/** @brief Дескриптор встроенного HTTP-сервера страницы настройки. */
static httpd_handle_t setup_server = NULL;

/**
 * @brief Обработчик GET-запроса к корневому URI "/".
 * @param[in,out] req Запрос HTTP-сервера ESP-IDF.
 * @return Результат отправки HTML-страницы клиенту.
 * @details Отправляет встроенную страницу setup_page с типом содержимого
 *          text/html и кодировкой UTF-8. Запрещает использование кэша.
 */
static esp_err_t root_handler(httpd_req_t *req)
{
    httpd_resp_set_type(req, "text/html; charset=utf-8");

    httpd_resp_set_hdr(req, "Cache-Control", "no-store");

    return httpd_resp_send(
        req,
        setup_page,
        HTTPD_RESP_USE_STRLEN
    );
}

/**
 * @brief Обработчик POST-запроса к URI "/save".
 * @param[in,out] req HTTP-запрос с полями ssid и password.
 * @return ESP_OK при успешной отправке ответа; код ошибки при сбое.
 *
 * @details
 * Получает тело HTML-формы, декодирует поля SSID и пароля, проверяет
 * допустимую длину значений и сохраняет их в NVS в пространстве имён
 * "wifi_cfg". После успешной отправки страницы-подтверждения перезапускает
 * ESP32, чтобы устройство подключилось к новой сети.
 *
 * @retval ESP_FAIL Ошибка при чтении тела HTTP-запроса.
 * @retval ESP_OK Ответ успешно отправлен (при успешном сохранении после
 *         этого запрашивается перезапуск устройства).
 *
 * @note Допустимая длина SSID — от 1 до 32 байт. Пароль может быть пустым
 *       для открытой сети либо содержать от 8 до 63 байт.
 */
static esp_err_t save_handler(httpd_req_t *req)
{
    char body[512] = {0};

    if (req->content_len == 0 ||
        req->content_len >= sizeof(body)) {

        httpd_resp_set_status(req, "400 Bad Request");
        return httpd_resp_sendstr(req, "Invalid request");
    }

    size_t received = 0;

    while (received < req->content_len) {
        int ret = httpd_req_recv(
            req,
            body + received,
            req->content_len - received
        );

        if (ret <= 0) {
            return ESP_FAIL;
        }

        received += ret;
    }

    body[received] = '\0';

    char ssid[33] = {0};
    char password[65] = {0};

    if (!get_form_value(
            body,
            "ssid",
            ssid,
            sizeof(ssid)
        ) ||
        !get_form_value(
            body,
            "password",
            password,
            sizeof(password)
        )) {

        httpd_resp_set_status(req, "400 Bad Request");
        return httpd_resp_sendstr(req, "Invalid form data");
    }

    size_t ssid_len = strlen(ssid);
    size_t password_len = strlen(password);

    if (ssid_len == 0 || ssid_len > 32) {
        httpd_resp_set_status(req, "400 Bad Request");
        return httpd_resp_sendstr(req, "Invalid SSID");
    }

    if (password_len != 0 &&
        (password_len < 8 || password_len > 63)) {

        httpd_resp_set_status(req, "400 Bad Request");
        return httpd_resp_sendstr(
            req,
            "Wi-Fi password must contain 8-63 characters or be empty"
        );
    }

    nvs_handle_t handle;

    esp_err_t err = nvs_open(
        "wifi_cfg",
        NVS_READWRITE,
        &handle
    );

    if (err != ESP_OK) {
        httpd_resp_set_status(req, "500 Internal Server Error");
        return httpd_resp_sendstr(req, "NVS open failed");
    }

    err = nvs_set_str(handle, "ssid", ssid);

    if (err == ESP_OK) {
        err = nvs_set_str(handle, "password", password);
    }

    if (err == ESP_OK) {
        err = nvs_commit(handle);
    }

    nvs_close(handle);

    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to save Wi-Fi credentials: %s",
                 esp_err_to_name(err));

        httpd_resp_set_status(req, "500 Internal Server Error");
        return httpd_resp_sendstr(req, "Failed to save settings");
    }

    ESP_LOGI(TAG, "Wi-Fi credentials saved for: %s", ssid);

    httpd_resp_set_type(req, "text/html; charset=utf-8");

    const char *response =
        "<html lang='ru'><meta charset='UTF-8'>"
        "<body style='background:#101827;color:white;"
        "font-family:Arial;text-align:center;padding:50px'>"
        "<h2>Настройки сохранены!</h2>"
        "<p>Терминал перезапускается и подключается к новой сети.</p>"
        "</body></html>";

    esp_err_t send_err = httpd_resp_sendstr(req, response);

    if (send_err == ESP_OK) {
        vTaskDelay(pdMS_TO_TICKS(1200));
        esp_restart();
    }

    return send_err;
}


/**
 * @brief Запускает HTTP-сервер веб-настройки Wi-Fi.
 * @return Функция не возвращает значение.
 *
 * @details
 * Создаёт HTTP-сервер на порту 80 и регистрирует маршруты:
 * - GET "/" — отображение страницы настройки;
 * - POST "/save" — сохранение параметров Wi-Fi.
 *
 * @note В текущей реализации ошибки запуска и регистрации обработчиков
 *       приводят к вызову ESP_ERROR_CHECK и остановке приложения.
 */
static void start_setup_server(void)
{
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();

    config.server_port = 80;

    ESP_ERROR_CHECK(
        httpd_start(&setup_server, &config)
    );

    static const httpd_uri_t root_uri = {
        .uri = "/",
        .method = HTTP_GET,
        .handler = root_handler,
        .user_ctx = NULL
    };

    static const httpd_uri_t save_uri = {
        .uri = "/save",
        .method = HTTP_POST,
        .handler = save_handler,
        .user_ctx = NULL
    };

    ESP_ERROR_CHECK(
        httpd_register_uri_handler(setup_server, &root_uri)
    );

    ESP_ERROR_CHECK(
        httpd_register_uri_handler(setup_server, &save_uri)
    );

    ESP_LOGI(TAG, "Wi-Fi setup page: http://192.168.4.1");
}

/** @brief Значение "status" в ответе сервера: плата выдана. */
#define STATUS_ISSUED   "issued"
/** @brief Значение "status" в ответе сервера: плата возвращена. */
#define STATUS_RETURNED "returned"

/** @brief Накопитель тела HTTP-ответа. */
typedef struct {
    char *buf;      /**< Буфер для тела ответа. */
    size_t size;    /**< Размер буфера. */
    size_t len;     /**< Сколько байтов уже записано. */
} http_body_t;

/**
 * @brief Обработчик событий HTTP-клиента: копирует тело ответа в буфер.
 * @param[in] evt Событие HTTP-клиента; user_data указывает на http_body_t.
 * @return ESP_OK.
 *
 * @details Лишние байты, не поместившиеся в буфер, отбрасываются.
 */
static esp_err_t http_event_cb(esp_http_client_event_t *evt)
{
    http_body_t *b = (http_body_t *)evt->user_data;

    if (evt->event_id == HTTP_EVENT_ON_DATA && b != NULL &&
        b->buf != NULL && b->size > 1 && evt->data_len > 0) {
        size_t room = b->size - 1 - b->len;
        size_t n = (size_t)evt->data_len < room ? (size_t)evt->data_len : room;
        memcpy(b->buf + b->len, evt->data, n);
        b->len += n;
        b->buf[b->len] = '\0';
    }
    return ESP_OK;
}

/**
 * @brief Пропускает пробельные символы JSON.
 * @param[in] p Текущая позиция в строке.
 * @return Позиция первого непробельного символа.
 */
static const char *skip_ws(const char *p)
{
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') {
        p++;
    }
    return p;
}

/**
 * @brief Определяет действие сервера по полю "status" в теле ответа.
 * @param[in] body Тело ответа, например {"status":"issued"}.
 * @return CARD_ACTION_ISSUED, CARD_ACTION_RETURNED или CARD_ACTION_UNKNOWN,
 *         если поля нет или значение не распознано.
 */
static CardAction parse_action(const char *body)
{
    const char *p = strstr(body, "\"status\"");
    if (p == NULL) {
        return CARD_ACTION_UNKNOWN;
    }

    p = skip_ws(p + strlen("\"status\""));
    if (*p != ':') {
        return CARD_ACTION_UNKNOWN;
    }
    p = skip_ws(p + 1);
    if (*p != '"') {
        return CARD_ACTION_UNKNOWN;
    }
    p++;

    if (strncmp(p, STATUS_ISSUED "\"", strlen(STATUS_ISSUED) + 1) == 0) {
        return CARD_ACTION_ISSUED;
    }
    if (strncmp(p, STATUS_RETURNED "\"", strlen(STATUS_RETURNED) + 1) == 0) {
        return CARD_ACTION_RETURNED;
    }
    return CARD_ACTION_UNKNOWN;
}

/**
 * @brief Формирует JSON с UID карты и, при необходимости, ИСУ.
 * @param[in]  uid  UID карты.
 * @param[in]  isu  Строка ИСУ или NULL, если ИСУ в запрос не входит.
 * @param[out] out  Выходной буфер.
 * @param[in]  size Размер выходного буфера.
 * @retval ESP_OK JSON сформирован.
 * @retval ESP_ERR_INVALID_SIZE JSON не помещается в буфер.
 *
 * @details Формат: {"size":N,"bytes":[...]} или
 *          {"size":N,"bytes":[...],"isu":"123456"}.
 */
static esp_err_t build_uid_json(const RFIDCard *uid, const char *isu,
                                char *out, size_t size)
{
    int n = snprintf(out, size, "{\"size\":%u,\"bytes\":[", uid->size);
    if (n < 0 || (size_t)n >= size) {
        return ESP_ERR_INVALID_SIZE;
    }
    size_t off = (size_t)n;

    for (int i = 0; i < uid->size; i++) {
        n = snprintf(out + off, size - off, "%s%u",
                     i == 0 ? "" : ",", uid->bytes[i]);
        if (n < 0 || (size_t)n >= size - off) {
            return ESP_ERR_INVALID_SIZE;
        }
        off += (size_t)n;
    }

    if (isu != NULL) {
        n = snprintf(out + off, size - off, "],\"isu\":\"%s\"}", isu);
    } else {
        n = snprintf(out + off, size - off, "]}");
    }
    if (n < 0 || (size_t)n >= size - off) {
        return ESP_ERR_INVALID_SIZE;
    }
    return ESP_OK;
}

/**
 * @brief Выполняет HTTP POST с JSON-телом и возвращает статус ответа.
 * @param[in]  url        Адрес endpoint.
 * @param[in]  json       Тело запроса.
 * @param[out] status_out HTTP-статус ответа (только при ESP_OK).
 * @param[out] resp       Буфер для тела ответа или NULL, если оно не нужно.
 * @param[in]  resp_size  Размер буфера resp.
 * @retval ESP_OK Запрос выполнен, статус записан в status_out.
 * @retval ESP_ERR_TIMEOUT Станция ESP32 не подключена к Wi-Fi.
 * @retval ESP_FAIL HTTP-клиент не удалось создать.
 * @retval Другой код Ошибка HTTP-клиента.
 *
 * @details Перед отправкой ждёт подключения к Wi-Fi не более пяти секунд.
 */
static esp_err_t post_json(const char *url, const char *json, int *status_out,
                           char *resp, size_t resp_size)
{
    EventBits_t bits = xEventGroupWaitBits(
        wifi_event_group,
        WIFI_CONNECTED_BIT,
        pdFALSE,
        pdTRUE,
        pdMS_TO_TICKS(5000)
    );

    if (!(bits & WIFI_CONNECTED_BIT)) {
        ESP_LOGE(TAG, "Wi-Fi is not connected");
        return ESP_ERR_TIMEOUT;
    }

    ESP_LOGI(TAG, "POST %s: %s", url, json);

    if (resp != NULL && resp_size > 0) {
        resp[0] = '\0';
    }
    http_body_t body = { .buf = resp, .size = resp_size, .len = 0 };

    esp_http_client_config_t config = {
        .url = url,
        .method = HTTP_METHOD_POST,
        .timeout_ms = 5000,
        .event_handler = http_event_cb,
        .user_data = &body,
    };

    esp_http_client_handle_t client = esp_http_client_init(&config);
    if (client == NULL) {
        ESP_LOGE(TAG, "Failed to initialize HTTP client");
        return ESP_FAIL;
    }

    esp_err_t err = esp_http_client_set_header(client, "Content-Type",
                                               "application/json");
    if (err == ESP_OK) {
        err = esp_http_client_set_post_field(client, json, (int)strlen(json));
    }
    if (err == ESP_OK) {
        err = esp_http_client_perform(client);
    }

    if (err == ESP_OK) {
        *status_out = esp_http_client_get_status_code(client);
        ESP_LOGI(TAG, "HTTP Status = %d, body: %s", *status_out,
                 (resp != NULL) ? resp : "");
    } else {
        ESP_LOGE(TAG, "HTTP request failed: %s", esp_err_to_name(err));
    }

    esp_http_client_cleanup(client);
    return err;
}

/**
 * @brief Извлекает registration_url из JSON-ответа сервера.
 *
 * @param[in] json JSON-строка ответа сервера.
 * @param[out] url Буфер для сохранения URL.
 * @param[in] url_size Размер буфера.
 *
 * @return true, если URL успешно извлечён.
 */
static bool extract_registration_url(
    const char *json,
    char *url,
    size_t url_size)
{
    if (json == NULL || url == NULL || url_size == 0) {
        return false;
    }

    cJSON *root = cJSON_Parse(json);

    if (root == NULL) {
        ESP_LOGE(TAG, "Invalid JSON response");
        return false;
    }

    cJSON *url_item = cJSON_GetObjectItemCaseSensitive(
        root,
        "registration_url"
    );

    bool success = false;

    if (cJSON_IsString(url_item) &&
        url_item->valuestring != NULL) {

        size_t len = strlen(url_item->valuestring);

        if (len < url_size) {
            memcpy(url, url_item->valuestring, len + 1);
            success = true;
        } else {
            ESP_LOGE(TAG, "Registration URL is too long");
        }
    } else {
        ESP_LOGE(TAG, "registration_url not found");
    }

    cJSON_Delete(root);

    return success;
}

/**
 * @brief Отправляет UID RFID-карты на сервер для проверки.
 * @param[in]  uid    RFID UID: длина и массив байтов.
 * @param[out] action Выдача или возврат по полю "status" ответа; может быть NULL.
 * @return Результат операции в формате esp_err_t.
 *
 * @retval ESP_OK Сервер вернул HTTP 200.
 * @retval ESP_ERR_NOT_FOUND Сервер ответил, что UID нет в базе
 *         (HTTP_STATUS_UNKNOWN_CARD).
 * @retval ESP_ERR_INVALID_ARG UID имеет недопустимую длину.
 * @retval ESP_ERR_TIMEOUT Станция ESP32 не подключена к Wi-Fi.
 * @retval ESP_ERR_INVALID_SIZE JSON не помещается в буфер.
 * @retval ESP_FAIL Любой другой HTTP-статус или сбой HTTP-клиента.
 * @retval Другой код Ошибка HTTP-клиента.
 */
esp_err_t sendRequest(RFIDCard uid, CardAction *action) {
    if (action != NULL) {
        *action = CARD_ACTION_UNKNOWN;
    }

    if (uid.size == 0 || uid.size > sizeof(uid.bytes)) {
        ESP_LOGE(TAG, "Invalid UID size: %d", uid.size);
        return ESP_ERR_INVALID_ARG;
    }

    char json[128];
    esp_err_t err = build_uid_json(&uid, NULL, json, sizeof(json));
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "JSON buffer overflow");
        return err;
    }

    char resp[512];
    int status = 0;
    err = post_json(SERVER_URL, json, &status, resp, sizeof(resp));
    if (err != ESP_OK) {
        return err;
    }

    if (status == 200) {
        if (action != NULL) {
            *action = parse_action(resp);
        }
        return ESP_OK;
    }
    if (status == HTTP_STATUS_UNKNOWN_CARD) {
        ESP_LOGW(TAG, "Unknown card");

        char registration_url[512] = {0};

        if (extract_registration_url(
                resp,
                registration_url,
                sizeof(registration_url))) {

            ESP_LOGI(
                TAG,
                "Registration URL received"
            );

            esp_err_t gui_err = gui_show_registration_qr(
                registration_url
            );

            if (gui_err != ESP_OK) {
                ESP_LOGE(
                    TAG,
                    "Failed to display registration QR: %s",
                    esp_err_to_name(gui_err)
                );
            }
        } else {
            ESP_LOGE(
                TAG,
                "Failed to extract registration URL"
            );
        }

        return ESP_ERR_NOT_FOUND;
    }

    ESP_LOGW(TAG, "Server rejected UID. HTTP Status = %d", status);
    return ESP_FAIL;
}

/**
 * @brief Регистрирует неизвестную карту: отправляет UID и ИСУ студента.
 * @param[in]  uid    UID карты.
 * @param[in]  isu    Строка ровно из 6 цифр.
 * @param[out] action Выдача или возврат по необязательному полю "status"
 *                    ответа; может быть NULL.
 * @return Результат операции в формате esp_err_t.
 *
 * @retval ESP_OK Сервер вернул HTTP 2xx.
 * @retval ESP_ERR_INVALID_ARG UID недопустимой длины или ИСУ не из 6 цифр.
 * @retval ESP_ERR_TIMEOUT Станция ESP32 не подключена к Wi-Fi.
 * @retval ESP_FAIL Сервер вернул не 2xx.
 * @retval Другой код Ошибка HTTP-клиента.
 *
 * @details Тело запроса: {"size":N,"bytes":[...],"isu":"123456"},
 *          endpoint — SERVER_NEW_CARD_URL.
 */
esp_err_t sendNewCard(RFIDCard uid, const char *isu, CardAction *action) {
    if (action != NULL) {
        *action = CARD_ACTION_UNKNOWN;
    }

    if (uid.size == 0 || uid.size > sizeof(uid.bytes)) {
        ESP_LOGE(TAG, "Invalid UID size: %d", uid.size);
        return ESP_ERR_INVALID_ARG;
    }

    if (isu == NULL || strlen(isu) != ISU_DIGITS) {
        ESP_LOGE(TAG, "ISU must be %d digits", ISU_DIGITS);
        return ESP_ERR_INVALID_ARG;
    }
    for (int i = 0; i < ISU_DIGITS; i++) {
        if (isu[i] < '0' || isu[i] > '9') {
            ESP_LOGE(TAG, "ISU must contain only digits");
            return ESP_ERR_INVALID_ARG;
        }
    }

    char json[128];
    esp_err_t err = build_uid_json(&uid, isu, json, sizeof(json));
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "JSON buffer overflow");
        return err;
    }

    char resp[96];
    int status = 0;
    err = post_json(SERVER_NEW_CARD_URL, json, &status, resp, sizeof(resp));
    if (err != ESP_OK) {
        return err;
    }

    if (status >= 200 && status < 300) {
        if (action != NULL) {
            *action = parse_action(resp);
        }
        return ESP_OK;
    }

    ESP_LOGW(TAG, "Server rejected new card. HTTP Status = %d", status);
    return ESP_FAIL;
}


/**
 * @brief Обработчик событий Wi-Fi и IP-уровня.
 * @param[in] arg Пользовательский аргумент обработчика (не используется).
 * @param[in] event_base База события ESP-IDF: WIFI_EVENT или IP_EVENT.
 * @param[in] event_id Идентификатор события внутри базы.
 * @param[in] event_data Данные события; для IP_EVENT_STA_GOT_IP содержит
 *                       структуру ip_event_got_ip_t.
 *
 * @details
 * При запуске станции инициирует подключение, если параметры сети найдены.
 * При потере соединения сбрасывает WIFI_CONNECTED_BIT и запускает повторное
 * подключение. При получении IP-адреса устанавливает WIFI_CONNECTED_BIT.
 */
static void wifi_event_handler(
    void *arg,
    esp_event_base_t event_base,
    int32_t event_id,
    void *event_data
)
{
    if (event_base == WIFI_EVENT &&
        event_id == WIFI_EVENT_STA_START) {

        if (wifi_has_credentials) {
            ESP_LOGI(TAG, "Connecting to saved Wi-Fi...");
            esp_wifi_connect();
        }
    }
    else if (event_base == WIFI_EVENT &&
             event_id == WIFI_EVENT_STA_DISCONNECTED) {

        xEventGroupClearBits(
            wifi_event_group,
            WIFI_CONNECTED_BIT
        );

        ESP_LOGW(TAG, "Wi-Fi disconnected");

        if (wifi_has_credentials) {
            esp_wifi_connect();
        }
    }
    else if (event_base == IP_EVENT &&
             event_id == IP_EVENT_STA_GOT_IP) {

        ip_event_got_ip_t *event =
            (ip_event_got_ip_t *)event_data;

        ESP_LOGI(
            TAG,
            "Connected! IP: " IPSTR,
            IP2STR(&event->ip_info.ip)
        );

        xEventGroupSetBits(
            wifi_event_group,
            WIFI_CONNECTED_BIT
        );
    }
}

static void wifi_qr_timeout_task(void *arg)
{
    (void)arg;

    EventBits_t bits = xEventGroupWaitBits(
        wifi_event_group,
        WIFI_CONNECTED_BIT,
        pdFALSE,
        pdTRUE,
        pdMS_TO_TICKS(15000)
    );

    if (!(bits & WIFI_CONNECTED_BIT)) {
        ESP_LOGW(TAG, "Wi-Fi connection timeout");

        gui_show_wifi_setup_qr();
    }

    vTaskDelete(NULL);
}

/**
 * @brief Инициализирует сетевые интерфейсы и запускает Wi-Fi.
 *
 * @details
 * Создаёт сетевой стек ESP-NETIF и event loop, создаёт интерфейсы AP и STA,
 * загружает сохранённые параметры из NVS, инициализирует Wi-Fi и регистрирует
 * обработчики событий. После этого настраивает точку доступа RFID-Setup,
 * переводит Wi-Fi в режим WIFI_MODE_APSTA, при наличии сохранённых параметров
 * настраивает STA, запускает Wi-Fi и HTTP-сервер настройки.
 *
 * @note Функция не ожидает получения IP-адреса внешней сетью. Состояние
 *       подключения определяется событием IP_EVENT_STA_GOT_IP.
 *
 * @warning Используются ESP_ERROR_CHECK: ошибка критической операции
 *          приводит к аварийному завершению текущего приложения.
 */
void wifi_init_sta(void)
{
    // Network initialization

    ESP_ERROR_CHECK(esp_netif_init());

    ESP_ERROR_CHECK(esp_event_loop_create_default());

    esp_netif_create_default_wifi_ap();
    esp_netif_create_default_wifi_sta();

    wifi_event_group = xEventGroupCreate();

    if (wifi_event_group == NULL) {
        ESP_LOGE(TAG, "Failed to create Wi-Fi event group");
        return;
    }

    // Load saved credentials

    wifi_has_credentials = load_wifi_credentials();

    // Initialize Wi-Fi

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();

    ESP_ERROR_CHECK(esp_wifi_init(&cfg));

    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));

    ESP_ERROR_CHECK(
        esp_event_handler_register(
            WIFI_EVENT,
            ESP_EVENT_ANY_ID,
            wifi_event_handler,
            NULL
        )
    );

    ESP_ERROR_CHECK(
        esp_event_handler_register(
            IP_EVENT,
            IP_EVENT_STA_GOT_IP,
            wifi_event_handler,
            NULL
        )
    );

    // Access point configuration

    wifi_config_t ap_config = {0};

    memcpy(
        ap_config.ap.ssid,
        SETUP_AP_SSID,
        strlen(SETUP_AP_SSID)
    );

    memcpy(
        ap_config.ap.password,
        SETUP_AP_PASSWORD,
        strlen(SETUP_AP_PASSWORD)
    );

    ap_config.ap.ssid_len = strlen(SETUP_AP_SSID);
    ap_config.ap.channel = 1;
    ap_config.ap.max_connection = 4;
    ap_config.ap.authmode = WIFI_AUTH_WPA2_PSK;

    // AP + STA mode

    ESP_ERROR_CHECK(
        esp_wifi_set_mode(WIFI_MODE_APSTA)
    );

    ESP_ERROR_CHECK(
        esp_wifi_set_config(WIFI_IF_AP, &ap_config)
    );

    // Configure station if credentials exist


    if (wifi_has_credentials) {
        wifi_config_t sta_config = {0};

        memcpy(
            sta_config.sta.ssid,
            saved_ssid,
            strlen(saved_ssid)
        );

        memcpy(
            sta_config.sta.password,
            saved_password,
            strlen(saved_password)
        );

        ESP_ERROR_CHECK(
            esp_wifi_set_config(WIFI_IF_STA, &sta_config)
        );

        ESP_LOGI(TAG, "Saved Wi-Fi credentials loaded");
    } else {
        ESP_LOGW(TAG, "No Wi-Fi credentials. Setup mode enabled");
    }

    // Start Wi-Fi

    ESP_ERROR_CHECK(esp_wifi_start());
    if (!wifi_has_credentials) {
        ESP_LOGW(TAG, "No Wi-Fi credentials. Showing setup QR");

        gui_show_wifi_setup_qr();
    }

    if (wifi_has_credentials) {
        xTaskCreate(
            wifi_qr_timeout_task,
            "wifi_qr_timeout",
            3072,
            NULL,
            4,
            NULL
        );
    }

    // Start configuration web server

    start_setup_server();

    ESP_LOGI(TAG, "================================");
    ESP_LOGI(TAG, "Wi-Fi setup access point started");
    ESP_LOGI(TAG, "SSID: %s", SETUP_AP_SSID);
    ESP_LOGI(TAG, "Open: http://192.168.4.1");
    ESP_LOGI(TAG, "================================");
}


/**
 * @brief Загружает сохранённые SSID и пароль из NVS.
 * @return true, если SSID найден и успешно прочитан; иначе false.
 * @details Использует пространство имён "wifi_cfg" и ключи "ssid"
 *          и "password". Если ключ пароля отсутствует, поле пароля
 *          устанавливается в пустую строку.
 */
static bool load_wifi_credentials(void)
{
    nvs_handle_t handle;

    esp_err_t err = nvs_open(
        "wifi_cfg",
        NVS_READONLY,
        &handle
    );

    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Wi-Fi credentials not found");
        return false;
    }

    size_t ssid_len = sizeof(saved_ssid);

    err = nvs_get_str(
        handle,
        "ssid",
        saved_ssid,
        &ssid_len
    );

    if (err != ESP_OK || saved_ssid[0] == '\0') {
        nvs_close(handle);
        return false;
    }

    size_t password_len = sizeof(saved_password);

    err = nvs_get_str(
        handle,
        "password",
        saved_password,
        &password_len
    );

    if (err != ESP_OK) {
        saved_password[0] = '\0';
    }

    nvs_close(handle);

    ESP_LOGI(TAG, "Saved Wi-Fi network: %s", saved_ssid);

    return true;
}


/**
 * @brief Преобразует шестнадцатеричный символ в числовое значение.
 * @param[in] c Символ от '0' до '9', 'A' до 'F' или 'a' до 'f'.
 * @return Значение от 0 до 15 либо -1, если символ не является HEX-цифрой.
 * @details Вспомогательная функция для декодирования URL-последовательностей
 *          вида "%XX" в get_form_value().
 */
static int hex_value(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;

    return -1;
}


/**
 * @brief Находит поле HTML-формы и декодирует его значение.
 * @param[in] body Тело формы с парами параметров, разделёнными '&'.
 * @param[in] key Имя параметра, например "ssid" или "password".
 * @param[out] output Буфер для результата.
 * @param[in] output_size Размер буфера output.
 * @return true, если искомый параметр найден и декодирован; иначе false.
 *
 * @details
 * Поддерживает кодирование application/x-www-form-urlencoded:
 * символ '+' преобразуется в пробел, а последовательность "%XX" —
 * в байт с шестнадцатеричным значением XX. Функция проверяет границы
 * выходного буфера и добавляет завершающий нулевой байт.
 */
static bool get_form_value(
    const char *body,
    const char *key,
    char *output,
    size_t output_size
)
{
    size_t key_len = strlen(key);

    const char *p = body;

    while (*p != '\0') {
        const char *end = strchr(p, '&');

        size_t pair_len = end
            ? (size_t)(end - p)
            : strlen(p);

        if (pair_len > key_len &&
            memcmp(p, key, key_len) == 0 &&
            p[key_len] == '=') {

            const char *value = p + key_len + 1;

            size_t value_len = pair_len - key_len - 1;

            size_t src = 0;
            size_t dst = 0;

            while (src < value_len) {
                char c = value[src++];

                if (c == '+') {
                    c = ' ';
                }
                else if (c == '%') {
                    if (src + 1 >= value_len) {
                        return false;
                    }

                    int high = hex_value(value[src]);
                    int low = hex_value(value[src + 1]);

                    if (high < 0 || low < 0) {
                        return false;
                    }

                    c = (char)((high << 4) | low);
                    src += 2;
                }

                if (c == '\0' || dst + 1 >= output_size) {
                    return false;
                }

                output[dst++] = c;
            }

            output[dst] = '\0';

            return true;
        }

        if (end == NULL) {
            break;
        }

        p = end + 1;
    }

    return false;
}