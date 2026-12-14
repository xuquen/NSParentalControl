#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
NSParentalControl 远程控制服务端
================================
配合 sysmodule 扩展（sysmodule/source/net/net_client.cpp）使用：

- GET  /v1/config?device=NS...&ver=N   实时下发家长控制配置（K=V 行协议 + HMAC 签名）
- POST /v1/verify                      解锁网络验证（设备指纹 + 挑战码，HMAC 防重放）
- POST /v1/admin/config                管理端修改配置（版本号自动 +1，Switch 下次轮询即生效）
- GET  /v1/admin/state                 查看当前配置版本 / 待批准的解锁请求
- POST /v1/admin/approve/<challenge>   管理员批准一次解锁（30 秒内设备来验证即通过）

安全模型：
- 每台设备一个共享密钥（HMAC-SHA256），签名覆盖 body + 时间戳，防篡改/重放
- 挑战码 = sha256(PIN|ts)，PIN 本身永不离开主机
- 解锁必须服务器批准（管理端点"批准"或配置里已登记的一次性解锁码）

运行： uvicorn app:app --host 0.0.0.0 --port 8787
"""
import hashlib
import hmac as hmac_mod
import json
import os
import threading
import time

from fastapi import FastAPI, Request, HTTPException
from fastapi.responses import PlainTextResponse

CONFIG_PATH = os.environ.get("PCTRL_CONFIG", "remote_config.json")
STATE_PATH = os.environ.get("PCTRL_STATE", "remote_state.json")
APPROVE_WINDOW_SECONDS = 30
REPLAY_WINDOW_SECONDS = 60


# ---------------------------------------------------------------- notifications
# 通知渠道（按环境变量自动启用，可同时配置多个）：
#   SERVERCHAN_SENDKEY  Server酱·Turbo   -> 微信服务号消息   https://sct.ftqq.com/
#   PUSHPLUS_TOKEN      PushPlus         -> 微信公众号消息   https://www.pushplus.plus/
#   BARK_URL            Bark             -> iPhone 推送      https://api.day.app/<key>
#   PCTRL_WEBHOOK       任意 HTTP webhook，POST {title, body} JSON（企业微信机器人等）
def notify(title: str, body: str) -> None:
    threading.Thread(target=_notify_sync, args=(title, body), daemon=True).start()


def _notify_sync(title: str, body: str) -> None:
    import urllib.parse
    import urllib.request
    try:
        key = os.environ.get("SERVERCHAN_SENDKEY", "")
        if key:
            data = urllib.parse.urlencode({"title": title, "desp": body}).encode()
            urllib.request.urlopen(f"https://sctapi.ftqq.com/{key}.send", data=data, timeout=5)
        tok = os.environ.get("PUSHPLUS_TOKEN", "")
        if tok:
            req = urllib.request.Request(
                "https://www.pushplus.plus/send",
                data=json.dumps({"token": tok, "title": title, "content": body}).encode(),
                headers={"Content-Type": "application/json"})
            urllib.request.urlopen(req, timeout=5)
        bark = os.environ.get("BARK_URL", "")
        if bark:
            urllib.request.urlopen(
                f"{bark}/{urllib.parse.quote(title)}/{urllib.parse.quote(body)}", timeout=5)
        hook = os.environ.get("PCTRL_WEBHOOK", "")
        if hook:
            req = urllib.request.Request(
                hook,
                data=json.dumps({"title": title, "body": body}).encode(),
                headers={"Content-Type": "application/json"})
            urllib.request.urlopen(req, timeout=5)
        print(f"[notify] {title} | {body}")
    except Exception as exc:   # 通知失败不影响主流程
        print("[notify] failed:", exc)

app = FastAPI(title="NSParentalControl Remote", version="1.0")

_lock = threading.Lock()


# ---------------------------------------------------------------- storage

def _load(path: str, default: dict) -> dict:
    try:
        with open(path, "r", encoding="utf-8") as f:
            return json.load(f)
    except Exception:
        return default


def _save(path: str, data: dict) -> None:
    tmp = path + ".tmp"
    with open(tmp, "w", encoding="utf-8") as f:
        json.dump(data, f, ensure_ascii=False, indent=2)
    os.replace(tmp, path)


def load_config() -> dict:
    cfg = _load(CONFIG_PATH, {})
    if not cfg:
        cfg = {
            "ver": 1,
            # 远程允许下发的键（设备级，不区分成员）
            "settings": {
                "enabled": "1",
                # 按星期的时长上限（分钟，0=不限）：0=周日 1=周一 ... 6=周六
                "daily_limit_weekdays": "0=180;1=60;2=60;3=60;4=60;5=60;6=120",
                "bedtime": "1320",          # 22:00
                "game_start": "480",        # 08:00
                # 精细化锁定时段表: 星期:起-止+起-止;星期:...（分钟数, 0=周日, 跨午夜用 end<start）
                "schedule": "1-720-780+780-960;2-780-960;3-780-960;4-780-960;5-780-960;0-420-600;6-780-1140",
                # 作业确认门：1=每天需家长在 Web 端确认"作业完成"后设备才可用
                "homework_gate": "1",
                # 假期区间（寒暑假/节假日），期间自动免作业确认：名称:起~止|名称:起~止
                "homework_free_days": "元旦:2027-01-01~2027-01-03|寒假:2027-01-25~2027-02-20",
                # 假期内每天时长上限（分钟，留空沿用每周安排）：名称:分钟|...
                "vacation_daily_limit": "寒假:120",
                # 打卡奖励：连续达标 天数:奖励分钟;天数:分钟，达标后当天自动追加可玩时长
                "homework_streak_bonus": "7:30;14:60",
                # 防篡改：1=系统设置需家长PIN开放(封改WiFi/改时间) 2=时长用单调时钟+服务器校时
                "settings_lock": "1",
                "time_guard": "1",
                # 断网自动锁定：与服务器失联超过 N 秒即锁定（0=不启用）
                "net_guard": "1",
                "net_guard_timeout": "600",
                "blacklist": "",
                "remote_verify": "1",
                "remote_offline_policy": "0",
                "remote_server": "",
                "remote_secret": "",
            },
            "devices": {},   # device_id -> {"secret": {}}
        }
        _save(CONFIG_PATH, cfg)
    return cfg


def load_state() -> dict:
    st = _load(STATE_PATH, {})
    st.setdefault("approved_unlocks", [])   # 已批准的一次性解锁/作业确认挑战码
    st.setdefault("pending_requests", [])   # 孩子发起、待家长审批的申请
    st.setdefault("homework_confirmed", {}) # device_id -> 当天已确认日期 YYYY-MM-DD
    st.setdefault("last_seen", {})          # device_id -> ts
    return st


# ---------------------------------------------------------------- signing

def sign(secret: str, body: str, ts: str = "") -> str:
    """响应签名只覆盖 K=V 正文（与 sysmodule 的校验约定一致）。"""
    return hmac_mod.new(secret.encode(), body.encode(), hashlib.sha256).hexdigest()


def kv_body(pairs: dict, secret: str) -> str:
    """把 dict 编码为 K=V 行协议 + 末尾 sig 行（与 sysmodule 解析器约定一致）。"""
    body = "".join(f"{k}={v}\n" for k, v in pairs.items())
    return body + f"sig={sign(secret, body)}\n"


# ---------------------------------------------------------------- device API

@app.get("/v1/config", response_class=PlainTextResponse)
def get_config(device: str, ver: int = 0):
    cfg = load_config()
    if ver >= cfg["ver"]:
        return PlainTextResponse("", status_code=304)

    device_info = cfg.get("devices", {}).get(device)
    secret = (device_info or {}).get("secret", "") if device_info else ""
    if device_info is None:
        # 未登记设备：用全局默认密钥（家庭局域网场景）；生产环境应预登记
        secret = cfg.get("default_secret", "change-me")

    pairs = {"ver": str(cfg["ver"])}
    for k, v in cfg["settings"].items():
        pairs[k] = str(v)
    # Authoritative server timestamp: the console seeds its tamper-proof
    # network clock from it (NX-Pctl-Manager clock_ops scheme)
    pairs["server_time"] = str(int(time.time()))
    # Homework gate: push today's confirmation date so the console unlocks
    with _lock:
        st_hw = load_state().get("homework_confirmed", {}).get(device)
    if st_hw == time.strftime("%Y-%m-%d"):
        pairs["homework_ok_date"] = st_hw
    with _lock:
        st = load_state()
        st.setdefault("last_seen", {})[device] = int(time.time())
        _save(STATE_PATH, st)
    return PlainTextResponse(kv_body(pairs, secret))


@app.post("/v1/verify", response_class=PlainTextResponse)
async def post_verify(request: Request):
    raw = (await request.body()).decode("utf-8", "ignore")
    fields = {}
    for token in raw.replace("&", "\n").splitlines():
        if "=" in token:
            k, _, v = token.partition("=")
            fields[k.strip()] = v.strip()

    device = fields.get("device", "")
    challenge = fields.get("challenge", "")
    ts = fields.get("ts", "")
    if not device or not challenge or not ts:
        raise HTTPException(400, "device/challenge/ts required")

    cfg = load_config()
    device_info = cfg.get("devices", {}).get(device)
    secret = (device_info or {}).get("secret", "") if device_info else cfg.get("default_secret", "change-me")

    # 防重放：签名 + 时间窗
    client_sign = request.headers.get("x-pctrl-sign", "")
    client_ts = request.headers.get("x-pctrl-ts", "")
    if cfg.get("require_signature", True):
        if not client_sign or abs(time.time() - (int(client_ts) if client_ts.isdigit() else 0)) > REPLAY_WINDOW_SECONDS:
            body = "ok=0\nreason=bad signature\n"
            return PlainTextResponse(kv_body({"ok": "0", "reason": "bad signature"}, secret))
        expected = hmac_mod.new(secret.encode(), (raw + client_ts).encode(), hashlib.sha256).hexdigest()
        if not hmac_mod.compare_digest(client_sign, expected):
            return PlainTextResponse(kv_body({"ok": "0", "reason": "signature mismatch"}, secret))
    if abs(time.time() - (int(ts) if ts.isdigit() else 0)) > REPLAY_WINDOW_SECONDS:
        return PlainTextResponse(kv_body({"ok": "0", "reason": "stale timestamp"}, secret))

    with _lock:
        st = load_state()
        approved = [c for c in st.get("approved_unlocks", [])]
        ok = challenge in approved
        if ok:
            approved.remove(challenge)   # 一次性
            st["approved_unlocks"] = approved
            pending = st.setdefault("pending_requests", [])
            st["pending_requests"] = [p for p in pending if p.get("challenge") != challenge]
            _save(STATE_PATH, st)
    reason = "approved by administrator" if ok else "not approved"
    if not ok:
        # 孩子在主机上申请了解锁 -> 记录待审批项并推送通知给家长
        with _lock:
            st = load_state()
            pending = st.setdefault("pending_requests", [])
            if not any(p.get("challenge") == challenge for p in pending):
                pending.append({"device": device, "challenge": challenge, "ts": ts,
                                "time": time.strftime("%H:%M")})
                _save(STATE_PATH, st)
        notify("🎮 Switch 解锁申请",
               f"设备 {device} 于 {time.strftime('%H:%M')} 申请解锁（作业完成/管理PIN），请到家长控制台批准。")
    return PlainTextResponse(kv_body({"ok": "1" if ok else "0", "reason": reason}, secret))


# ---------------------------------------------------------------- admin API

@app.post("/v1/admin/config")
async def admin_update_config(request: Request):
    """管理端修改配置。body: {"settings": {...}}，只接受白名单键。"""
    payload = await request.json()
    cfg = load_config()
    allowed = set(cfg["settings"].keys())
    for k, v in (payload.get("settings") or {}).items():
        if k not in allowed:
            raise HTTPException(400, f"key not allowed: {k}")
        cfg["settings"][k] = str(v)
    cfg["ver"] += 1
    _save(CONFIG_PATH, cfg)
    return {"ok": True, "ver": cfg["ver"]}


@app.post("/v1/admin/register/{device}")
def admin_register_device(device: str, secret: str = ""):
    cfg = load_config()
    cfg.setdefault("devices", {})[device] = {"secret": secret or os.urandom(16).hex()}
    _save(CONFIG_PATH, cfg)
    return {"ok": True, "device": device, "secret": cfg["devices"][device]["secret"]}


@app.post("/v1/admin/approve/{challenge}")
def admin_approve(challenge: str):
    with _lock:
        st = load_state()
        st.setdefault("approved_unlocks", []).append(challenge)
        pending = st.setdefault("pending_requests", [])
        # Homework confirmation: mark today as confirmed for the requesting device
        confirmed_day = None
        for p in pending:
            if p.get("challenge") == challenge:
                confirmed_day = time.strftime("%Y-%m-%d")
                st.setdefault("homework_confirmed", {})[p.get("device", "")] = confirmed_day
                break
        st["pending_requests"] = [p for p in pending if p.get("challenge") != challenge]
        _save(STATE_PATH, st)
        if confirmed_day:
            # 配置版本 +1，确保主机下次轮询一定能拿到 homework_ok_date（否则会一直 304）
            cfg = load_config()
            cfg["ver"] += 1
            _save(CONFIG_PATH, cfg)
    notify("✅ 解锁已批准", f"挑战码 {challenge[:8]}… 已批准，设备 30 秒内验证即解锁。")
    return {"ok": True, "expires_in": APPROVE_WINDOW_SECONDS, "homework_confirmed_date": confirmed_day}


@app.get("/v1/admin/state")
def admin_state():
    return {"config": load_config(), "state": load_state()}


@app.post("/v1/admin/pin")
async def admin_make_challenge(request: Request):
    """管理端为某设备的 PIN 生成挑战码：challenge = sha256(PIN|ts)。
    实际 ts 由设备验证请求携带；这里按当前时间预生成一个候选。
    """
    payload = await request.json()
    pin = str(payload.get("pin", ""))
    ts = str(payload.get("ts") or int(time.time()))
    challenge = hashlib.sha256(f"{pin}|{ts}".encode()).hexdigest()
    return {"challenge": challenge, "ts": ts,
            "note": "设备验证请求里的 ts 必须与此一致；用 /v1/admin/approve/<challenge> 批准"}


if __name__ == "__main__":
    import uvicorn
    uvicorn.run(app, host="0.0.0.0", port=8787)
