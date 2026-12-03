//! # HTTP Server
//!
//! Данный модуль реализует HTTP-сервер приложения RFID Card Manager.
//!
//! Сервер отвечает за:
//! - Приём и обработку входящих HTTP-соединений.
//! - Обработку GET и POST запросов.
//! - Раздачу статических файлов веб-интерфейса.
//! - Получение UID RFID-карт от ESP32.
//! - Проверку RFID-карт через PostgreSQL.
//! - Предоставление статистики и истории операций.
//! - Формирование HTTP-ответов в формате JSON.
//!
//! ## Поддерживаемые маршруты
//!
//! - GET /api/stats — получение статистики системы.
//! - GET /api/history — получение истории операций.
//! - POST /api/checkUID — проверка RFID-карты.
//! - POST /api/cards/new — регистрация карты по ИСУ.
//! - POST /api/register-card — регистрация карты по одноразовому токену.
//! - GET /* — получение статических файлов из директории public.
//!
//! ## Зависимости
//!
//! - std.Io.net — сетевое взаимодействие.
//! - models/rfid.zig — структура входящего RFID-запроса.
//! - database/db.zig — взаимодействие с PostgreSQL.
//!
//! ## Особенности реализации
//!
//! Обработка соединений выполняется последовательно.
//! После завершения обработки текущего соединения сервер
//! переходит к ожиданию следующего подключения.

const std = @import("std");
const net = std.Io.net;

const RFID = @import("models/rfid.zig");
const db_mod = @import("database/db.zig");
const Database = db_mod.Database;

/// Запускает HTTP-сервер приложения.
///
/// Создаёт TCP-сервер, привязанный ко всем сетевым интерфейсам
/// устройства, и начинает обработку входящих подключений.
///
/// После успешного запуска передаёт управление главному циклу
/// обработки соединений.
///
/// Parameters:
///     io: Интерфейс ввода-вывода Zig.
///     allocator: Аллокатор памяти для динамических операций.
///     port: TCP-порт, на котором будет работать сервер.
///     db: Указатель на инициализированное подключение к PostgreSQL.
///
/// Returns:
///     void — управление остаётся внутри серверного цикла.
///
/// Errors:
///     Возвращает ошибку при невозможности создать или запустить
///     TCP-сервер либо при возникновении ошибки главного цикла.
///
/// Network:
///     Сервер принимает подключения на адресе 0.0.0.0.
pub fn start(
    io: std.Io,
    allocator: std.mem.Allocator,
    port: u16,
    db: *Database,
) !void {
    const address = try net.IpAddress.parse("0.0.0.0", port);

    var net_server = try address.listen(io, .{
        .reuse_address = true,
    });
    defer net_server.deinit(io);

    std.debug.print(
        "Server is running at http://127.0.0.1:{d}\n",
        .{port},
    );

    try mainloop(io, allocator, &net_server, db);
}

/// Основной цикл обработки HTTP-соединений.
///
/// Ожидает входящие TCP-подключения и передаёт каждое принятое
/// соединение функции handleConnection.
///
/// Обработка выполняется последовательно: новое подключение
/// принимается после завершения обработки предыдущего.
///
/// Parameters:
///     io: Интерфейс ввода-вывода Zig.
///     allocator: Аллокатор памяти.
///     net_server: Указатель на запущенный TCP-сервер.
///     db: Указатель на подключение к PostgreSQL.
///
/// Errors:
///     Сетевые ошибки отдельных подключений не записываются в логи;
///     цикл продолжает принимать следующие подключения.
fn mainloop(
    io: std.Io,
    allocator: std.mem.Allocator,
    net_server: *net.Server,
    db: *Database,
) !void {
    while (true) {
        const conn = net_server.accept(io) catch {
            // Не записываем сетевые ошибки/попытки подключения в access-логи.
            continue;
        };

        // Ошибки некорректных/оборванных клиентских запросов не логируются.
        handleConnection(io, allocator, conn, db) catch {};
    }
}

