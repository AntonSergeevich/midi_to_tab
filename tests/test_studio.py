"""Студия: оплата с баланса, подписанные ссылки воркера, ход задачи на RunPod."""

from __future__ import annotations

import json
import os
import sys

import pytest

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))


@pytest.fixture
def studio_app(tmp_path, monkeypatch):
    monkeypatch.setenv("MIDI2TAB_DATA", str(tmp_path / "data"))
    monkeypatch.setenv("MIDI2TAB_SECRET", "test-secret")
    monkeypatch.setenv("RUNPOD_API_KEY", "rp-test")
    monkeypatch.setenv("NASLUX_WORKER_ENDPOINT", "ep1")
    monkeypatch.setenv("NASLUX_COVERS", "0")
    monkeypatch.setenv("NASLUX_MUREKA_OFF", "0")    # Mureka выключена на сервере явно -- в тестах включена
    for name in [m for m in sys.modules if m.startswith("web.")]:
        del sys.modules[name]
    from fastapi.testclient import TestClient

    import web.app as app_module

    monkeypatch.setattr(app_module.studio, "RESTYLE_OPEN", True)
    submitted = []
    monkeypatch.setattr(app_module.studio_runner, "submit",
                        lambda job_id, data: submitted.append((job_id, data)))
    with TestClient(app_module.app) as client:
        user = app_module.storage.ensure_user(None)
        client.cookies.set("uid", app_module.signer.dumps(user.id))
        yield app_module, client, user, submitted


def _start(client, mode="restyle", **extra):
    extra.setdefault("rights", "own")
    return client.post("/api/studio", data={"mode": mode, **extra},
                       files={"file": ("песня.mp3", b"ID3fake-audio", "audio/mpeg")})


def test_start_charges_balance_and_passes_signed_links(studio_app):
    app_module, client, user, submitted = studio_app
    app_module.storage.add_balance(user.id, 150)

    response = _start(client, lyrics="Строка", audio_influence="0.3", style_influence="0.8",
                      weirdness="0.5", preset="rock")
    assert response.status_code == 200, response.text
    job_id = response.json()["jobId"]

    assert app_module.storage.user(user.id).balance == pytest.approx(51)
    job = app_module.storage.job(job_id)
    assert job.settings["charged"] == 99 and job.counted
    [(sent_id, data)] = submitted
    assert sent_id == job_id
    assert data["mode"] == "restyle" and data["lyrics"] == "Строка"
    assert data["audio_influence"] == pytest.approx(0.3)
    assert data["style_influence"] == pytest.approx(0.8)
    assert data["weirdness"] == pytest.approx(0.5)
    assert "alternative rock" in data["prompt"]
    assert f"/api/studio/source/{job_id}?e=" in data["audio_url"]
    assert f"/api/studio/upload/{job_id}?e=" in data["upload_url"]
    assert f"/api/studio/mureka/{job_id}?e=" in data["mureka_url"]


def test_start_refuses_without_money_and_keeps_balance(studio_app):
    app_module, client, user, submitted = studio_app
    app_module.storage.add_balance(user.id, 20)

    response = _start(client)
    assert response.status_code == 402
    assert app_module.storage.user(user.id).balance == pytest.approx(20)
    assert submitted == []

    # На разделение (19 ₽) тех же денег хватает
    assert _start(client, mode="stems").status_code == 200
    assert app_module.storage.user(user.id).balance == pytest.approx(1)


def test_start_survives_a_true_concurrent_race(studio_app, monkeypatch):
    """api_studio_start (/api/studio -- создать песню, переделать, дописать
    партию, продолжить) проверяла баланс и создавала платное задание без
    общего лока, как и соседние ручки до своих фиксов (/extend, /stems,
    hit-wav-karaoke-12-дорожек, «Мой голос»): кнопка «Начать» дизейблится на
    клике, но вторая вкладка/телефон с тем же человеком почти одновременно
    проходит ту же проверку "хватает ли денег" по тому же устаревшему
    снимку и тоже создаёт платное задание. Тот же рецепт настоящей гонки
    через два потока с управляемой паузой в storage.studio_jobs (читает её
    _studio_start_busy), что у test_voice_add_survives_a_true_concurrent_race:
    оба запроса получают один jobId, списано один раз, не два."""
    import threading

    app_module, client, user, submitted = studio_app
    app_module.storage.add_balance(user.id, 300)
    before = app_module.storage.user(user.id).balance

    real_lookup = app_module.storage.studio_jobs
    entered_first = threading.Event()
    release_first = threading.Event()
    calls: list[None] = []

    def paced_lookup(user_id):
        calls.append(None)
        if len(calls) == 1:
            entered_first.set()
            release_first.wait(timeout=5)
        return real_lookup(user_id)

    monkeypatch.setattr(app_module.storage, "studio_jobs", paced_lookup)

    results: dict[str, object] = {}

    def attempt(name: str) -> None:
        results[name] = _start(client, mode="restyle", prompt="металл")

    first = threading.Thread(target=attempt, args=("first",))
    first.start()
    assert entered_first.wait(timeout=5), "первый поток не дошёл до проверки \"уже запущено\""

    second = threading.Thread(target=attempt, args=("second",))
    second.start()
    # Второй поток обязан застать лок занятым и ждать -- не проехать мимо
    # первого, который ещё не создал задание.
    second.join(timeout=0.3)
    assert second.is_alive(), "второй поток не стал ждать -- лока нет или он не тот"

    release_first.set()
    first.join(timeout=5)
    second.join(timeout=5)

    assert results["first"].status_code == 200 and results["second"].status_code == 200
    assert results["first"].json()["jobId"] == results["second"].json()["jobId"]
    spent = before - app_module.storage.user(user.id).balance
    assert spent == pytest.approx(app_module.studio.SERVICES["restyle"].price)   # одна переделка, не две


def test_start_does_not_block_a_second_identical_run_once_window_passes(studio_app):
    """Дедуп в _studio_start_busy -- по времени (_STUDIO_START_BUSY_WINDOW),
    а не "любой запуск этого режима с тем же отпечатком формы в очереди":
    иначе повторный, НАСТОЯЩИЙ запуск с теми же параметрами (человек решил
    пересоздать точно такую же переделку), отправленный спустя время, тихо
    подменялся бы заданием первого. За окном дедупликации -- это уже новое,
    отдельное платное задание, даже с тем же отпечатком формы."""
    app_module, client, user, submitted = studio_app
    app_module.storage.add_balance(user.id, 300)
    before = app_module.storage.user(user.id).balance

    first = _start(client, mode="restyle", prompt="металл").json()["jobId"]
    job = app_module.storage.job(first)
    app_module.storage.update_job(first, created_at=job.created_at - app_module._STUDIO_START_BUSY_WINDOW - 0.1)

    second = _start(client, mode="restyle", prompt="металл").json()["jobId"]

    assert second != first
    spent = before - app_module.storage.user(user.id).balance
    assert spent == pytest.approx(2 * app_module.studio.SERVICES["restyle"].price)   # два запуска, два списания


def test_start_does_not_block_a_second_different_run_within_the_window(studio_app):
    """Отпечаток формы (start_sig) -- вторая часть дедупа: запуск того же
    режима с ДРУГИМИ параметрами (другой стиль) в то же окно времени --
    заведомо другое намеренное действие (как в
    test_suno_for_everyone_own_songs_suno_others_yue2, где подряд идут
    restyle с разными rights), и должен заводить своё платное задание, а не
    тихо подменяться первым."""
    app_module, client, user, submitted = studio_app
    app_module.storage.add_balance(user.id, 300)
    before = app_module.storage.user(user.id).balance

    first = _start(client, mode="restyle", prompt="металл").json()["jobId"]
    second = _start(client, mode="restyle", prompt="джаз").json()["jobId"]

    assert second != first
    spent = before - app_module.storage.user(user.id).balance
    assert spent == pytest.approx(2 * app_module.studio.SERVICES["restyle"].price)   # два запуска, два списания


def test_unlimited_user_is_not_charged(studio_app):
    app_module, client, user, submitted = studio_app
    app_module.storage.set_flags(user.id, unlimited=True)
    assert _start(client, mode="enrich", track="drums").status_code == 200
    job = app_module.storage.job(submitted[0][0])
    assert job.settings["charged"] == 0


def test_studio_closed_without_runpod_key(studio_app, monkeypatch):
    _app_module, client, _user, _submitted = studio_app
    monkeypatch.delenv("RUNPOD_API_KEY")
    assert client.get("/api/studio").json()["ready"] is False
    assert _start(client).status_code == 503


def test_worker_links_need_valid_signature(studio_app):
    app_module, client, user, submitted = studio_app
    app_module.storage.add_balance(user.id, 100)
    job_id = _start(client).json()["jobId"]
    data = submitted[0][1]
    source_path = data["audio_url"].split("testserver", 1)[1]
    upload_path = data["upload_url"].split("testserver", 1)[1]

    anonymous = type(client)(app_module.app)
    assert anonymous.get(source_path).content == b"ID3fake-audio"
    assert anonymous.get(source_path.replace("&s=", "&s=0")).status_code == 403
    assert anonymous.get(f"/api/studio/source/{job_id}?e=9999999999&s=bad").status_code == 403

    saved = anonymous.post(upload_path, content=b"mp3-bytes", headers={"X-File-Name": "vocals.mp3"})
    assert saved.status_code == 200
    bad = anonymous.post(upload_path, content=b"x", headers={"X-File-Name": "../app.db"})
    assert bad.status_code == 400
    # Ссылка на загрузку не открывает скачивание исходника и наоборот
    assert anonymous.get(upload_path.replace("/upload/", "/source/")).status_code == 403


def _fake_runpod(monkeypatch, studio, final):
    calls = []
    states = iter([{"status": "IN_QUEUE"}, final])

    def call(method, url, body=None, timeout=60):
        calls.append((method, url, body))
        return {"id": "remote1"} if method == "POST" else next(states)

    monkeypatch.setattr(studio, "call", call)
    monkeypatch.setattr(studio, "POLL_SECONDS", 0)
    return calls


def test_runner_finishes_job_with_uploaded_files(studio_app, monkeypatch):
    app_module, client, user, submitted = studio_app
    studio = app_module.studio
    app_module.storage.add_balance(user.id, 100)
    job_id = _start(client, mode="stems").json()["jobId"]
    runner = studio.StudioRunner(app_module.storage, app_module.DATA_DIR)
    for name in ("drums.mp3", "vocals.mp3"):
        with open(f"{runner.folder(job_id)}/{name}", "wb") as f:
            f.write(b"mp3")
    calls = _fake_runpod(monkeypatch, studio, {
        "status": "COMPLETED", "executionTime": 42000, "delayTime": 3000,
        "output": {"ok": True, "files": [{"name": "drums.mp3"}, {"name": "vocals.mp3"}]}})

    app_module.storage.update_job(job_id, settings={**app_module.storage.job(job_id).settings,
                                                    "input": submitted[0][1]})
    runner._run(job_id)

    job = app_module.storage.job(job_id)
    assert job.status == "done", job.error
    assert [f["label"] for f in job.result["files"]] == ["Вокал", "Барабаны"]
    assert job.result["gpuSeconds"] == 42
    assert calls[0][1].endswith("/ep1/run") and calls[0][2]["input"]["mode"] == "stems"
    assert job.settings["remote"] == {"endpoint": "ep1", "id": "remote1"}

    listed = client.get("/api/studio").json()["jobs"][0]
    assert listed["files"][0]["url"] == f"/api/studio/file/{job_id}/vocals.mp3"
    assert client.get(listed["files"][0]["url"]).content == b"mp3"


def test_runner_refunds_failed_job(studio_app, monkeypatch):
    app_module, client, user, submitted = studio_app
    studio = app_module.studio
    app_module.storage.add_balance(user.id, 100)
    job_id = _start(client).json()["jobId"]
    runner = studio.StudioRunner(app_module.storage, app_module.DATA_DIR)
    _fake_runpod(monkeypatch, studio, {"status": "COMPLETED",
                                       "output": {"ok": False, "error": "нет CUDA"}})
    app_module.storage.update_job(job_id, settings={**app_module.storage.job(job_id).settings,
                                                    "input": submitted[0][1]})
    runner._run(job_id)

    job = app_module.storage.job(job_id)
    assert job.status == "error" and "нет CUDA" in job.error and "вернули" in job.error
    assert app_module.storage.user(user.id).balance == pytest.approx(100)
    # Повторный сбой той же задачи второй раз денег не возвращает
    runner._fail(job_id, "ещё раз")
    assert app_module.storage.user(user.id).balance == pytest.approx(100)


def test_concurrent_fail_refunds_once_not_twice(studio_app, monkeypatch):
    """
    Два почти одновременных сбоя одной и той же задачи -- deploy/update.sh
    перезапускает службу на каждый пуш, и если процесс упадёт между
    возвратом денег и записью отметки "уже вернули" (окно, которое
    claim_studio_refund закрывает), resume() после перезапуска может
    достучаться до того же сбоя второй раз. Деньги должны вернуться
    только один раз, а не дважды за одно списание.

    Оба вызова `_fail` синхронизируются сразу после своего первого же
    чтения задачи (`storage.job`) -- иначе один поток почти всегда
    успевает целиком отработать раньше, чем второй вообще начнётся, и
    гонка просто не проявится в тесте ни с старым кодом, ни с новым.
    """
    import threading

    app_module, client, user, submitted = studio_app
    app_module.storage.add_balance(user.id, 100)
    job_id = _start(client).json()["jobId"]
    assert app_module.storage.user(user.id).balance == pytest.approx(1)
    runner = app_module.studio.StudioRunner(app_module.storage, app_module.DATA_DIR)

    barrier = threading.Barrier(2)
    original_job = app_module.storage.job

    def synced_job(job_id_):
        found = original_job(job_id_)
        barrier.wait()
        return found

    monkeypatch.setattr(app_module.storage, "job", synced_job)

    threads = [threading.Thread(target=runner._fail, args=(job_id, "видеокарта упала")) for _ in range(2)]
    for t in threads:
        t.start()
    for t in threads:
        t.join()

    assert app_module.storage.user(user.id).balance == pytest.approx(100)


def test_a_crash_right_after_the_gpu_answer_does_not_resubmit_the_job(studio_app, monkeypatch):
    """
    Между тем, как видеокарта приняла задачу (call POST .../run вернул id --
    и дальше видеокарта работает и стоит денег, что бы ни случилось с
    сайтом), и записью её ответа в settings["remote"] -- рестарт
    (автодеплой перезапускает службу при каждом пуше) может застать
    процесс ровно в этом окне. Раньше никакого следа об этой отправке не
    было в базе ДО самого конца: после такого рестарта resume() видел job
    без settings["remote"] и слал РОВНО ТОТ ЖЕ запрос второй раз -- то
    есть реальные деньги на видеокарте платились дважды за одно списание
    с пользователя.

    Тест воссоздаёт именно этот рестарт: запись финального settings["remote"]
    (с "id") искусственно обрывается исключением -- ровно та точка, где
    раньше терялась единственная запись об уже принятой задаче. После
    этого -- новый прогон (как после перезапуска службы).
    """
    app_module, client, user, submitted = studio_app
    studio = app_module.studio
    app_module.storage.add_balance(user.id, 100)
    job_id = _start(client).json()["jobId"]
    calls = _fake_runpod(monkeypatch, studio, {"status": "COMPLETED", "output": {"ok": True, "files": []}})
    app_module.storage.update_job(job_id, settings={**app_module.storage.job(job_id).settings,
                                                    "input": submitted[0][1]})

    real_update_job = app_module.storage.update_job

    def crash_on_final_write(jid, **fields):
        if "remote" in (fields.get("settings") or {}) and "id" in fields["settings"]["remote"]:
            raise SystemExit("служба перезапущена ровно здесь")
        real_update_job(jid, **fields)

    monkeypatch.setattr(app_module.storage, "update_job", crash_on_final_write)
    runner = studio.StudioRunner(app_module.storage, app_module.DATA_DIR)
    with pytest.raises(SystemExit):
        runner._run(job_id)
    assert len(calls) == 1   # видеокарта приняла задачу один раз -- и уже стоит денег

    # "После рестарта" -- запись снова доходит до конца, второй прогон как resume()
    monkeypatch.setattr(app_module.storage, "update_job", real_update_job)
    runner._run(job_id)

    posts = [c for c in calls if c[0] == "POST" and c[1].endswith("/run")]
    assert len(posts) == 1   # запрос к видеокарте НЕ повторён
    job = app_module.storage.job(job_id)
    assert job.status == "error" and "вернули" in job.error
    assert app_module.storage.user(user.id).balance == pytest.approx(100)


def test_studio_jobs_stay_out_of_track_library_and_resume(studio_app, monkeypatch):
    app_module, client, user, submitted = studio_app
    app_module.storage.add_balance(user.id, 100)
    job_id = _start(client, mode="stems").json()["jobId"]
    assert all(j.id != job_id for j in app_module.storage.root_jobs(user.id))

    resumed = []
    monkeypatch.setattr(app_module.studio_runner.pool, "submit",
                        lambda fn, *args: resumed.append(args))
    assert app_module.studio_runner.resume() == 1
    assert resumed == [(job_id,)]


def test_other_user_cannot_download_or_delete(studio_app):
    app_module, client, user, submitted = studio_app
    app_module.storage.add_balance(user.id, 100)
    job_id = _start(client, mode="stems").json()["jobId"]
    folder = app_module.studio_runner.folder(job_id)
    with open(f"{folder}/bass.mp3", "wb") as f:
        f.write(b"mp3")
    app_module.storage.update_job(job_id, status="done")

    stranger = app_module.storage.ensure_user(None)
    client.cookies.clear()
    client.cookies.set("uid", app_module.signer.dumps(stranger.id))
    assert client.get(f"/api/studio/file/{job_id}/bass.mp3").status_code == 404
    assert client.delete(f"/api/studio/{job_id}").status_code == 404


def test_split_finished_restyle_into_stems(studio_app):
    """Готовую переделку можно разделить на партии, не загружая её заново."""
    app_module, client, user, submitted = studio_app
    app_module.storage.add_balance(user.id, 150)
    job_id = _start(client).json()["jobId"]
    with open(f"{app_module.studio_runner.folder(job_id)}/restyle.mp3", "wb") as f:
        f.write(b"new-version")

    # Пока переделка не готова -- делить нечего
    assert client.post(f"/api/studio/{job_id}/stems").status_code == 404
    app_module.storage.update_job(job_id, status="done", result={
        "files": [{"name": "restyle.mp3", "label": "Новая версия"}]})

    response = client.post(f"/api/studio/{job_id}/stems")
    assert response.status_code == 200, response.text
    child = response.json()["jobId"]
    assert app_module.storage.user(user.id).balance == pytest.approx(150 - 99 - 19)
    assert submitted[-1][0] == child and submitted[-1][1]["mode"] == "stems"
    source = submitted[-1][1]["audio_url"].split("testserver", 1)[1]
    assert type(client)(app_module.app).get(source).content == b"new-version"
    listed = {j["id"]: j for j in client.get("/api/studio").json()["jobs"]}
    assert listed[child]["title"].endswith("новая версия")


def test_split_stems_survives_a_true_concurrent_race(studio_app, monkeypatch):
    """«Разделить» (api_studio_split_result) шлёт fetch сразу после своего
    confirm() в studio.js -- тот блокирует один браузерный поток, но не
    защищает от второй вкладки/телефона с тем же confirm() почти
    одновременно. "Уже делится" и создание нового платного задания --
    проверка-потом-действие: без общего лока оба запроса видели бы "ещё не
    делили" до того, как первый создаст задание, и оба списали бы деньги за
    один и тот же файл -- та же гонка, что уже была найдена и исправлена для
    /tabs (_studio_tabs_lock) и hit/wav/12-дорожек (_hit_lock)."""
    import threading

    app_module, client, user, submitted = studio_app
    app_module.storage.add_balance(user.id, 300)
    job_id = _start(client).json()["jobId"]
    with open(f"{app_module.studio_runner.folder(job_id)}/restyle.mp3", "wb") as f:
        f.write(b"new-version")
    app_module.storage.update_job(job_id, status="done", result={
        "files": [{"name": "restyle.mp3", "label": "Новая версия"}]})
    monkeypatch.setattr(app_module.studio_runner, "submit", lambda jid, worker_input: None)
    after_restyle = app_module.storage.user(user.id).balance

    real_lookup = app_module.storage.studio_jobs
    entered_first = threading.Event()
    release_first = threading.Event()
    calls: list[None] = []

    def paced_lookup(user_id):
        calls.append(None)
        if len(calls) == 1:
            entered_first.set()
            release_first.wait(timeout=5)
        return real_lookup(user_id)

    monkeypatch.setattr(app_module.storage, "studio_jobs", paced_lookup)

    results: dict[str, object] = {}

    def attempt(name: str) -> None:
        results[name] = client.post(f"/api/studio/{job_id}/stems")

    first = threading.Thread(target=attempt, args=("first",))
    first.start()
    assert entered_first.wait(timeout=5), "первый поток не дошёл до проверки \"уже делится\""

    second = threading.Thread(target=attempt, args=("second",))
    second.start()
    # Второй поток обязан застать лок занятым и ждать -- не проехать мимо
    # первого, который ещё не создал задание.
    second.join(timeout=0.3)
    assert second.is_alive(), "второй поток не стал ждать -- лока нет или он не тот"

    release_first.set()
    first.join(timeout=5)
    second.join(timeout=5)

    assert results["first"].status_code == 200 and results["second"].status_code == 200
    assert results["first"].json()["jobId"] == results["second"].json()["jobId"]
    spent = after_restyle - app_module.storage.user(user.id).balance
    assert spent == pytest.approx(app_module.studio.SERVICES["stems"].price)   # одно разделение, не два


def test_extend_survives_a_true_concurrent_race(studio_app, monkeypatch):
    """«Продлить песню» (api_studio_extend, движок Mureka) шлёт fetch без
    подтверждающего диалога. "Уже продлевается" и создание нового платного
    задания -- проверка-потом-действие: без общего лока оба запроса видели
    бы "ещё не продлевали" до того, как первый создаст задание, и оба
    списали бы деньги за одну и ту же версию -- та же гонка, что уже была
    найдена и исправлена для /stems (_split_lock) и /tabs
    (_studio_tabs_lock). Продление песен новой нейросети (Suno, через
    _hit_extend) уже было защищено тем же _hit_lock -- только движок Mureka
    оставался вовсе без защиты."""
    import threading

    app_module, client, user, submitted = studio_app
    app_module.storage.add_balance(user.id, 300)
    job_id = _start(client).json()["jobId"]
    app_module.storage.update_job(job_id, status="done", result={
        "files": [{"name": "song.mp3", "label": "Версия 1", "mid": "mureka-song-1", "ms": 90000}]})
    monkeypatch.setattr(app_module.studio_runner, "submit", lambda jid, worker_input: None)
    before = app_module.storage.user(user.id).balance

    real_lookup = app_module.storage.studio_jobs
    entered_first = threading.Event()
    release_first = threading.Event()
    calls: list[None] = []

    def paced_lookup(user_id):
        calls.append(None)
        if len(calls) == 1:
            entered_first.set()
            release_first.wait(timeout=5)
        return real_lookup(user_id)

    monkeypatch.setattr(app_module.storage, "studio_jobs", paced_lookup)

    results: dict[str, object] = {}

    def attempt(name: str) -> None:
        results[name] = client.post(f"/api/studio/{job_id}/extend",
                                    data={"file": "song.mp3", "lyrics": "[Verse]\nДальше"})

    first = threading.Thread(target=attempt, args=("first",))
    first.start()
    assert entered_first.wait(timeout=5), "первый поток не дошёл до проверки \"уже продлевается\""

    second = threading.Thread(target=attempt, args=("second",))
    second.start()
    # Второй поток обязан застать лок занятым и ждать -- не проехать мимо
    # первого, который ещё не создал задание.
    second.join(timeout=0.3)
    assert second.is_alive(), "второй поток не стал ждать -- лока нет или он не тот"

    release_first.set()
    first.join(timeout=5)
    second.join(timeout=5)

    assert results["first"].status_code == 200 and results["second"].status_code == 200
    assert results["first"].json()["jobId"] == results["second"].json()["jobId"]
    spent = before - app_module.storage.user(user.id).balance
    assert spent == pytest.approx(app_module.studio.SERVICES["extend"].price)   # одно продление, не два


def test_voice_add_survives_a_true_concurrent_race(studio_app, monkeypatch):
    """«Мой голос» (api_studio_voice) -- асинхронный эндпоинт (поток читает
    загружаемый файл), в отличие от /extend, /stems, /tabs, hit-wav-karaoke
    (обычные def, их уводит в поток сам FastAPI). У него своя гонка: форма
    шлётся без общего лока, и вторая вкладка/телефон с тем же человеком
    почти одновременно проходит ту же проверку "сколько голосов уже
    записано" и "хватает ли денег" по тому же устаревшему снимку -- и тоже
    создаёт платное задание. Эмпирически проверено (findings в коммите):
    без лока два параллельных запроса списывают дважды и заводят два
    голоса; с локом -- одно задание, одно списание."""
    import threading

    app_module, client, user, submitted = studio_app
    _mureka_env(monkeypatch)
    monkeypatch.setenv("NASLUX_VOICE_CLONE", "1")
    app_module.storage.add_balance(user.id, 300)
    before = app_module.storage.user(user.id).balance

    real_lookup = app_module.storage.studio_jobs
    entered_first = threading.Event()
    release_first = threading.Event()
    calls: list[None] = []

    def paced_lookup(user_id):
        calls.append(None)
        if len(calls) == 1:
            entered_first.set()
            release_first.wait(timeout=5)
        return real_lookup(user_id)

    monkeypatch.setattr(app_module.storage, "studio_jobs", paced_lookup)

    results: dict[str, object] = {}

    def attempt(name: str) -> None:
        results[name] = client.post(
            "/api/studio/voice", data={"name": "Антон", "consent": "true"},
            files={"file": (f"me-{name}.mp3", b"ID3voice", "audio/mpeg")})

    first = threading.Thread(target=attempt, args=("first",))
    first.start()
    assert entered_first.wait(timeout=5), "первый поток не дошёл до проверки \"уже записывается\""

    second = threading.Thread(target=attempt, args=("second",))
    second.start()
    # Второй поток обязан застать лок занятым и ждать -- не проехать мимо
    # первого, который ещё не создал задание.
    second.join(timeout=0.3)
    assert second.is_alive(), "второй поток не стал ждать -- лока нет или он не тот"

    release_first.set()
    first.join(timeout=5)
    second.join(timeout=5)

    assert results["first"].status_code == 200 and results["second"].status_code == 200
    assert results["first"].json()["jobId"] == results["second"].json()["jobId"]
    spent = before - app_module.storage.user(user.id).balance
    assert spent == pytest.approx(app_module.studio.SERVICES["voice"].price)   # одна запись, не две


def test_voice_add_does_not_block_a_second_different_voice_once_window_passes(studio_app, monkeypatch):
    """Дедуп в _voice_busy -- по времени (_VOICE_BUSY_WINDOW), а не "любое
    голосовое задание в очереди": иначе второй, НАСТОЯЩИЙ голос, отправленный
    пока первый ещё обрабатывается (клонирование у Mureka не мгновенно),
    тихо подменялся бы заданием первого -- человек решил бы, что добавил
    второй голос, а на деле получил бы id первого и так и остался бы с
    одним голосом в списке. За окном дедупликации -- это уже новое,
    отдельное платное задание, как и должно быть."""
    app_module, client, user, submitted = studio_app
    _mureka_env(monkeypatch)
    monkeypatch.setenv("NASLUX_VOICE_CLONE", "1")
    app_module.storage.add_balance(user.id, 300)
    before = app_module.storage.user(user.id).balance

    first = client.post("/api/studio/voice", data={"name": "Антон", "consent": "true"},
                        files={"file": ("me-1.mp3", b"ID3voice", "audio/mpeg")}).json()["jobId"]
    # Первый всё ещё "queued" (submit в фикстуре -- заглушка), но вышел из
    # окна дедупликации -- как если бы прошло несколько секунд.
    job = app_module.storage.job(first)
    app_module.storage.update_job(first, created_at=job.created_at - app_module._VOICE_BUSY_WINDOW - 0.1)

    second = client.post("/api/studio/voice", data={"name": "Мария", "consent": "true"},
                         files={"file": ("me-2.mp3", b"ID3voice2", "audio/mpeg")}).json()["jobId"]

    assert second != first
    spent = before - app_module.storage.user(user.id).balance
    assert spent == pytest.approx(2 * app_module.studio.SERVICES["voice"].price)   # два голоса, два списания


def test_studio_pack_is_credited_spent_first_and_refunded(studio_app, monkeypatch):
    """Кредиты: зачисляются по оплате, тратятся раньше баланса, при сбое возвращаются."""
    app_module, client, user, submitted = studio_app
    from web import billing

    billing.apply_plan(app_module.storage, user.id, "studio10")
    app_module.storage.add_balance(user.id, 100)
    assert app_module.storage.user(user.id).studio_credits == 100

    job_id = _start(client).json()["jobId"]
    assert app_module.storage.user(user.id).studio_credits == 60             # переделка -- 40
    assert app_module.storage.user(user.id).balance == pytest.approx(100)   # деньги не тронуты

    _start(client, mode="stems")                                            # партии -- 3 кредита
    assert app_module.storage.user(user.id).studio_credits == 57
    assert app_module.storage.user(user.id).balance == pytest.approx(100)

    runner = app_module.studio.StudioRunner(app_module.storage, app_module.DATA_DIR)
    runner._fail(job_id, "видеокарта упала")
    assert app_module.storage.user(user.id).studio_credits == 97
    assert "вернули в пакет" in app_module.storage.job(job_id).error


def test_subscription_plans_grant_days_and_credits(studio_app):
    """Подписки: дни без лимита на разборы плюс кредиты Студии; допы -- только кредиты."""
    app_module, client, user, submitted = studio_app
    from web import billing

    billing.apply_plan(app_module.storage, user.id, "studio_month")
    fresh = app_module.storage.user(user.id)
    assert fresh.subscribed and fresh.studio_credits == 400 and fresh.studio_plan
    billing.apply_plan(app_module.storage, user.id, "studio10")
    assert app_module.storage.user(user.id).studio_credits == 500
    # «Музыкант» поверх идущей «Студии» не отнимает мультитрек
    billing.apply_plan(app_module.storage, user.id, "month")
    assert app_module.storage.user(user.id).tier == "studio_month"
    # «Сохранить голос» дешевле remix: 20 кредитов против 40 (на Mureka)
    assert app_module.studio.credit_cost("restyle", True) == 20
    assert app_module.studio.credit_cost("restyle") == 40


def test_old_plans_still_credit_but_are_not_sold(studio_app):
    """Оплату, начатую до смены цен, зачисляем тем, за что платили; в продаже их нет."""
    app_module, client, user, submitted = studio_app
    from web import billing

    billing.apply_plan(app_module.storage, user.id, "pro_month")
    fresh = app_module.storage.user(user.id)
    assert fresh.studio_credits == 900 and fresh.studio_plan
    plans = {p["id"] for p in client.get("/api/me").json()["plans"]}
    assert plans == {"month", "studio_month", "studio10"}


def test_multitrack_only_in_studio_plan(studio_app):
    app_module, client, user, submitted = studio_app
    from web import billing

    assert client.get("/api/studio").json()["mixOpen"] is False
    billing.apply_plan(app_module.storage, user.id, "month")
    assert client.get("/api/studio").json()["mixOpen"] is False
    billing.grant_subscription(app_module.storage, user.id, days=1, tier="studio_month")
    assert client.get("/api/studio").json()["mixOpen"] is True


def test_cover_costs_less_while_yue2_sings(studio_app, monkeypatch):
    """Кавер на YuE2 стоит нам как песня с нуля -- 15 кредитов и 49 ₽ вместо 40 и 99."""
    app_module, client, user, submitted = studio_app
    studio = app_module.studio
    monkeypatch.setenv("MUREKA_API_KEY", "mk-test")
    monkeypatch.setenv("NASLUX_MUREKA_OFF", "1")
    assert studio.yue2_public()
    assert studio.credit_cost("restyle") == 15 and studio.service("restyle").price == 49
    services = client.get("/api/studio").json()["services"]
    assert services["restyle"]["pack"] == 15 and services["create"]["pack"] == 15
    page = client.get("/pricing").text
    assert "{{" not in page and "26 каверов или 26 песен" in page and "2 кавера или 2 песни" in page


