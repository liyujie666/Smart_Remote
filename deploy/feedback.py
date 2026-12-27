#!/usr/bin/env python3
"""Read the local Smart Remote Hub inbox. No network or database writes."""
import argparse
import contextlib
import datetime
import json
import pathlib
import sqlite3
import unicodedata


def read_rows(path, after, limit):
    uri = path.resolve().as_uri() + "?mode=ro"
    with contextlib.closing(sqlite3.connect(uri, uri=True, timeout=3)) as db:
        db.execute("PRAGMA query_only = ON")
        db.execute("PRAGMA trusted_schema = OFF")
        if not db.execute("SELECT 1 FROM sqlite_master WHERE type='table' AND name='feedback'").fetchone():
            raise SystemExit("此账号库尚未启用反馈。请确认服务已升级，并检查数据库路径。")
        # The default shows the most recent entries. --after walks forward without gaps.
        order = "DESC" if after is None else "ASC"
        for number, when, user, device, kind, text in db.execute(
                "SELECT id,created_ms,user,substr(device,-8),kind,text FROM feedback "
                "WHERE id > ? ORDER BY id " + order + " LIMIT ?", (after or 0, limit)):
            yield dict(id=number, time=datetime.datetime.fromtimestamp(
                when / 1000, datetime.timezone.utc).astimezone().isoformat(timespec="seconds"),
                user=user, device_suffix=device, kind=kind, text=text)


def display(value):
    # Escape control and directional characters from untrusted text on terminals.
    return "".join(c if unicodedata.category(c) not in ("Cc", "Cf", "Zl", "Zp")
                   else ascii(c)[1:-1] for c in value)


def main():
    parser = argparse.ArgumentParser(description="只读查看 Smart Remote 意见反馈，默认显示最新 20 条。")
    parser.add_argument("--db", type=pathlib.Path, default=pathlib.Path("/var/lib/smartremote/accounts.sqlite3"),
                        help="账号服务使用的 accounts.sqlite3 路径")
    parser.add_argument("--limit", type=int, default=20, help="最多显示 1–500 条")
    parser.add_argument("--after", type=int, help="只查看指定编号之后的反馈，按编号递增")
    parser.add_argument("--json", action="store_true", help="每行输出一条 JSON")
    args = parser.parse_args()
    if not 1 <= args.limit <= 500 or (args.after is not None and args.after < 0):
        parser.error("请检查 --limit 和 --after。")
    labels = {"issue": "使用问题", "suggestion": "功能建议", "other": "其他"}
    found = False
    try:
        for row in read_rows(args.db, args.after, args.limit):
            found = True
            if args.json:
                print(json.dumps(row))
            else:
                print("#{}  {}  {}  账号 {}  设备尾号 {}".format(
                    row["id"], row["time"], labels.get(row["kind"], "其他"),
                    display(row["user"]), display(row["device_suffix"])))
                for line in row["text"].splitlines():
                    print("  " + display(line))
        if not args.json and not found:
            print("暂无反馈。")
    except (OSError, sqlite3.Error) as error:
        raise SystemExit(f"无法读取反馈，请检查数据库路径和访问权限。{error}") from None


if __name__ == "__main__":
    main()