/// Обрабатывает отдельное HTTP-соединение.
///
/// Выполняет чтение HTTP-запроса, анализ стартовой строки
/// и заголовков, определяет маршрут и вызывает соответствующий
/// обработчик.
///
/// Поддерживает следующие операции:
/// - Раздача статических файлов из public.
/// - Получение статистики и истории.
/// - Проверка UID RFID-карты.
/// - Регистрация UID по ИСУ студента.
///
/// Для RFID POST-маршрутов выполняет проверку заголовков и JSON,
/// валидацию UID, затем проверяет карту или регистрирует её по ИСУ.
/// Содержимое запросов и UID в логи не выводятся.
///
/// Parameters:
///     io: Интерфейс ввода-вывода Zig.
///     allocator: Аллокатор памяти для чтения и обработки данных.
///     conn: Принятое TCP-соединение.
///     db: Указатель на подключение к PostgreSQL.
///
/// Returns:
///     void — результат обработки передаётся через HTTP-ответ.
///
/// Errors:
///     Ошибки чтения и записи сетевых данных.
///     Ошибки выделения памяти.
///     Ошибки форматирования данных.
///
/// Memory:
///     TCP-соединение закрывается автоматически при выходе
///     из функции благодаря defer.
///     Временные выделенные ресурсы освобождаются после обработки.
fn handleConnection(
    io: std.Io,
    allocator: std.mem.Allocator,
    conn: net.Stream,
    db: *Database,
) !void {
    defer conn.close(io);

    var read_buf: [8192]u8 = undefined;
    var reader = conn.reader(io, &read_buf);
    var write_buf: [4096]u8 = undefined;
    var writer = conn.writer(io, &write_buf);

    const request_line = try reader.interface.takeDelimiterInclusive('\n');
    const request = std.mem.trimEnd(u8, request_line, "\r\n");

    const is_get_stats = std.mem.startsWith(u8, request, "GET /api/stats ");
    const is_get_history =
        std.mem.startsWith(u8, request, "GET /api/history ") or
        std.mem.startsWith(u8, request, "GET /api/history?");
    const is_check_uid = std.mem.startsWith(u8, request, "POST /api/checkUID ");
    const is_register_card = std.mem.startsWith(u8, request, "POST /api/cards/new ");
    const is_get_camera_stat =
        std.mem.startsWith(u8, request, "GET /api/stat?") or
        std.mem.startsWith(u8, request, "GET /api/stat ");

    const is_get_cards = std.mem.startsWith(u8, request, "GET /api/cards ");
    const is_update_card = std.mem.startsWith(u8, request, "POST /api/cards/update ");
    const is_delete_card = std.mem.startsWith(u8, request, "POST /api/cards/delete ");

    const is_register_by_token =
        std.mem.startsWith(u8, request, "POST /api/register-card ");

    var content_len: usize = 0;
    var has_content_length = false;
    var has_json_content_type = false;

    while (true) {
        const header_line = try reader.interface.takeDelimiterInclusive('\n');
        const header = std.mem.trim(u8, header_line, " \t\r\n");
        if (header.len == 0) break;

        const colon = std.mem.indexOfScalar(u8, header, ':') orelse continue;
        const name = std.mem.trim(u8, header[0..colon], " \t");
        const value = std.mem.trim(u8, header[colon + 1 ..], " \t");

        if (std.ascii.eqlIgnoreCase(name, "Content-Length")) {
            content_len = std.fmt.parseInt(usize, value, 10) catch {
                try sendResponse(&writer.interface, 400, "{\"error\":\"Invalid Content-Length\"}");
                return;
            };
            has_content_length = true;
        } else if (std.ascii.eqlIgnoreCase(name, "Content-Type")) {
            const semicolon = std.mem.indexOfScalar(u8, value, ';') orelse value.len;
            const media_type = std.mem.trim(u8, value[0..semicolon], " \t");
            has_json_content_type = std.ascii.eqlIgnoreCase(media_type, "application/json");
        }
    }

    if (is_get_stats) {
        try sendStatsResponse(&writer.interface, db);
        return;
    }
    if (is_get_history) {
        try sendHistoryResponse(&writer.interface, db);
        return;
    }
    if (is_get_cards) {
        try sendCardsResponse(allocator, &writer.interface, db);
        return;
    }

    if (is_get_camera_stat) {
        const count = parseCameraCount(request) orelse {
            try sendResponse(
                &writer.interface,
                400,
                "{\"error\":\"Invalid state parameter\"}",
            );
            return;
        };

        db.updateCameraCount(count) catch {
            try sendResponse(
                &writer.interface,
                500,
                "{\"error\":\"Failed to update camera count\"}",
            );
            return;
        };

        try sendResponse(
            &writer.interface,
            200,
            "{\"ok\":true}",
        );
        return;
    }

    // Статические файлы панели. Неизвестные /api/* не ищутся в public.
    if (std.mem.startsWith(u8, request, "GET ") and
        !std.mem.startsWith(u8, request, "GET /api/"))
    {
        const after_method = request[4..];
        const space_idx = std.mem.indexOfScalar(u8, after_method, ' ') orelse after_method.len;
        var path = after_method[0..space_idx];
        if (std.mem.indexOfScalar(u8, path, '?')) |q_idx| path = path[0..q_idx];
        if (std.mem.indexOf(u8, path, "..") != null) {
            try sendResponse(&writer.interface, 403, "{\"error\":\"Forbidden\"}");
            return;
        }

        const is_root = std.mem.eql(u8, path, "/");
        const is_registration_page =
            std.mem.eql(u8, path, "/card-registration");
        const is_cards_page = std.mem.eql(u8, path, "/cards");

        const file_path = if (is_root)
            "public/index.html"
        else if (is_registration_page)
            "public/card-registration.html"
        else if (is_cards_page)
            "public/cards.html"
        else
            try std.fmt.allocPrint(allocator, "public{s}", .{path});

        defer if (!is_root and !is_registration_page and !is_cards_page)
            allocator.free(file_path);

        const content = std.Io.Dir.cwd().readFileAlloc(
            io,
            file_path,
            allocator,
            .limited(5 * 1024 * 1024),
        ) catch {
            try sendResponse(&writer.interface, 404, "{\"error\":\"File not found\"}");
            return;
        };
        defer allocator.free(content);

        const content_type = if (std.mem.endsWith(u8, file_path, ".html"))
            "text/html; charset=utf-8"
        else if (std.mem.endsWith(u8, file_path, ".css"))
            "text/css; charset=utf-8"
        else if (std.mem.endsWith(u8, file_path, ".js"))
            "application/javascript; charset=utf-8"
        else
            "application/octet-stream";

        try writer.interface.print(
            "HTTP/1.1 200 OK\r\n" ++
                "Content-Type: {s}\r\n" ++
                "Content-Length: {d}\r\n" ++
                "Connection: close\r\n\r\n",
            .{ content_type, content.len },
        );
        try writer.interface.writeAll(content);
        try writer.interface.flush();
        return;
    }

    if (!is_check_uid and !is_register_card and !is_register_by_token and !is_update_card and !is_delete_card) {
        try sendResponse(
            &writer.interface,
            404,
            "{\"error\":\"Not Found\"}",
        );
        return;
    }
    if (!has_content_length or content_len == 0 or content_len > 4096) {
        try sendResponse(&writer.interface, 400, "{\"error\":\"Invalid Content-Length\"}");
        return;
    }
    if (!has_json_content_type) {
        try sendResponse(&writer.interface, 400, "{\"error\":\"Content-Type must be application/json\"}");
        return;
    }

    var body_buf: [4096]u8 = undefined;
    const body = body_buf[0..content_len];
    reader.interface.readSliceAll(body) catch {
        try sendResponse(&writer.interface, 400, "{\"error\":\"Invalid request body\"}");
        return;
    };

    if (is_update_card) {
        const UpdateCardRequest = struct {
            old_uid: []const u8,
            uid: []const u8,
            isu: []const u8,
            full_name: []const u8,
        };

        const parsed_upd = std.json.parseFromSlice(
            UpdateCardRequest,
            allocator,
            std.mem.trim(u8, body, " \t\r\n"),
            .{},
        ) catch {
            try sendResponse(&writer.interface, 400, "{\"error\":\"Invalid JSON\"}");
            return;
        };
        defer parsed_upd.deinit();

        const req_data = parsed_upd.value;

        var old_uid_buf: [64]u8 = undefined;
        const old_uid = normalizeHexUid(req_data.old_uid, &old_uid_buf) orelse {
            try sendResponse(&writer.interface, 400, "{\"error\":\"Invalid old UID\"}");
            return;
        };

        var new_uid_buf: [64]u8 = undefined;
        const new_uid = normalizeHexUid(req_data.uid, &new_uid_buf) orelse {
            try sendResponse(&writer.interface, 400, "{\"error\":\"Invalid UID\"}");
            return;
        };

        if (!isValidIsu(req_data.isu)) {
            try sendResponse(&writer.interface, 400, "{\"error\":\"ISU must contain 6 digits\"}");
            return;
        }

        const full_name = std.mem.trim(u8, req_data.full_name, " \t\r\n");
        if (full_name.len == 0 or full_name.len > 160) {
            try sendResponse(&writer.interface, 400, "{\"error\":\"Invalid full name\"}");
            return;
        }

        const res = db.updateCard(old_uid, new_uid, req_data.isu, full_name) catch {
            try sendResponse(&writer.interface, 500, "{\"error\":\"Database error\"}");
            return;
        };

        switch (res) {
            .updated => try sendResponse(&writer.interface, 200, "{\"ok\":true}"),
            .not_found => try sendResponse(&writer.interface, 404, "{\"error\":\"Card not found\"}"),
            .conflict => try sendResponse(&writer.interface, 409, "{\"error\":\"UID or ISU already linked to another record\"}"),
        }
        return;
    }

    if (is_delete_card) {
        const DeleteCardRequest = struct {
            uid: []const u8,
        };

        const parsed_del = std.json.parseFromSlice(
            DeleteCardRequest,
            allocator,
            std.mem.trim(u8, body, " \t\r\n"),
            .{},
        ) catch {
            try sendResponse(&writer.interface, 400, "{\"error\":\"Invalid JSON\"}");
            return;
        };
        defer parsed_del.deinit();

        var uid_buf: [64]u8 = undefined;
        const uid = normalizeHexUid(parsed_del.value.uid, &uid_buf) orelse {
            try sendResponse(&writer.interface, 400, "{\"error\":\"Invalid UID\"}");
            return;
        };

        const deleted = db.deleteCard(uid) catch {
            try sendResponse(&writer.interface, 500, "{\"error\":\"Database error\"}");
            return;
        };

        if (!deleted) {
            try sendResponse(&writer.interface, 404, "{\"error\":\"Card not found\"}");
            return;
        }

        try sendResponse(&writer.interface, 200, "{\"ok\":true}");
        return;
    }

    if (is_register_by_token) {
        const RegistrationRequest = struct {
            token: []const u8,
            isu: []const u8,
            full_name: ?[]const u8 = null,
        };

        const parsed_form = std.json.parseFromSlice(
            RegistrationRequest,
            allocator,
            std.mem.trim(u8, body, " \t\r\n"),
            .{},
        ) catch {
            try sendResponse(
                &writer.interface,
                400,
                "{\"error\":\"Invalid JSON\"}",
            );
            return;
        };
        defer parsed_form.deinit();

        const form = parsed_form.value;

        if (form.token.len != 64) {
            try sendResponse(&writer.interface, 400, "{\"error\":\"Invalid token\"}");
            return;
        }

        for (form.token) |c| {
            const is_hex =
                (c >= '0' and c <= '9') or
                (c >= 'a' and c <= 'f') or
                (c >= 'A' and c <= 'F');

            if (!is_hex) {
                try sendResponse(&writer.interface, 400, "{\"error\":\"Invalid token\"}");
                return;
            }
        }

        if (form.isu.len != 6) {
            try sendResponse(&writer.interface, 400, "{\"error\":\"Invalid ISU\"}");
            return;
        }

        for (form.isu) |c| {
            if (c < '0' or c > '9') {
                try sendResponse(&writer.interface, 400, "{\"error\":\"Invalid ISU\"}");
                return;
            }
        }

        const raw_full_name = form.full_name orelse {
            try sendResponse(&writer.interface, 400, "{\"error\":\"Full name is required\"}");
            return;
        };

        const full_name = std.mem.trim(u8, raw_full_name, " \t\r\n");

        if (full_name.len == 0 or full_name.len > 160) {
            try sendResponse(&writer.interface, 400, "{\"error\":\"Invalid full name\"}");
            return;
        }

        var hash_bytes: [32]u8 = undefined;

        std.crypto.hash.sha2.Sha256.hash(
            form.token,
            &hash_bytes,
            .{},
        );

        const token_hash = std.fmt.bytesToHex(hash_bytes, .lower);

        const result = db.registerCardByToken(
            &token_hash,
            form.isu,
            full_name,
        ) catch {
            try sendResponse(&writer.interface, 500, "{\"error\":\"Database error\"}");
            return;
        };

        switch (result) {
            .registered => try sendResponse(
                &writer.interface,
                201,
                "{\"status\":\"registered\"}",
            ),
            .idempotent => try sendResponse(
                &writer.interface,
                200,
                "{\"status\":\"already_registered\"}",
            ),
            .invalid_token => try sendResponse(
                &writer.interface,
                403,
                "{\"error\":\"Invalid or expired token\"}",
            ),
            .conflict => try sendResponse(
                &writer.interface,
                409,
                "{\"error\":\"Card registration conflict\"}",
            ),
        }

        return;
    }

    const parsed = std.json.parseFromSlice(
        RFID.RFIDCardRequest,
        allocator,
        std.mem.trim(u8, body, " \t\r\n"),
        .{ .allocate = .alloc_always },
    ) catch {
        try sendResponse(&writer.interface, 400, "{\"error\":\"Invalid JSON format\"}");
        return;
    };
    defer parsed.deinit();

    const card = parsed.value;
    if ((card.size != 4 and card.size != 7 and card.size != 10) or card.bytes.len != card.size) {
        try sendResponse(&writer.interface, 400, "{\"error\":\"Invalid RFID UID size\"}");
        return;
    }

    var hex_buf: [20]u8 = undefined;
    var hex_len: usize = 0;
    const hex_digits = "0123456789ABCDEF";
    for (card.bytes) |byte| {
        hex_buf[hex_len] = hex_digits[@intCast(byte >> 4)];
        hex_buf[hex_len + 1] = hex_digits[@intCast(byte & 0x0F)];
        hex_len += 2;
    }
    const uid_hex = hex_buf[0..hex_len];

    if (is_register_card) {
        const isu = card.isu orelse {
            try sendResponse(&writer.interface, 400, "{\"error\":\"ISU is required\"}");
            return;
        };
        if (isu.len != 6) {
            try sendResponse(
                &writer.interface,
                400,
                "{\"error\":\"ISU must contain 6 digits\"}",
            );
            return;
        }

        for (isu) |c| {
            if (c < '0' or c > '9') {
                try sendResponse(
                    &writer.interface,
                    400,
                    "{\"error\":\"ISU must contain 6 digits\"}",
                );
                return;
            }
        }

        const registration = db.registerCard(uid_hex, isu) catch {
            std.debug.print("Database registration error\n", .{});
            try sendResponse(&writer.interface, 500, "{\"error\":\"Registration failed\"}");
            return;
        };

        switch (registration) {
            .registered => try sendResponse(&writer.interface, 201, "{\"ok\":true}"),
            .idempotent => try sendResponse(&writer.interface, 200, "{\"ok\":true}"),
            .student_not_found => try sendResponse(&writer.interface, 404, "{\"error\":\"Student not found\"}"),
            .conflict => try sendResponse(&writer.interface, 409, "{\"error\":\"Card or student already linked\"}"),
        }
        return;
    }

    const check_result = db.checkAndProcessCard(uid_hex) catch {
        std.debug.print("Database card check error\n", .{});
        try sendResponse(&writer.interface, 500, "{\"error\":\"Database processing failed\"}");
        return;
    };

    // Формируем JSON-ответ
    // Если карта зарегистрирована
    if (check_result) |res| {
        var resp_buf: [256]u8 = undefined;

        const resp_json = try std.fmt.bufPrint(
            &resp_buf,
            "{{\"allowed\":{s},\"status\":\"{s}\",\"message\":\"{s}\"}}",
            .{
                if (res.allowed) "true" else "false",
                res.status,
                res.message,
            },
        );

        const http_status: u16 = if (res.allowed) 200 else 409;

        try sendResponse(
            &writer.interface,
            http_status,
            resp_json,
        );

        return;
    }

    // Карта неизвестна — создаём ссылку регистрации

    const token = db_mod.generateRegistrationToken(io) catch |err| {
        std.debug.print("Token generation error: {}\n", .{err});

        try sendResponse(
            &writer.interface,
            500,
            "{\"error\":\"Token generation failed\"}",
        );

        return;
    };

    // Хешируем токен
    var hash_bytes: [32]u8 = undefined;

    std.crypto.hash.sha2.Sha256.hash(
        &token,
        &hash_bytes,
        .{},
    );

    // Переводим хеш в HEX
    const token_hash = std.fmt.bytesToHex(
        hash_bytes,
        .lower,
    );

    // Сохраняем токен и UID в БД
    db.saveRegistrationToken(
        &token_hash,
        uid_hex,
    ) catch |err| {
        std.debug.print("Token save error: {}\n", .{err});

        try sendResponse(
            &writer.interface,
            500,
            "{\"error\":\"Failed to create registration\"}",
        );

        return;
    };

    // URL нужно заменить на адрес своего сервера
    const registration_base_url =
        "http://91.92.43.183/card-registration?token=";

    var resp_buf: [512]u8 = undefined;

    const resp_json = try std.fmt.bufPrint(
        &resp_buf,
        "{{\"allowed\":false,\"status\":\"registration_required\",\"registration_url\":\"{s}{s}\"}}",
        .{
            registration_base_url,
            token,
        },
    );

    try sendResponse(
        &writer.interface,
        404,
        resp_json,
    );
}