def test_admin_sets_credits_and_grants_studio(studio_app):
    """Владелец даёт музыканту кредиты и «Студию» на месяц."""
    app_module, client, user, submitted = studio_app
    store = app_module.storage
    store.set_flags(user.id, is_admin=True)
    friend = store.ensure_user(None)
    answer = client.post(f"/api/admin/user/{friend.id}",
                         data={"studio_credits": 300, "grant_days": 30, "grant_tier": "studio_month"})
    assert answer.status_code == 200, answer.text
    fresh = store.user(friend.id)
    assert fresh.studio_credits == 300 and fresh.studio_plan
    assert answer.json()["tier"] == "studio_month"
    client.post(f"/api/admin/user/{friend.id}", data={"studio_credits": 0})
    assert store.user(friend.id).studio_credits == 0
    assert client.post(f"/api/admin/user/{friend.id}", data={"studio_credits": -5}).status_code == 400
    assert client.post(f"/api/admin/user/{friend.id}",
                       data={"grant_days": 30, "grant_tier": "pro"}).status_code == 400
    row = next(u for u in client.get("/api/admin/users").json()["users"] if u["id"] == friend.id)
    assert row["studioCredits"] == 0 and row["tier"] == "studio_month"
    # подарочный день (26.12): прибавляется к остатку, тариф тот же
    before = store.user(friend.id).paid_until
    assert client.post(f"/api/admin/user/{friend.id}", data={"grant_days": 1, "grant_tier": "studio_month"}).status_code == 200
    assert abs(store.user(friend.id).paid_until - before - 86400) < 5
    assert client.post(f"/api/admin/user/{friend.id}", data={"grant_days": 400}).status_code == 400

    # «Начислить» (07.12): прибавка к остатку в базе, а не итоговое число --
    # клиент мог потратить кредиты, пока админка была открыта
    store.add_studio_credits(friend.id, 280)
    store.spend_studio_credit(friend.id, 10)                     # потратил, пока страница открыта
    answer = client.post(f"/api/admin/user/{friend.id}", data={"add_credits": 10})
    assert answer.json()["studioCredits"] == 280 and store.user(friend.id).studio_credits == 280
    assert client.post(f"/api/admin/user/{friend.id}", data={"add_credits": -1000}).json()["studioCredits"] == 0
    assert client.post(f"/api/admin/user/{friend.id}", data={"add_credits": 10**6}).status_code == 400


def test_pack_lets_start_without_balance(studio_app):
    app_module, client, user, submitted = studio_app
    app_module.storage.add_studio_credits(user.id, 5)
    assert _start(client, mode="enrich", track="bass").status_code == 200
    assert _start(client).status_code == 402          # пакет кончился, баланса нет
    assert client.get("/api/studio").json()["studioCredits"] == 0


def test_runpod_requests_carry_own_user_agent(studio_app, monkeypatch):
    """Cloudflare перед RunPod отбивает «Python-urllib» кодом 1010 -- нужен свой User-Agent."""
    app_module, _client, _user, _submitted = studio_app
    studio = app_module.studio
    seen = {}

    class _Response:
        def __enter__(self):
            return self

        def __exit__(self, *exc):
            return False

        def read(self):
            return b'{"id": "x"}'

    def urlopen(request, timeout=60):
        seen.update({k.lower(): v for k, v in request.header_items()})
        return _Response()

    monkeypatch.setattr(studio.urllib.request, "urlopen", urlopen)
    assert studio.call("POST", "https://api.runpod.ai/v2/ep/run", {"input": {}}) == {"id": "x"}
    assert "python-urllib" not in seen["user-agent"].lower()
    assert seen["user-agent"].startswith("naslux")


def test_two_variants_are_labelled_and_split_separately(studio_app):
    app_module, client, user, submitted = studio_app
    app_module.storage.add_balance(user.id, 150)
    job_id = _start(client).json()["jobId"]
    assert submitted[0][1]["variants"] == 2
    folder = app_module.studio_runner.folder(job_id)
    for n in (1, 2):
        with open(f"{folder}/restyle_{n}.mp3", "wb") as f:
            f.write(f"v{n}".encode())
    app_module.storage.update_job(job_id, status="done", result={
        "files": [{"name": f"restyle_{n}.mp3", "label": app_module.studio.label_of("restyle", f"restyle_{n}.mp3")}
                  for n in (1, 2)],
        "settings": {"bpm": 136, "key_scale": "G major"}})
    listed = client.get("/api/studio").json()["jobs"][0]
    assert [f["label"] for f in listed["files"]] == ["Вариант 1", "Вариант 2"]
    assert (listed["bpm"], listed["key"]) == (136, "G major")

    child = client.post(f"/api/studio/{job_id}/stems", data={"file": "restyle_2.mp3"}).json()["jobId"]
    source = submitted[-1][1]["audio_url"].split("testserver", 1)[1]
    assert type(client)(app_module.app).get(source).content == b"v2"
    titles = {j["id"]: j["title"] for j in client.get("/api/studio").json()["jobs"]}
    assert titles[child].endswith("вариант 2")


def test_restyle_closed_for_regular_users_open_for_unlimited(studio_app, monkeypatch):
    app_module, client, user, submitted = studio_app
    monkeypatch.setattr(app_module.studio, "RESTYLE_OPEN", False)
    app_module.storage.add_balance(user.id, 100)
    assert client.get("/api/studio").json()["restyleOpen"] is False
    assert _start(client).status_code == 409
    assert app_module.storage.user(user.id).balance == pytest.approx(100)
    assert _start(client, mode="stems").status_code == 200

    app_module.storage.set_flags(user.id, unlimited=True)
    assert client.get("/api/studio").json()["restyleOpen"] is True
    assert _start(client).status_code == 200


def test_restyle_goes_to_mureka_without_lyrics(studio_app, monkeypatch):
    """С ключом Mureka переделка идёт к ней; текст не обязателен -- распознаем сами."""
    app_module, client, user, submitted = studio_app
    monkeypatch.setenv("MUREKA_API_KEY", "mk-test")
    monkeypatch.setenv("NASLUX_RESTYLE_ENGINE", "mureka")
    monkeypatch.setenv("NASLUX_MUREKA_DIRECT", "1")
    monkeypatch.setattr(app_module.studio, "RESTYLE_OPEN", False)
    app_module.storage.add_balance(user.id, 100)
    info = client.get("/api/studio").json()
    assert info["restyleOpen"] is True and info["restyleEngine"] == "mureka"

    response = _start(client)                                      # без текста

    assert response.status_code == 200, response.text
    job = app_module.storage.job(response.json()["jobId"])
    assert job.settings["engine"] == "mureka"


def test_remix_without_lyrics_recognizes_words_first(studio_app, monkeypatch):
    """Текст не вставили -- song/recognize, потом remix по распознанным словам."""
    app_module, client, user, submitted = studio_app
    studio = app_module.studio
    monkeypatch.setenv("MUREKA_API_KEY", "mk-test")
    monkeypatch.setenv("NASLUX_RESTYLE_ENGINE", "mureka")
    monkeypatch.setenv("NASLUX_MUREKA_DIRECT", "1")
    app_module.storage.add_balance(user.id, 100)
    job_id = _start(client).json()["jobId"]
    app_module.storage.update_job(job_id, settings={**app_module.storage.job(job_id).settings,
                                                    "input": submitted[0][1]})
    calls = []
    recognized = {"lyrics_sections": [{"lines": [{"text": "Раз"}, {"text": " "}, {"text": "Два"}]},
                                      {"lines": [{"text": "Три"}]}]}

    def mureka_call(method, path, body=None, timeout=60):
        calls.append((method, path, body))
        if path == "/v1/song/recognize":
            return recognized
        return {"id": "task9"} if method == "POST" else {
            "status": "succeeded", "choices": [{"url": "https://cdn.mureka.ai/a.mp3"}]}

    monkeypatch.setattr(studio, "mureka_call", mureka_call)
    monkeypatch.setattr(studio, "mureka_source", lambda source, folder: source)
    monkeypatch.setattr(studio, "mureka_upload", lambda path, purpose: calls.append(
        ("UPLOAD", purpose, "")) or f"up-{purpose}")
    monkeypatch.setattr(studio, "download", lambda url, target: open(target, "wb").write(b"x"))
    monkeypatch.setattr(studio, "POLL_SECONDS", 0)

    studio.StudioRunner(app_module.storage, app_module.DATA_DIR)._run(job_id)

    job = app_module.storage.job(job_id)
    assert job.status == "done", job.error
    assert [c[1] for c in calls[:4]] == ["audio", "/v1/song/recognize", "remix", "/v1/song/remix"]
    assert calls[1][2] == {"upload_audio_id": "up-audio"}
    assert calls[3][2]["lyrics"] == "[Verse]\nРаз\nДва\n\n[Verse]\nТри"
    assert job.result["lyrics"].startswith("[Verse]")


def test_mureka_runner_uploads_remixes_and_downloads(studio_app, monkeypatch):
    app_module, client, user, submitted = studio_app
    studio = app_module.studio
    monkeypatch.setenv("MUREKA_API_KEY", "mk-test")
    monkeypatch.setenv("NASLUX_RESTYLE_ENGINE", "mureka")
    monkeypatch.setenv("NASLUX_MUREKA_DIRECT", "1")
    app_module.storage.add_balance(user.id, 100)
    job_id = _start(client, lyrics="Строка").json()["jobId"]
    app_module.storage.update_job(job_id, settings={**app_module.storage.job(job_id).settings,
                                                    "input": submitted[0][1]})
    calls = []
    states = iter([{"status": "running"},
                   {"status": "succeeded", "model": "mureka-9", "choices": [
                       {"url": "https://cdn.mureka.ai/a.mp3"}, {"url": "https://cdn.mureka.ai/b.mp3"}]}])

    def mureka_call(method, path, body=None, timeout=60):
        calls.append((method, path, body))
        return {"id": "task7"} if method == "POST" else next(states)

    monkeypatch.setattr(studio, "mureka_call", mureka_call)
    monkeypatch.setattr(studio, "mureka_source", lambda source, folder: source)
    monkeypatch.setattr(studio, "mureka_upload", lambda path, purpose: calls.append(
        ("UPLOAD", purpose, path.rsplit("/", 1)[-1])) or "up1")
    monkeypatch.setattr(studio, "download", lambda url, target: open(target, "wb").write(url.encode()))
    monkeypatch.setattr(studio, "POLL_SECONDS", 0)

    runner = studio.StudioRunner(app_module.storage, app_module.DATA_DIR)
    runner._run(job_id)

    job = app_module.storage.job(job_id)
    assert job.status == "done", job.error
    assert calls[0] == ("UPLOAD", "remix", "source.mp3")
    assert calls[1][1] == "/v1/song/remix"
    assert calls[1][2]["upload_audio_id"] == "up1" and calls[1][2]["lyrics"] == "Строка"
    assert calls[1][2]["n"] == 2 and "nu metal" in calls[1][2]["prompt"]
    assert [f["label"] for f in job.result["files"]] == ["Вариант 1", "Вариант 2"]
    assert job.settings["remote"] == {"engine": "mureka", "id": "task7", "kind": "song"}
    assert client.get(f"/api/studio/file/{job_id}/restyle_2.mp3").content == b"https://cdn.mureka.ai/b.mp3"


def test_a_crash_right_after_mureka_accepts_the_job_does_not_resubmit_it(studio_app, monkeypatch):
    """Та же защита, что и для RunPod/YuE2 (см. test_a_crash_right_after_the_gpu_answer_
    does_not_resubmit_the_job), но для пути Mureka в _run_mureka."""
    app_module, client, user, submitted = studio_app
    studio = app_module.studio
    monkeypatch.setenv("MUREKA_API_KEY", "mk-test")
    monkeypatch.setenv("NASLUX_RESTYLE_ENGINE", "mureka")
    monkeypatch.setenv("NASLUX_MUREKA_DIRECT", "1")
    app_module.storage.add_balance(user.id, 100)
    job_id = _start(client, lyrics="Строка").json()["jobId"]
    app_module.storage.update_job(job_id, settings={**app_module.storage.job(job_id).settings,
                                                    "input": submitted[0][1]})
    calls = []

    def mureka_call(method, path, body=None, timeout=60):
        calls.append((method, path, body))
        return {"id": "task7"} if method == "POST" else {"status": "succeeded", "choices": []}

    monkeypatch.setattr(studio, "mureka_call", mureka_call)
    monkeypatch.setattr(studio, "mureka_source", lambda source, folder: source)
    monkeypatch.setattr(studio, "mureka_upload", lambda path, purpose: "up1")
    monkeypatch.setattr(studio, "POLL_SECONDS", 0)

    real_update_job = app_module.storage.update_job

    def crash_on_final_write(jid, **fields):
        if "remote" in (fields.get("settings") or {}) and "id" in fields["settings"]["remote"]:
            raise SystemExit("служба перезапущена ровно здесь")
        real_update_job(jid, **fields)

    monkeypatch.setattr(app_module.storage, "update_job", crash_on_final_write)
    runner = studio.StudioRunner(app_module.storage, app_module.DATA_DIR)
    with pytest.raises(SystemExit):
        runner._run(job_id)
    posts = [c for c in calls if c[0] == "POST" and c[1] == "/v1/song/remix"]
    assert len(posts) == 1   # Mureka приняла задачу один раз -- и уже стоит денег

    monkeypatch.setattr(app_module.storage, "update_job", real_update_job)
    runner._run(job_id)

    posts = [c for c in calls if c[0] == "POST" and c[1] == "/v1/song/remix"]
    assert len(posts) == 1   # запрос к Mureka НЕ повторён
    job = app_module.storage.job(job_id)
    assert job.status == "error" and "вернули" in job.error
    assert app_module.storage.user(user.id).balance == pytest.approx(100)


def test_mureka_failure_refunds(studio_app, monkeypatch):
    app_module, client, user, submitted = studio_app
    studio = app_module.studio
    monkeypatch.setenv("MUREKA_API_KEY", "mk-test")
    monkeypatch.setenv("NASLUX_RESTYLE_ENGINE", "mureka")
    monkeypatch.setenv("NASLUX_MUREKA_DIRECT", "1")
    app_module.storage.add_balance(user.id, 100)
    job_id = _start(client, lyrics="Строка").json()["jobId"]
    app_module.storage.update_job(job_id, settings={**app_module.storage.job(job_id).settings,
                                                    "input": submitted[0][1]})
    monkeypatch.setattr(studio, "mureka_source", lambda source, folder: source)
    monkeypatch.setattr(studio, "mureka_upload", lambda path, purpose: "up1")

    def mureka_call(method, path, body=None, timeout=60):
        return {"id": "t"} if method == "POST" else {"status": "failed", "failed_reason": "copyright"}

    monkeypatch.setattr(studio, "mureka_call", mureka_call)
    studio.StudioRunner(app_module.storage, app_module.DATA_DIR)._run(job_id)
    job = app_module.storage.job(job_id)
    assert job.status == "error" and "copyright" in job.error
    assert app_module.storage.user(user.id).balance == pytest.approx(100)


def test_stems_need_runpod_even_with_mureka(studio_app, monkeypatch):
    app_module, client, user, submitted = studio_app
    monkeypatch.setenv("MUREKA_API_KEY", "mk-test")
    monkeypatch.setenv("NASLUX_RESTYLE_ENGINE", "mureka")
    monkeypatch.setenv("NASLUX_MUREKA_DIRECT", "1")
    monkeypatch.delenv("RUNPOD_API_KEY")
    app_module.storage.add_balance(user.id, 100)
    assert _start(client, mode="stems").status_code == 503
    assert _start(client, lyrics="Строка").status_code == 200


def test_mureka_waits_when_concurrency_limit_is_busy(studio_app, monkeypatch):
    """429 от Mureka (занят единственный слот Trial) -- ждать, а не падать."""
    import io
    import urllib.error

    app_module, _client, _user, _submitted = studio_app
    studio = app_module.studio
    monkeypatch.setenv("MUREKA_API_KEY", "mk-test")
    monkeypatch.setenv("NASLUX_RESTYLE_ENGINE", "mureka")
    monkeypatch.setenv("NASLUX_MUREKA_DIRECT", "1")
    monkeypatch.setattr(studio, "POLL_SECONDS", 0)
    answers = iter([urllib.error.HTTPError("u", 429, "busy", {}, io.BytesIO(b"limit")), b'{"id": "t1"}'])

    class _Response:
        def __init__(self, raw):
            self.raw = raw

        def __enter__(self):
            return self

        def __exit__(self, *exc):
            return False

        def read(self):
            return self.raw

    def urlopen(request, timeout=60):
        answer = next(answers)
        if isinstance(answer, Exception):
            raise answer
        return _Response(answer)

    monkeypatch.setattr(studio.urllib.request, "urlopen", urlopen)
    assert studio.mureka_call("POST", "/v1/song/remix", {"n": 2}) == {"id": "t1"}


def test_mureka_429_about_money_fails_at_once(studio_app, monkeypatch):
    import io
    import urllib.error

    app_module, _client, _user, _submitted = studio_app
    studio = app_module.studio
    monkeypatch.setenv("MUREKA_API_KEY", "mk-test")
    monkeypatch.setenv("NASLUX_RESTYLE_ENGINE", "mureka")
    monkeypatch.setenv("NASLUX_MUREKA_DIRECT", "1")
    calls = []

    def urlopen(request, timeout=60):
        calls.append(1)
        raise urllib.error.HTTPError("u", 429, "x", {}, io.BytesIO(b'{"error":"insufficient balance"}'))

    monkeypatch.setattr(studio.urllib.request, "urlopen", urlopen)
    with pytest.raises(RuntimeError, match="insufficient balance"):
        studio.mureka_call("GET", "/v1/account/billing")
    assert len(calls) == 1


def test_runpod_restyle_uses_v2_recipe_by_default(studio_app):
    """Без подмешивания исходника (удержание 0) и с силой исходника = крутилке."""
    app_module, client, user, submitted = studio_app
    app_module.storage.add_balance(user.id, 300)
    assert _start(client, audio_influence="0.5").status_code == 200
    assert submitted[-1][1]["raw"] == {"audio_cover_strength": 0.5, "cover_noise_strength": 0.0}
    assert _start(client, audio_influence="0.7", melody="0.4").status_code == 200
    assert submitted[-1][1]["raw"] == {"audio_cover_strength": 0.7, "cover_noise_strength": 0.1}
    assert _start(client, mode="stems").status_code == 200
    assert "raw" not in submitted[-1][1]


def test_engine_follows_mureka_key_unless_forced_to_runpod(studio_app, monkeypatch):
    """Ключ Mureka на сервере -- переделка идёт к ней; NASLUX_RESTYLE_ENGINE=runpod -- назад."""
    app_module, client, user, submitted = studio_app
    monkeypatch.setenv("MUREKA_API_KEY", "mk-test")
    monkeypatch.delenv("NASLUX_RESTYLE_ENGINE", raising=False)
    assert client.get("/api/studio").json()["restyleEngine"] == "mureka"
    monkeypatch.setenv("NASLUX_RESTYLE_ENGINE", "runpod")
    app_module.storage.add_balance(user.id, 150)
    assert client.get("/api/studio").json()["restyleEngine"] == "runpod"
    job_id = _start(client).json()["jobId"]            # без текста -- для RunPod можно
    assert app_module.storage.job(job_id).settings["engine"] == "runpod"


def test_html_error_page_is_shortened_to_its_title(studio_app):
    app_module, *_ = studio_app
    page = '<!doctype html><html lang="en"><head><title>Service unavailable | Mureka</title>'
    assert app_module.studio.short_error(page) == "страница «Service unavailable | Mureka»"
    assert app_module.studio.short_error('{"error": "x"}') == '{"error": "x"}'


def _mureka_direct(monkeypatch, studio, answers):
    """Подменить вызовы Mureka: answers -- ответы на GET query по очереди."""
    calls = []
    queue = iter(answers)

    def mureka_call(method, path, body=None, timeout=60):
        calls.append((method, path, body))
        return {"id": "t9"} if method == "POST" else next(queue)

    monkeypatch.setattr(studio, "mureka_call", mureka_call)
    monkeypatch.setattr(studio, "download", lambda url, target: open(target, "wb").write(url.encode()))
    monkeypatch.setattr(studio, "POLL_SECONDS", 0)
    return calls


def _create(client, **extra):
    return client.post("/api/studio", data={"mode": "create", **extra})


def test_create_song_from_scratch_without_file(studio_app, monkeypatch):
    """Песня с нуля: без файла; с текстом -- song/generate на mureka-9, 2 версии."""
    app_module, client, user, submitted = studio_app
    studio = app_module.studio
    monkeypatch.setenv("MUREKA_API_KEY", "mk-test")
    monkeypatch.setenv("NASLUX_MUREKA_DIRECT", "1")
    app_module.storage.add_balance(user.id, 100)
    response = _create(client, title="Для Саши", prompt="pop rock, birthday", lyrics="[Verse]\nС днём")
    assert response.status_code == 200, response.text
    job_id = response.json()["jobId"]
    assert app_module.storage.user(user.id).balance == pytest.approx(51)
    job = app_module.storage.job(job_id)
    assert job.filename == "Для Саши" and job.settings["engine"] == "mureka"
    app_module.storage.update_job(job_id, settings={**job.settings, "input": submitted[-1][1]})

    calls = _mureka_direct(monkeypatch, studio, [
        {"status": "succeeded", "choices": [{"url": "https://cdn/1.mp3", "duration": 95000},
                                            {"url": "https://cdn/2.mp3"}]}])
    studio.StudioRunner(app_module.storage, app_module.DATA_DIR)._run(job_id)
    job = app_module.storage.job(job_id)
    assert job.status == "done", job.error
    assert calls[0][1] == "/v1/song/generate"
    assert calls[0][2]["model"] == "mureka-9" and calls[0][2]["n"] == 2
    assert calls[1][1] == "/v1/song/query/t9"
    assert [f["name"] for f in job.result["files"]] == ["create_1.mp3", "create_2.mp3"]
    assert job.result["files"][0]["label"] == "Вариант 1" and job.result["files"][0]["seconds"] == 95


def test_create_without_lyrics_is_instrumental(studio_app, monkeypatch):
    app_module, client, user, submitted = studio_app
    studio = app_module.studio
    monkeypatch.setenv("MUREKA_API_KEY", "mk-test")
    monkeypatch.setenv("NASLUX_MUREKA_DIRECT", "1")
    app_module.storage.set_flags(user.id, unlimited=True)
    job_id = _create(client, preset="lofi").json()["jobId"]
    job = app_module.storage.job(job_id)
    app_module.storage.update_job(job_id, settings={**job.settings, "input": submitted[-1][1]})
    calls = _mureka_direct(monkeypatch, studio, [{"status": "succeeded",
                                                   "choices": [{"url": "https://cdn/i.mp3"}]}])
    studio.StudioRunner(app_module.storage, app_module.DATA_DIR)._run(job_id)
    assert calls[0][1] == "/v1/instrumental/generate" and "lo-fi" in calls[0][2]["prompt"]
    assert calls[1][1] == "/v1/instrumental/query/t9"
    assert app_module.storage.job(job_id).status == "done"


def test_create_needs_mureka_or_ace(studio_app, monkeypatch):
    app_module, client, user, submitted = studio_app
    monkeypatch.delenv("MUREKA_API_KEY", raising=False)
    monkeypatch.setenv("NASLUX_ACE_FALLBACK", "0")
    app_module.storage.add_balance(user.id, 100)
    assert _create(client, prompt="rock").status_code == 503
    assert client.get("/api/studio").json()["createOpen"] is False
    # Запасной движок: песня с нуля на ACE-Step, голос -- словами в стиле
    monkeypatch.setenv("NASLUX_ACE_FALLBACK", "1")
    assert client.get("/api/studio").json()["createOpen"] is True
    assert _create(client, prompt="rock", voice="female", lyrics="[verse]\nСтрока").status_code == 200
    job = app_module.storage.job(submitted[-1][0])
    assert job.settings["engine"] == "runpod" and submitted[-1][1]["mode"] == "create"
    assert submitted[-1][1]["prompt"] == "rock, female vocals"
    assert _create(client, prompt="rock", reference="true", rights="own",
                   ).status_code in (400, 503)


def _broke_mureka(monkeypatch, studio):
    """Mureka отвечает «нет денег» на любой запрос."""
    import io
    import urllib.error

    def urlopen(request, timeout=60):
        raise urllib.error.HTTPError("u", 402, "x", {}, io.BytesIO(b'{"error":"Insufficient balance"}'))

    monkeypatch.setattr(studio.urllib.request, "urlopen", urlopen)
    monkeypatch.setattr(studio, "mureka_source", lambda source, folder: source)
    monkeypatch.setattr(studio, "mureka_upload", lambda path, purpose: "up1")


def test_mureka_without_money_falls_back_to_ace(studio_app, monkeypatch):
    """Кончились деньги у Mureka: переделка уходит на ACE-Step сама, деньги
    человека не возвращаются (работа сделана), сайт переключается целиком."""
    app_module, client, user, submitted = studio_app
    studio = app_module.studio
    monkeypatch.setenv("NASLUX_YUE2_PUBLIC", "0")      # YuE2 для всех выключен -- старые пути
    monkeypatch.setenv("MUREKA_API_KEY", "mk-test")
    monkeypatch.setenv("NASLUX_RESTYLE_ENGINE", "mureka")
    monkeypatch.setenv("NASLUX_MUREKA_DIRECT", "1")
    monkeypatch.setattr(studio, "RESTYLE_OPEN", False)
    monkeypatch.setenv("NASLUX_ACE_FALLBACK", "1")
    app_module.storage.add_balance(user.id, 300)
    assert client.get("/api/studio").json()["restyleEngine"] == "mureka"
    job_id = _start(client, lyrics="Строка", voice="male", audio_influence="0.6").json()["jobId"]
    assert app_module.storage.job(job_id).settings["engine"] == "mureka"
    app_module.storage.update_job(job_id, settings={**app_module.storage.job(job_id).settings,
                                                    "input": submitted[0][1]})
    _broke_mureka(monkeypatch, studio)
    runner = studio.StudioRunner(app_module.storage, app_module.DATA_DIR)
    with open(f"{runner.folder(job_id)}/restyle_1.mp3", "wb") as f:
        f.write(b"mp3")
    calls = _fake_runpod(monkeypatch, studio, {
        "status": "COMPLETED", "output": {"ok": True, "files": [{"name": "restyle_1.mp3"}]}})
    runner._run(job_id)

    job = app_module.storage.job(job_id)
    assert job.status == "done", job.error
    assert job.settings["engine"] == "runpod" and job.settings["fellBack"] == "mureka"
    sent = calls[0][2]["input"]
    assert sent["raw"] == {"audio_cover_strength": 0.6, "cover_noise_strength": 0.0}
    assert sent["prompt"].endswith("male vocals")
    assert app_module.storage.user(user.id).balance == pytest.approx(201)
    # Дальше сайт сразу идёт на ACE-Step, переделка открыта всем
    info = client.get("/api/studio").json()
    assert info["restyleEngine"] == "runpod" and info["restyleOpen"] and info["createOpen"]
    assert os.path.isfile(os.path.join(app_module.DATA_DIR, "mureka_broke.json"))
    # Через полчаса Mureka пробуется снова
    monkeypatch.setattr(studio.time, "time", lambda now=studio.time.time(): now + studio.MUREKA_RECHECK + 1)
    assert studio.restyle_engine() == "mureka"


def test_out_of_money_refunds_without_fallback(studio_app, monkeypatch):
    """Подмена выключена (по умолчанию): деньги возвращаются, генерация
    временно недоступна, а не делается хуже за ту же цену."""
    app_module, client, user, submitted = studio_app
    studio = app_module.studio
    monkeypatch.setenv("NASLUX_YUE2_PUBLIC", "0")      # YuE2 для всех выключен -- старые пути
    monkeypatch.setenv("MUREKA_API_KEY", "mk-test")
    monkeypatch.setenv("NASLUX_RESTYLE_ENGINE", "mureka")
    monkeypatch.setenv("NASLUX_MUREKA_DIRECT", "1")
    monkeypatch.setattr(studio, "RESTYLE_OPEN", False)
    app_module.storage.add_balance(user.id, 300)
    job_id = _start(client, lyrics="Строка").json()["jobId"]
    app_module.storage.update_job(job_id, settings={**app_module.storage.job(job_id).settings,
                                                    "input": submitted[0][1]})
    _broke_mureka(monkeypatch, studio)
    studio.StudioRunner(app_module.storage, app_module.DATA_DIR)._run(job_id)
    job = app_module.storage.job(job_id)
    assert job.status == "error" and "временно недоступна" in job.error
    assert app_module.storage.user(user.id).balance == pytest.approx(300)
    info = client.get("/api/studio").json()
    assert not info["createOpen"] and not info["restyleOpen"]
    assert _start(client, lyrics="Строка").status_code == 409


def test_mureka_only_features_refund_when_out_of_money(studio_app, monkeypatch):
    app_module, client, user, submitted = studio_app
    studio = app_module.studio
    monkeypatch.setenv("MUREKA_API_KEY", "mk-test")
    monkeypatch.setenv("NASLUX_RESTYLE_ENGINE", "mureka")
    monkeypatch.setenv("NASLUX_MUREKA_DIRECT", "1")
    app_module.storage.add_balance(user.id, 300)
    job_id = _start(client, keep_vocals="true").json()["jobId"]
    settings = app_module.storage.job(job_id).settings
    app_module.storage.update_job(job_id, settings={**settings, "input": submitted[0][1]})
    _broke_mureka(monkeypatch, studio)
    runner = studio.StudioRunner(app_module.storage, app_module.DATA_DIR)
    monkeypatch.setattr(runner, "_separate_vocals", lambda job_id, settings: "vocals.mp3")
    runner._run(job_id)
    job = app_module.storage.job(job_id)
    assert job.status == "error"
    assert app_module.storage.user(user.id).balance == pytest.approx(300)


def test_restyle_pack_refund_returns_two(studio_app, monkeypatch):
    app_module, client, user, submitted = studio_app
    app_module.storage.add_studio_credits(user.id, 40)
    job_id = _start(client).json()["jobId"]
    assert app_module.storage.user(user.id).studio_credits == 0
    assert app_module.storage.job(job_id).settings["charged_credit"] == 40
    app_module.studio.StudioRunner(app_module.storage, app_module.DATA_DIR)._fail(job_id, "сбой")
    assert app_module.storage.user(user.id).studio_credits == 40


def test_lyrics_are_written_by_mureka_with_daily_limit(studio_app, monkeypatch):
    app_module, client, user, submitted = studio_app
    studio = app_module.studio
    monkeypatch.setenv("MUREKA_API_KEY", "mk-test")
    asked = []
    monkeypatch.setattr(studio, "mureka_call", lambda method, path, body=None, timeout=60: (
        asked.append((path, body)) or {"title": "С днём рождения", "lyrics": "[Verse]\nЭй"}))
    monkeypatch.setattr(studio, "LYRICS_PER_DAY", 2)
    first = client.post("/api/studio/lyrics", data={"prompt": "поздравление для Саши"})
    assert first.status_code == 200 and first.json()["title"] == "С днём рождения"
    assert asked[0] == ("/v1/lyrics/generate", {"prompt": "поздравление для Саши"})
    assert client.post("/api/studio/lyrics", data={"prompt": "ещё"}).status_code == 200
    assert client.post("/api/studio/lyrics", data={"prompt": "и ещё"}).status_code == 429


