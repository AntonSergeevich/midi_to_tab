"""
Хранилище: пользователи, задания, подписки.

SQLite выбран сознательно: на старте сервиса это один файл без отдельной
СУБД, а когда пойдёт нагрузка, схема переносится в PostgreSQL почти без
изменений -- запросы здесь обычные, без диалектных особенностей.
"""

from __future__ import annotations

import json
import sqlite3
import time
import uuid
from contextlib import contextmanager
from dataclasses import dataclass, field
from pathlib import Path

SCHEMA = """
CREATE TABLE IF NOT EXISTS users (
    id           TEXT PRIMARY KEY,
    created_at   REAL NOT NULL,
    free_used    INTEGER NOT NULL DEFAULT 0,
    paid_until   REAL,
    email        TEXT,
    is_admin     INTEGER NOT NULL DEFAULT 0,
    unlimited    INTEGER NOT NULL DEFAULT 0,
    note         TEXT,
    credits      INTEGER NOT NULL DEFAULT 0,
    balance      REAL NOT NULL DEFAULT 0
);

CREATE TABLE IF NOT EXISTS jobs (
    id           TEXT PRIMARY KEY,
    user_id      TEXT NOT NULL,
    created_at   REAL NOT NULL,
    filename     TEXT NOT NULL,
    status       TEXT NOT NULL,
    stage        TEXT NOT NULL DEFAULT '',
    progress     REAL NOT NULL DEFAULT 0,
    error        TEXT,
    settings     TEXT NOT NULL DEFAULT '{}',
    result       TEXT,
    counted      INTEGER NOT NULL DEFAULT 0,
    charged_kind TEXT,
    FOREIGN KEY (user_id) REFERENCES users(id)
);

CREATE TABLE IF NOT EXISTS payments (
    id           TEXT PRIMARY KEY,
    user_id      TEXT NOT NULL,
    created_at   REAL NOT NULL,
    amount       REAL NOT NULL,
    status       TEXT NOT NULL,
    provider_id  TEXT,
    plan         TEXT NOT NULL DEFAULT 'month',
    FOREIGN KEY (user_id) REFERENCES users(id)
);

CREATE TABLE IF NOT EXISTS resets (
    token_hash   TEXT PRIMARY KEY,
    user_id      TEXT NOT NULL,
    created_at   REAL NOT NULL,
    expires_at   REAL NOT NULL,
    used_at      REAL,
    FOREIGN KEY (user_id) REFERENCES users(id)
);

CREATE TABLE IF NOT EXISTS tickets (
    id           TEXT PRIMARY KEY,
    user_id      TEXT NOT NULL,
    created_at   REAL NOT NULL,
    email        TEXT,
    topic        TEXT NOT NULL,
    body         TEXT NOT NULL,
    status       TEXT NOT NULL DEFAULT 'new',
    answer       TEXT,
    answered_at  REAL,
    FOREIGN KEY (user_id) REFERENCES users(id)
);

CREATE TABLE IF NOT EXISTS invites (
    code         TEXT PRIMARY KEY,
    created_at   REAL NOT NULL,
    created_by   TEXT NOT NULL,
    uses_left    INTEGER NOT NULL DEFAULT 1,
    used         INTEGER NOT NULL DEFAULT 0,
    note         TEXT
);

CREATE TABLE IF NOT EXISTS notices (
    id           INTEGER PRIMARY KEY AUTOINCREMENT,
    created_at   REAL NOT NULL,
    provider     TEXT NOT NULL,
    body         TEXT NOT NULL,
    accepted     INTEGER NOT NULL DEFAULT 0,
    reason       TEXT
);

-- Голоса пользователей для Студии (клон у Mureka: song/vocal-clone)
CREATE TABLE IF NOT EXISTS voices (
    id           TEXT PRIMARY KEY,
    user_id      TEXT NOT NULL,
    created_at   REAL NOT NULL,
    name         TEXT NOT NULL,
    vocal_id     TEXT NOT NULL,
    consent      TEXT NOT NULL
);

-- Счётчик дневного бесплатного лимита разборов (FREE_CHORDS_PER_DAY).
-- Отдельно от jobs: удаление трека (DELETE /api/job) чистит строку jobs,
-- а эта запись остаётся -- иначе "загрузить -> получить аккорды ->
-- удалить" обходило бы лимит по кругу неограниченно.
CREATE TABLE IF NOT EXISTS job_counts (
    user_id      TEXT NOT NULL,
    created_at   REAL NOT NULL
);

CREATE INDEX IF NOT EXISTS job_counts_user ON job_counts(user_id, created_at);

-- Тот же приём для дневного лимита загрузок в Студию (UPLOADS_PER_DAY):
-- DELETE /api/studio/{job_id} стирает строку jobs, как только разбор
-- загруженного трека готов (секунды -- это просто перекодирование
-- ffmpeg), а эта запись остаётся -- иначе "загрузить -> подождать ->
-- удалить" обходило бы лимит по кругу неограниченно.
CREATE TABLE IF NOT EXISTS studio_upload_counts (
    user_id      TEXT NOT NULL,
    created_at   REAL NOT NULL
);

CREATE INDEX IF NOT EXISTS studio_upload_counts_user ON studio_upload_counts(user_id, created_at);

-- Ссылка «послушать»: трек (одна версия) по секретной ссылке -- показать
-- музыкантам, отправить людям. Без входа, только слушать и скачать.
CREATE TABLE IF NOT EXISTS playlist_shares (
    token        TEXT PRIMARY KEY,
    user_id      TEXT NOT NULL,
    playlist_id  TEXT NOT NULL,
    created_at   REAL NOT NULL,
    plays        INTEGER NOT NULL DEFAULT 0,
    UNIQUE (user_id, playlist_id)
);

CREATE TABLE IF NOT EXISTS shares (
    token        TEXT PRIMARY KEY,
    job_id       TEXT NOT NULL,
    file         TEXT NOT NULL,
    user_id      TEXT NOT NULL,
    created_at   REAL NOT NULL,
    plays        INTEGER NOT NULL DEFAULT 0
);

-- Уникальность (job_id, file): без неё два одновременных запроса на
-- "поделиться" одной и той же версией (два окна, двойной клик, повтор
-- после обрыва связи) создают два разных токена на один и тот же файл --
-- в интерфейсе виден и отзывается только последний полученный, а первый
-- продолжает отдавать трек без входа бессрочно (см. _migrate: на базе,
-- где уже есть такие дубликаты, индекс сам по себе их не уберёт).
CREATE UNIQUE INDEX IF NOT EXISTS shares_job ON shares(job_id, file);

-- Передать трек музыканту (гитаристу группы): по ссылке трек со всеми
-- дорожками копируется в «Мои треки» того, кто вошёл. Одна ссылка -- на
-- трек (его можно отдать всей группе), каждый получатель -- один раз.
CREATE TABLE IF NOT EXISTS gifts (
    token        TEXT PRIMARY KEY,
    job_id       TEXT NOT NULL,
    user_id      TEXT NOT NULL,
    created_at   REAL NOT NULL,
    layout       TEXT NOT NULL DEFAULT '{}'
);
CREATE UNIQUE INDEX IF NOT EXISTS gifts_job ON gifts(job_id);
CREATE TABLE IF NOT EXISTS gift_takes (
    token        TEXT NOT NULL,
    user_id      TEXT NOT NULL,
    job_id       TEXT NOT NULL,
    created_at   REAL NOT NULL,
    PRIMARY KEY (token, user_id)
);
CREATE INDEX IF NOT EXISTS voices_user ON voices(user_id, created_at);
CREATE INDEX IF NOT EXISTS tickets_status ON tickets(status, created_at);
CREATE INDEX IF NOT EXISTS jobs_user ON jobs(user_id, created_at);
-- Почта уникальна на уровне базы: две учётные записи с одним адресом
-- сделали бы восстановление пароля неоднозначным.
CREATE UNIQUE INDEX IF NOT EXISTS users_email ON users(email) WHERE email IS NOT NULL;

-- Программа NASLUX для Windows (desktop/): вход по одноразовому коду с
-- сайта, дальше -- свой токен. В базе -- только хэши.
CREATE TABLE IF NOT EXISTS app_codes (
    code_hash    TEXT PRIMARY KEY,
    user_id      TEXT NOT NULL,
    expires_at   REAL NOT NULL
);
CREATE TABLE IF NOT EXISTS app_tokens (
    token_hash   TEXT PRIMARY KEY,
    user_id      TEXT NOT NULL,
    name         TEXT NOT NULL DEFAULT '',
    created_at   REAL NOT NULL,
    used_at      REAL
);
"""


