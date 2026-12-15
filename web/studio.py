"""
Студия: обработка трека нейросетями на GPU-воркере в RunPod.

Три услуги:
  restyle -- переделать трек в другой стиль (ACE-Step cover), с текстом
             песни и «силой переделки»;
  enrich  -- дописать партию поверх трека (ACE-Step lego): барабаны, бас...;
  stems   -- разделить на 6 партий (цепочка Demucs htdemucs_ft + 6s на видеокарте).

Своей видеокарты у сервера нет, поэтому работу делает воркер на RunPod
(worker/ в корне репозитория). Воркер не знает никаких секретов сайта:
исходник он скачивает, а результат отдаёт по одноразовым подписанным
ссылкам, которые живут, пока идёт задача. Деньги списываются с баланса
при постановке задачи и возвращаются, если задача не удалась.
"""

from __future__ import annotations

import base64
import hashlib
import hmac
import json
import math
import os
import re
import shutil
import subprocess
import sys
import threading
import time
import urllib.error
import urllib.parse
import urllib.request
import uuid
from concurrent.futures import ThreadPoolExecutor
from dataclasses import dataclass
from pathlib import Path

from .storage import Storage

# Через посредника (deploy/runpod-proxy.js), если RunPod не пускает сервер
# напрямую (19.11: Cloudflare «Attention Required» на всё с адреса сервера)
RUNPOD_API = os.environ.get("NASLUX_RUNPOD_API", "https://api.runpod.ai/v2").rstrip("/")
RUNPOD_REST = os.environ.get("NASLUX_RUNPOD_REST", "https://rest.runpod.io/v1").rstrip("/")
GPU_BLOCK_PAUSE = 1800                 # после отказа Cloudflare полчаса не обещаем видеокарту
_gpu_blocked_until = 0.0
USER_AGENT = "naslux-studio/1.0 (+https://naslux.ru)"
WORKER_NAME = "naslux-worker"
POLL_SECONDS = 10
JOB_TIMEOUT = 45 * 60
# Видеокарты RunPod не нашлось за это время (задача так и стоит в очереди) --
# отменяем с возвратом денег, а не держим человека 45 минут на «90%» (29.10)
QUEUE_LIMIT = 12 * 60
# Сколько ждать ответа GenAPI (от создания задачи): обычно песня -- минута,
# 12 дорожек -- 4 минуты, WAV -- минута, суфлёр -- секунды. 29.10 12 дорожек
# висели у провайдера больше 25 минут -- дальше не ждём: дорожки -- запасным
# разделением (fallback_stems), остальное -- с возвратом денег
# 30.10: у провайдера очередь -- 12 дорожек пришли через 31 минуту, поэтому
# дорожки ждём до 40 минут (дальше -- запасное разделение)
HIT_TIMEOUT = {"stems": 40 * 60, "wav": 10 * 60, "karaoke": 6 * 60}
HIT_TIMEOUT_SONG = 15 * 60
LINK_TTL = 2 * 3600
MAX_SECONDS = 600


@dataclass(frozen=True)
class Service:
    title: str
    price: float


# Цены посчитаны от живых списаний Mureka 26.09 (курс ~100 ₽/$ с учётом
# комиссий): песня с нуля (mureka-9, 2 версии) -- $0.09 ≈ 9 ₽; переделка
# (remix, 2 версии) -- $0.40 ≈ 40 ₽; текст -- доли цента. Разделение на
# партии у Mureka -- $0.70 и всего 3 партии, поэтому оно остаётся на
# нашем Demucs (6 партий, ~0.5 ₽).
SERVICES = {
    "create": Service("Песня с нуля", 49.0),
    "restyle": Service("Переделка в другой стиль", 99.0),
    "enrich": Service("Дописать партию", 39.0),
    "stems": Service("Разделение на партии", 19.0),
    "extend": Service("Продлить песню", 29.0),
    # Новая нейросеть (GenAPI): каждое действие -- 17 ₽ себестоимости (пробы
    # 29.10). Кредит в пакетах -- ~2 ₽, налог и комиссия ~7,5%: без убытка
    # от 10 кредитов за действие; песня и продолжение -- по 15
    "continue": Service("Продолжить свою запись", 49.0),
    "stems12": Service("12 дорожек студийного качества", 49.0),
    "hitminus": Service("Минус и голос студийного качества", 29.0),
    "wav": Service("WAV для релиза", 29.0),
    "karaoke": Service("Суфлёр: текст в такт", 29.0),
    "voice": Service("Мой голос для песен", 49.0),
    # Свой голос через Suno (GenAPI voice_validate + voice_create): платят
    # один раз, за готовый голос; песни им -- по цене обычной песни
    "persona": Service("Свой голос для песен", 79.0),
    "stems_pro": Service("Глубокое разделение + MIDI", 149.0),
}

# Переделка в стиль на ACE-Step не дотягивает до качества, за которое
# можно брать деньги (живые пробы владельца: то каша, то почти один в один
# с оригиналом). Переделку делает Mureka (официальный API): на «Земле в
# иллюминаторе» она сменила инструменты, сохранив мелодию и гармонию, --
# а Suno ту же песню не пропустил вовсе. Без ключа Mureka переделка
# открыта только безлимитным -- на старом движке, для проб.
RESTYLE_OPEN = False
MUREKA_API = "https://api.mureka.ai"
MUREKA_UPLOAD_LIMIT = 10 * 1024 * 1024
MUREKA_MAX_SECONDS = 350       # remix принимает 10..350 с
MUREKA_STATES = {"preparing": "Готовим трек", "queued": "В очереди у Mureka",
                 "running": "Нейросеть переделывает трек", "streaming": "Дописываем версии"}

# Сколько генераций из пакета (billing.PLANS studio10/30) стоит услуга.
# Генерация в пакете -- 33-39 ₽; переделка стоит нам ~40 ₽, поэтому
# списывает три. Разделение дешёвое и идёт только с баланса.
# Цена в кредитах Студии (billing.PLANS): от себестоимости действия.
# Живые замеры (28.09): продление -- $0.03, песня «как в образце» -- $0.09 за две.
CREDIT_COST = {"create": 15, "restyle": 40, "keep": 20, "enrich": 5, "stems": 3, "extend": 10,
               "continue": 15, "stems12": 15, "hitminus": 10, "wav": 10, "karaoke": 10,
               "voice": 10, "stems_pro": 60, "persona": 30}  # глубокое разделение Mureka -- $0.70
# «Сохранить мой голос» (track/generate без вокала + сведение) дешевле обычной
# переделки (remix с двумя версиями) ровно вдвое -- вдвое же дешевле и с
# баланса: 49 ₽, а не полные 99. Раньше это отражалось только в кредитах
# (credit_cost), баланс всегда брал полную цену restyle -- кто платил
# balance-ом, переплачивал за ту же услугу вдвое против платящих пакетом.
KEEP_PRICE = 49.0


# Части песни по-русски -> метки, которые понимают нейросети. Люди пишут
# «[Куплет 1]», «Припев:» -- нейросети учились на [Verse], [Chorus]
RU_TAGS = [(r"пред[- ]?припев", "Pre-Chorus"), (r"куплет", "Verse"), (r"припев", "Chorus"),
           (r"бридж|переход", "Bridge"), (r"вступлени|интро", "Intro"), (r"проигрыш", "Interlude"),
           (r"соло", "Solo"), (r"концовк|кода|аутро|финал", "Outro")]


def english_tags(lyrics: str) -> str:
    out = []
    for line in (lyrics or "").splitlines():
        found = re.fullmatch(r"\s*\[?\s*([А-Яа-яЁё][А-Яа-яЁё -]*?)\s*(\d*)\s*(?::\s*([^\]]*))?\]?\s*:?\s*", line)
        bracketed = line.strip().startswith("[") and line.strip().endswith("]")
        tag = None
        if found and (bracketed or line.strip().endswith(":") or len(line.strip()) < 16):
            word = found.group(1).lower()
            tag = next((name for pattern, name in RU_TAGS if re.match(pattern, word)), None)
        if tag:
            number = f" {found.group(2)}" if found.group(2) else ""
            detail = f": {found.group(3).strip()}" if found.group(3) and found.group(3).strip() else ""
            out.append(f"[{tag}{number}{detail}]")
        else:
            out.append(line)
    return "\n".join(out)


# Стиль по-русски -> английские музыкальные теги. YuE2 учили на английских
# и китайских описаниях: «ню-метал, тяжёлые гитары» она почти не понимает и
# поёт что-то усреднённое (кавер владельца 06.10 вышел «как оригинал»).
# Сначала длинные фразы, потом слова; латиница остаётся как есть.
STYLE_RU = [
    # сленг музыкантов и звукорежиссёров -- раньше общих слов
    ("рэп кор", "rapcore"), ("рэп-кор", "rapcore"), ("рэпкор", "rapcore"), ("хардкор", "hardcore"),
    ("дроп гитар", "drop-tuned guitars"), ("дроп-гитар", "drop-tuned guitars"), ("дроп строй", "drop tuning"),
    ("дроп", "drop"), ("пониженн строй", "downtuned"), ("низк строй", "downtuned"),
    ("расщеплен", "vocal fry screams"), ("фрай", "vocal fry"), ("экстрим вокал", "extreme vocals"),
    ("чист вокал", "clean vocals"), ("речитатив", "rap verses"), ("бэк-вокал", "backing vocals"), ("бэк вокал", "backing vocals"),
    ("бочк", "kick"), ("малый барабан", "snare"), ("тарелк", "cymbals"), ("хай-хэт", "hi-hats"),
    ("хэт", "hi-hats"), ("бласт", "blast beats"), ("двойн бочк", "double kick"), ("кардан", "double kick"),
    ("сэмпл", "samples"), ("семпл", "samples"), ("лупы", "loops"), ("саб-бас", "sub bass"), ("саббас", "sub bass"),
    ("вертушк", "turntable scratches"), ("диджей", "dj scratches"), ("скримо", "screamo"), ("эмо", "emo"),
    ("ню-метал", "nu metal"), ("ню метал", "nu metal"), ("хэви-метал", "heavy metal"), ("хеви-метал", "heavy metal"),
    ("хэви метал", "heavy metal"), ("дэт-метал", "death metal"), ("блэк-метал", "black metal"),
    ("металкор", "metalcore"), ("дэткор", "deathcore"), ("пост-рок", "post-rock"), ("поп-рок", "pop rock"),
    ("панк-рок", "punk rock"), ("поп-панк", "pop punk"), ("инди-рок", "indie rock"), ("инди", "indie"),
    ("альтернатив", "alternative"), ("хард-рок", "hard rock"), ("хард рок", "hard rock"), ("рок-н-ролл", "rock and roll"),
    ("хип-хоп", "hip hop"), ("хип хоп", "hip hop"), ("рэп", "rap"), ("трэп", "trap"), ("дрилл", "drill"),
    ("драм-н-бейс", "drum and bass"), ("драм н бейс", "drum and bass"), ("дабстеп", "dubstep"),
    ("хаус", "house"), ("техно", "techno"), ("транс", "trance"), ("синтвейв", "synthwave"), ("синти-поп", "synth pop"),
    ("электрогитар", "electric guitars"), ("электроник", "electronic"), ("электро", "electro"), ("эмбиент", "ambient"), ("лоу-фай", "lo-fi"), ("лофай", "lo-fi"),
    ("фанк", "funk"), ("соул", "soul"), ("ритм-н-блюз", "r&b"), ("эрнби", "r&b"), ("диско", "disco"),
    ("джаз", "jazz"), ("блюз", "blues"), ("кантри", "country"), ("фолк", "folk"), ("регги", "reggae"),
    ("шансон", "russian chanson"), ("романс", "romance ballad"), ("бардовск", "acoustic singer-songwriter"),
    ("классическ", "classical"), ("оркестр", "orchestral"), ("киномузык", "cinematic"), ("эпичн", "epic"),
    ("баллад", "ballad"), ("поп", "pop"), ("рок", "rock"), ("метал", "metal"), ("панк", "punk"), ("гранж", "grunge"),
    ("семиструн", "7-string"), ("акустическ гитар", "acoustic guitar"),
    ("акустик", "acoustic"), ("тяжёл гитар", "heavy guitars"), ("тяжел гитар", "heavy guitars"),
    ("перегруж", "overdriven"), ("дисторш", "distorted"), ("искаж", "distorted"), ("гитар", "guitars"),
    ("бас-гитар", "bass guitar"), ("бас", "bass"), ("барабан", "drums"), ("ударн", "drums"),
    ("фортепиан", "piano"), ("пианино", "piano"), ("рояль", "grand piano"), ("клавиш", "keys"),
    ("синтезатор", "synthesizer"), ("синт", "synth"), ("скрипк", "violin"), ("струнн", "strings"),
    ("виолончел", "cello"), ("саксофон", "saxophone"), ("труб", "trumpet"), ("духов", "brass"),
    ("аккордеон", "accordion"), ("баян", "accordion"), ("флейт", "flute"), ("скретч", "scratches"),
    ("мужск вокал", "male vocals"), ("мужской голос", "male vocals"), ("женск вокал", "female vocals"),
    ("женский голос", "female vocals"), ("дуэт", "duet"), ("хор", "choir"), ("скрим", "screams"),
    ("гроул", "growls"), ("шёпот", "whisper"), ("шепот", "whisper"), ("мощн вокал", "powerful vocals"),
    ("вокал", "vocals"), ("голос", "vocals"),
    ("агрессивн", "aggressive"), ("мрачн", "dark"), ("тёмн", "dark"), ("темн", "dark"), ("грустн", "sad"),
    ("печальн", "melancholic"), ("меланхол", "melancholic"), ("весёл", "happy"), ("весел", "happy"),
    ("радостн", "joyful"), ("романтичн", "romantic"), ("лиричн", "lyrical"), ("нежн", "gentle"),
    ("мягк", "soft"), ("спокойн", "calm"), ("энергичн", "energetic"), ("драйв", "driving"), ("мощн", "powerful"),
    ("тяжёл", "heavy"), ("тяжел", "heavy"), ("жёстк", "hard"), ("жестк", "hard"), ("лёгк", "light"), ("легк", "light"),
    ("танцевальн", "danceable"), ("ностальг", "nostalgic"), ("атмосферн", "atmospheric"), ("гимн", "anthemic"),
    ("быстр", "fast tempo"), ("медленн", "slow tempo"), ("средн темп", "mid tempo"),
    ("мелодичн", "melodic"), ("рифф", "riffs"), ("соло", "solo"), ("брейкдаун", "breakdown"),
    ("куплет", "verses"), ("припев", "chorus"),
    ("80-х", "80s"), ("90-х", "90s"), ("2000-х", "2000s"), ("ретро", "retro"), ("русск", "russian"),
]


# Стиль, дописанный ИИ (кнопка «С ИИ» в Студии): к русскому описанию для
# человека модель сразу даёт английские теги для YuE2 -- они точнее словаря
# выше. Запоминаем по тексту стиля (файл в папке данных: переживает перезапуск).
_style_tags: dict[str, str] | None = None
_style_lock = threading.Lock()


def _style_tags_path() -> str:
    return os.path.join(os.environ.get("MIDI2TAB_DATA", "data"), "style_tags.json")


def _style_key(style: str) -> str:
    return re.sub(r"\s+", " ", (style or "").strip().lower())


def remember_style_tags(style: str, tags: str) -> None:
    global _style_tags
    if not style.strip() or not tags.strip():
        return
    with _style_lock:
        if _style_tags is None:
            _style_tags = _load_style_tags()
        _style_tags[_style_key(style)] = tags.strip()[:500]
        while len(_style_tags) > 3000:              # самые старые -- прочь
            _style_tags.pop(next(iter(_style_tags)))
        try:
            os.makedirs(os.path.dirname(_style_tags_path()) or ".", exist_ok=True)
            tmp = _style_tags_path() + ".tmp"
            with open(tmp, "w", encoding="utf-8") as f:
                json.dump(_style_tags, f, ensure_ascii=False)
            os.replace(tmp, _style_tags_path())
        except OSError:
            pass                                    # не записали -- останется в памяти


def _load_style_tags() -> dict[str, str]:
    try:
        with open(_style_tags_path(), encoding="utf-8") as f:
            data = json.load(f)
        return data if isinstance(data, dict) else {}
    except (OSError, ValueError):
        return {}


def remembered_style_tags(style: str) -> str:
    global _style_tags
    with _style_lock:
        if _style_tags is None:
            _style_tags = _load_style_tags()
        return _style_tags.get(_style_key(style), "")


def english_style(style: str) -> str:
    """Описание стиля -> английские теги для YuE2: стиль, дописанный ИИ, --
    его тегами; иначе известные русские музыкальные слова переводятся,
    латиница остаётся, прочая кириллица отбрасывается (её модель всё равно
    не поймёт)."""
    text = (style or "").strip()
    if not re.search(r"[А-Яа-яЁё]", text):
        return text
    remembered = remembered_style_tags(text)
    if remembered:
        return remembered
    tags = []
    for chunk in re.split(r"[,;.\n]+", text.lower()):
        chunk = chunk.strip()
        if not chunk:
            continue
        found = []
        for ru, en in STYLE_RU:
            # фраза из нескольких основ: все основы должны встретиться по порядку
            pattern = r"\b" + r"[а-яё-]*\s+".join(map(re.escape, ru.split())) + r"[а-яё-]*"
            if re.search(pattern, chunk):
                found.append((re.search(pattern, chunk).start(), en))
                chunk = re.sub(pattern, " ", chunk)
        found.sort()
        latin = re.findall(r"[a-z0-9][a-z0-9&'+\- ]*[a-z0-9]|[a-z0-9]", chunk)
        words = [en for _, en in found] + [w.strip() for w in latin if w.strip()]
        if words:
            tags.append(" ".join(dict.fromkeys(words)))
    return ", ".join(dict.fromkeys(tags))[:500] or text


def own_voice_public() -> bool:
    """«Свой голос» (Suno, web/voice.py) для всех, кто вошёл в аккаунт
    (владелец, 07.12: «делай всё, что можешь»). NASLUX_VOICE_PUBLIC=0 --
    снова только проба владельца."""
    from . import genapi
    return genapi.ready() and os.environ.get("NASLUX_VOICE_PUBLIC", "1") == "1"


