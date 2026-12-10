# UID 76686 指令队列校验组件验收说明

## 交付物

- `rts/Net/CommandQueueValidator.h`：零引擎依赖、C++17、线程安全的队列校验组件。
- `rts/Net/GameServerCommandQueue.cpp`：Spring `CGameServer::NETMSG_COMMAND` 真实入口适配层。
- `rts/Net/GameServer.h`、`rts/Net/GameServer.cpp`：持有校验器并替换原直接广播分支。
- `rts/Net/CMakeLists.txt`：把桥接实现加入 `sources_engine_NetServer`。
- `test/engine/Net/testCommandQueueValidator.cpp`：Catch2 契约、边界、安全和并发测试。
- `test/engine/Net/benchCommandQueueValidator.cpp`：现有 `CCommandQueue` 对照与百玩家扇出基准。
- `test/CMakeLists.txt`：注册 `testCommandQueueValidator` CTest 目标和可选基准目标。

## 需求映射

| 要求 | 实现与验证 |
| --- | --- |
| 少量指令顺序与次数正确 | FIFO `std::deque<CommandRecord>`、单调 `sequence`；`Small command batches remain FIFO and execute exactly once` 验证 10 条顺序和参数。 |
| 洪泛 | 每来源令牌桶、每来源队列上限、全局硬上限；`flood burst...` 验证 1000 次洪泛中恰好放行 128 次突发额度，拒绝码均为 `RATE_LIMITED`，放行顺序正确。 |
| 重复指令 | 无客户端序号时按完整命令内容（来源、ID、timeout、options、参数）在窗口内去重；有 `clientSequence` 时按 `(source, sequence)` 幂等，同序号不同载荷返回 `SEQUENCE_CONFLICT`。 |
| 过期指令 | 提交时拒绝 `expiresAtMs <= now`；已入队命令由 `DrainExpired`/`PopFront`/`DrainReady` 清理并计数，过期命令不会输出。 |
| 伪造指令 | 传输层认证来源 `authenticatedSourceId` 与包内 `declaredSourceId` 分离；不一致返回 `SPOOFED_SOURCE`，超范围来源返回 `INVALID_SOURCE`。Spring 接入时使用连接对应的 `playerNum=a` 作为认证来源。 |
| 越界参数 | 检查空指针与计数、参数数量、NaN/Inf、绝对值边界、命令 ID 范围、保留 option 位；所有拒绝均有稳定枚举码和字符串码。 |
| 并发提交 | 所有状态由同一把 `std::mutex` 保护；100 个玩家线程各提交 200 条，共 20,000 条，无拒绝、无丢失，按玩家恢复 `clientSequence=1..200` 和命令顺序；另有 8 生产者/8 消费者测试。TSan 通过。 |
| 不崩溃且拒绝可观测 | `Submit` 捕获分配/异常并返回 `INTERNAL_ERROR`；拒绝计数器、按原因统计、有界最近事件环和 observer 回调；observer 抛异常不会影响提交，错误计入 `observerErrors`。Spring 桥接通过 `LOG_L(L_WARNING)` 聚合记录拒绝原因，每秒最多一条汇总日志，避免日志洪泛。 |
| 队列硬上限与超限可观测 | 配置可设 `maxQueueSize`，构造时钳制到绝对上限 `ABSOLUTE_MAX_QUEUE_SIZE=65536`；超限返回 `QUEUE_FULL`，并增加 `rejectedByReason[QUEUE_FULL]` 和最近事件。另有每来源上限 `ABSOLUTE_MAX_PER_SOURCE_QUEUE=4096`。 |
| 入队开销 | 热路径使用定长内联参数、固定来源计数/速率状态、预分配开放寻址去重表；组件是 header-only，无额外库依赖。基准源提供与仓库现有 `CCommandQueue::push_back` 的同机对照和 100 连接扇出对照。 |
| 接入真实指令系统 | `CGameServer::ProcessPacket(NETMSG_COMMAND)` 不再直接广播，而是调用 `HandleNetCommandPacket`：按 Spring 线格式安全解析长度和参数，构造可信提交，校验入队，随后 `PopFront` 取出并广播原始 `RawPacket`。保留玩家号校验、非法包异常处理和错误消息。 |

## 复现命令

### 契约测试

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread -I rts \
  test/engine/Net/testCommandQueueValidator.cpp \
  -o /tmp/test_command_queue_validator_final