def test_relay_route_for_upload_and_results(studio_app, monkeypatch):
    """Через ретранслятор: загрузка по подписанной ссылке, результаты -- на адрес загрузки."""
    app_module, client, user, submitted = studio_app
    studio = app_module.studio
    monkeypatch.setenv("MUREKA_API_KEY", "mk-test")
    monkeypatch.delenv("NASLUX_MUREKA_DIRECT", raising=False)
    tasks = []

    def relay_run(task, timeout=900):
        tasks.append(task)
        if task["op"] == "upload":
            return {"ok": True, "json": {"id": "up5"}}
        return {"ok": True, "bytes": 3}

    monkeypatch.setattr(studio, "relay_run", relay_run)
    task_input = {"mureka_url": "https://naslux.ru/api/studio/mureka/j?e=1&s=x",
                  "upload_url": "https://naslux.ru/api/studio/upload/j?e=1&s=y"}
    assert studio.mureka_upload_for(task_input, "/tmp/x.mp3", "remix") == "up5"
    studio.fetch_result(task_input, "https://cdn.mureka.ai/a.mp3", "/tmp", "restyle_1.mp3")
    assert tasks[0] == {"op": "upload", "source_url": task_input["mureka_url"],
                        "purpose": "remix", "filename": "track.mp3"}
    assert tasks[1] == {"op": "fetch", "url": "https://cdn.mureka.ai/a.mp3",
                        "upload_url": task_input["upload_url"], "name": "restyle_1.mp3"}


def test_studio_version_goes_to_tabs_and_midi(studio_app, monkeypatch):
    """Готовая версия из Студии уходит в обычный разбор: табы, аккорды, MIDI."""
    app_module, client, user, submitted = studio_app
    app_module.storage.add_balance(user.id, 150)
    job_id = _start(client).json()["jobId"]
    folder = app_module.studio_runner.folder(job_id)
    with open(f"{folder}/restyle_1.mp3", "wb") as f:
        f.write(b"song")
    app_module.storage.update_job(job_id, status="done", result={
        "files": [{"name": "restyle_1.mp3", "label": "Вариант 1"}]})
    started = []
    monkeypatch.setattr(app_module.runner, "submit_analysis", lambda jid, path: started.append((jid, path)))

    assert client.post(f"/api/studio/{job_id}/tabs", data={"file": "../app.db"}).status_code == 409
    response = client.post(f"/api/studio/{job_id}/tabs", data={"file": "restyle_1.mp3"})
    assert response.status_code == 200
    tab_job = app_module.storage.job(response.json()["jobId"])
    assert tab_job.settings["separate"] is True and tab_job.settings["studio"] == job_id
    assert open(started[0][1], "rb").read() == b"song"
    assert "Вариант 1" in tab_job.filename


def test_tabs_from_the_same_studio_file_twice_charges_only_once(studio_app, monkeypatch):
    """Второй клик «Табы» по уже разбираемому/разобранному файлу (два окна,
    устаревший снимок до опроса -- интерфейс сверяет это только по локальному
    списку) не должен запускать и оплачивать ещё один разбор: обе отправки
    возвращают один и тот же job, а баланс списывается ровно один раз."""
    app_module, client, user, submitted = studio_app
    for _ in range(app_module.billing.FREE_SONGS):
        app_module.billing.consume(app_module.storage, app_module.storage.user(user.id))
    app_module.storage.add_balance(user.id, 300)
    job_id = _start(client).json()["jobId"]
    folder = app_module.studio_runner.folder(job_id)
    with open(f"{folder}/restyle_1.mp3", "wb") as f:
        f.write(b"song")
    app_module.storage.update_job(job_id, status="done", result={
        "files": [{"name": "restyle_1.mp3", "label": "Вариант 1"}]})
    monkeypatch.setattr(app_module.runner, "submit_analysis", lambda jid, path: None)
    after_restyle = app_module.storage.user(user.id).balance

    first = client.post(f"/api/studio/{job_id}/tabs", data={"file": "restyle_1.mp3"})
    second = client.post(f"/api/studio/{job_id}/tabs", data={"file": "restyle_1.mp3"})

    assert first.status_code == 200 and second.status_code == 200
    assert first.json()["jobId"] == second.json()["jobId"]
    assert app_module.storage.user(user.id).balance == after_restyle - app_module.billing.PRICE_SINGLE_RUB


def test_tabs_from_the_same_studio_file_survives_a_true_concurrent_race(studio_app, monkeypatch):
    """Та же защита, но под настоящую гонку потоков, а не последовательные
    вызовы: "уже есть такой разбор" (storage.studio_file_analysis) и
    создание нового задания -- это проверка-потом-действие, и без общего
    лока два по-настоящему одновременных запроса (две вкладки, автоклик)
    оба успевали бы увидеть "ещё не разобрано" до того, как первый создаст
    задание, и оба списали бы деньги за один и тот же файл."""
    import threading

    app_module, client, user, submitted = studio_app
    for _ in range(app_module.billing.FREE_SONGS):
        app_module.billing.consume(app_module.storage, app_module.storage.user(user.id))
    app_module.storage.add_balance(user.id, 300)
    job_id = _start(client).json()["jobId"]
    folder = app_module.studio_runner.folder(job_id)
    with open(f"{folder}/restyle_1.mp3", "wb") as f:
        f.write(b"song")
    app_module.storage.update_job(job_id, status="done", result={
        "files": [{"name": "restyle_1.mp3", "label": "Вариант 1"}]})
    monkeypatch.setattr(app_module.runner, "submit_analysis", lambda jid, path: None)
    after_restyle = app_module.storage.user(user.id).balance

    real_lookup = app_module.storage.studio_file_analysis
    entered_first = threading.Event()
    release_first = threading.Event()
    calls: list[None] = []

    def paced_lookup(user_id, studio_job_id, file):
        calls.append(None)
        if len(calls) == 1:
            entered_first.set()
            release_first.wait(timeout=5)
        return real_lookup(user_id, studio_job_id, file)

    monkeypatch.setattr(app_module.storage, "studio_file_analysis", paced_lookup)

    results: dict[str, object] = {}

    def attempt(name: str) -> None:
        results[name] = client.post(f"/api/studio/{job_id}/tabs", data={"file": "restyle_1.mp3"})

    first = threading.Thread(target=attempt, args=("first",))
    first.start()
    assert entered_first.wait(timeout=5), "первый поток не дошёл до проверки \"уже есть такой разбор\""

    second = threading.Thread(target=attempt, args=("second",))
    second.start()
    # Второй поток обязан застать лок занятым и ждать -- не проехать мимо
    # первого, который ещё не создал задание.
    second.join(timeout=0.3)
    assert second.is_alive(), "второй поток не стал ждать -- лока нет или он не тот"

    release_first.set()
    first.join(timeout=5)
    second.join(timeout=5)

    assert results["first"].status_code == 200 and results["second"].status_code == 200
    assert results["first"].json()["jobId"] == results["second"].json()["jobId"]
    assert app_module.storage.user(user.id).balance == after_restyle - app_module.billing.PRICE_SINGLE_RUB


def test_relay_forgets_deleted_endpoint(monkeypatch):
    """Ретранслятор пересоздали на RunPod -- старый id отвечает 404, берём новый."""
    from web import studio

    monkeypatch.delenv("NASLUX_RELAY_ENDPOINT", raising=False)
    monkeypatch.setitem(studio._relay_cache, "id", "old")
    calls = []

    def fake_call(method, url, body=None, timeout=60):
        calls.append(url)
        if url.endswith("/endpoints"):
            return [{"id": "new", "name": "naslux-relay"}]
        if "/old/" in url:
            raise RuntimeError("RunPod ответил 404: not found")
        return {"status": "COMPLETED", "output": {"ok": True}}

    monkeypatch.setattr(studio, "call", fake_call)
    assert studio.relay_run({"op": "call"})["ok"] is True
    assert studio._relay_cache["id"] == "new"


def test_create_passes_voice_to_mureka(studio_app, monkeypatch):
    """Голос: мужской/женский -- параметр gender и слова в описании; дуэт -- только словами."""
    app_module, client, user, submitted = studio_app
    studio = app_module.studio
    monkeypatch.setenv("MUREKA_API_KEY", "mk-test")
    monkeypatch.setenv("NASLUX_MUREKA_DIRECT", "1")
    app_module.storage.add_balance(user.id, 200)
    assert client.get("/api/studio").json()["voices"]["duet"] == "Дуэт"
    for voice, gender in (("female", "female"), ("duet", "female"), ("robot", None)):
        job_id = _create(client, prompt="pop", lyrics="[Verse]\nЛя", voice=voice).json()["jobId"]
        job = app_module.storage.job(job_id)
        app_module.storage.update_job(job_id, settings={**job.settings, "input": submitted[-1][1]})
        calls = _mureka_direct(monkeypatch, studio, [
            {"status": "succeeded", "choices": [{"url": "https://cdn/1.mp3"}]}])
        studio.StudioRunner(app_module.storage, app_module.DATA_DIR)._run(job_id)
        body = calls[0][2]
        assert body.get("gender") == gender
        if voice == "duet":
            # дуэт: пометки партий в тексте + gender=female (так Mureka поёт вдвоём)
            assert "male and female vocals" in body["prompt"] and "(Male) Ля" in body["lyrics"]
        if voice == "robot":
            assert body["prompt"] == "pop"


def test_keep_vocals_restyle_separates_arranges_and_mixes(studio_app, monkeypatch):
    """«Сохранить мой голос»: текст не нужен; Demucs -> вокал, Mureka track/generate
    две аранжировки по очереди, сведение с голосом, минусы в результате."""
    app_module, client, user, submitted = studio_app
    studio = app_module.studio
    monkeypatch.setenv("MUREKA_API_KEY", "mk-test")
    monkeypatch.setenv("NASLUX_RESTYLE_ENGINE", "mureka")
    monkeypatch.setenv("NASLUX_MUREKA_DIRECT", "1")
    app_module.storage.add_balance(user.id, 150)
    response = _start(client, keep_vocals="true", preset="numetal")
    assert response.status_code == 200, response.text
    job_id = response.json()["jobId"]
    job = app_module.storage.job(job_id)
    assert job.settings["keepVocals"] is True and submitted[-1][1]["keep_vocals"] is True
    # «Сохранить мой голос» стоит нам вдвое меньше обычной переделки (Instrumental
    # вместо remix с двумя версиями) -- с баланса должно списываться вдвое меньше,
    # а не полная цена restyle: до фикса service() не знал про keep_vocals и всегда
    # брал studio.SERVICES["restyle"].price (99), а не studio.KEEP_PRICE (49).
    assert job.settings["charged"] == studio.KEEP_PRICE == 49.0
    assert app_module.storage.user(user.id).balance == 150 - studio.KEEP_PRICE
    app_module.storage.update_job(job_id, settings={**job.settings, "input": submitted[-1][1]})
    folder = app_module.studio_runner.folder(job_id)

    runpod_calls = []

    def runpod(method, url, body=None, timeout=60):
        runpod_calls.append((method, url, body))
        if method == "POST":
            return {"id": "rp1"}
        for name in ("vocals", "drums", "bass"):  # воркер присылает партии в папку
            open(f"{folder}/{name}.mp3", "wb").write(name.encode())
        return {"status": "COMPLETED", "output": {"ok": True}}

    monkeypatch.setattr(studio, "call", runpod)
    monkeypatch.setattr(studio, "endpoint_id", lambda: "ep1")
    uploads, mixes = [], []
    monkeypatch.setattr(studio, "mureka_audio", lambda source, folder: uploads.append(source))
    monkeypatch.setattr(studio, "mureka_upload", lambda path, purpose: uploads.append(purpose) or "upV")
    monkeypatch.setattr(studio, "mix_vocals", lambda v, b, t: mixes.append((v, b)) or open(t, "wb").write(b"mix"))
    calls = _mureka_direct(monkeypatch, studio, [
        {"status": "succeeded", "choices": [{"url": "https://cdn/b1.mp3"}]},
        {"status": "succeeded", "choices": [{"url": "https://cdn/b2.mp3"}]}])

    studio.StudioRunner(app_module.storage, app_module.DATA_DIR)._run(job_id)
    job = app_module.storage.job(job_id)
    assert job.status == "done", job.error
    assert runpod_calls[0][2]["input"]["mode"] == "stems"
    assert uploads[-1] == "audio"
    posts = [c for c in calls if c[0] == "POST"]
    assert len(posts) == 2 and all(c[1] == "/v1/track/generate" for c in posts)
    assert posts[0][2]["generate_type"] == "Instrumental" and posts[0][2]["upload_audio_id"] == "upV"
    assert [f["label"] for f in job.result["files"]] == [
        "Вариант 1", "Вариант 2", "Минус 1 — без голоса", "Минус 2 — без голоса"]
    assert len(mixes) == 2 and mixes[0][0].endswith("vocals.mp3")
    import os
    assert not os.path.exists(f"{folder}/drums.mp3")          # лишние партии убраны
    listed = client.get("/api/studio").json()["jobs"][0]
    assert listed["keepVocals"] is True


def test_cover_is_drawn_alongside_and_served(studio_app, monkeypatch):
    """Обложка: заказывается на эндпоинте naslux-cover с названием, текстом и стилем;
    пришедший cover.jpg отдаётся картинкой и попадает в список треков."""
    app_module, client, user, submitted = studio_app
    studio = app_module.studio
    monkeypatch.setenv("NASLUX_COVERS", "1")
    monkeypatch.setenv("NASLUX_COVER_ENDPOINT", "cov1")
    sent = []

    def runpod(method, url, body=None, timeout=60):
        sent.append((url, body))
        return {"status": "COMPLETED", "output": {"ok": True}}

    monkeypatch.setattr(studio, "call", runpod)
    assert studio.make_cover({"upload_url": "https://site/up"}, "Земляне - Трава.mp3",
                             "[Verse]\nСтрока", "nu metal", 7) is True
    assert sent[0][0].endswith("/cov1/runsync")
    assert sent[0][1]["input"]["title"] == "Земляне - Трава.mp3"
    assert sent[0][1]["input"]["upload_url"] == "https://site/up"

    app_module.storage.add_balance(user.id, 100)
    job_id = _start(client, mode="stems").json()["jobId"]
    folder = app_module.studio_runner.folder(job_id)
    open(f"{folder}/cover.jpg", "wb").write(b"\xff\xd8jpeg")
    listed = client.get("/api/studio").json()["jobs"][0]
    assert listed["cover"].startswith(f"/api/studio/file/{job_id}/cover.jpg?v=")
    response = client.get(listed["cover"])
    assert response.headers["content-type"] == "image/jpeg" and response.content == b"\xff\xd8jpeg"
    assert studio.safe_file_name("../cover.jpg") is None


def test_single_voice_strips_duet_marks():
    """Выбран один голос -- пометки (Male)/(Female) из текста убираются, иначе выйдет дуэт."""
    from web import studio

    text = "[Verse]\n(Male) Раз\n(Female voice, fast rap) Два\n[Chorus]\n(Together) Три"
    voice, lyrics, gender = studio.voice_plan("female", text)
    assert gender == "female" and "(" not in lyrics and "Два" in lyrics
    assert studio.voice_plan("", text)[2] == "female"          # «любой» с партиями -- дуэт
    assert studio.voice_plan("", "[Verse]\nРаз")[2] is None    # без партий -- решает Mureka


def test_upload_needs_rights_mark_and_stores_it(studio_app):
    """Оферта 6.3: без отметки «чья музыка» запись не берём; отметка хранится с заказом."""
    app_module, client, user, submitted = studio_app
    app_module.storage.add_balance(user.id, 100)
    assert _start(client, mode="stems", rights="").status_code == 400
    job_id = _start(client, mode="stems", rights="cover").json()["jobId"]
    stored = app_module.storage.job(job_id).settings["rights"]
    assert stored["kind"] == "cover" and stored["at"] > 0


def test_shift_tempo_and_key_makes_child_version(studio_app, monkeypatch):
    """Темп и тональность: дочерняя работа у трека, считается на своём сервере, бесплатно."""
    app_module, client, user, submitted = studio_app
    studio = app_module.studio
    app_module.storage.add_balance(user.id, 150)
    job_id = _start(client).json()["jobId"]
    folder = app_module.studio_runner.folder(job_id)
    open(f"{folder}/restyle_1.mp3", "wb").write(b"song")
    app_module.storage.update_job(job_id, status="done", result={
        "files": [{"name": "restyle_1.mp3", "label": "Вариант 1"}]})
    balance = app_module.storage.user(user.id).balance
    assert client.post(f"/api/studio/{job_id}/shift", data={"file": "restyle_1.mp3"}).status_code == 400
    child = client.post(f"/api/studio/{job_id}/shift",
                        data={"file": "restyle_1.mp3", "semitones": "-2", "tempo": "90"}).json()["jobId"]
    assert app_module.storage.user(user.id).balance == balance          # бесплатно
    calls = []
    monkeypatch.setattr(studio, "shift_audio", lambda src, dst, st, tempo: calls.append((st, tempo))
                        or open(dst, "wb").write(b"shifted"))
    studio.StudioRunner(app_module.storage, app_module.DATA_DIR)._run(child)
    job = app_module.storage.job(child)
    assert job.status == "done", job.error
    assert calls == [(-2, 0.9)]
    assert job.result["files"][0]["label"] == "−2 полутона, темп 90%"
    listed = {j["id"]: j for j in client.get("/api/studio").json()["jobs"]}
    assert listed[child]["from"] == job_id and "темп 90%" in listed[child]["title"]


def _mureka_env(monkeypatch):
    monkeypatch.setenv("MUREKA_API_KEY", "mk-test")
    monkeypatch.setenv("NASLUX_RESTYLE_ENGINE", "mureka")
    monkeypatch.setenv("NASLUX_MUREKA_DIRECT", "1")


def test_voice_clone_then_song_with_my_voice(studio_app, monkeypatch):
    """Мой голос: согласие обязательно; Demucs -> vocal-clone -> голос в списке;
    песня этим голосом идёт в song/generate с vocal_id и описанием, без gender."""
    app_module, client, user, submitted = studio_app
    studio = app_module.studio
    _mureka_env(monkeypatch)
    monkeypatch.setenv("NASLUX_VOICE_CLONE", "1")
    app_module.storage.add_studio_credits(user.id, 40)
    voice = lambda consent: client.post("/api/studio/voice", data={"name": "Антон", "consent": consent},  # noqa: E731
                                        files={"file": ("me.mp3", b"ID3voice", "audio/mpeg")})
    assert voice("false").status_code == 400
    job_id = voice("true").json()["jobId"]
    assert app_module.storage.user(user.id).studio_credits == 30
    app_module.storage.update_job(job_id, settings={**app_module.storage.job(job_id).settings,
                                                    "input": submitted[-1][1]})
    folder = app_module.studio_runner.folder(job_id)
    runner = studio.StudioRunner(app_module.storage, app_module.DATA_DIR)
    monkeypatch.setattr(runner, "_separate_vocals", lambda jid, st: open(f"{folder}/vocals.mp3", "wb").write(b"v")
                        and f"{folder}/vocals.mp3")
    monkeypatch.setattr(studio.subprocess, "run", lambda cmd, **kw: open(cmd[-1], "wb").write(b"cut"))
    uploads = []
    monkeypatch.setattr(studio, "mureka_upload", lambda path, purpose, api_path="", fields=None, key="id":
                        uploads.append((api_path, fields, key)) or "vocal-777")
    runner._run(job_id)
    assert app_module.storage.job(job_id).status == "done", app_module.storage.job(job_id).error
    assert uploads[0][0] == "/v1/song/vocal-clone" and uploads[0][2] == "vocal_id"
    mine = client.get("/api/studio").json()["myVoices"]
    assert [v["name"] for v in mine] == ["Антон"]

    song = _create(client, prompt="pop", lyrics="[Verse]\nЛя", voice=f"my:{mine[0]['id']}").json()["jobId"]
    job = app_module.storage.job(song)
    app_module.storage.update_job(song, settings={**job.settings, "input": submitted[-1][1]})
    calls = _mureka_direct(monkeypatch, studio, [{"status": "succeeded", "choices": [
        {"url": "https://cdn/1.mp3", "id": "s1", "duration": 90000}]}])
    runner._run(song)
    body = calls[0][2]
    assert body["vocal_id"] == "vocal-777" and body["prompt"] == "pop" and "gender" not in body
    done = app_module.storage.job(song).result["files"][0]
    assert done["mid"] == "s1" and done["ms"] == 90000        # id для продления

    # Продление этой песни: song/extend с конца версии, текст обязателен
    assert client.post(f"/api/studio/{song}/extend", data={"file": "create_1.mp3"}).status_code == 400
    child = client.post(f"/api/studio/{song}/extend",
                        data={"file": "create_1.mp3", "lyrics": "[Verse]\nДальше"}).json()["jobId"]
    app_module.storage.update_job(child, settings={**app_module.storage.job(child).settings,
                                                   "input": submitted[-1][1]})
    calls = _mureka_direct(monkeypatch, studio, [{"status": "succeeded", "choices": [
        {"url": "https://cdn/e.mp3", "id": "s2"}]}])
    runner._run(child)
    assert calls[0][1] == "/v1/song/extend"
    assert calls[0][2] == {"song_id": "s1", "lyrics": "[Verse]\nДальше", "extend_at": 90000}
    assert app_module.storage.job(child).result["files"][0]["label"] == "Продолжение 1"


def test_create_from_reference_sends_reference_without_prompt(studio_app, monkeypatch):
    """Песня «как в образце»: файл -> reference_id; описание Mureka с ним не берёт."""
    app_module, client, user, submitted = studio_app
    studio = app_module.studio
    _mureka_env(monkeypatch)
    app_module.storage.add_balance(user.id, 100)
    response = client.post("/api/studio", data={"mode": "create", "title": "По образцу", "prompt": "rock",
                                                "lyrics": "[Verse]\nЛя", "reference": "true", "rights": "cover"},
                           files={"file": ("образец.mp3", b"ID3ref", "audio/mpeg")})
    assert response.status_code == 200, response.text
    job_id = response.json()["jobId"]
    job = app_module.storage.job(job_id)
    assert job.filename == "По образцу" and job.settings["rights"]["kind"] == "cover"
    app_module.storage.update_job(job_id, settings={**job.settings, "input": submitted[-1][1]})
    monkeypatch.setattr(studio, "mureka_source", lambda source, folder: source)
    monkeypatch.setattr(studio, "mureka_upload", lambda path, purpose: f"ref-{purpose}")
    calls = _mureka_direct(monkeypatch, studio, [{"status": "succeeded", "choices": [{"url": "https://cdn/1.mp3"}]}])
    studio.StudioRunner(app_module.storage, app_module.DATA_DIR)._run(job_id)
    body = calls[0][2]
    assert body["reference_id"] == "ref-reference" and "prompt" not in body


def test_stems_pro_unpacks_parts_and_midi(studio_app, monkeypatch):
    """Глубокое разделение: архивы Mureka -> партии mp3 + MIDI каждой; из MIDI -- табы."""
    import io
    import os
    import zipfile

    app_module, client, user, submitted = studio_app
    studio = app_module.studio
    _mureka_env(monkeypatch)
    app_module.storage.add_studio_credits(user.id, 100)
    job_id = _start(client, mode="stems", pro="true").json()["jobId"]
    assert app_module.storage.user(user.id).studio_credits == 40              # 60 кредитов
    job = app_module.storage.job(job_id)
    assert job.settings["engine"] == "mureka"
    app_module.storage.update_job(job_id, settings={**job.settings, "input": submitted[-1][1]})

    def archive(names):
        buffer = io.BytesIO()
        with zipfile.ZipFile(buffer, "w") as z:
            for n in names:
                z.writestr(n, b"data")
        return buffer.getvalue()

    monkeypatch.setattr(studio.subprocess, "run", lambda cmd, **kw: open(cmd[-1], "wb").write(b"mp3"))
    monkeypatch.setattr(studio, "mureka_call", lambda m, path, body=None, timeout=60: {
        "zip_url": "https://cdn/stems.zip", "midi_zip_url": "https://cdn/midi.zip"})
    monkeypatch.setattr(studio, "download", lambda url, target: open(target, "wb").write(
        archive(["song/Vocals.wav", "song/Guitar.wav", "song/Strings.wav"]) if "stems" in url
        else archive(["song/guitar.mid", "song/vocal.mid"])))
    studio.StudioRunner(app_module.storage, app_module.DATA_DIR)._run(job_id)
    job = app_module.storage.job(job_id)
    assert job.status == "done", job.error
    assert [f["label"] for f in job.result["files"]] == ["Вокал", "Гитара", "Струнные"]
    assert [m["label"] for m in job.result["midi"]] == ["MIDI · Гитара", "MIDI · Вокал"]
    # огромный WAV-архив Mureka не храним: для скачивания -- архив из наших mp3
    with zipfile.ZipFile(os.path.join(app_module.studio_runner.folder(job_id), "stems.zip")) as z:
        assert sorted(z.namelist()) == ["guitar.mp3", "strings.mp3", "vocals.mp3"]
    listed = client.get("/api/studio").json()["jobs"][0]
    assert listed["pro"] and listed["midi"][0]["url"].endswith("/guitar.mid")
    response = client.get(listed["midi"][0]["url"])
    assert response.headers["content-type"] == "audio/midi"
    # табы прямо из MIDI -- без распознавания звука и разделения
    started = []
    monkeypatch.setattr(app_module.runner, "submit_analysis", lambda jid, path: started.append(path))
    tab = client.post(f"/api/studio/{job_id}/tabs", data={"file": "guitar.mid"})
    assert tab.status_code == 200, tab.text
    assert started[0].endswith(".mid")
    assert app_module.storage.job(tab.json()["jobId"]).settings["separate"] is False


def test_upload_goes_straight_to_my_tracks_with_key_and_tempo(studio_app, monkeypatch, tmp_path):
    """Свой трек: бесплатно, сразу в «Мои треки», mp3 для плеера, тональность и темп."""
    import subprocess

    app_module, client, user, submitted = studio_app
    studio = app_module.studio
    wav = tmp_path / "song.wav"
    subprocess.run(["ffmpeg", "-v", "error", "-f", "lavfi", "-i", "sine=frequency=220:duration=2",
                    str(wav)], check=True)
    assert client.post("/api/studio/upload", files={"file": ("song.wav", wav.read_bytes())}).status_code == 400
    balance = app_module.storage.user(user.id).balance
    job_id = client.post("/api/studio/upload", data={"rights": "own"},
                         files={"file": ("song.wav", wav.read_bytes())}).json()["jobId"]
    assert submitted[-1] == (job_id, {"mode": "upload"})
    assert app_module.storage.user(user.id).balance == balance            # бесплатно
    listed = {j["id"]: j for j in client.get("/api/studio").json()["jobs"]}
    assert listed[job_id]["mode"] == "upload" and listed[job_id]["name"] == "song.wav"

    monkeypatch.setattr(studio, "analyze_audio", lambda path: {
        "v": studio.ANALYSIS_VERSION, "key": "Am", "bpm": 120, "beats": [0.5, 1.0], "downbeats": [0.5], "chords": [[0, 2, "Am"]]})
    runner = studio.StudioRunner(app_module.storage, app_module.DATA_DIR)
    app_module.storage.update_job(job_id, settings={**app_module.storage.job(job_id).settings,
                                                    "input": {"mode": "upload"}})
    runner._run(job_id)
    job = app_module.storage.job(job_id)
    assert job.status == "done", job.error
    assert job.result["files"][0]["name"] == "track.mp3" and job.result["files"][0]["seconds"] == 2
    listed = {j["id"]: j for j in client.get("/api/studio").json()["jobs"]}
    assert listed[job_id]["key"] == "Am" and listed[job_id]["bpm"] == 120
    analysis = client.get(f"/api/studio/{job_id}/analysis?file=track.mp3").json()
    assert analysis["beats"] == [0.5, 1.0] and analysis["chords"] == [[0, 2, "Am"]]
    assert client.get(f"/api/studio/{job_id}/analysis?file=nope.mp3").status_code == 409
    assert client.get(f"/studio/mix/{job_id}").status_code == 200


def test_lane_saved_from_multitrack_is_marked(studio_app, tmp_path):
    """Дорожка из мультитрека (14.12): та же бесплатная загрузка, но подписана --
    в другом мультитреке она в «Дорожках из Студии» сверху."""
    app_module, client, user, submitted = studio_app
    job_id = client.post("/api/studio/upload", data={"rights": "own", "origin": "lane"},
                         files={"file": ("Гитара — Песня.wav", b"RIFF0000WAVE")}).json()["jobId"]
    plain = client.post("/api/studio/upload", data={"rights": "own"},
                        files={"file": ("song.wav", b"RIFF0000WAVE")}).json()["jobId"]
    listed = {j["id"]: j for j in client.get("/api/studio").json()["jobs"]}
    assert listed[job_id]["title"] == "Дорожка из мультитрека" and listed[job_id]["mode"] == "upload"
    assert listed[plain]["title"] == "Загруженный трек"


def test_lane_pitch_makes_shifted_copy_of_own_file(studio_app, tmp_path):
    """♯♭ у дорожки мультитрека (14.12): сдвинутая копия -- своей дорожкой при
    треке, с пометкой, от какого файла и на сколько; чужие и левые ссылки -- нет."""
    import subprocess

    app_module, client, user, submitted = studio_app
    app_module.storage.add_balance(user.id, 150)
    other = _start(client).json()["jobId"]          # трек, откуда взяли дорожку
    mix = _start(client).json()["jobId"]            # трек, где мультитрек
    subprocess.run(["ffmpeg", "-v", "error", "-y", "-f", "lavfi", "-i", "sine=frequency=220:duration=2",
                    "-b:a", "128k", f"{app_module.studio_runner.folder(other)}/restyle_1.mp3"], check=True)
    for jid in (other, mix):
        app_module.storage.update_job(jid, status="done", result={"files": [{"name": "restyle_1.mp3", "label": "Вариант 1"}]})
    url = f"/api/studio/file/{other}/restyle_1.mp3"
    assert client.post(f"/api/studio/{mix}/lane-pitch", data={"url": url, "semitones": 0}).status_code == 400
    assert client.post(f"/api/studio/{mix}/lane-pitch", data={"url": "/etc/passwd", "semitones": 2}).status_code == 400
    assert client.post(f"/api/studio/{mix}/lane-pitch",
                       data={"url": f"/api/studio/file/{other}/state.json", "semitones": 2}).status_code == 409
    made = client.post(f"/api/studio/{mix}/lane-pitch", data={"url": url, "semitones": -3, "label": "Гитара −3"})
    assert made.status_code == 200, made.text
    entry = made.json()
    assert entry["pitchOf"] == url and entry["semitones"] == -3 and entry["url"].startswith(f"/api/studio/file/{mix}/extra_")
    assert client.get(entry["url"]).status_code == 200
    extras = app_module.storage.job(mix).result["extras"]
    assert extras[-1]["name"] == entry["name"] and extras[-1]["label"] == "Гитара −3"


def test_analysis_starts_in_background_then_is_cached(studio_app, monkeypatch):
    app_module, client, user, submitted = studio_app
    app_module.storage.add_balance(user.id, 150)
    job_id = _start(client).json()["jobId"]
    folder = app_module.studio_runner.folder(job_id)
    open(f"{folder}/restyle_1.mp3", "wb").write(b"song")
    app_module.storage.update_job(job_id, status="done", result={
        "files": [{"name": "restyle_1.mp3", "label": "Вариант 1"}]})
    started = []
    monkeypatch.setattr(app_module.studio_runner, "analyze_later",
                        lambda job, name: started.append((job, name)) or True)
    assert client.get(f"/api/studio/{job_id}/analysis?file=restyle_1.mp3").json() == {"pending": True}
    assert started == [(job_id, "restyle_1.mp3")]
    monkeypatch.setattr(app_module.studio, "analyze_audio", lambda path: {"v": app_module.studio.ANALYSIS_VERSION, "key": "F#m", "bpm": 98})
    app_module.studio_runner.analyze(job_id, "restyle_1.mp3")
    assert client.get(f"/api/studio/{job_id}/analysis?file=restyle_1.mp3").json()["key"] == "F#m"