def voice_clone_open() -> bool:
    """Клон голоса Mureka на нашем тарифе API не включён (ответ 429 «exceeded
    your current quota» при деньгах на счёте) -- включается переменной, когда
    Mureka откроет song/vocal-clone."""
    return os.environ.get("NASLUX_VOICE_CLONE", "") == "1"


# Кавер на YuE2 стоит нам столько же, сколько песня с нуля (~6-13 ₽ за две
# версии), а не 40 ₽, как на Mureka: пока каверы делает YuE2 -- 15 кредитов
# и 49 ₽ с баланса. Вернётся Mureka -- вернутся и прежние цены.
YUE2_COST = {"restyle": 15}
YUE2_PRICE = {"restyle": 49.0}


def credit_cost(mode: str, keep_vocals: bool = False) -> int:
    if mode == "restyle" and keep_vocals:
        return CREDIT_COST["keep"]
    if mode in YUE2_COST and yue2_public():
        return YUE2_COST[mode]
    return CREDIT_COST.get(mode, 0)


def service(mode: str, keep_vocals: bool = False) -> Service:
    """Услуга с ценой с баланса -- той, что действует сейчас."""
    base = SERVICES[mode]
    if mode == "restyle" and keep_vocals:
        return Service(base.title, KEEP_PRICE)
    if mode in YUE2_PRICE and yue2_public():
        return Service(base.title, YUE2_PRICE[mode])
    return base
MUREKA_SONG_MODEL = "mureka-9"
KEEP_VARIANTS = 2  # аранжировок под голос оригинала за одну переделку
# Голос: у song/generate есть параметр gender (male/female); дуэта в нём нет,
# его, как и голос для переделки (у remix параметра нет), просим в описании.
VOICES = {"": ("Любой", ""), "male": ("Мужской", "male vocals"),
          "female": ("Женский", "female vocals"),
          "duet": ("Дуэт", "duet, male and female vocals")}   # $0.045 за версию; auto может взять дорогую 9.5
LYRICS_PER_DAY = 30              # бесплатное сочинение текста -- с ограничением
GENAPI_LYRICS_PER_DAY = 6        # запасной текст через GenAPI -- 17 ₽ за раз, поэтому строже

# Готовые стили -- подсказки для нейросети на английском: так её учили.
PRESETS = {
    "numetal": ("Nu-metal", "nu metal, heavy downtuned 7-string guitars, aggressive drums, "
                "distorted bass, powerful male vocals, Linkin Park, Korn style"),
    "rock": ("Рок", "alternative rock, overdriven electric guitars, live drums, bass, "
             "energetic vocals"),
    "metalcore": ("Металкор", "metalcore, breakdowns, double bass drums, heavy riffs, "
                  "screamed and clean vocals"),
    "poppunk": ("Поп-панк", "pop punk, fast drums, bright distorted guitars, catchy vocals"),
    "acoustic": ("Акустика", "acoustic guitar, soft percussion, warm intimate vocals, unplugged"),
    "synthwave": ("Синтвейв", "synthwave, 80s analog synths, gated reverb drums, retro"),
    "lofi": ("Lo-fi", "lo-fi hip hop, dusty drums, mellow keys, vinyl crackle, chill"),
    "orchestral": ("Оркестр", "epic orchestral, strings, brass, choir, cinematic drums"),
}

TRACKS = {
    "drums": "Барабаны", "bass": "Бас", "guitar": "Гитара", "keyboard": "Клавиши",
    "strings": "Струнные", "synth": "Синтезатор", "percussion": "Перкуссия",
    "brass": "Духовые", "backing_vocals": "Бэк-вокал",
}

STEM_LABELS = {
    "vocals": "Вокал", "guitar": "Гитара", "bass": "Бас", "drums": "Барабаны",
    "piano": "Клавиши", "other": "Остальное",
    # Глубокое разделение Mureka (audio-separation-2): до 12 партий
    "vocal": "Вокал", "flute": "Флейта", "fx": "Эффекты", "strings": "Струнные",
    "synth": "Синтезатор", "keyboard": "Клавишные", "brass": "Духовые",
    "woodwinds": "Деревянные духовые", "brass_and_woodwinds": "Духовые", "instrumental": "Минус",
    # 12 дорожек новой нейросети
    "backing_vocals": "Бэк-вокал", "percussion": "Перкуссия",
}
# Подписи дорожек новой нейросети (GenAPI, label «…Url») -> наши имена файлов
HIT_STEMS = {"vocalUrl": "vocal", "backingVocalsUrl": "backing_vocals", "drumsUrl": "drums", "bassUrl": "bass",
             "guitarUrl": "guitar", "keyboardUrl": "keyboard", "percussionUrl": "percussion",
             "stringsUrl": "strings", "synthUrl": "synth", "fxUrl": "fx", "brassUrl": "brass",
             "woodwindsUrl": "woodwinds", "instrumentalUrl": "instrumental"}


def missing_stems(settings: dict, result: dict) -> list[str]:
    """Каких из 12 дорожек нейросети нет в разделении: она прислала их
    пустыми (инструмента в песне нет), сайт их не показывает (15.12: «в
    Naslux 9 дорожек, а в GenAPI 12»)."""
    if settings.get("mode") != "stems" or settings.get("parts") == "minus" or not result.get("pro"):
        return []
    have = {os.path.splitext(f.get("name", ""))[0] for f in result.get("files") or []}
    return [STEM_LABELS.get(stem, stem) for stem in HIT_STEMS.values()
            if stem != "instrumental" and stem not in have]


STATES = {
    "IN_QUEUE": "Ждём свободную видеокарту",
    "IN_PROGRESS": "Нейросеть работает",
}


def call(method: str, url: str, body: dict | None = None, timeout: int = 60) -> dict:
    """Запрос к RunPod. Только стандартная библиотека: на сервере сайта
    нет лишних пакетов, и ради пары запросов их ставить не стоит."""
    data = json.dumps(body).encode() if body is not None else None
    # Свой User-Agent обязателен: перед API RunPod стоит Cloudflare, и
    # стандартный «Python-urllib/3.x» он отбивает с 403 «error code: 1010»
    # (так и сломалось на первом живом запуске с сайта).
    request = urllib.request.Request(url, data=data, method=method, headers={
        "Authorization": f"Bearer {api_key()}", "Content-Type": "application/json",
        "User-Agent": USER_AGENT})
    global _gpu_blocked_until
    try:
        with urllib.request.urlopen(request, timeout=timeout) as response:
            raw = response.read()
    except urllib.error.HTTPError as error:
        detail = short_error(error.read()[:2000].decode(errors='replace'))
        if error.code == 403 and ("Cloudflare" in detail or "Attention Required" in detail):
            # 19.11: защита RunPod не пускает сервер -- человеку без «Cloudflare»,
            # а Студия полчаса не предлагает того, что требует видеокарты
            _gpu_blocked_until = time.time() + GPU_BLOCK_PAUSE
            raise RuntimeError(GPU_BLOCKED) from error
        raise RuntimeError(f"RunPod ответил {error.code}: {detail}") from error
    except (urllib.error.URLError, TimeoutError) as error:
        # человеку -- без «urlopen error [Errno -2]» (17.11)
        raise RuntimeError("сервис обработки временно не отвечает — попробуйте через несколько минут") from error
    _gpu_blocked_until = 0.0
    return json.loads(raw or b"{}")


GPU_BLOCKED = "видеокарта сейчас недоступна — сервис не пускает наш сервер, попробуйте позже"


def gpu_blocked() -> bool:
    """Недавно RunPod (его Cloudflare) отказал серверу -- видеокарту не обещаем."""
    return time.time() < _gpu_blocked_until


def api_key() -> str:
    return os.environ.get("RUNPOD_API_KEY", "")


def cpu_stems_ok() -> bool:
    """Можно ли делить дорожки на процессоре сервера (Demucs установлен и
    не выключено: NASLUX_CPU_STEMS=0)."""
    if os.environ.get("NASLUX_CPU_STEMS", "1") == "0":
        return False
    from midi2tab import separate
    return separate.available()[0]


def cpu_stems_forced() -> bool:
    """NASLUX_CPU_STEMS=always -- не ждать видеокарту вовсе (RunPod недоступен надолго)."""
    return os.environ.get("NASLUX_CPU_STEMS", "1") == "always" and cpu_stems_ok()


def runpod_key_check() -> str:
    """Подходит ли ключ RunPod с сервера для запуска задач, а не только для
    чтения: отмена несуществующей задачи -- запись, которая ничего не меняет.
    12.11 на новом сервере стоял ключ «только чтение»: health отвечал, а
    разделение падало с 401."""
    if not api_key():
        return "ключа нет"
    try:
        call("POST", f"{RUNPOD_API}/{endpoint_id()}/cancel/naslux-key-check", {}, timeout=20)
    except RuntimeError as error:
        text = str(error)
        if "Cloudflare" in text or "Attention Required" in text or text == GPU_BLOCKED:
            # 19.11: защита Cloudflare у RunPod отклоняла сам проверочный запрос --
            # о ключе это ничего не говорит
            return "не проверен: защита Cloudflare у RunPod отклонила проверочный запрос"
        if "ответил 401" in text or "ответил 403" in text:
            return ("не подходит: " + text[:80] + " -- нужен ключ с правами Read/Write "
                    "(или All), без ограничения по эндпоинтам")
        if "ответил 404" in text or "ответил 400" in text:
            return "работает"
        return "не проверен: " + text[:120]
    except (OSError, ValueError) as error:
        return f"не проверен: {type(error).__name__}"
    return "работает"


def mureka_key() -> str:
    return os.environ.get("MUREKA_API_KEY", "")


# Деньги на счету Mureka кончились -- сайт не ломается: деньги за задачу
# возвращаются, генерация показана «временно недоступной» (или, если
# включено ace_fallback, уходит на свой ACE-Step), остальная Студия
# работает. Через полчаса Mureka пробуется снова: пополнили счёт -- всё
# вернулось само.
MUREKA_RECHECK = 30 * 60
_mureka_broke = {"at": 0.0, "why": "", "file": ""}


class JobCancelled(Exception):
    """Задачу остановили по кнопке «Остановить» (StudioRunner.cancel)."""


class MurekaNoMoney(RuntimeError):
    """Mureka отказала из-за денег на счёте, а не из-за очереди."""


# 08.10: у Mureka кончились деньги, ждём ответа по пополнению. Пока Mureka
# выключена явно (а не до первого отказа): сразу YuE2 для всех, функции
# только Mureka скрыты. Вернуть Mureka: MUREKA_OFF_DEFAULT = "0" (или
# NASLUX_MUREKA_OFF=0 в окружении сервера).
MUREKA_OFF_DEFAULT = "1"


def mureka_broke() -> bool:
    if os.environ.get("NASLUX_MUREKA_OFF", MUREKA_OFF_DEFAULT) == "1":
        return True
    if not _mureka_broke["at"] and _mureka_broke["file"]:
        try:
            with open(_mureka_broke["file"]) as f:
                _mureka_broke.update({k: v for k, v in json.load(f).items() if k in ("at", "why")})
        except (OSError, ValueError):
            _mureka_broke["at"] = -1.0          # файла нет -- не читать его каждый раз
    return time.time() - max(_mureka_broke["at"], 0) < MUREKA_RECHECK


def mark_mureka_broke(why: str) -> None:
    _mureka_broke.update(at=time.time(), why=why[:300])
    print(f"[mureka] кончились деньги, переходим на ACE-Step: {why[:200]}", file=sys.stderr, flush=True)
    if _mureka_broke["file"]:
        try:
            with open(_mureka_broke["file"], "w") as f:
                json.dump({"at": _mureka_broke["at"], "why": _mureka_broke["why"]}, f)
        except OSError:
            pass


def mark_mureka_ok() -> None:
    if _mureka_broke["at"] > 0:
        _mureka_broke["at"] = 0.0
        if _mureka_broke["file"]:
            try:
                os.remove(_mureka_broke["file"])
            except OSError:
                pass


def ace_fallback() -> bool:
    """Подменять Mureka своим ACE-Step, когда у неё нет денег. Выключено:
    владелец послушал песни с нуля на ACE-Step (05.10) -- «сбился такт»,
    «хуже Mureka и намного хуже Suno»; переделку на нём он забраковал ещё
    раньше. Продавать такое за ту же цену нельзя -- услуга честно
    «временно недоступна». NASLUX_ACE_FALLBACK=1 включает подмену."""
    return bool(api_key()) and os.environ.get("NASLUX_ACE_FALLBACK", "0") == "1"


def ace_create_open() -> bool:
    """Песни с нуля на ACE-Step (text2music) -- только если включена подмена."""
    return ace_fallback()


def lyrics_open() -> bool:
    """Сочинение текста (Mureka lyrics/generate, доли цента) -- отдельно от
    выключателя песен: 12.10 песни Mureka выключены до пополнения, а тексты
    на остатке баланса (33 цента) сочиняются -- проверено живым запросом."""
    from . import genapi, llm   # ИИ-шлюз Beget пишет тексты; запасные -- GenAPI и Mureka
    return (llm.ready() or genapi.ready() or bool(mureka_key())) and os.environ.get("NASLUX_LYRICS", "1") == "1"


def create_open() -> bool:
    """Песни с нуля доступны. Suno через GenAPI -- тоже (13.11: на новом
    сервере нет ключа Mureka, и Студия писала «песни с нуля скоро появятся»,
    хотя GenAPI работал)."""
    return restyle_engine() == "mureka" or ace_create_open() or yue2_public() or suno_public()


def restyle_engine() -> str:
    """Переделка и песни с нуля -- Mureka, если на сервере есть её ключ.

    NASLUX_RESTYLE_ENGINE=runpod возвращает переделку на ACE-Step (для
    проб). С российского сервера Mureka напрямую не отвечает (403 «Service
    unavailable»), поэтому запросы к ней идут через ретранслятор на RunPod
    (relay/) -- см. use_relay()."""
    wanted = os.environ.get("NASLUX_RESTYLE_ENGINE", "mureka").strip().lower()
    return "mureka" if wanted == "mureka" and mureka_key() and not mureka_broke() else "runpod"


def use_relay() -> bool:
    """Ходить к Mureka через ретранслятор (по умолчанию -- если есть RunPod)."""
    return bool(api_key()) and os.environ.get("NASLUX_MUREKA_DIRECT", "") != "1"


RELAY_NAME = "naslux-relay"
_relay_cache: dict[str, str] = {}


def relay_endpoint_id() -> str:
    configured = os.environ.get("NASLUX_RELAY_ENDPOINT", "")
    if configured:
        return configured
    if "id" not in _relay_cache:
        found = [e for e in call("GET", f"{RUNPOD_REST}/endpoints")
                 if e.get("name", "").startswith(RELAY_NAME)]
        if not found:
            raise RuntimeError(f"На RunPod нет ретранслятора {RELAY_NAME}")
        _relay_cache["id"] = found[0]["id"]
    return _relay_cache["id"]


COVER_NAME = "naslux-cover"
COVER_TRIES = 3  # обложек по кнопке на один трек
_cover_cache: dict[str, str] = {}


def cover_endpoint_id() -> str:
    configured = os.environ.get("NASLUX_COVER_ENDPOINT", "")
    if configured:
        return configured
    if "id" not in _cover_cache:
        found = [e for e in call("GET", f"{RUNPOD_REST}/endpoints")
                 if e.get("name", "").startswith(COVER_NAME)]
        if not found:
            raise RuntimeError(f"На RunPod нет эндпоинта {COVER_NAME}")
        _cover_cache["id"] = found[0]["id"]
    return _cover_cache["id"]


def make_cover(task_input: dict, title: str, lyrics: str, style: str, seed: int) -> bool:
    """Обложка к песне (cover/handler.py на RunPod): cover.jpg приходит в папку
    задачи по ссылке загрузки. Обложка -- украшение: любая ошибка -> False,
    песня от этого не страдает."""
    if not api_key() or not task_input.get("upload_url") \
            or os.environ.get("NASLUX_COVERS", "1") == "0":
        return False
    # Арт-директор -- Claude через ИИ-шлюз: описание картинки по смыслу песни
    # (сюжет, настроение, цвета, стиль). Нет шлюза или не вышло -- как раньше:
    # обработчик сам соберёт описание из названия и первых строк
    art = ""
    from . import llm
    if llm.ready():
        try:
            art = llm.cover_prompt(title, lyrics, style)
        except RuntimeError as error:
            llm.note_error("обложка", error)
    try:
        endpoint = cover_endpoint_id()
        # описание идёт и полем prompt (новый обработчик), и вместо названия
        # (прежний: латиницу он не переводит и кладёт в начало описания)
        job = call("POST", f"{RUNPOD_API}/{endpoint}/runsync", {"input": {
            "title": art or title[:120], "lyrics": "" if art else lyrics[:1500],
            "style": "" if art else style[:200], "prompt": art, "seed": seed,
            "upload_url": task_input["upload_url"]}}, timeout=180)
        started = time.time()
        while job.get("status") in ("IN_QUEUE", "IN_PROGRESS") and time.time() - started < 600:
            time.sleep(5)
            job = call("GET", f"{RUNPOD_API}/{endpoint}/status/{job['id']}")
        return bool((job.get("output") or {}).get("ok"))
    except Exception as error:  # noqa: BLE001
        print(f"обложка не получилась: {error}", file=sys.stderr, flush=True)
        _cover_cache.pop("id", None)
        return False


