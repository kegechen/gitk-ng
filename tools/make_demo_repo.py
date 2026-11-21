"""Builds a small demo repository (a made-up weather CLI) for the README screenshots:
a few authors, feature branches merged with --no-ff, tags, a remote, work in progress.

    python tools/make_demo_repo.py <empty or missing dir>
"""
import os
import subprocess
import sys

AUTHORS = {
    "lin": ("Lin Chen", "lin@example.com"),
    "alex": ("Alex Kim", "alex@example.com"),
    "mia": ("Mia Wang", "mia@example.com"),
    "sam": ("Sam Liu", "sam@example.com"),
}

repo = os.path.abspath(sys.argv[1])
origin = repo + "-origin.git"
os.makedirs(repo, exist_ok=True)
if os.listdir(repo):
    sys.exit(f"{repo} is not empty")


def git(*args, env=None, cwd=repo):
    return subprocess.run(["git", *args], cwd=cwd, env=env, check=True, capture_output=True, text=True).stdout.strip()


def write(files):
    for path, text in files.items():
        full = os.path.join(repo, path)
        if text is None:
            os.remove(full)
            continue
        os.makedirs(os.path.dirname(full), exist_ok=True)
        with open(full, "w", encoding="utf-8", newline="\n") as f:
            f.write(text.lstrip("\n"))


def commit(msg, who, when, files=None, merge=None):
    name, mail = AUTHORS[who]
    env = dict(os.environ, GIT_AUTHOR_NAME=name, GIT_AUTHOR_EMAIL=mail, GIT_COMMITTER_NAME=name,
               GIT_COMMITTER_EMAIL=mail, GIT_AUTHOR_DATE=when, GIT_COMMITTER_DATE=when)
    if merge:
        git("merge", "--no-ff", "-q", "-m", msg, merge, env=env)
        return
    write(files or {})
    git("add", "-A")
    git("commit", "-q", "-m", msg, env=env)


git("init", "-q", "-b", "main")
git("config", "core.autocrlf", "false")

CLI_V1 = '''
"""weather: the forecast in your terminal."""
import argparse

from weather.api import current


def main(argv=None):
    p = argparse.ArgumentParser(prog="weather")
    p.add_argument("city")
    args = p.parse_args(argv)
    w = current(args.city)
    print(f"{args.city}: {w['temp']}°C, {w['text']}")
'''

API_V1 = '''
import json
import urllib.request

BASE = "https://api.example.com/v1"


def current(city):
    with urllib.request.urlopen(f"{BASE}/now?city={city}") as r:
        return json.load(r)
'''

commit("初始化项目结构", "lin", "2026-09-01T10:12:00+08:00", {
    "README.md": "# weather\n\n在终端里查看天气预报。\n",
    "pyproject.toml": '[project]\nname = "weather"\nversion = "0.1.0"\nrequires-python = ">=3.9"\n',
    "weather/__init__.py": "",
    "weather/cli.py": CLI_V1,
    "weather/api.py": API_V1,
})
commit("docs: 补充安装和用法说明", "mia", "2026-09-02T15:40:00+08:00", {
    "README.md": "# weather\n\n在终端里查看天气预报。\n\n## 安装\n\n    pip install weather\n\n## 用法\n\n    weather 北京\n",
})
commit("feat(api): 请求失败时自动重试三次", "alex", "2026-09-04T11:05:00+08:00", {
    "weather/api.py": '''
import json
import time
import urllib.request

BASE = "https://api.example.com/v1"


def with_retry(fn, tries=3, delay=0.5):
    for i in range(tries):
        try:
            return fn()
        except OSError:
            if i == tries - 1:
                raise
            time.sleep(delay * (i + 1))


def current(city):
    def get():
        with urllib.request.urlopen(f"{BASE}/now?city={city}") as r:
            return json.load(r)
    return with_retry(get)
''',
})
git("tag", "-a", "v0.1.0", "-m", "v0.1.0")