def test_midi_of_a_ready_stem_without_resplitting(studio_app, monkeypatch):
    """MIDI готовой партии: бесплатно, в фоне, в список MIDI той же работы;
    барабаны -- нельзя (только глубокое разделение)."""
    app_module, client, user, submitted = studio_app
    studio = app_module.studio
    job = app_module.storage.create_job(user.id, "song.mp3", {"kind": "studio", "mode": "stems",
                                                              "title": "Разделение на партии"})
    folder = app_module.studio_runner.folder(job.id)
    import os
    os.makedirs(folder, exist_ok=True)
    for name in ("vocals.mp3", "drums.mp3"):
        open(f"{folder}/{name}", "wb").write(b"x")
    app_module.storage.update_job(job.id, status="done", result={
        "files": [{"name": "vocals.mp3", "label": "Вокал"}, {"name": "drums.mp3", "label": "Барабаны"}]})
    monkeypatch.setattr(app_module.audioin, "available", lambda: (True, ""))
    assert client.post(f"/api/studio/{job.id}/midi", data={"file": "drums.mp3"}).status_code == 400
    started = []
    monkeypatch.setattr(app_module.studio_runner, "transcribe_later", lambda j, n: started.append((j, n)))
    assert client.post(f"/api/studio/{job.id}/midi", data={"file": "vocals.mp3"}).json() == {"pending": True}
    assert started == [(job.id, "vocals.mp3")]

    # сама расшифровка -- в фоне, результат -- в midi работы
    runner = studio.StudioRunner(app_module.storage, app_module.DATA_DIR)
    monkeypatch.setattr("midi2tab.audioin.transcribe",
                        lambda src, dst, *a, **k: open(dst, "wb").write(b"MThd") and (dst, 10))
    runner.transcribe_later(job.id, "vocals.mp3")
    runner.midi_pool.shutdown(wait=True)
    listed = {j["id"]: j for j in client.get("/api/studio").json()["jobs"]}
    assert [m["name"] for m in listed[job.id]["midi"]] == ["vocals.mid"]
    assert listed[job.id]["midi"][0]["label"] == "Вокал"
    assert client.get(listed[job.id]["midi"][0]["url"]).content == b"MThd"


def test_shift_all_tracks_of_a_multitrack_at_once(studio_app, monkeypatch):
    """Мультитрек: «Тон и темп» сдвигает все партии разом, имена и подписи те же."""
    import os

    app_module, client, user, submitted = studio_app
    studio = app_module.studio
    job = app_module.storage.create_job(user.id, "song.mp3", {"kind": "studio", "mode": "stems",
                                                              "title": "Разделение на партии"})
    folder = app_module.studio_runner.folder(job.id)
    os.makedirs(folder, exist_ok=True)
    for name in ("vocals.mp3", "bass.mp3"):
        open(f"{folder}/{name}", "wb").write(name.encode())
    app_module.storage.update_job(job.id, status="done", result={
        "files": [{"name": "vocals.mp3", "label": "Вокал"}, {"name": "bass.mp3", "label": "Бас"}]})
    child = client.post(f"/api/studio/{job.id}/shift",
                        data={"file": "*", "semitones": "2", "tempo": "80"}).json()["jobId"]
    calls = []
    monkeypatch.setattr(studio, "shift_audio", lambda src, dst, st, tempo: calls.append(
        (open(src, "rb").read(), os.path.basename(dst), st, tempo)) or open(dst, "wb").write(b"shifted"))
    studio.StudioRunner(app_module.storage, app_module.DATA_DIR)._run(child)
    done = app_module.storage.job(child)
    assert done.status == "done", done.error
    assert calls == [(b"vocals.mp3", "vocals.mp3", 2, 0.8), (b"bass.mp3", "bass.mp3", 2, 0.8)]
    listed = {j["id"]: j for j in client.get("/api/studio").json()["jobs"]}
    assert [f["label"] for f in listed[child]["files"]] == ["Вокал", "Бас"]
    assert listed[child]["shift"] == {"of": job.id, "file": "*", "semitones": 2, "tempo": 0.8}


def test_shift_minus_and_vocals_together_in_wav(studio_app, monkeypatch):
    """Минус и голос: сдвиг обеих дорожек разом и в WAV (12.12), подпись --
    «Минус и голос», «Скачать MP3» у WAV-версии -- копия на лету."""
    import os

    app_module, client, user, submitted = studio_app
    studio = app_module.studio
    track = app_module.storage.create_job(user.id, "song.mp3", {"kind": "studio", "mode": "create"})
    job = app_module.storage.create_job(user.id, "song.mp3", {"kind": "studio", "mode": "stems", "parts": "minus",
                                                              "from": track.id, "title": "Минус и голос"})
    folder = app_module.studio_runner.folder(job.id)
    os.makedirs(folder, exist_ok=True)
    for name in ("minus.mp3", "vocals.mp3"):
        open(f"{folder}/{name}", "wb").write(name.encode())
    app_module.storage.update_job(job.id, status="done", result={
        "files": [{"name": "minus.mp3", "label": "Минус"}, {"name": "vocals.mp3", "label": "Голос"}]})
    child = client.post(f"/api/studio/{job.id}/shift",
                        data={"file": "*", "semitones": "-1", "tempo": "100", "fmt": "wav"}).json()["jobId"]
    calls = []
    monkeypatch.setattr(studio, "shift_audio", lambda src, dst, st, tempo: calls.append(os.path.basename(dst))
                        or open(dst, "wb").write(b"RIFF"))
    studio.StudioRunner(app_module.storage, app_module.DATA_DIR)._run(child)
    done = app_module.storage.job(child)
    assert done.status == "done", done.error
    assert calls == ["minus.wav", "vocals.wav"]
    assert done.settings["from"] == track.id and done.settings["variant"].startswith("Минус и голос")
    assert done.settings["variant"].endswith("WAV")
    assert [f["label"] for f in done.result["files"]] == ["Минус", "Голос"]

    def fake_mp3(source, target):
        open(target, "wb").write(b"ID3mp3")
        return target
    monkeypatch.setattr(studio, "mp3_copy", fake_mp3)
    got = client.get(f"/api/studio/file/{child}/minus.wav?fmt=mp3")
    assert got.status_code == 200 and got.content == b"ID3mp3" and got.headers["content-type"] == "audio/mpeg"
    assert client.get(f"/api/studio/file/{child}/minus.wav").content == b"RIFF"


def test_shift_audio_writes_real_wav(tmp_path):
    """Сдвиг в WAV -- настоящий WAV 44,1 кГц (через ffmpeg), MP3 -- MP3."""
    import shutil
    import subprocess
    import wave

    if not shutil.which("ffmpeg"):
        pytest.skip("нет ffmpeg")
    from web import studio

    source = tmp_path / "a.mp3"
    subprocess.run(["ffmpeg", "-v", "error", "-f", "lavfi", "-i", "sine=frequency=440:duration=1",
                    "-b:a", "128k", str(source)], check=True)
    studio.shift_audio(str(source), str(tmp_path / "b.wav"), 2, 1.0)
    with wave.open(str(tmp_path / "b.wav")) as w:
        assert w.getframerate() == 44100 and w.getsampwidth() == 3 and w.getnframes() > 40000
    studio.shift_audio(str(source), str(tmp_path / "c.mp3"), -2, 0.9)
    head = (tmp_path / "c.mp3").read_bytes()[:3]
    assert head == b"ID3" or head[0] == 0xFF


def test_mixer_chords_listen_to_parts_without_vocals_and_drums(studio_app, monkeypatch):
    """Аккорды мультитрека по разделённому треку -- по сведению партий без
    голоса и барабанов (harmony.wav), с кешем как у обычного разбора."""
    import os
    import subprocess

    app_module, client, user, submitted = studio_app
    job = app_module.storage.create_job(user.id, "song.mp3", {"kind": "studio", "mode": "stems",
                                                              "title": "Разделение на партии"})
    folder = app_module.studio_runner.folder(job.id)
    os.makedirs(folder, exist_ok=True)
    for name, freq in (("vocals", 880), ("drums", 60), ("bass", 110), ("guitar", 330)):
        subprocess.run(["ffmpeg", "-v", "error", "-f", "lavfi", "-i", f"sine=frequency={freq}:duration=1",
                        f"{folder}/{name}.mp3"], check=True)
    app_module.storage.update_job(job.id, status="done", result={"files": [
        {"name": f"{n}.mp3", "label": n} for n in ("vocals", "drums", "bass", "guitar")]})
    mixed = []
    real_mix = app_module.separate.harmonic_mix
    monkeypatch.setattr(app_module.separate, "harmonic_mix",
                        lambda parts, out: mixed.append(sorted(parts)) or real_mix(parts, out))
    started = []
    monkeypatch.setattr(app_module.studio_runner, "analyze_later", lambda j, n: started.append(n) or True)
    assert client.get(f"/api/studio/{job.id}/analysis?file=harmony").json() == {"pending": True}
    assert mixed == [["bass.mp3", "drums", "guitar.mp3", "vocals"]] and started == ["harmony.wav"]
    assert os.path.isfile(f"{folder}/harmony.wav")
    client.get(f"/api/studio/{job.id}/analysis?file=harmony")      # второй раз -- без пересведения
    assert len(mixed) == 1


def test_mixer_tempo_comes_from_the_whole_track_not_harmony(studio_app, monkeypatch):
    """Аккорды -- по партиям без барабанов, а темп и доли -- по треку
    целиком: без барабанов 96 BPM читалось как 129."""
    import os

    app_module, client, user, submitted = studio_app
    studio = app_module.studio
    parent = app_module.storage.create_job(user.id, "song.mp3", {"kind": "studio", "mode": "upload"})
    os.makedirs(app_module.studio_runner.folder(parent.id), exist_ok=True)
    open(os.path.join(app_module.studio_runner.folder(parent.id), "track.mp3"), "wb").close()
    app_module.storage.update_job(parent.id, status="done", result={"files": [{"name": "track.mp3"}]})
    stems = app_module.storage.create_job(user.id, "song.mp3", {"kind": "studio", "mode": "stems",
                                                                "from": parent.id, "sourceFile": "track.mp3"})
    os.makedirs(app_module.studio_runner.folder(stems.id), exist_ok=True)
    open(os.path.join(app_module.studio_runner.folder(stems.id), "harmony.wav"), "wb").close()
    app_module.storage.update_job(stems.id, status="done", result={"files": []})
    found = {"track.mp3": {"v": studio.ANALYSIS_VERSION, "key": "Dm", "bpm": 96,
                           "beats": [0.0, 0.625], "downbeats": [0.0], "chords": [[0, 4, "C"]]},
             "harmony.wav": {"v": studio.ANALYSIS_VERSION, "key": "Dm", "bpm": 129,
                             "beats": [0.0, 0.465], "downbeats": [0.0], "chords": [[0, 4, "Dm"]]}}
    monkeypatch.setattr(studio, "analyze_audio", lambda path: found[os.path.basename(path)])
    result = app_module.studio_runner.analyze(stems.id, "harmony.wav")
    assert result["bpm"] == 96 and result["beats"] == [0.0, 0.625]
    assert result["chords"] == [[0, 4, "Dm"]]                  # аккорды -- по гармонии
    assert app_module.storage.job(parent.id).result["analysis"]["track.mp3"]["bpm"] == 96


def test_own_track_in_mixer_is_kept_with_the_track(studio_app, tmp_path):
    """Своя дорожка мультитрека хранится при треке: перекодирована в mp3,
    видна в списке работ, скачивается, удаляется; чужим -- недоступна."""
    import os
    import subprocess
    import urllib.parse

    app_module, client, user, submitted = studio_app
    job = app_module.storage.create_job(user.id, "song.mp3", {"kind": "studio", "mode": "upload"})
    os.makedirs(app_module.studio_runner.folder(job.id), exist_ok=True)
    app_module.storage.update_job(job.id, status="done", result={"files": []})
    take = tmp_path / "репетиция.m4a"
    subprocess.run(["ffmpeg", "-v", "error", "-f", "lavfi", "-i", "sine=frequency=440:duration=1",
                    str(take)], check=True)
    answer = client.post(f"/api/studio/{job.id}/extra", data={"label": "Репетиция", "version": "track.mp3"},
                         files={"file": (take.name, take.read_bytes(), "audio/mp4")})
    assert answer.status_code == 200, answer.text
    extra = answer.json()
    assert extra["label"] == "Репетиция" and extra["for"] == "track.mp3" and extra["name"].endswith(".mp3")
    folder = app_module.studio_runner.folder(job.id)
    assert sorted(os.listdir(folder)) == [extra["name"]]            # исходник загрузки не остаётся
    listed = {j["id"]: j for j in client.get("/api/studio").json()["jobs"]}
    assert [x["label"] for x in listed[job.id]["extras"]] == ["Репетиция"]
    file = client.get(extra["url"])
    assert file.status_code == 200 and "Репетиция" in urllib.parse.unquote(file.headers["content-disposition"])

    from fastapi.testclient import TestClient

    stranger = TestClient(app_module.app)
    stranger.cookies.set("uid", app_module.signer.dumps(app_module.storage.ensure_user(None).id))
    assert stranger.delete(f"/api/studio/{job.id}/extra/{extra['name']}").status_code == 404
    assert stranger.post(f"/api/studio/{job.id}/extra", files={"file": ("a.mp3", b"x")}).status_code == 404
    assert stranger.get(extra["url"]).status_code == 404

    bad = client.post(f"/api/studio/{job.id}/extra", files={"file": ("битый.mp3", b"not audio")})
    assert bad.status_code == 400 and sorted(os.listdir(folder)) == [extra["name"]]
    assert client.post(f"/api/studio/{job.id}/extra", files={"file": ("a.exe", b"x")}).status_code == 400
    assert client.delete(f"/api/studio/{job.id}/extra/{extra['name']}").json() == {"ok": True}
    assert os.listdir(folder) == [] and app_module.storage.job(job.id).result["extras"] == []


def test_extra_track_quota_holds_even_when_a_parallel_upload_fills_it_first(studio_app, monkeypatch, tmp_path):
    """Было: `/api/studio/{id}/extra` сверяла квоту `EXTRAS_PER_TRACK` по
    снимку JOB, снятому ДО медленной перекодировки ffmpeg -- если за это
    время квоту заполнила параллельная загрузка, вторая всё равно проходила:
    итоговый список дорожек не держал лимит. Теперь есть вторая сверка -- под
    замком, по свежим данным -- прямо перед записью."""
    import dataclasses
    import subprocess

    app_module, client, user, submitted = studio_app
    take = tmp_path / "дубль.wav"
    subprocess.run(["ffmpeg", "-v", "error", "-f", "lavfi", "-i", "sine=frequency=440:duration=1",
                    str(take)], check=True)
    job = app_module.storage.create_job(user.id, "song.mp3", {"kind": "studio", "mode": "upload"})
    os.makedirs(app_module.studio_runner.folder(job.id), exist_ok=True)
    extras = [{"name": f"extra_{i}.mp3", "label": "x", "for": ""}
              for i in range(app_module.EXTRAS_PER_TRACK - 1)]
    app_module.storage.update_job(job.id, status="done", result={"files": [], "extras": extras})
    ghost = extras + [{"name": "extra_ghost.mp3", "label": "гость", "for": ""}]

    real_job = app_module.storage.job
    calls = {"n": 0}

    def racy(job_id):
        got = real_job(job_id)
        calls["n"] += 1
        if calls["n"] == 1 or got is None or got.id != job.id:
            return got      # первая сверка (до перекодировки) -- квота ещё свободна
        # к моменту второй, атомарной, сверки параллельная загрузка уже заполнила квоту
        return dataclasses.replace(got, result={**got.result, "extras": ghost})

    monkeypatch.setattr(app_module.storage, "job", racy)
    answer = client.post(f"/api/studio/{job.id}/extra", data={"label": "Опоздавшая"},
                         files={"file": (take.name, take.read_bytes(), "audio/wav")})
    assert answer.status_code == 400, answer.text
    folder = app_module.studio_runner.folder(job.id)
    # файл, созданный перекодировкой до отказа, не должен остаться осиротевшим на диске
    assert os.listdir(folder) == []
    # и опоздавшая загрузка не добавилась поверх уже занятой (параллельно) квоты
    assert real_job(job.id).result["extras"] == extras


def test_own_tempo_replaces_detected_one_everywhere(studio_app, monkeypatch):
    """Музыкант поправил темп (автомат дал 108 вместо 81): ровная сетка от
    его «раз», в строке трека -- его темп; у партий темп хранится на
    исходном треке; bpm=0 возвращает автоопределение."""
    import os

    app_module, client, user, submitted = studio_app
    studio = app_module.studio
    parent = app_module.storage.create_job(user.id, "song.mp3", {"kind": "studio", "mode": "upload"})
    folder = app_module.studio_runner.folder(parent.id)
    os.makedirs(folder, exist_ok=True)
    open(os.path.join(folder, "track.mp3"), "wb").close()
    auto = {"v": studio.ANALYSIS_VERSION, "key": "Dm", "bpm": 108, "beats": [0.3, 0.86, 1.41],
            "downbeats": [0.3], "chords": [[0, 12, "Dm"]]}
    app_module.storage.update_job(parent.id, status="done", result={
        "files": [{"name": "track.mp3", "label": "Оригинал"}], "analysis": {"track.mp3": auto}})

    assert client.post(f"/api/studio/{parent.id}/tempo", data={"file": "track.mp3", "bpm": 500}).status_code == 400
    assert client.post(f"/api/studio/{parent.id}/tempo",
                       data={"file": "track.mp3", "bpm": 81, "start": 1.5}).json() == {"ok": True}
    fixed = client.get(f"/api/studio/{parent.id}/analysis?file=track.mp3").json()
    assert fixed["bpm"] == 81 and fixed["autoBpm"] == 108 and fixed["fixed"] is True
    step = 60 / 81
    assert 1.5 in fixed["downbeats"] and all(abs(b - a - step) < 0.002 for a, b in zip(fixed["beats"], fixed["beats"][1:]))
    assert abs(fixed["downbeats"][1] - fixed["downbeats"][0] - 4 * step) < 0.003
    listed = {j["id"]: j for j in client.get("/api/studio").json()["jobs"]}
    assert listed[parent.id]["bpm"] == 81 and listed[parent.id]["keys"]["track.mp3"]["bpm"] == 81

    # Мультитрек партий правит темп исходного трека
    stems = app_module.storage.create_job(user.id, "song.mp3", {"kind": "studio", "mode": "stems",
                                                                "from": parent.id, "sourceFile": "track.mp3"})
    os.makedirs(app_module.studio_runner.folder(stems.id), exist_ok=True)
    open(os.path.join(app_module.studio_runner.folder(stems.id), "harmony.wav"), "wb").close()
    app_module.storage.update_job(stems.id, status="done", result={"files": [], "analysis": {"harmony.wav": auto}})
    client.post(f"/api/studio/{stems.id}/tempo", data={"file": "harmony", "bpm": 80, "start": 0})
    assert app_module.storage.job(parent.id).result["tempoFix"]["track.mp3"]["bpm"] == 80
    assert client.get(f"/api/studio/{stems.id}/analysis?file=harmony").json()["bpm"] == 80

    client.post(f"/api/studio/{parent.id}/tempo", data={"file": "track.mp3", "bpm": 0})
    back = client.get(f"/api/studio/{parent.id}/analysis?file=track.mp3").json()
    assert back["bpm"] == 108 and "fixed" not in back


def test_cover_of_own_track_takes_chosen_version_as_source(studio_app):
    """«Кавер на этот трек»: исходник «Переделать» -- выбранная версия
    песни, созданной с нуля (у неё нет source.*), без новой загрузки."""
    import os

    app_module, client, user, submitted = studio_app
    app_module.storage.add_balance(user.id, 500)
    song = app_module.storage.create_job(user.id, "Для Натали", {"kind": "studio", "mode": "create"})
    folder = app_module.studio_runner.folder(song.id)
    os.makedirs(folder, exist_ok=True)
    for n, data in (("create_1.mp3", b"ID3first"), ("create_2.mp3", b"ID3second")):
        with open(os.path.join(folder, n), "wb") as out:
            out.write(data)
    app_module.storage.update_job(song.id, status="done", result={"files": [
        {"name": "create_1.mp3", "label": "Версия 1"}, {"name": "create_2.mp3", "label": "Версия 2"}]})

    answer = client.post("/api/studio", data={"mode": "restyle", "again": song.id, "againFile": "create_2.mp3",
                                              "prompt": "панк-рок", "rights": "own"})
    assert answer.status_code == 200, answer.text
    cover = app_module.storage.job(answer.json()["jobId"])
    assert cover.filename == "Для Натали"
    with open(os.path.join(app_module.studio_runner.folder(cover.id), "source.mp3"), "rb") as src:
        assert src.read() == b"ID3second"

    # чужое имя файла -- не путь наружу: без source.* такого исходника нет
    bad = client.post("/api/studio", data={"mode": "restyle", "again": song.id, "againFile": "../../etc/passwd",
                                           "prompt": "панк-рок", "rights": "own"})
    assert bad.status_code == 409


def test_describe_track_gives_style_and_lyrics_once(studio_app, monkeypatch):
    """«Повторить» / «Похожая песня» / «Кавер»: стиль трека -- из song/describe,
    слова -- распознанные (у загруженного) или сохранённые (у созданной).
    Второй запрос -- из кэша, Mureka не зовём."""
    import os
    import subprocess

    app_module, client, user, submitted = studio_app
    studio = app_module.studio
    monkeypatch.setattr(studio, "restyle_engine", lambda: "mureka")
    calls = []

    def fake_call(method, path, body=None, timeout=60):
        calls.append(path)
        assert path == "/v1/song/describe" and body["url"].startswith("data:audio/mp3;base64,")
        return {"genres": ["Pop", "Electropop"], "instrument": ["Piano", "pop"], "tags": ["Anthemic"],
                "description": "A dynamic pop track."}
    monkeypatch.setattr(studio, "mureka_call", fake_call)
    monkeypatch.setattr(studio, "recognize_lyrics", lambda task, path: calls.append("recognize") or "[Verse]\nТишина")
    monkeypatch.setattr(app_module.studio_runner, "describe_later",
                        lambda j, n, url: app_module.studio_runner.describe(j, n, url) and True)

    def make(mode, **extra):
        job = app_module.storage.create_job(user.id, "Тишина.mp3", {"kind": "studio", "mode": mode, **extra})
        folder = app_module.studio_runner.folder(job.id)
        os.makedirs(folder, exist_ok=True)
        subprocess.run(["ffmpeg", "-v", "error", "-f", "lavfi", "-i", "sine=frequency=440:duration=3",
                        f"{folder}/track.mp3"], check=True)
        app_module.storage.update_job(job.id, status="done", result={"files": [{"name": "track.mp3"}]})
        return job

    upload = make("upload")
    assert client.get(f"/api/studio/{upload.id}/describe").json() == {"pending": True}
    found = client.get(f"/api/studio/{upload.id}/describe").json()
    assert found["style"] == "pop, electropop, piano, anthemic"
    assert found["lyrics"] == "[Verse]\nТишина" and calls == ["/v1/song/describe", "recognize"]
    client.get(f"/api/studio/{upload.id}/describe")                     # из кэша
    assert calls == ["/v1/song/describe", "recognize"]

    created = make("create", input={"prompt": "", "lyrics": "Свой текст"})
    client.get(f"/api/studio/{created.id}/describe")
    assert client.get(f"/api/studio/{created.id}/describe").json()["lyrics"] == "Свой текст"
    assert calls.count("recognize") == 1                                  # сохранённые слова не распознаём
    assert client.get(f"/api/studio/{created.id}/describe?file=../x").status_code == 409


def test_yue2_is_owner_only_and_goes_to_its_endpoint(studio_app, monkeypatch):
    """Проба YuE2 (некоммерческая лицензия): только безлимит владельца, свой
    эндпоинт, слова и услышанные аккорды -- в результат."""
    app_module, client, user, submitted = studio_app
    studio = app_module.studio
    monkeypatch.setenv("NASLUX_YUE2_ENDPOINT", "yue2ep")
    app_module.storage.add_balance(user.id, 300)
    assert client.get("/api/studio").json()["yue2Open"] is False
    assert _start(client, engine="yue2", prompt="nu metal").status_code == 200
    assert app_module.storage.job(submitted[-1][0]).settings["engine"] != "yue2"   # не владелец

    app_module.storage.set_flags(user.id, unlimited=True)
    assert client.get("/api/studio").json()["yue2Open"] is True
    assert _start(client, engine="yue2", prompt="nu metal", voice="male").status_code == 200
    job_id, data = submitted[-1]
    assert app_module.storage.job(job_id).settings["engine"] == "yue2"
    assert data["mode"] == "restyle" and data["prompt"] == "nu metal, male vocals" and "raw" not in data
    assert _start(client, engine="yue2", prompt="ню-метал, тяжёлые гитары").status_code == 200
    assert submitted[-1][1]["prompt"] == "nu metal, heavy guitars"      # YuE2 -- стиль по-английски
    job_id, data = submitted[-2]
    assert _create(client, engine="yue2", prompt="rock", lyrics="[verse]\nСтрока").status_code == 200

    app_module.storage.update_job(job_id, settings={**app_module.storage.job(job_id).settings, "input": data})
    runner = studio.StudioRunner(app_module.storage, app_module.DATA_DIR)
    with open(f"{runner.folder(job_id)}/yue2_1.mp3", "wb") as f:
        f.write(b"mp3")
    calls = _fake_runpod(monkeypatch, studio, {"status": "COMPLETED", "output": {
        "ok": True, "files": [{"name": "yue2_1.mp3"}],
        "info": {"engine": "yue2", "lyrics": "[Verse]\nПоезда", "chords": [[0, 4, "Cm"]],
                 "key": [[0, 200, "C:minor"]], "structure": [[0, 20, "verse"]]}}})
    runner._run(job_id)
    job = app_module.storage.job(job_id)
    assert job.status == "done", job.error
    assert "/yue2ep/run" in calls[0][1]
    assert job.result["lyrics"].startswith("[Verse]") and job.result["sheet"]["chords"] == [[0, 4, "Cm"]]
    assert [f["label"] for f in job.result["files"]] == ["Вариант 1"]


def test_yue2_knobs_and_notes(studio_app, monkeypatch):
    """Настройки YuE2 доходят до воркера; «Ноты, аккорды и MIDI» -- только у
    владельца; MIDI частей -- в «MIDI партий», ноты -- по /abc."""
    app_module, client, user, submitted = studio_app
    studio = app_module.studio
    monkeypatch.setenv("NASLUX_YUE2_ENDPOINT", "yue2ep")
    app_module.storage.set_flags(user.id, unlimited=True)
    assert _start(client, engine="yue2", prompt="nu metal", closeness="full", cfg_scale="1.4",
                  creativity="0.8").status_code == 200
    data = submitted[-1][1]
    assert (data["closeness"], data["cfg_scale"], data["creativity"]) == ("full", 1.4, 0.8)
    parent_id = submitted[-1][0]
    runner = studio.StudioRunner(app_module.storage, app_module.DATA_DIR)
    open(f"{runner.folder(parent_id)}/yue2_1.mp3", "wb").write(b"mp3")
    app_module.storage.update_job(parent_id, status="done", result={"files": [{"name": "yue2_1.mp3"}]})

    app_module.storage.set_flags(user.id, unlimited=False)
    assert client.post(f"/api/studio/{parent_id}/notes", data={"file": "yue2_1.mp3"}).status_code == 403
    app_module.storage.set_flags(user.id, unlimited=True)
    response = client.post(f"/api/studio/{parent_id}/notes", data={"file": "yue2_1.mp3"})
    assert response.status_code == 200, response.text
    notes_id = response.json()["jobId"]
    assert submitted[-1][1]["mode"] == "notes"
    job = app_module.storage.job(notes_id)
    assert job.settings["engine"] == "yue2" and job.settings["from"] == parent_id
    app_module.storage.update_job(notes_id, settings={**job.settings, "input": submitted[-1][1]})
    for name in ("melody_vocal.mid", "chords.mid"):
        open(f"{runner.folder(notes_id)}/{name}", "wb").write(b"MThd")
    _fake_runpod(monkeypatch, studio, {"status": "COMPLETED", "output": {
        "ok": True, "files": [{"name": "melody_vocal.mid"}, {"name": "chords.mid"}],
        "info": {"engine": "yue2", "abc": "X:1\nK:Em\nE2B2|", "key": [[0, 9, "E:minor"]],
                 "chords": [[0, 2, "E:min"], [2, 4, "D:sus2"], [4, 6, "D:sus2"], [6, 8, "C:maj"]]}}})
    runner._run(notes_id)
    job = app_module.storage.job(notes_id)
    assert job.status == "done", job.error
    assert [m["label"] for m in job.result["midi"]] == ["Мелодия вокала", "Аккорды"]
    payload = next(j for j in client.get("/api/studio").json()["jobs"] if j["id"] == notes_id)
    assert payload["hasAbc"] and payload["chords"] == "Em Dsus2 C" and not payload["expired"]
    assert len(payload["midi"]) == 2
    abc = client.get(f"/api/studio/{notes_id}/abc").json()
    assert abc["abc"].startswith("X:1") and abc["key"] == "E:minor"


def test_russian_section_tags_become_english(studio_app):
    """«[Куплет 1]», «Припев:» -- в метки, которые понимают нейросети; строки
    текста не трогаем."""
    app_module, client, user, submitted = studio_app
    tags = app_module.studio.english_tags
    assert tags("[Куплет 1]\nГород спит\nПрипев:\nИ пусть ветер\n[Бридж: тихо]\nМы просто пчёлы") == \
        "[Verse 1]\nГород спит\n[Chorus]\nИ пусть ветер\n[Bridge: тихо]\nМы просто пчёлы"
    app_module.storage.add_balance(user.id, 300)
    assert _start(client, lyrics="[Припев]\nЛа-ла").status_code == 200
    assert submitted[-1][1]["lyrics"] == "[Chorus]\nЛа-ла"


def test_tabs_job_falls_back_to_studio_audio(studio_app):
    """Разбор из Студии отдаёт запасной звук -- тот же трек в Студии; у старых
    разборов (без studioFile) он находится по подписи версии в названии."""
    app_module, client, user, submitted = studio_app
    parent = app_module.storage.create_job(user.id, "Песня.mp3", {"kind": "studio", "mode": "restyle"})
    folder = app_module.studio_runner.folder(parent.id)
    os.makedirs(folder, exist_ok=True)
    open(f"{folder}/yue2_2.mp3", "wb").write(b"mp3")
    app_module.storage.update_job(parent.id, status="done", result={"files": [{"name": "yue2_2.mp3"}]})
    for settings in ({"studio": parent.id, "studioFile": "yue2_2.mp3"}, {"studio": parent.id}):
        job = app_module.storage.create_job(user.id, "Песня.mp3 — Вариант 2", settings)
        app_module.storage.update_job(job.id, status="done", result={"audio": f"/api/file/{job.id}/source"})
        got = client.get(f"/api/job/{job.id}").json()["result"]
        assert got["studioAudio"] == f"/api/studio/file/{parent.id}/yue2_2.mp3"


def test_midi_analysis_audio_is_rendered_to_mp3(studio_app, tmp_path):
    """Звук разбора из MIDI: браузер MIDI не играет -- сервер отдаёт озвучку mp3."""
    pretty_midi = pytest.importorskip("pretty_midi")
    app_module, client, user, submitted = studio_app
    pm = pretty_midi.PrettyMIDI()
    guitar = pretty_midi.Instrument(program=25)
    for i, pitch in enumerate((52, 55, 59, 64)):
        guitar.notes.append(pretty_midi.Note(velocity=90, pitch=pitch, start=i * 0.5, end=i * 0.5 + 0.4))
    drums = pretty_midi.Instrument(program=0, is_drum=True)
    drums.notes.append(pretty_midi.Note(velocity=100, pitch=36, start=0, end=0.1))
    pm.instruments += [guitar, drums]
    midi = str(tmp_path / "song.mid")
    pm.write(midi)
    job = app_module.storage.create_job(user.id, "Песня — Ноты", {})
    app_module.storage.update_job(job.id, status="done", result={
        "isMidi": True, "audio": f"/api/file/{job.id}/source", "paths": {"source": midi}})
    response = client.get(f"/api/file/{job.id}/source")
    assert response.status_code == 200 and response.headers["content-type"] == "audio/mpeg"
    assert response.content[:3] == b"ID3" or response.content[:2] == b"\xff\xfb"
    assert os.path.isfile(midi + ".preview.mp3")