def relay_run(task: dict, timeout: int = 900) -> dict:
    """Операция ретранслятора: runsync, а если не успел -- опрос статуса."""
    endpoint = relay_endpoint_id()
    started = time.time()
    try:
        job = call("POST", f"{RUNPOD_API}/{endpoint}/runsync", {"input": task}, timeout=180)
    except RuntimeError as error:
        # Ретранслятор пересоздали -- у него новый id: забыть старый и найти заново.
        if "ответил 404" not in str(error) or "id" not in _relay_cache:
            raise
        _relay_cache.pop("id", None)
        endpoint = relay_endpoint_id()
        job = call("POST", f"{RUNPOD_API}/{endpoint}/runsync", {"input": task}, timeout=180)
    while job.get("status") in ("IN_QUEUE", "IN_PROGRESS"):
        if time.time() - started > timeout:
            raise RuntimeError("ретранслятор не ответил вовремя")
        time.sleep(3)
        job = call("GET", f"{RUNPOD_API}/{endpoint}/status/{job['id']}")
    if job.get("status") != "COMPLETED":
        raise RuntimeError(f"ретранслятор: {job.get('status')} {short_error(str(job.get('error')))}")
    return job.get("output") or {}


def runpod_restyle_recipe(audio_influence: float, melody: float) -> dict:
    """Рецепт переделки на RunPod поверх умолчаний воркера (поле raw).

    Живые пробы владельца на we_angel: с подмешиванием исходного звука
    (cover_noise_strength, «удержание мелодии») новые инструменты звучали
    поверх оригинала; без него -- как переписанные партии, и лучшей
    вышла версия с силой исходника 0.5 (nomix_v2). Поэтому удержание по
    умолчанию 0, а человек может добавить его сам (0..0.25) -- ближе к
    мелодии ценой того самого наложения."""
    return {"raw": {"audio_cover_strength": round(max(0.1, audio_influence), 3),
                    "cover_noise_strength": round(0.25 * melody, 3)}}


def restyle_open() -> bool:
    # Пока Mureka без денег -- переделка на ACE-Step открыта всем: лучше
    # чуть проще звук, чем закрытая услуга
    return restyle_engine() == "mureka" or RESTYLE_OPEN or yue2_public() or (
        bool(mureka_key()) and mureka_broke() and ace_fallback())


def short_error(detail: str) -> str:
    """Ответ сервиса -- в короткую строку: вместо HTML-страницы её заголовок."""
    if "<html" in detail.lower() or "<!doctype" in detail.lower():
        title = re.search(r"<title>(.*?)</title>", detail, re.I | re.S)
        return f"страница «{title.group(1).strip()}»" if title else "HTML-страница вместо ответа"
    return detail[:300]


def available() -> tuple[bool, str]:
    if not api_key() and not mureka_key():
        return False, "Студия ещё не подключена: нет ключа RunPod на сервере"
    return True, ""


MUREKA_BUSY_WAIT = int(os.environ.get("MUREKA_BUSY_WAIT", 20 * 60))  # ждать очереди, с
MUREKA_NOT_BUSY = ("balance", "quota", "credit", "insufficient", "recharge", "payment",
                   "余额", "额度")


def mureka_call(method: str, path: str, body: dict | None = None, timeout: int = 60) -> dict:
    """Запрос к Mureka -- напрямую или через ретранслятор. 429 -- занят лимит
    одновременных запросов (на тарифе Trial он один): второй клиент не
    получает ошибку, а ждёт своей очереди; 429 про деньги -- сразу ошибка."""
    deadline = time.time() + MUREKA_BUSY_WAIT
    while True:
        if use_relay():
            out = relay_run({"op": "call", "method": method, "path": path, "body": body,
                             "timeout": max(timeout, 300)})
            if out.get("ok"):
                mark_mureka_ok()
                return out.get("json") or {}
            code, detail = out.get("status") or 0, out.get("error") or ""
        else:
            code, detail, answer = _mureka_direct(method, path, body, timeout)
            if answer is not None:
                mark_mureka_ok()
                return answer
        money = any(word in detail.lower() for word in MUREKA_NOT_BUSY)
        if money and code in (400, 402, 403, 429):
            mark_mureka_broke(detail)
            raise MurekaNoMoney(f"Mureka ответила {code}: {short_error(detail)}")
        if code == 429 and not money and time.time() < deadline:
            print(f"[mureka] {path}: 429, ждём очереди -- {detail[:150]}",
                  file=sys.stderr, flush=True)
            time.sleep(POLL_SECONDS)
            continue
        raise RuntimeError(f"Mureka ответила {code}: {short_error(detail)}")


def _mureka_direct(method, path, body, timeout):
    data = json.dumps(body).encode() if body is not None else None
    request = urllib.request.Request(f"{MUREKA_API}{path}", data=data, method=method, headers={
        "Authorization": f"Bearer {mureka_key()}", "Content-Type": "application/json",
        "User-Agent": USER_AGENT})
    try:
        with urllib.request.urlopen(request, timeout=timeout) as response:
            return getattr(response, "status", 200), "", json.loads(response.read() or b"{}")
    except urllib.error.HTTPError as error:
        return error.code, error.read()[:2000].decode(errors="replace"), None


def mureka_upload_for(task_input: dict, path: str, purpose: str, api_path: str = "",
                      fields: dict | None = None, key: str = "id") -> str:
    """Загрузить файл задачи в Mureka: через ретранслятор -- по подписанной
    ссылке сайта (task_input["mureka_url"] отдаёт for_mureka.mp3), напрямую --
    с диска. api_path/fields/key -- для приёмов файла помимо files/upload."""
    if not use_relay():
        if api_path:
            return mureka_upload(path, purpose, api_path, fields, key)
        return mureka_upload(path, purpose)
    out = relay_run({"op": "upload", "source_url": task_input["mureka_url"],
                     "purpose": purpose, "filename": "track.mp3",
                     **({"path": api_path, "fields": fields} if api_path else {})})
    if not out.get("ok") or not (out.get("json") or {}).get(key):
        raise RuntimeError(f"Mureka не приняла файл ({out.get('status')}): "
                           f"{short_error(out.get('error') or str(out.get('json')))}")
    return out["json"][key]


def fetch_result(task_input: dict, url: str, folder: str, name: str) -> None:
    """Забрать файл Mureka в папку задачи: через ретранслятор (он отдаёт его
    на подписанный адрес загрузки сайта) или напрямую."""
    if not use_relay():
        download(url, os.path.join(folder, name))
        return
    out = relay_run({"op": "fetch", "url": url, "upload_url": task_input["upload_url"],
                     "name": name})
    if not out.get("ok"):
        raise RuntimeError(f"не забрать {name}: {short_error(out.get('error') or '')}")


def mureka_upload(path: str, purpose: str, api_path: str = "/v1/files/upload",
                  fields: dict | None = None, key: str = "id") -> str:
    """Файл в Mureka multipart-запросом: files/upload (поле purpose) или
    другой приём файла (song/vocal-clone с description). Возвращает id."""
    boundary = uuid.uuid4().hex
    with open(path, "rb") as f:
        content = f.read()
    name = os.path.basename(path)
    kind = "audio/midi" if name.lower().endswith((".mid", ".midi")) else "audio/mpeg"
    head = "".join(f"--{boundary}\r\nContent-Disposition: form-data; name=\"{k}\"\r\n\r\n{v}\r\n"
                   for k, v in (fields or {"purpose": purpose}).items())
    body = (head + f"--{boundary}\r\nContent-Disposition: form-data; name=\"file\"; "
            f"filename=\"{name}\"\r\nContent-Type: {kind}\r\n\r\n").encode() \
        + content + f"\r\n--{boundary}--\r\n".encode()
    request = urllib.request.Request(f"{MUREKA_API}{api_path}", data=body, method="POST",
                                     headers={"Authorization": f"Bearer {mureka_key()}",
                                              "Content-Type": f"multipart/form-data; boundary={boundary}",
                                              "User-Agent": USER_AGENT})
    try:
        with urllib.request.urlopen(request, timeout=300) as response:
            uploaded = json.loads(response.read() or b"{}")
    except urllib.error.HTTPError as error:
        raise RuntimeError(f"Mureka не приняла файл ({error.code}): "
                           f"{short_error(error.read()[:2000].decode(errors='replace'))}") from error
    if not uploaded.get(key):
        raise RuntimeError(f"Mureka не вернула {key}: {str(uploaded)[:200]}")
    return uploaded[key]


def mureka_source(source: str, folder: str) -> str:
    """Трек под условия remix: mp3/m4a, до 10 МБ и до 350 секунд.

    ffmpeg на сервере есть (deploy/install.sh): режем и кодируем в mp3
    192 кбит/с -- 350 секунд выходят в ~8.4 МБ. Без ffmpeg годится только
    исходник, который и так подходит."""
    target = os.path.join(folder, "for_mureka.mp3")
    if shutil.which("ffmpeg"):
        subprocess.run(["ffmpeg", "-v", "error", "-y", "-i", source, "-t", str(MUREKA_MAX_SECONDS),
                        "-ac", "2", "-b:a", "192k", target], check=True, timeout=300)
        return target
    if source.lower().endswith((".mp3", ".m4a")) and os.path.getsize(source) <= MUREKA_UPLOAD_LIMIT:
        return source
    raise RuntimeError("трек нужно перекодировать в mp3 до 10 МБ, а ffmpeg на сервере нет")


def lyrics_from_sections(recognized: dict) -> str:
    """Ответ song/recognize -> текст с [Verse]-пометками по секциям."""
    parts = []
    for section in recognized.get("lyrics_sections") or []:
        lines = [l.get("text", "").strip() for l in section.get("lines") or []]
        lines = [l for l in lines if l]
        if lines:
            parts.append("[Verse]\n" + "\n".join(lines))
    return "\n\n".join(parts)


def recognize_lyrics(task_input: dict, path: str) -> str:
    """Слова песни с записи (Mureka song/recognize). Нет слов -- понятная ошибка."""
    audio_id = mureka_upload_for(task_input, path, "audio")
    text = lyrics_from_sections(mureka_call("POST", "/v1/song/recognize",
                                            {"upload_audio_id": audio_id}, timeout=600))
    if not text.strip():
        raise RuntimeError("не удалось разобрать слова песни — вставьте текст в поле «Текст песни»")
    return text[:3000]


def style_from_description(described: dict) -> str:
    """Ответ song/describe -> строка стиля для поля «Стиль»: жанры,
    инструменты, настроение -- без повторов, как пишут в Suno/Mureka."""
    words: list[str] = []
    for part in [*(described.get("genres") or []), *(described.get("instrument") or []),
                 *(described.get("tags") or [])]:
        word = str(part).strip().lower()
        if word and word not in words:
            words.append(word)
    return ", ".join(words)[:400]


def describe_style(path: str, folder: str) -> dict:
    """Стиль песни (Mureka song/describe): ей хватает минуты из середины,
    base64 до 10 МБ -- отдаём кусок mp3 128 кбит/с (~1 МБ) прямо в запросе."""
    snippet = os.path.join(folder, "describe.mp3")
    start = 0.0
    try:
        out = subprocess.run(["ffprobe", "-v", "error", "-show_entries", "format=duration", "-of", "csv=p=0", path],
                             capture_output=True, text=True, timeout=60)
        start = max(0.0, float(out.stdout.strip() or 0) * 0.25)
    except (OSError, ValueError, subprocess.SubprocessError):
        start = 0.0
    subprocess.run(["ffmpeg", "-v", "error", "-y", "-ss", f"{start:.1f}", "-i", path, "-t", "75",
                    "-ac", "2", "-b:a", "128k", snippet], check=True, timeout=300)
    try:
        data = base64.b64encode(open(snippet, "rb").read()).decode()
    finally:
        os.remove(snippet)
    described = mureka_call("POST", "/v1/song/describe", {"url": f"data:audio/mp3;base64,{data}"}, timeout=300)
    return {"style": style_from_description(described),
            "description": str(described.get("description") or "")[:600]}


# Пометки голоса в строках текста: (Male), (Female voice, fast rap), (Мужской)...
VOICE_MARK = re.compile(r"^\s*\((?:[^)]*?)\b(male|female|together|both|duet|мужск\w*|женск\w*|вместе|дуэт)\b[^)]*\)\s*",
                        re.IGNORECASE)


def voice_plan(voice: str, lyrics: str) -> tuple[str, str, str | None]:
    """Голос для song/generate -> (голос, текст, gender).

    Живые пробы (владелец, 27.09): без gender Mureka поёт мужским голосом,
    даже если в тексте расписаны партии (Male)/(Female); с gender=female
    и такой разметкой -- поёт дуэтом. Отсюда:
      мужской/женский -- чужие пометки из текста убираем, иначе выйдет дуэт;
      дуэт (и «любой» с расписанными партиями) -- gender=female и пометки,
      а если их нет, расставляем сами: куплеты по очереди, припев вместе;
      любой без пометок -- решает Mureka."""
    marked = any(VOICE_MARK.match(line) for line in lyrics.splitlines())
    if voice in ("male", "female"):
        clean = "\n".join(VOICE_MARK.sub("", line) for line in lyrics.splitlines())
        return voice, clean, voice
    if voice == "duet" or (voice == "" and marked):
        return "duet", lyrics if marked else mark_duet(lyrics), "female"
    return voice, lyrics, None


def without_voice_marks(lyrics: str) -> str:
    """Текст без пометок партий (Male)/(Female)/(Together)."""
    return "\n".join(VOICE_MARK.sub("", line) for line in lyrics.splitlines())


def mark_duet(lyrics: str) -> str:
    """Расставить партии: куплеты -- по очереди мужской/женский, припев и
    финал -- вместе, прочее -- как предыдущий куплет."""
    out, verse, current = [], 0, "(Male)"
    for line in lyrics.splitlines():
        head = line.strip().lower()
        if head.startswith("["):
            if "chorus" in head or "припев" in head or "outro" in head or "финал" in head:
                current = "(Together)"
            elif "verse" in head or "куплет" in head:
                current = "(Male)" if verse % 2 == 0 else "(Female)"
                verse += 1
            out.append(line)
        elif line.strip():
            out.append(f"{current} {line.strip()}")
        else:
            out.append(line)
    return "\n".join(out)


def mureka_audio(source: str, folder: str) -> str:
    """Вокал для track/generate (purpose audio: mp3 до 10 МБ): моно 128 кбит/с --
    это ~5.8 МБ даже на 6 минутах."""
    target = os.path.join(folder, "for_mureka.mp3")
    subprocess.run(["ffmpeg", "-v", "error", "-y", "-i", source, "-t", str(MUREKA_MAX_SECONDS),
                    "-ac", "1", "-b:a", "128k", target], check=True, timeout=300)
    return target


def mix_vocals(vocals: str, backing: str, target: str) -> None:
    """Голос поверх новой аранжировки: без нормализации amix (иначе оба тише
    вдвое), длина -- по голосу."""
    subprocess.run(["ffmpeg", "-v", "error", "-y", "-i", vocals, "-i", backing, "-filter_complex",
                    "[0:a][1:a]amix=inputs=2:duration=first:normalize=0,alimiter=limit=0.95",
                    "-b:a", "256k", target], check=True, timeout=300)


def shift_audio(source: str, target: str, semitones: int, tempo: float) -> None:
    """Сдвиг тональности (полутоны) и темпа (1.0 = как было) без «эффекта
    бурундука»: rubberband сохраняет тембр. Если ffmpeg собран без него --
    передискретизация (asetrate) и выравнивание длины atempo."""
    ratio = 2 ** (semitones / 12)
    good = f"rubberband=pitch={ratio:.6f}:tempo={tempo:.4f}"
    # WAV (12.12: «темп и тон нужны и в WAV») -- 44,1 кГц / 24 бит, как
    # «Скачать WAV»: без второго сжатия после сдвига
    codec = ["-c:a", "pcm_s24le"] if target.lower().endswith(".wav") else ["-b:a", "256k"]
    try:
        subprocess.run(["ffmpeg", "-v", "error", "-y", "-i", source, "-ar", "44100", "-af", good, *codec, target],
                       check=True, timeout=600, capture_output=True)
        return
    except subprocess.CalledProcessError:
        pass
    speed = tempo / ratio          # после asetrate темп вырос в ratio раз -- возвращаем
    chain = []
    while speed < 0.5:
        chain.append("atempo=0.5")
        speed /= 0.5
    while speed > 2.0:
        chain.append("atempo=2.0")
        speed /= 2.0
    chain.append(f"atempo={speed:.5f}")
    filters = f"asetrate=44100*{ratio:.6f},aresample=44100," + ",".join(chain)
    subprocess.run(["ffmpeg", "-v", "error", "-y", "-i", source, "-ar", "44100", "-af", filters,
                    *codec, target], check=True, timeout=600)


def shift_label(semitones: int, tempo: float) -> str:
    parts = []
    if semitones:
        parts.append(f"{'+' if semitones > 0 else '−'}{abs(semitones)} полутон"
                     + ("а" if abs(semitones) in (2, 3, 4) else "" if abs(semitones) == 1 else "ов"))
    if round(tempo * 100) != 100:
        parts.append(f"темп {round(tempo * 100)}%")
    return ", ".join(parts) or "без изменений"


def download(url: str, target: str) -> None:
    request = urllib.request.Request(url, headers={"User-Agent": USER_AGENT})
    with urllib.request.urlopen(request, timeout=300) as response, open(target, "wb") as out:
        shutil.copyfileobj(response, out)


_endpoint_cache: dict[str, str] = {}
# Последний известный ID эндпоинта: 17.11 служебный API RunPod (rest.runpod.io)
# пропал из DNS, а сам эндпоинт (api.runpod.ai) работал -- но сайт после
# каждого перезапуска спрашивал ID заново, и разделение падало
# «Name or service not known». ID -- не секрет: без ключа им не воспользоваться.
KNOWN_ENDPOINTS = {WORKER_NAME: "vc5ratec9zx6o5"}


def _endpoints_file() -> str:
    return os.path.join(os.environ.get("MIDI2TAB_DATA", "data"), "runpod_endpoints.json")


def _saved_endpoints() -> dict:
    try:
        with open(_endpoints_file(), encoding="utf-8") as f:
            data = json.load(f)
        return data if isinstance(data, dict) else {}
    except (OSError, ValueError):
        return {}


