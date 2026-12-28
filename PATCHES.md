# tdPatch 补丁与验收

## TDLib 1.8.71 / layer 237

在 layer 234 的 p5 上合入上游 `c6174a257`（layer 236）及七份已审阅的增量补丁。
`telegram_api.tl` 和普通、匿名连接头升级到 237，`td_api.tl` 与 C 导出表保持不变。
原生版本号仍为 `1.8.71`，下游须用同一提交生成绑定并核对 `commit_hash`。

- 开启 `x_tgdirector_no_message_replay` 时，已提交的消息与加群请求不自动重发，恢复日志中的待发消息标为结果未确认。Bot 邀请仅以肯定的批次回执为成功依据。
- 保留服务端 `SIM_BIND_REQUIRED` 错误。上述选项开启时，SIM 受限更新会阻止后续消息投递，解除限制后只允许新的提交。
- 设备注册由 `DeviceTokenManager` 统一控制重试。每个账号按推送类型记录最近一次明确遭 `TOKEN_*` 拒绝的令牌指纹，重启后仍拒绝相同令牌。

## TDLib 1.8.71 / layer 234 迁移记录

完整同步上游官方 `v1.8.71` 封版提交 `b04fce43724cbbe58646f8a1966bb8fc9c3c2a6d`（较此前 `1b9efe84d` 补齐 71 个同版本关闭态、Actor 清理、数据库解析及握手性能优化修复），保留 Bot 私聊邀请请求和受邀端服务消息。
`test/check_patch_delta.py` 以这次上游提交为基线，逐行核对 p5 的 32 个生产文件的本地补丁。
限流分类、会话调度、更新过滤与投递、请求响应、网络统计及多平台可控生命周期/移动应用验证仍由 `test-patches` 回归覆盖。
`Layer234Header` 检查正常和匿名连接头，`ClientFingerprintAndCompression` 另通过真实 Td 初始化检查正常连接头。

原生库的 `getOption("version")` 应返回 `1.8.71`，`getOption("commit_hash")` 应返回本次构建的 tdPatch 完整提交 SHA。
Go 绑定从同一个 tdPatch 提交生成。构建和测试命令见下文的本地验收。

## layer 233 迁移记录

- 旧上游：`d1085f9cebc5a62379991ae1652673954f229c1f`，TDLib 1.8.67 / layer 229。
- 旧补丁基线：`401e262ed`。
- 新上游：`c8828d50f5eac2fc7089ce1089d7ce9095c61b5e`，TDLib 1.8.70 / layer 233。

同步上游协议与配套实现，不另外为下游接入钱包、Widget、社区等业务功能。
原生库和 go-tdlib 必须成套更新，不能只修改 layer 常量或单独替换动态库。

## 补丁迁移

| 行为 | 升级处理 |
|---|---|
| 不追加 application_version 的 TDLib 后缀 | 保留 Td 参数处理补丁 |
| 出站随机 padding | 保留 RawConnection 强制开关及 Transport 的 Desktop 分布 |
| 出站不使用 gzip | 保留 NetQueryCreator 补丁 |
| PFS 恒开、临时密钥 86400 秒、不发送 dropTempAuthKeys | 保留 Dispatcher / Session 补丁 |
| 主会话 30/45/60 秒 ping，媒体会话仅首次 ping | 保留 SessionConnection 补丁 |
| 空闲媒体连接不忙循环；缺失 pong 仍关闭 | 保留 SessionConnection 与 Session 调度保护 |
| 导入缺少 my_id 的会话后重放初始化；关闭期间禁止重放 | 保留 AuthManager 补丁 |
| FLOOD_WAIT 与 SLOWMODE_WAIT 范围不丢失 | 保留 RetryAfter、Global、NetQueryDelayer；错误分类迁至 MessageQueryManager |

旧 `MessagesManager::after_get_difference` 中 Archive 未读数重算及其
`CHECK(list != nullptr)` 已被上游 `6a7cd24b6` 整段删除，并加上授权条件。
对应的本地空指针保护随死代码退役，不复活旧重算路径。
这不替代 AuthManager 的导入初始化与关闭保护。

## TGDirector 原生侧优化

本轮只调整对外更新投递和网络统计初始化，不裁剪 schema、业务 Manager、服务器更新处理或后台刷新。