/// Формирует и отправляет стандартный HTTP-ответ.
///
/// Используется для отправки JSON-ответов клиенту.
/// Формирует статусную строку, HTTP-заголовки и тело ответа.
///
/// Parameters:
///     writer: Интерфейс записи в TCP-соединение.
///     status: HTTP-код ответа.
///     body: Тело ответа в формате JSON.
///
/// Returns:
///     void — ответ записан и отправлен клиенту.
///
/// Errors:
///     Возвращает ошибку при невозможности записи или отправки данных.
fn sendResponse(
    writer: *std.Io.Writer,
    status: u16,
    body: []const u8,
) !void {
    const status_text = switch (status) {
        200 => "OK",
        201 => "Created",
        400 => "Bad Request",
        404 => "Not Found",
        409 => "Conflict",
        411 => "Length Required",
        500 => "Internal Server Error",
        403 => "Forbidden",
        else => "Internal Server Error",
    };

    try writer.print(
        "HTTP/1.1 {d} {s}\r\n" ++
            "Content-Type: application/json; charset=utf-8\r\n" ++
            "Content-Length: {d}\r\n" ++
            "Connection: close\r\n" ++
            "\r\n" ++
            "{s}",
        .{
            status,
            status_text,
            body.len,
            body,
        },
    );

    try writer.flush();
}