def endpoint_id(name: str = WORKER_NAME) -> str:
    """ID эндпоинта: из окружения, иначе по имени через служебный API RunPod
    (найденный запоминается в папке данных), а если тот недоступен --
    последний известный."""
    configured = os.environ.get("NASLUX_WORKER_ENDPOINT" if name == WORKER_NAME else "NASLUX_YUE2_ENDPOINT", "")
    if configured:
        return configured
    if name not in _endpoint_cache:
        try:
            found = [e for e in call("GET", f"{RUNPOD_REST}/endpoints", timeout=20)
                     if e.get("name", "").startswith(name)]
        except (RuntimeError, OSError, ValueError) as error:
            known = _saved_endpoints().get(name) or KNOWN_ENDPOINTS.get(name)
            if not known:
                raise RuntimeError(f"RunPod недоступен, а ID эндпоинта {name} неизвестен ({error})") from error
            print(f"RunPod: список эндпоинтов недоступен ({error}) -- беру известный {name}={known}", flush=True)
            _endpoint_cache[name] = known
            return known
        if not found:
            raise RuntimeError(f"На RunPod нет эндпоинта {name}")
        _endpoint_cache[name] = found[0]["id"]
        try:
            os.makedirs(os.path.dirname(_endpoints_file()) or ".", exist_ok=True)
            with open(_endpoints_file(), "w", encoding="utf-8") as f:
                json.dump({**_saved_endpoints(), name: found[0]["id"]}, f)
        except OSError:
            pass
    return _endpoint_cache[name]


# YuE2 (M-A-P): песни с нуля и каверы уровня Suno, свой эндпоинт на RunPod
# (yue2/). Веса под CC BY-NC 4.0 -- движок для владельца; пока у Mureka нет денег -- для всех (yue2_public)
# (безлимит) для некоммерческой пробы; покупателям -- после лицензии M-A-P.
YUE2_NAME = "naslux-yue2"
# MIDI частей от SheetSage2 («Ноты, аккорды и MIDI»)
MIDI_LABELS = {"melody_vocal": "Мелодия вокала", "melody_instrumental": "Мелодия инструментов",
               "melody": "Мелодия: вокал и инструменты",
               "chords": "Аккорды", "transcription": "Мелодия и аккорды вместе"}


def yue2_open(user) -> bool:
    """Проба YuE2 владельца: галочка, крутилки, «Ноты, аккорды и MIDI»."""
    return bool(api_key()) and bool(getattr(user, "unlimited", False)) \
        and os.environ.get("NASLUX_YUE2", "1") == "1"


def suno_open(user) -> bool:
    """Suno через GenAPI (web/genapi.py): проба владельца -- галочка в Студии.
    Для всех -- NASLUX_SUNO_PUBLIC=1 (suno_public)."""
    from . import genapi
    return genapi.ready() and (bool(getattr(user, "unlimited", False)) or suno_public())


def suno_public() -> bool:
    """Suno для всех (решение владельца 29.10: «Suno справился идеально»):
    песни с нуля и каверы своих записей. Чужие песни -- на YuE2 (Suno их и
    не возьмёт: сверяет загрузку с каталогом). NASLUX_SUNO_PUBLIC=0 -- выключить."""
    from . import genapi
    return genapi.ready() and os.environ.get("NASLUX_SUNO_PUBLIC", "1") == "1"


def suno_engine(mode: str, rights: str, voice: str, reference: bool) -> bool:
    """Пойдёт ли задача на Suno: песня с нуля или кавер своей записи, без
    «как в образце» и без своего голоса (их Suno через GenAPI не умеет)."""
    return mode in ("create", "restyle") and not (mode == "restyle" and rights != "own") \
        and not reference and not voice.startswith("my:")


def with_persona(params: dict, task_input: dict) -> dict:
    """«🎙 Мой голос» (web/voice.py): песню поёт голос человека -- и в новой
    песне (generate), и в переделке своей записи (cover)."""
    if task_input.get("persona_id"):
        from . import voice
        params.update(persona_id=task_input["persona_id"], persona_model=voice.PERSONA_MODEL)
        params.pop("vocal_gender", None)
    return params


def wav_copy(source: str, target: str) -> str:
    """Дорожка в WAV для скачивания (44.1 кГц, 24 бит): в DAW и на дистрибуцию
    просят WAV. Звук -- ровно тот же, что в исходнике: из MP3 потерянное не
    вернуть, зато ни одного лишнего пересжатия."""
    subprocess.run(["ffmpeg", "-v", "error", "-y", "-i", source, "-vn", "-ar", "44100",
                    "-c:a", "pcm_s24le", target], check=True, timeout=300)
    return target


def mp3_copy(source: str, target: str) -> str:
    """WAV-версия в MP3 для скачивания (320 кбит/с)."""
    subprocess.run(["ffmpeg", "-v", "error", "-y", "-i", source, "-vn", "-ar", "44100", "-b:a", "320k", target],
                   check=True, timeout=300)
    return target


def mp3_link(url: str) -> str:
    """Подписанная ссылка «…/mureka/<id>?e=..&s=..» -> «…/mureka/<id>/<e>/<s>/source.mp3»:
    GenAPI берёт формат файла из окончания ссылки."""
    parts = urllib.parse.urlsplit(url)
    query = urllib.parse.parse_qs(parts.query)
    if not query.get("e") or not query.get("s"):
        return url
    path = f"{parts.path}/{query['e'][0]}/{query['s'][0]}/source.mp3"
    return urllib.parse.urlunsplit((parts.scheme, parts.netloc, path, "", ""))


def suno_style(style: str, voice: str) -> str:
    """Стиль для Suno: теги, которые дописал ИИ (английские), иначе как
    написал человек -- Suno понимает и русское описание; голос -- словами."""
    text = remembered_style_tags(style.strip()) or style.strip()
    if voice == "duet":
        text = ", ".join(p for p in (text, "male and female vocals, duet") if p)
    return text[:1000]


def yue2_public() -> bool:
    """YuE2 вместо Mureka для всех, пока у Mureka нет денег (решение
    владельца 08.10: «сервис недоступен» хуже). Веса YuE2 -- CC BY-NC,
    письмо о коммерческой лицензии M-A-P отправлено, ответа нет -- владелец
    знает и принял этот риск. Только на время: как только Mureka снова
    отвечает (mureka_broke() сбрасывается удачным запросом), песни с нуля и
    кавер сами возвращаются на неё. NASLUX_YUE2_PUBLIC=0 -- выключить."""
    return bool(api_key()) and os.environ.get("NASLUX_YUE2", "1") == "1" \
        and os.environ.get("NASLUX_YUE2_PUBLIC", "1") == "1" and bool(mureka_key()) and mureka_broke()


# ----------------------------------------------------------- подписи ссылок

def sign(secret: str, job_id: str, purpose: str, expires: int) -> str:
    message = f"{job_id}:{purpose}:{expires}".encode()
    return hmac.new(secret.encode(), message, hashlib.sha256).hexdigest()


def link(base: str, secret: str, job_id: str, purpose: str) -> str:
    expires = int(time.time()) + LINK_TTL
    return (f"{base}/api/studio/{purpose}/{job_id}"
            f"?e={expires}&s={sign(secret, job_id, purpose, expires)}")


def check_link(secret: str, job_id: str, purpose: str, expires: int, signature: str) -> bool:
    if expires < time.time():
        return False
    return hmac.compare_digest(sign(secret, job_id, purpose, expires), signature or "")


def audio_length(path: str) -> float:
    """Длительность записи в секундах с долями (ffprobe; нет его -- 0)."""
    try:
        out = subprocess.run(["ffprobe", "-v", "error", "-show_entries", "format=duration",
                              "-of", "default=nw=1:nk=1", path], capture_output=True, text=True, timeout=60)
        return float(out.stdout.strip() or 0)
    except (OSError, ValueError, subprocess.SubprocessError):
        return 0.0


def stitched(f: dict) -> bool:
    """Версия -- склейка начала с продолжением от нейросети (у неё самой --
    только продолжение). Старые склейки -- без отметки, узнаём по имени."""
    return bool(f.get("stitched") or (f.get("sunoId") and str(f.get("name", "")).startswith(("extend_", "continue_"))))


def stitch(head: str, at: float, tail: str) -> None:
    """Начало записи до секунды at + присланное продолжение -> на место tail
    (нейросеть отдаёт только новый кусок, пробы 29.10)."""
    out = tail + ".full.mp3"
    subprocess.run(["ffmpeg", "-v", "error", "-y", "-i", head, "-i", tail, "-filter_complex",
                    f"[0:a]atrim=0:{at:.2f},asetpts=PTS-STARTPTS,aresample=44100,aformat=channel_layouts=stereo[a];"
                    "[1:a]asetpts=PTS-STARTPTS,aresample=44100,aformat=channel_layouts=stereo[b];"
                    "[a][b]acrossfade=d=0.08[o]", "-map", "[o]", "-b:a", "192k", out],
                   check=True, timeout=300)
    os.replace(out, tail)


def silent(path: str, floor_db: float = -50.0) -> bool:
    """Дорожка тишины: у песни нет этого инструмента (12 дорожек приходят всегда)."""
    try:
        out = subprocess.run(["ffmpeg", "-v", "info", "-i", path, "-af", "volumedetect", "-f", "null", "-"],
                             capture_output=True, text=True, timeout=120).stderr
        found = re.search(r"max_volume: (-?[0-9.]+) dB", out)
        return bool(found) and float(found.group(1)) < floor_db
    except (OSError, ValueError, subprocess.SubprocessError):
        return False


def karaoke_words(state: dict) -> list:
    """Слова с таймкодами (timestamped_lyrics) -> [{w, s, e, nl}]: без меток
    частей ([Verse], [Verse 1: male rap]); nl -- слово начинает новую строку."""
    out = []
    for item in state.get("result") or []:
        if not isinstance(item, dict):
            continue
        broke = True                      # предыдущее слово закончило строку
        for word in item.get("alignedWords") or []:
            raw = str(word.get("word") or "")
            starts = bool(re.match(r"\s*(\[[^\]]*\]\s*)*\n", raw))
            clean = " ".join(re.sub(r"\[[^\]]*\]", " ", raw).split())
            if clean:
                out.append({"w": clean, "s": round(float(word.get("startS") or 0), 2),
                            "e": round(float(word.get("endS") or 0), 2), **({"nl": 1} if broke or starts else {})})
                broke = False
            if raw.rstrip(" ").endswith("\n") or (not clean and starts):
                broke = True
    return out


LINE_BREAK = 3.5     # пауза между строками дольше -- новый куплет (пустая строка)


def whisper_text(found: dict) -> tuple[str, list]:
    """Разбор Whisper (lyrics.to_dict) -> текст по строкам с пустой строкой
    между частями песни и слова с таймкодами для суфлёра [{w, s, e, nl}]."""
    lines, words, last = [], [], None
    for line in found.get("lines") or []:
        text = " ".join(str(line.get("text") or "").split())
        if not text:
            continue
        if last is not None and float(line.get("start") or 0) - last > LINE_BREAK:
            lines.append("")
        lines.append(text)
        last = float(line.get("end") or 0)
        first = True
        for word in line.get("words") or []:
            # lyrics.to_dict пишет слова как {t, s, e}
            clean = " ".join(str(word.get("t") or word.get("text") or "").split())
            if clean:
                words.append({"w": clean, "s": round(float(word.get("s", word.get("start")) or 0), 2),
                              "e": round(float(word.get("e", word.get("end")) or 0), 2), **({"nl": 1} if first else {})})
                first = False
    return "\n".join(lines).strip()[:5000], words


def _norm_word(word: str) -> str:
    return re.sub(r"[^\w]+", "", word.lower().replace("ё", "е"))


def realign_words(heard: list, text: str) -> list:
    """Исправили текст -- суфлёр показывает исправленный, а тайминги берёт у
    распознанных слов: совпавшие слова (difflib) -- их время, новые -- поровну
    между соседями. Строки -- как в исправленном тексте; [Куплет] -- мимо."""
    import difflib

    lines = [" ".join(re.sub(r"\[[^\]]*\]", " ", l).split()) for l in text.splitlines()]
    target = [(w, i == 0) for line in lines if line for i, w in enumerate(line.split())]
    if not heard or not target:
        return []
    a = [_norm_word(h["w"]) for h in heard]
    b = [_norm_word(w) for w, _ in target]
    times: list = [None] * len(target)
    for block in difflib.SequenceMatcher(None, a, b, autojunk=False).get_matching_blocks():
        for k in range(block.size):
            h = heard[block.a + k]
            times[block.b + k] = (h["s"], h["e"])
    for opcode, a0, a1, b0, b1 in difflib.SequenceMatcher(None, a, b, autojunk=False).get_opcodes():
        if opcode == "replace":                       # заменили слова -- время заменённого куска поровну
            start, end = heard[a0]["s"], heard[a1 - 1]["e"]
            step = (end - start) / (b1 - b0)
            for k in range(b1 - b0):
                times[b0 + k] = (start + step * k, start + step * (k + 1))
    known = [i for i, t in enumerate(times) if t]
    if not known:
        return []
    for i, t in enumerate(times):                     # вставки -- между соседями
        if t:
            continue
        before = max((k for k in known if k < i), default=None)
        after = min((k for k in known if k > i), default=None)
        lo = times[before][1] if before is not None else max(0.0, times[after][0] - 0.6)
        hi = times[after][0] if after is not None else lo + 0.6
        gap = [k for k in range((before if before is not None else -1) + 1, after if after is not None else len(times))]
        part = (hi - lo) / max(1, len(gap))
        times[i] = (lo + part * gap.index(i), lo + part * (gap.index(i) + 1))
    return [{"w": w, "s": round(t[0], 2), "e": round(max(t[1], t[0] + 0.05), 2), **({"nl": 1} if first else {})}
            for (w, first), t in zip(target, times)]


def vocals_for(storage, folder_of, job_id: str, name: str) -> str | None:
    """Голос этой записи, если трек уже раскладывали: «минус» исходника или
    партии -- задачей-разделением этой версии. Нет -- None (слушаем весь трек)."""
    own = os.path.join(folder_of(job_id), "vocals.mp3")
    if os.path.isfile(own):
        return own
    for child in storage.studio_children(job_id):
        settings = child.settings or {}
        if child.status == "done" and settings.get("mode") == "stems" \
                and settings.get("sourceFile", name) == name:
            path = os.path.join(folder_of(child.id), "vocals.mp3")
            if os.path.isfile(path):
                return path
    return None


COVER_SIDE = 1024


def save_cover(source: str, target: str) -> None:
    """Своя обложка: любая картинка -> квадрат 1024 по центру, JPEG. Пишем во
    временный файл и подменяем разом -- старая обложка видна до последнего."""
    temp = f"{target}.part.jpg"
    run = subprocess.run(["ffmpeg", "-v", "error", "-y", "-i", source, "-frames:v", "1",
                          "-vf", f"scale={COVER_SIDE}:{COVER_SIDE}:force_original_aspect_ratio=increase,"
                                 f"crop={COVER_SIDE}:{COVER_SIDE}", "-q:v", "3", temp],
                         capture_output=True, timeout=60)
    if run.returncode or not os.path.isfile(temp) or os.path.getsize(temp) < 1000:
        if os.path.exists(temp):
            os.remove(temp)
        raise RuntimeError("не получилось прочитать картинку — подойдёт JPG, PNG или WebP")
    os.replace(temp, target)


META_FIELDS = {"artist": 120, "lyricist": 120, "composer": 120, "album": 120, "year": 4, "genre": 80}
ID3_KEYS = {"artist": "artist", "lyricist": "lyricist", "composer": "composer",
            "album": "album", "year": "date", "genre": "genre"}


def tagged_copy(folder: str, name: str, title: str, meta: dict, lyrics: str) -> str:
    """mp3 для скачивания со свойствами трека внутри (ID3): название,
    исполнитель, авторы, альбом, год, жанр, текст и обложка -- плеер в
    телефоне и площадки видят их сразу. Копия -- в tagged/, по свойствам;
    без ffmpeg или при ошибке отдаём исходный файл."""
    source = os.path.join(folder, name)
    cover = os.path.join(folder, "cover.jpg")
    has_cover = os.path.isfile(cover)
    stamp = json.dumps([title, meta, lyrics, os.path.getmtime(cover) if has_cover else 0,
                        os.path.getmtime(source)], ensure_ascii=False, sort_keys=True)
    digest = hashlib.sha1(stamp.encode()).hexdigest()[:12]
    stem = Path(name).stem
    out_dir = os.path.join(folder, "tagged")
    target = os.path.join(out_dir, f"{stem}-{digest}.mp3")
    if os.path.isfile(target):
        return target
    if not shutil.which("ffmpeg"):
        return source
    os.makedirs(out_dir, exist_ok=True)
    for old in os.listdir(out_dir):
        if old.startswith(f"{stem}-"):
            os.remove(os.path.join(out_dir, old))
    command = ["ffmpeg", "-v", "error", "-y", "-i", source]
    if has_cover:
        command += ["-i", cover, "-map", "0:a", "-map", "1:v", "-c:v", "copy", "-disposition:v", "attached_pic",
                    "-metadata:s:v", "title=Album cover", "-metadata:s:v", "comment=Cover (front)"]
    else:
        command += ["-map", "0:a"]
    command += ["-c:a", "copy", "-map_metadata", "-1", "-id3v2_version", "3", "-metadata", f"title={title}"]
    for key, tag in ID3_KEYS.items():
        if meta.get(key):
            command += ["-metadata", f"{tag}={meta[key]}"]
    if lyrics:
        command += ["-metadata", f"lyrics={lyrics}"]
    # Имя временного файла не должно начинаться с "{stem}-" (под этот
    # префикx подчищает цикл выше) и быть уникальным для каждого вызова:
    # иначе два одновременных скачивания одного трека (сам автор и гость
    # по ссылке, или вкладка и плеер) пишут ffmpeg в один и тот же путь --
    # один вызов видит файл второго удалённым его же циклом подчистки или
    # перезаписанным раньше срока, принимает это за сбой ffmpeg и тихо
    # отдаёт исходник без тегов и обложки вместо готовой копии.
    temp = os.path.join(out_dir, f".tmp-{uuid.uuid4().hex}-{stem}.mp3")
    run = subprocess.run(command + [temp], capture_output=True, timeout=120)
    if run.returncode or not os.path.isfile(temp):
        print(f"[теги] {name}: {run.stderr.decode(errors='replace')[-300:]}", file=sys.stderr, flush=True)
        if os.path.exists(temp):
            os.remove(temp)
        return source
    os.replace(temp, target)
    return target


