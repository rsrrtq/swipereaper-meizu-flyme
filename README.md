# SwipeReaper 魅族 Flyme 适配版

在 **魅族 Flyme** 手机上让 [SwipeReaper](https://github.com/CyberNova2333/swipereaper) 正确识别
「划掉最近任务卡片」事件并自动强停对应应用。

> **本仓库是第三方适配。** 上游项目为
> [CyberNova2333/swipereaper](https://github.com/CyberNova2333/swipereaper)，
> 本适配基于上游 **v1.2.1**，沿用其原有署名与授权条款，未修改 `LICENSE`、
> `LICENSE-ADDITIONAL-TERMS-*.md` 与 `ASSETS_LICENSES.md` 中的声明。

## 背景

上游守护进程 `swipereaperd` 只识别 AOSP 的最近任务移除事件序列：

```
am_finish_activity: [userId,token,taskId,component,remove-task]      <- 标记「用户划卡请求」
am_destroy_activity: [userId,token,taskId,component,finish-imm:remove-task]
wm_task_removed: [taskId,removeAppToken: last token]                 <- 清理，daemon 会删除任务映射
wm_task_removed: [taskId,remove-task]                               <- 确认移除
```

Flyme 实际发出的序列不同（在真机 event log 中确认）：

```
am_finish_activity: [userId,token,taskId,component,clear-task-index]  <- 原因串不同
am_destroy_activity: [userId,token,taskId,component,finish-imm]
wm_task_removed: [taskId,removeAppToken: last token]
wm_task_removed: [taskId,removeTask]                                 <- 原因串不同
```

两个问题叠加，导致原版在 Flyme 上完全不工作（守护进程日志里只有
`Ignoring non-swipe task removal`，`stopCount` 恒为 0）：

1. `clear-task-index` 不被识别，daemon 从未收到「用户划卡请求」标记；
2. `removeTask` 走「非划卡移除」分支时会**先删除任务映射**，随后真正的移除事件
   报 `Task #N removed (reason=...) but no package mapped`，无法强停。

关闭最近任务界面（非划卡）时 Flyme 发出的是 `am_finish_activity ... app-request`，
该场景必须保持不被误判，因此不能简单地全局放行 `removeTask`。

## 适配方案

在 daemon 与系统 `logcat` 之间插入一个事件转换中间层，**不修改上游的判定逻辑**。

### 1. 事件转换中间层 `bin/srlogcat`

按 daemon 原始参数启动真正的 `/system/bin/logcat` 并逐行转发输出，仅做两处
**按任务号关联**的改写：

| 原始事件 | 改写为 | 条件 |
| :--- | :--- | :--- |
| `am_finish_activity` / `wm_finish_activity` 的原因 `clear-task-index` | `remove-task` | 该事件本身即划卡 |
| `wm_task_removed` 的原因 `removeTask` | `remove-task` | 同一任务号此前出现过 `clear-task-index` |

第二处改写依赖第一处打下的任务号标记（20 秒有效），因此只有真正被划掉的卡片会被翻译。
`app-request`、`removeAppToken: last token` 等事件原样透传，daemon 依旧忽略它们。

源码：[`adapt/srlogcat.c`](adapt/srlogcat.c)

### 2. 守护进程二进制

`bin/swipereaperd` 中 `/system/bin/logcat` 路径常量（18 字节）被等长替换为
`/data/adb/srlogcat`，**仅改动 10 个字节**，其余内容与上游 v1.2.1 完全一致。

补丁脚本：[`adapt/patch-swipereaperd.py`](adapt/patch-swipereaperd.py)

### 3. 启动同步 `lib/common.sh`

`sr_start_daemon_bg()` 在拉起守护进程前，把模块内的 `bin/srlogcat` 同步到
`/data/adb/srlogcat`，并修正属主、权限与 SELinux 标签
（`u:object_r:system_file:s0`），保证重启手机后中间层依然可用。

## 安装

在 Magisk / KernelSU / APatch 中直接刷入本仓库 Releases 提供的
`SwipeReaper-v1.2.1-meizu-flyme.zip`，然后重启手机即可。

也可以只替换设备上的三个文件并重启守护进程：

```sh
# 模块目录
/data/adb/modules/swipereaper/bin/swipereaperd   # 打补丁后的守护进程
/data/adb/modules/swipereaper/bin/srlogcat       # 事件转换中间层
/data/adb/modules/swipereaper/lib/common.sh      # 启动前同步中间层

# 同步中间层并重启
cp /data/adb/modules/swipereaper/bin/srlogcat /data/adb/srlogcat
chmod 755 /data/adb/srlogcat && chown root:root /data/adb/srlogcat
chcon u:object_r:system_file:s0 /data/adb/srlogcat
/data/adb/modules/swipereaper/control.sh restart-daemon
```

> 刷入前请先在 Root 管理器中**停用或卸载**原有的 SwipeReaper 模块，
> 避免两个模块同时运行。

## 自行构建

适配中间层需要 Android NDK（API 27 / Android 8.1，aarch64，动态链接）：

```sh
git clone https://github.com/rsrrtq/swipereaper-meizu-flyme.git
cd swipereaper-meizu-flyme

# 1) 构建中间层（产物写入 bin/srlogcat）
NDK_BIN=/path/to/ndk/toolchains/llvm/prebuilt/linux-x86_64/bin \
    ./adapt/build-srlogcat.sh

# 2) 对上游守护进程打补丁（从上游 v1.2.1 发行包取出 bin/swipereaperd）
python3 adapt/patch-swipereaperd.py bin/swipereaperd
```

## 真机验证结果

测试环境：魅族 Note 8（M1822），Flyme 7.1.6.1EU，Android 8.1.0（SDK 27），arm64，Magisk 30.7。

| 场景 | 预期 | 实际 |
| :--- | :--- | :--- |
| 划掉应用卡片 | 强停该应用 | `Scheduled force-stop` → `Force-stopped <pkg>`，`history.tsv` 写入记录，`stopCount` 递增 |
| 打开最近任务后返回桌面 | 不强停 | 应用进程存活，`stopCount` 不变，仅有 `Ignoring non-swipe` 记录 |
| 白名单应用被划掉 | 跳过 | `Skipped <pkg>: whitelisted` |
| Magisk 等核心应用被划掉 | 跳过 | `Skipped com.topjohnwu.magisk: core-protected` |
| 重启手机后 | 适配仍生效 | `srlogcat` → `logcat` 进程链正常，划卡再次成功强停 |

关键日志（`/data/adb/swipereaper/swipereaper.log`）：

```
[DEBUG] Scheduled force-stop for io.github.mangi.eta (task #423, user 0, delay=800ms, reason=remove-task)
[DEBUG] Ignoring non-swipe task removal task #423 reason=removeAppToken: last token
[INFO]  Force-stopped io.github.mangi.eta (task #423, user 0, reason=remove-task)
```

## 校验和

```
400f22a43f6335eef3b5fa9806744b89c17b5dd5f0f68d0e6cd0ddc8443801f8  SwipeReaper-v1.2.1-meizu-flyme.zip
```

## 目录结构

```
bin/swipereaperd        上游 v1.2.1 守护进程，仅 logcat 路径常量被等长替换
bin/srlogcat            Flyme 事件转换中间层（aarch64）
lib/common.sh           上游文件，追加了启动前同步中间层的逻辑
adapt/srlogcat.c        中间层源码
adapt/build-srlogcat.sh 中间层构建脚本
adapt/patch-swipereaperd.py  守护进程补丁脚本
webroot/                上游 MD3 WebUI
licenses/               上游发行包内的第三方许可文件
```

## 回退

原版模块文件可从上游 v1.2.1 发行包恢复，或使用备份：

```sh
cp /data/adb/swipereaper/adapt_backup/swipereaperd.orig \
   /data/adb/modules/swipereaper/bin/swipereaperd
chmod 755 /data/adb/modules/swipereaper/bin/swipereaperd
/data/adb/modules/swipereaper/control.sh restart-daemon
```

## 授权

上游项目采用 **GNU AGPL-3.0-only** 并附额外条款
（`LICENSE-ADDITIONAL-TERMS-zh-CN.md` / `LICENSE-ADDITIONAL-TERMS-en.md`）。

本仓库为第三方修改版本，未更改其中的署名与来源声明。二次分发时请保留
`LICENSE`、`LICENSE-ADDITIONAL-TERMS-*.md` 与 `ASSETS_LICENSES.md`，
并说明实际采用的是上游 **v1.2.1** 及本次 Flyme 适配改动。

**上游仓库：** <https://github.com/CyberNova2333/swipereaper>