/// Получает и отправляет статистику системы.
///
/// Запрашивает статистические данные у Database,
/// преобразует результат в JSON и отправляет клиенту.
///
/// Возвращаемые данные:
/// - total_cards — общее количество карт.
/// - taken_cards — количество занятых карт.
/// - available_cards — количество свободных карт.
/// - total_events — общее количество событий.
/// - total_takes — количество операций получения.
/// - total_returns — количество операций возврата.
/// - events_today — количество событий за текущий день.
/// - avg_duration_ms — средняя продолжительность операции.
///
/// Parameters:
///     writer: Интерфейс записи HTTP-ответа.
///     db: Указатель на подключение к PostgreSQL.
///
/// Errors:
///     Ошибка получения статистики приводит к HTTP 500.
///     Также возвращаются ошибки записи HTTP-ответа.
fn sendStatsResponse(
    writer: *std.Io.Writer,
    db: *Database,
) !void {
    const stats = db.getStats() catch {
        try sendResponse(
            writer,
            500,
            "{\"error\":\"Failed to get statistics\"}",
        );
        return;
    };

    var buffer: [512]u8 = undefined;

    const json = try std.fmt.bufPrint(
        &buffer,
        "{{\"total_cards\":{d}," ++
            "\"taken_cards\":{d}," ++
            "\"available_cards\":{d}," ++
            "\"total_events\":{d}," ++
            "\"total_takes\":{d}," ++
            "\"total_returns\":{d}," ++
            "\"events_today\":{d}," ++
            "\"avg_duration_ms\":{d}}}",
        .{
            stats.total_cards,
            stats.taken_cards,
            stats.available_cards,
            stats.total_events,
            stats.total_takes,
            stats.total_returns,
            stats.events_today,
            stats.avg_duration_ms,
        },
    );

    try sendResponse(writer, 200, json);
}

