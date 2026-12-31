# 盘缓驱动实现

> 本目录包含实验性 Windows 存储筛选驱动。默认 INF 只有占位标识。不要在保有重要数据的设备上安装或修改模板。仓库没有可直接部署的签名驱动。

## 读取经过哪些检查

1. [CandidateControl.h](CandidateControl.h) 校验 D、F 两个数据卷和 G 缓存卷。控制端检查分区起点、长度、介质与分页预算。内核在 [NativeGuard.h](NativeGuard.h) 中独立核对卷与物理设备的对应关系。
2. [Filter.c](Filter.c) 以透传状态接入。两个目标必须属于同一会话。准备阶段仅对各自的新建样本页观察读写并检查私有副本。应用读取仍走原盘。
3. [witness.h](../core/witness.h) 要求先看到覆盖写入、首次读取、重复填充和命中，再验证第二次覆写后的内容。控制器重新检查文件簇位置并确认样本已删除。任何一侧失败，按逆序撤销本次准备。
4. [pairgate.c](../core/pairgate.c) 要求两侧齐备才提供新命中。其一退出后，另一侧也停止命中。旧会话不能补入新设备。
5. 合格读取按 4 KiB 页处理，每次最多 128 KiB。分页 I/O、跨边界、标志异常、不对齐和繁忙时的新读取走原盘。[policy.c](../core/policy.c) 对重复访问做准入控制，连续顺序流超过阈值后停止新填充。相交写入先使对应缓存失效，写入及刷盘由原设备处理。

## 停用和资源释放

- [lease.h](../core/lease.h) 使用单调时钟。当前参数为服务约每 8 秒确认一次，各侧最后一次续期 45 秒后拒绝新命中，回收计时器间隔约 5 秒。超时后保留在途请求所需的资源。
- [flight.h](../core/flight.h) 追踪后台缓存 I/O。当前单次等待阈值为 25 毫秒。它无法约束原盘响应、设备启动或系统挂起时间。
- [Program.cs](../boot/Program.cs) 和 [Flow.cs](../boot/Flow.cs) 处理延迟服务、同次启动拦截、手动停用、异常退出与限时试运行。停用标记只能阻止缓存启用。已预存的 Windows 驱动仍可能匹配到设备。
- [Recovery.cpp](Recovery.cpp) 是独立 x64 应急助手。只在隔离副本上验证过发布名、构建与摘要识别。真实 WinRE 环境、DISM 移除和恢复启动还需要验证。详见 [恢复验收任务](https://github.com/NOnamedcy/DriveBuffer/issues/4)。

## 代码和测试入口

| 文件 | 用途 |
| --- | --- |
| [Candidate.inf](Candidate.inf) 与 [Lab.inf](Lab.inf) | 占位的实体设备候选和隔离实验模板，使用不同协议 |
| [LocalModels.ps1](LocalModels.ps1) | 从本机枚举目标型号，拒绝重复、通用及错误匹配。真实标识只存在于本机生成的副本 |
| [sign-lab.ps1](sign-lab.ps1) | 离线生成测试签名副本和摘要清单。不会把证书导入信任库 |
| [WindowsPort.cs](../boot/WindowsPort.cs) | 受限的系统适配器，含有真实服务注册和延后安装调用。运行单元测试时由内存适配器替代 |
| [verify-recovery.ps1](../tests/verify-recovery.ps1) | 只处理独立文件副本，测试重复、摘要不符、不同构建与内容改变 |

## 设计参考

缓存策略参考了 Open CAS 的[重复访问准入](https://open-cas.com/concepts/promotion/)、[顺序截断](https://open-cas.com/ocf/design/seq-cutoff/)与[写入失效模式](https://open-cas.com/concepts/cache-configuration/)。本项目使用自己的块索引与策略实现，未直接链接 OCF。请求下传和完成处理参考微软的 [KMDF 筛选驱动示例](https://github.com/microsoft/Windows-driver-samples/blob/main/general/toaster/toastDrv/kmdf/filter/generic/filter.c) 与[存储筛选驱动说明](https://learn.microsoft.com/en-us/windows-hardware/drivers/storage/storage-filter-drivers)。
