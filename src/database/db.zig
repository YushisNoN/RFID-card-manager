//! # Database
//!
//! Данный модуль отвечает за взаимодействие приложения RFID Card Manager
//! с реляционной базой данных PostgreSQL.
//!
//! Реализует:
//! - Инициализацию пула подключений к PostgreSQL.
//! - Автоматическое создание необходимых таблиц и индексов.
//! - Регистрацию RFID-карт и изменение их состояния.
//! - Сохранение истории операций с картами.
//! - Получение общей статистики системы.
//! - Получение последних событий из истории.
//!
//! ## Структура базы данных
//!
//! Модуль использует три таблицы:
//!
//! - students — список ИСУ, которым разрешена регистрация карт.
//! - card_issuances — связь UID с ИСУ и текущее состояние платы.
//! - rfid_events — история выдачи и возврата карт.
//!
//! ## Зависимости
//!
//! - std — стандартная библиотека Zig.
//! - pg — библиотека для взаимодействия с PostgreSQL.
//!
//! ## Управление ресурсами
//!
//! Для выполнения запросов используется пул подключений pg.Pool.
//! Пул создаётся при инициализации Database и освобождается
//! при вызове Database.deinit().
const std = @import("std");
const pg = @import("pg");

/// Основная структура для взаимодействия с PostgreSQL.
///
/// Содержит пул подключений к базе данных и предоставляет
/// методы для выполнения запросов, связанных с RFID-картами.
///
/// Поля:
///     pool: Указатель на пул подключений PostgreSQL.
///
/// Memory:
///     Владеет пулом подключений, созданным в Database.init().
///     Освобождение пула выполняется через Database.deinit().
pub const Database = struct {
    pool: *pg.Pool,

    pub fn init(
        io: std.Io,
        allocator: std.mem.Allocator,
        connection_string: []const u8,
    ) !Database {
        const uri = try std.Uri.parse(connection_string);

        const pool = try pg.Pool.initUri(
            io,
            allocator,
            uri,
            .{
                .size = 5,
            },
        );

        errdefer pool.deinit();

        var db = Database{
            .pool = pool,
        };

        try db.ensureTableExists();

        return db;
    }

    /// Освобождает ресурсы подключения к PostgreSQL.
    ///
    /// Закрывает пул подключений и освобождает связанные с ним ресурсы.
    ///
    /// Parameters:
    ///     self: Указатель на экземпляр Database.
    ///
    /// Returns:
    ///     void.
    ///
    /// Important:
    ///     После вызова данного метода экземпляр Database
    ///     больше не должен использоваться.
    pub fn deinit(self: *Database) void {
        self.pool.deinit();
    }

    /// Проверяет наличие необходимых таблиц и индексов.
    ///
    /// Выполняет SQL-команды CREATE TABLE IF NOT EXISTS
    /// и CREATE INDEX IF NOT EXISTS.
    ///
    /// Создаваемые таблицы:
    ///
    /// students:
    ///     isu — уникальный шестизначный ИСУ студента.
    ///
    /// card_issuances:
    ///     uid — уникальный идентификатор RFID-карты.
    ///     isu — ИСУ владельца карты.
    ///     issued — текущее состояние платы.
    ///     issued_at — время последней выдачи.
    ///
    /// rfid_events:
    ///     id — уникальный идентификатор события.
    ///     uid — UID RFID-карты.
    ///     event_type — тип события.
    ///     created_at — время регистрации события.
    ///
    /// Создаваемые индексы:
    ///     idx_rfid_events_created — индекс по времени события.
    ///     idx_rfid_events_uid — индекс по UID карты.
    ///
    /// Parameters:
    ///     self: Указатель на экземпляр Database.
    ///
    /// Errors:
    ///     Возвращает ошибку при невозможности выполнить
    ///     одну из SQL-команд.
    ///
    /// Important:
    ///     Метод вызывается автоматически при инициализации Database.
    fn ensureTableExists(self: *Database) !void {
        const create_students =
            \\CREATE TABLE IF NOT EXISTS students (
            \\    isu VARCHAR(6) PRIMARY KEY CHECK (isu ~ '^[0-9]{6}$'),
            \\    full_name VARCHAR(160),
            \\    created_at TIMESTAMPTZ NOT NULL DEFAULT NOW()
            \\);
        ;

        const add_student_full_name =
            \\ALTER TABLE students
            \\ADD COLUMN IF NOT EXISTS full_name VARCHAR(160);
        ;

        const create_cards =
            \\CREATE TABLE IF NOT EXISTS card_issuances (
            \\    uid VARCHAR(64) PRIMARY KEY,
            \\    isu VARCHAR(6),
            \\    issued BOOLEAN NOT NULL DEFAULT FALSE,
            \\    issued_at TIMESTAMPTZ
            \\);
        ;

        const create_camera_state =
            \\CREATE TABLE IF NOT EXISTS camera_state (
            \\    id SMALLINT PRIMARY KEY CHECK (id = 1),
            \\    observed_count INTEGER NOT NULL CHECK (observed_count >= 0),
            \\    updated_at TIMESTAMPTZ NOT NULL DEFAULT NOW()
            \\);
        ;

        

        // Миграция существующей БД: старые карты могли быть созданы без ИСУ.
        const add_isu_column =
            \\ALTER TABLE card_issuances
            \\ADD COLUMN IF NOT EXISTS isu VARCHAR(6);
        ;

        const create_isu_index =
            \\CREATE UNIQUE INDEX IF NOT EXISTS idx_card_issuances_isu
            \\ON card_issuances(isu)
            \\WHERE isu IS NOT NULL;
        ;

        const add_student_fk =
            \\DO $$
            \\BEGIN
            \\    IF NOT EXISTS (
            \\        SELECT 1 FROM pg_constraint
            \\        WHERE conname = 'fk_card_issuances_student'
            \\    ) THEN
            \\        ALTER TABLE card_issuances
            \\        ADD CONSTRAINT fk_card_issuances_student
            \\        FOREIGN KEY (isu) REFERENCES students(isu);
            \\    END IF;
            \\END $$;
        ;

        const create_events =
            \\CREATE TABLE IF NOT EXISTS rfid_events (
            \\    id BIGSERIAL PRIMARY KEY,
            \\    uid VARCHAR(64) NOT NULL,
            \\    event_type VARCHAR(32) NOT NULL,
            \\    created_at TIMESTAMPTZ NOT NULL DEFAULT NOW()
            \\);
        ;

        const registration_tokens_query =
            \\CREATE TABLE IF NOT EXISTS registration_tokens (
            \\    token_hash VARCHAR(64) PRIMARY KEY,
            \\    uid VARCHAR(64) NOT NULL,
            \\    expires_at TIMESTAMPTZ NOT NULL,
            \\    used BOOLEAN NOT NULL DEFAULT FALSE
            \\);
        ;

        const create_index_created =
            \\CREATE INDEX IF NOT EXISTS idx_rfid_events_created
            \\ON rfid_events(created_at);
        ;

        const create_index_uid =
            \\CREATE INDEX IF NOT EXISTS idx_rfid_events_uid
            \\ON rfid_events(uid);
        ;

        _ = try self.pool.exec(create_students, .{});
        _ = try self.pool.exec(add_student_full_name, .{});
        _ = try self.pool.exec(create_cards, .{});
        _ = try self.pool.exec(add_isu_column, .{});
        _ = try self.pool.exec(create_isu_index, .{});
        _ = try self.pool.exec(create_camera_state, .{});

        _ = try self.pool.exec(add_student_fk, .{});
        _ = try self.pool.exec(registration_tokens_query, .{});
        _ = try self.pool.exec(create_events, .{});
        _ = try self.pool.exec(create_index_created, .{});
        _ = try self.pool.exec(create_index_uid, .{});
    }

    /// Проверяет RFID-карту и изменяет её состояние.
    ///
    /// Выполняет атомарную операцию переключения состояния карты
    /// с одновременной регистрацией соответствующего события
    /// в таблице rfid_events.
    ///
    /// Алгоритм работы:
    /// 1. Ищется UID, уже связанный с существующим ИСУ.
    /// 2. Неизвестный или ещё не привязанный UID не изменяет БД.
    /// 3. Для известной карты состояние issued переключается.
    /// 4. При выдаче устанавливается issued_at = NOW().
    /// 5. При возврате issued_at сбрасывается в NULL.
    /// 6. В rfid_events добавляется соответствующее событие.
    ///
    /// Типы событий:
    ///     board_taken — карта выдана.
    ///     board_returned — карта возвращена.
    ///
    /// Parameters:
    ///     self: Указатель на экземпляр Database.
    ///     uid_hex: UID RFID-карты в шестнадцатеричном формате.
    ///
    /// Returns:
    ///     null для неизвестной карты или CardResult, содержащий:
    ///     - allowed — признак успешной обработки.
    ///     - status — issued или returned.
    ///     - message — внутреннее сообщение результата.
    ///
    /// Errors:
    ///     Ошибки выполнения SQL-запроса.
    ///     error.EmptyQueryResult — запрос не вернул результат.
    ///
    /// Important:
    ///     Изменение состояния карты и добавление события
    ///     выполняются в рамках одного SQL-оператора.
    pub fn checkAndProcessCard(
        self: *Database,
        uid_hex: []const u8,
    ) !?CardResult {
        // Обрабатываем только уже зарегистрированные карты.
        // Неизвестный UID не создаёт запись и не меняет состояние.
        const query =
            \\WITH changed AS (
            \\    UPDATE card_issuances
            \\    SET
            \\        issued = NOT issued,
            \\        issued_at = CASE WHEN issued = FALSE THEN NOW() ELSE NULL END
            \\    WHERE uid = $1 AND isu IS NOT NULL
            \\    RETURNING uid, issued
            \\),
            \\logged_event AS (
            \\    INSERT INTO rfid_events (uid, event_type)
            \\    SELECT uid,
            \\        CASE WHEN issued THEN 'board_taken' ELSE 'board_returned' END
            \\    FROM changed
            \\    RETURNING event_type
            \\)
            \\SELECT event_type FROM logged_event
        ;

        var result = try self.pool.query(query, .{uid_hex});
        defer result.deinit();

        const row = (try result.next()) orelse {
            return null;
        };
        const event_type = try row.get([]const u8, 0);
        const taken = std.mem.eql(u8, event_type, "board_taken");
        try result.drain();

        return .{
            .allowed = true,
            .status = if (taken) "issued" else "returned",
            .message = if (taken) "Плата успешно взята" else "Плата успешно сдана",
        };
    }

    pub const TokenRegistrationResult = enum {
        registered,
        idempotent,
        invalid_token,
        conflict,
    };

    /// Привязывает UID к существующему студенту.
    /// Повторная отправка той же пары UID/ИСУ идемпотентна.
    pub fn registerCard(
        self: *Database,
        uid_hex: []const u8,
        isu: []const u8,
    ) !RegistrationResult {
        const query =
            \\WITH student_exists AS MATERIALIZED (
            \\    SELECT isu FROM students WHERE isu = $2
            \\),
            \\existing_uid AS MATERIALIZED (
            \\    SELECT uid, isu FROM card_issuances WHERE uid = $1
            \\),
            \\existing_student AS MATERIALIZED (
            \\    SELECT uid FROM card_issuances WHERE isu = $2
            \\),
            \\updated AS (
            \\    UPDATE card_issuances
            \\    SET isu = $2, issued = FALSE, issued_at = NULL
            \\    WHERE uid = $1
            \\      AND isu IS NULL
            \\      AND EXISTS (SELECT 1 FROM student_exists)
            \\      AND NOT EXISTS (SELECT 1 FROM existing_student)
            \\    RETURNING uid
            \\),
            \\inserted AS (
            \\    INSERT INTO card_issuances (uid, isu, issued, issued_at)
            \\    SELECT $1, $2, FALSE, NULL
            \\    WHERE EXISTS (SELECT 1 FROM student_exists)
            \\      AND NOT EXISTS (SELECT 1 FROM existing_uid)
            \\      AND NOT EXISTS (SELECT 1 FROM existing_student)
            \\    ON CONFLICT DO NOTHING
            \\    RETURNING uid
            \\)
            \\SELECT CASE
            \\    WHEN NOT EXISTS (SELECT 1 FROM student_exists) THEN 'student_not_found'
            \\    WHEN EXISTS (SELECT 1 FROM updated) OR EXISTS (SELECT 1 FROM inserted)
            \\        THEN 'registered'
            \\    WHEN EXISTS (
            \\        SELECT 1 FROM card_issuances WHERE uid = $1 AND isu = $2
            \\    ) THEN 'idempotent'
            \\    ELSE 'conflict'
            \\END;
        ;

        var result = try self.pool.query(query, .{ uid_hex, isu });
        defer result.deinit();

        const row = (try result.next()) orelse return error.EmptyRegistrationResult;
        const status = try row.get([]const u8, 0);
        const registration_status: RegistrationResult = if (std.mem.eql(u8, status, "registered"))
            .registered
        else if (std.mem.eql(u8, status, "idempotent"))
            .idempotent
        else if (std.mem.eql(u8, status, "student_not_found"))
            .student_not_found
        else
            .conflict;

        try result.drain();
        return registration_status;
    }

    /// Получает общую статистику работы системы.
    ///
    /// Выполняет SQL-запрос для получения агрегированных
    /// показателей по зарегистрированным картам и событиям.
    ///
    /// Возвращаемые показатели:
    ///     total_cards — общее количество зарегистрированных карт.
    ///     taken_cards — количество выданных карт.
    ///     available_cards — количество возвращённых карт.
    ///     total_events — общее количество событий.
    ///     total_takes — количество выдач карт.
    ///     total_returns — количество возвратов карт.
    ///     events_today — количество событий за текущий день.
    ///     avg_duration_ms — средняя продолжительность использования карты.
    ///
    /// Средняя продолжительность рассчитывается по времени
    /// между событием board_taken и следующим board_returned
    /// для той же карты.
    ///
    /// Parameters:
    ///     self: Указатель на экземпляр Database.
    ///
    /// Returns:
    ///     DatabaseStats со статистическими показателями.
    ///
    /// Errors:
    ///     Ошибка выполнения SQL-запроса.
    ///     error.EmptyStatsResult — запрос не вернул строку статистики.
    pub fn getStats(self: *Database) !DatabaseStats {
        const query =
            \\SELECT
            \\    (SELECT COUNT(*) FROM card_issuances WHERE isu IS NOT NULL),
            \\    (SELECT COUNT(*) FROM card_issuances WHERE isu IS NOT NULL AND issued = TRUE),
            \\    (SELECT COUNT(*) FROM card_issuances WHERE isu IS NOT NULL AND issued = FALSE),
            \\    (SELECT COUNT(*) FROM rfid_events),
            \\    (SELECT COUNT(*) FROM rfid_events
            \\        WHERE event_type = 'board_taken'),
            \\    (SELECT COUNT(*) FROM rfid_events
            \\        WHERE event_type = 'board_returned'),
            \\    (SELECT COUNT(*) FROM rfid_events
            \\        WHERE created_at >= date_trunc('day', NOW())),
            \\    COALESCE((
            \\        SELECT AVG(
            \\            EXTRACT(EPOCH FROM (next_time - created_at)) * 1000
            \\        )::bigint
            \\        FROM (
            \\            SELECT
            \\                event_type,
            \\                created_at,
            \\                LEAD(event_type) OVER (
            \\                    PARTITION BY uid ORDER BY created_at, id
            \\                ) AS next_event,
            \\                LEAD(created_at) OVER (
            \\                    PARTITION BY uid ORDER BY created_at, id
            \\                ) AS next_time
            \\            FROM rfid_events
            \\        ) AS events
            \\        WHERE event_type = 'board_taken'
            \\          AND next_event = 'board_returned'
            \\    ), 0);
        ;
        var result = try self.pool.query(query, .{});
        defer result.deinit();

        const row = (try result.next()) orelse {
            return error.EmptyStatsResult;
        };

        const stats = DatabaseStats{
            .total_cards = try row.get(i64, 0),
            .taken_cards = try row.get(i64, 1),
            .available_cards = try row.get(i64, 2),
            .total_events = try row.get(i64, 3),
            .total_takes = try row.get(i64, 4),
            .total_returns = try row.get(i64, 5),
            .events_today = try row.get(i64, 6),
            .avg_duration_ms = try row.get(i64, 7),
        };

        try result.drain();

        return stats;
    }

    pub fn getCards(self: *Database, allocator: std.mem.Allocator) !*CardListResult {
        const query =
            \\SELECT
            \\    c.uid,
            \\    COALESCE(c.isu, ''),
            \\    COALESCE(s.full_name, ''),
            \\    CASE WHEN c.issued THEN 1::bigint ELSE 0::bigint END,
            \\    COALESCE((EXTRACT(EPOCH FROM c.issued_at) * 1000)::bigint, 0)
            \\FROM card_issuances c
            \\LEFT JOIN students s ON s.isu = c.isu
            \\WHERE c.isu IS NOT NULL
            \\ORDER BY s.full_name ASC NULLS LAST, c.isu ASC, c.uid ASC
            \\LIMIT 256;
        ;

        var result = try self.pool.query(query, .{});
        defer result.deinit();

        const list = try allocator.create(CardListResult);
        errdefer allocator.destroy(list);
        list.len = 0;

        while (try result.next()) |row| {
            if (list.len >= list.entries.len) break;

            const uid = try row.get([]const u8, 0);
            const isu = try row.get([]const u8, 1);
            const full_name = try row.get([]const u8, 2);
            const issued_int = try row.get(i64, 3);
            const issued_at_ms = try row.get(i64, 4);

            var entry: CardEntry = .{
                .uid = undefined,
                .uid_len = @min(uid.len, 64),
                .isu = undefined,
                .isu_len = @min(isu.len, 16),
                .full_name = undefined,
                .full_name_len = @min(full_name.len, 160),
                .issued = issued_int != 0,
                .issued_at_ms = issued_at_ms,
            };

            @memcpy(entry.uid[0..entry.uid_len], uid[0..entry.uid_len]);
            @memcpy(entry.isu[0..entry.isu_len], isu[0..entry.isu_len]);
            @memcpy(entry.full_name[0..entry.full_name_len], full_name[0..entry.full_name_len]);

            list.entries[list.len] = entry;
            list.len += 1;
        }

        try result.drain();
        return list;
    }

    pub fn updateCard(
        self: *Database,
        old_uid: []const u8,
        new_uid: []const u8,
        new_isu: []const u8,
        new_full_name: []const u8,
    ) !UpdateCardResult {
        const check_query =
            \\SELECT CASE
            \\    WHEN NOT EXISTS (SELECT 1 FROM card_issuances WHERE uid = $1)
            \\        THEN 'not_found'
            \\    WHEN EXISTS (SELECT 1 FROM card_issuances WHERE uid = $2 AND $2 <> $1)
            \\      OR EXISTS (SELECT 1 FROM card_issuances WHERE isu = $3 AND uid <> $1)
            \\        THEN 'conflict'
            \\    ELSE 'ok'
            \\END;
        ;

        {
            var check_res = try self.pool.query(check_query, .{ old_uid, new_uid, new_isu });
            defer check_res.deinit();

            const row = (try check_res.next()) orelse return error.EmptyUpdateResult;
            const status = try row.get([]const u8, 0);
            const verdict: ?UpdateCardResult = if (std.mem.eql(u8, status, "not_found"))
                .not_found
            else if (std.mem.eql(u8, status, "conflict"))
                .conflict
            else
                null;
            try check_res.drain();

            if (verdict) |v| return v;
        }

        // Сначала гарантируем наличие/актуализацию студента (из-за FK на students.isu)
        const upsert_student =
            \\INSERT INTO students (isu, full_name)
            \\VALUES ($1, $2)
            \\ON CONFLICT (isu) DO UPDATE
            \\SET full_name = EXCLUDED.full_name;
        ;
        _ = try self.pool.exec(upsert_student, .{ new_isu, new_full_name });

        const update_card_sql =
            \\UPDATE card_issuances
            \\SET uid = $2, isu = $3
            \\WHERE uid = $1;
        ;
        _ = try self.pool.exec(update_card_sql, .{ old_uid, new_uid, new_isu });

        // Если исправляли опечатку в UID — обновляем и историю событий для этой карты
        if (!std.mem.eql(u8, old_uid, new_uid)) {
            _ = try self.pool.exec(
                "UPDATE rfid_events SET uid = $2 WHERE uid = $1;",
                .{ old_uid, new_uid },
            );
        }

        return .updated;
    }

    pub fn deleteCard(self: *Database, uid_hex: []const u8) !bool {
        const delete_card_sql =
            \\DELETE FROM card_issuances
            \\WHERE uid = $1
            \\RETURNING COALESCE(isu, '');
        ;

        var deleted_isu_buf: [16]u8 = undefined;
        var deleted_isu_len: usize = 0;
        var deleted = false;

        {
            var res = try self.pool.query(delete_card_sql, .{uid_hex});
            defer res.deinit();

            if (try res.next()) |row| {
                const isu = try row.get([]const u8, 0);
                deleted_isu_len = @min(isu.len, deleted_isu_buf.len);
                @memcpy(deleted_isu_buf[0..deleted_isu_len], isu[0..deleted_isu_len]);
                deleted = true;
            }
            try res.drain();
        }

        if (!deleted) return false;

        if (deleted_isu_len > 0) {
            const cleanup_student =
                \\DELETE FROM students s
                \\WHERE s.isu = $1
                \\  AND NOT EXISTS (SELECT 1 FROM card_issuances c WHERE c.isu = $1);
            ;
            _ = try self.pool.exec(cleanup_student, .{deleted_isu_buf[0..deleted_isu_len]});
        }

        return true;
    }

    /// Получает последние события работы с RFID-картами.
    ///
    /// Выполняет выборку последних 50 записей из rfid_events,
    /// сортируя их по времени создания в порядке убывания.
    ///
    /// Для каждой записи извлекаются:
    /// - Идентификатор события.
    /// - UID RFID-карты.
    /// - Тип события.
    /// - Время создания события.
    ///
    /// Полученные строки преобразуются в HistoryEntry
    /// и сохраняются в HistoryResult.
    ///
    /// Parameters:
    ///     self: Указатель на экземпляр Database.
    ///
    /// Returns:
    ///     HistoryResult, содержащий массив событий и количество
    ///     фактически полученных записей.
    ///
    /// Memory:
    ///     Результат хранится в массиве фиксированного размера
    ///     на 50 элементов.
    ///     UID и event_type копируются в собственные массивы
    ///     фиксированного размера.
    ///
    /// Errors:
    ///     Ошибки выполнения SQL-запроса.
    ///     Ошибки извлечения и преобразования полей PostgreSQL.
    pub fn getHistory(self: *Database) !HistoryResult {
        const query =
            \\SELECT id, uid, event_type, created_at
            \\FROM rfid_events
            \\ORDER BY created_at DESC
            \\LIMIT 50;
        ;

        var result = try self.pool.query(query, .{});
        defer result.deinit();

        var history = HistoryResult{
            .entries = undefined,
            .len = 0,
        };

        while (try result.next()) |row| {
            if (history.len >= history.entries.len) {
                break;
            }

            const uid = try row.get([]const u8, 1);
            const event_type = try row.get([]const u8, 2);

            var entry: HistoryEntry = .{
                .id = try row.get(i64, 0),
                .uid = undefined,
                .uid_len = @min(uid.len, 64),
                .event_type = undefined,
                .event_type_len = @min(event_type.len, 32),
                .timestamp_us = try row.get(i64, 3),
            };

            @memcpy(
                entry.uid[0..entry.uid_len],
                uid[0..entry.uid_len],
            );

            @memcpy(
                entry.event_type[0..entry.event_type_len],
                event_type[0..entry.event_type_len],
            );

            history.entries[history.len] = entry;
            history.len += 1;
        }

        try result.drain();

        return history;
    }
    pub fn saveRegistrationToken(
        self: *Database,
        token_hash: []const u8,
        uid_hex: []const u8,
    ) !void {
        const query =
            \\INSERT INTO registration_tokens
            \\    (token_hash, uid, expires_at)
            \\VALUES
            \\    ($1, $2, NOW() + INTERVAL '10 minutes');
        ;

        _ = try self.pool.exec(
            query,
            .{ token_hash, uid_hex },
        );
    }

    pub fn registerCardByToken(
        self: *Database,
        token_hash: []const u8,
        isu: []const u8,
        full_name: []const u8,
    ) !TokenRegistrationResult {
        const query =
            \\WITH token_candidate AS MATERIALIZED (
            \\    SELECT uid
            \\    FROM registration_tokens
            \\    WHERE token_hash = $1
            \\      AND used = FALSE
            \\      AND expires_at > NOW()
            \\    FOR UPDATE
            \\),
            \\existing_uid AS MATERIALIZED (
            \\    SELECT uid, isu
            \\    FROM card_issuances
            \\    WHERE uid = (SELECT uid FROM token_candidate)
            \\),
            \\existing_student_card AS MATERIALIZED (
            \\    SELECT uid
            \\    FROM card_issuances
            \\    WHERE isu = $2
            \\),
            \\same_card AS MATERIALIZED (
            \\    SELECT uid
            \\    FROM card_issuances
            \\    WHERE uid = (SELECT uid FROM token_candidate)
            \\      AND isu = $2
            \\),
            \\student_row AS (
            \\    INSERT INTO students (isu, full_name)
            \\    SELECT $2, $3
            \\    WHERE EXISTS (SELECT 1 FROM token_candidate)
            \\      AND NOT EXISTS (SELECT 1 FROM existing_uid)
            \\      AND NOT EXISTS (SELECT 1 FROM existing_student_card)
            \\    ON CONFLICT (isu) DO UPDATE
            \\    SET full_name = COALESCE(
            \\        students.full_name,
            \\        EXCLUDED.full_name
            \\    )
            \\    RETURNING isu
            \\),
            \\created_card AS (
            \\    INSERT INTO card_issuances
            \\        (uid, isu, issued, issued_at)
            \\    SELECT
            \\        token_candidate.uid,
            \\        student_row.isu,
            \\        FALSE,
            \\        NULL
            \\    FROM token_candidate
            \\    CROSS JOIN student_row
            \\    ON CONFLICT DO NOTHING
            \\    RETURNING uid
            \\),
            \\marked_token AS (
            \\    UPDATE registration_tokens
            \\    SET used = TRUE
            \\    WHERE token_hash = $1
            \\      AND used = FALSE
            \\      AND (
            \\          EXISTS (SELECT 1 FROM created_card)
            \\          OR EXISTS (SELECT 1 FROM same_card)
            \\      )
            \\    RETURNING token_hash
            \\)
            \\SELECT CASE
            \\    WHEN NOT EXISTS (
            \\        SELECT 1 FROM token_candidate
            \\    ) THEN 'invalid_token'
            \\    WHEN EXISTS (
            \\        SELECT 1 FROM created_card
            \\    ) AND EXISTS (
            \\        SELECT 1 FROM marked_token
            \\    ) THEN 'registered'
            \\    WHEN EXISTS (
            \\        SELECT 1 FROM same_card
            \\    ) AND EXISTS (
            \\        SELECT 1 FROM marked_token
            \\    ) THEN 'idempotent'
            \\    ELSE 'conflict'
            \\END;
        ;

        var result = try self.pool.query(
            query,
            .{ token_hash, isu, full_name },
        );
        defer result.deinit();

        const row = (try result.next()) orelse
            return error.EmptyRegistrationResult;

        const status = try row.get([]const u8, 0);

        const registration_status: TokenRegistrationResult =
            if (std.mem.eql(u8, status, "registered"))
                .registered
            else if (std.mem.eql(u8, status, "idempotent"))
                .idempotent
            else if (std.mem.eql(u8, status, "invalid_token"))
                .invalid_token
            else
                .conflict;

        try result.drain();

        return registration_status;
    }

    /// Сохраняет последнее количество плат,
    /// обнаруженное камерой.
    pub fn updateCameraCount(
        self: *Database,
        count: u32,
    ) !void {
        const query =
            \\INSERT INTO camera_state
            \\    (id, observed_count, updated_at)
            \\VALUES
            \\    (1, $1, NOW())
            \\ON CONFLICT (id)
            \\DO UPDATE SET
            \\    observed_count = EXCLUDED.observed_count,
            \\    updated_at = NOW();
        ;

        _ = try self.pool.exec(query, .{count});
    }
};