/// Получает и отправляет историю операций с RFID-картами.
///
/// Запрашивает историю операций через Database.getHistory(),
/// преобразует записи в JSON-массив и отправляет клиенту.
///
/// Каждый элемент истории содержит:
/// - id — идентификатор события.
/// - uid — UID RFID-карты.
/// - event_type — тип события.
/// - timestamp — время события в миллисекундах Unix.
///
/// Parameters:
///     writer: Интерфейс записи HTTP-ответа.
///     db: Указатель на подключение к PostgreSQL.
///
/// Errors:
///     Ошибка получения истории приводит к HTTP 500.
///     Возвращает ошибку при невозможности форматирования
///     или отправки ответа.
///
/// Memory:
///     JSON формируется во временном буфере фиксированного размера
///     12288 байт.
fn sendHistoryResponse(
    writer: *std.Io.Writer,
    db: *Database,
) !void {
    const history = db.getHistory() catch {
        try sendResponse(
            writer,
            500,
            "{\"error\":\"Failed to get history\"}",
        );
        return;
    };

    var buffer: [12288]u8 = undefined;
    var offset: usize = 0;

    const prefix = "{\"items\":[";

    @memcpy(buffer[0..prefix.len], prefix);
    offset += prefix.len;

    for (history.entries[0..history.len], 0..) |entry, index| {
        const item = try std.fmt.bufPrint(
            buffer[offset..],
            "{s}{{\"id\":{d},\"uid\":\"{s}\",\"event_type\":\"{s}\",\"timestamp\":{d}}}",
            .{
                if (index == 0) "" else ",",
                entry.id,
                entry.uid[0..entry.uid_len],
                entry.event_type[0..entry.event_type_len],
                @divTrunc(entry.timestamp_us, 1000),
            },
        );

        offset += item.len;
    }

    const suffix = "]}";

    @memcpy(
        buffer[offset .. offset + suffix.len],
        suffix,
    );

    offset += suffix.len;

    try sendResponse(
        writer,
        200,
        buffer[0..offset],
    );
}