# ---- feature/forecast (Lin) and fix/units (Sam), in parallel
git("checkout", "-q", "-b", "feature/forecast")
commit("feat: 新增 forecast() 获取未来几天的预报", "lin", "2026-09-08T09:30:00+08:00", {
    "weather/api.py": open(os.path.join(repo, "weather/api.py"), encoding="utf-8").read() + '''

def forecast(city, days=3):
    def get():
        with urllib.request.urlopen(f"{BASE}/daily?city={city}&days={days}") as r:
            return json.load(r)["daily"]
    return with_retry(get)
''',
})
git("checkout", "-q", "main")
git("checkout", "-q", "-b", "fix/units")
commit("fix: 华氏度换算结果四舍五入到一位小数", "sam", "2026-09-09T14:20:00+08:00", {
    "weather/format.py": '''
def fahrenheit(c):
    return round(c * 9 / 5 + 32, 1)


def temp(c, unit="C"):
    return f"{c}°C" if unit == "C" else f"{fahrenheit(c)}°F"
''',
})
git("checkout", "-q", "feature/forecast")
commit("feat(cli): 支持 --days 参数查看未来几天预报", "lin", "2026-09-10T16:45:00+08:00", {
    "weather/cli.py": '''
"""weather: the forecast in your terminal."""
import argparse

from weather.api import current, forecast


def main(argv=None):
    p = argparse.ArgumentParser(prog="weather")
    p.add_argument("city")
    p.add_argument("--days", type=int, default=0, help="未来几天的预报（最多 7 天）")
    args = p.parse_args(argv)
    if args.days:
        for d in forecast(args.city, min(args.days, 7)):
            print(f"{d['date']}  {d['min']}~{d['max']}°C  {d['text']}")
        return
    w = current(args.city)
    print(f"{args.city}: {w['temp']}°C, {w['text']}")
''',
})
git("checkout", "-q", "main")
commit("Merge branch 'fix/units'", "alex", "2026-09-11T10:00:00+08:00", merge="fix/units")
commit("test: 为 format.temp 添加单元测试", "sam", "2026-09-12T11:30:00+08:00", {
    "tests/test_format.py": '''
from weather.format import fahrenheit, temp


def test_fahrenheit():
    assert fahrenheit(0) == 32
    assert fahrenheit(36.6) == 97.9


def test_temp():
    assert temp(21) == "21°C"
    assert temp(21, "F") == "69.8°F"
''',
})
commit("Merge branch 'feature/forecast'", "alex", "2026-09-15T09:20:00+08:00", merge="feature/forecast")
commit("chore: 发布 v0.2.0", "lin", "2026-09-16T17:00:00+08:00", {
    "pyproject.toml": '[project]\nname = "weather"\nversion = "0.2.0"\nrequires-python = ">=3.9"\n',
})
git("tag", "-a", "v0.2.0", "-m", "v0.2.0")

