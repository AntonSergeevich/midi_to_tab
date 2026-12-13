"""Письмо владельцу о новом обращении (в том числе отзыве о бете программы)."""


def test_new_ticket_mails_admins(monkeypatch, tmp_path):
    monkeypatch.setenv("MIDI2TAB_DATA", str(tmp_path / "data"))
    import sys
    for name in [m for m in sys.modules if m.startswith("web.")]:
        del sys.modules[name]
    from fastapi.testclient import TestClient
    import web.app as app_module

    sent = []
    monkeypatch.setattr(app_module.mailer, "available", lambda: (True, ""))
    monkeypatch.setattr(app_module.mailer, "send", lambda to, subject, body: sent.append((to, subject, body)))

    class Now:  # письмо уходит в фоне -- для проверки сразу
        def __init__(self, target, daemon=None):
            self.target = target

        def start(self):
            self.target()
    monkeypatch.setattr(app_module.threading, "Thread", Now)

    with TestClient(app_module.app) as client:
        # нет администраторов с почтой -- писать некому, обращение всё равно принято
        r = client.post("/api/support", data={"topic": "idea", "body": "просто идея", "email": "a@b.ru"})
        assert r.status_code == 200 and sent == []

        admin = app_module.storage.ensure_user(None)
        app_module.storage.set_flags(admin.id, is_admin=True)
        with app_module.storage._connect() as conn:
            conn.execute("UPDATE users SET email = ? WHERE id = ?", ("owner@naslux.ru", admin.id))
        monkeypatch.setenv("SUPPORT_NOTIFY_EMAIL", "second@naslux.ru")
        r = client.post("/api/support", data={"topic": "idea", "body": "[NASLUX Stage бета] педаль не ловит",
                                              "email": "fan@b.ru"})
        assert r.status_code == 200
        assert sorted(to for to, _, _ in sent) == ["owner@naslux.ru", "second@naslux.ru"]
        to, subject, body = sent[0]
        assert "отзыв о программе" in subject and "педаль не ловит" in body and "fan@b.ru" in body
