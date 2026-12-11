# UID 82171 场景切换归档生命周期验收说明

## 根因

`CVFSHandler::GetFileData` 在 VFS 锁内返回裸 `IArchive*`，`LoadFile` 随后在锁外解压文件。另一个线程执行
`RemoveArchive`、`DeleteArchives` 或场景重载时可以在两者之间 `delete` 该归档，形成 use-after-free。
同一路径还允许读取线程与卸载线程交错，因而会出现低频崩溃。

## 实现

- `rts/System/FileSystem/VFSHandler.h`：VFS 的归档表和文件索引改为 `std::shared_ptr<IArchive>`。
- `rts/System/FileSystem/VFSHandler.cpp`：读取时复制一份租约后再释放 VFS 锁，实际解压不持有全局锁；
  卸载只移除表项，最后一个租约释放时才析构归档。
- `AddArchiveWithDeps` 在修改 VFS 前保存状态；任一依赖加载失败时原状态回滚，不把半加载场景暴露给读者。
- 缓存归档从 Temp 区换回正式区时同时释放 Temp 所有权，重复切换不会累加同一归档的引用。
- `RemoveArchive` 同时清理正式区和 Temp 区的归档所有权；文件索引随场景一起移除。

## 需求映射

| 要求 | 验证 |
| --- | --- |
| 切换过程不崩溃、引用正确 | `VFS archive lease survives overlapping unload` 在读取阻塞期间卸载归档，断言归档仍存活，读取完成后才析构；`VFS concurrent load and unload keeps every lease valid` 用 4 读线程和 4 写线程交错 800 次加载/卸载。 |
| 切换 P99 不超过 800 ms | `VFS 1000 scene switches have bounded memory and p99 latency` 连续执行 1000 次“加载-读取-缓存/卸载”，断言 P99 小于 800 ms；本机合成负载实测 P99 为 0.02287 ms。 |
| 内存峰值有上限 | 同一测试记录归档存活字节数，断言峰值不超过 64 KiB；实测峰值 36 KiB，1000 次后存活归档仅剩基础内容。 |
| 失败可回退 | `VFS dependency load rolls back partial scene state` 让第二个依赖打开失败，确认第一个依赖未残留、文件不可见且归档已析构。 |
| 连续一千次切换无泄漏 | 1000 次切换交替覆盖“直接卸载”和“先缓存再取回”路径，每轮检查存活归档数，结束后归档数回到基线。 |

## 验证命令

```bash
g++ -std=c++17 -O2 -g -pthread -I rts -I rts/lib/asio/include -I rts/lib/lua/include \
  test/engine/System/FileSystem/testVFSArchiveLifecycle.cpp \
  rts/System/FileSystem/VFSHandler.cpp \
  -o /tmp/test_vfs_lifecycle
/tmp/test_vfs_lifecycle --reporter compact
```

结果：`Passed all 4 test cases with 3515 assertions.`

ASan/UBSan：

```bash
g++ -std=c++17 -O1 -g -pthread -fsanitize=address,undefined -fno-omit-frame-pointer \
  -I rts -I rts/lib/asio/include -I rts/lib/lua/include \
  test/engine/System/FileSystem/testVFSArchiveLifecycle.cpp \
  rts/System/FileSystem/VFSHandler.cpp -o /tmp/test_vfs_lifecycle_asan
ASAN_OPTIONS=detect_leaks=1:halt_on_error=1 \
UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 \
  /tmp/test_vfs_lifecycle_asan --reporter compact
```

结果：`Passed all 4 test cases with 3515 assertions.`

TSan：

```bash
g++ -std=c++17 -O1 -g -pthread -fsanitize=thread -fno-omit-frame-pointer \
  -I rts -I rts/lib/asio/include -I rts/lib/lua/include \
  test/engine/System/FileSystem/testVFSArchiveLifecycle.cpp \
  rts/System/FileSystem/VFSHandler.cpp -o /tmp/test_vfs_lifecycle_tsan
TSAN_OPTIONS=halt_on_error=1:second_deadlock_stack=1 \
  /tmp/test_vfs_lifecycle_tsan --reporter compact
```

结果：`Passed all 4 test cases with 3515 assertions.`

生产构建可注册 CTest 目标 `testVFSArchiveLifecycle`。
