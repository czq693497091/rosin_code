make -j
cd apps/synthetic
./build.sh
cd ../../
./scripts/run_daemon.sh
