# iCloud（文件）与 App Store 排查进度与问题梳理

日期：2026-12-17  
分支：`feat/icloud-appstore-port`（PR #1，已合并上游 `upstream/main` `17a04c8`）

---

## 一、当前代码提交进度

| 提交 | 说明 | 状态 |
| --- | --- | --- |
| `030b71c` | 合并上游 `upstream/main`（`17a04c8`）到 `feat/icloud-appstore-port` | 已合并 |
| `defcd72` | 修复 `O_PATH` fd 属性/锁、FileProvider 相关兼容及 `sapd` / 商店诊断基线 | 已推送（上次测试 APK 所用版本） |
| `38bd5a6` | [`tools/sapd/src/httpc.rs`](../tools/sapd/src/httpc.rs)：支持 HTTP/1.1 `Transfer-Encoding: chunked` 解码 | 已验证并提交（待随本次推送触发新 APK 构建） |
| `fb6be8a` | [`kernel/bsd_misc.cpp`](../kernel/bsd_misc.cpp)、[`guest/store/`](../guest/store/)：默认关闭 `IOPOL_TYPE_VFS_MATERIALIZE_DATALESS_FILES` 自动物化，补全 `com.apple.CloudDocs.iCloudDriveFileProvider` 注入匹配 | 已验证并提交（待随本次推送触发新 APK 构建） |

### 本地已通过的验证

- `tools/sapd`：`scripts/build-sapd.sh host && (cd tools/sapd && cargo test)` -> 26 passed, 0 failed, 3 ignored。
- `ikernel` 与宿主单元测试：`scripts/build.sh`、`tests/host/storetest.cpp`（ASan + UBSan）、`scripts/test-host.sh build` -> 全部通过（`storetest: all ok`、`triagelogtest: all ok`）。

---

## 二、问题 1：App Store 卡在“正在加载” / “无法连接，无法加载页面，请重试”

### 1. 已定位并修复的原因（`38bd5a6`，上一版测试 APK 尚未包含）

实机 `sapd.log`、`store_console.log` 与 `appstore_diag.log` 显示：

1. `sapd` 访问 `https://s.mzstatic.com/sap/setupCert.plist` 时，旧版 [`httpc.rs`](../tools/sapd/src/httpc.rs) 报错：
   `chunked responses are not supported (Apple answers with Content-Length)`。
2. 由于 `setupCert.plist` 拉取失败，`sapd` 预热无法完成，`appstored` 与 `accountsd` 每次请求签名均收到 `sapd /sign async unavailable (http=503)`。
3. 签名缺失（`sig=0(inj=0)`）导致 `MZPurchaseDaap`（`/iap/databases/201/update`、`/purchase/databases/101/update`）返回服务端 HTTP `500`（`AMSErrorDomain:301`）。

提交 `38bd5a6` 已为 `httpc.rs` 补全 HTTP/1.1 `Transfer-Encoding: chunked` 解码（含 chunk size、extensions、trailer 与单元测试），待本次推送构建出新 APK 后实机验证。

### 2. 待在新 APK 上继续排查的点

实机日志里同时存在账号/会话层错误：

- `accountsd`：`auth_native select mode=mac-pet raw=mac-pet errno=2`
- `appstored`：`AMSAuth[0] done ... active_acct=1 active_dsid=10845596798 err=AMSErrorDomain:100`
- `amsengagementd`：`sf-api-token-service.itunes.apple.com/apiToken -> http=401`（`AMSErrorDomain:301`）、`amp-api.media.apple.com/v1/engagement/hk/engagement-data -> http=403`（`AMSErrorDomain:306`）

**判断**：`sapd` 预热失败会连带影响部分请求签名，但也可能存在合并上游或容器/账号状态变化导致的认证票据失效（`errno=2` / `mac-pet` 缺失）。需先使用包含 `38bd5a6` 的新 APK 实机跑一轮 `sapd.log` + `store_console.log`，确认 `sapd` 是否恢复 `200` 正常出签，以及页面“无法连接”是否随之消失或仍需单独处理登录态/网络请求。

---

## 三、问题 2：“文件 -> iCloud 云盘”无法显示内容

### 1. 已修复部分（`fb6be8a`，上一版测试 APK 尚未包含）

