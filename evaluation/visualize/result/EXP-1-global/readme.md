# 1. 1-1_all

local 4GB, far 20GB (1GB local + 4GB far for each applications in avg.)

- all_far: wiredtiger & storageserver enable the far memory. far gain = local gain.
- midas: only local memory 4GB for all applications.

- rosin: wiredtiger & storageserver unable the far memory
- constant: take it as the AIFM.


# 2. 1_3 mem_ratio

## configs
local / far memory ratio
- 4 + 20
- 8 + 16
- 12 + 12
- 16 + 8
- 20 + 4
- 20 + 0 (if needed)

## output
- Overall throughput (ratio to the ideal)
- Throughput and latency of each applications