/// Формирует и отправляет HTTP-ответ с пользовательским Content-Type.
///
/// В отличие от sendResponse, позволяет указать тип содержимого
/// ответа, например text/html или application/javascript.
///
/// Parameters:
///     writer: Интерфейс записи HTTP-ответа.
///     status: HTTP-код ответа.
///     content_type: MIME-тип отправляемого содержимого.
///     body: Тело HTTP-ответа.
///
/// Returns:
///     void — ответ записан и отправлен.
///
/// Errors:
///     Возвращает ошибку при невозможности записи или отправки данных.
fn sendCustomResponse(
    writer: *std.Io.Writer,
    status: u16,
    content_type: []const u8,
    body: []const u8,
) !void {
    const status_text = switch (status) {
        200 => "OK",
        404 => "Not Found",
        else => "Internal Server Error",
    };

    try writer.print(
        "HTTP/1.1 {d} {s}\r\n" ++
            "Content-Type: {s}\r\n" ++
            "Content-Length: {d}\r\n" ++
            "Connection: close\r\n" ++
            "\r\n" ++
            "{s}",
        .{
            status,
            status_text,
            content_type,
            body.len,
            body,
        },
    );

    try writer.flush();
}

fn parseCameraCount(request: []const u8) ?u32 {
    const target_start = std.mem.indexOf(
        u8,
        request,
        "GET ",
    ) orelse return null;

    const target = request[target_start + 4 ..];

    const target_end = std.mem.indexOfScalar(
        u8,
        target,
        ' ',
    ) orelse return null;

    const url = target[0..target_end];

    const query_start = std.mem.indexOfScalar(
        u8,
        url,
        '?',
    ) orelse return null;

    const query = url[query_start + 1 ..];

    var params = std.mem.splitScalar(u8, query, '&');

    while (params.next()) |param| {
        var pair = std.mem.splitScalar(u8, param, '=');

        const key = pair.next() orelse continue;
        const value = pair.next() orelse continue;

        if (!std.mem.eql(u8, key, "state")) {
            continue;
        }

        return std.fmt.parseInt(u32, value, 10) catch return null;
    }

    return null;
}