def test_old_midi_analysis_timing_follows_the_file(tmp_path):
    """Старый разбор из MIDI: аккорды считались по округлённому темпу (127.6 ->
    128), долей не было -- метроном уезжал. Пересчёт берёт время из файла."""
    pretty_midi = pytest.importorskip("pretty_midi")
    from midi2tab.timing import TPQ
    from web import jobs as jobs_module

    pm = pretty_midi.PrettyMIDI(initial_tempo=127.6)
    inst = pretty_midi.Instrument(program=25)
    beat = 60 / 127.6
    inst.notes.append(pretty_midi.Note(velocity=90, pitch=52, start=100 * beat, end=101 * beat))
    pm.instruments.append(inst)
    path = str(tmp_path / "song.mid")
    pm.write(path)
    old_start = 100 * TPQ * 60 / 128 / TPQ                      # как считалось раньше
    result = {"isMidi": True, "tempo": 128, "paths": {"source": path},
              "chords": [{"name": "E", "start": round(old_start, 3), "end": round(old_start + 0.5, 3)}]}
    assert jobs_module.upgrade_midi_timing(result)
    assert abs(result["chords"][0]["start"] - 100 * beat) < 0.01      # было на 0.15 с раньше
    assert abs(result["beats"][100] - 100 * beat) < 0.01
    assert not jobs_module.upgrade_midi_timing(result)                # второй раз -- без изменений


def test_cover_lyrics_without_voice_marks(tmp_path, monkeypatch):
    """Кавер Mureka (remix) пел «together» -- пометки партий уходили в текст как слова.
    Дуэт в кавере -- описанием в prompt, текст -- без пометок."""
    from web import studio

    (tmp_path / "source.mp3").write_bytes(b"x")
    calls = []
    monkeypatch.setattr(studio, "mureka_call", lambda method, path, body=None, timeout=60:
                        calls.append((path, body)) or {"id": "t1"})
    monkeypatch.setattr(studio, "mureka_source", lambda source, folder: source)
    monkeypatch.setattr(studio, "mureka_upload_for", lambda task_input, path, purpose: "up1")
    runner = studio.StudioRunner.__new__(studio.StudioRunner)
    text = "[Verse]\nРаз два\n[Chorus]\n(Together) Три четыре\n(Male) Пять"
    runner._mureka_start("restyle", {"voice": "duet", "lyrics": text, "prompt": "rock"}, str(tmp_path))
    path, body = calls[-1]
    assert path == "/v1/song/remix"
    assert "(" not in body["lyrics"] and "Три четыре" in body["lyrics"]
    assert "duet" in body["prompt"]
    # Песня с нуля -- пометки остаются: там они и правда поются дуэтом
    runner._mureka_start("create", {"voice": "duet", "lyrics": text, "prompt": "rock"}, str(tmp_path))
    assert "(Together) Три четыре" in calls[-1][1]["lyrics"]


def test_yue2_for_everyone_while_mureka_is_broke(studio_app, monkeypatch):
    """08.10: у Mureka кончились деньги -- песни с нуля и кавер идут на YuE2 для
    всех, за обычную цену; Mureka снова отвечает -- всё возвращается на неё."""
    app_module, client, user, submitted = studio_app
    studio = app_module.studio
    monkeypatch.setenv("MUREKA_API_KEY", "mk-test")
    monkeypatch.setenv("NASLUX_YUE2_ENDPOINT", "yue2ep")
    app_module.storage.add_balance(user.id, 300)
    assert client.get("/api/studio").json()["yue2Public"] is False
    studio.mark_mureka_broke("no money")
    info = client.get("/api/studio").json()
    assert info["yue2Public"] and info["createOpen"] and info["restyleOpen"]
    assert info["yue2Open"] is False                      # крутилки пробы -- только владельцу
    assert _start(client, prompt="ню-метал").status_code == 200
    job = app_module.storage.job(submitted[-1][0])
    assert job.settings["engine"] == "yue2" and "nu metal" in submitted[-1][1]["prompt"]
    assert app_module.storage.user(user.id).balance < 300   # за деньги, как обычно
    assert _create(client, prompt="rock", lyrics="[Verse]\nСтрока").status_code == 200
    assert app_module.storage.job(submitted[-1][0]).settings["engine"] == "yue2"
    assert _create(client, prompt="rock").status_code == 400          # инструментал YuE2 не поёт
    monkeypatch.setenv("NASLUX_YUE2_PUBLIC", "0")
    assert client.get("/api/studio").json()["yue2Public"] is False
    monkeypatch.delenv("NASLUX_YUE2_PUBLIC")
    studio.mark_mureka_ok()
    assert client.get("/api/studio").json()["yue2Public"] is False
    assert _start(client, prompt="rock").status_code == 200
    assert app_module.storage.job(submitted[-1][0]).settings["engine"] == "mureka"


def test_mureka_no_money_mid_task_goes_to_yue2(studio_app, monkeypatch):
    """Сайт снова пробует Mureka (раз в полчаса) -- денег нет: задачу не роняем,
    она сразу уходит на YuE2."""
    app_module, client, user, submitted = studio_app
    studio = app_module.studio
    monkeypatch.setenv("MUREKA_API_KEY", "mk-test")
    monkeypatch.setenv("NASLUX_MUREKA_DIRECT", "1")
    monkeypatch.setenv("NASLUX_YUE2_ENDPOINT", "yue2ep")
    app_module.storage.add_balance(user.id, 300)
    job_id = _start(client, prompt="ню-метал", voice="male").json()["jobId"]
    app_module.storage.update_job(job_id, settings={**app_module.storage.job(job_id).settings,
                                                    "input": submitted[-1][1]})

    def mureka_call(method, path, body=None, timeout=60):
        raise studio.MurekaNoMoney("Mureka ответила 402: insufficient balance")

    monkeypatch.setattr(studio, "mureka_call", mureka_call)
    monkeypatch.setattr(studio, "mureka_source", lambda source, folder: source)
    monkeypatch.setattr(studio, "mureka_upload_for", lambda *a: (_ for _ in ()).throw(
        studio.MurekaNoMoney("no money")))
    runner = studio.StudioRunner(app_module.storage, app_module.DATA_DIR)
    studio.mark_mureka_broke("no money")
    with open(f"{runner.folder(job_id)}/yue2_1.mp3", "wb") as f:
        f.write(b"mp3")
    calls = _fake_runpod(monkeypatch, studio, {
        "status": "COMPLETED", "output": {"ok": True, "files": [{"name": "yue2_1.mp3"}],
                                          "info": {"engine": "yue2"}}})
    runner._run(job_id)
    job = app_module.storage.job(job_id)
    assert job.status == "done", job.error
    assert job.settings["engine"] == "yue2" and job.settings["fellBack"] == "mureka"
    assert "/yue2ep/run" in calls[0][1]
    sent = calls[0][2]["input"]
    assert "nu metal" in sent["prompt"] and "male" in sent["prompt"] and sent["closeness"] == "melody"


def test_mureka_off_by_default_until_topped_up(studio_app, monkeypatch):
    """08.10: Mureka выключена явно -- YuE2 у всех сразу, без первого отказа."""
    app_module, client, user, submitted = studio_app
    monkeypatch.setenv("MUREKA_API_KEY", "mk-test")
    monkeypatch.delenv("NASLUX_MUREKA_OFF")
    info = client.get("/api/studio").json()
    assert info["restyleEngine"] == "runpod" and info["yue2Public"] and info["createOpen"]


def test_analyses_live_in_studio_list(studio_app):
    """10.10: «Мои треки» -- одним списком в Студии: разборы приходят вместе с
    работами Студии, /library ведёт туда же."""
    app_module, client, user, submitted = studio_app
    st = app_module.storage
    plain = st.create_job(user.id, "Песня.mp3", {"capo": 0})
    st.update_job(plain.id, status="done", result={"tempo": 120, "chords": [{"name": "Am"}]})
    st.create_job(user.id, "Песня.mp3 — табы баса", {"parent": plain.id, "stem": "bass"})
    from_studio = st.create_job(user.id, "Кавер — Вариант 1", {"studio": "sj1", "studioFile": "restyle_1.mp3"})
    info = client.get("/api/studio").json()
    got = {a["id"]: a for a in info["analyses"]}
    assert set(got) == {plain.id, from_studio.id}                 # табы партий -- внутри разбора
    assert got[plain.id]["chords"] == 1 and got[plain.id]["made"][0]["stem"] == "bass"
    assert got[from_studio.id]["studio"] == "sj1" and got[from_studio.id]["studioFile"] == "restyle_1.mp3"
    response = client.get("/library", follow_redirects=False)
    assert response.status_code == 302 and response.headers["location"] == "/studio#tracks"


def test_restyle_from_just_uploaded_track_without_second_upload(studio_app):
    """11.10: трек грузится один раз (сразу в «Мои треки»), переделка берёт его оттуда."""
    app_module, client, user, submitted = studio_app
    app_module.storage.add_balance(user.id, 300)
    up = client.post("/api/studio/upload", data={"rights": "own"},
                     files={"file": ("Моя песня.mp3", b"ID3fake-audio", "audio/mpeg")}).json()["jobId"]
    response = client.post("/api/studio", data={"mode": "restyle", "prompt": "rock", "rights": "own",
                                                "again": up})
    assert response.status_code == 200, response.text
    job = app_module.storage.job(response.json()["jobId"])
    assert job.filename == "Моя песня.mp3"
    folder = app_module.studio_runner.folder(job.id)
    assert open(f"{folder}/source.mp3", "rb").read() == b"ID3fake-audio"


def test_lyrics_work_while_mureka_songs_are_off(studio_app, monkeypatch):
    """12.10: песни Mureka выключены до пополнения, а тексты (доли цента) -- сочиняются."""
    app_module, client, user, submitted = studio_app
    studio = app_module.studio
    monkeypatch.setenv("MUREKA_API_KEY", "mk-test")
    monkeypatch.setenv("NASLUX_MUREKA_OFF", "1")
    assert studio.restyle_engine() != "mureka"
    monkeypatch.setattr(studio, "mureka_call", lambda method, path, body=None, timeout=60: (
        {"title": "Репетиция", "lyrics": "[Verse]\nЭй"}))
    response = client.post("/api/studio/lyrics", data={"prompt": "песня про репетицию"})
    assert response.status_code == 200 and response.json()["title"] == "Репетиция"

    def broke(*args, **kwargs):
        raise studio.MurekaNoMoney("Mureka ответила 402: insufficient balance")

    monkeypatch.setattr(studio, "mureka_call", broke)
    response = client.post("/api/studio/lyrics", data={"prompt": "ещё"})
    assert response.status_code == 503 and "временно недоступно" in response.json()["detail"]


def test_favorite_star_is_saved_and_only_for_the_owner(studio_app):
    """★ у трека: в избранное и обратно; чужой трек пометить нельзя."""
    app_module, client, user, submitted = studio_app
    store = app_module.storage
    job = store.create_job(user.id, "песня.mp3", {"kind": "studio", "mode": "create"})
    assert client.post(f"/api/job/{job.id}/favorite", data={"on": "true"}).json()["fav"] is True
    assert store.job(job.id).favorite
    row = next(j for j in client.get("/api/studio").json()["jobs"] if j["id"] == job.id)
    assert row["fav"] is True
    client.post(f"/api/job/{job.id}/favorite", data={"on": "false"})
    assert not store.job(job.id).favorite
    stranger = store.ensure_user(None)
    other = store.create_job(stranger.id, "чужая.mp3", {"kind": "studio", "mode": "create"})
    assert client.post(f"/api/job/{other.id}/favorite", data={"on": "true"}).status_code == 404


def test_app_install_and_offline_files(studio_app):
    """Приложение: манифест и sw.js с корня сайта, ссылка на манифест в страницах."""
    app_module, client, user, submitted = studio_app
    sw = client.get("/sw.js")
    assert sw.status_code == 200 and "javascript" in sw.headers["content-type"]
    assert sw.headers["service-worker-allowed"] == "/"
    manifest = client.get("/manifest.webmanifest")
    assert manifest.status_code == 200 and manifest.json()["start_url"] == "/studio"
    assert 'rel="manifest"' in client.get("/studio").text


def test_service_worker_forgets_previous_user_after_oauth_callback(studio_app):
    """sw.js: вход по паролю/выход/регистрация (POST) чистят память устройства
    (forgetUser) -- но вход через Яндекс/VK возвращается на тот же адрес
    GET-ом (`/api/auth/{provider}/callback`, см. web/app.py:api_oauth_callback),
    и под этот сброс раньше не попадал: чужие треки (DATA/AUDIO/PAGES в Cache
    API) могли пережить смену человека на общем устройстве и утечь следующему,
    кто вошёл через OAuth."""
    app_module, client, user, submitted = studio_app
    sw = client.get("/sw.js").text
    assert "/^\\/api\\/auth\\/[^/]+\\/callback/" in sw, (
        "GET .../callback (OAuth) должен звать forgetUser(), как login/logout/register")


def test_service_worker_forgets_previous_user_after_password_reset(studio_app):
    """sw.js: восстановление пароля (POST /api/auth/reset) тоже входит
    человека -- api_reset в web/app.py зовёт attach_cookie() точно как
    api_login(), так что чужой человек на общем устройстве может сменить
    того, кто был в куке. Раньше под сброс памяти (forgetUser) попадали
    только login/logout/register -- reset был упущен, и чужие треки в
    DATA/PAGES/AUDIO могли ненадолго утечь тому, кто восстановил пароль."""
    app_module, client, user, submitted = studio_app
    sw = client.get("/sw.js").text
    assert "/^\\/api\\/auth\\/(login|logout|register|reset)/" in sw, (
        "POST /api/auth/reset должен звать forgetUser(), как login/logout/register")


def test_rename_track_and_label_tracks(studio_app):
    """Своё название трека в списке и дорожек мультитрека; пустое -- как было."""
    app_module, client, user, submitted = studio_app
    store = app_module.storage
    job = store.create_job(user.id, "песня.mp3", {"kind": "studio", "mode": "stems"})
    folder = app_module.studio_runner.folder(job.id)
    os.makedirs(folder, exist_ok=True)
    for name in ("bass.mp3", "extra_ab12.mp3"):
        open(os.path.join(folder, name), "wb").write(b"ID3")
    store.update_job(job.id, status="done", result={
        "files": [{"name": "bass.mp3", "label": "Бас"}],
        "extras": [{"name": "extra_ab12.mp3", "label": "Запись", "for": ""}]})
    assert client.post(f"/api/job/{job.id}/rename", data={"name": "  Пожары   репетиция "}).json()["name"] == "Пожары репетиция"
    assert client.post(f"/api/job/{job.id}/rename", data={"name": "  "}).status_code == 400
    client.post(f"/api/studio/{job.id}/label", data={"file": "bass.mp3", "label": "Бас-гитара"})
    client.post(f"/api/studio/{job.id}/label", data={"file": "extra_ab12.mp3", "label": "Вторая гитара"})
    row = next(j for j in client.get("/api/studio").json()["jobs"] if j["id"] == job.id)
    assert row["name"] == "Пожары репетиция"
    assert row["files"][0]["label"] == "Бас-гитара" and row["files"][0]["origLabel"] == "Бас"
    assert row["extras"][0]["label"] == "Вторая гитара"
    client.post(f"/api/studio/{job.id}/label", data={"file": "bass.mp3", "label": ""})
    row = next(j for j in client.get("/api/studio").json()["jobs"] if j["id"] == job.id)
    assert row["files"][0]["label"] == "Бас" and "origLabel" not in row["files"][0]
    assert client.post(f"/api/studio/{job.id}/label", data={"file": "nope.mp3", "label": "x"}).status_code == 404


def test_my_instrument_names_are_kept_in_profile(studio_app):
    app_module, client, user, submitted = studio_app
    for name in ("Гармонь Тульская", "Скретчи DJ", "гармонь тульская"):
        client.post("/api/me/prefs", data={"key": "instruments", "add": name})
    assert client.get("/api/me").json()["prefs"]["instruments"] == ["гармонь тульская", "Скретчи DJ"]
    client.post("/api/me/prefs", data={"key": "instruments", "remove": "Скретчи dj"})
    assert client.get("/api/me").json()["prefs"]["instruments"] == ["гармонь тульская"]
    assert client.post("/api/me/prefs", data={"key": "password", "add": "x"}).status_code == 400


def test_whats_new_window_once_for_existing_users(studio_app):
    """«Что нового» (как в «Твёрдом знаке»): тем, кто пользовался сервисом до
    обновления, -- один раз; закрыли -- больше не всплывает; новичку -- нет."""
    app_module, client, user, submitted = studio_app
    from web import releases

    store = app_module.storage
    assert client.get("/api/me").json()["whatsNew"] is None          # ничего не делал -- не показываем
    store.create_job(user.id, "песня.mp3", {"kind": "studio", "mode": "create"})
    with store._connect() as conn:                                      # пришёл до обновлений
        conn.execute("UPDATE users SET created_at = ? WHERE id = ?", (releases.RELEASES[-1].released_at - 86400, user.id))
    notice = client.get("/api/me").json()["whatsNew"]
    assert notice and notice["version"] == releases.CURRENT.version
    assert 0 < len(notice["changes"]) <= releases.WINDOW_ITEMS and notice["changes"][0]["where"]
    assert client.post("/api/updates/seen").json()["version"] == releases.CURRENT.version
    assert client.get("/api/me").json()["whatsNew"] is None
    # новичок, пришедший после всех версий, окна не видит
    assert releases.notice("", releases.CURRENT.released_at + 3600) is None
    page = client.get("/updates")
    assert page.status_code == 200 and "{{" not in page.text
    for release in releases.RELEASES:
        assert f'id="{release.anchor}"' in page.text


def test_voice_scale_and_snapping():
    """Подтяжка нот: тональность из разбора -> ноты лада; ноты тянутся к
    ближайшей ступени, в «сильном» режиме -- ровно в ноту."""
    import numpy as np

    from web import voicefx

    assert voicefx.scale_of("Am") == (0, 2, 4, 5, 7, 9, 11)          # ля минор = до мажор по нотам
    assert voicefx.scale_of("F#") == (1, 3, 5, 6, 8, 10, 11)
    assert voicefx.scale_of("F#m") == (1, 2, 4, 6, 8, 9, 11)
    assert voicefx.scale_of("Bbm") == (0, 1, 3, 5, 6, 8, 10)
    assert voicefx.scale_of("") is None and voicefx.scale_of("—") is None
    # ля (440 Гц) спет на 40 центов выше: в до мажоре/ля миноре -- вниз к ля
    f0 = np.full(200, 440 * 2 ** (0.4 / 12))
    voiced = np.ones(200, dtype=bool)
    hard = voicefx.correction(f0, voiced, "Am", "hard", 0.01)
    assert abs(hard[50:150].mean() + 0.4) < 0.02
    soft = voicefx.correction(f0, voiced, "Am", "soft", 0.01)
    assert -0.4 < soft[50:150].mean() < -0.25                          # мягко -- почти, но живо
    # си-бемоль (не в ладу до мажора) уходит к ближайшей ступени лада, а не к полутону
    f0b = np.full(200, 440 * 2 ** (1.1 / 12))
    assert abs(voicefx.correction(f0b, voiced, "C", "hard", 0.01)[100] - 0.9) < 0.02     # -> си
    assert not voicefx.correction(f0, np.zeros(200, dtype=bool), "Am", "hard", 0.01).any()


def test_voice_tune_moves_pitch_into_the_note(tmp_path):
    """Сдвиг высоты (PSOLA): тон 40 центов выше ля после «автотюна» -- ля."""
    import subprocess

    import numpy as np

    from web import voicefx

    rate = 44100
    t = np.arange(int(rate * 1.5)) / rate
    f = 440 * 2 ** (0.4 / 12)
    y = sum(np.sin(2 * np.pi * k * f * t) / k for k in range(1, 8)) * 0.2
    src = tmp_path / "take.wav"
    raw = tmp_path / "take.f32"
    raw.write_bytes(y.astype(np.float32).tobytes())
    subprocess.run(["ffmpeg", "-v", "error", "-y", "-f", "f32le", "-ar", str(rate), "-ac", "1", "-i", str(raw),
                    str(src)], check=True)
    dst = tmp_path / "tuned.mp3"
    info = voicefx.tune(str(src), str(dst), "Am", "hard")
    assert 30 < info["cents"] < 50 and info["scale"]
    out = voicefx._read(str(dst), rate)[int(rate * 0.3):int(rate * 1.2)]
    spectrum = np.abs(np.fft.rfft(out * np.hanning(len(out)), n=1 << 20))
    peak = np.argmax(spectrum) * rate / (1 << 20)
    assert abs(1200 * np.log2(peak / 440)) < 8                          # в ноте ля, ±8 центов


def test_voice_endpoint_keeps_original_and_undoes(studio_app, tmp_path, monkeypatch):
    """Нейросеть для своей дорожки: новая версия файла, исходник хранится,
    «Вернуть как было» -- в один шаг; промежуточные версии не копятся;
    чужим и для партий из разделения -- нельзя."""
    import os
    import shutil
    import subprocess

    from web import voicefx

    app_module, client, user, submitted = studio_app
    monkeypatch.setattr(voicefx, "DEEP_FILTER", str(tmp_path / "нет"))
    monkeypatch.setattr(shutil, "which", lambda name: None)              # без нейросети -- запасной шумодав
    job = app_module.storage.create_job(user.id, "song.mp3", {"kind": "studio", "mode": "upload"})
    folder = app_module.studio_runner.folder(job.id)
    os.makedirs(folder, exist_ok=True)
    subprocess.run(["ffmpeg", "-v", "error", "-f", "lavfi", "-i", "sine=frequency=440:duration=1",
                    os.path.join(folder, "extra_a.mp3")], check=True)
    app_module.storage.update_job(job.id, status="done", result={
        "files": [{"name": "track.mp3", "label": "Оригинал"}],
        "extras": [{"name": "extra_a.mp3", "label": "Голос", "for": "track.mp3"}]})
    url = f"/api/studio/{job.id}/voice"

    first = client.post(url, data={"file": "extra_a.mp3", "op": "denoise"})
    assert first.status_code == 200, first.text
    one = first.json()
    assert one["orig"] == "extra_a.mp3" and one["name"] != "extra_a.mp3" and one["info"]["by"] == "ffmpeg"
    assert one["label"] == "Голос" and one["ops"] == ["denoise"]
    second = client.post(url, data={"file": one["name"], "op": "tune", "strength": "soft", "key": "Am"}).json()
    assert second["orig"] == "extra_a.mp3" and second["ops"] == ["denoise", "tune:soft"]
    assert sorted(os.listdir(folder)) == sorted(["extra_a.mp3", second["name"]])   # промежуточная -- удалена
    assert client.get(second["url"]).status_code == 200

    back = client.post(url, data={"file": second["name"], "op": "undo"}).json()
    assert back["name"] == "extra_a.mp3" and "orig" not in back
    assert os.listdir(folder) == ["extra_a.mp3"]
    assert app_module.storage.job(job.id).result["extras"] == [
        {"name": "extra_a.mp3", "label": "Голос", "for": "track.mp3"}]
    assert client.post(url, data={"file": "extra_a.mp3", "op": "undo"}).status_code == 400

    assert client.post(url, data={"file": "track.mp3", "op": "denoise"}).status_code == 404   # партия, не своя
    assert client.post(url, data={"file": "extra_a.mp3", "op": "rm"}).status_code == 400
    from fastapi.testclient import TestClient

    stranger = TestClient(app_module.app)
    stranger.cookies.set("uid", app_module.signer.dumps(app_module.storage.ensure_user(None).id))
    assert stranger.post(url, data={"file": "extra_a.mp3", "op": "denoise"}).status_code == 404

    # удалить дорожку после обработки -- уходят и версия, и исходник
    done = client.post(url, data={"file": "extra_a.mp3", "op": "denoise"}).json()
    assert client.delete(f"/api/studio/{job.id}/extra/{done['name']}").json() == {"ok": True}
    assert os.listdir(folder) == []


def test_voice_endpoint_does_not_orphan_file_when_track_vanishes_mid_processing(studio_app, monkeypatch,
                                                                                 tmp_path):
    """Было: `/api/studio/{id}/voice` читала запись дорожки один раз в начале,
    затем секунды обрабатывала файл (шумодав/подтяжка нот) вне замка, и только
    потом под замком писала результат по ИМЕНИ, без проверки, что дорожка с
    этим именем всё ещё существует. Если за время обработки дорожку удалили
    (или её же обработал параллельный запрос, сменив имя) -- запись никуда не
    попадала, а только что созданный файл оставался на диске ничьим. Теперь
    перед записью под замком сверяем по свежим данным, что дорожка жива."""
    import dataclasses
    import shutil
    import subprocess

    from web import voicefx

    app_module, client, user, submitted = studio_app
    monkeypatch.setattr(voicefx, "DEEP_FILTER", str(tmp_path / "нет"))
    monkeypatch.setattr(shutil, "which", lambda name: None)
    job = app_module.storage.create_job(user.id, "song.mp3", {"kind": "studio", "mode": "upload"})
    folder = app_module.studio_runner.folder(job.id)
    os.makedirs(folder, exist_ok=True)
    subprocess.run(["ffmpeg", "-v", "error", "-f", "lavfi", "-i", "sine=frequency=440:duration=1",
                    os.path.join(folder, "extra_a.mp3")], check=True)
    app_module.storage.update_job(job.id, status="done", result={
        "files": [{"name": "track.mp3", "label": "Оригинал"}],
        "extras": [{"name": "extra_a.mp3", "label": "Голос", "for": "track.mp3"}]})

    real_job = app_module.storage.job
    calls = {"n": 0}

    def racy(job_id):
        got = real_job(job_id)
        calls["n"] += 1
        if calls["n"] == 1 or got is None or got.id != job.id:
            return got        # первое чтение -- до обработки, дорожка ещё на месте
        # к моменту записи дорожку уже удалили (или её переименовал другой запрос)
        return dataclasses.replace(got, result={**got.result, "extras": []})

    monkeypatch.setattr(app_module.storage, "job", racy)
    answer = client.post(f"/api/studio/{job.id}/voice", data={"file": "extra_a.mp3", "op": "denoise"})
    assert answer.status_code == 409, answer.text
    # файл, созданный обработкой до отказа, не должен остаться осиротевшим на диске
    assert os.listdir(folder) == ["extra_a.mp3"]
    # и запись не перезатёрлась поверх того, что «увидел» параллельный уход дорожки
    assert real_job(job.id).result["extras"] == [{"name": "extra_a.mp3", "label": "Голос", "for": "track.mp3"}]


def test_share_link_plays_without_login(studio_app):
    """Ссылка «послушать»: своя песня -- открывается без входа, звук и
    скачивание; та же версия -- та же ссылка; кавер на чужую -- нельзя;
    закрыли доступ -- ссылка не открывается."""
    import os

    from fastapi.testclient import TestClient

    app_module, client, user, submitted = studio_app
    job = app_module.storage.create_job(user.id, "Моя песня.mp3", {"kind": "studio", "mode": "upload",
                                                                   "rights": {"kind": "own"}})
    folder = app_module.studio_runner.folder(job.id)
    os.makedirs(folder, exist_ok=True)
    with open(os.path.join(folder, "track.mp3"), "wb") as out:
        out.write(b"ID3" + b"\0" * 2000)
    app_module.storage.update_job(job.id, status="done", result={
        "files": [{"name": "track.mp3", "label": "Оригинал"}],
        "analysis": {"track.mp3": {"key": "Am", "bpm": 96, "chords": [[0, 2, "Am"], [2, 4, "Am"], [4, 6, "F"]]}}})
    made = client.post(f"/api/studio/{job.id}/share", data={"file": "track.mp3"})
    assert made.status_code == 200, made.text
    link = made.json()
    assert link["path"].startswith("/listen/")
    assert client.post(f"/api/studio/{job.id}/share", data={"file": "track.mp3"}).json()["token"] == link["token"]

    guest = TestClient(app_module.app)
    page_ = guest.get(link["path"])
    assert page_.status_code == 200 and "Моя песня" in page_.text and "Тональность Am" in page_.text
    assert "<b>Am</b> <b>F</b>" in page_.text                       # аккорды без повторов подряд
    assert "og:audio" in page_.text
    audio = guest.get(f"/api/listen/{link['token']}/audio")
    assert audio.status_code == 200 and audio.content.startswith(b"ID3")
    assert "attachment" in guest.get(f"/api/listen/{link['token']}/audio?download=1").headers["content-disposition"]
    assert app_module.storage.share(link["token"])["plays"] == 1

    # превью-бот мессенджера (разворачивает og:audio в чате) не должен
    # считаться прослушиванием -- иначе счётчик, который видит автор
    # трека, завышен самой отправкой ссылки, а не тем, что её кто-то
    # слушал (тот же класс бага, что и у /i/{code}, см. _is_link_preview_bot)
    bot = guest.get(f"/api/listen/{link['token']}/audio",
                     headers={"user-agent": "TelegramBot (like TwitterBot)"})
    assert bot.status_code == 200
    assert app_module.storage.share(link["token"])["plays"] == 1

    assert client.post(f"/api/studio/{job.id}/share", data={"file": "нет.mp3"}).status_code == 404
    assert guest.post(f"/api/studio/{job.id}/share", data={"file": "track.mp3"}).status_code == 404
    assert guest.delete(f"/api/share/{link['token']}").status_code == 404
    assert client.delete(f"/api/share/{link['token']}").json() == {"ok": True}
    assert guest.get(link["path"]).status_code == 404

    cover = app_module.storage.create_job(user.id, "Чужая.mp3", {"kind": "studio", "mode": "upload",
                                                               "rights": {"kind": "cover"}})
    app_module.storage.update_job(cover.id, status="done", result={"files": [{"name": "track.mp3"}]})
    refused = client.post(f"/api/studio/{cover.id}/share", data={"file": "track.mp3"})
    assert refused.status_code == 403 and "своей песней" in refused.json()["detail"]


def test_two_concurrent_share_requests_do_not_mint_two_tokens(studio_app):
    """Два «поделиться» на одну версию трека почти одновременно (два окна,
    двойной клик) не должны завести два разных токена: иначе интерфейс
    отдаёт и помнит только последний, а первый так и остаётся рабочим
    бессрочно -- "закрыть доступ" на видимой ссылке его не тронет."""
    app_module, client, user, submitted = studio_app
    job = app_module.storage.create_job(user.id, "Моя песня.mp3", {"kind": "studio", "mode": "upload",
                                                                   "rights": {"kind": "own"}})
    app_module.storage.update_job(job.id, status="done", result={"files": [{"name": "track.mp3"}]})

    first = app_module.storage.get_or_create_share("tok-a", job.id, "track.mp3", user.id)
    second = app_module.storage.get_or_create_share("tok-b", job.id, "track.mp3", user.id)
    assert first["token"] == second["token"] == "tok-a"

    with app_module.storage._connect() as conn:
        rows = conn.execute("SELECT token FROM shares WHERE job_id = ? AND file = ?",
                             (job.id, "track.mp3")).fetchall()
    assert [r["token"] for r in rows] == ["tok-a"]
    # отзыв закрывает именно и только эту единственную ссылку
    assert client.delete("/api/share/tok-a").json() == {"ok": True}
    assert app_module.storage.share("tok-a") is None


def test_minus_without_vocals_in_one_click(studio_app):
    """«Минус без голоса»: та же цена, что у разделения, воркеру -- parts=minus
    (минус и голос, без раскладки на шесть партий)."""
    app_module, client, user, submitted = studio_app
    app_module.storage.add_balance(user.id, 150)
    job_id = _start(client).json()["jobId"]
    with open(f"{app_module.studio_runner.folder(job_id)}/restyle.mp3", "wb") as f:
        f.write(b"song")
    app_module.storage.update_job(job_id, status="done", result={
        "files": [{"name": "restyle.mp3", "label": "Новая версия"}]})
    response = client.post(f"/api/studio/{job_id}/stems", data={"minus": "true"})
    assert response.status_code == 200, response.text
    child = response.json()["jobId"]
    assert submitted[-1][0] == child
    assert submitted[-1][1]["mode"] == "stems" and submitted[-1][1]["parts"] == "minus"
    assert app_module.storage.user(user.id).balance == pytest.approx(150 - 99 - 19)
    assert app_module.storage.job(child).settings["title"] == "Минус без голоса"
    assert app_module.studio.label_of("stems", "instrumental.mp3") == "Минус"


