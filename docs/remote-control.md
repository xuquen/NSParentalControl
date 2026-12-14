# 远程控制扩展（解锁网络验证 + 实时配置下发 + 精细化锁定时间）

在原版 NSParentalControl（纯离线）基础上增加的三大能力。**本扩展完全向后兼容**：
不配置服务器时，一切行为与原版一致。

## 1. 精细化锁定时间（schedule）

原版只有每用户一个时间窗（最早开始 / 就寝）。扩展新增**每周计划表**：
每用户 × 每星期几 × 任意多段锁定时段。

### 存储与格式

新设置键 `schedule_users`（STRING，沿用 `uid=值;uid=值` 序列化约定）：

```
uid=星期:起-止+起-止;uid=星期:起-止
```

- `星期`：0=周日 … 6=周六
- `起`/`止`：自午夜的分钟数（0-1439），`起=止` 的段忽略，`起>止` 表示跨午夜
- 例：`3003=1-780-960+2-780-960+0-420-600;3004=5-1320-420`
  - 用户 3003：周一/周二 13:00-16:00 锁、周日 07:00-10:00 锁
  - 用户 3004：周五 22:00 锁到周六 07:00

### 判定规则（`core::isInsideScheduledLock`）

- 今天段 `[起, 止)`（起<止）命中即锁
- 昨天的跨午夜段（起>止）：今天 `时间 < 止` 的部分仍锁
- 时间比较与主循环一致，使用防篡改时间 `getAdjustedCurrentTime`；
  星期取自本地日历（`helpers::getWeekday`，新增）

### 与主流程的集成

`core::evaluatePlayRules` 新增末位参数 `scheduleLocked`（默认 false，旧调用点不变），
锁定时段与"限额用尽/窗外/黑名单"同级：**任一命中即封锁**。

## 2. 解锁网络验证（remote verify）

管理员 PIN 在本地校验通过后，若开启 `remote_verify`，sysmodule 还会向服务器请求批准：

```
POST <server>/v1/verify
body: device=<id>&challenge=<sha256(pin|ts)>&ts=<unix>
header: X-Pctrl-Ts: <unix> / X-Pctrl-Sign: HMAC-SHA256(secret, body+ts)
回答:   ok=1|0 + reason=<text> + sig=<HMAC>
```

- **PIN 本身永不离开主机**：只发送 `sha256(pin + 时间戳)` 挑战码
- 服务器端管理员先"批准"该挑战码（30 秒内生效），验证才通过；一次性消费
- 签名覆盖 body+时间戳，防篡改/防重放（60 秒窗口）
- 离线策略 `remote_offline_policy`：`0`=离线一律拒绝解锁（默认，最严格）；
  `1`=离线宽限放行

涉及文件：`sysmodule/source/net/net_client.cpp`（`verifyRemoteUnlock`）、
`sysmodule/source/service.cpp`（`verifyAdminPin` 尾部）。

## 3. 配置实时下发（remote config）

Monitor 主循环每次迭代调用 `net::syncConfig()`（内部限频：每 60 秒一次，
IPC `ForceConfigSync` 可强制立即同步）：

```
GET <server>/v1/config?device=<id>&ver=<本地已应用版本>
返回 304（无更新）或 200 + K=V 行协议
  ver=2
  daily_limit_users=3003=90;3004=60
  schedule_users=...
  ...
  sig=<HMAC(secret, 不含 sig 行的 body)>
```

- 版本号只增不减；`ver <= 本地版本` 时跳过
- **可远程下发的键白名单**（其余一律忽略）：`enabled`、`daily_limit_users`、
  `bedtime_users`、`game_start_users`、`schedule_users`、`blacklist`、
  `show_remaining_time`、`remote_verify`、`remote_offline_policy`、
  `remote_server`、`remote_secret`
- 应用后本地 `remote_config_ver` 更新；下一次 1 分钟循环即按新规则执行
- 服务端管理接口可随时改配置（版本自动 +1），Switch 端 ≤1 分钟内生效

## 4. 新增 IPC 命令

两处 `Command.hpp`（sysmodule 与 overlay）同步追加，顺序一致：

- `GetRemoteConfigState` — 返回 `ver=<v>;server=<on/off>;verify=<on/off>`
- `ForceConfigSync` — 立即同步，返回 1 表示有新配置被应用

sysmodule 侧 handler：`service.cpp::getRemoteConfigState / forceConfigSync`（见 `service.h`）。

## 5. 服务端

`server/app.py`（FastAPI 单文件）：

| 接口 | 说明 |
|---|---|
| `GET /v1/config?device=&ver=` | 配置下发（HMAC 签名、304 增量） |
| `POST /v1/verify` | 解锁验证（挑战码 + 批准列表） |
| `POST /v1/admin/config` | 修改配置（白名单校验，版本 +1） |
| `POST /v1/admin/approve/<challenge>` | 批准一次解锁（30 秒有效） |
| `POST /v1/admin/register/<device>` | 登记设备并生成密钥 |
| `GET /v1/admin/state` | 当前配置与状态 |

运行：`uvicorn app:app --host 0.0.0.0 --port 8787`（家庭局域网即可）。

## 6. 配置 Switch 端

设置数据库中写入（管理员面板暂未提供 UI，可先用服务端下发 `remote_server`/
`remote_secret` 之外的初始值，或在 SD 卡 `/config/parental_control/settings.bin`
调试工具中写入）：

- `remote_server` = `http://192.168.1.10:8787`（仅支持 http，LAN 内使用）
- `remote_secret` = 与服务端一致的共享密钥
- `remote_verify` = 1（开启解锁网络验证）
- `remote_offline_policy` = 0（离线拒绝解锁）

## 7. 安全边界（务必阅读）

- 本扩展使用**明文 HTTP**：设计用于家庭局域网（Switch ↔ 家用服务器）。
  跨公网使用请自行加 VPN（如 WireGuard）再指向内网地址。
- HMAC 防的是"篡改配置/伪造解锁"，不防"拿到密钥的人"。密钥只存在
  Switch 本地 settings 与服务器。
- 时钟篡改防护沿用原版防篡改时钟；星期数取自本地日历，极端场景下
  （改时钟跨星期）管理员可随时在服务端改配置覆盖。

## 8. 构建

- 主机测试（无需 Switch SDK）：`make -C tests`（tests/stub 提供 libnx 类型桩）
- 真机编译：需要 devkitA64（devkitpro.org 会屏蔽数据中心 IP，需住宅网络执行
  `scripts/setup-toolchain.sh`）；`sysmodule/Makefile` 的 SOURCES 已加入 `source/net`，
  mbedTLS（libnx 自带）用于 HMAC，无需额外依赖
- overlay 侧无需改动 UI：解锁验证在 sysmodule 内部完成，配置同步由后台轮询完成
