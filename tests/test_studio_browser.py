"""Студия (web/static/studio.js) живым браузером.

13.11: на новом сервере нет ключа Mureka, переделку своей записи и песни
с нуля стал вести Suno через GenAPI (web/studio.py::suno_public). Логика
показа «тонких настроек» (strengthBox -- «сила исходника»/«удержание
мелодии») в showMode() проверяла только «не Mureka и не YuE2», считая
оставшийся случай ACE-Step/RunPod -- но теперь оставшийся случай часто
Suno, у которого этих ручек вообще нет (backend молча игнорирует
audio_influence/melody, когда engine == "suno", см. api_studio_start).
Playwright здесь нет в requirements -- тест сам пропускает себя, если
библиотеки или браузера нет (как test_mixer_browser.py).
"""

from __future__ import annotations

import glob
import os
import socket
import sys
import threading
import time

import pytest

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))

sync_playwright = pytest.importorskip("playwright.sync_api").sync_playwright


def _free_port() -> int:
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


def _chromium_executable(pw):
    try:
        browser = pw.chromium.launch(args=["--no-sandbox"])
        browser.close()
        return None
    except Exception:
        pass
    for pattern in (
        os.path.join(os.environ.get("PLAYWRIGHT_BROWSERS_PATH", "/opt/pw-browsers"),
                     "chromium-*", "chrome-linux*", "chrome"),
        os.path.expanduser("~/.cache/ms-playwright/chromium-*/chrome-linux*/chrome"),
    ):
        found = sorted(glob.glob(pattern))
        if found:
            return found[-1]
    return None


@pytest.fixture
def live_studio_suno_only(tmp_path, monkeypatch):
    """Студия без ключа Mureka -- как на новом сервере 13.11: переделку и
    песни с нуля ведёт Suno (GenAPI), RunPod/ACE-Step формально подключён
    (нужен для studio.available()), но до него дело не доходит."""
    monkeypatch.setenv("MIDI2TAB_DATA", str(tmp_path / "data"))
    monkeypatch.setenv("MIDI2TAB_SECRET", "test-secret")
    monkeypatch.setenv("RUNPOD_API_KEY", "rp-test")
    monkeypatch.setenv("NASLUX_WORKER_ENDPOINT", "ep1")
    monkeypatch.setenv("NASLUX_COVERS", "0")
    monkeypatch.delenv("MUREKA_API_KEY", raising=False)
    monkeypatch.setenv("NASLUX_YUE2", "0")
    monkeypatch.setenv("GENAPI_API_KEY", "ga-test")
    for name in [m for m in sys.modules if m.startswith("web.")]:
        del sys.modules[name]
    uvicorn = pytest.importorskip("uvicorn")
    import web.app as app_module

    user = app_module.storage.ensure_user(None)

    port = _free_port()
    config = uvicorn.Config(app_module.app, host="127.0.0.1", port=port, log_level="warning")
    server = uvicorn.Server(config)
    thread = threading.Thread(target=server.run, daemon=True)
    thread.start()
    for _ in range(200):
        if server.started:
            break
        time.sleep(0.05)
    else:
        server.should_exit = True
        pytest.fail("сервер не поднялся за 10 секунд")
    try:
        yield app_module, user, port
    finally:
        server.should_exit = True
        thread.join(timeout=5)


def test_restyle_on_suno_hides_the_ace_step_strength_sliders(live_studio_suno_only):
    """Регресс 13.11: без ключа Mureka переделка своей записи идёт через
    Suno, у которого нет «силы исходника»/«удержания мелодии» (это ручки
    ACE-Step/RunPod) -- showMode() должен прятать strengthBox и в этом
    случае, не только при Mureka/YuE2."""
    app_module, user, port = live_studio_suno_only
    base_url = f"http://127.0.0.1:{port}"

    with sync_playwright() as pw:
        executable = _chromium_executable(pw)
        try:
            browser = pw.chromium.launch(executable_path=executable, args=["--no-sandbox"])
        except Exception as error:
            pytest.skip(f"браузер playwright не поднялся: {error}")
        try:
            context = browser.new_context(viewport={"width": 1300, "height": 900})
            context.add_cookies([{"name": "uid", "value": app_module.signer.dumps(user.id), "url": base_url}])
            page = context.new_page()
            errors = []
            page.on("pageerror", lambda e: errors.append(str(e)))
            page.goto(f"{base_url}/studio", wait_until="networkidle")
            page.locator('[data-mode="restyle"]').click()
            # hitOpts и strengthBox живут внутри сворачиваемых «Тонких настроек»
            # (видимость там решает отдельный CSS-переключатель) -- проверяем
            # именно HTML-атрибут hidden, который выставляет showMode(), а не
            # фактическую видимость на экране.
            page.wait_for_function(
                "document.getElementById('hitOpts').hasAttribute('hidden') === false", timeout=5000)
            # 19.11 уточнено: «удержание мелодии» -- только ACE-Step, его прячем;
            # а влияние песни, стиля и странность Suno понимает (audio_weight,
            # style_weight, weirdness в studio._hit_params) -- они видны
            assert page.locator("#strengthBox").get_attribute("hidden") is None
            assert page.locator("#melodyKnob").evaluate("e => e.closest('label').hidden") is True, (
                "«удержание мелодии» (только ACE-Step) не скрыто при переделке на Suno")
            assert page.locator("#audioKnob").evaluate("e => e.closest('label').hidden") is False
            assert errors == []
        finally:
            browser.close()


