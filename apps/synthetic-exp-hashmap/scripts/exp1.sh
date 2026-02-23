#!/bin/bash
# params: APP_NAME EXP_DURATION(min) SHRINK_TIME(min) SHRINK_DURATION(min)

EXP_NAME=$( basename -- "${BASH_SOURCE[0]%.sh}" )
APP_NAME=$1

SCRIPT_DIR=$( cd -- "$( dirname -- "${BASH_SOURCE[0]}" )" && pwd )
SRC_DIR=$( cd -- "${SCRIPT_DIR}/.." && pwd )
RESULT_DIR=$( mkdir -p "${SRC_DIR}/results/${EXP_NAME}-${APP_NAME}" && cd -- "${SRC_DIR}/results/${EXP_NAME}-${APP_NAME}" && pwd )

MEM_LIMIT_1=$((5 * 1024))
MEM_LIMIT_2=$((5 * 1024))
EXP_DURATION=$(($2 * 60))
SHRINK_TIME=$(($3 * 60))
SHRINK_DURATION=$(($4 * 60))
SHRINK_SIZE=$((4 * 1024))
STEP_SLEEP_TIME=10
NR_STEPS=$((${SHRINK_DURATION} / ${STEP_SLEEP_TIME}))
STEP_SHRINK_SIZE=$((${SHRINK_SIZE} / ${NR_STEPS}))


echo "init mem limit..."
${SCRIPT_DIR}/set_mem_limit.sh ${MEM_LIMIT_1}
${SCRIPT_DIR}/set_far_mem_limit.sh ${MEM_LIMIT_2}

sleep 5 # wait for mem limit update


echo "launch ${APP_NAME}..."
# ${SRC_DIR}/synthetic" "${SRC_DIR}/configs/${APP_NAME}.json
nohup "${SRC_DIR}/synthetic" "${SRC_DIR}/configs/${APP_NAME}.json" > "${RESULT_DIR}/output.log" 2>&1 &
PID=$!

sleep 8 # wait for app init


echo "running ${APP_NAME}..."
PREV_MEM_LIMIT=${MEM_LIMIT_1}
CURR_MEM_LIMIT=${MEM_LIMIT_1}

sleep ${SHRINK_TIME}

for i in $( seq 1 ${NR_STEPS} ); do
  PREV_MEM_LIMIT=${CURR_MEM_LIMIT}
  CURR_MEM_LIMIT=$((${CURR_MEM_LIMIT} - ${STEP_SHRINK_SIZE}))
  ${SCRIPT_DIR}/set_mem_limit.sh ${CURR_MEM_LIMIT}
  echo "mem limit: ${PREV_MEM_LIMIT}->${CURR_MEM_LIMIT}"
  sleep ${STEP_SLEEP_TIME}
done

sleep $((${EXP_DURATION} - ${SHRINK_TIME} - ${SHRINK_DURATION}))

wait ${PID} # wait for process end


echo "collect outputs..."
mv "${APP_NAME}_perf_start.txt" "${RESULT_DIR}/perf_start.txt"
mv "${APP_NAME}_tput.txt" "${RESULT_DIR}/tput.txt"
mv "${APP_NAME}_costs.txt" "${RESULT_DIR}/costs.txt"
mv "${APP_NAME}_gced_mem.txt" "${RESULT_DIR}/gced_mem.txt"
mv "${APP_NAME}_mem.txt" "${RESULT_DIR}/mem.txt"
mv "${APP_NAME}_avg_lat.txt" "${RESULT_DIR}/avg_lat.txt"
mv "${APP_NAME}_p50_lat.txt" "${RESULT_DIR}/p50_lat.txt"
mv "${APP_NAME}_p90_lat.txt" "${RESULT_DIR}/p90_lat.txt"
mv "${APP_NAME}_p99_lat.txt" "${RESULT_DIR}/p99_lat.txt"
mv "${APP_NAME}_perf_start.txt" "${RESULT_DIR}/perf_start.txt"

echo "${EXP_NAME} done."