1. **`bird` 启动断言失败**：`bird` 要求进程默认的 `getiopolicy_np(IOPOL_TYPE_VFS_MATERIALIZE_DATALESS_FILES, IOPOL_SCOPE_PROCESS)` 等于 `IOPOL_MATERIALIZE_DATALESS_FILES_OFF` (`1`)。此前 `ikernel` 未设该默认策略，现已在 [`kernel/bsd_misc.cpp`](../kernel/bsd_misc.cpp) 的 `B_iopolicysys` 中对未设置的状态默认返回 `1`，并在 [`tests/guest/bootfixes.c`](../tests/guest/bootfixes.c) 补充回归检查。
2. **FileProvider 扩展进程名未命中注入白名单**：实际扩展二进制名为 `com.apple.CloudDocs.iCloudDriveFileProvider`，此前 [`guest/store/idroid-inject.conf`](../guest/store/idroid-inject.conf) 与 [`guest/store/store_logic.h`](../guest/store/store_logic.h) 仅匹配 `iCloudDriveFileProvider`，已补齐精确匹配。

### 2. 当前核心阻塞（已精确定位触发链路，待补抓 `usermanagerd` 启动溯源后修复）

根据实机完整系统调用与 Mach IPC 抓包（`fp_ext_summary.txt`、`fp_pid238_detail.txt`、`fp_7003_detail.txt`、`fp_voucher_200.txt`、`fp_237_ports.txt`、`fp_237_vouchers.txt`、`rb_persona_trace.txt`），`fileproviderd` 与 `com.apple.CloudDocs.iCloudDriveFileProvider` 崩溃循环的完整链路已确认如下：

1. **崩溃表象**：
   - `com.apple.CloudDocs.iCloudDriveFileProvider[238:7003]` 打印：
     `[ERROR] Non matching personas for the extension <FPXExtensionContext:... domain:(null)> (FEEDEEEE-DDDD-CCCC-BBBB-5555000001F5, expect FEEDEEEE-DDDD-CCCC-BBBB-0000000001F5)`
     随后 `exit(1)`（`status 0x100`）。
   - `fileproviderd[237]` 收到 `NSFileProviderInternalErrorDomain Code=18`，打印：
     `Exiting fileproviderd because personas seem to have changed since it started`
     并退出重启，形成死循环。
2. **底层 persona ID 冲突（`200` vs `1000`）**：
   - `ikernel` 在 [`kernel/bsd_misc.cpp`](../kernel/bsd_misc.cpp) 中初始化了 personal persona `1000`（`PERSONA_DEFAULT=5`，UUID `FEEDEEEE-DDDD-CCCC-BBBB-0000000001F5`）和 `1001`（`systemproxy`）；[`proc::persona_of_pid`](../kernel/proc.cpp) 对未显式指定 persona 的进程默认返回 `1000`。
   - 但在实际运行时，系统中同时存在内核 ID **`200`（`0xc8`）** 对应 UUID **`FEEDEEEE-DDDD-CCCC-BBBB-5555000001F5`**：
     - `usermanagerd` 日志显示其为 `PID 73` 采纳了 `FEEDEEEE-DDDD-CCCC-BBBB-5555000001F5 (200)`，并且多个守护进程（`pid 81`、`217`、`230`、`233`）调用 `replacePersonaMachPortVoucher` 时 `usermanagerd` 均记录来访携带 `voucher persona 200`。
     - `fileproviderd[237]` 自身通过 `kBankCreate` 和 `usermanagerd` 换取的 voucher（`0x5803`、`0x5f03`、`0xa003`）查询 `BANK_PERSONA_ID` 均为 `1000`（`0xe8 0x03`），但它同时经由外部 XPC 消息（`0x9f03`、`0x2703`）及 workloop 线程（`[6973]` 对 `0x3d03` 调用 `bsdthread_ctl(0x100, 0, 0x3d03, 0x2)`）采纳并持有了 `BANK_PERSONA_ID = 200`（`0xc8`）的 Mach voucher（`runningboardd` 同样同时收到 `200` 与 `1000` 两类 voucher）。
   - `fileproviderd[237]` 调用 `beginRequestWithDomain:alternateContentsDictionary:...` 请求 `com.apple.CloudDocs.iCloudDriveFileProvider[238]` 时，该 `BSNSXPCMessage` 的 Mach 消息头携带了 `msgh_voucher_port = 0x3d03`。
   - 扩展进程 `[238:7003]` 通过 `persona(0x6)`（`PIDINFO`）拿到自身进程的 `1000`（`...0000000001F5`），又通过 `MIG_mach_voucher_attr_command`（`5403`，`BANK_PERSONA_ID = 3`）查询收到的 `0x3d03` 得到 **`200`**（`c8 00 00 00`，映射为 `...5555000001F5`），两者不一致导致直接退出。

