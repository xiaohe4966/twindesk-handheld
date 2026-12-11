#!/usr/bin/env python3
"""通过掌机的 DarkOS Finder 接口把 TwinDesk 遥控端装到 TF 卡上。

用法：python3 deploy_to_handheld.py [设备地址] [备份后缀]
默认设备 http://192.168.2.50:8080
默认备份后缀 = 今天日期（YYYYMMDD）；同一天多次部署时给个不同后缀，
免得第二次把第一次的备份覆盖掉。
前提：先在仓库根目录跑过 deploy/build.sh 生成 deploy/tdh。
"""
import datetime
import json
import sys
import urllib.parse
import urllib.request

BASE = sys.argv[1] if len(sys.argv) > 1 else "http://192.168.2.50:8080"
STAMP = sys.argv[2] if len(sys.argv) > 2 else datetime.date.today().strftime("%Y%m%d")
HERE = __file__.rsplit("/", 1)[0]

CONFIG = {
    "device_id": "r36max2-tdh-0001",
    "device_name": "R36MAX2",
    "peer_ip": "",
    "peer_port": 47800,
    "peer_fp": "",
    "token": "",
    "peer_id": "",
    "peer_name": "",
}

ENTRY = (
    "\t<game>\n"
    "\t\t<path>./tdh.sh</path>\n"
    "\t\t<name>TwinDesk 遥控</name>\n"
    "\t\t<desc>摇杆当鼠标、按键当键盘，远程控制 Mac（TwinDesk）。</desc>\n"
    "\t\t<playcount>0</playcount>\n"
    "\t\t<lastplayed>20261210T000000</lastplayed>\n"
    "\t\t<gametime>0</gametime>\n"
    "\t</game>\n"
)


def api(path, data=None, method=None, raw=False):
    url = BASE + path
    body = None
    headers = {}
    if data is not None and not raw:
        body = json.dumps(data).encode()
        headers["Content-Type"] = "application/json"
    elif data is not None:
        body = data
        headers["Content-Type"] = "application/octet-stream"
    req = urllib.request.Request(url, data=body, headers=headers, method=method)
    with urllib.request.urlopen(req, timeout=120) as resp:
        payload = resp.read()
    try:
        return json.loads(payload.decode())
    except Exception:
        return payload


def q(path):
    return urllib.parse.quote(path)


def mkdir(path, name):
    out = api("/api/mkdir", {"path": path, "name": name}, method="POST")
    print("mkdir", path, name, out)
    return out


def upload_bytes(path, relpath, data):
    out = api(f"/api/upload?path={q(path)}&relpath={q(relpath)}", data, method="POST", raw=True)
    print("upload", relpath, len(data), out)


def upload(path, relpath, local):
    with open(local, "rb") as f:
        data = f.read()
    upload_bytes(path, relpath, data)


def read(path):
    return api("/api/read?path=" + q(path)).get("text", "")


def download(path):
    """取回文件原始字节；Finder 没有专门的下载接口时退回读文本。"""
    for ep in ("/api/download?path=", "/api/get?path="):
        try:
            with urllib.request.urlopen(BASE + ep + q(path), timeout=120) as resp:
                data = resp.read()
            if data:
                return data
        except Exception:
            pass
    text = read(path)
    return text.encode("utf-8") if text else b""


def backup(path, stamp):
    """覆盖之前先把原件留在同目录：<name>.bak_YYYYMMDD。已存在就不重复备份。"""
    parent, name = path.rsplit("/", 1)
    listing = api("/api/list?path=" + q(parent)).get("items", [])
    if not any(i["name"] == name for i in listing):
        return None
    bak = f"{name}.bak_{stamp}"
    if any(i["name"] == bak for i in listing):
        print(f"backup exists: {parent}/{bak}")
        return bak
    data = download(path)
    if not data:
        print(f"backup skipped (cannot read {path})")
        return None
    upload_bytes(parent, bak, data)
    print(f"backup {parent}/{bak} ({len(data)} bytes)")
    return bak


def write(path, text):
    out = api("/api/write", {"path": path, "text": text}, method="POST")
    print("write", path, out)


def ensure_dir(path, name):
    listing = api("/api/list?path=" + q(path)).get("items", [])
    if not any(i["name"] == name for i in listing):
        mkdir(path, name)


def main():
    stamp = STAMP
    ensure_dir("/ports", "tdh")
    # 覆盖前先在同目录留原件备份。
    backup("/ports/tdh/tdh", stamp)
    backup("/ports/tdh/tdh.sh", stamp)
    backup("/ports_scripts/tdh.sh", stamp)
    upload("/ports/tdh", "tdh", f"{HERE}/tdh")
    upload("/ports/tdh", "tdh.sh", f"{HERE}/tdh.sh")

    # config.json：只写一次，之后由程序在配对成功时自行更新（token 不能覆盖）。
    if not any(i["name"] == "config.json" for i in api("/api/list?path=" + q("/ports/tdh")).get("items", [])):
        write("/ports/tdh/config.json", json.dumps(CONFIG, indent=2))
    else:
        print("keep existing /ports/tdh/config.json")

    upload("/ports_scripts", "tdh.sh", f"{HERE}/tdh.sh")

    gamelist = read("/ports_scripts/gamelist.xml")
    if "tdh.sh" not in gamelist:
        write(f"/ports_scripts/gamelist.xml.bak_{stamp}", gamelist)
        idx = gamelist.rfind("</gameList>")
        write("/ports_scripts/gamelist.xml", gamelist[:idx] + ENTRY + gamelist[idx:])
    else:
        print("gamelist already has tdh.sh")

    for p in ("/ports/tdh", "/ports_scripts"):
        for item in api("/api/list?path=" + q(p)).get("items", []):
            if "tdh" in item["name"].lower() or "gamelist" in item["name"].lower():
                print(p, item["name"], item.get("size_h"))


if __name__ == "__main__":
    main()
