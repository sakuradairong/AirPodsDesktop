# AACP 上游协议与 Windows KMDF 设计核查

> 核查日期：2026-08-31
>
> 审查目标：AirPodsDesktop `cursor/librepods-aacp-integration-a590`，固定提交 [`4b564d9786b461dc48abc2716be17dba7cc3246f`](https://github.com/sakuradairong/AirPodsDesktop/commit/4b564d9786b461dc48abc2716be17dba7cc3246f)
>
> 范围：只核查 AAP/AACP wire bytes、会话握手、Windows Bluetooth profile driver、倒转 IOCTL、INF/签名与许可证；不替代完整 PR 代码审查。

## 0. 证据边界与快照

AACP/AAP 是 Apple 未公开的私有协议。本报告没有找到 Apple 官方 wire-format 文档。因此：

- packet bytes、PSM 和服务 UUID 的证据，来自实际开源实现，是“实现层一手证据”，不是 Apple 规范保证；跨机型、固件和 Windows 蓝牙栈的结论都应标记为**需真机验证**。
- Windows 驱动接口、PnP、BRB、KMDF 队列和签名要求，以 Microsoft Learn/WDK 官方文档为准。
- “推断”表示由目标源码和官方契约共同推出，但尚未在 Driver Verifier/真机上复现。

本次固定上游快照：

| 仓库 | 固定提交 | 许可证 | 主要证据 |
|---|---|---|---|
| LibrePods | [`b5a3eaee8fbe5a0c83c360bb0fdcd6705a59cc25`](https://github.com/kavishdevar/librepods/commit/b5a3eaee8fbe5a0c83c360bb0fdcd6705a59cc25) | GPL-3.0 | Linux/Android AACP packet 与会话实现 |
| librepods-windows | [`36b526e29ffea0892db5f90c03b1c72cf2c54c54`](https://github.com/ivLis-Studio/librepods-windows/commit/36b526e29ffea0892db5f90c03b1c72cf2c54c54) | GPL-3.0 | Windows 私有 IOCTL ABI、BTHENUM profile driver、安装脚本 |
| PodBridge | [`01b2db9e0152d229bf81dc523439032c85907a83`](https://github.com/bhemsen/PodBridge/commit/01b2db9e0152d229bf81dc523439032c85907a83) | Apache-2.0 | KMDF L2CAP client、manual queue/inverted RECEIVE、INF |

## 1. 执行摘要：先处理的阻断项

### 必须修复

1. **控制通知解析偏移错误。** 目标 [`ParseControlCommandActiveByte`](https://github.com/sakuradairong/AirPodsDesktop/blob/4b564d9786b461dc48abc2716be17dba7cc3246f/Source/Core/Aap/AapPackets.cpp#L35-L41) 返回索引 `6`，即 identifier；LibrePods [`ControlCommand::parseActive`](https://github.com/kavishdevar/librepods/blob/b5a3eaee8fbe5a0c83c360bb0fdcd6705a59cc25/linux/BasicControlCommand.hpp#L21-L27) 返回索引 `7`，即 active value。由此目标的 listening mode 和 conversational awareness 入站通知都会解析失败。应先验证 identifier，再读取 `data[7]`。
2. **`SET_SPECIFIC_FEATURES` 长度偏差。** 目标常量是 16 字节（[`AapPackets.h`](https://github.com/sakuradairong/AirPodsDesktop/blob/4b564d9786b461dc48abc2716be17dba7cc3246f/Source/Core/Aap/AapPackets.h#L36-L43)），LibrePods Linux 和 Android 都生成 14 字节（分别见 [`airpods_packets.h`](https://github.com/kavishdevar/librepods/blob/b5a3eaee8fbe5a0c83c360bb0fdcd6705a59cc25/linux/airpods_packets.h#L148-L154) 与 [`AACPManager.kt`](https://github.com/kavishdevar/librepods/blob/b5a3eaee8fbe5a0c83c360bb0fdcd6705a59cc25/android/app/src/main/java/me/kavishdevar/librepods/bluetooth/AACPManager.kt#L630-L638)）。在没有 packet capture 反证前，应改成 14 字节；仍需覆盖各机型真机验证。
3. **用户态断开存在确定性死锁/永久挂起路径。** Bridge 以非 overlapped handle 同步调用 `IOCTL_APD_AACP_RECEIVE`、忽略 `timeoutMs`，并在整个阻塞调用期间持有全局 mutex（[`apd_aacp_bridge.cpp`](https://github.com/sakuradairong/AirPodsDesktop/blob/4b564d9786b461dc48abc2716be17dba7cc3246f/Driver/bridge/apd_aacp_bridge.cpp#L82-L95)、[`L158-L177`](https://github.com/sakuradairong/AirPodsDesktop/blob/4b564d9786b461dc48abc2716be17dba7cc3246f/Driver/bridge/apd_aacp_bridge.cpp#L158-L177)）；`Session::Disconnect` 却先 join receive thread，最后才发送 driver DISCONNECT（[`AacpSession.cpp`](https://github.com/sakuradairong/AirPodsDesktop/blob/4b564d9786b461dc48abc2716be17dba7cc3246f/Source/Core/Aacp/AacpSession.cpp#L53-L66)）。当没有下一帧时，线程无法退出，DISCONNECT 永远到不了驱动。应改为 overlapped `DeviceIoControl` + wait/`CancelIoEx`，或先取消/关闭接收句柄，再 join；阻塞接收期间不能持有全局 mutex。
4. **无驱动被伪装成“可用且已连接”。** [`OpenDriverDevice`](https://github.com/sakuradairong/AirPodsDesktop/blob/4b564d9786b461dc48abc2716be17dba7cc3246f/Driver/bridge/apd_aacp_bridge.cpp#L53-L72) 找不到驱动仍返回 `true` 并进入 loopback；[`ApdAacp_IsAvailable`](https://github.com/sakuradairong/AirPodsDesktop/blob/4b564d9786b461dc48abc2716be17dba7cc3246f/Driver/bridge/apd_aacp_bridge.cpp#L100-L125) 因而始终可用。生产构建应在驱动缺失时返回 unavailable；loopback 仅允许显式 test build flag、依赖注入或测试环境变量启用。
5. **PnP interface 引用未释放。** 目标在 `EvtDevicePrepareHardware` 查询 `GUID_BTHDDI_PROFILE_DRIVER_INTERFACE`，但 `EvtDeviceReleaseHardware` 没有调用 `InterfaceDereference`（[`Device.c`](https://github.com/sakuradairong/AirPodsDesktop/blob/4b564d9786b461dc48abc2716be17dba7cc3246f/Driver/kmdf/ApdAacp/Device.c#L72-L137)）。Microsoft 明确要求在 PrepareHardware 查询的 interface 在 ReleaseHardware dereference（[Using Driver-Defined Interfaces](https://learn.microsoft.com/en-us/windows-hardware/drivers/wdf/using-driver-defined-interfaces)）；librepods-windows 有正确对照实现（[`driver.c`](https://github.com/ivLis-Studio/librepods-windows/blob/36b526e29ffea0892db5f90c03b1c72cf2c54c54/native/driver/kmdf/driver.c#L232-L257)）。
6. **Apache-2.0 归属与再分发义务需要补齐。** 目标 KMDF 的 `Device.c`、`Queue.c`、`L2cap.c` 与固定 PodBridge 版本在结构、控制流和符号角色上高度对应（例如目标 [`Device.c`](https://github.com/sakuradairong/AirPodsDesktop/blob/4b564d9786b461dc48abc2716be17dba7cc3246f/Driver/kmdf/ApdAacp/Device.c#L54-L137) 对 PodBridge [`Device.c`](https://github.com/bhemsen/PodBridge/blob/01b2db9e0152d229bf81dc523439032c85907a83/driver/PodBridgeAAP/Device.c#L77-L185)，目标 [`Queue.c`](https://github.com/sakuradairong/AirPodsDesktop/blob/4b564d9786b461dc48abc2716be17dba7cc3246f/Driver/kmdf/ApdAacp/Queue.c#L44-L107) 对 PodBridge [`Queue.c`](https://github.com/bhemsen/PodBridge/blob/01b2db9e0152d229bf81dc523439032c85907a83/driver/PodBridgeAAP/Queue.c#L62-L139)）。如果确为复制/修改，应保留来源版权和 attribution、标注修改、随发行提供 Apache-2.0 文本；当前目标文件只有 AirPodsDesktop 头。合并前应由维护者确认来源链并补 `THIRD_PARTY_NOTICES`/license notices。该项是工程合规判断，不是法律意见。

### 需真机验证后才能宣称可用

- Windows 11 x64 + AirPods Pro、Pro 2（Lightning/USB-C）至少各一个固件版本上的 BTHENUM 服务枚举、PSM 0x1001 open、握手 ACK、双向通知。
- `REQUEST_NOTIFICATIONS` 到底需要 10 还是 11 字节：LibrePods Linux 是 11，Android 是 10；目标选了 11，不能靠源码多数票判定所有固件。
- 服务 UUID `74ec2172-...` 是否覆盖所有目标机型；librepods-windows 同时绑定 `4715650b-...`，目标只绑定前者。
- BRB negotiated MTU、断耳/合盖/蓝牙关闭/睡眠恢复、两个已配对 AirPods、多进程同时开设备的行为。

## 2. AAP packet bytes 核查

### 2.1 连接与控制 packet

| packet | LibrePods 固定实现 | 目标 PR | 结论 |
|---|---|---|---|
| `HANDSHAKE` | `00000400010002000000000000000000`，16 B | 相同，16 B | 对齐 |
| `SET_SPECIFIC_FEATURES` | `040004004d00d700000000000000`，14 B | `040004004d00d7000000000000000000`，16 B | **偏差；优先修复** |
| `REQUEST_NOTIFICATIONS` | Linux `040004000f00ffffffffff`，11 B；Android header + `0f00` + 4×`ff`，10 B | Linux 形式，11 B | **需真机验证** |
| control header | `040004000900` | 相同 | 对齐 |
| listening mode | id `0d`；`01` Off、`02` ANC、`03` Transparency、`04` Adaptive | 相同构造 | 出站对齐；入站 parser offset 错 |
| conversation awareness | id `28`；`01` enabled、`02` disabled | 相同构造 | 出站对齐；入站 parser offset 错 |
| rename | `040004001a0001` + UTF-8 byte length + `00` + bytes | 同格式，但目标截到 32 bytes | 基本对齐；需验证 UTF-8 截断边界和最大长度 |

主要证据：

- LibrePods Linux packet 常量、rename 与 ACK prefix：[`linux/airpods_packets.h`](https://github.com/kavishdevar/librepods/blob/b5a3eaee8fbe5a0c83c360bb0fdcd6705a59cc25/linux/airpods_packets.h#L14-L49)、[`L148-L189`](https://github.com/kavishdevar/librepods/blob/b5a3eaee8fbe5a0c83c360bb0fdcd6705a59cc25/linux/airpods_packets.h#L148-L189)、[`L241-L249`](https://github.com/kavishdevar/librepods/blob/b5a3eaee8fbe5a0c83c360bb0fdcd6705a59cc25/linux/airpods_packets.h#L241-L249)。注意 LibrePods 自己标注 `FEATURES_ACK` 仅在 AirPods Pro 2 上测试。
- Android 先由 [`createDataPacket`](https://github.com/kavishdevar/librepods/blob/b5a3eaee8fbe5a0c83c360bb0fdcd6705a59cc25/android/app/src/main/java/me/kavishdevar/librepods/bluetooth/AACPManager.kt#L288-L309) 加 4-byte header，再拼 notification/feature data（[`L618-L658`](https://github.com/kavishdevar/librepods/blob/b5a3eaee8fbe5a0c83c360bb0fdcd6705a59cc25/android/app/src/main/java/me/kavishdevar/librepods/bluetooth/AACPManager.kt#L618-L658)），所以 notification 总长为 10 B、feature 总长为 14 B。
- Android opcode/identifier 枚举还提供 one-bud ANC `0x1b`、adaptive volume `0x26`、conversation `0x28`、hearing aid `0x2c` 等后续扩展依据（[`AACPManager.kt`](https://github.com/kavishdevar/librepods/blob/b5a3eaee8fbe5a0c83c360bb0fdcd6705a59cc25/android/app/src/main/java/me/kavishdevar/librepods/bluetooth/AACPManager.kt#L39-L60)、[`L87-L115`](https://github.com/kavishdevar/librepods/blob/b5a3eaee8fbe5a0c83c360bb0fdcd6705a59cc25/android/app/src/main/java/me/kavishdevar/librepods/bluetooth/AACPManager.kt#L87-L115)）。这些仍是观测值，不应未经能力探测就对所有型号开放 UI。

### 2.2 通知解析

LibrePods 定义 battery prefix `040004000400`、ear detection `040004000600`、metadata `040004001d`、handshake ack `01000400`、features ack `040004002b00`（[`airpods_packets.h`](https://github.com/kavishdevar/librepods/blob/b5a3eaee8fbe5a0c83c360bb0fdcd6705a59cc25/linux/airpods_packets.h#L241-L249)）。Linux 实现接受 12/22-byte battery 与 8-byte ear packet（[`main.cpp`](https://github.com/kavishdevar/librepods/blob/b5a3eaee8fbe5a0c83c360bb0fdcd6705a59cc25/linux/main.cpp#L719-L735)）。

~~目标 `AapNotificationParser` 虽能分类这些 prefix，但会话层对 `BatteryStatus` 和 `Metadata` 直接 `break`（[`AacpSession.cpp`](https://github.com/sakuradairong/AirPodsDesktop/blob/4b564d9786b461dc48abc2716be17dba7cc3246f/Source/Core/Aacp/AacpSession.cpp#L138-L193)）。因此当前 PR **没有把 AACP 的更准确电量合并进领域状态**，不能按"已实现 AACP battery"描述。~~

**Round 8 已修复 battery 与 ear detection。** `SessionState` 新增 `leftBattery` / `rightBattery` /
`caseBattery` / `earDetection`，`PlanNotification` 对这两类通知更新状态并触发回调，
`MergeAacpSessionState` 按 source-priority 合入 `AirPods::State`：AACP 连接时电量覆盖 BLE，断开后
保留 BLE 作为 fallback。ear detection 的 payload 此前完全没有解析，现按 `0x00` in ear / `0x01` out
of ear / `0x02` in case 解析，并且只有 primary 与 secondary 一致时才归因到左右耳——packet 不携带
"哪只是 primary"，拆分读数继续沿用 BLE 的 `broadcastFrom` 归因。`Metadata` 仍然丢弃。

建议测试向量至少包括：

- identifier 与 value 不同的 11-byte control packet，明确断言读取 index 7；
- 所有 4 种 listening mode 与 CA enabled/disabled 的入站通知；
- 12/22-byte battery、8-byte ear、截断 packet、错误 prefix、超长 packet；
- UTF-8 rename 在多字节字符第 32 byte 边界的行为，避免截成非法 UTF-8；
- 真实 capture 回放，并保留机型/固件/Windows build 元数据。

## 3. 握手与会话状态机

### 3.1 上游不是单一“唯一合法序列”

LibrePods Linux 采用 ACK 驱动流程：socket connected 后发 `HANDSHAKE`；收到 `HANDSHAKE_ACK` 发 `SET_SPECIFIC_FEATURES`；收到 `FEATURES_ACK` 发 `REQUEST_NOTIFICATIONS`，2 秒无电量再重发 notification request（[`main.cpp`](https://github.com/kavishdevar/librepods/blob/b5a3eaee8fbe5a0c83c360bb0fdcd6705a59cc25/linux/main.cpp#L601-L679)）。

LibrePods Android 则连接后连续发送 handshake、feature flags、notification request，并在 200 ms 间隔及 5 秒后再次发送，不等待 ACK gate（[`AirPodsService.kt`](https://github.com/kavishdevar/librepods/blob/b5a3eaee8fbe5a0c83c360bb0fdcd6705a59cc25/android/app/src/main/java/me/kavishdevar/librepods/services/AirPodsService.kt#L2742-L2766)）。

所以目标的 `HANDSHAKE → ACK → FEATURES → ACK → REQUEST_NOTIFICATIONS` 与 Linux 对齐，但应视为一个已知实现策略，而不是公开规范。目标目前还缺：

- ACK deadline、有限次数 retry、指数退避与 handshake failure 状态；丢一个 ACK 就永久停滞。
- 按 `_handshakeStep` 校验 ACK；当前任意 `HANDSHAKE_ACK` 都发 features，任意 `FEATURES_ACK` 都把握手标为 complete（[`Session::HandleNotification`](https://github.com/sakuradairong/AirPodsDesktop/blob/4b564d9786b461dc48abc2716be17dba7cc3246f/Source/Core/Aacp/AacpSession.cpp#L138-L193)）。
- handshake complete 前对控制命令的 gate/queue；`SetListeningMode` 和 `SetConversationalAwareness` 只调用 `WritePacket`。
- transport error/remote disconnect 到 session state 的显式转换和 reconnect policy。

建议状态机：`Disconnected → TransportConnecting → AwaitHandshakeAck → AwaitFeaturesAck → Subscribed → Backoff`；每个 awaiting 状态有 monotonic deadline、generation id 和最大 retry。切设备时先递增 generation，旧线程/旧 ACK 不得写入新设备状态。

### 3.2 L2CAP 与 ATT 是两条通道

LibrePods Android 对 AACP 使用 UUID `74ec2172-...` 与 PSM decimal `4097` (`0x1001`)（[`AirPodsService.kt`](https://github.com/kavishdevar/librepods/blob/b5a3eaee8fbe5a0c83c360bb0fdcd6705a59cc25/android/app/src/main/java/me/kavishdevar/librepods/services/AirPodsService.kt#L2637-L2646)）。助听相关 ATT 则在 `vendor_id_hook` 可用时单独连接 PSM decimal `31` (`0x001f`) 并读取 handles（[`L2652-L2674`](https://github.com/kavishdevar/librepods/blob/b5a3eaee8fbe5a0c83c360bb0fdcd6705a59cc25/android/app/src/main/java/me/kavishdevar/librepods/services/AirPodsService.kt#L2652-L2674)）；handles 包括 transparency `0x18`、loud sound reduction `0x1b`、hearing aid `0x2a`（[`ATTManager.kt`](https://github.com/kavishdevar/librepods/blob/b5a3eaee8fbe5a0c83c360bb0fdcd6705a59cc25/android/app/src/main/java/me/kavishdevar/librepods/bluetooth/ATTManager.kt#L27-L39)）。因此助听器功能不能只在现有 AACP PSM 上加 packet；Phase C 需要独立 ATT transport、权限/所有权和状态机，**需真机验证**。

## 4. Windows Bluetooth profile driver 核查

### 4.1 正确的 DDI 形态

Microsoft 的 client-side profile driver 流程是：

1. 由 BTHENUM 为远端设备所公告的服务创建 PDO，INF 绑定其 hardware/compatible ID（[Installing a Bluetooth Device](https://learn.microsoft.com/en-us/windows-hardware/drivers/bluetooth/installing-a-bluetooth-device)）。
2. 在 `EvtDevicePrepareHardware` 查询 [`GUID_BTHDDI_PROFILE_DRIVER_INTERFACE`](https://learn.microsoft.com/en-us/windows-hardware/drivers/bluetooth/querying-for-bluetooth-interfaces)，获得 [`BTH_PROFILE_DRIVER_INTERFACE`](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/bthddi/ns-bthddi-_bth_profile_driver_interface) 的 BRB allocate/free/init/reuse callbacks。
3. 用 [`IOCTL_INTERNAL_BTHENUM_GET_DEVINFO`](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/bthioctl/ni-bthioctl-ioctl_internal_bthenum_get_devinfo) 获取“使此 profile driver 实例加载的远端设备”信息。
4. 作为 L2CAP client 发送 [`BRB_L2CA_OPEN_CHANNEL`](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/bthddi/ns-bthddi-_brb_l2ca_open_channel)，指定远端地址与固定 PSM；随后用 [`BRB_L2CA_ACL_TRANSFER`](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/bthddi/ns-bthddi-_brb_l2ca_acl_transfer) 双向传输，最后 close。Microsoft 的 [Creating a L2CAP Client Connection](https://learn.microsoft.com/en-us/windows-hardware/drivers/bluetooth/creating-a-l2cap-client-connection-to-a-remote-device) 建议 wide MTU range 和 incoming queue depth 10。

目标的大方向——BTHENUM profile FDO、query interface、GET_DEVINFO、`BRB_L2CA_OPEN_CHANNEL`、PSM `0x1001`、depth 10——与官方 client 模式一致。它**不需要** `BRB_L2CA_REGISTER_SERVER`；该 BRB 用于 profile driver 接受远端发起的连接，且与 `BRB_L2CA_REGISTER_PSM` 配套（[`BRB_L2CA_REGISTER_SERVER`](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/bthddi/ns-bthddi-_brb_l2ca_register_server)）。目标主动连 AirPods，使用 OPEN 而不 REGISTER_SERVER 是正确方向。

### 4.2 与 PodBridge / librepods-windows 的差异

| 维度 | 目标 ApdAacp | PodBridge | librepods-windows | 风险判断 |
|---|---|---|---|---|
| PSM / service | `0x1001` / `74ec...` | 相同（[`Public.h`](https://github.com/bhemsen/PodBridge/blob/01b2db9e0152d229bf81dc523439032c85907a83/driver/PodBridgeAAP/Public.h#L31-L56)） | `0x1001`，INF 同时含 `471565...`、`74ec...` | 目标机型覆盖更窄，需真机矩阵 |
| user/kernel ABI | 4 个裸 IOCTL，无 version/status/session | 3 个裸 IOCTL，RECEIVE inverted | versioned structs、status/capabilities、session id、MAC（[`protocol.h`](https://github.com/ivLis-Studio/librepods-windows/blob/36b526e29ffea0892db5f90c03b1c72cf2c54c54/native/shared/librepods_driver_protocol.h#L25-L112)） | 目标 ABI 难演进且不能确认选中设备 |
| receive | 系统线程 + manual queue，没 waiter 则丢 frame | 同型 inverted design | 750 ms 同步 BRB read；README 明说未覆盖长期通知 | 目标方向可用，但 teardown/取消错误 |
| MTU | 填 Min/Preferred/Max，但未设 `CFG_MTU` flags | 同样遗漏 | 设置 `ConfigOut.Flags = CFG_MTU`、`ConfigIn.Flags = CFG_MTU` | 目标填的 MTU 可能不生效 |
| interface lifetime | 未 dereference | 固定版本也未 dereference | ReleaseHardware dereference | 目标需修复 |
| 多设备 | bridge 只开第一个 interface；CONNECT 的 MAC 不传 kernel | 同类 per-PDO driver | ABI 带 MAC/session，但真实路径仍标实验性 | 目标会连错设备 |
| 真机证明 | PR 无 capture/日志 | 源码注释称 Pro 2 观测，仍需独立复核 | README 明确“未在真实 AirPods-attached BTHENUM 验证”（[`README`](https://github.com/ivLis-Studio/librepods-windows/blob/36b526e29ffea0892db5f90c03b1c72cf2c54c54/native/driver/kmdf/README.md#L17-L21)） | **不能据此宣称可工作** |

目标 [`ApdAacpOpenChannel`](https://github.com/sakuradairong/AirPodsDesktop/blob/4b564d9786b461dc48abc2716be17dba7cc3246f/Driver/kmdf/ApdAacp/L2cap.c#L33-L69) 只填写 `ConfigIn/Out.Mtu` 数值。官方 [`CHANNEL_CONFIG_PARAMETERS`](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/bthddi/ns-bthddi-_channel_config_parameters) 以 `Flags` 中的 `CFG_MTU` 表示 `Mtu` 有效。因此这是一个高可信静态推断：应同时设置 `brb->ConfigOut.Flags |= CFG_MTU` 与 `brb->ConfigIn.Flags |= CFG_MTU`。librepods-windows 提供了该写法的实现对照（[`transport_bth_l2cap.c`](https://github.com/ivLis-Studio/librepods-windows/blob/36b526e29ffea0892db5f90c03b1c72cf2c54c54/native/driver/kmdf/transport_bth_l2cap.c#L166-L183)）。实际 negotiation 结果仍需真机日志确认。

另一个并发风险是 [`ApdAacpSendFrame`](https://github.com/sakuradairong/AirPodsDesktop/blob/4b564d9786b461dc48abc2716be17dba7cc3246f/Driver/kmdf/ApdAacp/L2cap.c#L234-L265) 在锁内复制 `ChannelHandle` 后立即解锁，再同步提交 BRB。PnP ReleaseHardware/断开可在传输期间关闭该 handle；default sequential IOCTL queue 不能序列化 PnP callback。建议用 rundown/reference 或把 channel lifetime 锁覆盖到 BRB 完成，并用 Driver Verifier 做 remove/sleep/send 压测。

## 5. RECEIVE 倒转调用专项

### 5.1 内核“park request”模式本身成立

目标把 RECEIVE `WDFREQUEST` 从 sequential default queue forward 到 manual queue（[`Queue.c`](https://github.com/sakuradairong/AirPodsDesktop/blob/4b564d9786b461dc48abc2716be17dba7cc3246f/Driver/kmdf/ApdAacp/Queue.c#L65-L80)），接到 L2CAP frame 后 retrieve next request、写 output buffer 并 complete（[`L83-L107`](https://github.com/sakuradairong/AirPodsDesktop/blob/4b564d9786b461dc48abc2716be17dba7cc3246f/Driver/kmdf/ApdAacp/Queue.c#L83-L107)）。这符合 KMDF manual queue 的所有权模型；可参照 Microsoft [Managing I/O Queues](https://learn.microsoft.com/en-us/windows-hardware/drivers/wdf/managing-i-o-queues)、[Dispatching Methods](https://learn.microsoft.com/en-us/windows-hardware/drivers/wdf/dispatching-methods-for-i-o-requests) 与 [Canceling I/O Requests](https://learn.microsoft.com/en-us/windows-hardware/drivers/wdf/canceling-i-o-requests)。queued request 的取消由 framework 管理，retrieve 后则必须由 driver complete/cancel。

### 5.2 当前端到端实现不正确

- Driver 正常执行显式 DISCONNECT 时会 flush parked RECEIVE（[`L2cap.c`](https://github.com/sakuradairong/AirPodsDesktop/blob/4b564d9786b461dc48abc2716be17dba7cc3246f/Driver/kmdf/ApdAacp/L2cap.c#L178-L232)），但用户态的同步 RECEIVE 挂起使 DISCONNECT 可能永远发不出来。
- Remote disconnect callback 只设置 `StopRequested`（[`L2cap.c`](https://github.com/sakuradairong/AirPodsDesktop/blob/4b564d9786b461dc48abc2716be17dba7cc3246f/Driver/kmdf/ApdAacp/L2cap.c#L20-L31)）；receive thread 退出后没有将 `Connected = FALSE`，也没有 flush parked queue。此时 pending IOCTL 可永久挂起，下一次 CONNECT 又因 `Connected` 仍 true 而幂等“成功”。应从 callback 安排 PASSIVE_LEVEL teardown work item，原子切换状态、关闭 channel、join thread、complete 所有 pending requests 为 `STATUS_DEVICE_NOT_CONNECTED`。
- 没有 waiter 时 [`ApdAacpDeliverInboundFrame`](https://github.com/sakuradairong/AirPodsDesktop/blob/4b564d9786b461dc48abc2716be17dba7cc3246f/Driver/kmdf/ApdAacp/Queue.c#L83-L107) 直接丢 frame。若要求 handshake 不丢，应始终维持至少一个 overlapped RECEIVE；更稳妥的是内核 bounded frame queue + user pending queue，并定义 overflow counter/policy。
- Shared header 声明 `APD_AACP_RECEIVE_OUTPUT { BytesReturned; Data[...] }`，实际 driver/bridge 却直接传 raw frame（目标 [`apd_aacp_public.h`](https://github.com/sakuradairong/AirPodsDesktop/blob/4b564d9786b461dc48abc2716be17dba7cc3246f/Driver/shared/apd_aacp_public.h#L49-L64) 对 [`Queue.c`](https://github.com/sakuradairong/AirPodsDesktop/blob/4b564d9786b461dc48abc2716be17dba7cc3246f/Driver/kmdf/ApdAacp/Queue.c#L99-L107)）。应删除死结构或真正按结构返回，不能保留自相矛盾的 ABI。

推荐 contract：版本化 `GET_STATUS`（protocol version、capability、remote address、MTU、connection state、last NTSTATUS）、`CONNECT` 返回 generation/session id，SEND/RECEIVE 均携带 generation；bridge 使用一个 overlapped receive pump，stop 时 `CancelIoEx` 并等待 completion；所有 ERROR_OPERATION_ABORTED、DEVICE_NOT_CONNECTED 都驱动 session 进入 reconnect/backoff。

## 6. 设备实例、多设备与多进程语义

官方 GET_DEVINFO 语义说明每个 BTHENUM profile driver 实例对应触发它加载的远端设备。因此连接目标不是由 `IOCTL_CONNECT` 的参数决定，而是由**打开了哪个 device interface instance**决定。

目标 bridge 的 [`FindDeviceInterfacePath`](https://github.com/sakuradairong/AirPodsDesktop/blob/4b564d9786b461dc48abc2716be17dba7cc3246f/Driver/bridge/apd_aacp_bridge.cpp#L30-L51) 读取 multi-string 却只返回第一个路径；[`ApdAacp_Connect`](https://github.com/sakuradairong/AirPodsDesktop/blob/4b564d9786b461dc48abc2716be17dba7cc3246f/Driver/bridge/apd_aacp_bridge.cpp#L106-L125) 只把调用者给的 `bluetoothAddress` 存在进程全局变量，未传给 driver，也未用它选择 interface。**推断：有两个已配对/已枚举 AirPods 时，应用可能控制错误设备。**

应枚举全部 interface，通过 SetupAPI/CM device properties 找到 parent instance，并由 driver `GET_STATUS` 返回 `BTH_DEVICE_INFO.address` 做精确匹配；无唯一匹配时 fail closed，不能取第一个。

目标 device 不是 exclusive，也没有 `WDF_FILEOBJECT_CONFIG`/per-file context。所有 handle 共享一个 `Connected`、一个 channel 和一个 manual receive queue：两个 client 的 RECEIVE 会竞争同一 FIFO；任一 client 发 DISCONNECT 会拆掉全局 channel。建议二选一：

- 第一阶段设置 exclusive device + 应用进程单实例，明确返回 sharing violation；或
- 实现 per-file ownership/session、按 FileObject 取消 pending receive、owner-only SEND/DISCONNECT，并在 file cleanup 自动释放。

LibrePods Linux 同样一次只保留一个 socket，换设备会关闭旧 socket（[`main.cpp`](https://github.com/kavishdevar/librepods/blob/b5a3eaee8fbe5a0c83c360bb0fdcd6705a59cc25/linux/main.cpp#L601-L620)）；Android 使用 process-global `aacpSocket`（[`BluetoothConnectionManager.kt`](https://github.com/kavishdevar/librepods/blob/b5a3eaee8fbe5a0c83c360bb0fdcd6705a59cc25/android/app/src/main/java/me/kavishdevar/librepods/bluetooth/BluetoothConnectionManager.kt#L20-L33)）。这些上游实现不能证明目标的多设备/多实例行为正确，只能说明需要显式定义“同时只控制一个设备”的产品约束。

## 7. INF、test-signing 与生产发布

### 7.1 INF 绑定

目标 INF 是 amd64-only，绑定裸 compatible ID `BTHENUM\{74ec2172-...}`，设置 `PnpLockdown=1`、`CatalogFile`、demand-start KMDF service 与 `FILE_DEVICE_SECURE_OPEN`（[`ApdAacp.inf`](https://github.com/sakuradairong/AirPodsDesktop/blob/4b564d9786b461dc48abc2716be17dba7cc3246f/Driver/kmdf/ApdAacp/ApdAacp.inf#L5-L56)）。基本骨架合理；待补：

- 用真实 `pnputil /enum-devices /bus BTHENUM /deviceids` 与 SetupAPI 日志记录各机型的 hardware/compatible IDs。
- 决定是否纳入 `4715650b-...`；librepods-windows 的 BTHENUM INF 同时覆盖两个 UUID、VID/PID、bare、`_GENERIC` 形式（[`librepods-kmdf-bthenum.inf`](https://github.com/ivLis-Studio/librepods-windows/blob/36b526e29ffea0892db5f90c03b1c72cf2c54c54/native/driver/kmdf/librepods-kmdf-bthenum.inf#L19-L28)）。不能无捕获地照抄，需确认该 UUID 的功能和机型。
- 增加 ARM64 package（若产品范围含 Windows on ARM）；x86 用户态进程可调用 x64 kernel driver，不需要 x86 kernel driver。
- 跑 InfVerif/Inf2Cat 并固定支持的 Windows 10/11 OS list；CI 归档 INF/SYS/CAT/hash/SBOM。

### 7.2 当前 test-install 脚本不完整

Microsoft 的测试签名流程要求 package 内 INF、SYS、CAT 都签名/可验证；启用 TESTSIGNING 后重启；测试证书进入信任存储，再由 PnPUtil 安装（[Test-signing a Driver Package](https://learn.microsoft.com/en-us/windows-hardware/drivers/install/test-signing)、[Installing Test Certificates](https://learn.microsoft.com/en-us/windows-hardware/drivers/install/installing-test-certificates)、[Trusted Publishers Certificate Store](https://learn.microsoft.com/en-us/windows-hardware/drivers/install/trusted-publishers-certificate-store)）。[TESTSIGNING boot option](https://learn.microsoft.com/en-us/windows-hardware/drivers/install/the-testsigning-boot-configuration-option) 还说明 Secure Boot 可能阻止修改 boot option，HVCI/Memory Integrity 下 binary 本身仍须有测试签名。

目标 [`install-test-driver.ps1`](https://github.com/sakuradairong/AirPodsDesktop/blob/4b564d9786b461dc48abc2716be17dba7cc3246f/Driver/kmdf/install-test-driver.ps1#L1-L36) 存在：

- 无管理员权限检测/自提升；不检查 `bcdedit`/`pnputil` exit code。
- 只导入 `LocalMachine\Root`，未导入 `TrustedPublisher`。
- 开启 TESTSIGNING 后只警告 reboot，却仍继续 install；没有 3010/re-run 状态。
- 不检查 Secure Boot、HVCI/Memory Integrity、系统重启后的 testsigning 状态。
- 查找 `ApdAacp\package`，但 project `OutDir` 是 `Build\Driver\x64\Release`（[`ApdAacp.vcxproj`](https://github.com/sakuradairong/AirPodsDesktop/blob/4b564d9786b461dc48abc2716be17dba7cc3246f/Driver/kmdf/ApdAacp/ApdAacp.vcxproj#L36-L41)）；当前工程也没有可审计的 cert/signing 配置，package 是否生成需要在 Windows+WDK 构建验证。
- 无签名前后 `signtool verify /kp /v`、catalog member 验证、安装后 device/problem code/服务状态检查、uninstall/rollback。

librepods-windows 的脚本提供可借鉴的最低体验：UAC、自签证书同时进入 Root/TrustedPublisher、Secure Boot 提示、reboot-required exit code、检测已配对 BTHENUM node（[`install-driver.cmd`](https://github.com/ivLis-Studio/librepods-windows/blob/36b526e29ffea0892db5f90c03b1c72cf2c54c54/native/driver/kmdf/install-driver.cmd#L42-L78)、[`L109-L172`](https://github.com/ivLis-Studio/librepods-windows/blob/36b526e29ffea0892db5f90c03b1c72cf2c54c54/native/driver/kmdf/install-driver.cmd#L109-L172)）。

### 7.3 生产签名

Windows 10 version 1607 起，新 kernel-mode driver 通常须经 Hardware Dev Center 签名（[Kernel-Mode Code Signing Policy](https://learn.microsoft.com/en-us/windows-hardware/drivers/install/kernel-mode-code-signing-policy--windows-vista-and-later-)）。Microsoft 当前 [Driver Signing Offerings](https://learn.microsoft.com/en-us/windows-hardware/drivers/dashboard/driver-signing-offerings) 区分：

- Attestation signing 可签 desktop kernel/user driver，但需要 Partner Center/EV 证书工作流；它不等于 Windows Hardware Certified，不能用于面向零售受众的 Windows Update 发布。
- 要经 Windows Update 面向零售发布，需 WHCP/HLK 路线。静态/动态验证工具清单见 [Static and Dynamic Verification Tools](https://learn.microsoft.com/en-us/windows-hardware/drivers/devtest/static-and-dynamic-verification-tools)；其中 CodeQL 是 WHCP 相关要求，Driver Verifier 仍应作为开发 gate。

生产阻塞项至少包括：可重复 WDK 构建、InfVerif/Inf2Cat、CodeQL、Driver Verifier 的 I/O/PnP/power/cancel 压测、EV/Partner Center 身份、attestation 或 WHCP 决策、signed CAB/package、升级/回滚/uninstall、隐私与第三方 notices、用户可理解的驱动安装/失败/重启状态。

## 8. 安全与 IOCTL 攻击面

Microsoft 要求 private IOCTL function code 使用 `>= 0x800`、设置恰当 RequiredAccess、验证所有 buffer 长度并避免不必要的 `FILE_ANY_ACCESS`（[Defining I/O Control Codes](https://learn.microsoft.com/en-us/windows-hardware/drivers/kernel/defining-i-o-control-codes)、[Security Issues for I/O Control Codes](https://learn.microsoft.com/en-us/windows-hardware/drivers/kernel/security-issues-for-i-o-control-codes)）。目标 function codes 合法，CONNECT/SEND/RECEIVE 有 read/write access gate；DISCONNECT 使用 ANY_ACCESS，应改成需要 write 或 read+write。设备 SDDL 的格式与语义可查 [SDDL for Device Objects](https://learn.microsoft.com/en-us/windows-hardware/drivers/kernel/sddl-for-device-objects) 与 [Controlling Device Namespace Access](https://learn.microsoft.com/en-us/windows-hardware/drivers/kernel/controlling-device-namespace-access)。

目标 INF 给所有 interactive users (`IU`) `GRGW`。这比 `WD`/Everyone 窄，但仍意味着同一交互会话中的任意普通进程都可向已配对 AirPods 注入任意 512-byte AAP frame、抢占通知或断开连接。Microsoft [Windows Driver Security Model](https://learn.microsoft.com/en-us/windows-hardware/drivers/driversecurity/windows-security-model) 要求把用户输入视作不可信并最小化 ACL/IOCTL 暴露。

可执行建议：

1. 首选 privileged service/broker 持有 driver handle，GUI 使用 authenticated IPC；或至少 exclusive device + per-file owner token。
2. Driver 只转发已知 AAP opcode/长度，若产品确需 raw mode，把它隔离为 test-only 管理员 IOCTL。
3. 加 version/size/generation 字段、zero-init output、严格拒绝 0-byte/oversize/未知 state。
4. file cleanup 自动取消本 handle 的 pending RECEIVE；disconnect/remote disconnect/surprise removal 必须 complete 所有 pending request。
5. 对 driver interface 使用非占位 GUID；目标 `A1B2C3D4-E5F6-7890-ABCD-EF1234567890` 明显是示例风格，发布前生成真正随机、永久稳定的 GUID。

## 9. 许可证核查

- AirPodsDesktop、LibrePods、librepods-windows 均以 GPL-3.0 发布；目标 AAP 文件已写“derived from LibrePods (GPLv3)”及 LibrePods contributors notice（例如 [`AapPackets.h`](https://github.com/sakuradairong/AirPodsDesktop/blob/4b564d9786b461dc48abc2716be17dba7cc3246f/Source/Core/Aap/AapPackets.h#L1-L7)）。如果使用的是 LibrePods 源码表达而不只是独立观察到的协议事实，应继续保留 notices、提供对应源代码，并记录固定 upstream commit。
- PodBridge 固定版本是 Apache-2.0（[`LICENSE`](https://github.com/bhemsen/PodBridge/blob/01b2db9e0152d229bf81dc523439032c85907a83/LICENSE#L89-L128)）。Apache-2.0 §4 要求再分发时给出 license、在修改文件中显著说明变更、保留相关 copyright/patent/trademark/attribution notices；上游若含 NOTICE 还需转交 NOTICE。
- FSF 的 GPL FAQ 将 Apache License 2.0 列为与 GPLv3 兼容（[GPL FAQ: Apache compatibility](https://www.gnu.org/licenses/gpl-faq.en.html#apache2)）。因此 Apache-2.0 代码可以按条件组合进 GPLv3 整体，但“兼容”不等于可以删除 Apache attribution/notice 义务。
- 仅利用 packet bytes、PSM 等协议事实与直接复制源码的法律性质不同；本报告无法从 diff 单独判定权利归属。考虑到目标 driver 与 PodBridge 固定版本的高度结构对应，合并前应让贡献者声明来源、保留 commit 证据，并由项目维护者/法律顾问确认。这不是法律意见。

## 10. 真机与实验验证清单

### P0：合并前可在无真机完成

- 修 packet parser index 与 features packet 长度，增加 golden byte tests。
- 将 transport 抽象注入 deterministic mock：精确验证 ACK gate、timeout、retry、out-of-order ACK、duplicate ACK、generation cancellation。
- bridge loopback 改显式 test-only；加 overlapped receive + cancellation 的 Win32 integration test（用 fake driver/DeviceIoControl adapter）。
- ABI version/status/remote address；删除或实现 `APD_AACP_RECEIVE_OUTPUT`。
- KMDF static analysis、CodeQL、InfVerif/Inf2Cat；补 InterfaceDereference、CFG_MTU、file cleanup、remote teardown、queue flush。
- 写 license/third-party notices、安装/卸载/恢复脚本与签名产物验证。

### P1：Windows 11 + AirPods 真机

每个 case 保存 Windows build、蓝牙芯片/driver version、AirPods model/firmware、BTHENUM IDs、driver ETW/WPP、原始 AAP hex：

1. 配对前/后、开盖/入耳/合盖的 PDO 枚举与 INF bind。
2. PSM open、negotiated MTU、16-byte handshake、ACK、14-byte feature flags、10/11-byte notification request A/B。
3. 四种 listening mode、CA on/off，命令回显/通知/失败状态。
4. 12/22-byte battery、ear detect、metadata；与 BLE 的 timestamp/source-priority 合并。
5. 空闲 RECEIVE 时正常退出、蓝牙关闭、合盖远端断开、USB dongle 拔出、sleep/resume、process crash。
6. 连续 100 次 connect/disconnect；Driver Verifier 下 cancel/PnP/power/low-resource。
7. 两个已配对 AirPods：按 MAC 选择、快速切换、旧通知隔离。
8. 两个进程同时 open/receive/send/disconnect：验证 exclusive 或 per-file ownership。

### P2：高级功能

- ATT PSM `0x001f` 的可获得性、与 Windows inbox Bluetooth stack/其他 profile 的所有权冲突；助听 handles 只当观测起点，逐固件验证。
- rename、多字节 UTF-8、AirPods/iPhone 同步副作用。
- one-bud ANC、自适应音量、head tracking/head gesture：先能力探测和 read-back，再开放 UI。

## 11. 数据流与建议边界

```mermaid
flowchart LR
    GUI[Qt GUI / Tray] --> Domain[AirPods domain state]
    Domain --> Session[AacpSession\nhandshake + generation + retry]
    Session --> Transport[WinTransport]
    Transport --> Bridge[apd_aacp_bridge.dll\noverlapped receive + CancelIoEx]
    Bridge -->|versioned IOCTL| Driver[ApdAacp.sys\nper-PDO/per-file state]
    Driver -->|BRB_L2CA_OPEN_CHANNEL\nPSM 0x1001| BthPort[Windows BTHPORT/BTHENUM]
    BthPort <--> Pods[AirPods AAP service]
    Pods -->|notifications| BthPort
    Driver -->|complete parked RECEIVE| Bridge
    Session -->|source + timestamp + generation| Domain
    BLE[existing BLE advertisements] -->|fallback battery/ear state| Domain
```

状态合并时，建议每个 field 保存 `{value, source, observedAt, deviceGeneration}`：AACP connected 且通知新鲜时优先 AACP；断开/超时后允许 BLE 更新 battery/ear；listening mode/CA 没有可靠 BLE 等价值时标为 unknown，而不是保留旧值。任何旧 generation 的 callback 一律丢弃。

## 12. 最终判断

目标 driver 采用了合理的 Windows Bluetooth client profile driver 基本形态，PSM/UUID/BRB 方向也与三个上游实现一致；但固定提交上的实现**尚不能判断为可在真实 Windows 11 + AirPods Pro/Pro 2 稳定工作**。当前至少存在两个纯协议阻断（active byte 偏移、features packet 长度）、一个确定的用户态断开挂起链、remote disconnect 未收敛、device instance 选错语义、PnP interface leak、MTU flags 遗漏以及安装/签名/归属不完整。完成 P0 后才值得进入 P1 真机验证；所有真实设备兼容性结论在那之前均应标注“实验性 / 需真机验证”。