fn handleCameraStat(
    writer: *std.Io.Writer,
    db: *Database,
    request: []const u8,
) !void {
    const count = parseCameraCount(request) orelse {
        try sendResponse(
            writer,
            400,
            "{\"error\":\"Invalid state parameter\"}",
        );
        return;
    };

    // Здесь сохраняем количество плат,
    // полученное от камеры.
    db.updateCameraCount(count) catch {
        try sendResponse(
            writer,
            500,
            "{\"error\":\"Failed to update camera count\"}",
        );
        return;
    };

    try sendResponse(
        writer,
        200,
        "{\"ok\":true}",
    );
}

fn isValidIsu(isu: []const u8) bool {
    if (isu.len != 6) return false;
    for (isu) |c| {
        if (c < '0' or c > '9') return false;
    }
    return true;
}

fn normalizeHexUid(input: []const u8, out: *[64]u8) ?[]const u8 {
    const trimmed = std.mem.trim(u8, input, " \t\r\n");
    if (trimmed.len != 8 and trimmed.len != 14 and trimmed.len != 20) return null;
    for (trimmed, 0..) |c, i| {
        const is_hex = (c >= '0' and c <= '9') or
            (c >= 'a' and c <= 'f') or
            (c >= 'A' and c <= 'F');
        if (!is_hex) return null;
        out[i] = std.ascii.toUpper(c);
    }
    return out[0..trimmed.len];
}

fn appendJsonEscaped(buf: []u8, offset: *usize, text: []const u8) !void {
    for (text) |c| {
        const esc: []const u8 = switch (c) {
            '"' => "\\\"",
            '\\' => "\\\\",
            '\n' => "\\n",
            '\r' => "\\r",
            '\t' => "\\t",
            else => {
                if (c < 0x20) continue;
                if (offset.* >= buf.len) return error.NoSpaceLeft;
                buf[offset.*] = c;
                offset.* += 1;
                continue;
            },
        };
        if (offset.* + esc.len > buf.len) return error.NoSpaceLeft;
        @memcpy(buf[offset.* .. offset.* + esc.len], esc);
        offset.* += esc.len;
    }
}

fn sendCardsResponse(
    allocator: std.mem.Allocator,
    writer: *std.Io.Writer,
    db: *Database,
) !void {
    const cards = db.getCards(allocator) catch {
        try sendResponse(writer, 500, "{\"error\":\"Failed to get cards\"}");
        return;
    };
    defer allocator.destroy(cards);

    const buffer = try allocator.alloc(u8, 65536);
    defer allocator.free(buffer);

    var offset: usize = 0;
    const prefix = "{\"items\":[";
    @memcpy(buffer[0..prefix.len], prefix);
    offset += prefix.len;

    for (cards.entries[0..cards.len], 0..) |entry, index| {
        const head = try std.fmt.bufPrint(
            buffer[offset..],
            "{s}{{\"uid\":\"{s}\",\"isu\":\"{s}\",\"full_name\":\"",
            .{
                if (index == 0) "" else ",",
                entry.uid[0..entry.uid_len],
                entry.isu[0..entry.isu_len],
            },
        );
        offset += head.len;

        try appendJsonEscaped(buffer, &offset, entry.full_name[0..entry.full_name_len]);

        const tail = try std.fmt.bufPrint(
            buffer[offset..],
            "\",\"issued\":{s},\"issued_at\":{d}}}",
            .{
                if (entry.issued) "true" else "false",
                entry.issued_at_ms,
            },
        );
        offset += tail.len;
    }

    const suffix = "]}";
    @memcpy(buffer[offset .. offset + suffix.len], suffix);
    offset += suffix.len;

    try sendResponse(writer, 200, buffer[0..offset]);
}

fn parseCameraCount(request: []const u8) ?u32 {
    const target_start = std.mem.indexOf(
        u8,
        request,
        "GET ",
    ) orelse return null;

    const target = request[target_start + 4 ..];

    const target_end = std.mem.indexOfScalar(
        u8,
        target,
        ' ',
    ) orelse return null;

    const url = target[0..target_end];

    const query_start = std.mem.indexOfScalar(
        u8,
        url,
        '?',
    ) orelse return null;

    const query = url[query_start + 1 ..];

    var params = std.mem.splitScalar(u8, query, '&');

    while (params.next()) |param| {
        var pair = std.mem.splitScalar(u8, param, '=');

        const key = pair.next() orelse continue;
        const value = pair.next() orelse continue;

        if (!std.mem.eql(u8, key, "state")) {
            continue;
        }

        return std.fmt.parseInt(u32, value, 10) catch return null;
    }

    return null;
}