def audio_seconds(path: str) -> int:
    """Длительность записи в секундах (ffprobe; нет его -- 0)."""
    try:
        out = subprocess.run(["ffprobe", "-v", "error", "-show_entries", "format=duration",
                              "-of", "default=nw=1:nk=1", path], capture_output=True, text=True, timeout=60)
        return round(float(out.stdout.strip() or 0))
    except (OSError, ValueError, subprocess.SubprocessError):
        return 0


# Версия разбора: сменилась (модель, подсказка тональности) -- старый кеш
# в задачах пересчитывается при следующем открытии
ANALYSIS_VERSION = 10


def analyze_audio(path: str) -> dict:
    """Тональность, темп, доли и аккорды записи -- для карточки трека,
    окна «Темп и тональность» и метронома мультитрека. Тот же разбор, что
    у подбора аккордов (нейросеть), минуты на сервере не тратятся зря:
    результат хранится в задаче."""
    from midi2tab import audiochords

    from midi2tab import beatnet

    found = audiochords.detect_from_audio(path)
    return {"v": ANALYSIS_VERSION, "key": found.key, "bpm": round(found.tempo) if found.tempo else None,
            "tempoBy": "net" if beatnet.available() else "librosa",
            "beats": [round(b, 3) for b in found.beats],
            "downbeats": [round(b, 3) for b in found.downbeats],
            "chords": [[round(c.start, 2), round(c.end, 2), c.name] for c in found.chords]}


def tempo_reference(result: dict, name: str) -> float:
    """Темп, с которым сверяем версию: заданный при генерации, иначе темп
    исходника, иначе -- первой разобранной версии (если это не она сама)."""
    given = (result.get("settings") or {}).get("bpm")
    if given:
        return float(given)
    analyses = result.get("analysis") or {}
    for key, a in analyses.items():
        if key.startswith("source.") and key != name and a.get("bpm") and not a.get("error"):
            return float(a["bpm"])
    # основная -- первая разобранная версия; сама она ни с кем не сверяется
    for f in result.get("files") or []:
        a = analyses.get(f.get("name")) or {}
        if a.get("bpm") and not a.get("error"):
            return float(a["bpm"]) if f.get("name") != name else 0.0
    return 0.0


def same_tempo_octave(analysis: dict, reference: float) -> dict:
    """Автоопределение темпа ошибается ровно вдвое: восьмые слышит как
    четверти (владелец, 12.11: две версии одной песни -- 70 и 136 BPM).
    Версия вдвое быстрее или медленнее основной -- приводим к основной,
    вместе с сеткой долей и тактов."""
    bpm = analysis.get("bpm")
    if not bpm or not reference or analysis.get("error") or analysis.get("fixed"):
        return analysis
    ratio = float(bpm) / reference
    beats, downs = list(analysis.get("beats") or []), list(analysis.get("downbeats") or [])
    if 1.85 <= ratio <= 2.15:            # вдвое быстрее: каждая вторая доля, каждый второй такт
        first = downs[0] if downs else (beats[0] if beats else 0.0)
        start = next((i for i, b in enumerate(beats) if abs(b - first) < 1e-3), 0) % 2
        return {**analysis, "bpm": round(float(bpm) / 2), "autoBpm": bpm,
                "beats": beats[start::2], "downbeats": downs[::2]}
    if 0.465 <= ratio <= 0.54:           # вдвое медленнее: доли и такты -- с серединками
        def doubled(xs):
            out = []
            for a, b in zip(xs, xs[1:]):
                out += [a, round((a + b) / 2, 3)]
            return out + xs[-1:]
        return {**analysis, "bpm": round(float(bpm) * 2), "autoBpm": bpm,
                "beats": doubled(beats), "downbeats": doubled(downs)}
    return analysis


def version_analysis(result: dict, name: str) -> dict:
    """Разбор версии, как его показывать: темп в одной октаве с основным."""
    found = (result.get("analysis") or {}).get(name) or {}
    return same_tempo_octave(found, tempo_reference(result, name))


def with_tempo(analysis: dict, fix: dict | None) -> dict:
    """Темп, который музыкант поправил сам: ровная сетка долей от его
    сильной доли, такт -- четыре доли. Автоопределение ошибается на
    «качающихся» песнях (81 читается как 108), а метроному нужна точность."""
    if not fix or not fix.get("bpm") or analysis.get("error"):
        return analysis
    step = 60.0 / fix["bpm"]
    start = float(fix.get("start") or 0.0)
    ends = [b for b in analysis.get("beats") or []] + [c[1] for c in analysis.get("chords") or []]
    end = max(ends, default=start) + step
    first = start - step * int(start / step)
    beats = [round(first + k * step, 3) for k in range(int((end - first) / step) + 1)]
    downbeats = [b for k, b in enumerate(beats) if (k - round((start - first) / step)) % 4 == 0]
    return {**analysis, "bpm": round(fix["bpm"], 1) if fix["bpm"] % 1 else int(fix["bpm"]),
            "beats": beats, "downbeats": downbeats, "autoBpm": analysis.get("bpm"), "fixed": True}


def safe_file_name(name: str) -> str | None:
    """Имя файла от воркера: простое имя mp3/mid/zip (или обложка), без путей."""
    if name == "cover.jpg":
        return name
    return name if re.fullmatch(r"[A-Za-z0-9_-][A-Za-z0-9_.-]{0,80}\.(mp3|mid|zip|wav)", name or "") else None


def label_of(mode: str, name: str) -> str:
    stem = name.rsplit(".", 1)[0]
    if mode == "stems":
        return STEM_LABELS.get(stem, stem)
    if mode == "enrich":
        return "С дописанной партией"
    number = stem.rsplit("_", 1)[-1]  # restyle_2 / create_2 / backing_2
    if stem.startswith(("extend_", "continue_")):
        return f"Продолжение {number}"
    if stem.startswith("backing_"):
        return f"Минус {number} — без голоса"
    return f"Вариант {number}" if number.isdigit() else "Новая версия"


# ------------------------------------------------------------------ задачи

# Разбор звука (аккорды, доли, сверка с эталоном) идёт на самом сайте, а у
# сервера 4 ГБ. Три сверки подряд (каждая -- песня целиком через четыре
# нейросети) упёрли службу в предел памяти, и сайт перестал отвечать
# (05.10). Тяжёлый разбор -- строго по одному, остальные ждут очереди.
HEAVY = threading.Semaphore(int(os.environ.get("NASLUX_HEAVY_SLOTS", "1")))
# Сверки -- ещё и в своей очереди: «пересверить все» ставит их пачкой, и
# разбор трека человека ждёт не больше одной сверки, а не всю пачку.
BENCH = threading.Semaphore(1)


STAGES_HIT = {"stems": "Раскладываем на 12 дорожек", "wav": "Готовим WAV", "karaoke": "Расставляем слова по времени",
              "extend": "Продлеваем песню", "continue": "Продолжаем запись"}


