## Setup

* 远端服务器配置大页内存

```shell
# 查看机器目前预留的2MB大页数量
cat /sys/kernel/mm/hugepages/hugepages-2048kB/free_hugepages 
# 配置大页内存(此处配置128个2MB大页)
echo 128 > /sys/kernel/mm/hugepages/hugepages-2048kB/nr_hugepages
```

* 编译

```shell
# Makefile已经包含Server、Daemon、test的编译目标，直接make就行
make all
```

* 运行

1) 首先运行远端服务器(可执行程序`bin/server_main`)，远端服务器需要预先配置大页内存；
2) 运行Daemon，可以直接使用`./scripts/run_daemon.sh`；
3) 运行应用程序，测试程序位于`bin`文件夹下。

* 注意

本地需要配置IP，配置文件位于`inc/conn_pool.hpp`中。
```cpp
static constexpr char kDefaultIP[] = "192.168.26.177";  // 服务器IP，改这个就行
static constexpr uint16_t kDefaultPort = 80;  // 端口
static constexpr uint32_t kDefaultNumConns = (1 << 5);
```
服务器端也需要配置端口，配置文件位于`server/inc/server_types.hpp`中。
```cpp
constexpr static uint16_t kDefaultServerPort = 80;  // 端口，需要与上面的一致
constexpr static uint32_t kDefaultNumConns = (1 << 10);
```