def test_tracks_follow_the_picked_version_and_can_be_deleted(live_studio_suno_only):
    """04.12, владелец: «можно запутаться, к какому треку относятся дорожки» и
    «дорожки удалить нельзя». Под песней -- дорожки только выбранной версии;
    нажали другую версию -- её дорожки. Дорожка удаляется через ⋯, все разом --
    кнопкой под ними."""
    app_module, user, port = live_studio_suno_only
    base_url = f"http://127.0.0.1:{port}"
    st, runner = app_module.storage, app_module.studio_runner

    def put(job_id, names):
        folder = runner.folder(job_id)
        os.makedirs(folder, exist_ok=True)
        for name in names:
            with open(os.path.join(folder, name), "wb") as f:
                f.write(b"x")

    song = st.create_job(user.id, "Песня", {"kind": "studio", "mode": "create"})
    put(song.id, ["create_1.mp3", "create_2.mp3"])
    st.update_job(song.id, status="done", result={"files": [
        {"name": "create_1.mp3", "label": "Вариант 1", "seconds": 60},
        {"name": "create_2.mp3", "label": "Я такая", "seconds": 60}]})
    split = {}
    for source, parts in (("create_1.mp3", ["Вокал А", "Бас А"]), ("create_2.mp3", ["Вокал Б", "Бас Б"])):
        job = st.create_job(user.id, "Песня", {"kind": "studio", "mode": "stems", "from": song.id,
                                                "parent": song.id, "sourceFile": source, "title": "Разделение на партии"})
        names = [f"p{i}.mp3" for i in range(len(parts))]
        put(job.id, names)
        st.update_job(job.id, status="done", result={"files": [
            {"name": n, "label": label} for n, label in zip(names, parts)]})
        split[source] = job.id

    with sync_playwright() as pw:
        executable = _chromium_executable(pw)
        try:
            browser = pw.chromium.launch(executable_path=executable, args=["--no-sandbox"])
        except Exception as error:
            pytest.skip(f"браузер playwright не поднялся: {error}")
        try:
            context = browser.new_context(viewport={"width": 1300, "height": 900})
            context.add_cookies([{"name": "uid", "value": app_module.signer.dumps(user.id), "url": base_url}])
            page = context.new_page()
            errors = []
            page.on("pageerror", lambda e: errors.append(str(e)))
            page.on("dialog", lambda d: d.accept())
            page.goto(f"{base_url}/studio", wait_until="networkidle")
            page.locator(f'[data-open="{song.id}"]').first.click()
            parts = page.locator("#detailView .st-parts")
            parts.wait_for()
            text = parts.inner_text()
            assert "Вокал А" in text and "Вокал Б" not in text, text

            # нажали вторую версию -- под ней её дорожки
            page.locator(f'#detailView .st-version:has([data-menu="{song.id}"][data-file="create_2.mp3"]) .muted').first.click()
            page.wait_for_function("document.querySelector('#detailView .st-parts').innerText.includes('Вокал Б')")
            text = parts.inner_text()
            assert "Вокал А" not in text and "Я такая" in text, text

            # одна дорожка -- через ⋯
            page.locator(f'#detailView .st-parts [data-menu="{split["create_2.mp3"]}"][data-file="p1.mp3"]').click()
            page.locator('#menu [data-act="delpart"]').click()
            page.wait_for_function("!document.querySelector('#detailView .st-parts').innerText.includes('Бас Б')")
            assert [f["name"] for f in st.job(split["create_2.mp3"]).result["files"]] == ["p0.mp3"]

            # все разом -- кнопкой под дорожками; вместо них -- «Разделить»
            page.locator(f'#detailView [data-act="delparts"][data-job="{split["create_2.mp3"]}"]').click()
            page.wait_for_function("!document.querySelector('#detailView .st-parts').innerText.includes('Вокал Б')")
            assert st.job(split["create_2.mp3"]) is None
            assert page.locator('#detailView .st-parts [data-act="split"]').count() == 1
            # дорожки первой версии на месте
            assert st.job(split["create_1.mp3"]) is not None
            assert errors == []
        finally:
            browser.close()


