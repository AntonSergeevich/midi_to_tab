"""Программа NASLUX для Windows (desktop/): вход по коду с сайта, свой
токен, список треков с дорожками и скачивание файлов этим токеном."""

import json
import os

from tests.test_studio import studio_app  # noqa: F401 -- фикстура


def test_app_logs_in_by_code_lists_tracks_and_downloads_with_its_token(studio_app):  # noqa: F811
    app_module, client, user, _ = studio_app
    st = app_module.storage
    assert client.post("/api/app/code").status_code == 401              # гостю программу не подключить
    st.register(user.id, "musician@example.com", "x")

    song = st.create_job(user.id, "Полночь.mp3", {"kind": "studio", "mode": "create"}).id
    os.makedirs(app_module.studio_runner.folder(song), exist_ok=True)
    open(os.path.join(app_module.studio_runner.folder(song), "create_1.mp3"), "wb").write(b"ID3song")
    st.update_job(song, status="done", result={"files": [{"name": "create_1.mp3", "label": "Версия 1"}]})
    parts = st.create_job(user.id, "Полночь.mp3", {"kind": "studio", "mode": "stems", "from": song,
                                                  "sourceFile": "create_1.mp3", "parts": "minus"}).id
    folder = app_module.studio_runner.folder(parts)
    os.makedirs(folder, exist_ok=True)
    open(os.path.join(folder, "vocal.mp3"), "wb").write(b"ID3voc")
    st.update_job(parts, status="done", result={"files": [{"name": "vocal.mp3", "label": "Голос"}]})

    code = client.post("/api/app/code").json()["code"]
    assert len(code) == 9 and code[4] == "-"
    app = app_module.app
    from fastapi.testclient import TestClient
    desk = TestClient(app)                                                # у программы нет куки
    assert desk.post("/api/app/login", data={"code": "AAAA-BBBB"}).status_code == 400
    token = desk.post("/api/app/login", data={"code": code.lower(), "name": "Ноутбук"}).json()["token"]
    assert desk.post("/api/app/login", data={"code": code}).status_code == 400      # код одноразовый
    auth = {"Authorization": f"Bearer {token}"}

    assert desk.get("/api/app/library").status_code == 401
    lib = desk.get("/api/app/library", headers=auth).json()
    assert lib["email"] == "musician@example.com"
    [entry] = lib["songs"]
    assert entry["title"] == "Полночь" and entry["versions"][0]["name"] == "create_1.mp3"
    [stems] = entry["stems"]
    assert stems["parts"] == "minus" and stems["version"] == "create_1.mp3"
    url = stems["files"][0]["url"]
    assert desk.get(url, headers=auth).content == b"ID3voc"

    # избранное и плейлисты сайта -- в программе; звёздочку можно поставить оттуда
    client.post("/api/me/playlists", data={"data": json.dumps([{"id": "abcd", "name": "Концерт",
                                                                "items": [{"job": song, "file": "create_1.mp3"}]}])})
    lib = desk.get("/api/app/library", headers=auth).json()
    assert lib["playlists"] == [{"id": "abcd", "name": "Концерт", "items": [{"job": song, "file": "create_1.mp3"}]}]
    assert desk.post(f"/api/job/{song}/favorite", data={"on": "true"}, headers=auth).json()["fav"] is True
    assert desk.get("/api/app/library", headers=auth).json()["songs"][0]["fav"] is True

    # токеном -- только читать: ни оплатить, ни удалить, ни узнать аккаунт
    assert desk.get("/api/me", headers=auth).json().get("email") in (None, "")
    assert desk.delete(f"/api/studio/{song}", headers=auth).status_code in (403, 404)
    assert st.job(song) is not None

    # «Отключить все программы» -- токен больше не работает
    assert client.post("/api/app/revoke").json()["removed"] == 1
    assert desk.get("/api/app/library", headers=auth).status_code == 401