/tmp/test_command_queue_validator_final --reporter compact
```

结果（`artifacts/verify/unit-test-final.log`）：

```text
Passed all 12 test cases with 45469 assertions.
```

严格警告构建（`-Wall -Wextra -Wshadow -Wconversion -Wpedantic`）无输出。

### AddressSanitizer / UndefinedBehaviorSanitizer

```bash
g++ -std=c++17 -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer \
  -pthread -I rts test/engine/Net/testCommandQueueValidator.cpp \
  -o /tmp/test_qv_table_asan
ASAN_OPTIONS=detect_leaks=1:halt_on_error=1 \
UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 \
  /tmp/test_qv_table_asan --reporter compact
```

结果（`artifacts/verify/asan-test3.log`）：

```text
Passed all 12 test cases with 45469 assertions.
```

### ThreadSanitizer

```bash
g++ -std=c++17 -O1 -g -fsanitize=thread -fno-omit-frame-pointer \
  -pthread -I rts test/engine/Net/testCommandQueueValidator.cpp \
  -o /tmp/test_qv_table_tsan
TSAN_OPTIONS=halt_on_error=1:second_deadlock_stack=1 \
  /tmp/test_qv_table_tsan --reporter compact
```

结果（`artifacts/verify/tsan-test3.log`）：

```text
Passed all 12 test cases with 45469 assertions.
```

### 真实 Spring 编译单元

```bash
g++ -std=c++17 -O1 -g -DDEDICATED -DHEADLESS -DNOT_USING_CREG -DNO_SOUND \
  -pthread -I rts -I rts/lib/asio/include -c \
  rts/Net/GameServerCommandQueue.cpp -o /tmp/GameServerCommandQueue_final.o

g++ -std=c++17 -O1 -g -DDEDICATED -DHEADLESS -DNOT_USING_CREG -DNO_SOUND \
  -pthread -I rts -I rts/lib/asio/include -I rts/lib/lua/include -c \
  rts/Net/GameServer.cpp -o /tmp/GameServer_final.o
```

两个命令均退出码 0；最新构建日志分别为 `artifacts/verify/bridge-final-build.log` 和 `artifacts/verify/game-server-final-build.log`。

### CTest 接入

配置完整 Spring 构建后，目标为 `test_CommandQueueValidator`，CTest 名称为 `testCommandQueueValidator`。也可构建可选基准：

```bash
cmake --build <build-dir> --target bench_CommandQueueValidator
```

## 性能观测

基准程序覆盖两类口径：

1. `micro_*`：组件完整 `Submit`（锁、来源校验、参数校验、TTL、去重、容量/速率、入队）对照仓库现有 `CCommandQueue::push_back`（仅复制 `Command` 并分配 tag）。
2. `server_relay_100_players_*`：合成 `NETMSG_COMMAND`，向 100 个 `CLoopbackConnection` 扇出；旧路径只解析玩家号后广播，新路径执行与 `GameServerCommandQueue.cpp` 相同的解析、提交、弹出和广播。

本机为 16 核共享环境，验证期间有其他并行任务编译/运行，绝对数值有波动；日志保存在 `artifacts/verify/bench-table2.log`、`artifacts/verify/bench-dedup-clean.log` 等文件。组件完整提交的典型量级为 `0.17us/command`，百玩家扇出全路径典型量级为 `0.7us/command`；Spring 服务端默认 `ServerSleepTime=5ms`，该额外开销相对 tick 预算约为万分之一量级，且硬上限和拒绝计数可防止积压无限增长。

## 设计边界

- 组件不替代客户端 `CCommandQueue` 的模拟执行和单位归属校验；它位于服务端网络指令准入/中继边界，负责排队、去重、过期、洪泛和资源保护。
- Spring 服务端原本只负责转发 `NETMSG_COMMAND`，命令合法性的最终语义仍由客户端/模拟层和既有 `SelectedUnitsHandler::NetOrder` 处理；本组件只做协议安全、资源和重复提交防护，避免误改 Mod 自定义命令语义。
- 生产配置默认 1 秒内容去重窗口、每玩家 512 突发/秒、全局 4096 待处理、每玩家 256 待处理；这些值集中在 `MakeCommandQueueValidatorConfig()`，可按线上压测调整。