@dataclass
class User:
    id: str
    created_at: float
    free_used: int
    paid_until: float | None
    email: str | None = None
    is_admin: bool = False
    unlimited: bool = False      # безлимит: друзья, тестировщики, сам владелец
    note: str = ""               # кто это -- видно только в админке
    credits: int = 0             # оплаченные поштучно треки
    balance: float = 0.0         # пополненный баланс, рублей -- списывается за разбор
    studio_credits: int = 0      # генерации Студии из купленного пакета
    tier: str = ""               # чья подписка: month («Музыкант») или studio_month («Студия»)
    password_hash: str | None = None
    registered_at: float | None = None

    @property
    def registered(self) -> bool:
        """Завёл ли человек учётную запись или остаётся анонимным."""
        return bool(self.email and self.password_hash)

    @property
    def subscribed(self) -> bool:
        return bool(self.paid_until and self.paid_until > time.time())

    @property
    def studio_plan(self) -> bool:
        """Мультитрек и всё остальное: «Студия» действует, или безлимит."""
        return self.unlimited or (self.subscribed and self.tier == "studio_month")

    def free_left(self, limit: int) -> int:
        return max(0, limit - self.free_used)


@dataclass
class Job:
    id: str
    user_id: str
    created_at: float
    filename: str
    status: str            # queued | running | done | error
    stage: str = ""
    progress: float = 0.0  # доля выполненного, 0..100
    error: str | None = None
    settings: dict = field(default_factory=dict)
    result: dict | None = None
    counted: bool = False
    charged_kind: str | None = None  # чем расплатились: free|credit|balance|unlimited
    favorite: bool = False           # в избранном у владельца