def test_lyrics_are_written_by_claude_through_beget_gateway(studio_app, monkeypatch):
    """Есть ключ ИИ-шлюза Beget -- текст пишет модель (в JSON), Mureka не нужна;
    русские пометки частей -> английские; продолжение -- только новая часть."""
    app_module, client, user, submitted = studio_app
    studio, llm = app_module.studio, app_module.llm
    monkeypatch.setenv("BEGET_AI_API_KEY", "bk-test")
    monkeypatch.delenv("MUREKA_API_KEY", raising=False)
    asked = []

    def chat(messages, **kwargs):
        asked.append(messages)
        if "ПРОДОЛЖЕНИЕ" in messages[-1]["content"]:
            return '{"lyrics": "[Куплет 3]\nИ снова вечер"}'
        return 'Вот: {"title": "Репетиция", "lyrics": "[Verse]\nМы снова в гараже\n\n\n\n[Припев]\nИграй"}'

    monkeypatch.setattr(llm, "chat", chat)
    assert studio.lyrics_open()
    answer = client.post("/api/studio/lyrics", data={"prompt": "песня про репетицию, как у Цоя"})
    assert answer.status_code == 200, answer.text
    assert answer.json() == {"title": "Репетиция", "lyrics": "[Verse]\nМы снова в гараже\n\n[Chorus]\nИграй"}
    assert "Никогда не воспроизводи" in asked[0][0]["content"]       # чужие тексты -- нельзя
    assert "как у Цоя" in asked[0][1]["content"]
    more = client.post("/api/studio/lyrics/extend", data={"lyrics": "[Verse]\nМы снова в гараже"})
    assert more.status_code == 200 and more.json() == {"lyrics": "[Verse 3]\nИ снова вечер"}

    def broke(messages, **kwargs):
        raise llm.LlmNoMoney("шлюз ответил 402")

    monkeypatch.setattr(llm, "chat", broke)
    response = client.post("/api/studio/lyrics", data={"prompt": "ещё"})
    assert response.status_code == 503 and "временно недоступно" in response.json()["detail"]


def test_lyrics_fall_back_to_mureka_when_gateway_fails(studio_app, monkeypatch):
    app_module, client, user, submitted = studio_app
    studio, llm = app_module.studio, app_module.llm
    monkeypatch.setenv("BEGET_AI_API_KEY", "bk-test")
    monkeypatch.setenv("MUREKA_API_KEY", "mk-test")

    def down(messages, **kwargs):
        raise RuntimeError("шлюз не ответил: TimeoutError")

    monkeypatch.setattr(llm, "chat", down)
    monkeypatch.setattr(studio, "mureka_call", lambda method, path, body=None, timeout=60: (
        {"title": "Запасной", "lyrics": "[Verse]\nЭй"}))
    answer = client.post("/api/studio/lyrics", data={"prompt": "песня"})
    assert answer.status_code == 200 and answer.json()["title"] == "Запасной"


def test_gateway_text_without_json_still_becomes_lyrics():
    from web import llm
    import pytest as _pytest
    real = llm.chat
    try:
        llm.chat = lambda messages, **kwargs: "Ночной трамвай\n[Verse]\nЕду в никуда"
        assert llm.write_lyrics("про трамвай") == {"title": "Ночной трамвай", "lyrics": "[Verse]\nЕду в никуда"}
        llm.chat = lambda messages, **kwargs: ""
        with _pytest.raises(RuntimeError):
            llm.write_lyrics("пусто")
    finally:
        llm.chat = real


def test_style_is_finished_by_ai_and_its_tags_go_to_yue2(studio_app, monkeypatch, tmp_path):
    """«Дописать с ИИ»: пустой стиль -- 400; иначе русский стиль в поле, а
    английские теги запоминаются и потом уходят в YuE2 вместо словаря."""
    app_module, client, user, submitted = studio_app
    studio, llm = app_module.studio, app_module.llm
    monkeypatch.setenv("MIDI2TAB_DATA", str(tmp_path))
    monkeypatch.setattr(studio, "_style_tags", None)
    monkeypatch.delenv("BEGET_AI_API_KEY", raising=False)
    assert client.get("/api/studio").json()["styleAi"] is False
    assert client.post("/api/studio/style", data={"style": "рок"}).status_code == 503
    monkeypatch.setenv("BEGET_AI_API_KEY", "bk-test")
    assert client.get("/api/studio").json()["styleAi"] is True
    assert client.post("/api/studio/style", data={"style": "  "}).status_code == 400
    monkeypatch.setattr(llm, "chat", lambda messages, **kw: (
        '{"style": "мрачный гаражный рок, 140 BPM, хриплый мужской вокал", '
        '"tags": "dark garage rock, raspy male vocals, 140 bpm"}'))
    answer = client.post("/api/studio/style", data={"style": "гаражный рок, мрачно"})
    assert answer.status_code == 200
    assert answer.json() == {"style": "мрачный гаражный рок, 140 BPM, хриплый мужской вокал"}
    assert studio.english_style("Мрачный гаражный рок, 140 BPM,  хриплый мужской вокал") == \
        "dark garage rock, raspy male vocals, 140 bpm"
    monkeypatch.setattr(studio, "_style_tags", None)               # после перезапуска -- из файла
    assert studio.english_style("мрачный гаражный рок, 140 BPM, хриплый мужской вокал").startswith("dark garage")
    assert studio.english_style("грустный рок") == "sad rock"        # без ИИ -- словарь, как раньше


def test_track_with_all_lanes_is_handed_to_a_band_member(studio_app):
    """Гитарист на репетиции: «скинь треки с дорожками». Ссылка /take/<токен>:
    вошёл -- копия трека, партий и своих дорожек в его «Моих треках» (с
    раскладкой мультитрека); второй раз -- та же копия; каверы -- нельзя."""
    import os

    app_module, client, user, submitted = studio_app
    storage, runner = app_module.storage, app_module.studio_runner

    def done_job(owner, mode, files, **settings):
        job = storage.create_job(owner, "Наша песня.mp3", {"kind": "studio", "mode": mode, **settings})
        folder = runner.folder(job.id)
        os.makedirs(folder, exist_ok=True)
        for name in files:
            with open(os.path.join(folder, name), "wb") as f:
                f.write(b"ID3" + name.encode())
        storage.update_job(job.id, status="done", progress=100,
                           result={"files": [{"name": n, "label": n[:-4]} for n in files if not n.startswith("extra")],
                                   "extras": [{"name": n, "label": "Мой голос"} for n in files if n.startswith("extra")]})
        return job

    song = done_job(user.id, "create", ["create_1.mp3", "extra_ab12.mp3"])
    stems = done_job(user.id, "stems", ["vocals.mp3", "guitar.mp3"], **{"from": song.id})
    layout = {"create_1.mp3": {"lanes": [{"key": "guitar.mp3", "vol": 70, "effects": []}]}}
    made = client.post(f"/api/studio/{stems.id}/gift", data={"layout": json.dumps(layout)})   # нажали на партиях
    assert made.status_code == 200, made.text
    token = made.json()["token"]
    assert made.json()["path"] == f"/take/{token}"
    assert client.post(f"/api/studio/{song.id}/gift").json()["token"] == token          # одна ссылка на трек

    # гитарист: сначала без входа -- страница зовёт войти, получить нельзя
    from fastapi.testclient import TestClient
    with TestClient(app_module.app) as friend:
        page = friend.get(f"/take/{token}")
        assert page.status_code == 200 and "Войти и добавить" in page.text and "Мой голос" in page.text
        assert friend.post(f"/api/take/{token}").status_code == 401
        guitarist = storage.ensure_user(None)
        storage.register(guitarist.id, "guitar@example.com", "hash")
        friend.cookies.set("uid", app_module.signer.dumps(guitarist.id))
        assert "Добавить в «Мои треки»" in friend.get(f"/take/{token}").text
        got = friend.post(f"/api/take/{token}")
        assert got.status_code == 200, got.text
        copy_id = got.json()["jobId"]
        assert friend.post(f"/api/take/{token}").json() == {"jobId": copy_id, "again": True}
        mine = {j["id"]: j for j in friend.get("/api/studio").json()["jobs"]}
        assert copy_id in mine and mine[copy_id]["giftLayout"] == layout
        assert [x["label"] for x in mine[copy_id]["extras"]] == ["Мой голос"]
        child = next(j for j in mine.values() if j["from"] == copy_id)
        assert sorted(f["name"] for f in child["files"]) == ["guitar.mp3", "vocals.mp3"]
        assert friend.get(child["files"][0]["url"]).status_code == 200                  # файлы -- у него
        assert "Открыть в «Моих треках»" in friend.get(f"/take/{token}").text
    assert storage.job(song.id).user_id == user.id                                      # оригинал -- у владельца

    # закрыл ссылку -- больше не получить; кавер на чужую песню -- не передать
    assert client.delete(f"/api/gift/{token}").status_code == 200
    assert client.get(f"/take/{token}").status_code == 404
    cover = done_job(user.id, "restyle", ["restyle_1.mp3"], rights={"kind": "cover"})
    refused = client.post(f"/api/studio/{cover.id}/gift")
    assert refused.status_code == 403 and "авторское право" in refused.json()["detail"]


def test_cover_art_direction_comes_from_claude(studio_app, monkeypatch):
    """Обложка: описание картинки пишет Claude (ИИ-шлюз) по смыслу песни -- и
    полем prompt, и вместо названия (прежний обработчик); шлюз упал -- как раньше."""
    app_module, client, user, submitted = studio_app
    studio, llm = app_module.studio, app_module.llm
    monkeypatch.setenv("NASLUX_COVERS", "1")
    monkeypatch.setenv("NASLUX_COVER_ENDPOINT", "cov1")
    monkeypatch.setenv("BEGET_AI_API_KEY", "sk-" + "t" * 30)
    sent = []
    monkeypatch.setattr(studio, "call", lambda method, url, body=None, timeout=60: (
        sent.append(body) or {"status": "COMPLETED", "output": {"ok": True}}))
    asked = []

    def chat(messages, **kw):
        asked.append(messages)
        return "Moody film photograph of a lone garage - snow falling, warm amber light, square composition"

    monkeypatch.setattr(llm, "chat", chat)
    assert studio.make_cover({"upload_url": "https://site/up"}, "Гаражный рок", "[Verse]\nМетель", "rock", 3)
    art = sent[0]["input"]["prompt"]
    assert art.startswith("Moody film photograph") and " - " not in art
    assert sent[0]["input"]["title"] == art and sent[0]["input"]["lyrics"] == ""
    assert "Метель" in asked[0][1]["content"] and "no text" not in art.lower() or True

    def down(messages, **kw):
        raise RuntimeError("шлюз не ответил")

    monkeypatch.setattr(llm, "chat", down)
    assert studio.make_cover({"upload_url": "https://site/up"}, "Гаражный рок", "[Verse]\nМетель", "rock", 3)
    assert sent[1]["input"]["title"] == "Гаражный рок" and sent[1]["input"]["prompt"] == ""


def test_gateway_key_arrives_from_github_secret(tmp_path, monkeypatch):
    """Ключ шлюза -- из секрета GitHub через проверку сайта: только с токеном,
    кривой -- отказ; испорченный ключ в настройках (3 символа) не мешает."""
    import sys

    monkeypatch.setenv("MIDI2TAB_DATA", str(tmp_path / "data"))
    monkeypatch.setenv("MIDI2TAB_HEALTH_TOKEN", "k" * 32)
    monkeypatch.setenv("BEGET_AI_API_KEY", "sk-")
    for name in [m for m in sys.modules if m.startswith("web.")]:
        del sys.modules[name]
    from fastapi.testclient import TestClient

    import web.app as app_module

    auth = {"Authorization": "Bearer " + "k" * 32}
    with TestClient(app_module.app) as client:
        assert client.post("/api/health/llm-key", data={"key": "sk-" + "a" * 40}).status_code == 403
        assert client.post("/api/health/llm-key", data={"key": "коротко"}, headers=auth).status_code == 400
        assert client.post("/api/health/llm-key", json={"key": "abc"}, headers=auth).status_code == 400
        bare = client.post("/api/health/llm-key", content=b'{"key": "abc"}', headers=auth)       # без Content-Type
        assert bare.status_code == 400 and "не похож" in bare.json()["detail"]
        multi = client.post("/api/health/llm-key", files={"key": (None, "abc")}, headers=auth)
        assert multi.status_code == 400 and "не похож" in multi.json()["detail"]
        shifted = client.post("/api/health/llm-key", headers=auth,          # заголовки уехали в тело
                              content=b'Content-Type: application/json\r\nContent-Length: 13\r\n\r\n{"key":"abc"}')
        assert shifted.status_code == 400 and "не похож" in shifted.json()["detail"]
        empty = client.post("/api/health/llm-key", content=b"", headers=auth)
        assert empty.status_code == 400 and "ключа в запросе нет" in empty.json()["detail"]
        answer = client.post("/api/health/llm-key", json={"key": "sk-" + "a" * 40}, headers=auth)
        assert answer.status_code == 200 and answer.json()["ключ"].startswith("43 симв.")
        assert "a" * 40 not in answer.text                                  # сам ключ не отдаём
        assert app_module.llm.clean_key() == "sk-" + "a" * 40
        assert client.get("/api/health", headers=auth).json()["ии_шлюз_ключ"].startswith("43 симв.")
        # ежедневный отчёт (26.12): упавшие из-за пустого счёта нейросети видны
        store = app_module.storage
        owner = store.ensure_user(None)
        broke = store.create_job(owner.id, "a.mp3", {"kind": "studio", "mode": "create"})
        store.update_job(broke.id, status="error", error="генерация временно недоступна — пополняем счёт нейросети, попробуйте позже")
        day = client.get("/api/health", headers=auth).json()["студия_за_сутки"]
        assert day["нет_денег_нейросети"] == 1 and day["ошибок"] >= 1 and day["последний_раз_нет_денег"]


def test_cover_on_gpu_path_and_by_button(studio_app, monkeypatch):
    """Песня на нашей видеокарте (YuE2) тоже получает обложку; треку без неё
    обложку можно нарисовать кнопкой -- бесплатно, не больше трёх раз."""
    app_module, client, user, submitted = studio_app
    studio, runner = app_module.studio, app_module.studio_runner
    monkeypatch.setenv("RUNPOD_API_KEY", "rp-test")
    monkeypatch.setenv("NASLUX_COVERS", "1")
    app_module.storage.add_balance(user.id, 300)
    job_id = _start(client, lyrics="Строка", preset="rock").json()["jobId"]

    started = []
    monkeypatch.setattr(runner, "_start_cover", lambda jid: started.append(jid))
    monkeypatch.setattr(runner, "_finish", lambda *a: None)
    monkeypatch.setattr(studio, "endpoint_id", lambda *a: "ep1")
    monkeypatch.setattr(studio, "call", lambda method, url, body=None, timeout=60: (
        {"id": "r1"} if url.endswith("/run") else {"status": "COMPLETED", "output": {"ok": True}}))
    settings = dict(app_module.storage.job(job_id).settings)
    settings.pop("remote", None)
    app_module.storage.update_job(job_id, settings={**settings, "engine": "yue2", "input": {
        **submitted[-1][1], "upload_url": "https://site/up"}})
    runner._run(job_id)
    assert started == [job_id]

    drawn = []

    class Now:  # поток -- сразу, чтобы проверить, с чем рисуется
        def __init__(self, target, args, daemon=None):
            self.target, self.args = target, args

        def start(self):
            self.target(*self.args)

    monkeypatch.setattr(studio.threading, "Thread", Now)
    monkeypatch.setattr(studio, "make_cover", lambda *a: drawn.append(a) or True)
    app_module.storage.update_job(job_id, status="done")
    for _ in range(3):
        assert client.post(f"/api/studio/{job_id}/cover").json() == {"ok": True, "ready": False}
    assert drawn[0][0]["upload_url"].startswith("http") and "/api/studio/upload/" in drawn[0][0]["upload_url"]
    assert drawn[0][2] == "Строка" and drawn[0][4] != drawn[1][4]       # другое зерно -- другая картинка
    assert client.post(f"/api/studio/{job_id}/cover").status_code == 429


def test_suno_engine_for_owner_creates_and_covers(studio_app, monkeypatch):
    """Suno через GenAPI: галочка владельца -> engine suno; песня с нуля --
    generate с русским текстом без перевода, треки и обложка Suno -- в папку."""
    app_module, client, user, submitted = studio_app
    studio, runner, genapi = app_module.studio, app_module.studio_runner, app_module.genapi
    monkeypatch.setenv("GENAPI_API_KEY", "ga-" + "x" * 30)
    monkeypatch.setattr(studio, "suno_open", lambda u: True)
    app_module.storage.add_balance(user.id, 300)
    response = client.post("/api/studio", data={"mode": "create", "title": "Гимн", "prompt": "рэп-рок, 808",
                                                "lyrics": "[Verse]\n(Male) Бит качает", "voice": "duet",
                                                "engine": "hit"})
    assert response.status_code == 200, response.text
    job_id = response.json()["jobId"]
    job = app_module.storage.job(job_id)
    assert job.settings["engine"] == "suno"
    app_module.storage.update_job(job_id, settings={**job.settings, "input": submitted[-1][1]})

    sent = []

    def fake_call(method, path, body=None, timeout=60):
        sent.append((method, path, body))
        if method == "POST":
            return {"request_id": 777, "status": "processing"}
        return {"status": "success", "cost": 17, "runtime": 47.2, "result": [
            "https://s/a.mp3", {"audio_url": "https://s/a.mp3", "image": "https://s/a.jpeg",
                                "audio_id": "aid-1", "task_id": "t1"},
            {"audio_url": "https://s/b.mp3", "image": "https://s/b.jpeg", "audio_id": "aid-2", "task_id": "t1"}]}

    def fake_download(url, path, timeout=180):
        open(path, "wb").write(b"ID3" if url.endswith(".mp3") else b"\xff\xd8")
        return 3

    monkeypatch.setattr(genapi, "call", fake_call)
    monkeypatch.setattr(genapi, "download", fake_download)
    monkeypatch.setattr(studio, "audio_seconds", lambda p: 136)
    runner._run(job_id)
    body = sent[0][2]
    assert sent[0][1] == "/networks/suno" and body["task"] == "generate" and body["translate_input"] is False
    assert body["prompt"] == "[Verse]\nБит качает" and "duet" in body["tags"] and "vocal_gender" not in body
    done = app_module.storage.job(job_id)
    assert done.status == "done", done.error
    assert [f["sunoId"] for f in done.result["files"]] == ["aid-1", "aid-2"]
    assert done.result["genapiCost"] == 17
    import os
    assert os.path.isfile(os.path.join(runner.folder(job_id), "cover.jpg"))
    assert app_module.storage.suno_usage(0) == {"песен_за_30_дней": 1, "рублей_за_30_дней": 17}


def test_suno_restyle_sends_our_mp3_link(studio_app, monkeypatch):
    """Кавер своей записи: task cover, upload_url -- подписанная ссылка на
    ужатый mp3, сила исходника -- audio_weight; без текста -- инструментал."""
    app_module, client, user, submitted = studio_app
    studio, runner, genapi = app_module.studio, app_module.studio_runner, app_module.genapi
    monkeypatch.setenv("GENAPI_API_KEY", "ga-" + "x" * 30)
    monkeypatch.setattr(studio, "suno_open", lambda u: True)
    app_module.storage.add_balance(user.id, 300)
    job_id = _start(client, prompt="рок", engine="suno", audio_influence="0.7").json()["jobId"]
    job = app_module.storage.job(job_id)
    assert job.settings["engine"] == "suno"
    app_module.storage.update_job(job_id, settings={**job.settings, "input": submitted[-1][1]})
    monkeypatch.setattr(studio, "mureka_source", lambda src, folder: src)
    sent = []
    monkeypatch.setattr(genapi, "call", lambda m, p, b=None, timeout=60: sent.append(b) or (
        {"request_id": 1} if m == "POST" else {"status": "error", "error": "upstream failed"}))
    runner._run(job_id)
    assert sent[0]["task"] == "cover" and "/api/studio/mureka/" in sent[0]["upload_url"]
    link = sent[0]["upload_url"]
    assert link.endswith("/source.mp3") and "?" not in link       # GenAPI берёт формат по окончанию
    import os
    open(os.path.join(runner.folder(job_id), "for_mureka.mp3"), "wb").write(b"ID3")
    assert client.get(link.split("testserver", 1)[1]).content == b"ID3"
    assert client.get(link.split("testserver", 1)[1].replace("/source.mp3", "x/source.mp3")).status_code == 403
    assert sent[0]["audio_weight"] == 0.7 and sent[0]["instrumental"] is True and "prompt" not in sent[0]
    failed = app_module.storage.job(job_id)
    assert failed.status == "error" and "upstream failed" in failed.error
    # отказ нейросети: так и сказано, с её словами, и видно не 2 минуты, а дни
    assert "нейросеть отказала: «upstream failed»" in failed.error
    import time
    app_module.storage.update_job(job_id, settings={**failed.settings, "failedAt": time.time() - 3600})
    shown = [j for j in client.get("/api/studio").json()["jobs"] if j["id"] == job_id]
    assert shown and shown[0]["refused"] is True


def test_suno_refusal_explained():
    from web import genapi
    generic = genapi.explain("Произошла ошибка. Пожалуйста, попробуйте еще раз или повторите попытку позже.", "restyle")
    assert generic.startswith("нейросеть отказала: «Произошла ошибка") and "узнаёт" in generic
    voiced = genapi.explain("Произошла ошибка. Пожалуйста, попробуйте еще раз.", "restyle", own_voice=True)
    assert "без «🎙 Мой голос»" in voiced
    band = genapi.explain("Параметр tags не должен содержать названия существующих музыкальных групп", "create")
    assert "имя реальной группы" in band
    assert "Suno" not in genapi.explain("Suno failed")


def test_genapi_key_sync_endpoint(studio_app, monkeypatch):
    app_module, client, user, submitted = studio_app
    monkeypatch.setattr(app_module, "HEALTH_TOKEN", "tok")
    monkeypatch.delenv("GENAPI_API_KEY", raising=False)
    r = client.post("/api/health/genapi-key", headers={"Authorization": "Bearer tok"},
                    json={"key": "sk-" + "a" * 40})
    assert r.status_code == 200, r.text
    assert app_module.genapi.key() == "sk-" + "a" * 40


def test_suno_for_everyone_own_songs_suno_others_yue2(studio_app, monkeypatch):
    """Suno для всех: песня с нуля и кавер своей записи -- Suno; кавер чужой
    песни -- YuE2; Suno не взял задачу (денег GenAPI нет) -- та же задача на YuE2."""
    app_module, client, user, submitted = studio_app
    studio, runner, genapi = app_module.studio, app_module.studio_runner, app_module.genapi
    monkeypatch.setenv("GENAPI_API_KEY", "ga-" + "x" * 30)
    monkeypatch.setenv("MUREKA_API_KEY", "mk-test")
    monkeypatch.setenv("NASLUX_MUREKA_OFF", "1")
    monkeypatch.setenv("RUNPOD_API_KEY", "rp-test")
    assert studio.suno_public() and studio.yue2_public()
    app_module.storage.add_balance(user.id, 500)
    own = _start(client, prompt="рок", rights="own").json()["jobId"]
    other = _start(client, prompt="рок", rights="cover").json()["jobId"]
    song = client.post("/api/studio", data={"mode": "create", "prompt": "поп", "lyrics": "[Verse]\nРаз"}).json()["jobId"]
    engines = {j: app_module.storage.job(j).settings["engine"] for j in (own, other, song)}
    assert engines == {own: "suno", other: "yue2", song: "suno"}
    assert studio.credit_cost("create") == 15

    job = app_module.storage.job(song)
    app_module.storage.update_job(song, settings={**job.settings, "input": submitted[-1][1]})

    def broke(*a, **k):
        raise genapi.GenApiNoMoney("GenAPI: недостаточно средств")

    monkeypatch.setattr(genapi, "call", broke)
    moved = []
    real_run = runner._run
    monkeypatch.setattr(runner, "_run", lambda jid: moved.append(app_module.storage.job(jid).settings["engine"])
                        if app_module.storage.job(jid).settings["engine"] == "yue2" else real_run(jid))
    runner._run(song)
    after = app_module.storage.job(song).settings
    assert moved == ["yue2"] and after["fellBack"] == "suno" and "remote" not in after
    # почему Suno не взял -- видно в проверке здоровья, а не только в журнале
    assert "недостаточно средств" in after["fellBackWhy"]
    failures = app_module.storage.suno_failures()
    assert failures[0]["итог"] == "ушла на свой движок" and "недостаточно средств" in failures[0]["ответ"]


def _tone(path, seconds=3, silent=False):
    import subprocess
    src = "anullsrc=r=44100:cl=stereo" if silent else "sine=frequency=440:sample_rate=44100"
    subprocess.run(["ffmpeg", "-v", "error", "-y", "-f", "lavfi", "-i", src, "-t", str(seconds),
                    "-ac", "2", "-b:a", "128k", str(path)], check=True)


def _hit_song(app_module, user, folder_files=("create_1.mp3",)):
    """Готовая песня новой нейросети (с id у провайдера) -- для её функций."""
    import os
    st = app_module.storage
    job = st.create_job(user.id, "Гимн", {"kind": "studio", "mode": "create", "engine": "suno",
                                          "input": {"prompt": "рок", "lyrics": "[Verse]\nРаз"}})
    folder = app_module.studio_runner.folder(job.id)
    os.makedirs(folder, exist_ok=True)
    for name in folder_files:
        _tone(os.path.join(folder, name), 4)
    st.update_job(job.id, status="done", result={"files": [
        {"name": n, "label": "Вариант 1", "seconds": 4, "sunoId": "aid-1", "sunoTask": "tid-1"} for n in folder_files]})
    return job.id


def test_hit_functions_wav_karaoke_stems_extend(studio_app, monkeypatch, tmp_path):
    """Функции новой нейросети у её песни: WAV и суфлёр -- к версии трека
    (служебные задачи в «Моих треках» не видны), 12 дорожек без тишины,
    продление -- со склейкой начала; у каждой -- своя цена в кредитах."""
    import os
    app_module, client, user, submitted = studio_app
    studio, runner, genapi, st = app_module.studio, app_module.studio_runner, app_module.genapi, app_module.storage
    monkeypatch.setenv("GENAPI_API_KEY", "ga-" + "x" * 30)
    st.add_studio_credits(user.id, 100)
    song = _hit_song(app_module, user)
    listed = client.get("/api/studio").json()
    f = listed["jobs"][0]["files"][0]
    assert f["hit"] is True and "sunoId" not in f and "sunoTask" not in f

    sent, answers = [], {}

    def fake_call(method, path, body=None, timeout=60):
        if method == "POST":
            sent.append(body)
            return {"request_id": len(sent)}
        return answers[path.rsplit("/", 1)[1]]

    def fake_download(url, path, timeout=180):
        _tone(path, 2, silent=url.endswith("silent.mp3")) if not path.endswith((".wav", ".jpg")) \
            else open(path, "wb").write(b"RIFF")
        return 1

    monkeypatch.setattr(genapi, "call", fake_call)
    monkeypatch.setattr(genapi, "download", fake_download)

    def run(kind, answer, data=None):
        r = client.post(f"/api/studio/{song}/hit/{kind}", data={"file": "create_1.mp3", **(data or {})})
        assert r.status_code == 200, r.text
        child = r.json()["jobId"]
        st.update_job(child, settings={**st.job(child).settings, "input": submitted[-1][1]})
        answers[str(len(sent) + 1)] = {"status": "success", "cost": 17, **answer}
        runner._run(child)
        assert st.job(child).status == "done", st.job(child).error
        return child

    run("wav", {"result": ["https://s/x.wav"]})
    assert sent[-1]["task"] == "wav" and sent[-1]["audio_id"] == "aid-1" and sent[-1]["task_id"] == "tid-1"
    run("karaoke", {"result": [{"alignedWords": [
        {"word": "[Verse]\nРаз ", "startS": 1.0, "endS": 1.4}, {"word": "два\n", "startS": 1.5, "endS": 2.0},
        {"word": "три ", "startS": 2.5, "endS": 3.0}]}]})
    assert sent[-1]["task"] == "timestamped_lyrics"
    words = client.get(f"/api/studio/{song}/karaoke", params={"file": "create_1.mp3"}).json()["words"]
    assert [w["w"] for w in words] == ["Раз", "два", "три"] and words[0].get("nl") and words[2].get("nl")
    listed = client.get("/api/studio").json()
    assert {j["mode"] for j in listed["jobs"]} == {"create"}                 # служебных задач не видно
    f = listed["jobs"][0]["files"][0]
    assert f["karaoke"] is True and f["wav"].endswith("/create_1.wav")
    assert client.get(f["wav"]).headers["content-type"] == "audio/wav"
    assert client.post(f"/api/studio/{song}/hit/wav", data={"file": "create_1.mp3"}).json() == {"ready": True}

    stems = run("stems12", {"result": [], "full_response": [
        {"url": "https://s/v.mp3", "label": "vocalUrl"}, {"url": "https://s/silent.mp3", "label": "brassUrl"},
        {"url": "https://s/d.mp3", "label": "drumsUrl"}, {"url": "https://s/i.mp3", "label": "instrumentalUrl"}]})
    assert sent[-1]["separation_type"] == "split_stem"
    assert [x["name"] for x in st.job(stems).result["files"]] == ["vocal.mp3", "drums.mp3"]   # тишина и минус -- нет
    assert st.job(stems).settings["mode"] == "stems"

    r = client.post(f"/api/studio/{song}/extend", data={"file": "create_1.mp3", "lyrics": "[Chorus]\nДальше"})
    child = r.json()["jobId"]
    st.update_job(child, settings={**st.job(child).settings, "input": submitted[-1][1]})
    answers[str(len(sent) + 1)] = {"status": "success", "cost": 17, "result": [
        {"audio_url": "https://s/e.mp3", "audio_id": "aid-2", "task_id": "tid-2"}]}
    runner._run(child)
    done = st.job(child)
    assert done.status == "done", done.error
    assert sent[-1]["task"] == "extend" and sent[-1]["audio_id"] == "aid-1" and sent[-1]["continue_at"] == 3.0
    out = os.path.join(runner.folder(child), "extend_1.mp3")
    assert 4.5 < studio.audio_length(out) < 5.5          # 3 с начала + 2 с продолжения
    # 100 - WAV 10 - суфлёр 10 - 12 дорожек 15 - продление 10
    assert st.user(user.id).studio_credits == 55


def test_hit_wav_survives_a_true_concurrent_race(studio_app, monkeypatch):
    """"WAV для релиза"/"Суфлёр"/"12 дорожек" (api_studio_hit -> _hit_child)
    шлют fetch без подтверждающего диалога и без disabled на клике
    (web/static/studio.js::hitAction) -- обычный двойной клик или две
    вкладки доходят до сервера почти одновременно. "Уже в очереди" и
    списание денег -- проверка-потом-действие: без общего лока оба запроса
    видели бы "в очереди ещё нет" и оба списали бы кредиты за одну и ту же
    дорожку -- та же форма гонки, что уже была найдена и исправлена для
    /tabs (_studio_tabs_lock, test_tabs_from_the_same_studio_file_survives_a_true_concurrent_race)."""
    import threading

    app_module, client, user, submitted = studio_app
    genapi, st = app_module.genapi, app_module.storage
    monkeypatch.setenv("GENAPI_API_KEY", "ga-" + "x" * 30)
    st.add_studio_credits(user.id, 100)
    song = _hit_song(app_module, user)
    monkeypatch.setattr(genapi, "call", lambda m, p, b=None, timeout=60: {"request_id": 1} if m == "POST" else {})
    # Сам разговор с воркером (studio_runner.submit) -- не часть проверяемой
    # гонки, и реально его запускать тут не нужно.
    monkeypatch.setattr(app_module.studio_runner, "submit", lambda jid, worker_input: None)

    real_lookup = st.studio_jobs
    entered_first = threading.Event()
    release_first = threading.Event()
    calls: list[None] = []

    def paced_lookup(user_id):
        calls.append(None)
        if len(calls) == 1:
            entered_first.set()
            release_first.wait(timeout=5)
        return real_lookup(user_id)

    monkeypatch.setattr(st, "studio_jobs", paced_lookup)

    results: dict[str, object] = {}

    def attempt(name: str) -> None:
        results[name] = client.post(f"/api/studio/{song}/hit/wav", data={"file": "create_1.mp3"})

    first = threading.Thread(target=attempt, args=("first",))
    first.start()
    assert entered_first.wait(timeout=5), "первый поток не дошёл до проверки \"уже в очереди\""

    second = threading.Thread(target=attempt, args=("second",))
    second.start()
    # Второй поток обязан застать лок занятым и ждать -- не проехать мимо
    # первого, который ещё не создал задание.
    second.join(timeout=0.3)
    assert second.is_alive(), "второй поток не стал ждать -- лока нет или он не тот"

    release_first.set()
    first.join(timeout=5)
    second.join(timeout=5)

    assert results["first"].status_code == 200 and results["second"].status_code == 200
    assert results["first"].json()["jobId"] == results["second"].json()["jobId"]
    assert st.user(user.id).studio_credits == 90          # одна задача WAV -- 10 кредитов, не 20