- `Td::send_update` 在回调投递和 JSON 编码前，丢弃 TGDirector `updateHub` 原有黑名单中的
  22 类更新：文件进度、聊天动作、在线状态、部分贴纸列表、主题配色和动态浏览更新。
  消息、动态发布结果、授权、连接、冻结及已读更新仍正常投递。请求响应走 `send_result`，
  不受更新过滤影响；例如下载请求返回的 `file` 仍保留。
- 初始化时先预设 `disable_network_statistics=true`，再处理预授权 `setOption`，最后决定是否
  创建 `NetStatsManager`。因此无需 TGDirector 新增设置流程，新库与已有库都默认不创建统计 Manager。
  显式排在 `setTdlibParameters` 前的 `setOption(false)` 可以为本次 client 恢复统计；这个覆盖
  不跨 client 生效，下次打开同一数据库仍先预设为 true。初始化后改选项不会动态重建统计 Manager。
- 更新过滤是此 fork 的固定行为，不是通用 TDLib 的完整更新契约。未来下游消费这些更新时，
  必须同步调整原生过滤与行为测试；现有 Go 侧过滤保留，兼容尚未升级的原生库。
- 通过 `td_get_main_session_snapshot` / `ClientManager::get_main_session_snapshot` 向宿主同步暴露
  已授权客户端当前内存中的主会话快照（`main_dc_id`、`is_test_dc`、`my_id`、`auth_key`），不改
  `td_api.tl`、不走日志与磁盘，避免客户端运行期间外部再次打开 `td.binlog` 引发 Windows 共享冲突。

## 每 client 不可变登录平台与有界可取消主会话快照（Spec #1 / Ticket #2）

- 新增每 client 创建期不可变 `LoginPlatform`（`Native=0` / `Android=1` / `Ios=2`）：
  - 通过 `ClientManager::create_client_id(LoginPlatform)` 与导出 C 符号 `td_create_client_id_with_platform(int)`（同步加入 `tdclientjson_export_list`）绑定至该 client 的 `Td::Options` → `Global`，整个生命周期只读不可变，不写入 `config_pmc`，不依赖 `api_id`、设备字符串或宿主机编译宏猜测平台；非法值返回 `0`。
  - 默认 `create_client_id()` / `td_create_client_id()` 保持 `Native`，不改变既有调用方行为。
  - `getOption("login_platform")` 只读返回 `"native"` / `"android"` / `"ios"`；`setOption("login_platform", ...)` 返回 `400 "Option can't be set"`。
  - `SendCodeHelper` 按运行时每 client `LoginPlatform` 解析 `auth.sentCodeTypeFirebaseSms` 与构造 `auth.requestFirebaseSms`：`Android` / `Ios` 遇到不匹配或未知 Firebase 挑战时显式返回 400 错误，绝不在 Linux/macOS 上静默退化为普通 `Sms`；`Native` 保持上游编译期行为。
- 原生主会话快照改造为真正有界且可取消（`MainSessionSnapshotWaiter`）：
  - 新增 `ClientManager::{start,wait,cancel,discard}_main_session_snapshot` 及导出 C 符号 `td_start_main_session_snapshot`、`td_wait_main_session_snapshot`、`td_cancel_main_session_snapshot`（同步加入 `tdclientjson_export_list`），区分返回码：`0` 成功、`-1` 不可用/无效/已关闭、`-2` 未授权、`-3` 不支持、`-4` 超时、`-5` 已取消。
  - `wait` 基于 `std::condition_variable::wait_for` 真正有界，并发 `cancel` 通过整数请求 ID 查表唤醒且避免 UAF；超时/取消后标记 `abandoned`，晚到结果中的 256 字节 `auth_key` 立即清零丢弃。
  - 保留 `td_get_main_session_snapshot` 既有符号，默认改为 30000ms 有界等待。
- `test/patch_lifecycle.cpp` 纳入 `test-patches`，离线覆盖同进程多平台/身份/`utc_time_offset=0` 隔离与不可变性、首个 `MtprotoHeader` 校验、移动 Firebase 挑战不退化为 `Sms`、代理初始化失败不直连回退与重开 UTC 保护、以及有界快照端到端/超时/取消唤醒/晚到 256B 密钥清零。

## 运行时移动 application verification 与 Android Integrity 闭环（Spec #1 / Ticket #6）