/// Результат привязки UID к студенту.
pub const RegistrationResult = enum {
    registered,
    idempotent,
    student_not_found,
    conflict,
};

/// Результат обработки RFID-карты.
///
/// Содержит информацию о выполненной операции,
/// которая впоследствии может быть передана HTTP-клиенту.
///
/// Поля:
///     allowed: Признак разрешения операции.
///     status: issued или returned.
///     message: Текстовое сообщение для пользователя.
pub const CardResult = struct {
    /// Признак успешного выполнения операции.
    allowed: bool,

    /// Идентификатор выполненного события.
    /// Возможные значения: issued, returned.
    status: []const u8,

    /// Текстовое описание результата операции.
    message: []const u8,
};

/// Структура общей статистики системы.
///
/// Содержит агрегированные показатели работы RFID Card Manager.
/// Все числовые значения получаются из PostgreSQL.
///
/// Поля:
///     total_cards: Общее количество зарегистрированных карт.
///     taken_cards: Количество выданных карт.
///     available_cards: Количество возвращённых карт.
///     total_events: Общее количество событий.
///     total_takes: Количество операций выдачи.
///     total_returns: Количество операций возврата.
///     events_today: Количество событий за текущий день.
///     avg_duration_ms: Средняя продолжительность использования карты в мс.
pub const DatabaseStats = struct {
    total_cards: i64,
    taken_cards: i64,
    available_cards: i64,
    total_events: i64,
    total_takes: i64,
    total_returns: i64,
    events_today: i64,
    avg_duration_ms: i64,
};