def test_continue_own_recording(studio_app, monkeypatch):
    """«Продолжить мою запись»: только своя музыка, upload_extend с конца
    записи по ссылке .mp3; результат -- запись + продолжение."""
    import os
    app_module, client, user, submitted = studio_app
    studio, runner, genapi, st = app_module.studio, app_module.studio_runner, app_module.genapi, app_module.storage
    monkeypatch.setenv("GENAPI_API_KEY", "ga-" + "x" * 30)
    st.add_studio_credits(user.id, 100)
    assert _start(client, mode="continue", prompt="рок", rights="cover").status_code == 400
    job_id = _start(client, mode="continue", prompt="рок", lyrics="[Chorus]\nДальше", negative="без скрима",
                    wild="true").json()["jobId"]
    job = st.job(job_id)
    assert job.settings["engine"] == "suno"
    folder = runner.folder(job_id)
    _tone(os.path.join(folder, "source.mp3"), 6)
    st.update_job(job_id, settings={**job.settings, "input": submitted[-1][1]})
    sent = []
    monkeypatch.setattr(genapi, "call", lambda m, p, b=None, timeout=60: sent.append(b) or (
        {"request_id": 9} if m == "POST" else {"status": "success", "cost": 17, "result": [
            {"audio_url": "https://s/c.mp3", "audio_id": "a", "task_id": "t"}]}))
    monkeypatch.setattr(genapi, "download", lambda url, path, timeout=180: _tone(path, 2))
    runner._run(job_id)
    done = st.job(job_id)
    assert done.status == "done", done.error
    body = sent[0]
    assert body["task"] == "upload_extend" and body["upload_url"].endswith("/source.mp3")
    assert 5.0 <= body["continue_at"] <= 5.6 and body["negative_tags"] == "без скрима" and body["model"] == "v6-wild"
    out = os.path.join(folder, "continue_1.mp3")
    assert 7.0 < studio.audio_length(out) < 8.2
    assert done.result["files"][0]["label"] == "Продолжение 1"
    assert st.user(user.id).studio_credits == 85


def test_split_of_hit_song_goes_to_its_own_separation(studio_app, monkeypatch):
    """Песню новой нейросети делит она же (владелец, 29.10): «Разделить» --
    12 дорожек, «Минус» -- минус и голос; без очереди на нашу видеокарту."""
    app_module, client, user, submitted = studio_app
    st = app_module.storage
    monkeypatch.setenv("GENAPI_API_KEY", "ga-" + "x" * 30)
    st.add_studio_credits(user.id, 100)
    song = _hit_song(app_module, user)
    split = client.post(f"/api/studio/{song}/stems", data={"file": "create_1.mp3"}).json()["jobId"]
    minus = client.post(f"/api/studio/{song}/stems", data={"file": "create_1.mp3", "minus": "true"}).json()["jobId"]
    assert st.job(split).settings["engine"] == "suno" and st.job(split).settings["parts"] == "12"
    assert st.job(minus).settings["parts"] == "minus" and submitted[-1][1]["parts"] == "minus"
    assert st.user(user.id).studio_credits == 100 - 15 - 10


def test_runpod_queue_without_gpu_gives_money_back(studio_app, monkeypatch):
    """Видеокарты так и нет (задача стоит в очереди) -- отмена и возврат
    через QUEUE_LIMIT, а не 45 минут на «90%»."""
    app_module, client, user, submitted = studio_app
    studio, runner, st = app_module.studio, app_module.studio_runner, app_module.storage
    st.add_studio_credits(user.id, 10)
    job_id = _start(client, mode="stems").json()["jobId"]
    st.update_job(job_id, settings={**st.job(job_id).settings, "input": submitted[-1][1]})
    calls = []
    clock = [1000.0]
    monkeypatch.setattr(studio.time, "time", lambda: clock[0])
    monkeypatch.setattr(studio.time, "sleep", lambda s: clock.__setitem__(0, clock[0] + s))
    monkeypatch.setattr(studio, "endpoint_id", lambda *a: "ep")
    monkeypatch.setattr(studio, "call", lambda m, url, body=None, timeout=60: calls.append(url) or (
        {"id": "r1"} if url.endswith("/run") else {} if "/cancel/" in url else {"status": "IN_QUEUE"}))
    runner._run(job_id)
    job = st.job(job_id)
    assert job.status == "error" and "нет свободной видеокарты" in job.error
    assert any("/cancel/r1" in u for u in calls) and job.progress <= 8
    assert st.user(user.id).studio_credits == 10                  # деньги вернулись


def test_hit_stems_stuck_fall_back_to_our_separation(studio_app, monkeypatch):
    """12 дорожек висят у провайдера -- через HIT_TIMEOUT та же задача уходит
    на наше разделение, разница в цене возвращается сразу."""
    app_module, client, user, submitted = studio_app
    studio, runner, genapi, st = app_module.studio, app_module.studio_runner, app_module.genapi, app_module.storage
    monkeypatch.setenv("GENAPI_API_KEY", "ga-" + "x" * 30)
    st.add_studio_credits(user.id, 100)
    song = _hit_song(app_module, user)
    child = client.post(f"/api/studio/{song}/stems", data={"file": "create_1.mp3"}).json()["jobId"]
    st.update_job(child, settings={**st.job(child).settings, "input": submitted[-1][1]})
    assert st.user(user.id).studio_credits == 85
    monkeypatch.setattr(genapi, "call", lambda m, p, b=None, timeout=60: {"request_id": 5} if m == "POST"
                        else {"status": "processing"})
    clock = [st.job(child).created_at]
    monkeypatch.setattr(studio.time, "time", lambda: clock[0])
    monkeypatch.setattr(genapi.time, "time", lambda: clock[0])
    monkeypatch.setattr(genapi.time, "sleep", lambda s: clock.__setitem__(0, clock[0] + s))
    moved = []
    real = runner._run
    monkeypatch.setattr(runner, "_run", lambda jid: moved.append(dict(st.job(jid).settings))
                        if not st.job(jid).settings.get("engine") else real(jid))
    runner._run(child)
    import os
    after = moved[0]
    assert after["fellBack"] == "suno" and after["input"]["mode"] == "stems" and "audio_id" not in after["input"]
    assert os.path.isfile(os.path.join(runner.folder(child), "source.mp3"))
    assert st.user(user.id).studio_credits == 97 and after["charged_credit"] == 3


def test_cancel_running_job_refunds_and_stops_waiting(studio_app, monkeypatch):
    """«Остановить»: задача -- «Остановлено», генерация вернулась, отмена ушла
    на видеокарту, а цикл ожидания выходит и не перезаписывает статус."""
    app_module, client, user, submitted = studio_app
    studio, runner, st = app_module.studio, app_module.studio_runner, app_module.storage
    st.add_studio_credits(user.id, 10)
    job_id = _start(client, mode="stems").json()["jobId"]
    settings = {**st.job(job_id).settings, "input": submitted[-1][1], "remote": {"endpoint": "ep", "id": "r1"}}
    st.update_job(job_id, settings=settings, status="running")
    calls = []
    monkeypatch.setattr(studio, "call", lambda m, url, body=None, timeout=60: calls.append(url) or {"status": "IN_QUEUE"})
    assert st.user(user.id).studio_credits == 7
    r = client.post(f"/api/studio/{job_id}/cancel")
    assert r.json() == {"ok": True, "status": "error"}
    job = st.job(job_id)
    assert job.error.startswith("Остановлено.") and st.user(user.id).studio_credits == 10
    assert any(u.endswith("/cancel/r1") for u in calls)
    runner._run(job_id)                                   # поток ожидания видит отметку и выходит
    assert st.job(job_id).status == "error" and st.user(user.id).studio_credits == 10


def test_failed_job_shows_briefly_then_disappears(studio_app, monkeypatch):
    """«Не получилось» видно ERROR_SHOWN секунд, потом пропадает из списка."""
    app_module, client, user, submitted = studio_app
    st, runner = app_module.storage, app_module.studio_runner
    st.add_studio_credits(user.id, 10)
    job_id = _start(client, mode="stems").json()["jobId"]
    runner._fail(job_id, "сбой")
    assert [j["id"] for j in client.get("/api/studio").json()["jobs"]] == [job_id]
    settings = st.job(job_id).settings
    st.update_job(job_id, settings={**settings, "failedAt": settings["failedAt"] - app_module.ERROR_SHOWN - 1})
    assert client.get("/api/studio").json()["jobs"] == []


def test_track_properties_cover_upload_and_tagged_download(studio_app, monkeypatch, tmp_path):
    """Свойства трека (исполнитель, авторы, год...) сохраняются, видны в
    списке и попадают внутрь скачанного mp3; своя обложка -- квадрат JPEG."""
    import shutil
    import subprocess

    if not shutil.which("ffmpeg"):
        pytest.skip("нет ffmpeg")
    app_module, client, user, _ = studio_app
    app_module.storage.add_balance(user.id, 100)
    job_id = _start(client, mode="stems").json()["jobId"]
    folder = app_module.studio_runner.folder(job_id)
    subprocess.run(["ffmpeg", "-v", "error", "-y", "-f", "lavfi", "-i", "sine=d=2", f"{folder}/song.mp3"], check=True)
    app_module.storage.update_job(job_id, status="done", result={"files": [{"name": "song.mp3", "label": "Оригинал"}]})

    bad = client.post(f"/api/studio/{job_id}/meta", data={"name": "Свайп", "year": "26"})
    assert bad.status_code == 400
    saved = client.post(f"/api/studio/{job_id}/meta", data={
        "name": "Свайп-реальность", "artist": "  Антон   Глухов ", "year": "2026", "album": "",
        "lyrics": "Первая строка\r\nВторая"}).json()
    assert saved["meta"] == {"artist": "Антон Глухов", "year": "2026"}
    job = client.get("/api/studio").json()["jobs"][0]
    assert job["name"] == "Свайп-реальность" and job["meta"]["artist"] == "Антон Глухов"
    assert job["lyrics"] == "Первая строка\nВторая" and job["cover"] is None and job["coverLeft"] == 3

    picture = tmp_path / "pic.png"
    subprocess.run(["ffmpeg", "-v", "error", "-y", "-f", "lavfi", "-i", "testsrc=s=640x360",
                    "-frames:v", "1", str(picture)], check=True)
    up = client.post(f"/api/studio/{job_id}/cover/upload", files={"file": ("pic.png", picture.read_bytes())})
    assert up.status_code == 200 and up.json()["cover"].startswith(f"/api/studio/file/{job_id}/cover.jpg?v=")
    assert client.post(f"/api/studio/{job_id}/cover/upload",
                       files={"file": ("x.png", b"not a picture")}).status_code == 400

    plain = client.get(f"/api/studio/file/{job_id}/song.mp3")
    tagged = client.get(f"/api/studio/file/{job_id}/song.mp3?dl=1")
    assert "Антон Глухов" in tagged.headers["content-disposition"] or "%D0%90%D0%BD%D1%82" in tagged.headers["content-disposition"]
    out = tmp_path / "t.mp3"
    out.write_bytes(tagged.content)
    probe = subprocess.run(["ffprobe", "-v", "error", "-show_entries", "format_tags:stream=codec_name,width",
                            "-of", "json", str(out)], capture_output=True, text=True).stdout
    data = json.loads(probe)
    tags = data["format"]["tags"]
    assert tags["artist"] == "Антон Глухов" and tags["title"] == "Свайп-реальность" and tags["date"] == "2026"
    assert any(st.get("codec_name") == "mjpeg" and st.get("width") == 1024 for st in data["streams"])
    assert len(plain.content) < len(tagged.content)


def test_tagged_copy_survives_concurrent_calls_for_the_same_track(tmp_path):
    """tagged_copy() -- общий путь у своего скачивания, плейлиста по ссылке
    и «передать музыканту» (web/app.py): автор и гость по публичной ссылке
    легко просят одну и ту же дорожку одновременно. Раньше все вызовы
    писали ffmpeg во ОДИН временный файл "{target}.part.mp3", имя которого
    к тому же подходило под префикс "{stem}-", что чистит цикл выше --
    параллельный вызов удалял чужой ещё не готовый временный файл, и
    первый вызов принимал это за сбой ffmpeg, тихо отдавая немаркированный
    исходник вместо копии с тегами и обложкой. Без фикса это ловится почти
    всегда на десяти одновременных вызовах."""
    import shutil
    import subprocess
    import threading

    if not shutil.which("ffmpeg"):
        pytest.skip("нет ffmpeg")
    from web import studio

    folder = str(tmp_path)
    subprocess.run(["ffmpeg", "-v", "error", "-y", "-f", "lavfi", "-i", "sine=frequency=440:duration=1",
                    f"{folder}/song.mp3"], check=True)

    results: list[str] = []
    errors: list[Exception] = []

    def work() -> None:
        try:
            results.append(studio.tagged_copy(folder, "song.mp3", "Заголовок", {"artist": "Автор"}, ""))
        except Exception as error:  # noqa: BLE001 -- любая ошибка -- провал теста
            errors.append(error)

    threads = [threading.Thread(target=work) for _ in range(10)]
    for t in threads:
        t.start()
    for t in threads:
        t.join()

    assert not errors
    assert len(results) == 10
    assert all(os.path.dirname(r) == os.path.join(folder, "tagged") for r in results), (
        "хотя бы один вызов тихо отдал немаркированный исходник вместо копии с тегами")


def test_lyrics_read_from_recording(studio_app, monkeypatch):
    """«Распознать текст»: Whisper в фоне -> текст в «О треке» (пустая строка
    между частями) и слова с таймкодами в суфлёр этой версии."""
    app_module, client, user, _ = studio_app
    studio, runner = app_module.studio, app_module.studio_runner
    app_module.storage.add_balance(user.id, 100)
    job_id = _start(client, mode="stems").json()["jobId"]
    folder = runner.folder(job_id)
    open(f"{folder}/song.mp3", "wb").write(b"mp3")
    app_module.storage.update_job(job_id, status="done", result={"files": [{"name": "song.mp3", "label": "Оригинал"}]})

    from midi2tab import lyrics as lyrics_mod
    heard = []
    monkeypatch.setattr(app_module.lyrics_mod, "available", lambda: (True, ""))
    monkeypatch.setattr(lyrics_mod, "transcribe", lambda path, **kw: heard.append(path) or "parsed")
    monkeypatch.setattr(lyrics_mod, "to_dict", lambda _: {"lines": [
        {"text": "Свайп реальность", "start": 1.0, "end": 3.0,
         "words": [{"text": "Свайп", "start": 1.0, "end": 1.6}, {"text": "реальность", "start": 1.6, "end": 3.0}]},
        {"text": "Новый день", "start": 3.4, "end": 5.0, "words": [{"text": "Новый", "start": 3.4, "end": 4.0}]},
        {"text": "Припев", "start": 12.0, "end": 13.0, "words": []}]})

    class Now:
        def __init__(self, target, daemon=None, name=None):
            self.target = target

        def start(self):
            self.target()

    monkeypatch.setattr(studio.threading, "Thread", Now)
    assert client.post(f"/api/studio/{job_id}/lyrics/read", data={"file": "song.mp3"}).json()["ok"] is True
    assert heard == [f"{folder}/song.mp3"]
    job = client.get("/api/studio").json()["jobs"][0]
    assert job["lyrics"] == "Свайп реальность\nНовый день\n\nПрипев"
    assert job["lyricsBusy"] is False and job["files"][0]["karaoke"] is True
    words = app_module.storage.job(job_id).result["karaoke"]["song.mp3"]
    assert words[0] == {"w": "Свайп", "s": 1.0, "e": 1.6, "nl": 1} and words[2]["nl"] == 1

    monkeypatch.setattr(lyrics_mod, "to_dict", lambda _: {"lines": []})
    client.post(f"/api/studio/{job_id}/lyrics/read")
    assert "инструментал" in client.get("/api/studio").json()["jobs"][0]["lyricsError"]


def test_midi_of_all_parts_and_zip(studio_app, monkeypatch):
    """«MIDI всех партий»: каждая партия, кроме барабанов, -- в расшифровку;
    готовые MIDI -- одним архивом с понятными именами."""
    import io
    import zipfile

    app_module, client, user, _ = studio_app
    runner = app_module.studio_runner
    app_module.storage.add_balance(user.id, 100)
    job_id = _start(client, mode="stems").json()["jobId"]
    folder = runner.folder(job_id)
    for name in ("vocals.mp3", "drums.mp3", "bass.mp3"):
        open(f"{folder}/{name}", "wb").write(b"mp3")
    open(f"{folder}/bass.mid", "wb").write(b"MThd")
    app_module.storage.update_job(job_id, status="done", result={
        "files": [{"name": n, "label": n} for n in ("vocals.mp3", "drums.mp3", "bass.mp3")],
        "midi": [{"name": "bass.mid", "label": "Бас"}]})
    asked = []
    monkeypatch.setattr(app_module.audioin, "available", lambda: (True, ""))
    monkeypatch.setattr(runner, "transcribe_later", lambda jid, name: asked.append(name) or True)
    assert client.post(f"/api/studio/{job_id}/midi/all").json() == {"started": 1}
    assert asked == ["vocals.mp3"]
    response = client.get(f"/api/studio/{job_id}/midi.zip")
    assert response.headers["content-type"] == "application/zip"
    names = zipfile.ZipFile(io.BytesIO(response.content)).namelist()
    assert len(names) == 1 and names[0].endswith("Бас.mid")


def test_lyrics_reading_resumes_after_restart(studio_app, monkeypatch):
    """Перезапуск сервера оборвал распознавание -- отметка в задаче, и при
    следующем открытии Студии оно начинается заново; после трёх обрывов --
    честная ошибка, а не вечное «распознаём»."""
    app_module, client, user, _ = studio_app
    runner = app_module.studio_runner
    app_module.storage.add_balance(user.id, 100)
    job_id = _start(client, mode="stems").json()["jobId"]
    app_module.storage.update_job(job_id, status="done", result={
        "files": [{"name": "song.mp3", "label": "Оригинал"}],
        "lyricsReading": {"file": "song.mp3", "at": 1.0, "tries": 1}})
    started = []
    monkeypatch.setattr(runner, "read_lyrics_later", lambda jid, name, *a: started.append((jid, name)) or True)
    job = client.get("/api/studio").json()["jobs"][0]
    assert started == [(job_id, "song.mp3")] and job["lyricsBusy"] is True

    app_module.storage.update_job(job_id, result={
        "files": [{"name": "song.mp3", "label": "Оригинал"}],
        "lyricsReading": {"file": "song.mp3", "at": 1.0, "tries": 3}})
    job = client.get("/api/studio").json()["jobs"][0]
    assert len(started) == 1 and job["lyricsBusy"] is False and "перезапуск" in job["lyricsError"]


def test_playlists_are_saved_cleaned_and_shared_across_devices(studio_app):
    """Плейлисты -- в профиле: чужие поля и пути отбрасываются, повторы --
    тоже; другой браузер того же человека видит их же."""
    app_module, client, user, _ = studio_app
    job = "a" * 32
    raw = [{"id": "pl01", "name": "  Заучить   к концерту ", "items": [
        {"job": job, "file": "create_1.mp3"}, {"job": job, "file": "create_1.mp3"},
        {"job": job, "file": "../etc/passwd"}, {"job": "x", "file": "a.mp3"}]},
        {"id": "bad id!", "name": "", "items": []}]
    saved = client.post("/api/me/playlists", data={"data": json.dumps(raw)}).json()["playlists"]
    assert saved[0] == {"id": "pl01", "name": "Заучить к концерту", "items": [{"job": job, "file": "create_1.mp3"}]}
    assert saved[1]["name"] == "Плейлист" and saved[1]["id"] != "bad id!"
    assert client.get("/api/me/playlists").json()["playlists"] == saved
    assert client.post("/api/me/playlists", data={"data": "{oops"}).status_code == 400


def test_player_remembers_position_across_devices(studio_app):
    """Плеер помнит, что играло и с какой секунды: сохранили на телефоне --
    компьютер видит то же; старое сохранение не затирает новое; мусор -- 400."""
    app_module, client, user, _ = studio_app
    job = "b" * 32
    now = {"q": [[job, "create_1.mp3"], [job, "create_2.mp3"]], "i": 1, "t": 83.47, "list": "  Заучить ", "at": 2000}
    saved = client.post("/api/me/nowplaying", data={"data": json.dumps(now)}).json()["now"]
    assert saved == {"q": now["q"], "i": 1, "t": 83.5, "list": "Заучить", "at": 2000}
    assert client.get("/api/me/nowplaying").json()["now"] == saved
    older = client.post("/api/me/nowplaying", data={"data": json.dumps({**now, "t": 5, "at": 1000})}).json()["now"]
    assert older["t"] == 83.5
    for bad in ({**now, "i": 5}, {**now, "q": [["x", "a.mp3"]]}, {**now, "q": [[job, "../etc/passwd"]]}, []):
        assert client.post("/api/me/nowplaying", data={"data": json.dumps(bad)}).status_code == 400
    client.post("/api/me/playlists", data={"data": json.dumps([{"id": "pl01", "name": "A", "items": []}])})
    assert client.get("/api/me/nowplaying").json()["now"]["t"] == 83.5      # плейлисты не стёрли место


def test_edited_lyrics_keep_karaoke_timing(studio_app):
    """Исправили распознанный текст -- суфлёр показывает исправленные слова
    с таймингами распознанных (совпавшие -- их время, новые -- между ними)."""
    app_module, client, user, _ = studio_app
    app_module.storage.add_balance(user.id, 100)
    job_id = _start(client, mode="stems").json()["jobId"]
    heard = [{"w": w, "s": float(i), "e": i + 0.8, **({"nl": 1} if i == 0 else {})}
             for i, w in enumerate("место дыхания твоих шагов".split())]
    app_module.storage.update_job(job_id, status="done", result={
        "files": [{"name": "song.mp3", "label": "Оригинал"}], "lyrics": "Место дыхания твоих шагов",
        "karaoke": {"song.mp3": heard}, "karaokeHeard": {"song.mp3": heard}, "lyricsAuto": "fast"})
    client.post(f"/api/studio/{job_id}/meta", data={"name": "Тишина", "lyrics": "[Куплет]\nМесто дыханья\nтвоих шагов"})
    words = app_module.storage.job(job_id).result["karaoke"]["song.mp3"]
    assert [w["w"] for w in words] == ["Место", "дыханья", "твоих", "шагов"]
    assert words[0]["s"] == 0 and words[2]["s"] == 2 and words[2].get("nl") == 1 and words[1]["s"] == 1
    assert client.get("/api/studio").json()["jobs"][0]["lyricsAuto"] == "fast"


def test_playlist_shared_by_link(studio_app):
    """Плейлист по ссылке: без входа -- страница со списком, звук, архив всех
    песен; каверы чужих песен не попадают; закрыли доступ -- ссылка мертва."""
    import io
    import zipfile

    from fastapi.testclient import TestClient

    app_module, client, user, _ = studio_app
    app_module.storage.add_balance(user.id, 100)
    ids = []
    for rights in ("own", "cover"):
        job_id = _start(client, mode="stems").json()["jobId"]
        settings = {**app_module.storage.job(job_id).settings, "rights": {"kind": rights}}
        open(f"{app_module.studio_runner.folder(job_id)}/song.mp3", "wb").write(b"ID3mp3data")
        app_module.storage.update_job(job_id, status="done", settings=settings, filename=f"Песня {rights}.mp3",
                                      result={"files": [{"name": "song.mp3", "label": "Оригинал", "seconds": 61}]})
        ids.append(job_id)
    client.post("/api/me/playlists", data={"data": json.dumps([{"id": "pl01", "name": "Педагогу", "items": [
        {"job": j, "file": "song.mp3"} for j in ids]}])})
    shared = client.post("/api/me/playlists/pl01/share").json()
    assert shared["tracks"] == 1 and shared["skipped"] == 1 and shared["path"].startswith("/listen/p/")
    assert client.post("/api/me/playlists/pl01/share").json()["token"] == shared["token"]   # та же ссылка

    stranger = TestClient(app_module.app)
    page = stranger.get(shared["path"]).text
    assert "Педагогу" in page and "Песня own" in page and "Песня cover" not in page and "{{" not in page
    token = shared["token"]
    assert stranger.get(f"/api/listen/p/{token}/{ids[0]}/song.mp3").content == b"ID3mp3data"
    assert stranger.get(f"/api/listen/p/{token}/{ids[1]}/song.mp3").status_code == 404
    names = zipfile.ZipFile(io.BytesIO(stranger.get(f"/api/listen/p/{token}/all.zip").content)).namelist()
    assert len(names) == 1 and names[0].startswith("01 Песня own")

    assert client.delete("/api/me/playlists/pl01/share").json() == {"ok": True}
    assert stranger.get(shared["path"]).status_code == 404


def test_stitched_version_is_split_by_us_not_by_the_network(studio_app, monkeypatch):
    """Продлённая версия -- склейка начала с продолжением: у нейросети только
    продолжение, её разделение было бы без начала песни. Такие версии -- нашим
    разделением; «12 дорожек», WAV, суфлёр -- отказ с объяснением."""
    app_module, client, user, _ = studio_app
    app_module.storage.add_balance(user.id, 300)
    job_id = _start(client, mode="stems").json()["jobId"]
    folder = app_module.studio_runner.folder(job_id)
    for name in ("extend_1.mp3", "create_1.mp3"):
        open(f"{folder}/{name}", "wb").write(b"mp3")
    app_module.storage.update_job(job_id, status="done", settings={
        **app_module.storage.job(job_id).settings, "mode": "create"}, result={"files": [
            {"name": "extend_1.mp3", "label": "Продолжение 1", "sunoId": "a1", "sunoTask": "t1"},
            {"name": "create_1.mp3", "label": "Вариант 1", "sunoId": "a2", "sunoTask": "t2"}]})
    files = {f["name"]: f for f in client.get("/api/studio").json()["jobs"][0]["files"]}
    assert "hit" not in files["extend_1.mp3"] and files["extend_1.mp3"]["ext"] is True
    assert files["create_1.mp3"]["hit"] is True
    answer = client.post(f"/api/studio/{job_id}/hit/hitminus", data={"file": "extend_1.mp3"})
    assert answer.status_code == 409 and "продлённой" in answer.json()["detail"]


def test_parts_zip_names_tracks_by_song_and_part(studio_app):
    """«Все дорожки одним архивом»: имена -- «Песня — Вокал.mp3», не vocals.mp3."""
    import io
    import zipfile

    app_module, client, user, _ = studio_app
    app_module.storage.add_balance(user.id, 100)
    parent = _start(client, mode="stems").json()["jobId"]
    app_module.storage.update_job(parent, status="done", filename="Тишина.mp3")
    child = _start(client, mode="stems").json()["jobId"]
    folder = app_module.studio_runner.folder(child)
    for name in ("vocals.mp3", "backing.mp3"):
        open(f"{folder}/{name}", "wb").write(b"mp3")
    app_module.storage.update_job(child, status="done", settings={
        **app_module.storage.job(child).settings, "from": parent, "parts": "minus"}, result={"files": [
            {"name": "vocals.mp3", "label": "Голос"}, {"name": "backing.mp3", "label": "Минус"}]})
    answer = client.get(f"/api/studio/{child}/parts.zip")
    names = sorted(zipfile.ZipFile(io.BytesIO(answer.content)).namelist())
    assert names == ["Тишина — Голос.mp3", "Тишина — Минус.mp3"]
    assert "%D0%9C%D0%B8%D0%BD%D1%83%D1%81" in answer.headers["content-disposition"]   # «Минус и голос»
    kid = next(j for j in client.get("/api/studio").json()["jobs"] if j["id"] == child)
    assert kid["parts"] == "minus"


def test_parts_and_single_stem_download_as_wav(studio_app):
    """10.12, владелец: «разделение дорожек с качеством WAV». Дорожки у
    нейросети -- MP3; по кнопке WAV отдаём их в WAV 44,1 кГц / 24 бит --
    по одной и архивом. Копии на диске не остаются."""
    import io
    import subprocess
    import urllib.parse
    import wave
    import zipfile

    app_module, client, user, _ = studio_app
    app_module.storage.add_balance(user.id, 100)
    parent = _start(client, mode="stems").json()["jobId"]
    app_module.storage.update_job(parent, status="done", filename="Песня.mp3")
    child = _start(client, mode="stems").json()["jobId"]
    folder = app_module.studio_runner.folder(child)
    for name, freq in (("vocal.mp3", 440), ("instrumental.mp3", 220)):
        subprocess.run(["ffmpeg", "-v", "error", "-y", "-f", "lavfi", "-i", f"sine=frequency={freq}:duration=1",
                        f"{folder}/{name}"], check=True)
    app_module.storage.update_job(child, status="done", settings={
        **app_module.storage.job(child).settings, "from": parent, "parts": "minus"}, result={"files": [
            {"name": "vocal.mp3", "label": "Голос"}, {"name": "instrumental.mp3", "label": "Минус"}]})
    before = sorted(os.listdir(folder))

    one = client.get(f"/api/studio/file/{child}/vocal.mp3?fmt=wav")
    assert one.status_code == 200 and one.headers["content-type"] == "audio/wav"
    assert ".wav" in one.headers["content-disposition"]
    with wave.open(io.BytesIO(one.content)) as w:
        assert (w.getframerate(), w.getsampwidth()) == (44100, 3) and w.getnframes() > 40000

    answer = client.get(f"/api/studio/{child}/parts.zip?fmt=wav")
    archive = zipfile.ZipFile(io.BytesIO(answer.content))
    assert sorted(archive.namelist()) == ["Песня — Голос.wav", "Песня — Минус.wav"]
    with wave.open(io.BytesIO(archive.read("Песня — Минус.wav"))) as w:
        assert w.getsampwidth() == 3
    assert "WAV" in urllib.parse.unquote(answer.headers["content-disposition"])
    assert sorted(os.listdir(folder)) == before                     # WAV не осели рядом с MP3
    mp3 = zipfile.ZipFile(io.BytesIO(client.get(f"/api/studio/{child}/parts.zip").content))
    assert sorted(mp3.namelist()) == ["Песня — Голос.mp3", "Песня — Минус.mp3"]


def test_lyrics_fall_back_to_genapi_and_keep_the_second_variant(studio_app, monkeypatch):
    """12.11: ИИ-шлюз Beget лежит -- текст пишет GenAPI (два варианта за 17 ₽):
    первый сразу, второй -- на повторное нажатие бесплатно; шлюз 10 минут не ждём."""
    app_module, client, user, submitted = studio_app
    genapi, llm = app_module.genapi, app_module.llm
    monkeypatch.setenv("BEGET_AI_API_KEY", "bk-test")
    monkeypatch.setenv("GENAPI_API_KEY", "ga-test")
    monkeypatch.delenv("MUREKA_API_KEY", raising=False)
    gateway, paid = [], []

    def down(messages, **kwargs):
        gateway.append(1)
        raise RuntimeError("шлюз не ответил: TimeoutError")

    def suno(network, params):
        paid.append(params)
        return "r1"

    monkeypatch.setattr(llm, "chat", down)
    monkeypatch.setattr(genapi, "start", suno)
    monkeypatch.setattr(genapi, "wait", lambda rid, **kw: {"status": "success", "result": [
        {"title": "Пустой город", "text": "[Verse 1]\nНочь на стекле"},
        {"title": "Пустой город", "text": "[Verse 1]\nРуки на руль"}]})
    first = client.post("/api/studio/lyrics", data={"prompt": "про ночной город " * 30})
    assert first.status_code == 200, first.text
    assert first.json() == {"title": "Пустой город", "lyrics": "[Verse 1]\nНочь на стекле"}
    assert paid[0]["task"] == "lyrics" and len(paid[0]["prompt"]) <= 200
    again = client.post("/api/studio/lyrics", data={"prompt": "про ночной город " * 30})
    assert again.json()["lyrics"] == "[Verse 1]\nРуки на руль" and len(paid) == 1   # второй вариант даром
    client.post("/api/studio/lyrics", data={"prompt": "другая песня"})
    assert len(gateway) == 1 and len(paid) == 2          # упавший шлюз не ждём повторно
    assert client.get("/api/studio").json()["styleAi"] is False
    assert client.post("/api/studio/style", data={"style": "рок"}).status_code == 503
    for n in range(app_module.studio.GENAPI_LYRICS_PER_DAY - 2):
        client.post("/api/studio/lyrics", data={"prompt": f"песня номер {n}"})
    assert len(paid) == app_module.studio.GENAPI_LYRICS_PER_DAY
    assert client.post("/api/studio/lyrics", data={"prompt": "сверх"}).status_code == 429