- `NetQueryDispatcher` 与 `NetQueryVerifier` 解除 `#if TD_ANDROID` / `#if TD_DARWIN_IOS` 编译期硬门控，改为按每 client 不可变 `LoginPlatform` 运行时激活与分发（保持 `TD_TEST_VERIFICATION = 0` 且 `LoginPlatform::Native` 100% 维持原有编译期行为）：
  - `LoginPlatform::Android`（Linux 与 macOS 宿主均可用）：激活 `NetQueryVerifier`，仅拦截 `403 INTEGRITY_CHECK_CLASSIC_<project>_<hex>` 与 `403 RECAPTCHA_CHECK_...`（绝不拦截 `APNS_VERIFY_CHECK_`），对 `<project>` 校验正整数并对 `<hex>` 执行 `hex_decode` + 无填充 `base64url_encode` 发出 `updateApplicationVerificationRequired(verification_id, nonce, cloud_project_number)`；调用 `setApplicationVerificationToken(verification_id, token)` 时序列化 `invokeWithGooglePlayIntegrityPrefix(nonce, token)` 恢复挂起的原请求；空 token 返回 `Ok` 并以 `400 VERIFICATION_FAILED` 终止原请求；未知或重复 `verification_id` 返回 `400 Verification not found`；关闭期间由 `tear_down()` 以 `500 Request aborted` 清理挂起请求；`set_verification_token` 加锁保护 `stop_flag_` / `verifier_` 并发关闭。
  - `LoginPlatform::Ios`（Linux 与 macOS 宿主均可用）：激活 `NetQueryVerifier`，仅拦截 `403 APNS_VERIFY_CHECK_<nonce>` 与 `403 RECAPTCHA_CHECK_...`（绝不拦截 `INTEGRITY_CHECK_CLASSIC_`），以 `invokeWithApnsSecretPrefix` 恢复挂起请求。
  - `SendCodeHelper::request_firebase_sms` 对 `Android` / `Ios` 额外防御空 `token`（返回 `400 Token must be non-empty`），保留 Play Integrity 与 SafetyNet 独立分支绝不混用。
- `test/patch_android_integrity.cpp` 纳入 `test-patches`，离线验证 Android Firebase SMS 冻结向量、application Integrity 挂起/恢复与精确 `invokeWithGooglePlayIntegrityPrefix` 编码、空 token / 未知 ID / 畸形 403 / 关闭中断，以及同进程 `Android` / `Ios` / `Native` 平台隔离。

## iOS Firebase SMS 零替代防御与 APNS 验证离线覆盖（Spec #1 / Ticket #8）

- `SendCodeHelper` 在内存记录 `firebaseAuthenticationSettingsIos.device_token`（不改变 `SendCodeHelper.hpp` binlog 格式），在 `LoginPlatform::Ios` 下调用 `request_firebase_sms(token)` 时显式拒绝 `token == device_token`（返回 `400 "Device token must not be used as iOS push secret"`），作为原生层零替代铁律防线。
- `test/patch_ios_apns.cpp` 纳入 `test-patches`，在 Linux 与 macOS 上离线验证 iOS `firebaseAuthenticationSettingsIos`（`is_app_sandbox=false/true`）、`authenticationCodeTypeFirebaseIos`（保留 `receipt`/`push_timeout` 并自动补 `next_type=Sms`、错平台/缺 `receipt` 报错不退化）、`request_firebase_sms` 仅填充 `ios_push_secret` 并拒绝空串与 `device_token` 替代，以及 `403 APNS_VERIFY_CHECK_<nonce>` 挂起/恢复精确序列化 `invokeWithApnsSecretPrefix#0dae54f8`、空 token 中止（`400 VERIFICATION_FAILED`）、未知/重复 ID、畸形/非 UTF-8 nonce 与 `close()` 中止清理。

## 移动 reCAPTCHA 原请求恢复与边界加固（Spec #1 / Ticket #10）

- `NetQueryVerifier::check_recaptcha` 与 `set_verification_token` 进一步加固：
  - 除空串与非 UTF-8 外，空白 `action` 或空白 `recaptcha_key_id`（含缺失 `__`、空 `action`、空 `recaptcha_key_id`）均直接拒绝并返回 `400 "Invalid reCAPTCHA parameters"`，不发出 `updateApplicationRecaptchaVerificationRequired`。
  - `setApplicationVerificationToken(verification_id, token)` 显式拒绝非空但全空白的 `token`（返回 `400 "Invalid verification token"` 且不消费挂起请求），同时保留空串 `""` 中止原请求（`Ok` + 原请求 `400 "VERIFICATION_FAILED"`）、重复/未知 ID 返回 `400 "Verification not found"` 及 `close()` 触发 `500 "Request aborted"` 的契约。