# ---- feature/cache (Mia)
git("checkout", "-q", "-b", "feature/cache")
commit("perf(cache): 十分钟内的重复查询直接读本地缓存", "mia", "2026-10-08T10:10:00+08:00", {
    "weather/cache.py": '''
import json
import os
import time

DIR = os.path.join(os.path.expanduser("~"), ".cache", "weather")
TTL = 600  # 秒


def load(key):
    path = os.path.join(DIR, key + ".json")
    try:
        if time.time() - os.path.getmtime(path) < TTL:
            with open(path, encoding="utf-8") as f:
                return json.load(f)
    except OSError:
        pass
    return None


def save(key, value):
    os.makedirs(DIR, exist_ok=True)
    with open(os.path.join(DIR, key + ".json"), "w", encoding="utf-8") as f:
        json.dump(value, f, ensure_ascii=False)
''',
})
git("checkout", "-q", "main")
commit("fix: 修正跨时区时日期显示错一天", "sam", "2026-10-10T13:50:00+08:00", {
    "weather/format.py": '''
from datetime import datetime, timezone


def fahrenheit(c):
    return round(c * 9 / 5 + 32, 1)


def temp(c, unit="C"):
    return f"{c}°C" if unit == "C" else f"{fahrenheit(c)}°F"


def day(ts, tz=None):
    """The local date of a UTC timestamp: the day of the city, not of the machine."""
    return datetime.fromtimestamp(ts, tz or timezone.utc).strftime("%m-%d %a")
''',
})
git("checkout", "-q", "feature/cache")
commit("feat(cache): current() 和 forecast() 接入缓存", "mia", "2026-10-14T15:25:00+08:00", {
    "weather/api.py": open(os.path.join(repo, "weather/api.py"), encoding="utf-8").read().replace(
        "import urllib.request\n", "import urllib.request\n\nfrom weather import cache\n", 1).replace(
        '''def current(city):
    def get():
        with urllib.request.urlopen(f"{BASE}/now?city={city}") as r:
            return json.load(r)
    return with_retry(get)''', '''def cached(key, fn):
    hit = cache.load(key)
    if hit is not None:
        return hit
    value = fn()
    cache.save(key, value)
    return value


def current(city):
    def get():
        with urllib.request.urlopen(f"{BASE}/now?city={city}") as r:
            return json.load(r)
    return cached(f"now-{city}", lambda: with_retry(get))'''),
})
commit("feat(cli): 新增 --no-cache 强制刷新", "mia", "2026-10-20T11:00:00+08:00", {
    "weather/cli.py": open(os.path.join(repo, "weather/cli.py"), encoding="utf-8").read().replace(
        '    p.add_argument("--days"', '    p.add_argument("--no-cache", action="store_true", help="忽略缓存，重新请求")\n    p.add_argument("--days"', 1),
})
git("checkout", "-q", "main")
commit("refactor(cli): 输出统一走 format 模块", "alex", "2026-10-22T10:40:00+08:00", {
    "weather/cli.py": open(os.path.join(repo, "weather/cli.py"), encoding="utf-8").read().replace(
        "from weather.api import current, forecast\n", "from weather import format as fmt\nfrom weather.api import current, forecast\n", 1).replace(
        "print(f\"{args.city}: {w['temp']}°C, {w['text']}\")", "print(f\"{args.city}: {fmt.temp(w['temp'])}, {w['text']}\")"),
})
commit("Merge branch 'feature/cache'", "lin", "2026-10-28T09:15:00+08:00", merge="feature/cache")
commit("docs: 说明缓存目录和 --no-cache", "mia", "2026-11-03T14:00:00+08:00", {
    "README.md": open(os.path.join(repo, "README.md"), encoding="utf-8").read()
    + "\n## 缓存\n\n十分钟内的重复查询读取 `~/.cache/weather`，加 `--no-cache` 强制刷新。\n",
})

# ---- the remote: main and the merged branches are pushed
git("init", "-q", "--bare", origin, cwd=os.path.dirname(repo))
git("remote", "add", "origin", origin)
git("push", "-q", "origin", "main", "feature/cache", "--tags")
git("fetch", "-q", "origin")
git("branch", "-q", "-u", "origin/main", "main")

# ---- work in progress, on top
git("checkout", "-q", "-b", "feature/alerts")
commit("feat: 新增 alerts 子命令显示气象预警", "alex", "2026-11-12T16:30:00+08:00", {
    "weather/alerts.py": '''
from weather.api import BASE, with_retry
import json
import urllib.request

LEVELS = {"blue": "蓝色", "yellow": "黄色", "orange": "橙色", "red": "红色"}


def alerts(city):
    def get():
        with urllib.request.urlopen(f"{BASE}/alerts?city={city}") as r:
            return json.load(r)["alerts"]
    return [f"[{LEVELS.get(a['level'], a['level'])}预警] {a['title']}" for a in with_retry(get)]
''',
})
git("checkout", "-q", "main")
commit("fix(api): 城市名包含空格时正确转义", "sam", "2026-11-14T10:20:00+08:00", {
    "weather/api.py": open(os.path.join(repo, "weather/api.py"), encoding="utf-8").read().replace(
        "import urllib.request\n", "import urllib.parse\nimport urllib.request\n", 1).replace(
        'f"{BASE}/now?city={city}"', 'f"{BASE}/now?city={urllib.parse.quote(city)}"'),
})
commit("feat(cli): --unit F 用华氏度显示", "lin", "2026-11-18T15:10:00+08:00", {
    "weather/cli.py": open(os.path.join(repo, "weather/cli.py"), encoding="utf-8").read().replace(
        '    p.add_argument("--days"', '    p.add_argument("--unit", choices=["C", "F"], default="C")\n    p.add_argument("--days"', 1).replace(
        "fmt.temp(w['temp'])", "fmt.temp(w['temp'], args.unit)"),
})
write({"weather/cli.py": open(os.path.join(repo, "weather/cli.py"), encoding="utf-8").read() + "\n\nif __name__ == \"__main__\":\n    main()\n"})
print(repo)