class Storage:
    def __init__(self, path: str) -> None:
        self.path = path
        Path(path).parent.mkdir(parents=True, exist_ok=True)
        with self._connect() as conn:
            conn.executescript(SCHEMA)
            self._migrate(conn)

    @staticmethod
    def _migrate(conn) -> None:
        """
        Дописать колонки, появившиеся позже.

        База у работающего сервиса уже содержит пользователей, и пересоздать
        её нельзя -- поэтому недостающие колонки добавляются по месту.
        """
        payment_columns = {row["name"] for row in conn.execute("PRAGMA table_info(payments)")}
        if "plan" not in payment_columns:
            conn.execute("ALTER TABLE payments ADD COLUMN plan TEXT NOT NULL DEFAULT 'month'")
        # Комиссия платёжного сервиса, рублей: приходит в уведомлении об
        # оплате. Без неё в отчёте видна только выручка, а не то, что
        # остаётся на руках.
        if "commission" not in payment_columns:
            conn.execute("ALTER TABLE payments ADD COLUMN commission REAL NOT NULL DEFAULT 0")

        job_columns = {row["name"] for row in conn.execute("PRAGMA table_info(jobs)")}
        if "progress" not in job_columns:
            conn.execute("ALTER TABLE jobs ADD COLUMN progress REAL NOT NULL DEFAULT 0")
        # Чем именно расплатились за разбор (пробная песня / кредит / баланс)
        # -- чтобы вернуть ровно это, если разбор потом упадёт с ошибкой, а
        # не молча оставить деньги списанными за ничего (см. billing.refund).
        if "charged_kind" not in job_columns:
            conn.execute("ALTER TABLE jobs ADD COLUMN charged_kind TEXT")
        # Избранное: звёздочка у трека в Студии
        if "favorite" not in job_columns:
            conn.execute("ALTER TABLE jobs ADD COLUMN favorite INTEGER NOT NULL DEFAULT 0")

        existing = {row["name"] for row in conn.execute("PRAGMA table_info(users)")}
        for column, definition in (
            ("is_admin", "INTEGER NOT NULL DEFAULT 0"),
            ("unlimited", "INTEGER NOT NULL DEFAULT 0"),
            ("note", "TEXT"),
            ("credits", "INTEGER NOT NULL DEFAULT 0"),
            ("password_hash", "TEXT"),
            ("registered_at", "REAL"),
            ("balance", "REAL NOT NULL DEFAULT 0"),
            ("studio_credits", "INTEGER NOT NULL DEFAULT 0"),
            # Вход через российские сервисы (149-ФЗ, ст. 8 ч. 10): id у Яндекса и VK
            ("yandex_id", "TEXT"),
            ("vk_id", "TEXT"),
            # Приветственные кредиты Студии уже выданы
            ("welcome_given", "INTEGER NOT NULL DEFAULT 0"),
            # Личная среда (JSON): свои названия дорожек, свои стили
            ("prefs", "TEXT"),
            # Окно «Что нового»: о какой версии уже рассказали
            ("release_seen", "TEXT NOT NULL DEFAULT ''"),
        ):
            if column not in existing:
                conn.execute(f"ALTER TABLE users ADD COLUMN {column} {definition}")
        # Тариф подписки (мультитрек -- только в «Студии»). Тем, у кого
        # подписка уже идёт, до конца срока -- «Студия»: никто не теряет
        # мультитрек, за который пользовался раньше.
        if "tier" not in existing:
            conn.execute("ALTER TABLE users ADD COLUMN tier TEXT NOT NULL DEFAULT ''")
            conn.execute("UPDATE users SET tier = 'studio_month' WHERE paid_until > ?", (time.time(),))
        # Кредиты Студии стали мельче в 10 раз (песня -- 10 кредитов, а не 1):
        # уже купленные генерации пересчитываем один раз, никто не теряет.
        if "credit_scale" not in existing:
            conn.execute("ALTER TABLE users ADD COLUMN credit_scale INTEGER NOT NULL DEFAULT 10")
            conn.execute("UPDATE users SET studio_credits = studio_credits * 10")

        # Починка данных после ошибки с уведомлением "заказ создан": оно
        # приходило запоздалым повтором ПОСЛЕ "оплачено" и перетирало
        # статус уже оплаченного и зачисленного платежа на "failed".
        # Деньги при этом начислялись -- неверен только статус, поэтому
        # здесь ничего не начисляется, только возвращается "succeeded"
        # платежам, по которым провайдер прислал успешную оплату (тип 1).
        # Повторный запуск ничего не меняет.
        conn.execute(
            "UPDATE payments SET status = 'succeeded'"
            " WHERE status <> 'succeeded' AND provider_id IN ("
            "   SELECT json_extract(body, '$.dealId') FROM notices"
            "   WHERE json_valid(body)"
            "     AND json_extract(body, '$.notificationType') = 1"
            "     AND json_extract(body, '$.isSuccess') = 1)"
        )

        # shares_job стал уникальным (см. SCHEMA) -- на уже работающей базе
        # индекс с этим именем мог существовать как обычный (не упавший,
        # потому что IF NOT EXISTS смотрит только на имя) и под ним -- строки,
        # которых сам новый индекс уже не допускает: пара одновременных
        # "поделиться" на одну версию трека до этой правки создавала два
        # разных токена на один (job_id, file). Чиним один раз: для каждой
        # такой пары оставляем самый ранний токен (его уже могли отправить
        # людям), остальные -- тихо удаляем, и только потом поднимаем индекс.
        share_index = next((row for row in conn.execute("PRAGMA index_list(shares)")
                            if row["name"] == "shares_job"), None)
        if share_index and not share_index["unique"]:
            conn.execute(
                "DELETE FROM shares WHERE rowid NOT IN ("
                "  SELECT s1.rowid FROM shares s1 WHERE NOT EXISTS ("
                "    SELECT 1 FROM shares s2 WHERE s2.job_id = s1.job_id AND s2.file = s1.file"
                "      AND (s2.created_at < s1.created_at"
                "           OR (s2.created_at = s1.created_at AND s2.rowid < s1.rowid))))"
            )
            conn.execute("DROP INDEX shares_job")
            conn.execute("CREATE UNIQUE INDEX IF NOT EXISTS shares_job ON shares(job_id, file)")

    @contextmanager
    def _connect(self):
        conn = sqlite3.connect(self.path, timeout=15)
        conn.row_factory = sqlite3.Row
        try:
            yield conn
            conn.commit()
        finally:
            conn.close()

    # ------------------------------------------------------------ пользователи

    def ensure_user(self, user_id: str | None) -> User:
        """Найти пользователя или завести нового."""
        if user_id:
            found = self.user(user_id)
            if found:
                return found
        new_id = user_id or uuid.uuid4().hex
        with self._connect() as conn:
            conn.execute(
                "INSERT OR IGNORE INTO users (id, created_at, free_used) VALUES (?, ?, 0)",
                (new_id, time.time()),
            )
        return self.user(new_id)  # type: ignore[return-value]

    def user(self, user_id: str) -> User | None:
        with self._connect() as conn:
            row = conn.execute("SELECT * FROM users WHERE id = ?", (user_id,)).fetchone()
        if not row:
            return None
        return User(
            id=row["id"],
            created_at=row["created_at"],
            free_used=row["free_used"],
            paid_until=row["paid_until"],
            email=row["email"],
            is_admin=bool(row["is_admin"]),
            unlimited=bool(row["unlimited"]),
            note=row["note"] or "",
            credits=row["credits"] or 0,
            balance=row["balance"] or 0.0,
            studio_credits=row["studio_credits"] or 0,
            tier=row["tier"] if "tier" in row.keys() else "",
            password_hash=row["password_hash"],
            registered_at=row["registered_at"],
        )

    def add_credits(self, user_id: str, count: int) -> None:
        with self._connect() as conn:
            conn.execute(
                "UPDATE users SET credits = credits + ? WHERE id = ?", (count, user_id)
            )

    def give_welcome(self, user_id: str, count: int) -> bool:
        """Приветственные кредиты -- один раз на учётную запись."""
        with self._connect() as conn:
            done = conn.execute("UPDATE users SET studio_credits = studio_credits + ?, welcome_given = 1"
                                " WHERE id = ? AND welcome_given = 0", (count, user_id)).rowcount
        return bool(done)

    def add_studio_credits(self, user_id: str, count: int) -> None:
        with self._connect() as conn:
            conn.execute("UPDATE users SET studio_credits = studio_credits + ? WHERE id = ?",
                         (count, user_id))

    def prefs(self, user_id: str) -> dict:
        with self._connect() as conn:
            row = conn.execute("SELECT prefs FROM users WHERE id = ?", (user_id,)).fetchone()
        try:
            data = json.loads(row["prefs"]) if row and row["prefs"] else {}
        except ValueError:
            data = {}
        return data if isinstance(data, dict) else {}

    def set_prefs(self, user_id: str, prefs: dict) -> None:
        with self._connect() as conn:
            conn.execute("UPDATE users SET prefs = ? WHERE id = ?", (json.dumps(prefs, ensure_ascii=False), user_id))

    def release_seen(self, user_id: str) -> str:
        with self._connect() as conn:
            row = conn.execute("SELECT release_seen FROM users WHERE id = ?", (user_id,)).fetchone()
        return (row["release_seen"] or "") if row else ""

    def set_release_seen(self, user_id: str, version: str) -> None:
        with self._connect() as conn:
            conn.execute("UPDATE users SET release_seen = ? WHERE id = ?", (version, user_id))

    def has_jobs(self, user_id: str) -> bool:
        with self._connect() as conn:
            return conn.execute("SELECT 1 FROM jobs WHERE user_id = ? LIMIT 1", (user_id,)).fetchone() is not None

    def change_studio_credits(self, user_id: str, delta: int) -> int:
        """Начислить (или списать, delta < 0) кредиты -- кнопка «Начислить» в
        админке. Прибавка одним запросом к тому, что есть в базе сейчас, а не
        к числу на открытой странице: клиент мог потратить кредиты, пока
        страница была открыта. Ниже нуля не уходит. Возвращает новый остаток."""
        with self._connect() as conn:
            conn.execute("UPDATE users SET studio_credits = MAX(0, studio_credits + ?) WHERE id = ?",
                         (delta, user_id))
            row = conn.execute("SELECT studio_credits FROM users WHERE id = ?", (user_id,)).fetchone()
        return int(row["studio_credits"]) if row else 0

    def set_studio_credits(self, user_id: str, count: int) -> None:
        """Ровно столько кредитов -- выдаёт владелец в админке."""
        with self._connect() as conn:
            conn.execute("UPDATE users SET studio_credits = ? WHERE id = ?", (max(0, count), user_id))

    def spend_studio_credit(self, user_id: str, count: int = 1) -> bool:
        """Списать генерации из пакета Студии -- атомарно, как spend_credit:
        либо все count сразу, либо ни одной."""
        with self._connect() as conn:
            changed = conn.execute(
                "UPDATE users SET studio_credits = studio_credits - ?"
                " WHERE id = ? AND studio_credits >= ?", (count, user_id, count)).rowcount
        return bool(changed)

    def spend_credit(self, user_id: str) -> bool:
        """
        Списать один оплаченный трек -- и сказать, был ли он.

        Условие на остаток в том же запросе, что и списание, по тем же
        соображениям, что и в spend_balance: два одновременных разбора не
        должны оба увидеть "кредит есть" и списать по одному разу каждый,
        потратив кредит дважды.
        """
        with self._connect() as conn:
            changed = conn.execute(
                "UPDATE users SET credits = credits - 1 WHERE id = ? AND credits > 0",
                (user_id,),
            ).rowcount
        return bool(changed)

    def add_balance(self, user_id: str, amount: float) -> None:
        """Пополнить баланс на произвольную сумму -- ровно ту, что пришла в оплате."""
        with self._connect() as conn:
            conn.execute(
                "UPDATE users SET balance = balance + ? WHERE id = ?", (amount, user_id)
            )

    def spend_balance(self, user_id: str, amount: float) -> bool:
        """
        Списать с баланса ровно за один разбор -- и сказать, хватило ли.

        Условие на текущий остаток в том же запросе, что и списание: два
        одновременных запуска разбора не должны оба увидеть "баланса
        хватает" и оба списать, уведя баланс в минус.
        """
        with self._connect() as conn:
            changed = conn.execute(
                "UPDATE users SET balance = balance - ? WHERE id = ? AND balance >= ?",
                (amount, user_id, amount),
            ).rowcount
        return bool(changed)

    def claim_job_charge(self, job_id: str) -> bool:
        """
        Атомарно застолбить трек для списания -- и сказать, застолбил ли.

        Партии и табы по разным партиям одного трека можно запросить почти
        одновременно (два клика подряд): оба запроса читают один и тот же
        объект `job` со `counted=False`, и без атомарной отметки оба прошли
        бы проверку и списали бы по одному разу каждый. Условие на текущее
        значение в том же запросе, что и запись, -- как в spend_balance --
        гарантирует, что отметить трек посчитанным получится только у
        одного из одновременных запросов; проигравший обязан ничего не
        списывать.
        """
        with self._connect() as conn:
            changed = conn.execute(
                "UPDATE jobs SET counted = 1 WHERE id = ? AND counted = 0", (job_id,)
            ).rowcount
        return bool(changed)

    def claim_job_refund(self, job_id: str, charged_kind: str) -> bool:
        """
        Атомарно снять отметку списания перед возвратом денег -- и сказать,
        снял ли именно этот вызов.

        За одно и то же списание отвечать может не один путь: удаление
        трека (api_delete_job) и собственный путь JobRunner (неудача
        разбора, разделения, табов или текста, либо recover_interrupted
        после перезапуска) читают charged_kind независимо и бегут
        конкурентно -- `JobRunner` крутит свой пул потоков в одном
        процессе с пулом синхронных обработчиков Starlette. Без атомарной
        проверки оба увидели бы charged_kind непустым и оба вызвали бы
        billing.refund -- деньги вернулись бы дважды за одно списание.
        Условие на текущее значение в том же запросе, что и запись, -- как
        в claim_job_charge -- гарантирует, что снять отметку и тем самым
        получить право вернуть деньги получится только у одного из
        одновременных вызовов.
        """
        with self._connect() as conn:
            changed = conn.execute(
                "UPDATE jobs SET charged_kind = NULL WHERE id = ? AND charged_kind = ?",
                (job_id, charged_kind),
            ).rowcount
        return bool(changed)

    def claim_job_run(self, job_id: str, allowed_from: tuple[str, ...]) -> bool:
        """
        Атомарно перевести трек в "running" -- и сказать, получилось ли.

        Разделение на партии и распознавание текста запускаются по снимку
        `job`, прочитанному ДО запуска: два клика подряд (или повтор из-за
        таймаута сети) почти одновременно видят один и тот же старый
        статус и оба проходят проверку. Без атомарной отметки оба запроса
        попадали бы в пул потоков и писали бы в одни и те же файлы на
        диске конкурентно. Условие на текущий статус в том же запросе,
        что и запись, -- как в claim_job_charge -- гарантирует, что
        перевести трек в "running" получится только у одного из
        одновременных запросов.
        """
        placeholders = ",".join("?" * len(allowed_from))
        with self._connect() as conn:
            changed = conn.execute(
                f"UPDATE jobs SET status = 'running' WHERE id = ? AND status IN ({placeholders})",
                (job_id, *allowed_from),
            ).rowcount
        return bool(changed)

    def claim_studio_refund(self, job_id: str) -> bool:
        """
        Атомарно снять отметку "списано" у работы Студии перед возвратом --
        и сказать, снял ли именно этот вызов.

        `StudioRunner._fail` (web/studio.py) раньше читал `job.counted` и
        отдельным запросом писал `counted = False` уже ПОСЛЕ того, как
        деньги или генерация из пакета были возвращены -- то есть ровно
        тот же порядок (читать снимок, потом писать), из-за которого
        `grant_subscription` терял один из двух одновременных грантов (см.
        находку 10-25), и то же самое узкое окно, которого уже боится сам
        `_run` чуть выше по файлу (перезапуск между отправкой на
        видеокарту и записью её ответа): автодеплой перезапускает службу
        на каждый пуш, и если процесс упадёт именно между возвратом денег
        и записью `counted = False`, `resume()` после перезапуска подхватит
        ту же задачу со статусом "running" (он тоже не был записан) и при
        новом сбое `_fail` увидит `counted` всё ещё `True` -- и вернёт те
        же деньги или генерацию ещё раз. Условие на текущее значение в
        том же запросе, что и запись, -- как в `claim_job_charge` --
        гарантирует, что снять отметку получится только один раз.
        """
        with self._connect() as conn:
            changed = conn.execute(
                "UPDATE jobs SET counted = 0 WHERE id = ? AND counted = 1", (job_id,)
            ).rowcount
        return bool(changed)

    # ------------------------------------------------------ учётные записи

    def user_by_email(self, email: str) -> User | None:
        with self._connect() as conn:
            row = conn.execute(
                "SELECT id FROM users WHERE email = ?", (email,)
            ).fetchone()
        return self.user(row["id"]) if row else None

    def register(self, user_id: str, email: str, password_hash: str) -> None:
        """
        Привязать почту и пароль к существующей записи.

        Именно к существующей, а не к новой: человек уже мог разобрать
        треки анонимно, и при регистрации они должны остаться при нём.
        """
        with self._connect() as conn:
            try:
                conn.execute(
                    "UPDATE users SET email = ?, password_hash = ?, registered_at = ?"
                    " WHERE id = ?",
                    (email, password_hash, time.time(), user_id),
                )
            except sqlite3.IntegrityError as exc:
                raise ValueError("Такая почта уже зарегистрирована.") from exc

    def user_by_provider(self, provider: str, provider_id: str) -> User | None:
        column = {"yandex": "yandex_id", "vk": "vk_id"}[provider]
        with self._connect() as conn:
            row = conn.execute(f"SELECT id FROM users WHERE {column} = ?", (provider_id,)).fetchone()
        return self.user(row["id"]) if row else None

    def link_provider(self, user_id: str, provider: str, provider_id: str) -> None:
        column = {"yandex": "yandex_id", "vk": "vk_id"}[provider]
        with self._connect() as conn:
            conn.execute(f"UPDATE users SET {column} = ? WHERE id = ?", (provider_id, user_id))

    def set_password(self, user_id: str, password_hash: str) -> None:
        with self._connect() as conn:
            conn.execute(
                "UPDATE users SET password_hash = ? WHERE id = ?",
                (password_hash, user_id),
            )

    def move_jobs(self, from_user: str, to_user: str) -> int:
        """
        Перенести треки с анонимной записи на учётную.

        Нужно, когда человек разобрал что-то анонимно, а потом вошёл в
        уже существующий аккаунт: терять разобранное нельзя.
        """
        if from_user == to_user:
            return 0
        with self._connect() as conn:
            cursor = conn.execute(
                "UPDATE jobs SET user_id = ? WHERE user_id = ?", (to_user, from_user)
            )
            return cursor.rowcount

    def merge_wallet(self, from_user: str, to_user: str) -> None:
        """
        Перенести баланс, кредиты (обычные и Студии) и подписку с
        анонимной записи на учётную -- рядом с move_jobs, тем же вызовом
        при входе в уже существующий аккаунт.

        Без этого реальные оплаченные деньги анонимной записи либо
        пропадали бы вместе с ней (delete_user_if_empty удаляет её следом,
        раз все треки уже перенесены и счёт по ним пуст), либо остались
        бы висеть на записи, в которую больше нельзя войти -- тот же
        результат: человек платил, а кредиты/баланс/подписку не получил.

        Перенос и обнуление донора -- в одном UPDATE с подзапросами к его
        же строке, без отдельного чтения донора в Python перед записью
        (раньше читали через self.user() в отдельном подключении, а писали
        позже в другом): возврат денег на анонимную запись (сбой фонового
        разбора ровно в момент входа в аккаунт) мог попасть между тем
        чтением и обнулением донора и пропасть без следа, не доехав ни до
        одной из двух записей -- тот же класс гонки, что чинит
        grant_subscription_days через UPDATE ... RETURNING.
        """
        if from_user == to_user:
            return
        now = time.time()
        with self._connect() as conn:
            conn.execute(
                "UPDATE users SET"
                " balance = balance + COALESCE((SELECT balance FROM users WHERE id = :from), 0),"
                " credits = credits + COALESCE((SELECT credits FROM users WHERE id = :from), 0),"
                " studio_credits = studio_credits +"
                "   COALESCE((SELECT studio_credits FROM users WHERE id = :from), 0),"
                " paid_until = CASE"
                "   WHEN COALESCE((SELECT paid_until FROM users WHERE id = :from), 0) > 0"
                "   THEN MAX((SELECT paid_until FROM users WHERE id = :from), COALESCE(paid_until, 0))"
                "   ELSE paid_until END,"
                " tier = CASE"
                "   WHEN COALESCE((SELECT paid_until FROM users WHERE id = :from), 0) > :now"
                "        AND (SELECT tier FROM users WHERE id = :from) = 'studio_month'"
                "   THEN 'studio_month'"
                "   WHEN COALESCE((SELECT paid_until FROM users WHERE id = :from), 0) > :now"
                "        AND tier = ''"
                "   THEN 'month'"
                "   ELSE tier END"
                " WHERE id = :to",
                {"from": from_user, "to": to_user, "now": now},
            )
            conn.execute(
                "UPDATE users SET balance = 0, credits = 0, studio_credits = 0,"
                " paid_until = NULL WHERE id = ?",
                (from_user,),
            )

    def delete_user_if_empty(self, user_id: str) -> None:
        """Убрать анонимную запись, с которой всё перенесли."""
        with self._connect() as conn:
            row = conn.execute(
                "SELECT COUNT(*) AS n FROM jobs WHERE user_id = ?", (user_id,)
            ).fetchone()
            if row["n"] == 0:
                conn.execute(
                    "DELETE FROM users WHERE id = ? AND email IS NULL", (user_id,)
                )

    # ------------------------------------------------------ восстановление

    def create_reset(self, user_id: str, token_hash: str, expires_at: float) -> None:
        with self._connect() as conn:
            conn.execute(
                "INSERT OR REPLACE INTO resets"
                " (token_hash, user_id, created_at, expires_at, used_at)"
                " VALUES (?, ?, ?, ?, NULL)",
                (token_hash, user_id, time.time(), expires_at),
            )

    def consume_reset(self, token_hash: str) -> str | None:
        """
        Проверить и погасить код восстановления.

        Условие -- в самом UPDATE, как в spend_balance: раньше здесь были
        отдельные SELECT и UPDATE, и между ними два одновременных запроса
        с одним и тем же кодом (например, письмо со ссылкой открыли на
        двух вкладках или перехватили) оба проходили SELECT, пока ни один
        ещё не погасил код, -- и оба меняли пароль по одному коду вместо
        одного. Теперь одним и тем же запросом код гасится и сообщается,
        погасился ли он только что: у второго запроса rowcount будет 0.
        """
        now = time.time()
        with self._connect() as conn:
            changed = conn.execute(
                "UPDATE resets SET used_at = ?"
                " WHERE token_hash = ? AND used_at IS NULL AND expires_at > ?",
                (now, token_hash, now),
            ).rowcount
            if not changed:
                return None
            row = conn.execute(
                "SELECT user_id FROM resets WHERE token_hash = ?", (token_hash,)
            ).fetchone()
            return row["user_id"] if row else None

    # ------------------------------------------- программа для Windows

    def create_app_code(self, user_id: str, code_hash: str, expires_at: float) -> None:
        with self._connect() as conn:
            conn.execute("DELETE FROM app_codes WHERE user_id = ? OR expires_at < ?", (user_id, time.time()))
            conn.execute("INSERT OR REPLACE INTO app_codes (code_hash, user_id, expires_at) VALUES (?, ?, ?)",
                         (code_hash, user_id, expires_at))

    def consume_app_code(self, code_hash: str) -> str | None:
        """Код одноразовый: гасится тем же запросом, что проверяется."""
        with self._connect() as conn:
            row = conn.execute("SELECT user_id FROM app_codes WHERE code_hash = ? AND expires_at > ?",
                               (code_hash, time.time())).fetchone()
            if not row or not conn.execute("DELETE FROM app_codes WHERE code_hash = ?", (code_hash,)).rowcount:
                return None
            return row["user_id"]

    def add_app_token(self, user_id: str, token_hash: str, name: str) -> None:
        with self._connect() as conn:
            conn.execute("INSERT INTO app_tokens (token_hash, user_id, name, created_at) VALUES (?, ?, ?, ?)",
                         (token_hash, user_id, name[:60], time.time()))

    def app_token_user(self, token_hash: str) -> str | None:
        with self._connect() as conn:
            row = conn.execute("SELECT user_id, used_at FROM app_tokens WHERE token_hash = ?",
                               (token_hash,)).fetchone()
            if not row:
                return None
            if not row["used_at"] or time.time() - row["used_at"] > 600:      # не писать на каждый файл
                conn.execute("UPDATE app_tokens SET used_at = ? WHERE token_hash = ?", (time.time(), token_hash))
            return row["user_id"]

    def app_tokens(self, user_id: str) -> list[dict]:
        with self._connect() as conn:
            rows = conn.execute("SELECT name, created_at, used_at FROM app_tokens WHERE user_id = ?"
                                " ORDER BY created_at DESC", (user_id,)).fetchall()
        return [dict(r) for r in rows]

    def drop_app_tokens(self, user_id: str) -> int:
        with self._connect() as conn:
            return conn.execute("DELETE FROM app_tokens WHERE user_id = ?", (user_id,)).rowcount

    def purge_resets(self, user_id: str) -> None:
        """Погасить все прежние коды -- например, после смены пароля."""
        with self._connect() as conn:
            conn.execute("DELETE FROM resets WHERE user_id = ?", (user_id,))

    # -------------------------------------------------------- обращения

    # -------------------------------------------------- уведомления об оплате

    def save_notice(self, provider: str, body: dict, accepted: bool,
                    reason: str = "") -> None:
        """
        Сохранить пришедшее уведомление -- принятое и отвергнутое тоже.

        Отвергнутое важнее: именно по нему потом подбирается формула
        подписи. Без записи причина отказа теряется навсегда, и остаётся
        только гадать, почему оплата не доходит.
        """
        with self._connect() as conn:
            conn.execute(
                "INSERT INTO notices (created_at, provider, body, accepted, reason)"
                " VALUES (?, ?, ?, ?, ?)",
                (time.time(), provider, json.dumps(body, ensure_ascii=False),
                 int(accepted), reason[:300]),
            )
            # Держим последние два десятка: это диагностика, а не архив
            conn.execute(
                "DELETE FROM notices WHERE id NOT IN"
                " (SELECT id FROM notices ORDER BY id DESC LIMIT 20)"
            )

    def payment_init_broken(self) -> str:
        """Причина, если последняя попытка создать платёж упала и после неё
        удачных не было (14.11: ключ магазина не подошёл -- клиент не смог
        заплатить, а проверка сайта молчала). Иначе пустая строка."""
        with self._connect() as conn:
            ok = conn.execute("SELECT MAX(created_at) FROM payments").fetchone()[0] or 0.0
            fail = conn.execute(
                "SELECT created_at, reason FROM notices WHERE accepted = 0"
                " AND body LIKE '%попытка оплаты%' ORDER BY id DESC LIMIT 1").fetchone()
        if fail and fail[0] > ok:
            return fail[1] or "ошибка при создании платежа"
        return ""

    def notices(self, limit: int = 20) -> list[dict]:
        with self._connect() as conn:
            rows = conn.execute(
                "SELECT * FROM notices ORDER BY id DESC LIMIT ?", (limit,)
            ).fetchall()
        out = []
        for row in rows:
            item = dict(row)
            try:
                item["body"] = json.loads(item["body"])
            except ValueError:
                pass
            out.append(item)
        return out

    # ------------------------------------------------------------- приглашения

    def create_invite(self, created_by: str, uses: int = 1, note: str = "") -> str:
        """
        Код приглашения.

        Короткий и без похожих друг на друга знаков: его диктуют в чате и
        набирают руками, а единица с буквой I в этом деле -- source ошибок.
        """
        import secrets

        alphabet = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789"
        code = "".join(secrets.choice(alphabet) for _ in range(8))
        with self._connect() as conn:
            conn.execute(
                "INSERT INTO invites (code, created_at, created_by, uses_left, note)"
                " VALUES (?, ?, ?, ?, ?)",
                (code, time.time(), created_by, max(1, uses), note),
            )
        return code

    def invites(self, created_by: str) -> list[dict]:
        with self._connect() as conn:
            rows = conn.execute(
                "SELECT * FROM invites WHERE created_by = ? ORDER BY created_at DESC",
                (created_by,),
            ).fetchall()
        return [dict(r) for r in rows]

    def spend_invite(self, code: str) -> bool:
        """
        Погасить одно использование кода.

        Списание и проверка -- одним запросом с условием uses_left > 0:
        иначе двое, открывших последнюю ссылку одновременно, оба прошли бы.
        """
        with self._connect() as conn:
            changed = conn.execute(
                "UPDATE invites SET uses_left = uses_left - 1, used = used + 1"
                " WHERE code = ? AND uses_left > 0",
                (code.strip().upper(),),
            ).rowcount
        return bool(changed)

    def drop_invite(self, code: str, created_by: str) -> None:
        with self._connect() as conn:
            conn.execute(
                "DELETE FROM invites WHERE code = ? AND created_by = ?",
                (code, created_by),
            )

    def create_ticket(self, user_id: str, email: str | None, topic: str, body: str) -> str:
        ticket_id = uuid.uuid4().hex
        with self._connect() as conn:
            conn.execute(
                "INSERT INTO tickets (id, user_id, created_at, email, topic, body)"
                " VALUES (?, ?, ?, ?, ?, ?)",
                (ticket_id, user_id, time.time(), email, topic, body),
            )
        return ticket_id

    def admin_emails(self) -> list[str]:
        """Почты администраторов -- им приходят письма о новых обращениях."""
        with self._connect() as conn:
            rows = conn.execute(
                "SELECT email FROM users WHERE is_admin = 1 AND email IS NOT NULL AND email != ''"
            ).fetchall()
        return sorted({row["email"] for row in rows})

    def tickets(self, status: str | None = None, limit: int = 200) -> list[dict]:
        query = "SELECT * FROM tickets"
        params: tuple = ()
        if status:
            query += " WHERE status = ?"
            params = (status,)
        # Новые сверху: по ним и идёт отсчёт срока ответа
        query += " ORDER BY created_at DESC LIMIT ?"
        with self._connect() as conn:
            rows = conn.execute(query, (*params, limit)).fetchall()
        return [dict(row) for row in rows]

    def ticket(self, ticket_id: str) -> dict | None:
        with self._connect() as conn:
            row = conn.execute(
                "SELECT * FROM tickets WHERE id = ?", (ticket_id,)
            ).fetchone()
        return dict(row) if row else None

    def user_tickets(self, user_id: str) -> list[dict]:
        with self._connect() as conn:
            rows = conn.execute(
                "SELECT * FROM tickets WHERE user_id = ? ORDER BY created_at DESC",
                (user_id,),
            ).fetchall()
        return [dict(row) for row in rows]

    def answer_ticket(self, ticket_id: str, answer: str, status: str = "answered") -> None:
        with self._connect() as conn:
            conn.execute(
                "UPDATE tickets SET answer = ?, status = ?, answered_at = ? WHERE id = ?",
                (answer, status, time.time(), ticket_id),
            )

    # ----------------------------------------------------------- удаление

    def delete_job(self, job_id: str) -> list[str]:
        """
        Удалить задание и порождённые им. Возвращает список всех id --
        по ним вызывающий удалит файлы с диска.
        """
        children = [child.id for child in self.child_jobs(job_id)]
        ids = [job_id, *children]
        with self._connect() as conn:
            conn.executemany("DELETE FROM jobs WHERE id = ?", [(i,) for i in ids])
        return ids

    def spend_free(self, user_id: str, limit: int) -> bool:
        """
        Списать одну пробную песню -- и сказать, была ли она.

        Условие на счётчик в том же запросе, что и увеличение -- как в
        spend_balance: без него два одновременных разбора оба видят
        "лимит не исчерпан" и оба списывают пробную песню, отдавая одну
        сверх положенного.
        """
        with self._connect() as conn:
            changed = conn.execute(
                "UPDATE users SET free_used = free_used + 1 WHERE id = ? AND free_used < ?",
                (user_id, limit),
            ).rowcount
        return bool(changed)

    def refund_free(self, user_id: str) -> None:
        """
        Вернуть одну пробную песню.

        Для случая, когда разбор списал пробную попытку, а сам не
        состоялся (упал с ошибкой) -- человек не должен терять пробу за
        то, что не получил. Не уходит ниже нуля: `MAX(0, ...)` в самом
        запросе, а не проверкой до него -- по тем же причинам атомарности,
        что и у spend_free.
        """
        with self._connect() as conn:
            conn.execute(
                "UPDATE users SET free_used = MAX(0, free_used - 1) WHERE id = ?",
                (user_id,),
            )

    def set_flags(
        self,
        user_id: str,
        *,
        unlimited: bool | None = None,
        is_admin: bool | None = None,
        note: str | None = None,
    ) -> None:
        """Пометки, которые ставит владелец сервиса руками."""
        fields: dict = {}
        if unlimited is not None:
            fields["unlimited"] = int(unlimited)
        if is_admin is not None:
            fields["is_admin"] = int(is_admin)
        if note is not None:
            fields["note"] = note
        if not fields:
            return
        assignments = ", ".join(f"{k} = ?" for k in fields)
        with self._connect() as conn:
            conn.execute(
                f"UPDATE users SET {assignments} WHERE id = ?", (*fields.values(), user_id)
            )

    def all_users(self, limit: int = 500) -> list[User]:
        """Все пользователи -- для консольных команд, свежие сверху."""
        with self._connect() as conn:
            rows = conn.execute(
                "SELECT * FROM users ORDER BY created_at DESC LIMIT ?", (limit,)
            ).fetchall()
        return [self._user_from_row(r) for r in rows]

    def users_page(self, query: str = "", offset: int = 0, limit: int = 50) -> dict:
        """
        Страница списка пользователей для админки.

        Раньше админка забирала всех разом, причём на каждого делался
        отдельный запрос, а чтобы показать число треков -- подгружались
        сами задания, до пятисот на человека. На десятке пользователей
        это незаметно, на тысяче -- тысячи запросов и полминуты ожидания
        ради одной страницы.

        Теперь всё считает база: счётчик треков берётся одной группировкой,
        а наружу отдаётся ровно одна страница. Порядок тоже осмысленный:
        сначала те, у кого есть доступ или треки, потом остальные --
        владельцу нужны живые люди, а не хвост из случайных заходов.
        """
        like = f"%{query.strip().lower()}%" if query.strip() else None
        where, params = "", []
        if like:
            # Ищем и по заметке: владелец подписывает друзей и
            # тестировщиков словами, а не идентификаторами, и искать
            # потом будет именно по словам.
            where = (" WHERE LOWER(COALESCE(u.email, '')) LIKE ?"
                     " OR LOWER(u.id) LIKE ?"
                     " OR LOWER(COALESCE(u.note, '')) LIKE ?")
            params = [like, like, like]

        with self._connect() as conn:
            total = conn.execute(
                f"SELECT COUNT(*) AS n FROM users u{where}", params
            ).fetchone()["n"]
            rows = conn.execute(
                "SELECT u.*, COALESCE(j.tracks, 0) AS tracks FROM users u"
                " LEFT JOIN (SELECT user_id, COUNT(*) AS tracks FROM jobs"
                "            WHERE json_extract(settings, '$.parent') IS NULL"
                "            GROUP BY user_id) j ON j.user_id = u.id"
                + where
                + " ORDER BY (u.unlimited = 1 OR COALESCE(u.paid_until, 0) > ?) DESC,"
                  " tracks DESC, u.created_at DESC"
                  " LIMIT ? OFFSET ?",
                (*params, time.time(), limit, offset),
            ).fetchall()

        return {
            "total": total,
            "offset": offset,
            "limit": limit,
            "users": [(self._user_from_row(r), r["tracks"]) for r in rows],
        }

    def _user_from_row(self, row) -> User:
        return User(
            id=row["id"],
            created_at=row["created_at"],
            free_used=row["free_used"],
            paid_until=row["paid_until"],
            email=row["email"],
            is_admin=bool(row["is_admin"]),
            unlimited=bool(row["unlimited"]),
            note=row["note"],
            credits=row["credits"],
            balance=row["balance"] if "balance" in row.keys() else 0.0,
            studio_credits=(row["studio_credits"] or 0) if "studio_credits" in row.keys() else 0,
            tier=(row["tier"] or "") if "tier" in row.keys() else "",
            password_hash=row["password_hash"] if "password_hash" in row.keys() else None,
            registered_at=row["registered_at"] if "registered_at" in row.keys() else None,
        )

    def stats(self) -> dict:
        """Сводка по сервису."""
        with self._connect() as conn:
            row = conn.execute(
                "SELECT"
                " (SELECT COUNT(*) FROM users) AS users,"
                " (SELECT COUNT(*) FROM users WHERE unlimited = 1) AS unlimited,"
                " (SELECT COUNT(*) FROM users WHERE paid_until > ?) AS paid,"
                " (SELECT COUNT(*) FROM jobs) AS jobs,"
                " (SELECT COUNT(*) FROM jobs WHERE status = 'error') AS failed,"
                " (SELECT COALESCE(SUM(amount), 0) FROM payments WHERE status = 'succeeded')"
                "   AS revenue,"
                " (SELECT COUNT(*) FROM tickets WHERE status = 'new') AS open_tickets",
                (time.time(),),
            ).fetchone()
        return dict(row)

    def extend_subscription(self, user_id: str, until: float, tier: str | None = None) -> None:
        with self._connect() as conn:
            if tier is None:
                conn.execute("UPDATE users SET paid_until = ? WHERE id = ?", (until, user_id))
            else:
                conn.execute("UPDATE users SET paid_until = ?, tier = ? WHERE id = ?", (until, tier, user_id))

    def grant_subscription_days(self, user_id: str, days: int, tier: str) -> float:
        """
        Продлить подписку на days от большего из (сейчас, остаток) -- в
        одном UPDATE, а не читая paid_until в Python и потом записывая
        отдельным запросом: между чтением и записью админский грант и
        пришедший в то же мгновение платёж (отдельный процесс или поток)
        читали бы один и тот же старый остаток и оба писали бы одно и то
        же "до", второй грант пропадал бы без следа вместо того, чтобы
        сложиться с первым.
        """
        now = time.time()
        with self._connect() as conn:
            row = conn.execute(
                "UPDATE users SET"
                " paid_until = MAX(COALESCE(paid_until, 0), ?) + ?,"
                " tier = CASE WHEN tier = 'studio_month' AND paid_until > ? THEN 'studio_month' ELSE ? END"
                " WHERE id = ?"
                " RETURNING paid_until",
                (now, days * 86400, now, tier, user_id),
            ).fetchone()
        return row["paid_until"] if row else now + days * 86400

    # ----------------------------------------------------------------- задания

    def create_job(self, user_id: str, filename: str, settings: dict) -> Job:
        job = Job(
            id=uuid.uuid4().hex,
            user_id=user_id,
            created_at=time.time(),
            filename=filename,
            status="queued",
            settings=settings,
        )
        with self._connect() as conn:
            conn.execute(
                "INSERT INTO jobs (id, user_id, created_at, filename, status, settings)"
                " VALUES (?, ?, ?, ?, ?, ?)",
                (job.id, user_id, job.created_at, filename, "queued", json.dumps(settings)),
            )
            # Тот же критерий, что у jobs_today (не Студия, не дочернее
            # задание табов) -- считается здесь и не стирается удалением.
            if "kind" not in settings and "parent" not in settings:
                conn.execute(
                    "INSERT INTO job_counts (user_id, created_at) VALUES (?, ?)",
                    (user_id, job.created_at),
                )
            if settings.get("kind") == "studio" and settings.get("mode") == "upload":
                conn.execute(
                    "INSERT INTO studio_upload_counts (user_id, created_at) VALUES (?, ?)",
                    (user_id, job.created_at),
                )
        return job

    def job(self, job_id: str) -> Job | None:
        with self._connect() as conn:
            row = conn.execute("SELECT * FROM jobs WHERE id = ?", (job_id,)).fetchone()
        if not row:
            return None
        return Job(
            id=row["id"],
            user_id=row["user_id"],
            created_at=row["created_at"],
            filename=row["filename"],
            status=row["status"],
            stage=row["stage"] or "",
            progress=float(row["progress"] or 0.0),
            error=row["error"],
            settings=json.loads(row["settings"] or "{}"),
            result=json.loads(row["result"]) if row["result"] else None,
            counted=bool(row["counted"]),
            charged_kind=row["charged_kind"],
            favorite=bool(row["favorite"]) if "favorite" in row.keys() else False,
        )

    def update_job(self, job_id: str, **fields) -> None:
        if not fields:
            return
        if "result" in fields and fields["result"] is not None:
            fields["result"] = json.dumps(fields["result"], ensure_ascii=False)
        if "settings" in fields and not isinstance(fields["settings"], str):
            fields["settings"] = json.dumps(fields["settings"] or {}, ensure_ascii=False)
        if "counted" in fields:
            fields["counted"] = int(bool(fields["counted"]))
        assignments = ", ".join(f"{key} = ?" for key in fields)
        with self._connect() as conn:
            conn.execute(
                f"UPDATE jobs SET {assignments} WHERE id = ?",
                (*fields.values(), job_id),
            )

    def child_jobs(self, parent_id: str) -> list[Job]:
        """
        Задания, порождённые разбором: табы по отдельным партиям.

        Связь хранится в настройках, а не отдельной колонкой -- так схема
        остаётся простой, а таких связей у задания всегда ровно одна.
        """
        with self._connect() as conn:
            rows = conn.execute(
                "SELECT id FROM jobs WHERE json_extract(settings, '$.parent') = ?"
                " ORDER BY created_at",
                (parent_id,),
            ).fetchall()
        return [j for j in (self.job(r["id"]) for r in rows) if j]

    def studio_file_analysis(self, user_id: str, studio_job_id: str, file: str) -> Job | None:
        """Уже запущенный (или готовый) разбор именно этого файла Студии --
        чтобы повторное «Табы» по тому же файлу не запускало и не оплачивало
        анализ ещё раз, а вернуло то, что уже есть (как и обещано в интерфейсе)."""
        with self._connect() as conn:
            row = conn.execute(
                "SELECT id FROM jobs WHERE user_id = ?"
                " AND json_extract(settings, '$.studio') = ?"
                " AND json_extract(settings, '$.studioFile') = ?"
                " AND status != 'error'"
                " ORDER BY created_at DESC LIMIT 1",
                (user_id, studio_job_id, file),
            ).fetchone()
        return self.job(row["id"]) if row else None

    def jobs_today(self, user_id: str) -> int:
        """Сколько разборов (не Студии) человек запустил за последние сутки.

        Считается по отдельному журналу (job_counts), а не по живым строкам
        jobs: удаление трека не должно снимать с лимита то, что уже было
        запущено -- иначе "загрузить -> получить аккорды -> удалить" обходит
        дневной лимит бесплатных разборов по кругу.
        """
        with self._connect() as conn:
            row = conn.execute(
                "SELECT COUNT(*) AS n FROM job_counts WHERE user_id = ? AND created_at > ?",
                (user_id, time.time() - 86400)).fetchone()
        return int(row["n"])

    def studio_uploads_today(self, user_id: str) -> int:
        """Сколько своих треков человек загрузил в Студию за сутки.

        Считается по journal (studio_upload_counts), а не по живым строкам
        jobs: загруженный трек обрабатывается (перекодируется ffmpeg) за
        секунды и становится "done", после чего его можно удалить -- без
        отдельного журнала "загрузить -> удалить" обходило бы
        UPLOADS_PER_DAY по кругу неограниченно.
        """
        with self._connect() as conn:
            row = conn.execute(
                "SELECT COUNT(*) AS n FROM studio_upload_counts WHERE user_id = ? AND created_at > ?",
                (user_id, time.time() - 86400)).fetchone()
        return int(row["n"])

    def root_jobs(self, user_id: str, limit: int = 60) -> list[Job]:
        """Только сами треки, без порождённых ими заданий на табы и без Студии."""
        with self._connect() as conn:
            rows = conn.execute(
                "SELECT id FROM jobs WHERE user_id = ?"
                " AND json_extract(settings, '$.parent') IS NULL"
                " AND json_extract(settings, '$.kind') IS NULL"
                " ORDER BY created_at DESC LIMIT ?",
                (user_id, limit),
            ).fetchall()
        return [j for j in (self.job(r["id"]) for r in rows) if j]

    def unfinished_studio_jobs(self) -> list[Job]:
        with self._connect() as conn:
            rows = conn.execute(
                "SELECT id FROM jobs WHERE json_extract(settings, '$.kind') = 'studio'"
                " AND status IN ('queued', 'running')"
            ).fetchall()
        return [j for j in (self.job(r["id"]) for r in rows) if j]

    def unfinished_jobs(self) -> list[Job]:
        """Разборы, разделения, текст и табы, застрявшие в очереди или в
        работе -- в отличие от Студии (unfinished_studio_jobs), это не
        задачи на удалённом GPU: сам расчёт идёт потоком внутри ЭТОГО
        процесса, и при его перезапуске (автодеплой перезапускает службу
        на каждый пуш, см. deploy/update.sh) этот поток просто убит вместе
        с процессом -- результата от него больше не будет, и такое
        задание нужно не доследить, а явно завершить."""
        with self._connect() as conn:
            rows = conn.execute(
                "SELECT id FROM jobs WHERE"
                " (json_extract(settings, '$.kind') IS NULL"
                "  OR json_extract(settings, '$.kind') <> 'studio')"
                " AND status IN ('queued', 'running')"
            ).fetchall()
        return [j for j in (self.job(r["id"]) for r in rows) if j]

    def add_voice(self, user_id: str, name: str, vocal_id: str, consent: dict) -> str:
        voice_id = uuid.uuid4().hex
        with self._connect() as conn:
            conn.execute("INSERT INTO voices (id, user_id, created_at, name, vocal_id, consent)"
                         " VALUES (?, ?, ?, ?, ?, ?)",
                         (voice_id, user_id, time.time(), name, vocal_id, json.dumps(consent)))
        return voice_id

    def get_or_create_share(self, token: str, job_id: str, file: str, user_id: str) -> dict:
        """Вернуть существующую ссылку на эту версию трека или завести новую.

        Одним запросом под одним соединением (не "посмотреть, потом
        вставить" из двух отдельных обращений к базе) -- иначе два
        одновременных запроса на "поделиться" одной версией (два окна,
        двойной клик) видят отсутствие строки оба и заводят два разных
        токена на один и тот же (job_id, file): уникальный индекс
        shares_job не даст вставить второй, но без INSERT OR IGNORE та
        вторая вставка упала бы ошибкой вместо того, чтобы вернуть уже
        существующую ссылку."""
        with self._connect() as conn:
            conn.execute(
                "INSERT OR IGNORE INTO shares (token, job_id, file, user_id, created_at) VALUES (?, ?, ?, ?, ?)",
                (token, job_id, file, user_id, time.time()))
            row = conn.execute("SELECT * FROM shares WHERE job_id = ? AND file = ?", (job_id, file)).fetchone()
        return dict(row)

    def studio_children(self, job_id: str) -> list[Job]:
        """Готовые задачи Студии, порождённые треком: партии, минус, ноты, темп."""
        with self._connect() as conn:
            rows = conn.execute(
                "SELECT id FROM jobs WHERE json_extract(settings, '$.from') = ?"
                " AND json_extract(settings, '$.kind') = 'studio' AND status = 'done' ORDER BY created_at",
                (job_id,)).fetchall()
        return [j for j in (self.job(r["id"]) for r in rows) if j]

    def get_or_create_gift(self, token: str, job_id: str, user_id: str, layout: dict) -> dict:
        """Ссылка «передать музыканту» на трек: та же, если уже есть (раскладку
        дорожек обновляем -- она могла поменяться)."""
        with self._connect() as conn:
            conn.execute("INSERT OR IGNORE INTO gifts (token, job_id, user_id, created_at, layout)"
                         " VALUES (?, ?, ?, ?, ?)", (token, job_id, user_id, time.time(), json.dumps(layout)))
            if layout:
                conn.execute("UPDATE gifts SET layout = ? WHERE job_id = ?", (json.dumps(layout), job_id))
            row = conn.execute("SELECT * FROM gifts WHERE job_id = ?", (job_id,)).fetchone()
        return {**dict(row), "layout": json.loads(row["layout"] or "{}")}

    def gift(self, token: str) -> dict | None:
        with self._connect() as conn:
            row = conn.execute("SELECT * FROM gifts WHERE token = ?", (token,)).fetchone()
        return {**dict(row), "layout": json.loads(row["layout"] or "{}")} if row else None

    def gift_taken(self, token: str, user_id: str) -> str:
        """Копия, которую этот человек уже получил по ссылке (её id), или ''."""
        with self._connect() as conn:
            row = conn.execute("SELECT job_id FROM gift_takes WHERE token = ? AND user_id = ?",
                               (token, user_id)).fetchone()
        return row["job_id"] if row else ""

    def claim_gift(self, token: str, user_id: str, job_id: str) -> bool:
        """Отметить получение; False -- этот человек уже получал (второй клик)."""
        with self._connect() as conn:
            return bool(conn.execute("INSERT OR IGNORE INTO gift_takes (token, user_id, job_id, created_at)"
                                     " VALUES (?, ?, ?, ?)", (token, user_id, job_id, time.time())).rowcount)

    def gift_count(self, token: str) -> int:
        with self._connect() as conn:
            return conn.execute("SELECT COUNT(*) FROM gift_takes WHERE token = ?", (token,)).fetchone()[0]

    def delete_gift(self, token: str, user_id: str) -> bool:
        with self._connect() as conn:
            return bool(conn.execute("DELETE FROM gifts WHERE token = ? AND user_id = ?",
                                     (token, user_id)).rowcount)

    def share(self, token: str) -> dict | None:
        with self._connect() as conn:
            row = conn.execute("SELECT * FROM shares WHERE token = ?", (token,)).fetchone()
        return dict(row) if row else None

    def count_play(self, token: str) -> None:
        with self._connect() as conn:
            conn.execute("UPDATE shares SET plays = plays + 1 WHERE token = ?", (token,))

    def delete_share(self, token: str, user_id: str) -> bool:
        with self._connect() as conn:
            return bool(conn.execute("DELETE FROM shares WHERE token = ? AND user_id = ?",
                                     (token, user_id)).rowcount)

    # Плейлист по ссылке (владелец, 31.10: «кинуть педагогу все мои песни
    # плейлистом»): ссылка -- на плейлист, а не на снимок, -- добавил трек, и
    # он уже есть по той же ссылке.
    def playlist_share_for(self, token: str, user_id: str, playlist_id: str) -> dict:
        with self._connect() as conn:
            conn.execute("INSERT OR IGNORE INTO playlist_shares (token, user_id, playlist_id, created_at)"
                         " VALUES (?, ?, ?, ?)", (token, user_id, playlist_id, time.time()))
            row = conn.execute("SELECT * FROM playlist_shares WHERE user_id = ? AND playlist_id = ?",
                               (user_id, playlist_id)).fetchone()
        return dict(row)

    def playlist_share(self, token: str) -> dict | None:
        with self._connect() as conn:
            row = conn.execute("SELECT * FROM playlist_shares WHERE token = ?", (token,)).fetchone()
        return dict(row) if row else None

    def count_playlist_play(self, token: str) -> None:
        with self._connect() as conn:
            conn.execute("UPDATE playlist_shares SET plays = plays + 1 WHERE token = ?", (token,))

    def delete_playlist_share(self, user_id: str, playlist_id: str) -> bool:
        with self._connect() as conn:
            return bool(conn.execute("DELETE FROM playlist_shares WHERE user_id = ? AND playlist_id = ?",
                                     (user_id, playlist_id)).rowcount)

    def voices(self, user_id: str) -> list[dict]:
        with self._connect() as conn:
            rows = conn.execute("SELECT id, name, vocal_id, created_at FROM voices WHERE user_id = ?"
                                " ORDER BY created_at", (user_id,)).fetchall()
        return [dict(r) for r in rows]

    def delete_voice(self, user_id: str, voice_id: str) -> bool:
        with self._connect() as conn:
            return bool(conn.execute("DELETE FROM voices WHERE id = ? AND user_id = ?",
                                     (voice_id, user_id)).rowcount)

    def gpu_usage(self, since: float) -> list[dict]:
        """Готовые задачи Студии с секундами GPU (себестоимость): модель,
        режим, сколько считал воркер и сколько ждал в очереди."""
        with self._connect() as conn:
            rows = conn.execute(
                "SELECT json_extract(settings, '$.engine') AS engine, json_extract(settings, '$.mode') AS mode,"
                " json_extract(settings, '$.input.variants') AS variants,"
                " json_extract(result, '$.gpuSeconds') AS gpu, json_extract(result, '$.waitSeconds') AS wait"
                " FROM jobs WHERE json_extract(settings, '$.kind') = 'studio' AND status = 'done'"
                " AND created_at >= ? AND json_extract(result, '$.gpuSeconds') > 0",
                (since,),
            ).fetchall()
        return [dict(r) for r in rows]

    def suno_usage(self, since: float) -> dict:
        """Песни Suno (GenAPI) за срок: сколько и почём -- рубли GenAPI."""
        with self._connect() as conn:
            row = conn.execute(
                "SELECT COUNT(*) AS n, COALESCE(SUM(json_extract(result, '$.genapiCost')), 0) AS rub FROM jobs"
                " WHERE json_extract(settings, '$.kind') = 'studio' AND json_extract(settings, '$.engine') = 'suno'"
                " AND status = 'done' AND created_at >= ?", (since,)).fetchone()
        return {"песен_за_30_дней": row["n"], "рублей_за_30_дней": row["rub"]}

    def studio_day(self, since: float) -> dict:
        """Студия за период -- для ежедневного отчёта владельцу (26.12):
        сколько задач, сколько упало и сколько из них из-за пустого счёта
        нейросети (тогда пользователь видит «пополняем счёт»). Только числа."""
        with self._connect() as conn:
            row = conn.execute(
                "SELECT COUNT(*) AS jobs,"
                " SUM(status = 'error') AS errors,"
                " SUM(status = 'error' AND error LIKE '%пополняем сч%') AS no_money,"
                " MAX(CASE WHEN status = 'error' AND error LIKE '%пополняем сч%' THEN created_at END) AS last_no_money"
                " FROM jobs WHERE json_extract(settings, '$.kind') = 'studio' AND created_at >= ?",
                (since,)).fetchone()
        return {"задач": row["jobs"] or 0, "ошибок": row["errors"] or 0,
                "нет_денег_нейросети": row["no_money"] or 0,
                "последний_раз_нет_денег": row["last_no_money"]}

    def suno_failures(self, limit: int = 5) -> list[dict]:
        """Последние отказы Suno (GenAPI): задача упала с ошибкой или ушла на
        свой движок, потому что Suno её не принял. Для проверки здоровья:
        когда, что за режим, номер запроса GenAPI (по нему проба забирает
        сырой ответ без новой оплаты) и что ответили. Без текста песни и
        без данных человека."""
        with self._connect() as conn:
            rows = conn.execute(
                "SELECT created_at, status, error,"
                " json_extract(settings, '$.mode') AS mode,"
                " json_extract(settings, '$.remote.id') AS rid,"
                " json_extract(settings, '$.fellBack') AS fell,"
                " json_extract(settings, '$.fellBackWhy') AS why"
                " FROM jobs WHERE json_extract(settings, '$.kind') = 'studio'"
                " AND ((json_extract(settings, '$.engine') = 'suno' AND status = 'error')"
                "      OR json_extract(settings, '$.fellBack') = 'suno')"
                " ORDER BY created_at DESC LIMIT ?", (limit,)).fetchall()
        return [{"когда": time.strftime("%d.%m %H:%M", time.localtime(r["created_at"])),
                 "режим": r["mode"], "запрос": r["rid"],
                 "итог": "ушла на свой движок" if r["fell"] == "suno" and r["status"] != "error" else "ошибка",
                 "ответ": ((r["why"] or r["error"] or "") if r["fell"] == "suno" else (r["error"] or ""))[:300]}
                for r in rows]

    def studio_jobs(self, user_id: str, limit: int = 400) -> list[Job]:
        """Задачи Студии: переделки, дописанные партии, разделения на GPU."""
        with self._connect() as conn:
            rows = conn.execute(
                "SELECT id FROM jobs WHERE user_id = ?"
                " AND json_extract(settings, '$.kind') = 'studio'"
                " ORDER BY created_at DESC LIMIT ?",
                (user_id, limit),
            ).fetchall()
        return [j for j in (self.job(r["id"]) for r in rows) if j]

    def user_jobs(self, user_id: str, limit: int = 30) -> list[Job]:
        with self._connect() as conn:
            rows = conn.execute(
                "SELECT id FROM jobs WHERE user_id = ? ORDER BY created_at DESC LIMIT ?",
                (user_id, limit),
            ).fetchall()
        return [j for j in (self.job(r["id"]) for r in rows) if j]

    def reference_jobs(self, limit: int = 2000) -> list[tuple[Job, str]]:
        """Все работы с хотя бы одним вставленным эталоном аккордов -- по
        ВСЕМ пользователям, а не только по одному (в отличие от user_jobs).

        Для админского свода (web/app.py::api_admin_benchmark): владельцу
        нужно видеть, какая модель впереди на реальных треках людей, а не
        только на его собственном калибровочном наборе. Почта идёт тут же
        join'ом, чтобы в своде было видно, не тянет ли итог один активный
        человек -- без неё строки было бы не отличить."""
        with self._connect() as conn:
            rows = conn.execute(
                "SELECT jobs.id AS id, users.email AS email FROM jobs"
                " JOIN users ON users.id = jobs.user_id"
                " WHERE json_extract(jobs.result, '$.reference') IS NOT NULL"
                " ORDER BY jobs.created_at DESC LIMIT ?",
                (limit,),
            ).fetchall()
        return [(job, row["email"]) for row in rows if (job := self.job(row["id"]))]

    # ---------------------------------------------------------------- платежи

    def create_payment(
        self, user_id: str, amount: float, provider_id: str | None, plan: str = "month"
    ) -> str:
        payment_id = uuid.uuid4().hex
        with self._connect() as conn:
            conn.execute(
                "INSERT INTO payments"
                " (id, user_id, created_at, amount, status, provider_id, plan)"
                " VALUES (?, ?, ?, ?, 'pending', ?, ?)",
                (payment_id, user_id, time.time(), amount, provider_id, plan),
            )
        return payment_id

    def payment_counts(self, since: float) -> dict:
        """Сколько платежей в каком статусе с момента since -- для мониторинга."""
        with self._connect() as conn:
            rows = conn.execute(
                "SELECT status, plan, COUNT(*) AS n FROM payments"
                " WHERE created_at >= ? GROUP BY status, plan",
                (since,),
            ).fetchall()
        return {f"{row['plan']}/{row['status']}": row["n"] for row in rows}

    def payments_since(self, since: float) -> list[dict]:
        """Платежи всех пользователей с момента since, новые сверху -- для отчёта."""
        with self._connect() as conn:
            rows = conn.execute(
                "SELECT p.created_at, p.amount, p.status, p.plan, p.commission,"
                "       p.user_id, u.email"
                " FROM payments p LEFT JOIN users u ON u.id = p.user_id"
                " WHERE p.created_at >= ? ORDER BY p.created_at DESC",
                (since,),
            ).fetchall()
        return [dict(row) for row in rows]

    def set_commission(self, payment_id: str, commission: float) -> None:
        with self._connect() as conn:
            conn.execute("UPDATE payments SET commission = ? WHERE id = ?",
                         (commission, payment_id))

    def user_payments(self, user_id: str, limit: int = 20) -> list[dict]:
        """Платежи человека, новые сверху -- чтобы он сам видел, дошли ли деньги."""
        with self._connect() as conn:
            rows = conn.execute(
                "SELECT created_at, amount, status, plan FROM payments"
                " WHERE user_id = ? ORDER BY created_at DESC LIMIT ?",
                (user_id, limit),
            ).fetchall()
        return [dict(row) for row in rows]

    def payment_by_provider(self, provider_id: str) -> dict | None:
        with self._connect() as conn:
            row = conn.execute(
                "SELECT * FROM payments WHERE provider_id = ?", (provider_id,)
            ).fetchone()
        return dict(row) if row else None

    def set_payment_status(self, payment_id: str, status: str) -> None:
        with self._connect() as conn:
            conn.execute(
                "UPDATE payments SET status = ? WHERE id = ?", (status, payment_id)
            )

    def mark_paid_once(self, payment_id: str) -> bool:
        """
        Пометить платёж оплаченным -- и сказать, случилось ли это ВПЕРВЫЕ.

        Платёжные сервисы повторяют уведомления: если ответ потерялся или
        пришёл не сразу, то же самое придёт ещё раз, и это нормально. А
        вот начислять по нему второй раз -- уже не нормально: за один
        платёж человек получил бы два трека или два месяца подписки.

        Проверка и пометка делаются одним запросом с условием на текущее
        состояние. Разнеси их на два -- и два одновременных уведомления
        оба увидели бы "ещё не оплачен" и оба начислили бы своё.
        """
        with self._connect() as conn:
            changed = conn.execute(
                "UPDATE payments SET status = 'succeeded'"
                " WHERE id = ? AND status <> 'succeeded'",
                (payment_id,),
            ).rowcount
        return bool(changed)