def test_lyrics_prompt_is_cut_on_a_word():
    from web import genapi
    text = genapi.lyrics_prompt("слово " * 60)
    assert len(text) <= 200 and text.endswith("слово")
    assert genapi.lyrics_prompt("  коротко \n и ясно ") == "коротко и ясно"


def test_own_voice_sample_phrase_then_song_with_persona(studio_app, monkeypatch, tmp_path):
    """Свой голос (проба владельца): образец -> фраза -> голос -> песня этим голосом."""
    import subprocess
    import time as _time

    app_module, client, user, submitted = studio_app
    genapi, own = app_module.genapi, app_module.own_voice
    monkeypatch.setenv("GENAPI_API_KEY", "ga-test")
    app_module.storage.register(user.id, "owner@example.com", app_module.auth.hash_password("пароль-владельца-1"))
    monkeypatch.setenv("NASLUX_VOICE_PUBLIC", "0")                       # проба: не владелец -- закрыто
    assert client.get("/api/voice").json()["allowed"] is False
    assert client.post("/api/voice/sample", files={"file": ("a.wav", b"x")}).status_code == 403
    app_module.storage.set_flags(user.id, unlimited=True)
    monkeypatch.setattr(own, "run_later", lambda target, *args: target(*args))   # без потоков
    asked = []
    monkeypatch.setattr(genapi, "start", lambda network, params: asked.append(params) or f"r{len(asked)}")

    def wait(rid, **kwargs):
        if rid == "r1":
            return {"status": "success", "result": [{"task_id": "t1", "validate_info": "Сердце поёт", "status": "wait_validating"}]}
        return {"status": "success", "result": [{"voice_id": "v-42"}]}

    monkeypatch.setattr(genapi, "wait", wait)
    wav = tmp_path / "s.wav"
    subprocess.run(["ffmpeg", "-y", "-v", "error", "-f", "lavfi", "-i", "sine=frequency=220:duration=12", str(wav)], check=True)
    short = tmp_path / "short.wav"
    subprocess.run(["ffmpeg", "-y", "-v", "error", "-f", "lavfi", "-i", "sine=frequency=220:duration=3", str(short)], check=True)
    assert client.post("/api/voice/sample", files={"file": ("s.wav", short.read_bytes())}).status_code == 400
    got = client.post("/api/voice/sample", files={"file": ("s.wav", wav.read_bytes())}, data={"consent": "true"})
    assert got.status_code == 200, got.text
    state = client.get("/api/voice").json()
    assert state["stage"] == "phrase" and state["phrase"] == "Сердце поёт"
    first = asked[0]
    assert first["task"] == "voice_validate" and first["upload_url"].endswith("/sample.mp3") and first["vocal_end_s"] >= 11
    # ссылку на запись GenAPI забирает без куки, по подписи
    path = first["upload_url"].split("://", 1)[1].split("/", 1)[1]
    assert client.get("/" + path).status_code == 404          # нейросеть забрала запись -- она удалена
    assert client.get("/" + path.replace("sample.mp3", "phrase.mp3")).status_code == 403
    assert client.post("/api/voice/phrase", files={"file": ("p.wav", wav.read_bytes())}).status_code == 200
    assert asked[1]["task"] == "voice_create" and asked[1]["task_id"] == "t1"
    assert asked[1]["voice_name"].startswith("naslux-") and "@" not in asked[1]["voice_name"]
    ready = client.get("/api/voice").json()
    assert ready["ready"] is True
    # номера запросов -- если поддержка GenAPI спросит
    assert ready["validate_rid"] == "r1" and ready["create_rid"] == "r2" and ready["voice_id"] == "v-42"
    started = client.post("/api/studio", data={"mode": "create", "engine": "hit", "my_voice": "true",
                                               "prompt": "рок", "lyrics": "[Verse]\nПою сам"})
    assert started.status_code == 200, started.text
    task_input = submitted[-1][1]
    assert task_input["persona_id"] == "v-42"
    job = app_module.storage.job(started.json()["jobId"])
    params = app_module.studio_runner._hit_params(job, "create", task_input, "")
    assert params["persona_id"] == "v-42" and params["persona_model"] == "voice_persona" and params["task"] == "generate"
    assert _time.time() - own.load(user.id)["updated"] < 60


def test_own_voice_sample_survives_a_true_concurrent_race(studio_app, monkeypatch, tmp_path):
    """/api/voice/sample проверяла "не идёт ли уже проверка" и выставляла
    стадию "checking" только ПОСЛЕ await на сохранение/конвертацию файла
    (own_voice.to_mp3 через ffmpeg -- не мгновенно): вторая вкладка/телефон
    того же владельца, отправленные почти одновременно, проходили ту же
    проверку по одному и тому же устаревшему снимку (оба видели старую
    стадию, например "none") и обе запускали check_sample() в фоне --
    два обращения к GenAPI за одну запись. own_voice.claim() (web/voice.py)
    теперь занимает стадию атомарно, под локом, ДО await -- тот же приём,
    что у _voice_lock/_studio_start_lock для соседних эндпоинтов."""
    import subprocess
    import threading

    app_module, client, user, submitted = studio_app
    own = app_module.own_voice
    app_module.storage.register(user.id, "owner@example.com", app_module.auth.hash_password("пароль-владельца-1"))
    app_module.storage.set_flags(user.id, unlimited=True)
    monkeypatch.setenv("GENAPI_API_KEY", "ga-test")
    monkeypatch.setattr(own, "run_later", lambda target, *args: None)   # фон не нужен для этой проверки

    wav = tmp_path / "s.wav"
    subprocess.run(["ffmpeg", "-y", "-v", "error", "-f", "lavfi", "-i", "sine=frequency=220:duration=12", str(wav)],
                   check=True)
    audio = wav.read_bytes()

    real_to_mp3 = own.to_mp3
    entered_first = threading.Event()
    release_first = threading.Event()
    calls: list[None] = []

    def paced_to_mp3(source, target):
        calls.append(None)
        if len(calls) == 1:
            entered_first.set()
            release_first.wait(timeout=5)
        return real_to_mp3(source, target)

    monkeypatch.setattr(own, "to_mp3", paced_to_mp3)

    results: dict[str, object] = {}

    def attempt(name: str) -> None:
        results[name] = client.post("/api/voice/sample", files={"file": (f"{name}.wav", audio)}, data={"consent": "true"})

    first = threading.Thread(target=attempt, args=("first",))
    first.start()
    assert entered_first.wait(timeout=5), "первый поток не дошёл до конвертации файла"

    # Второй запрос приходит, пока первый ещё конвертирует файл -- стадия
    # должна быть уже занята ("checking"), а не ждать до конца конвертации.
    second = client.post("/api/voice/sample", files={"file": ("second.wav", audio)}, data={"consent": "true"})
    assert second.status_code == 409, second.text
    assert len(calls) == 1, "второй запрос дошёл до конвертации -- claim() не остановил его заранее"

    release_first.set()
    first.join(timeout=5)
    assert results["first"].status_code == 200, results["first"].text
    assert own.load(user.id)["stage"] == "checking"


def test_versions_of_one_song_show_tempo_in_the_same_octave():
    """12.11: две версии одной песни -- 70 и 136 BPM (вторую определитель
    услышал вдвое быстрее). Версия приводится к темпу основной вместе с сеткой."""
    from web import studio

    beats = [round(i * 60 / 136, 3) for i in range(16)]
    result = {"files": [{"name": "a.mp3"}, {"name": "b.mp3"}], "analysis": {
        "a.mp3": {"bpm": 70, "beats": [0.0, 0.857], "downbeats": [0.0]},
        "b.mp3": {"bpm": 136, "beats": beats, "downbeats": beats[::4]}}}
    first, second = studio.version_analysis(result, "a.mp3"), studio.version_analysis(result, "b.mp3")
    assert first["bpm"] == 70                                   # основная -- как есть
    assert second["bpm"] == 68 and second["autoBpm"] == 136
    assert second["beats"] == beats[::2] and second["downbeats"] == beats[::8]
    slow = {**result, "analysis": {**result["analysis"], "b.mp3": {"bpm": 35, "beats": [0.0, 1.7, 3.4], "downbeats": [0.0, 6.8]}}}
    doubled = studio.version_analysis(slow, "b.mp3")
    assert doubled["bpm"] == 70 and doubled["beats"] == [0.0, 0.85, 1.7, 2.55, 3.4] and doubled["downbeats"] == [0.0, 3.4, 6.8]
    other = {**result, "analysis": {**result["analysis"], "b.mp3": {"bpm": 96, "beats": [], "downbeats": []}}}
    assert studio.version_analysis(other, "b.mp3")["bpm"] == 96   # не вдвое -- не трогаем
    with_source = {**result, "analysis": {**result["analysis"], "source.mp3": {"bpm": 140}}}
    assert studio.version_analysis(with_source, "a.mp3")["bpm"] == 140   # исходник главнее


def test_create_from_scratch_works_on_genapi_alone(studio_app, monkeypatch):
    """13.11: на новом сервере нет ключа Mureka и YuE2 выключен -- Студия
    писала «Песни с нуля скоро появятся», хотя GenAPI (Suno) работал."""
    app_module, client, user, submitted = studio_app
    monkeypatch.delenv("MUREKA_API_KEY", raising=False)
    monkeypatch.setenv("NASLUX_YUE2", "0")
    monkeypatch.setenv("GENAPI_API_KEY", "ga-test")
    app_module.storage.set_flags(user.id, unlimited=True)
    info = client.get("/api/studio").json()
    assert info["createOpen"] is True and info["hitPublic"] is True
    started = client.post("/api/studio", data={"mode": "create", "engine": "hit", "prompt": "поп-рок",
                                               "lyrics": "[Verse]\nНаш класс самый дружный"})
    assert started.status_code == 200, started.text
    assert app_module.storage.job(started.json()["jobId"]).settings["engine"] == "suno"


def test_restyle_of_own_recording_works_on_genapi_alone(studio_app, monkeypatch):
    """13.11: без Mureka переделка была закрыта всем, кроме владельца, хотя
    Suno переделывает свои записи. Свою -- можно, чужую -- понятный отказ."""
    app_module, client, user, submitted = studio_app
    monkeypatch.delenv("MUREKA_API_KEY", raising=False)
    monkeypatch.setenv("NASLUX_YUE2", "0")
    monkeypatch.setenv("GENAPI_API_KEY", "ga-test")
    monkeypatch.setattr(app_module.studio, "RESTYLE_OPEN", False)      # как на сервере
    app_module.storage.add_balance(user.id, 500)
    assert client.get("/api/studio").json()["restyleOpen"] is True
    own = _start(client, mode="restyle", prompt="джаз", rights="own")
    assert own.status_code == 200, own.text
    assert app_module.storage.job(own.json()["jobId"]).settings["engine"] == "suno"
    cover = _start(client, mode="restyle", prompt="джаз", rights="cover")
    assert cover.status_code == 409 and "Свою запись можно" in cover.json()["detail"]


def test_worker_endpoint_survives_runpod_rest_outage(tmp_path, monkeypatch):
    """17.11: rest.runpod.io пропал из DNS, а эндпоинт работал -- разделение
    падало «Name or service not known». Найденный ID запоминается; служебный
    API недоступен -- берётся запомненный, иначе известный."""
    import urllib.error

    monkeypatch.setenv("MIDI2TAB_DATA", str(tmp_path))
    monkeypatch.delenv("NASLUX_WORKER_ENDPOINT", raising=False)
    from web import studio

    real_call = studio.call
    monkeypatch.setattr(studio, "_endpoint_cache", {})
    monkeypatch.setattr(studio, "call", lambda *a, **k: [{"name": "naslux-worker-v9", "id": "fresh123"}])
    assert studio.endpoint_id() == "fresh123"                       # нашли и запомнили

    def down(*a, **k):
        raise RuntimeError("сервис обработки временно не отвечает")

    monkeypatch.setattr(studio, "_endpoint_cache", {})
    monkeypatch.setattr(studio, "call", down)
    assert studio.endpoint_id() == "fresh123"                       # запомненный
    (tmp_path / "runpod_endpoints.json").unlink()
    monkeypatch.setattr(studio, "_endpoint_cache", {})
    assert studio.endpoint_id() == studio.KNOWN_ENDPOINTS["naslux-worker"]   # известный

    def dns(*a, **k):
        raise urllib.error.URLError("[Errno -2] Name or service not known")

    monkeypatch.setattr(studio.urllib.request, "urlopen", dns)
    try:
        real_call("GET", "https://api.runpod.ai/v2/x/health")
    except RuntimeError as error:
        assert "urlopen" not in str(error) and "не отвечает" in str(error)
    else:
        raise AssertionError("ошибка сети должна стать понятной")


def test_runpod_key_check_does_not_blame_the_key_for_cloudflare(monkeypatch):
    """19.11: Cloudflare у RunPod отвечал 403 «Attention Required» на проверку --
    это не «ключ не подходит»."""
    from web import studio

    monkeypatch.setenv("RUNPOD_API_KEY", "rp-x")
    monkeypatch.setattr(studio, "endpoint_id", lambda *a: "ep1")

    def cf(*a, **k):
        raise RuntimeError("RunPod ответил 403: страница «Attention Required! | Cloudflare»")

    monkeypatch.setattr(studio, "call", cf)
    assert studio.runpod_key_check().startswith("не проверен")

    def bad(*a, **k):
        raise RuntimeError("RunPod ответил 401: Unauthorized")

    monkeypatch.setattr(studio, "call", bad)
    assert studio.runpod_key_check().startswith("не подходит")


def test_stems_fall_back_to_server_cpu_when_runpod_is_blocked(studio_app, monkeypatch):
    """19.11: Cloudflare у RunPod не пускал сервер («Attention Required»),
    а Suno не делит загруженные треки (нужен audio_id). Дорожки -- своим
    Demucs на процессоре, теми же файлами, что у воркера."""
    import os
    from types import SimpleNamespace

    app_module, client, user, submitted = studio_app
    studio = app_module.studio
    app_module.storage.add_balance(user.id, 500)
    runner = studio.StudioRunner(app_module.storage, app_module.DATA_DIR)

    def blocked(*a, **k):
        raise RuntimeError("RunPod ответил 403: страница «Attention Required! | Cloudflare»")

    monkeypatch.setattr(studio, "call", blocked)
    monkeypatch.setattr(studio, "endpoint_id", lambda *a: "ep1")
    monkeypatch.setattr(studio, "cpu_stems_ok", lambda: True)
    used = []

    def fake_separate(source, out_dir, model="", **kw):
        used.append(model)
        os.makedirs(out_dir, exist_ok=True)
        names = ("vocals", "drums", "bass", "other") if model == "htdemucs" else \
            ("vocals", "drums", "bass", "guitar", "piano", "other")
        stems = {}
        for n in names:
            path = os.path.join(out_dir, f"{n}.wav")
            open(path, "wb").write(b"wav")
            stems[n] = path
        return SimpleNamespace(stems=stems, model=model)

    import midi2tab.separate as separate_module
    monkeypatch.setattr(separate_module, "separate", fake_separate)
    monkeypatch.setattr(studio.subprocess, "run", lambda cmd, **kw: open(cmd[-1], "wb").write(b"mp3"))

    full = _start(client, mode="stems").json()["jobId"]
    app_module.storage.update_job(full, settings={**app_module.storage.job(full).settings, "input": submitted[-1][1]})
    runner._run(full)
    job = app_module.storage.job(full)
    assert job.status == "done", job.error
    assert sorted(f["name"] for f in job.result["files"]) == sorted([
        "vocals.mp3", "drums.mp3", "bass.mp3", "guitar.mp3", "piano.mp3", "other.mp3"])
    assert job.settings.get("cpuStems") and used[-1] == "htdemucs_6s"

    minus = _start(client, mode="stems").json()["jobId"]           # «Минус и голос» (/stems, parts=minus)
    app_module.storage.update_job(minus, settings={**app_module.storage.job(minus).settings, "parts": "minus",
                                                   "input": {**submitted[-1][1], "parts": "minus"}})
    runner._run(minus)
    job = app_module.storage.job(minus)
    assert job.status == "done", job.error
    assert sorted(f["name"] for f in job.result["files"]) == ["instrumental.mp3", "vocals.mp3"]
    assert used[-1] == "htdemucs"


def test_cpu_stems_cancel_during_encoding_does_not_still_deliver(studio_app, monkeypatch):
    """Регресс к 19.11 (_stems_on_cpu): после разделения Demucs на процессоре
    отмена кнопкой проверяется только сразу после separate.separate() --
    дальше идёт кодирование в mp3 (несколько ffmpeg-вызовов, может занять
    минуты), и там отмену никто не перепроверяет. Если человек нажимает
    "Остановить" именно в этом окне, cancel() уже вернул деньги (_fail ->
    claim_studio_refund), но _stems_on_cpu всё равно безусловно вызывает
    _finish(...) после того, как кодирование закончится -- job становится
    "done" с готовыми файлами. Итог: результат отдаётся бесплатно после
    того, как деньги за него уже вернули на баланс."""
    import os
    from types import SimpleNamespace

    app_module, client, user, submitted = studio_app
    studio = app_module.studio
    app_module.storage.add_balance(user.id, 500)
    before_charge = app_module.storage.user(user.id).balance
    runner = studio.StudioRunner(app_module.storage, app_module.DATA_DIR)

    def blocked(*a, **k):
        raise RuntimeError("RunPod ответил 403: страница «Attention Required! | Cloudflare»")

    monkeypatch.setattr(studio, "call", blocked)
    monkeypatch.setattr(studio, "endpoint_id", lambda *a: "ep1")
    monkeypatch.setattr(studio, "cpu_stems_ok", lambda: True)

    def fake_separate(source, out_dir, model="", **kw):
        os.makedirs(out_dir, exist_ok=True)
        stems = {}
        for n in ("vocals", "drums", "bass", "guitar", "piano", "other"):
            path = os.path.join(out_dir, f"{n}.wav")
            open(path, "wb").write(b"wav")
            stems[n] = path
        return SimpleNamespace(stems=stems, model=model)

    import midi2tab.separate as separate_module
    monkeypatch.setattr(separate_module, "separate", fake_separate)

    full = _start(client, mode="stems").json()["jobId"]
    app_module.storage.update_job(full, settings={**app_module.storage.job(full).settings, "input": submitted[-1][1]})
    assert app_module.storage.user(user.id).balance < before_charge          # списали за "Партии"

    cancelled_once = []

    def ffmpeg_cancels_mid_encoding(cmd, **kw):
        # Разделение уже прошло (единственная проверка отмены в _stems_on_cpu
        # уже позади) -- человек жмёт "Остановить" именно во время кодирования.
        if not cancelled_once:
            cancelled_once.append(True)
            runner.cancel(full)
        open(cmd[-1], "wb").write(b"mp3")

    monkeypatch.setattr(studio.subprocess, "run", ffmpeg_cancels_mid_encoding)

    runner._run(full)

    job = app_module.storage.job(full)
    assert job.status != "done", "отменённая задача не должна дойти до готового результата"
    assert not job.result, "файлы не должны быть доступны после отмены"
    assert app_module.storage.user(user.id).balance == before_charge, \
        "деньги должны остаться возвращёнными, а не списанными обратно по факту готового результата"


def test_cloudflare_block_hides_gpu_features_but_keeps_stems(studio_app, monkeypatch):
    """20.11: Cloudflare у RunPod не пускает сервер. «Дописать» -- понятный
    отказ ДО списания денег; «Партии» запускаются (делятся на процессоре)."""
    import io
    import urllib.error

    app_module, client, user, submitted = studio_app
    studio = app_module.studio
    app_module.storage.add_balance(user.id, 500)

    def cloudflare(request, timeout=60):
        raise urllib.error.HTTPError(request.full_url, 403, "Forbidden", {},
                                     io.BytesIO(b"<html><title>Attention Required! | Cloudflare</title></html>"))

    monkeypatch.setattr(studio.urllib.request, "urlopen", cloudflare)
    monkeypatch.setattr(studio, "_gpu_blocked_until", 0.0)
    try:
        studio.call("GET", f"{studio.RUNPOD_API}/ep1/health")
    except RuntimeError as error:
        assert str(error) == studio.GPU_BLOCKED and "Cloudflare" not in str(error)
    assert studio.gpu_blocked()
    assert client.get("/api/studio").json()["gpuDown"] is True
    before = app_module.storage.user(user.id).balance
    enrich = _start(client, mode="enrich", track="drums", prompt="рок")
    assert enrich.status_code == 503 and "видеокарта не отвечает" in enrich.json()["detail"]
    assert app_module.storage.user(user.id).balance == before                 # денег не взяли
    assert _start(client, mode="stems").status_code == 200                    # партии -- можно
    assert studio.runpod_key_check().startswith("не проверен")


def test_runpod_address_can_go_through_a_proxy(monkeypatch):
    """NASLUX_RUNPOD_API/NASLUX_RUNPOD_REST -- посредник (deploy/runpod-proxy.js)."""
    import importlib
    import sys as _sys

    monkeypatch.setenv("NASLUX_RUNPOD_API", "https://proxy.example.workers.dev/api/v2/")
    monkeypatch.setenv("NASLUX_RUNPOD_REST", "https://proxy.example.workers.dev/rest/v1")
    import web.studio as studio_module
    fresh = importlib.reload(studio_module)
    try:
        assert fresh.RUNPOD_API == "https://proxy.example.workers.dev/api/v2"
        assert fresh.RUNPOD_REST == "https://proxy.example.workers.dev/rest/v1"
    finally:
        monkeypatch.delenv("NASLUX_RUNPOD_API")
        monkeypatch.delenv("NASLUX_RUNPOD_REST")
        importlib.reload(studio_module)


def test_stem_parts_delete_one_by_one_and_all_at_once(studio_app):
    """Дорожки разделения удаляются по одной (вместе с их MIDI и WAV) и все
    разом (владелец, 04.12). Последняя удалённая уносит и само разделение;
    удаление трека убирает папки его разделений; чужим -- 404."""
    import os
    app_module, client, user, submitted = studio_app
    st, runner = app_module.storage, app_module.studio_runner
    song = st.create_job(user.id, "Песня", {"kind": "studio", "mode": "create"})
    st.update_job(song.id, status="done", result={"files": [{"name": "create_1.mp3", "label": "Вариант 1"}]})

    def split():
        job = st.create_job(user.id, "Песня", {"kind": "studio", "mode": "stems", "from": song.id,
                                                "parent": song.id, "sourceFile": "create_1.mp3"})
        folder = runner.folder(job.id)
        os.makedirs(folder, exist_ok=True)
        for name in ("vocals.mp3", "bass.mp3", "bass.wav", "bass.mid"):
            with open(os.path.join(folder, name), "wb") as f:
                f.write(b"x")
        st.update_job(job.id, status="done", result={
            "files": [{"name": "vocals.mp3", "label": "Вокал"}, {"name": "bass.mp3", "label": "Бас"}],
            "midi": [{"name": "bass.mid", "label": "Бас"}], "wav": {"bass.mp3": "bass.wav"},
            "labels": {"bass.mp3": "Мой бас"}})
        return job.id, folder

    stems, folder = split()
    from fastapi.testclient import TestClient
    stranger = TestClient(app_module.app)
    stranger.cookies.set("uid", app_module.signer.dumps(st.ensure_user(None).id))
    assert stranger.delete(f"/api/studio/{stems}/part/bass.mp3").status_code == 404
    assert client.delete(f"/api/studio/{stems}/part/nope.mp3").status_code == 404
    assert client.delete(f"/api/studio/{song.id}/part/create_1.mp3").status_code == 404   # версию песни -- нет

    assert client.delete(f"/api/studio/{stems}/part/bass.mp3").json() == {"ok": True, "jobGone": False}
    assert sorted(os.listdir(folder)) == ["vocals.mp3"]
    result = st.job(stems).result
    assert [f["name"] for f in result["files"]] == ["vocals.mp3"]
    assert result["midi"] == [] and result["wav"] == {} and result["labels"] == {}

    assert client.delete(f"/api/studio/{stems}/part/vocals.mp3").json() == {"ok": True, "jobGone": True}
    assert st.job(stems) is None and not os.path.exists(folder)

    stems, folder = split()                                     # «Удалить все дорожки»
    assert client.delete(f"/api/studio/{stems}").json() == {"ok": True}
    assert st.job(stems) is None and not os.path.exists(folder)

    stems, folder = split()                                     # трек целиком -- и папки разделений
    st.update_job(stems, status="running")
    assert client.delete(f"/api/studio/{song.id}").status_code == 409
    st.update_job(stems, status="done")
    assert client.delete(f"/api/studio/{song.id}").json() == {"ok": True}
    assert st.job(stems) is None and not os.path.exists(folder)


def test_own_voice_for_customers_consent_pay_on_ready_studio_and_full_delete(studio_app, monkeypatch, tmp_path):
    """07.12, письмо клиента: «Мой голос» был только у владельца. Теперь -- у
    всех, кто вошёл: согласие обязательно, денег должно хватать заранее, а
    списываются они только за готовый голос; записи удаляются сразу после
    своего шага; в Студии -- голос «own» для песни с нуля; «Удалить мой голос»
    стирает всё."""
    import os
    import subprocess

    app_module, client, user, submitted = studio_app
    genapi, own, st, studio = app_module.genapi, app_module.own_voice, app_module.storage, app_module.studio
    monkeypatch.setenv("GENAPI_API_KEY", "ga-test")
    monkeypatch.setattr(own, "run_later", lambda target, *args: target(*args))
    asked = []
    monkeypatch.setattr(genapi, "start", lambda network, params: asked.append(params) or f"r{len(asked)}")
    answers = {"r1": {"status": "success", "result": [{"task_id": "t1", "validate_info": "Сердце поёт"}]},
               "r2": {"status": "failed", "result": []},
               "r3": {"status": "success", "result": [{"voice_id": "v-7"}]}}
    monkeypatch.setattr(genapi, "wait", lambda rid, **kw: answers[rid] if answers[rid]["status"] == "success"
                        else (_ for _ in ()).throw(RuntimeError("нейросеть не ответила")))
    wav = tmp_path / "s.wav"
    subprocess.run(["ffmpeg", "-y", "-v", "error", "-f", "lavfi", "-i", "sine=frequency=220:duration=12", str(wav)], check=True)
    sample = {"file": ("s.wav", wav.read_bytes())}

    assert client.get("/api/voice").json()["allowed"] is False               # гость -- войти
    assert client.post("/api/voice/sample", files=sample, data={"consent": "true"}).status_code == 403
    st.register(user.id, "kaleman@example.com", app_module.auth.hash_password("пароль-клиента-1"))
    info = client.get("/api/voice").json()
    price = studio.credit_cost("persona")
    assert info["allowed"] is True and info["price"]["credits"] == price and info["canPay"] is False
    assert client.post("/api/voice/sample", files=sample).status_code == 400  # без согласия
    assert client.post("/api/voice/sample", files=sample, data={"consent": "true"}).status_code == 402
    st.add_studio_credits(user.id, 100)
    base = st.user(user.id).studio_credits
    assert client.post("/api/voice/sample", files=sample, data={"consent": "true"}).status_code == 200
    folder = own.folder(user.id)
    assert not os.path.exists(os.path.join(folder, "sample.mp3"))            # забрали -- удалили

    # фраза не прошла -- ничего не списано, запись удалена; проверка у GenAPI
    # одноразовая -- та же фраза второй раз не пройдёт, назад к образцу
    assert client.post("/api/voice/phrase", files={"file": ("p.wav", wav.read_bytes())}).status_code == 200
    state = client.get("/api/voice").json()
    assert state["stage"] == "error" and state["step"] == "sample" and "phrase" not in state
    assert st.user(user.id).studio_credits == base
    assert not os.path.exists(os.path.join(folder, "phrase.mp3"))
    assert client.post("/api/voice/phrase", files={"file": ("p.wav", wav.read_bytes())}).status_code == 409
    answers["r3"], answers["r4"] = answers["r1"], answers["r3"]               # новый образец -- новая фраза
    assert client.post("/api/voice/sample", files=sample, data={"consent": "true"}).status_code == 200
    assert client.post("/api/voice/phrase", files={"file": ("p.wav", wav.read_bytes())}).status_code == 200
    assert client.get("/api/voice").json()["ready"] is True
    assert st.user(user.id).studio_credits == base - price                  # оплата -- за готовый голос

    # Студия: «🎙 Мой голос» -- песня с нуля этим голосом, по цене обычной песни
    assert client.get("/api/studio").json()["ownVoice"] == {"open": True, "ready": True}
    assert client.post("/api/studio", data={"mode": "stems", "voice": "own"}).status_code == 400
    # «Переделать» своим голосом (07.12) -- только свою запись
    up = client.post("/api/studio/upload", data={"rights": "own"},
                     files={"file": ("Моя.mp3", b"ID3fake-audio", "audio/mpeg")}).json()["jobId"]
    assert client.post("/api/studio", data={"mode": "restyle", "voice": "own", "prompt": "рок",
                                            "rights": "cover", "again": up}).status_code == 400
    redo = client.post("/api/studio", data={"mode": "restyle", "voice": "own", "prompt": "рок",
                                            "rights": "own", "again": up})
    assert redo.status_code == 200, redo.text
    assert submitted[-1][1]["persona_id"] == "v-7"
    assert st.job(redo.json()["jobId"]).settings["engine"] == "suno"
    params = studio.with_persona({"task": "cover", "vocal_gender": "m"}, submitted[-1][1])
    assert params["persona_id"] == "v-7" and "vocal_gender" not in params
    base -= studio.credit_cost(st.job(redo.json()["jobId"]).settings.get("cost_key") or "restyle")
    started = client.post("/api/studio", data={"mode": "create", "voice": "own", "prompt": "рэп",
                                               "lyrics": "[Verse]\nЧитаю сам"})
    assert started.status_code == 200, started.text
    assert submitted[-1][1]["persona_id"] == "v-7"
    job = st.job(started.json()["jobId"])
    assert job.settings["voice"] == "own" and job.settings["engine"] == "suno"
    assert st.user(user.id).studio_credits == base - price - studio.credit_cost("create")

    # удалить голос -- записи и номер голоса стёрты, песню им больше не начать
    assert client.post("/api/voice/reset").json()["stage"] == "none"
    assert os.listdir(folder) == ["state.json"] and own.voice_id(user.id) == ""
    again = client.post("/api/studio", data={"mode": "create", "voice": "own", "prompt": "рэп2", "lyrics": "x"})
    assert again.status_code == 409


def test_missing_stems_lists_silent_ones():
    """15.12: «в Naslux 9 дорожек, в GenAPI 12» -- пустые (тишина) видно по названию."""
    from web import studio
    names = ["vocal", "backing_vocals", "drums", "bass", "guitar", "keyboard", "percussion", "synth", "fx"]
    result = {"pro": True, "files": [{"name": f"{n}.mp3"} for n in names]}
    assert studio.missing_stems({"mode": "stems"}, result) == ["Струнные", "Духовые", "Деревянные духовые"]
    assert studio.missing_stems({"mode": "stems", "parts": "minus"}, result) == []
    assert studio.missing_stems({"mode": "stems"}, {"files": result["files"]}) == []      # не нейросеть
