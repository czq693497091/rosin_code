#!/bin/bash

# 查找包含 "synthetic" 关键字的进程
# awk '{print $1}' 是为了只打印出进程号
pids=$(ps aux | grep 'synthetic' | awk '{print $2}')

# 遍历所有找到的进程号，并杀死它们
for pid in $pids
do
    echo "Killing process with PID: $pid"
    kill $pid
done

echo "kill daemon_main"
pids=$(ps aux | grep 'daemon_main' | awk '{print $2}')

for pid in $pids
do
    echo "Killing process with PID: $pid"
    kill $pid
done

