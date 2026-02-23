#!/bin/bash
# params: APP_NAME EXP_DURATION(min) SHRINK_TIME(min) SHRINK_DURATION(min)

EXP_NAME=$( basename -- "${BASH_SOURCE[0]%.sh}" )
APP_NAME=$1

SCRIPT_DIR=$( cd -- "$( dirname -- "${BASH_SOURCE[0]}" )" && pwd )
SRC_DIR=$( cd -- "${SCRIPT_DIR}/.." && pwd )
RESULT_DIR=$( mkdir -p "${SRC_DIR}/results/${EXP_NAME}-${APP_NAME}" && cd -- "${SRC_DIR}/results/${EXP_NAME}-${APP_NAME}" && pwd )

MEM_LIMIT_1=$((1 * 1024))
MEM_LIMIT_2=$((5 * 1024))
# EXP_DURATION=$(($2 * 60))
${SCRIPT_DIR}/set_policy.sh 1

echo "init mem limit..."
${SCRIPT_DIR}/set_mem_limit.sh ${MEM_LIMIT_1}
${SCRIPT_DIR}/set_far_mem_limit.sh ${MEM_LIMIT_2}

sleep 2 # wait for mem limit update


echo "launch ${APP_NAME}..."
# ${SRC_DIR}/synthetic" "${SRC_DIR}/configs/${APP_NAME}.json
nohup "${SRC_DIR}/synthetic" "${SRC_DIR}/configs/${APP_NAME}.json" > "${RESULT_DIR}/output.log" 2>&1 &
PID=$!

echo "${EXP_NAME} done."
