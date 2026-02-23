#!/bin/bash

EXP_NAME=$( basename -- "${BASH_SOURCE[0]%.sh}" )

SCRIPT_DIR=$( cd -- "$( dirname -- "${BASH_SOURCE[0]}" )" && pwd )
SRC_DIR=$( cd -- "${SCRIPT_DIR}/.." && pwd )

MEM_LIMIT_1=$(($1 * 1024))
MEM_LIMIT_2=$(($2 * 1024))
# sleep 1

echo "Init memory..."
${SCRIPT_DIR}/set_mem_limit.sh ${MEM_LIMIT_1}
${SCRIPT_DIR}/set_far_mem_limit.sh ${MEM_LIMIT_2}

APPS=("socialnet" "hdsearch" "storageserver" "wiredtiger")
for APP_NAME in "${APPS[@]}"; do
    echo "Current app: ${APP_NAME}"

    # # 创建结果目录
    RESULT_DIR=$( mkdir -p "${SRC_DIR}/results/global_exp_$1-$2/global_exp-${APP_NAME}" && cd -- "${SRC_DIR}/results/global_exp_$1-$2/global_exp-${APP_NAME}" && pwd )
    echo $RESULT_DIR
    # echo "Start ${APP_NAME}..."
    # nohup "${SRC_DIR}/synthetic" "${SRC_DIR}/configs/${APP_NAME}.json" > "${RESULT_DIR}/output.log" 2>&1 &


    # 等待进程结束（如果需要）
    # wait ${PID}

    mv "${APP_NAME}_tput.txt" "${RESULT_DIR}/tput.txt"
    mv "${APP_NAME}_mem.txt" "${RESULT_DIR}/mem.txt"
    mv "${APP_NAME}_avg_lat.txt" "${RESULT_DIR}/avg_lat.txt"
    mv "${APP_NAME}_p50_lat.txt" "${RESULT_DIR}/p50_lat.txt"
    mv "${APP_NAME}_p90_lat.txt" "${RESULT_DIR}/p90_lat.txt"
    mv "${APP_NAME}_p99_lat.txt" "${RESULT_DIR}/p99_lat.txt"
    mv "${APP_NAME}_perf_start.txt" "${RESULT_DIR}/perf_start.txt"
    mv "${APP_NAME}_costs.txt" "${RESULT_DIR}/costs.txt"
    mv "${APP_NAME}_gced_mem.txt" "${RESULT_DIR}/gced_mem.txt"

    # echo "${APP_NAME} finish"
done

echo "Over"