"""
ToonChat relay admin, on the server only (no web page: nothing extra exposed).

    docker compose exec toonchat-relay python admin.py list
    docker compose exec toonchat-relay python admin.py delete TC-XXXX-XXXX [...]
    docker compose exec toonchat-relay python admin.py purge      # inactive users now

delete removes a user, its waiting messages (to and from it) and its own blocks, as the
automatic clean-up does after USER_TTL_DAYS. A Toon that is still running registers again
on its next inbox poll, with the same id: delete is for ids that are really gone.
"""

from __future__ import annotations

import sqlite3
import sys
import time

import app as srv


def main(argv: list[str]) -> int:
    if len(argv) < 2 or argv[1] not in ("list", "delete", "purge"):
        print(__doc__)
        return 2
    srv.init_db(srv.DB_PATH)
    conn = sqlite3.connect(srv.DB_PATH, timeout=10)
    now = int(time.time())
    if argv[1] == "list":
        rows = conn.execute(
            "SELECT id, nickname, discoverable, last_seen, "
            "(SELECT COUNT(*) FROM messages m WHERE m.recipient_id = users.id) "
            "FROM users ORDER BY last_seen DESC"
        ).fetchall()
        print(f"{'id':14} {'seen':>10} {'waiting':>7}  nickname")
        for uid, nick, disc, seen, waiting in rows:
            ago = now - seen
            age = f"{ago // 86400}d ago" if ago >= 86400 else f"{ago // 3600}h ago"
            print(f"{uid:14} {age:>10} {waiting:>7}  {nick if disc else ''}")
        print(f"{len(rows)} users; removed after {srv.USER_TTL_S // 86400} days unseen")
        return 0
    if argv[1] == "purge":
        n = srv.purge_inactive(conn, force=True)
        conn.commit()
        print(f"removed {n} inactive users")
        return 0
    rc = 0
    for uid in argv[2:]:
        if not srv.ID_RE.match(uid):
            print(f"{uid}: not a TC id")
            rc = 1
            continue
        if not conn.execute("SELECT 1 FROM users WHERE id = ?", (uid,)).fetchone():
            print(f"{uid}: not registered")
            rc = 1
            continue
        srv.delete_user(conn, uid)
        print(f"{uid}: deleted")
    conn.commit()
    return rc


if __name__ == "__main__":
    sys.exit(main(sys.argv))