### 3. 下一步需要确认的关键点

`ikernel` 中唯一创建 `Kobj::kVoucher` 且写入 `persona` 的位置在 [`kernel/mach.cpp`](../kernel/mach.cpp) 的 `M_host_create_mach_voucher_trap`（`kBankCreate` 取 `persona_of_pid`，`kModifyPersona` 由用户态直接传入）。要按真实 XNU/固件语义做出干净修复（而非无依据地强行改写 voucher 值），需补抓一次含 **`usermanagerd` 启动期** 的 `ikernel` 日志，确认：

1. `usermanagerd` 启动初始化时究竟对 `persona(ALLOC/PALLOC/FIND/FIND_BY_TYPE)` 传了什么参数，导致 `200`（`FEEDEEEE-DDDD-CCCC-BBBB-5555000001F5`）被创建/关联；
2. 为什么客户端（包括 `fileproviderd`、`bird` 等）在调用 `replacePersonaMachPortVoucher` 之前会持有或向 `usermanagerd` 传递 `voucher persona 200`。

---

## 四、下一次实机测试与抓包操作指南

> [!NOTE]
> 配置 `files/ikernel.args` 时请注意：[Kernel.java](../app/src/dev/idroid/panel/Kernel.java) 按行读取 `files/ikernel.args`，每一非空行就是一个独立的 `argv` 参数（标志与值必须拆成两行）；在 PowerShell 中传给 `adb shell` 建议用 here-string 配合 `tee`，避免引号/转义错乱；同时不要在 `--only` 中包含 `launchd` 配合 `--guest-env OS_ACTIVITY_DT_MODE=1`。

### 1. 先清理追踪参数、用新 APK 正常复测 App Store 与文件

```powershell
adb shell "run-as dev.idroid.panel rm -f files/ikernel.args"
```

重启 iDroid，分别测试：

1. 打开 **App Store**，观察页面是否恢复加载、尝试登录或下载；
2. 打开 **文件 -> iCloud 云盘**，观察是否仍报 `Code=18` 或有新变化；
3. 导出新日志检查 `sapd.log`、`store_console.log`、`appstore_diag.log`：

```powershell
New-Item -ItemType Directory -Force idroid_logs | Out-Null
adb shell "run-as dev.idroid.panel cat files/sapd.log" | Set-Content idroid_logs\sapd.log -Encoding utf8
adb shell "run-as dev.idroid.panel cat files/root/private/var/tmp/store_console.log" | Set-Content idroid_logs\store_console.log -Encoding utf8
adb shell "run-as dev.idroid.panel cat files/root/private/var/tmp/appstore_diag.log" | Set-Content idroid_logs\appstore_diag.log -Encoding utf8
```

### 2. 抓包定位 `usermanagerd` 创建/使用 persona `200`（若 iCloud 仍报 `Non matching personas`）

```powershell
@'
--log
trap,load,missing
--only
usermanagerd,fileproviderd,runningboardd
--guest-env
OS_ACTIVITY_DT_MODE=1
'@ -replace "`r","" | adb shell "run-as dev.idroid.panel tee files/ikernel.args"
```

验证文件内容应为逐行 6 行（不要出现粘连的 `n`）：

```powershell
adb shell "run-as dev.idroid.panel cat files/ikernel.args"
```

重启动进入桌面并点一次“文件 -> iCloud 云盘”后拉取 `ikernel.log` 并提取核心行上传：

```powershell
adb shell "run-as dev.idroid.panel cat files/ikernel.log" | Set-Content idroid_logs\um_trace.log -Encoding utf8
@(
  "=== persona / voucher / posix_spawn in usermanagerd ==="
  (Select-String -Path idroid_logs\um_trace.log -Pattern 'persona|host_create_mach_voucher|5555000001F5|0000000001F5|replacePersonaMachPortVoucher|Adopting persona|persona alloc|200|c8 00 00 00' | Select-Object -First 300 | ForEach-Object { $_.Line })
) | Set-Content idroid_logs\um_persona_summary.txt -Encoding utf8
```

测完记得清理 `files/ikernel.args` 以恢复正常性能：

```powershell
adb shell "run-as dev.idroid.panel rm -f files/ikernel.args"
```