- `test/patch_recaptcha.cpp` 纳入 `test-patches`，在 Linux 与 macOS 上离线验证 `LoginPlatform::Android` 与 `LoginPlatform::Ios` 的 `403 RECAPTCHA_CHECK_<action>__<recaptcha_key_id>`（含单下划线 `auth_login`）→ `updateApplicationRecaptchaVerificationRequired` → `setApplicationVerificationToken` → `invokeWithReCaptchaPrefix#adbb0f94` 原请求恢复、畸形/空白参数拒绝、空白 token 拒绝、空 token 中止、未知/重复 ID、`close()` 清理，以及同进程与 Play Integrity、APNS、`LoginPlatform::Native` 的严格隔离。

`test/patch_profile.cpp` 使用已确认的两个 Seam：`Td::send_update → TdCallback` 和
`Td::request → TdCallback`。测试覆盖全部 22 类过滤、关键更新与请求响应保留、关闭通知，
以及统计请求在初始化前排队、初始化后调用、显式覆盖和持久化 false 后重新打开的行为。
测试不连接 Telegram、不使用真实账号；这些结果不代表真实负载性能数据或 Windows 实机验收。

独立调度器测试必须清理线程本地状态：握手信号量保存线程本地 ActorId，销毁调度器后不能
让下一轮调度器复用它。重开测试等待 TdCallback 销毁后结束调度器，并清理线程本地状态。

本轮 macOS Release 构建通过，新增测试完成红→绿并连续运行 30 轮通过；源码审计通过，
Standards / Spec 独立审查均无发现。全量 CTest 重跑通过（两个目标，约 432 秒）。此前一次完整
运行在上游 `AtomicRead.simple2` 的 `StealingQueue.cpp:98` 失败；仅链接未改动 `tdutils` 的
`test-tdutils -f +AtomicRead_simple2` 单独运行 20 轮也失败 3 次，证明该不稳定测试不依赖本轮
TDLib 改动。本轮不修改该并发实现，也不把一次全量通过当作已修复此问题。

## 移动推送设备注册节流与错误收敛（DeviceTokenManager）

- `DeviceTokenManager` 在 `binlog_pmc` 中伴随 `device_token<type>` 额外记录最近成功同步时间戳 `device_token_sync_time<type>`（unix 秒，不改变 `TokenInfo` 二进制序列化格式）：
  - `start_up()` 仅在缺失时间戳或距上次成功同步 `>= 86400s`（24 小时）时才将 `Sync` 转为 `Reregister` 自动重注册，避免短时空闲下线重连高频重发 `account.registerDevice`；`auth.resetAuthorizations` 触发的 `reregister_device()` 仍立即生效。
  - `register_device()` 命中相同 token 且处于 `Sync` 时：未满 24h 本地幂等返回 `pushReceiverId`；已满 24h 直接转入 `Reregister` 复用既有 `encryption_key` 续注册。
  - 首次 `Register` 失败后改为本地清理 `device_token<type>` 与同步时间，**不再**转为 `Unregister` 发出 `account.unregisterDevice`（避免冻结或瞬态失败误删服务端既有绑定）。
  - `Reregister` 失败分类收敛：`400 TOKEN_*` 或服务端返回 `false` 时本地清理并停止（不发 `unregisterDevice`）；`406 FROZEN_*` / `401` / `403` / 其他 `400` 等永久错误立即停止本轮重试（消除 `clamp(0, 1, 3600)` 每秒死循环）；瞬态错误按 `60s / 120s / 240s` 有界指数退避且本轮最多重试 3 次。
- `test/patch_device_token.cpp` 纳入 `test-patches`，离线覆盖 24h 节流规则、错误分类及 Android FCM / iOS APNS 24h 内重开短路回归。

## 本地验收

```sh
python3 test/check_patch_delta.py
python3 test/test_check_patch_delta.py
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --target tdjson test-patches run_all_tests --parallel 3
ctest --test-dir build --output-on-failure
```

