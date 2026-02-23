#!/bin/bash
# params: APP_NAME EXP_DURATION(min) SHRINK_TIME(min) SHRINK_DURATION(min)

APP_NAME=$1

# SCRIPT_DIR=$( cd -- "$( dirname -- "${BASH_SOURCE[0]}" )" && pwd )
# SRC_DIR=$( cd -- "${SCRIPT_DIR}/.." && pwd )
RESULT_DIR=./results/constant-${APP_NAME}
mkdir -p $RESULT_DIR
# sleep 2 # wait for mem limit update
echo $PWD
echo $RESULT_DIR
echo "collect outputs..."
mv "${APP_NAME}_tput.txt" "${RESULT_DIR}/tput.txt"
mv "${APP_NAME}_mem.txt" "${RESULT_DIR}/mem.txt"
mv "${APP_NAME}_avg_lat.txt" "${RESULT_DIR}/avg_lat.txt"
mv "${APP_NAME}_p50_lat.txt" "${RESULT_DIR}/p50_lat.txt"
mv "${APP_NAME}_p90_lat.txt" "${RESULT_DIR}/p90_lat.txt"
mv "${APP_NAME}_p99_lat.txt" "${RESULT_DIR}/p99_lat.txt"
mv "${APP_NAME}_perf_start.txt" "${RESULT_DIR}/perf_start.txt"
mv "${APP_NAME}_costs.txt" "${RESULT_DIR}/costs.txt"
mv "${APP_NAME}_gced_mem.txt" "${RESULT_DIR}/gced_mem.txt"