class StudioRunner:
    """Ставит задачи на RunPod и следит за ними в фоне."""

    def __init__(self, storage: Storage, data_dir: str) -> None:
        _mureka_broke.update(file=os.path.join(data_dir, "mureka_broke.json"), at=0.0)
        self.storage = storage
        self.data_dir = data_dir
        self.pool = ThreadPoolExecutor(max_workers=4, thread_name_prefix="studio")
        self._analysis_lock = threading.Lock()
        # MIDI отдельной партии -- по одной за раз: Basic Pitch ест процессор
        self.midi_pool = ThreadPoolExecutor(max_workers=1, thread_name_prefix="midi")
        self.transcribing: set[tuple[str, str]] = set()
        self.reading: set[tuple[str, str]] = set()     # распознаём слова (Whisper)
        self.reading_log: list[dict] = []               # последние распознавания -- в /api/health
        self._analyzing: set[tuple[str, str]] = set()

    def folder(self, job_id: str) -> str:
        return os.path.join(self.data_dir, "studio", job_id)

    def submit(self, job_id: str, worker_input: dict) -> None:
        # Задание для воркера хранится в самой задаче: сервер
        # перезапускается при каждом автодеплое, и незаконченная задача
        # должна продолжиться после рестарта, а не пропасть вместе с
        # деньгами.
        job = self.storage.job(job_id)
        self.storage.update_job(job_id, settings={**(job.settings or {}), "input": worker_input})
        self.pool.submit(self._run, job_id)

    def resume(self) -> int:
        """После перезапуска -- снова следить за незаконченными задачами."""
        pending = self.storage.unfinished_studio_jobs()
        for job in pending:
            self.pool.submit(self._run, job.id)
        return len(pending)

    def shutdown(self) -> None:
        self.pool.shutdown(wait=False, cancel_futures=True)

    def _run(self, job_id: str) -> None:
        job = self.storage.job(job_id)
        if job and (job.settings or {}).get("engine") == "mureka":
            self._run_mureka(job_id)
            return
        if job and (job.settings or {}).get("engine") == "local":
            self._run_local(job_id)
            return
        if job and (job.settings or {}).get("engine") == "suno":
            self._run_suno(job_id)
            return
        try:
            job = self.storage.job(job_id)
            # песня на нашей видеокарте (YuE2, ACE-Step) -- обложка тоже,
            # как у Mureka: до этого её рисовали только там
            if (job.settings or {}).get("mode") in ("create", "restyle"):
                self._start_cover(job_id)
                job = self.storage.job(job_id)
            settings = dict(job.settings or {})
            remote = settings.get("remote")
            if remote and "id" not in remote:
                # Рестарт (автодеплой перезапускает службу) застал задачу
                # ровно между запросом к видеокарте и записью её ответа --
                # неизвестно, ушёл ли запрос. Продолжать значило бы рискнуть
                # заказать и оплатить работу видеокарты ещё раз за то же
                # списание с пользователя; вместо этого -- как любая другая
                # ошибка, с возвратом денег, и попробовать заново по клику.
                raise RuntimeError("прервано перед самой отправкой на видеокарту — попробуйте ещё раз")
            if not remote and settings.get("mode") == "stems" and (cpu_stems_forced() or (gpu_blocked() and cpu_stems_ok())):
                self._stems_on_cpu(job_id, "видеокарта недоступна" if gpu_blocked() else "разделение на сервере включено вручную")
                return
            if not remote:
                try:
                    endpoint = endpoint_id(YUE2_NAME if settings.get("engine") == "yue2" else WORKER_NAME)
                    settings["remote"] = {"endpoint": endpoint}
                    self.storage.update_job(job_id, status="running", settings=settings,
                                            stage="Отправляем на видеокарту", progress=3)
                    started = call("POST", f"{RUNPOD_API}/{endpoint}/run", {"input": settings["input"]})
                except RuntimeError as error:
                    # 19.11: Cloudflare у RunPod не пускал сервер -- дорожки делим сами
                    if settings.get("mode") == "stems" and cpu_stems_ok():
                        settings.pop("remote", None)
                        self.storage.update_job(job_id, settings=settings)
                        self._stems_on_cpu(job_id, f"видеокарта недоступна ({error})")
                        return
                    raise
                remote = {"endpoint": endpoint, "id": started["id"]}
                settings["remote"] = remote
                self.storage.update_job(job_id, settings=settings)
            endpoint, remote_id = remote["endpoint"], remote["id"]
            queued_since = None
            ran = False
            while True:
                if self._cancelled(job_id):
                    return
                status = call("GET", f"{RUNPOD_API}/{endpoint}/status/{remote_id}")
                state = status.get("status")
                if self._cancelled(job_id):
                    return
                if state in STATES:
                    elapsed = time.time() - job.created_at
                    ran = ran or state == "IN_PROGRESS"
                    if state == "IN_QUEUE" and not ran:
                        # в очереди полоска не растёт: работа ещё не началась
                        queued_since = queued_since or time.time()
                        self.storage.update_job(job_id, status="running", stage=STATES[state],
                                                progress=min(8, 3 + (time.time() - queued_since) / 60))
                        if time.time() - queued_since > QUEUE_LIMIT:
                            call("POST", f"{RUNPOD_API}/{endpoint}/cancel/{remote_id}", {})
                            if settings.get("mode") == "stems" and cpu_stems_ok():
                                self._stems_on_cpu(job_id, "нет свободной видеокарты")
                                return
                            raise RuntimeError("сейчас нет свободной видеокарты — попробуйте через 10–15 минут")
                        time.sleep(POLL_SECONDS)
                        continue
                    # Честной доли готовности воркер не сообщает; растим
                    # полоску по времени, не доводя до конца.
                    self.storage.update_job(job_id, status="running", stage=STATES[state],
                                            progress=min(90, 5 + elapsed / 6))
                    if elapsed > JOB_TIMEOUT:
                        call("POST", f"{RUNPOD_API}/{endpoint}/cancel/{remote_id}", {})
                        raise RuntimeError("видеокарта не справилась за отведённое время")
                    time.sleep(POLL_SECONDS)
                    continue
                output = status.get("output") or {}
                if state != "COMPLETED" or not output.get("ok"):
                    raise RuntimeError(output.get("error") or status.get("error") or state)
                break
            self._finish(job_id, output, status)
        except Exception as error:  # noqa: BLE001 -- любая ошибка -> деньги назад
            self._fail(job_id, str(error))

    def _stems_on_cpu(self, job_id: str, why: str) -> None:
        """Дорожки своим Demucs на процессоре сервера -- когда видеокарта
        RunPod недоступна (19.11: Cloudflare не пускал сервер) или занята.
        Те же файлы, что у воркера: минус -- vocals/instrumental, партии --
        голос, барабаны, бас, гитара, клавиши, прочее. Медленнее (минуты),
        зато без внешних сервисов. Делит один трек за раз (HEAVY)."""
        from midi2tab import separate

        print(f"Дорожки на процессоре ({job_id}): {why}", file=sys.stderr, flush=True)
        job = self.storage.job(job_id)
        settings = dict(job.settings or {})
        minus = settings.get("parts") == "minus" or (settings.get("input") or {}).get("parts") == "minus"
        folder = self.folder(job_id)
        source = next((os.path.join(folder, f) for f in sorted(os.listdir(folder)) if f.startswith("source.")), None)
        if not source:
            raise RuntimeError("исходник не найден")
        settings["cpuStems"] = True
        self.storage.update_job(job_id, status="running", settings=settings, progress=5,
                                stage="Видеокарта недоступна — делим на нашем сервере, это несколько минут")
        work = os.path.join(folder, "cpu_stems")
        started = time.time()
        stop = threading.Event()

        def tick():                      # полоска растёт, пока Demucs думает (до 90%)
            while not stop.wait(5):
                if self._cancelled(job_id):
                    return
                self.storage.update_job(job_id, status="running", progress=min(90, 5 + (time.time() - started) / 4))

        threading.Thread(target=tick, daemon=True).start()
        try:
            with HEAVY:
                found = separate.separate(source, work, model="htdemucs" if minus else "htdemucs_6s")
        finally:
            stop.set()
        if self._cancelled(job_id):
            shutil.rmtree(work, ignore_errors=True)
            return
        wavs = found.stems
        if minus:
            rest = [wavs[k] for k in ("drums", "bass", "other", "guitar", "piano") if k in wavs]
            mixed = os.path.join(work, "instrumental.wav")
            subprocess.run(["ffmpeg", "-v", "error", "-y", *sum((["-i", p] for p in rest), []),
                            "-filter_complex", f"amix=inputs={len(rest)}:normalize=0", mixed],
                           check=True, timeout=900)
            parts = {"vocals": wavs["vocals"], "instrumental": mixed}
        else:
            parts = {k: wavs[k] for k in ("vocals", "drums", "bass", "guitar", "piano", "other") if k in wavs}
        files = []
        for name, path in sorted(parts.items()):
            subprocess.run(["ffmpeg", "-v", "error", "-y", "-i", path, "-b:a", "256k",
                            os.path.join(folder, f"{name}.mp3")], check=True, timeout=900)
            files.append({"name": f"{name}.mp3"})
        shutil.rmtree(work, ignore_errors=True)
        if self._cancelled(job_id):
            # Отмена во время кодирования (после единственной прежней проверки,
            # сразу после separate.separate()) уже вернула деньги через cancel() ->
            # _fail() -- не затирать это безусловным _finish() с готовыми файлами.
            return
        self._finish(job_id, {"ok": True, "files": files,
                              "info": {"settings": {"model": found.model, "device": "cpu"}}},
                     {"executionTime": int((time.time() - started) * 1000)})

    def _run_local(self, job_id: str) -> None:
        """Работа на своём сервере без нейросетей: темп и тональность."""
        try:
            job = self.storage.job(job_id)
            settings = job.settings or {}
            folder = self.folder(job_id)
            self.storage.update_job(job_id, status="running", stage="Подкручиваем колки и метроном",
                                    progress=30)
            if settings.get("mode") == "upload":
                self._run_upload(job_id, folder)
                return
            semitones, tempo = int(settings.get("semitones", 0)), float(settings.get("tempo", 1.0))
            ext = ".wav" if settings.get("fmt") == "wav" else ".mp3"
            if settings.get("batch"):
                # Все дорожки мультитрека: те же имена (в выбранном формате) и подписи, что у партий
                files = []
                for n, part in enumerate(settings["batch"], 1):
                    name = os.path.splitext(part["name"])[0] + ext
                    shift_audio(os.path.join(folder, f"src_{part['name']}"), os.path.join(folder, name),
                                semitones, tempo)
                    os.remove(os.path.join(folder, f"src_{part['name']}"))
                    files.append({"name": name, "label": part["label"]})
                    self.storage.update_job(job_id, status="running", progress=10 + 85 * n // len(settings["batch"]),
                                            stage=f"Подкручиваем колки: {n} из {len(settings['batch'])}")
                self.storage.update_job(job_id, status="done", stage="Готово", progress=100,
                                        result={"files": files})
                return
            shift_audio(os.path.join(folder, "source.mp3"), os.path.join(folder, f"shifted{ext}"),
                        semitones, tempo)
            self.storage.update_job(job_id, status="done", stage="Готово", progress=100, result={
                "files": [{"name": f"shifted{ext}",
                           "label": shift_label(semitones, tempo) + (" · WAV" if ext == ".wav" else "")}]})
        except Exception as error:  # noqa: BLE001
            what = "подготовить трек" if (self.storage.job(job_id).settings or {}).get("mode") == "upload" \
                else "изменить темп и тон"
            self._fail(job_id, f"не получилось {what}: {error}")

    def _run_upload(self, job_id: str, folder: str) -> None:
        """Свой трек в «Мои треки»: mp3 для плеера и мультитрека, сразу же --
        тональность, темп и доли."""
        source = next(os.path.join(folder, f) for f in sorted(os.listdir(folder)) if f.startswith("source."))
        target = os.path.join(folder, "track.mp3")
        self.storage.update_job(job_id, status="running", stage="Настраиваем звук", progress=40)
        subprocess.run(["ffmpeg", "-v", "error", "-y", "-i", source, "-ac", "2", "-b:a", "192k", target],
                       check=True, timeout=600)
        self.storage.update_job(job_id, status="done", stage="Готово", progress=100, result={
            "files": [{"name": "track.mp3", "label": "Оригинал", "seconds": audio_seconds(target)}]})
        self.analyze(job_id, "track.mp3")

    def analyze(self, job_id: str, name: str) -> dict:
        """Разбор версии (тональность, темп, доли, аккорды) с кешем в задаче."""
        job = self.storage.job(job_id)
        cached = ((job.result or {}).get("analysis") or {}).get(name) if job else None
        if cached and cached.get("v") == ANALYSIS_VERSION:
            return cached
        try:
            with HEAVY:
                found = analyze_audio(os.path.join(self.folder(job_id), name))
        except Exception as error:  # noqa: BLE001 -- разбор -- не повод ронять задачу
            found = {"error": str(error)[:200]}
        if name == "harmony.wav" and "error" not in found:
            found = self._with_source_rhythm(job, found)
        with self._analysis_lock:
            job = self.storage.job(job_id)
            result = dict(job.result or {})
            result["analysis"] = {**(result.get("analysis") or {}), name: found}
            self.storage.update_job(job_id, result=result)
        return found

    def _with_source_rhythm(self, job, found: dict) -> dict:
        """Темп и доли -- по треку целиком, аккорды -- по партиям без голоса
        и барабанов. Без барабанов доли плывут (96 BPM читалось как 129), и
        мультитрек расходился со Студией и с метрономом."""
        settings = job.settings or {}
        parent, source = settings.get("from"), settings.get("sourceFile")
        if parent and source and os.path.isfile(os.path.join(self.folder(parent), source)):
            rhythm = self.analyze(parent, source)
        else:
            folder = self.folder(job.id)
            own = next((f for f in sorted(os.listdir(folder)) if f.startswith("source.")), None) \
                if os.path.isdir(folder) else None
            rhythm = self.analyze(job.id, own) if own else {}
        if rhythm.get("beats"):
            found = {**found, "bpm": rhythm.get("bpm"), "beats": rhythm["beats"],
                     "downbeats": rhythm.get("downbeats") or []}
        return found

    def transcribe_later(self, job_id: str, name: str) -> bool:
        """MIDI партии нашей расшифровкой нот (Basic Pitch) -- в фоне, в список
        MIDI той же работы. False -- уже в работе."""
        key = (job_id, name)
        with self._analysis_lock:
            if key in self.transcribing:
                return False
            self.transcribing.add(key)

        def work():
            try:
                from midi2tab import audioin

                folder = self.folder(job_id)
                target = f"{Path(name).stem}.mid"
                audioin.transcribe(os.path.join(folder, name), os.path.join(folder, target))
                with self._analysis_lock:
                    job = self.storage.job(job_id)
                    result = dict(job.result or {})
                    label = label_of((job.settings or {}).get("mode", ""), name)
                    midi = [m for m in result.get("midi") or [] if m["name"] != target]
                    result["midi"] = midi + [{"name": target, "label": label}]
                    self.storage.update_job(job_id, result=result)
            except Exception as error:  # noqa: BLE001
                print(f"[midi] {job_id}/{name}: {error}", file=sys.stderr, flush=True)
            finally:
                with self._analysis_lock:
                    self.transcribing.discard(key)

        self.midi_pool.submit(work)
        return True

    def read_lyrics_later(self, job_id: str, name: str, precise: bool = False, language: str | None = "ru") -> bool:
        """Слова песни с записи -- Whisper на сервере (тот же, что в «Аккордах»),
        в фоне: текст -- в «О треке», слова с таймкодами -- в суфлёр этой
        версии. Голос, если трек уже разделён, слушаем отдельно от музыки.
        False -- уже распознаём."""
        key = (job_id, name)
        with self._analysis_lock:
            if key in self.reading:
                return False
            self.reading.add(key)
            # Отметка в задаче: сервер перезапускается при каждом обновлении
            # сайта, и распознавание (минуты на процессоре) молча обрывалось --
            # ни текста, ни ошибки. По отметке оно продолжится само (resume_lyrics)
            job = self.storage.job(job_id)
            result = dict(job.result or {})
            mark = result.get("lyricsReading") or {}
            result["lyricsReading"] = {"file": name, "at": time.time(), "precise": precise, "language": language,
                                       "tries": int(mark.get("tries") or 0) + 1 if mark.get("file") == name else 1}
            result.pop("lyricsError", None)
            self.storage.update_job(job_id, result=result)

        def work():
            error, started = "", time.time()
            try:
                from midi2tab import lyrics as lyrics_mod

                folder = self.folder(job_id)
                source = vocals_for(self.storage, self.folder, job_id, name) or os.path.join(folder, name)
                with HEAVY:
                    found = lyrics_mod.to_dict(lyrics_mod.transcribe(
                        source, model="large-v3" if precise else lyrics_mod.DEFAULT_MODEL, language=language,
                        cache_dir=os.path.join(self.data_dir, "models"), song=True))
                text, words = whisper_text(found)
                if not text:
                    raise RuntimeError("слов не слышно — похоже, это инструментал")
                with self._analysis_lock:
                    job = self.storage.job(job_id)
                    result = dict(job.result or {})
                    result["lyrics"] = text
                    result["lyricsAuto"] = "precise" if precise else "fast"
                    result["karaoke"] = {**(result.get("karaoke") or {}), name: words}
                    # слова суфлёра -- распознанные: правку текста под них подстроим
                    result["karaokeHeard"] = {**(result.get("karaokeHeard") or {}), name: words}
                    result.pop("lyricsError", None)
                    self.storage.update_job(job_id, result=result)
            except Exception as failure:  # noqa: BLE001
                error = short_error(str(failure))
                print(f"[текст] {job_id}/{name}: {failure}", file=sys.stderr, flush=True)
            finally:
                with self._analysis_lock:
                    job = self.storage.job(job_id)
                    result = {k: v for k, v in (job.result or {}).items() if k != "lyricsReading"}
                    if error:
                        result["lyricsError"] = error
                    self.storage.update_job(job_id, result=result)
                    self.reading.discard(key)
                    self.reading_log = [*self.reading_log, {"трек": job_id[:8], "секунд": round(time.time() - started),
                                                            "ошибка": error or None}][-5:]

        threading.Thread(target=work, daemon=True, name="lyrics").start()
        return True

    LYRICS_TRIES = 3

    def resume_lyrics(self, job) -> bool:
        """Распознавание оборвал перезапуск сервера -- начать заново (до трёх
        раз; дальше честная ошибка вместо вечного «распознаём»)."""
        mark = (job.result or {}).get("lyricsReading")
        if not mark or (job.id, mark.get("file")) in self.reading:
            return False
        if int(mark.get("tries") or 0) >= self.LYRICS_TRIES:
            with self._analysis_lock:
                fresh = self.storage.job(job.id)
                result = {k: v for k, v in (fresh.result or {}).items() if k != "lyricsReading"}
                result["lyricsError"] = "сервер перезапускался во время распознавания — нажмите ещё раз"
                self.storage.update_job(job.id, result=result)
            return False
        return self.read_lyrics_later(job.id, mark["file"], bool(mark.get("precise")), mark.get("language", "ru"))

    def describe(self, job_id: str, name: str, mureka_url: str) -> dict:
        """Стиль и слова готового трека -- для «Повторить» и «Кавер на этот
        трек»: стиль -- song/describe, слова -- сохранённые при создании или
        song/recognize. Кэш -- в задаче, второй раз Mureka не зовём."""
        job = self.storage.job(job_id)
        folder = self.folder(job_id)
        found: dict = {"v": 1}
        try:
            prepared = mureka_source(os.path.join(folder, name), folder)
            try:
                found.update(describe_style(prepared, folder))
            except Exception as error:  # noqa: BLE001 -- без стиля слова всё равно нужны
                found["styleError"] = short_error(str(error))
            settings = job.settings or {}
            stored = ((job.result or {}).get("lyrics") or (settings.get("input") or {}).get("lyrics") or "").strip()
            if stored and settings.get("mode") != "upload":
                found["lyrics"] = stored
            else:
                try:
                    found["lyrics"] = recognize_lyrics({"mureka_url": mureka_url}, prepared)
                except RuntimeError:
                    found["lyrics"] = ""        # инструментал или слов не разобрать
        except Exception as error:  # noqa: BLE001
            found = {"v": 1, "error": short_error(str(error))}
        with self._analysis_lock:
            job = self.storage.job(job_id)
            result = dict(job.result or {})
            result["described"] = {**(result.get("described") or {}), name: found}
            self.storage.update_job(job_id, result=result)
        return found

    def benchmark(self, job_id: str, name: str) -> dict:
        """Сверка с эталоном: трек слушают все модели аккордов, что есть на
        сервере; меры -- в web/benchmark.py. Итог -- рядом с эталоном."""
        from . import benchmark as bench

        job = self.storage.job(job_id)
        entry = dict(((job.result or {}).get("reference") or {}).get(name) or {})
        try:
            with BENCH, HEAVY:
                runs = bench.run_models(os.path.join(self.folder(job_id), name))
            entry["key"] = runs.pop("_key", None)
            entry["tuning"] = runs.pop("_tuning", None)
            entry["scores"] = {model: bench.compare(entry.get("chords") or [], segments)
                               for model, segments in runs.items()}
            entry.pop("error", None)
        except Exception as error:  # noqa: BLE001
            entry["error"] = short_error(str(error))
        entry["pending"] = False
        with self._analysis_lock:
            job = self.storage.job(job_id)
            result = dict(job.result or {})
            result["reference"] = {**(result.get("reference") or {}), name: entry}
            self.storage.update_job(job_id, result=result)
        return entry

    def benchmarking(self, job_id: str, name: str) -> bool:
        with self._analysis_lock:
            return (job_id, "bench:" + name) in self._analyzing

    def benchmark_later(self, job_id: str, name: str) -> bool:
        key = (job_id, "bench:" + name)
        with self._analysis_lock:
            if key in self._analyzing:
                return False
            self._analyzing.add(key)

        def work():
            try:
                self.benchmark(job_id, name)
            finally:
                with self._analysis_lock:
                    self._analyzing.discard(key)

        threading.Thread(target=work, daemon=True).start()
        return True

    def describe_later(self, job_id: str, name: str, mureka_url: str) -> bool:
        key = (job_id, "describe:" + name)
        with self._analysis_lock:
            if key in self._analyzing:
                return False
            self._analyzing.add(key)

        def work():
            try:
                self.describe(job_id, name, mureka_url)
            finally:
                with self._analysis_lock:
                    self._analyzing.discard(key)

        threading.Thread(target=work, daemon=True).start()
        return True

    def analyze_later(self, job_id: str, name: str) -> bool:
        """Запустить разбор в фоне; False -- он уже идёт."""
        key = (job_id, name)
        with self._analysis_lock:
            if key in self._analyzing:
                return False
            self._analyzing.add(key)

        def work():
            try:
                self.analyze(job_id, name)
            finally:
                with self._analysis_lock:
                    self._analyzing.discard(key)

        threading.Thread(target=work, daemon=True).start()
        return True

    def _mureka_wait(self, job_id: str, kind: str, task_id: str, created_at: float,
                     stage: str = "") -> dict:
        """Опрос задачи Mureka до конца; ход -- в задачу сайта."""
        while True:
            status = mureka_call("GET", f"/v1/{kind}/query/{task_id}")
            state = status.get("status")
            if state not in MUREKA_STATES:
                if state != "succeeded":
                    raise RuntimeError(status.get("failed_reason") or state or "нет ответа")
                return status
            elapsed = time.time() - created_at
            self.storage.update_job(job_id, status="running", stage=stage or MUREKA_STATES[state],
                                    progress=min(90, 5 + elapsed / 3))
            if elapsed > JOB_TIMEOUT:
                raise RuntimeError("Mureka не справилась за отведённое время")
            time.sleep(POLL_SECONDS)

    def _start_cover(self, job_id: str) -> None:
        """Обложка рисуется параллельно с музыкой -- к готовой песне она уже есть."""
        job = self.storage.job(job_id)
        settings = job.settings or {}
        if settings.get("coverAsked") or os.path.isfile(os.path.join(self.folder(job_id), "cover.jpg")):
            return
        self.storage.update_job(job_id, settings={**settings, "coverAsked": True})
        task_input = settings.get("input") or {}
        threading.Thread(target=make_cover, daemon=True, args=(
            task_input, job.filename, task_input.get("lyrics", ""), task_input.get("prompt", ""),
            int(job_id[:8], 16))).start()

    def draw_cover(self, job_id: str, upload_url: str) -> bool:
        """Обложка по кнопке -- треку, у которого её нет (не вышла, песня
        сделана до обложек, загруженный трек). Не больше COVER_TRIES раз."""
        job = self.storage.job(job_id)
        settings = dict(job.settings or {})
        tries = int(settings.get("coverTries") or 0)
        if tries >= COVER_TRIES:
            return False
        self.storage.update_job(job_id, settings={**settings, "coverAsked": True, "coverTries": tries + 1})
        task_input = {**(settings.get("input") or {}), "upload_url": upload_url}
        result = job.result or {}
        threading.Thread(target=make_cover, daemon=True, args=(
            task_input, job.filename, task_input.get("lyrics") or result.get("lyrics") or "",
            task_input.get("prompt") or settings.get("prompt") or "",
            int(job_id[:8], 16) + tries + 1)).start()
        return True

    def _separate_vocals(self, job_id: str, settings: dict) -> str:
        """Вокал исходника -- Demucs на нашем воркере (режим stems): партии
        приходят в папку задачи по ссылке загрузки, нужна из них одна."""
        folder = self.folder(job_id)
        vocals = os.path.join(folder, "vocals.mp3")
        if os.path.isfile(vocals):
            return vocals
        remote = settings.get("vocals_remote")
        if not remote:
            endpoint = endpoint_id()
            # нужен только голос -- быстрый «минус» (одна модель, а не цепочка)
            started = call("POST", f"{RUNPOD_API}/{endpoint}/run",
                           {"input": {**settings["input"], "mode": "stems", "parts": "minus"}})
            remote = settings["vocals_remote"] = {"endpoint": endpoint, "id": started["id"]}
            self.storage.update_job(job_id, settings=settings)
        created = self.storage.job(job_id).created_at
        while True:
            status = call("GET", f"{RUNPOD_API}/{remote['endpoint']}/status/{remote['id']}")
            state = status.get("status")
            if state not in STATES:
                break
            elapsed = time.time() - created
            self.storage.update_job(job_id, status="running", stage="Выделяем ваш голос",
                                    progress=min(40, 3 + elapsed / 4))
            if elapsed > JOB_TIMEOUT:
                raise RuntimeError("видеокарта не справилась за отведённое время")
            time.sleep(POLL_SECONDS)
        if state != "COMPLETED" or not (status.get("output") or {}).get("ok") \
                or not os.path.isfile(vocals):
            raise RuntimeError("не получилось выделить голос: "
                               f"{(status.get('output') or {}).get('error') or state}")
        return vocals

    def _run_keep_vocals(self, job_id: str) -> None:
        """Переделка с голосом оригинала. Remix Mureka перепевает песню сам и
        может увести мелодию припева; здесь мелодия и голос остаются точно
        как были: Demucs выделяет вокал, Mureka track/generate пишет под него
        новую аранжировку (две по очереди: на пробном тарифе одна задача
        за раз), сервер сводит вокал с каждой. Минусы тоже отдаём."""
        try:
            job = self.storage.job(job_id)
            settings = dict(job.settings or {})
            task_input = settings.get("input") or {}
            folder = self.folder(job_id)
            self._start_cover(job_id)
            settings = dict(self.storage.job(job_id).settings or {})
            vocals = self._separate_vocals(job_id, settings)
            state = settings.get("keep") or {"ids": []}
            for number in range(1, KEEP_VARIANTS + 1):
                backing = f"backing_{number}.mp3"
                if os.path.isfile(os.path.join(folder, backing)):
                    continue
                stage = f"Mureka пишет аранжировку {number} из {KEEP_VARIANTS}"
                if len(state["ids"]) < number:
                    self.storage.update_job(job_id, status="running", stage=stage)
                    if not state.get("upload"):
                        mureka_audio(vocals, folder)
                        state["upload"] = mureka_upload_for(
                            task_input, os.path.join(folder, "for_mureka.mp3"), "audio")
                    started = mureka_call("POST", "/v1/track/generate", {
                        "generate_type": "Instrumental", "upload_audio_id": state["upload"],
                        "prompt": task_input.get("prompt", "")[:1024]})
                    if not started.get("id"):
                        raise RuntimeError(f"Mureka не приняла задачу: {str(started)[:200]}")
                    state["ids"].append(started["id"])
                    settings["keep"] = state
                    self.storage.update_job(job_id, settings=settings)
                status = self._mureka_wait(job_id, "song", state["ids"][number - 1],
                                           job.created_at, stage)
                choice = next((c for c in status.get("choices") or [] if c.get("url")), None)
                if not choice:
                    raise RuntimeError("Mureka закончила, но аранжировка до сайта не дошла")
                fetch_result(task_input, choice["url"], folder, backing)
            self.storage.update_job(job_id, status="running", stage="Сводим голос с аранжировкой",
                                    progress=95)
            files = []
            for number in range(1, KEEP_VARIANTS + 1):
                backing = os.path.join(folder, f"backing_{number}.mp3")
                if not os.path.isfile(backing):
                    continue
                name = f"restyle_{number}.mp3"
                mix_vocals(vocals, backing, os.path.join(folder, name))
                files.append({"name": name, "label": label_of("restyle", name)})
            if not files:
                raise RuntimeError("Mureka закончила, но аранжировки до сайта не дошли")
            files += [{"name": f"backing_{n}.mp3", "label": label_of("restyle", f"backing_{n}.mp3")}
                      for n in range(1, KEEP_VARIANTS + 1)
                      if os.path.isfile(os.path.join(folder, f"backing_{n}.mp3"))]
            # Остальные партии Demucs и файл для Mureka больше не нужны.
            for name in os.listdir(folder):
                if name.endswith(".mp3") and name not in {f["name"] for f in files} \
                        and name != "vocals.mp3" and not name.startswith("source."):
                    os.remove(os.path.join(folder, name))
            self.storage.update_job(job_id, status="done", stage="Готово", progress=100, result={
                "files": files, "engine": "mureka", "keepVocals": True})
        except Exception as error:  # noqa: BLE001 -- любая ошибка -> деньги назад
            self._fail(job_id, str(error))

    def _run_stems_pro(self, job_id: str) -> None:
        """Глубокое разделение Mureka (audio-separation-2): до 12 партий в wav
        и MIDI каждой. Партии -- в mp3 для прослушивания, MIDI -- отдельными
        файлами (из них табы собираются без распознавания звука) и архивом."""
        import zipfile

        try:
            job = self.storage.job(job_id)
            task_input = (job.settings or {}).get("input") or {}
            folder = self.folder(job_id)
            self.storage.update_job(job_id, status="running", stage="Раскладываем на 12 дорожек",
                                    progress=10)
            source = next(os.path.join(folder, f) for f in sorted(os.listdir(folder))
                          if f.startswith("source."))
            # data URI до 10 МБ: base64 раздувает на треть -- кодируем в 128 кбит/с
            subprocess.run(["ffmpeg", "-v", "error", "-y", "-i", source, "-t", str(MUREKA_MAX_SECONDS),
                            "-ac", "2", "-b:a", "128k", os.path.join(folder, "for_mureka.mp3")],
                           check=True, timeout=300)
            if use_relay():
                out = relay_run({"op": "stem", "source_url": task_input["mureka_url"],
                                 "model": "audio-separation-2"}, timeout=1200)
                if not out.get("ok"):
                    raise RuntimeError(f"Mureka не разделила ({out.get('status')}): "
                                       f"{short_error(out.get('error') or '')}")
                answer = out.get("json") or {}
            else:
                import base64

                data = base64.b64encode(open(os.path.join(folder, "for_mureka.mp3"), "rb").read()).decode()
                answer = mureka_call("POST", "/v1/song/stem", {
                    "url": f"data:audio/mp3;base64,{data}", "model": "audio-separation-2"}, timeout=900)
            self.storage.update_job(job_id, status="running", stage="Забираем партии и MIDI", progress=70)
            for key, name in (("zip_url", "stems.zip"), ("midi_zip_url", "midi.zip")):
                if answer.get(key):
                    fetch_result(task_input, answer[key], folder, name)
            files, midi = [], []
            stems_zip = os.path.join(folder, "stems.zip")
            if os.path.isfile(stems_zip):
                with zipfile.ZipFile(stems_zip) as archive:
                    for entry in archive.namelist():
                        stem = re.sub(r"[^a-z0-9]+", "_", Path(entry).stem.lower()).strip("_")
                        if not entry.lower().endswith((".wav", ".mp3")) or not stem:
                            continue
                        raw = os.path.join(folder, f"raw_{stem}{Path(entry).suffix.lower()}")
                        with archive.open(entry) as src, open(raw, "wb") as dst:
                            shutil.copyfileobj(src, dst)
                        subprocess.run(["ffmpeg", "-v", "error", "-y", "-i", raw, "-b:a", "256k",
                                        os.path.join(folder, f"{stem}.mp3")], check=True, timeout=300)
                        os.remove(raw)
                        files.append({"name": f"{stem}.mp3", "label": STEM_LABELS.get(stem, stem.capitalize())})
            midi_zip = os.path.join(folder, "midi.zip")
            if os.path.isfile(midi_zip):
                with zipfile.ZipFile(midi_zip) as archive:
                    for entry in archive.namelist():
                        stem = re.sub(r"[^a-z0-9]+", "_", Path(entry).stem.lower()).strip("_")
                        if entry.lower().endswith((".mid", ".midi")) and stem:
                            with archive.open(entry) as src, open(os.path.join(folder, f"{stem}.mid"), "wb") as dst:
                                shutil.copyfileobj(src, dst)
                            midi.append({"name": f"{stem}.mid",
                                         "label": f"MIDI · {STEM_LABELS.get(stem, stem.capitalize())}"})
            if not files and not midi:
                raise RuntimeError("Mureka закончила, но партии до сайта не дошли")
            if files and os.path.isfile(stems_zip):
                # Архив Mureka -- WAV, сотни мегабайт: для скачивания пересобираем
                # его из наших mp3 (в разы меньше), исходник не храним
                os.remove(stems_zip)
                with zipfile.ZipFile(stems_zip, "w", zipfile.ZIP_STORED) as archive:
                    for f in files:
                        archive.write(os.path.join(folder, f["name"]), f["name"])
            order = list(STEM_LABELS)
            files.sort(key=lambda f: order.index(f["name"][:-4]) if f["name"][:-4] in order else 99)
            self.storage.update_job(job_id, status="done", stage="Готово", progress=100, result={
                "files": files, "midi": midi, "engine": "mureka", "pro": True,
                "archives": [n for n in ("stems.zip", "midi.zip") if os.path.isfile(os.path.join(folder, n))]})
        except Exception as error:  # noqa: BLE001 -- любая ошибка -> деньги назад
            self._fail(job_id, f"глубокое разделение не удалось: {error}")

    def _run_voice(self, job_id: str) -> None:
        """Мой голос: вокал из записи (Demucs), без пауз, 30 с -> Mureka
        song/vocal-clone -> vocal_id в список голосов человека."""
        try:
            job = self.storage.job(job_id)
            settings = dict(job.settings or {})
            task_input = settings.get("input") or {}
            folder = self.folder(job_id)
            vocals = self._separate_vocals(job_id, settings)
            self.storage.update_job(job_id, status="running", stage="Учим нейросеть вашему тембру",
                                    progress=60)
            sample = os.path.join(folder, "for_mureka.mp3")
            subprocess.run(["ffmpeg", "-v", "error", "-y", "-i", vocals, "-af",
                            "silenceremove=stop_periods=-1:stop_duration=0.4:stop_threshold=-38dB",
                            "-t", "30", "-ac", "1", "-b:a", "192k", sample], check=True, timeout=300)
            name = settings.get("voiceName") or "Мой голос"
            vocal_id = mureka_upload_for(task_input, sample, "", "/v1/song/vocal-clone",
                                         {"description": name[:200]}, key="vocal_id")
            self.storage.add_voice(job.user_id, name, vocal_id, settings.get("consent") or {})
            for extra in os.listdir(folder):
                if extra.endswith(".mp3") and extra != "source.mp3":
                    os.remove(os.path.join(folder, extra))
            self.storage.update_job(job_id, status="done", stage="Готово", progress=100,
                                    result={"files": [], "voice": name})
        except Exception as error:  # noqa: BLE001
            self._fail(job_id, f"не получилось запомнить голос: {error}")

    def _run_mureka(self, job_id: str) -> None:
        """Задача Mureka: переделка (files/upload -> song/remix) или песня с
        нуля (song/generate с текстом, instrumental/generate без него), опрос
        до готовности, результат -- в папку задачи. Задача Mureka хранится
        в задаче сайта: после рестарта опрос продолжается, а не заказывается
        и не оплачивается новая."""
        job = self.storage.job(job_id)
        if ((job.settings or {}).get("input") or {}).get("keep_vocals"):
            self._run_keep_vocals(job_id)
            return
        if (job.settings or {}).get("mode") == "voice":
            self._run_voice(job_id)
            return
        if (job.settings or {}).get("mode") == "stems":
            self._run_stems_pro(job_id)
            return
        try:
            settings = dict(job.settings or {})
            task_input = settings.get("input") or {}
            mode = settings.get("mode", "restyle")
            folder = self.folder(job_id)
            if mode != "extend":
                self._start_cover(job_id)
            settings = dict(self.storage.job(job_id).settings or {})
            remote = settings.get("remote")
            if remote and "id" not in remote:
                # Та же защита, что в _run: рестарт застал задачу между
                # запросом к Mureka и записью её ответа -- неизвестно, ушёл
                # ли запрос. Не повторяем его вслепую, падаем с возвратом
                # денег, как при любой другой ошибке.
                raise RuntimeError("прервано перед самой отправкой в Mureka — попробуйте ещё раз")
            if not remote:
                settings["remote"] = {"pending": True}
                self.storage.update_job(job_id, status="running", settings=settings,
                                        stage="Отправляем в Mureka", progress=3)
                try:
                    remote = self._mureka_start(mode, task_input, folder)
                except MurekaNoMoney:
                    if self._to_ace(job_id, mode):
                        return
                    raise RuntimeError("генерация временно недоступна — пополняем счёт "
                                       "нейросети, попробуйте позже") from None
                settings["remote"] = remote
                self.storage.update_job(job_id, settings=settings)
            status = self._mureka_wait(job_id, remote.get("kind", "song"), remote["id"],
                                       job.created_at)
            prefix = {"create": "create", "extend": "extend"}.get(mode, "restyle")
            files = []
            for number, choice in enumerate(status.get("choices") or [], 1):
                if not choice.get("url"):
                    continue
                name = f"{prefix}_{number}.mp3"
                fetch_result(task_input, choice["url"], folder, name)
                if os.path.isfile(os.path.join(folder, name)):
                    # id песни у Mureka -- чтобы потом её продлить (song/extend)
                    files.append({"name": name, "label": label_of(prefix, name),
                                  "seconds": round((choice.get("duration") or 0) / 1000),
                                  "mid": choice.get("id"), "ms": choice.get("duration")})
            if not files:
                raise RuntimeError("Mureka закончила, но версии до сайта не дошли")
            self.storage.update_job(job_id, status="done", stage="Готово", progress=100, result={
                "files": files, "engine": "mureka", "model": status.get("model"),
                "lyrics": task_input.get("lyrics", ""),
                "seconds": (status.get("finished_at") or 0) - (status.get("created_at") or 0)})
        except Exception as error:  # noqa: BLE001 -- любая ошибка -> деньги назад
            self._fail(job_id, str(error))

    def _run_suno(self, job_id: str) -> None:
        """Новая нейросеть через GenAPI. Номер запроса хранится в задаче -- после
        рестарта опрос продолжается, а не заказывается новый. Файлы -- сразу к
        себе (ссылки GenAPI живут сутки).

        create/restyle -- песня с нуля и кавер своей записи; extend -- продлить
        её песню; continue -- продолжить свою запись; stems (parts=12) -- 12
        дорожек её песни; wav и karaoke -- WAV и текст в такт для версии
        трека-родителя (служебные задачи: в «Моих треках» их не видно)."""
        from . import genapi
        try:
            job = self.storage.job(job_id)
            settings = dict(job.settings or {})
            task_input = settings.get("input") or {}
            mode = settings.get("mode", "create")
            folder = self.folder(job_id)
            remote = settings.get("remote")
            if remote and "id" not in remote:
                raise RuntimeError("прервано перед самой отправкой в нейросеть — попробуйте ещё раз")
            if not remote:
                settings["remote"] = {"engine": "suno", "pending": True}
                self.storage.update_job(job_id, status="running", settings=settings,
                                        stage="Отправляем в нейросеть", progress=3)
                params = self._hit_params(job, mode, task_input, folder)
                try:
                    rid = genapi.start(genapi.SUNO, params)
                except RuntimeError as error:   # в том числе GenApiNoMoney
                    if mode in ("create", "restyle") and self._from_suno(job_id, mode, str(error)):
                        return
                    if mode == "stems" and self._fallback_stems(job_id, str(error)):
                        return
                    if isinstance(error, genapi.GenApiNoMoney):
                        raise RuntimeError("генерация временно недоступна — пополняем счёт нейросети, "
                                           "попробуйте позже") from None
                    raise
                remote = {"engine": "suno", "id": rid, "model": params["model"], "at": params.get("continue_at")}
                settings["remote"] = remote
                self.storage.update_job(job_id, settings=settings)
            started = time.time()
            # дорожки и WAV считаются дольше песни (пробы: 4 и 1 минута)
            speed = {"stems": 0.35, "wav": 1.2, "karaoke": 15}.get(mode, 1.2)

            def progress(stage: str, seconds: float) -> None:
                if self._cancelled(job_id):
                    raise JobCancelled()
                label = "Отделяем голос от музыки" if task_input.get("parts") == "minus" else STAGES_HIT.get(mode, stage)
                waited = time.time() - job.created_at
                if mode == "stems" and waited > 6 * 60:
                    label += " — у нейросети очередь, обычно до 30 минут; можно закрыть страницу"
                # полоска растёт всё медленнее и не замирает на одном месте
                self.storage.update_job(job_id, status="running", stage=label,
                                        progress=round(5 + 90 * (1 - math.exp(-seconds * speed / 90)), 1))

            limit = HIT_TIMEOUT.get(mode, HIT_TIMEOUT_SONG)
            try:
                state = genapi.wait(remote["id"], timeout=max(60, limit - (time.time() - job.created_at)),
                                    every=POLL_SECONDS, progress=progress)
            except RuntimeError as error:
                if mode == "stems" and self._fallback_stems(job_id, str(error)):
                    return
                if isinstance(error, genapi.GenApiRefused):
                    # отказ -- виден человеку дольше обычной ошибки и с формулировкой
                    fresh = self.storage.job(job_id)
                    self.storage.update_job(job_id, settings={**(fresh.settings or {}), "refusal": error.answer[:300]})
                    raise RuntimeError(genapi.explain(error.answer, mode, bool(task_input.get("persona_id")))) from None
                if "не справился за отведённое время" in str(error):
                    raise RuntimeError("нейросеть сейчас перегружена и не ответила вовремя — попробуйте позже") from None
                raise
            try:
                result = self._hit_collect(job, mode, state, folder, task_input, remote)
            except Exception as error:  # noqa: BLE001 -- файлы не скачались (29.10: BlobNotFound)
                if mode == "stems" and self._fallback_stems(job_id, str(error)):
                    return
                raise
            self.storage.update_job(job_id, status="done", stage="Готово", progress=100, result={
                **result, "engine": "suno", "model": remote.get("model", ""), "genapiCost": state.get("cost") or 0,
                "seconds": round(state.get("runtime") or time.time() - started, 1)})
            if mode in ("create", "restyle", "continue") and not os.path.isfile(os.path.join(folder, "cover.jpg")):
                self._start_cover(job_id)
        except JobCancelled:
            return                     # остановили по кнопке -- деньги уже вернул cancel()
        except Exception as error:  # noqa: BLE001 -- любая ошибка -> деньги назад
            self._fail(job_id, str(error))

    def _cancelled(self, job_id: str) -> bool:
        job = self.storage.job(job_id)
        return bool(job and (job.settings or {}).get("cancelled"))

    def cancel(self, job_id: str) -> None:
        """Остановить задачу по кнопке: отметка в задаче (её видят циклы
        ожидания и выходят), отмена на видеокарте, деньги -- назад."""
        job = self.storage.job(job_id)
        settings = dict(job.settings or {})
        settings["cancelled"] = True
        self.storage.update_job(job_id, settings=settings)
        remote = settings.get("remote") or {}
        if remote.get("endpoint") and remote.get("id"):
            try:
                call("POST", f"{RUNPOD_API}/{remote['endpoint']}/cancel/{remote['id']}", {})
            except Exception as error:  # noqa: BLE001 -- задача и так остановлена у нас
                print(f"отмена на RunPod не прошла: {error}", file=sys.stderr, flush=True)
        self._fail(job_id, "остановлено")
        stopped = self.storage.job(job_id)
        self.storage.update_job(job_id, error=(stopped.error or "").replace("Не получилось: остановлено.", "Остановлено.", 1))

    def _fallback_stems(self, job_id: str, why: str) -> bool:
        """12 дорожек (или минус) новой нейросети не пришли -- та же задача
        уходит на наше разделение (Demucs на видеокарте RunPod): человек
        ничего не переспрашивает, разница в цене возвращается сразу."""
        print(f"12 дорожек не пришли ({job_id}): {why} -- делим своим разделением", file=sys.stderr, flush=True)
        job = self.storage.job(job_id)
        settings = dict(job.settings or {})
        parent = self.folder(settings.get("from", ""))
        source = os.path.join(parent, settings.get("sourceFile", ""))
        if not settings.get("from") or not os.path.isfile(source):
            return False
        shutil.copyfile(source, os.path.join(self.folder(job_id), "source.mp3"))
        task_input = {k: v for k, v in (settings.get("input") or {}).items()
                      if k not in ("audio_id", "task_id", "file", "parts")}
        minus = settings.get("parts") == "minus"
        task_input.update(mode="stems", cost_key="stems", **({"parts": "minus"} if minus else {}))
        # разница -- сразу назад: наше разделение дешевле
        by_pack = int(settings.get("charged_credit") or 0)
        charged = float(settings.get("charged") or 0)
        if by_pack > credit_cost("stems"):
            self.storage.add_studio_credits(job.user_id, by_pack - credit_cost("stems"))
            settings["charged_credit"] = credit_cost("stems")
        elif charged > SERVICES["stems"].price:
            self.storage.add_balance(job.user_id, charged - SERVICES["stems"].price)
            settings["charged"] = SERVICES["stems"].price
        settings.update(input=task_input, fellBack="suno", title="Разделение на партии")
        for key in ("engine", "remote", "parts"):
            settings.pop(key, None)
        if minus:
            settings["parts"] = "minus"
        self.storage.update_job(job_id, settings=settings, status="running", progress=3,
                                stage="Делим своим разделением")
        self._run(job_id)
        return True

    def _hit_params(self, job, mode: str, task_input: dict, folder: str) -> dict:
        from . import genapi
        voice = task_input.get("voice", "")
        lyrics = without_voice_marks(task_input.get("lyrics", "")).strip()
        style = suno_style(task_input.get("prompt", ""), voice)
        model = "v6-wild" if task_input.get("wild") else ""
        common = dict(title=job.filename, style=style, lyrics=lyrics, instrumental=not lyrics,
                      gender={"male": "m", "female": "f"}.get(voice, ""), negative=task_input.get("negative", ""),
                      style_weight=task_input.get("style_influence"), weirdness=task_input.get("weirdness"),
                      model=model)
        if mode in ("restyle", "continue"):
            source = next(os.path.join(folder, f) for f in sorted(os.listdir(folder)) if f.startswith("source."))
            prepared = mureka_source(source, folder)          # mp3 до 350 с -- его и заберёт GenAPI
            upload = mp3_link(task_input.get("mureka_url", ""))
            if mode == "restyle":
                return with_persona(genapi.suno_params("cover", **common, upload_url=upload,
                                                       audio_weight=task_input.get("audio_influence")),
                                    task_input)
            # продолжить с конца записи (или с выбранной секунды): GenAPI
            # просит «больше 0 и меньше длительности»
            length = audio_length(prepared)
            at = float(task_input.get("at") or 0) or length - 0.5
            return genapi.suno_params("upload_extend", **common, upload_url=upload,
                                      continue_at=max(1.0, min(at, length - 0.5)))
        if mode == "extend":
            return genapi.suno_params("extend", **common, audio_id=task_input["audio_id"],
                                      continue_at=max(1.0, float(task_input.get("extend_at") or 0)))
        if mode in ("stems", "wav", "karaoke"):
            task = {"stems": "vocal_removal", "wav": "wav", "karaoke": "timestamped_lyrics"}[mode]
            return {"model": genapi.SUNO_MODEL, "task": task, "translate_input": False,
                    "audio_id": task_input["audio_id"], "task_id": task_input["task_id"],
                    **({"separation_type": "separate_vocal" if task_input.get("parts") == "minus" else "split_stem"}
                       if mode == "stems" else {})}
        return with_persona(genapi.suno_params("generate", **common), task_input)

    def _hit_collect(self, job, mode: str, state: dict, folder: str, task_input: dict, remote: dict) -> dict:
        """Ответ GenAPI -> файлы и результат задачи."""
        from . import genapi
        found = genapi.tracks(state)
        if mode == "karaoke":
            words = karaoke_words(state)
            if not words:
                raise RuntimeError("нейросеть не нашла слов в этой версии")
            self._to_parent(job, "karaoke", task_input["file"], words)
            return {"files": [], "words": len(words)}
        if mode == "wav":
            if not found:
                raise RuntimeError("WAV не пришёл")
            parent = self.folder(job.settings["from"])
            name = task_input["file"].rsplit(".", 1)[0] + ".wav"
            genapi.download(found[0]["url"], os.path.join(parent, name))
            self._to_parent(job, "wav", task_input["file"], name)
            return {"files": []}
        if mode == "stems":
            files = []
            minus = task_input.get("parts") == "minus"
            for number, track in enumerate(found, 1):
                # ход видно и здесь: 12 файлов качаются с хранилища GenAPI
                self.storage.update_job(job.id, stage=f"Забираем дорожки: {number} из {len(found)}",
                                        progress=min(99, 92 + number * 7 / max(1, len(found))))
                stem = HIT_STEMS.get(track.get("label", ""))
                if not stem or (stem == "instrumental" and not minus):   # минус -- только в «минус и голос»
                    continue
                # формат -- как прислала нейросеть (сейчас MP3; пришлёт WAV --
                # сохраним WAV без пересжатия)
                ext = os.path.splitext(urllib.parse.urlsplit(track["url"]).path)[1].lower()
                ext = ext if ext in (".mp3", ".wav", ".flac") else ".mp3"
                path = os.path.join(folder, f"{stem}{ext}")
                genapi.download(track["url"], path)
                if silent(path):            # инструмента в песне нет -- дорожка тишины
                    os.remove(path)
                    continue
                files.append({"name": f"{stem}{ext}", "label": STEM_LABELS.get(stem, stem)})
            if not files:
                raise RuntimeError("дорожки не пришли")
            order = list(HIT_STEMS.values())
            files.sort(key=lambda f: order.index(os.path.splitext(f["name"])[0]))
            return {"files": files, "pro": not minus}
        prefix = {"create": "create", "extend": "extend", "continue": "continue"}.get(mode, "restyle")
        files, image = [], ""
        head = None
        if mode == "extend":
            head = os.path.join(folder, "source.mp3")
        elif mode == "continue":
            head = os.path.join(folder, "for_mureka.mp3")
        for number, track in enumerate(found, 1):
            name = f"{prefix}_{number}.mp3"
            path = os.path.join(folder, name)
            genapi.download(track["url"], path)
            stitched = bool(head and remote.get("at") and os.path.isfile(head))
            if stitched:
                # нейросеть присылает только новый кусок -- приклеиваем начало
                stitch(head, float(remote["at"]), path)
            files.append({"name": name, "label": label_of(prefix, name), "seconds": audio_seconds(path),
                          # склейка: у нейросети -- только новый кусок, её разделение,
                          # WAV и суфлёр были бы без начала песни -- для них наш путь
                          **({"stitched": True} if stitched else {}),
                          **({"sunoId": track["id"]} if track["id"] else {}),
                          **({"sunoTask": track["task"]} if track.get("task") else {})})
            image = image or track.get("image", "")
        if not files:
            raise RuntimeError("Нейросеть закончила, но версии до сайта не дошли")
        if image and mode in ("create", "restyle", "continue") and not os.path.isfile(os.path.join(folder, "cover.jpg")):
            try:
                genapi.download(image, os.path.join(folder, "cover.jpg"))
            except Exception as error:  # noqa: BLE001 -- обложка -- украшение
                print(f"обложка не скачалась: {error}", file=sys.stderr, flush=True)
        return {"files": files, "lyrics": task_input.get("lyrics", "")}

    def _to_parent(self, job, key: str, file: str, value) -> None:
        """WAV и текст в такт -- к версии трека-родителя (result[key][файл])."""
        parent = self.storage.job(job.settings["from"])
        result = dict(parent.result or {})
        result[key] = {**(result.get(key) or {}), file: value}
        self.storage.update_job(parent.id, result=result)

    def _from_suno(self, job_id: str, mode: str, why: str) -> bool:
        """Suno не принял задачу (кончились деньги GenAPI, сбой у них): та же
        задача -- на YuE2, за ту же цену, без повторной загрузки."""
        from . import genapi
        print(f"Suno не взял задачу {job_id}: {why} -- переходим на YuE2", file=sys.stderr, flush=True)
        job = self.storage.job(job_id)
        settings = dict(job.settings or {})
        task_input = dict(settings.get("input") or {})
        if not yue2_public() or (mode == "create" and not task_input.get("lyrics", "").strip()):
            return False
        voice = VOICES.get(task_input.get("voice", ""), ("", ""))[1]
        task_input["prompt"] = ", ".join(p for p in (english_style(task_input.get("prompt", "")), voice)
                                         if p)[:1024]
        task_input.update(closeness="melody", cfg_scale=1.0, creativity=0.5)
        # почему Suno не взял -- в задаче (видно в проверке здоровья), не только в журнале
        settings.update(engine="yue2", input=task_input, fellBack="suno", fellBackWhy=genapi.neutral(why)[:300])
        settings.pop("remote", None)
        self.storage.update_job(job_id, settings=settings, status="running", progress=3,
                                stage="Делаем на своём движке")
        self._run(job_id)
        return True

    def _to_ace(self, job_id: str, mode: str) -> bool:
        """У Mureka кончились деньги: та же задача уходит на ACE-Step, за ту
        же цену и без повторной загрузки. False -- у ACE-Step такого нет
        (продление, «как в образце», голос оригинала), задача падает с
        возвратом денег."""
        job = self.storage.job(job_id)
        settings = dict(job.settings or {})
        task_input = dict(settings.get("input") or {})
        if task_input.get("keep_vocals") or task_input.get("reference") or task_input.get("vocal_id"):
            return False
        # Раз в полчаса сайт снова пробует Mureka; денег всё ещё нет -- эта
        # задача сразу уходит на YuE2 (yue2_public), а не падает
        if (yue2_public() and mode in ("create", "restyle")
                and (mode == "restyle" or task_input.get("lyrics", "").strip())):
            voice = VOICES.get(task_input.get("voice", ""), ("", ""))[1]
            task_input["prompt"] = ", ".join(p for p in (english_style(task_input.get("prompt", "")), voice)
                                             if p)[:1024]
            task_input.update(closeness="melody", cfg_scale=1.0, creativity=0.5)
            settings.update(engine="yue2", input=task_input, fellBack="mureka")
            settings.pop("remote", None)
            self.storage.update_job(job_id, settings=settings, status="running", progress=3,
                                    stage="Делаем на своём движке")
            self._run(job_id)
            return True
        if not ace_fallback():
            return False
        if mode == "restyle":
            task_input.update(runpod_restyle_recipe(float(task_input.get("audio_influence", 0.5)), 0.0))
        elif mode != "create" or not ace_create_open():
            return False
        # Голос у ACE-Step -- только словами в описании стиля
        voice = VOICES.get(task_input.get("voice", ""), ("", ""))[1]
        task_input["prompt"] = ", ".join(p for p in (task_input.get("prompt", ""), voice) if p)[:1024]
        settings.update(engine="runpod", input=task_input, fellBack="mureka")
        settings.pop("remote", None)
        self.storage.update_job(job_id, settings=settings, status="running", progress=3,
                                stage="Делаем на своём движке")
        self._run(job_id)
        return True

    def _mureka_start(self, mode: str, task_input: dict, folder: str) -> dict:
        voice, lyrics, gender = voice_plan(task_input.get("voice", ""),
                                           task_input.get("lyrics", "")[:5000])
        prompt = ", ".join(p for p in (task_input.get("prompt", ""),
                                       VOICES.get(voice, ("", ""))[1]) if p)[:1024]
        if mode != "create":
            # Пометки партий Mureka понимает только в song/generate (вместе с
            # gender). Кавер (remix) и продление их поют как слова: «together»
            # в каждой строке припева (владелец, 08.10). Дуэт там -- описанием
            # в prompt («duet, male and female vocals»), текст -- чистый.
            lyrics = without_voice_marks(lyrics)
        if mode == "extend":
            started = mureka_call("POST", "/v1/song/extend", {
                "song_id": task_input["song_id"], "lyrics": lyrics[:3000],
                "extend_at": int(task_input.get("extend_at") or 0)})
            if not started.get("id"):
                raise RuntimeError(f"Mureka не приняла задачу: {str(started)[:200]}")
            return {"engine": "mureka", "id": started["id"], "kind": "song"}
        if mode == "create":
            if lyrics.strip():
                body = {"lyrics": lyrics, "model": MUREKA_SONG_MODEL, "n": 2}
                # Образец стиля (reference_id) Mureka не сочетает с описанием,
                # а голос (vocal_id) -- сочетает и с тем, и с другим.
                if task_input.get("reference"):
                    source = next(os.path.join(folder, f) for f in sorted(os.listdir(folder))
                                  if f.startswith("source."))
                    body["reference_id"] = mureka_upload_for(
                        task_input, mureka_source(source, folder), "reference")
                else:
                    body["prompt"] = prompt
                if task_input.get("vocal_id"):
                    body["vocal_id"] = task_input["vocal_id"]
                elif gender:
                    body["gender"] = gender
                started = mureka_call("POST", "/v1/song/generate", body)
                kind = "song"
            else:
                started = mureka_call("POST", "/v1/instrumental/generate", {
                    "prompt": task_input.get("prompt", "")[:1024], "model": MUREKA_SONG_MODEL, "n": 2})
                kind = "instrumental"
        else:
            source = next(os.path.join(folder, f) for f in sorted(os.listdir(folder))
                          if f.startswith("source."))
            prepared = mureka_source(source, folder)
            if not lyrics.strip():
                # remix поёт по тексту: не вставили -- распознаём слова сами
                # (song/recognize, $0.01), так советует документация Mureka.
                lyrics = recognize_lyrics(task_input, prepared)
                task_input["lyrics"] = lyrics
            upload_id = mureka_upload_for(task_input, prepared, "remix")
            started = mureka_call("POST", "/v1/song/remix", {
                "upload_audio_id": upload_id, "prompt": prompt, "lyrics": lyrics, "n": 2})
            kind = "song"
        if not started.get("id"):
            raise RuntimeError(f"Mureka не приняла задачу: {str(started)[:200]}")
        return {"engine": "mureka", "id": started["id"], "kind": kind}

    def _finish(self, job_id: str, output: dict, status: dict) -> None:
        job = self.storage.job(job_id)
        mode = (job.settings or {}).get("mode", "")
        folder = self.folder(job_id)
        files, midi = [], []
        for item in output.get("files") or []:
            name = safe_file_name(item.get("name", ""))
            if not name or not os.path.isfile(os.path.join(folder, name)):
                continue
            # MIDI от YuE2/SheetSage2 -- не версии трека, а «MIDI партий» (с табами)
            if name.endswith(".mid") and (job.settings or {}).get("engine") == "yue2":
                midi.append({"name": name, "label": MIDI_LABELS.get(name[:-4], label_of(mode, name).replace(
                    "Вариант", "Ноты варианта"))})
            else:
                files.append({"name": name, "label": label_of(mode, name)})
        if not files and not midi:
            raise RuntimeError("Воркер закончил, но файлы до сайта не дошли")
        order = list(STEM_LABELS)
        files.sort(key=lambda f: order.index(f["name"][:-4]) if f["name"][:-4] in order else 99)
        info = output.get("info") or {}
        analysis = self._align_midi(job_id, folder, midi) if midi else {}
        self.storage.update_job(job_id, status="done", stage="Готово", progress=100, result={
            "files": files,
            **({"analysis": analysis} if analysis else {}),
            # YuE2: слова (присланные или распознанные) и то, что SheetSage2
            # услышал в исходнике, -- аккорды, тональность, части песни
            **({"lyrics": info["lyrics"]} if info.get("lyrics") else {}),
            **({"engine": "yue2", "sheet": {k: info.get(k) for k in ("chords", "key", "structure")},
                "midi": midi, "abc": info.get("abc") or "", "yue2": info.get("settings") or {}}
               if info.get("engine") == "yue2" else {}),
            "gpuSeconds": round((status.get("executionTime") or 0) / 1000, 1),
            # С чем работала нейросеть: темп, тональность, модель, крутилки.
            "settings": (output.get("info") or {}).get("settings") or {},
            "waitSeconds": round((status.get("delayTime") or 0) / 1000, 1),
        })

    def _align_midi(self, job_id: str, folder: str, midi: list) -> dict:
        """MIDI нот YuE2 -- на доли записи, посчитанные здесь, тем же разбором,
        что у карточки трека и метронома (кэш analysis). Воркер считает доли
        сам, но Beat This на другом декодере mp3 даёт другую сетку (258 долей
        против 254, 06.10) -- и метроном опять расходился с MIDI. Ноты при
        этом не двигаются, меняется только карта темпа и такты."""
        from midi2tab import beatgrid

        names = os.listdir(folder)
        source = next((f for f in sorted(names) if f.startswith("source.")), "")
        analysis = {}
        for item in midi:
            audio = item["name"][:-4] + ".mp3"
            if audio not in names:
                audio = source               # ноты исходника («Ноты, аккорды и MIDI»)
            if not audio:
                continue
            if audio not in analysis:
                self.storage.update_job(job_id, stage="Свожу ноты с долями песни...")
                try:
                    with HEAVY:
                        analysis[audio] = analyze_audio(os.path.join(folder, audio))
                except Exception as error:  # noqa: BLE001 -- без сетки, но с нотами
                    analysis[audio] = {"error": str(error)[:200]}
            found = analysis[audio]
            if len(found.get("beats") or []) < 4:
                continue
            path = os.path.join(folder, item["name"])
            try:
                with open(path, "rb") as f:
                    data = beatgrid.retime(f.read(), found["beats"],
                                           downbeat=(found.get("downbeats") or [None])[0])
                with open(path, "wb") as f:
                    f.write(data)
            except Exception as error:  # noqa: BLE001
                print(f"[studio] {item['name']}: доли не сведены ({error!r})", file=sys.stderr, flush=True)
        return {name: found for name, found in analysis.items() if "error" not in found}

    def _fail(self, job_id: str, reason: str) -> None:
        job = self.storage.job(job_id)
        if job is None:
            return
        charged = float((job.settings or {}).get("charged") or 0)
        by_pack = int((job.settings or {}).get("charged_credit") or 0)
        note = ""
        # claim_studio_refund снимает отметку "списано" одним атомарным
        # запросом и говорит, снял ли её именно этот вызов -- см. его
        # докстринг про узкое окно при падении процесса между возвратом и
        # отметкой, которое иначе возвращало бы деньги или генерацию дважды.
        if self.storage.claim_studio_refund(job_id):
            if by_pack:
                self.storage.add_studio_credits(job.user_id, by_pack)
                note = " Генерацию вернули в пакет."
            elif charged:
                self.storage.add_balance(job.user_id, charged)
                note = f" Списанные {charged:.0f} ₽ вернули на баланс."
        # когда не получилось: сообщение видно ERROR_SHOWN секунд, потом пропадает (владелец, 29.10)
        fresh = self.storage.job(job_id)
        self.storage.update_job(job_id, status="error", stage="", error=(
            f"Не получилось: {reason[:700]}.{note}"), settings={**(fresh.settings or {}), "failedAt": time.time()})
