from web import desktop_release as dr


def _rel(tag, exe=True, **kw):
    assets = [{"name": "NASLUX-Stage.exe", "browser_download_url": f"https://x/{tag}.exe",
               "size": 123, "digest": "sha256:abc"}] if exe else []
    return {"tag_name": tag, "assets": assets, "body": "что нового", **kw}


def test_pick_newest_stage_release_with_exe():
    got = dr.pick([_rel("stage-v0.5.0"), _rel("stage-v0.10.0"), _rel("stage-v0.11.0", exe=False),
                   _rel("v9.0.0"), _rel("stage-v1.0.0", draft=True)])
    assert got == {"version": "0.10.0", "url": "https://x/stage-v0.10.0.exe", "size": 123,
                   "sha256": "abc", "notes": "что нового"}
    assert dr.pick([]) is None


def test_latest_caches_and_survives_github_failure(monkeypatch):
    monkeypatch.setattr(dr, "_cache", {"at": 0.0, "value": None})
    calls = []

    def fetch():
        calls.append(1)
        return [_rel("stage-v0.5.0")]
    assert dr.latest(fetch)["version"] == "0.5.0"
    assert dr.latest(fetch)["version"] == "0.5.0"
    assert len(calls) == 1
    dr._cache["at"] = 0

    def broken():
        raise OSError("нет сети")
    assert dr.latest(broken)["version"] == "0.5.0"


def test_endpoints(monkeypatch):
    from fastapi.testclient import TestClient
    from web import app as app_module
    monkeypatch.setattr(dr, "latest", lambda: {"version": "0.5.0", "url": "https://x/a.exe",
                                               "size": 1, "sha256": "", "notes": ""})
    client = TestClient(app_module.app)
    assert client.get("/api/desktop/latest").json()["version"] == "0.5.0"
    r = client.get("/desktop/download", follow_redirects=False)
    assert r.status_code == 302 and r.headers["location"] == "https://x/a.exe"
    monkeypatch.setattr(dr, "latest", lambda: None)
    assert client.get("/api/desktop/latest").status_code == 503