def test_confirm_shows_the_same_price_as_the_button_for_a_hit_song(live_studio_suno_only):
    """07.12, письмо клиента: у песни новой нейросети кнопка «Сделать минус и
    голос» писала 10 кредитов, а окно подтверждения -- 3 (цена обычного
    разделения), списалось же 10. Окно называет ту же цену, что кнопка и сервер."""
    app_module, user, port = live_studio_suno_only
    base_url = f"http://127.0.0.1:{port}"
    st, studio = app_module.storage, app_module.studio
    st.add_studio_credits(user.id, 100)
    song = st.create_job(user.id, "Без возврата", {"kind": "studio", "mode": "create", "engine": "suno"})
    folder = app_module.studio_runner.folder(song.id)
    os.makedirs(folder, exist_ok=True)
    for name in ("create_1.mp3", "create_2.mp3"):
        with open(os.path.join(folder, name), "wb") as f:
            f.write(b"x")
    st.update_job(song.id, status="done", result={"files": [
        {"name": n, "label": f"Вариант {i}", "seconds": 60, "sunoId": f"a{i}", "sunoTask": "t"}
        for i, n in enumerate(("create_1.mp3", "create_2.mp3"), 1)]})
    minus, split = studio.credit_cost("hitminus"), studio.credit_cost("stems12")
    assert minus != studio.credit_cost("stems") and split != studio.credit_cost("stems")

    with sync_playwright() as pw:
        executable = _chromium_executable(pw)
        try:
            browser = pw.chromium.launch(executable_path=executable, args=["--no-sandbox"])
        except Exception as error:
            pytest.skip(f"браузер playwright не поднялся: {error}")
        try:
            context = browser.new_context(viewport={"width": 1300, "height": 900}, locale="ru-RU")
            context.add_cookies([{"name": "uid", "value": app_module.signer.dumps(user.id), "url": base_url}])
            page = context.new_page()
            errors, asked = [], []
            page.on("pageerror", lambda e: errors.append(str(e)))

            def answer(dialog):
                asked.append(dialog.message)
                dialog.dismiss()
            page.on("dialog", answer)
            page.goto(f"{base_url}/studio", wait_until="networkidle")
            page.locator(f'[data-open="{song.id}"]').first.click()
            page.locator("#detailView .st-parts").wait_for()

            page.locator('#detailView [data-partstab="minus"]').click()
            button = page.locator('#detailView .st-parts [data-act="minus"]')
            assert f"{minus} кредит" in button.inner_text()
            button.click()
            assert asked and f"{minus} кредит" in asked[-1], asked

            page.locator('#detailView [data-partstab="stems"]').click()
            button = page.locator('#detailView .st-parts [data-act="split"]')
            assert f"{split} кредит" in button.inner_text()
            button.click()
            assert f"{split} кредит" in asked[-1] and "12 дорожек" in asked[-1], asked
            assert errors == []
        finally:
            browser.close()


def test_own_voice_button_in_create_and_voice_page_asks_consent(live_studio_suno_only, monkeypatch):
    """07.12: свой голос открыт клиентам. В «Создать» -- «＋ Мой голос» (ведёт
    на /voice), готов -- «🎙 Мой голос»; в «Переделать» тоже, в остальных режимах его нет. Страница
    /voice показывает цену и не шлёт запись без согласия."""
    app_module, user, port = live_studio_suno_only
    base_url = f"http://127.0.0.1:{port}"
    st, own = app_module.storage, app_module.own_voice
    st.register(user.id, "voice@example.com", app_module.auth.hash_password("пароль-клиента-1"))

    with sync_playwright() as pw:
        executable = _chromium_executable(pw)
        try:
            browser = pw.chromium.launch(executable_path=executable, args=["--no-sandbox"])
        except Exception as error:
            pytest.skip(f"браузер playwright не поднялся: {error}")
        try:
            context = browser.new_context(viewport={"width": 1300, "height": 900}, locale="ru-RU")
            context.add_cookies([{"name": "uid", "value": app_module.signer.dumps(user.id), "url": base_url}])
            page = context.new_page()
            errors = []
            page.on("pageerror", lambda e: errors.append(str(e)))
            page.goto(f"{base_url}/studio", wait_until="networkidle")
            page.locator('[data-mode="create"]').click()
            assert page.locator('#voices a[href="/voice"]').count() == 1

            page.goto(f"{base_url}/voice", wait_until="networkidle")
            assert "30 кредитов" in page.locator("#vcPrice").inner_text()
            assert page.locator("#vcSample").is_visible() and not page.locator("#vcConsent").is_checked()

            own.save(user.id, {"stage": "ready", "voice_id": "v-1"})
            page.goto(f"{base_url}/studio", wait_until="networkidle")
            page.locator('[data-mode="create"]').click()
            mine = page.locator('#voices [data-voice="own"]')
            assert mine.count() == 1
            mine.click()
            assert "selected" in mine.get_attribute("class")
            page.locator('[data-mode="restyle"]').click()          # и в «Переделать» (07.12)
            assert page.locator('#voices [data-voice="own"]').count() == 1
            assert errors == []
        finally:
            browser.close()