fn handleCameraStat(
    writer: *std.Io.Writer,
    db: *Database,
    request: []const u8,
) !void {
    const count = parseCameraCount(request) orelse {
        try sendResponse(
            writer,
            400,
            "{\"error\":\"Invalid state parameter\"}",
        );
        return;
    };

    // Здесь сохраняем количество плат,
    // полученное от камеры.
    db.updateCameraCount(count) catch {
        try sendResponse(
            writer,
            500,
            "{\"error\":\"Failed to update camera count\"}",
        );
        return;
    };

    try sendResponse(
        writer,
        200,
        "{\"ok\":true}",
    );
}

fn isValidIsu(isu: []const u8) bool {
    if (isu.len != 6) return false;
    for (isu) |c| {
        if (c < '0' or c > '9') return false;
    }
    return true;
}

fn normalizeHexUid(input: []const u8, out: *[64]u8) ?[]const u8 {
    const trimmed = std.mem.trim(u8, input, " \t\r\n");
    if (trimmed.len != 8 and trimmed.len != 14 and trimmed.len != 20) return null;
    for (trimmed, 0..) |c, i| {
        const is_hex = (c >= '0' and c <= '9') or
            (c >= 'a' and c <= 'f') or
            (c >= 'A' and c <= 'F');
        if (!is_hex) return null;
        out[i] = std.ascii.toUpper(c);
    }
    return out[0..trimmed.len];
}

fn appendJsonEscaped(buf: []u8, offset: *usize, text: []const u8) !void {
    for (text) |c| {
        const esc: []const u8 = switch (c) {
            '"' => "\\\"",
            '\\' => "\\\\",
            '\n' => "\\n",
            '\r' => "\\r",
            '\t' => "\\t",
            else => {
                if (c < 0x20) continue;
                if (offset.* >= buf.len) return error.NoSpaceLeft;
                buf[offset.*] = c;
                offset.* += 1;
                continue;
            },
        };
        if (offset.* + esc.len > buf.len) return error.NoSpaceLeft;
        @memcpy(buf[offset.* .. offset.* + esc.len], esc);
        offset.* += esc.len;
    }
}

fn sendCardsResponse(
    allocator: std.mem.Allocator,
    writer: *std.Io.Writer,
    db: *Database,
) !void {
    const cards = db.getCards(allocator) catch {
        try sendResponse(writer, 500, "{\"error\":\"Failed to get cards\"}");
        return;
    };
    defer allocator.destroy(cards);

    const buffer = try allocator.alloc(u8, 65536);
    defer allocator.free(buffer);

    var offset: usize = 0;
    const prefix = "{\"items\":[";
    @memcpy(buffer[0..prefix.len], prefix);
    offset += prefix.len;

    for (cards.entries[0..cards.len], 0..) |entry, index| {
        const head = try std.fmt.bufPrint(
            buffer[offset..],
            "{s}{{\"uid\":\"{s}\",\"isu\":\"{s}\",\"full_name\":\"",
            .{
                if (index == 0) "" else ",",
                entry.uid[0..entry.uid_len],
                entry.isu[0..entry.isu_len],
            },
        );
        offset += head.len;

        try appendJsonEscaped(buffer, &offset, entry.full_name[0..entry.full_name_len]);

        const tail = try std.fmt.bufPrint(
            buffer[offset..],
            "\",\"issued\":{s},\"issued_at\":{d}}}",
            .{
                if (entry.issued) "true" else "false",
                entry.issued_at_ms,
            },
        );
        offset += tail.len;
    }

    const suffix = "]}";
    @memcpy(buffer[offset .. offset + suffix.len], suffix);
    offset += suffix.len;

    try sendResponse(writer, 200, buffer[0..offset]);
}

fn parseCameraCount(request: []const u8) ?u32 {
    const target_start = std.mem.indexOf(
        u8,
        request,
        "GET ",
    ) orelse return null;

    const target = request[target_start + 4 ..];

    const target_end = std.mem.indexOfScalar(
        u8,
        target,
        ' ',
    ) orelse return null;

    const url = target[0..target_end];

    const query_start = std.mem.indexOfScalar(
        u8,
        url,
        '?',
    ) orelse return null;

    const query = url[query_start + 1 ..];

    var params = std.mem.splitScalar(u8, query, '&');

    while (params.next()) |param| {
        var pair = std.mem.splitScalar(u8, param, '=');

        const key = pair.next() orelse continue;
        const value = pair.next() orelse continue;

        if (!std.mem.eql(u8, key, "state")) {
            continue;
        }

        return std.fmt.parseInt(u32, value, 10) catch return null;
    }

    return null;
}

fn handleCameraStat(
    writer: *std.Io.Writer,
    db: *Database,
    request: []const u8,
) !void {
    const count = parseCameraCount(request) orelse {
        try sendResponse(
            writer,
            400,
            "{\"error\":\"Invalid state parameter\"}",
        );
        return;
    };

    // Здесь сохраняем количество плат,
    // полученное от камеры.
    db.updateCameraCount(count) catch {
        try sendResponse(
            writer,
            500,
            "{\"error\":\"Failed to update camera count\"}",
        );
        return;
    };

    try sendResponse(
        writer,
        200,
        "{\"ok\":true}",
    );
}