两项 Python 检查均可离线执行。`check_patch_delta.py` 要求完整的本仓库 Git 历史，先逐行核对
p5（`3dc1d05db`）的旧补丁，包括限流迁移、Archive 重算退役及更新过滤，再对照独立重放得到的
layer 237 完整 `td/` 子树和 C 导出表（含 5 个新增导出）。相对 p5 共变更 15 个生产文件。
审计分别检查已提交内容、暂存区和工作区，包括未被 Git 忽略的未跟踪文件。
`test_check_patch_delta.py` 用临时仓库验证 CRLF 检出和异常改动。
发布工作流在 Windows、macOS 执行源码审计及 `test-patches` 行为回归。

`test-patches` 使用合成数据：

- `Layer237Header` 验证正常与匿名连接头声明 237。
- `ClientFingerprintAndCompression`：通过真实 Td 初始化后读取连接头，验证版本字符串不加后缀；
  经 NetQueryCreator 检查多种长度的可压缩请求仍未压缩。初始化前设置 networkTypeNone。
- `DesktopPadding`：检查各 TL 对齐长度的 padding 边界及全部 16 档分布。
- `MainSessionPing`、`MediaSessionIdle`：真实 SessionConnection + 传输边界 fake，
  通过 TL ping/pong 与时间推进验证节奏、唤醒期限及媒体连接空闲关闭。
- `MissingPongClosesMain/Media`：无 pong 时不会因取消周期 ping 而漏关连接。
- `SendErrorKeepsWaitScope`、`RetryAfter_*`：等待预算转换后仍保留范围，进入新版错误处理后仍可解析。
- `TGDirectorUpdateDelivery`：完整过滤黑名单，保留关键更新、请求响应和关闭通知。
- `TGDirectorNetworkStatistics*`：默认禁用统计，允许本次预授权覆盖，重开时重新应用预设。

本次已分别临时恢复版本后缀、打开 gzip、移除媒体唤醒保护、恢复上游 padding、
抹掉等待范围，确认相应用例失败；恢复补丁后重新通过。
这些临时改动不进入交付。

### 仅源码验证项

以下项目由差异审计及独立审查确认补丁保留，本次**没有运行时覆盖**：

- Dispatcher 强制 PFS、临时密钥 86400 秒，以及不发送 dropTempAuthKeys。
  ping 测试用长期合成密钥且关闭 PFS，不能证明密钥交换行为。
- RawConnection 强制启用随机 padding；分布测试直接设置该开关，只覆盖 Transport 算法。
- 外层 `Session::loop` 的唤醒保护；行为测试只驱动 SessionConnection。
- 主会话 30 秒机会式 ping；现有测试覆盖 45 秒强制 ping、60 秒超时及媒体首次 ping。
- 成功联网后的导入初始化重放；关闭期间的事故路径另由下游离线测试覆盖。

独立 Standards 审查未发现问题；Spec 审查未发现具体实现错误，指出以上覆盖缺口。
这些项目不列入“运行时验证通过”，源码保真也不能排除上游交互变化。
Windows/macOS 发布工作流已配置审计及行为测试，但本次没有触发远程 CI。

## 下游配套验证

在 go-tdlib 中以本仓库已提交的 HEAD 生成：

```sh
make generate TD_DIR=/path/to/tdPatch
CGO_CFLAGS="-I/path/to/tdPatch" \
CGO_LDFLAGS="-Wl,-rpath,/path/to/tdPatch/build -L/path/to/tdPatch/build -ltdjson" \
go test ./...
```

绑定仓库的 `TestLinkedTDLibMatchesSchema` 实际调用原生库，核对 1.8.71 与生成时的
commit_hash，防止误测旧库。TGDirector 使用临时 Go workspace 引用本地新绑定进行编译、
TDLib 适配层回归及全量 Go 测试；不把本机路径写入其 go.mod。

TGDirector 现成的 `TestCloseWhileRestoringUnknownMyID` 用合成 auth key 与本机不可达代理，
覆盖关闭时 getUsers 回调触发崩溃的事故路径。成功登录后的初始化重放由源码审计守护，
本次不使用真实账号验证其联网成功路径。

## TDLib 1.8.70-p1 交付记录

本次不发布标签、远程版本或更新下游生产依赖锁定，不覆盖现有安装目录。
构建产物位于 `build/`；下游继续使用旧生产锁定，直到两平台产物与 Go 模块成套发布后切换。
本地 macOS 验证不等于 Windows 实机验证，也不证明服务端无法识别客户端指纹。