/// Запись об отдельном событии работы с RFID-картой.
///
/// Содержит информацию об идентификаторе события,
/// использованной карте, типе операции и времени её выполнения.
///
/// Поля:
///     id: Уникальный идентификатор события PostgreSQL.
///     uid: Массив байтов, содержащий UID карты в текстовом виде.
///     uid_len: Фактическая длина UID.
///     event_type: Массив байтов с типом события.
///     event_type_len: Фактическая длина типа события.
///     timestamp_us: Время события в микросекундах Unix.
pub const HistoryEntry = struct {
    id: i64,
    uid: [64]u8,
    uid_len: usize,
    event_type: [32]u8,
    event_type_len: usize,
    timestamp_us: i64,
};

/// Результат получения истории событий.
///
/// Содержит фиксированный массив последних событий
/// и количество фактически заполненных элементов.
///
/// Поля:
///     entries: Массив записей истории размером 50 элементов.
///     len: Количество действительных записей в массиве.
pub const HistoryResult = struct {
    entries: [50]HistoryEntry,
    len: usize,
};

pub fn generateRegistrationToken(
    io: std.Io,
) ![64]u8 {
    var random_bytes: [32]u8 = undefined;

    try io.randomSecure(&random_bytes);

    return std.fmt.bytesToHex(random_bytes, .lower);
}

pub const CardEntry = struct {
    uid: [64]u8,
    uid_len: usize,
    isu: [16]u8,
    isu_len: usize,
    full_name: [160]u8,
    full_name_len: usize,
    issued: bool,
    issued_at_ms: i64,
};

pub const CardListResult = struct {
    entries: [256]CardEntry,
    len: usize,
};

pub const UpdateCardResult = enum {
    updated,
    not_found,
    conflict,
};
