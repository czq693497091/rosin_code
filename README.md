# Rosin


The code repository for Rosin. 


## Getting Started

### System Requirements
Rosin' code base assumes an x86-64 CPU architecture and the system is designed to run on Ubuntu 22.04, but it should also be compatible with other Linux distributions.

### Dependencies

Rosin is developed in C++ and requires compilers with C++ 17 support (`std=c++1z`). 

* gcc (>= 11)
* g++ (>= 11)
* Boost (>= 1.79.0)

### Poco installation
```bash
sudo apt-get update
sudo apt-get install build-essential cmake git libssl-dev
git clone https://github.com/pocoproject/poco.git
cd poco
mkdir cmake-build
cd cmake-build
cmake ..
cmake --build . --config Release
sudo cmake --build . --target install
export LD_LIBRARY_PATH=/usr/local/lib:$LD_LIBRARY_PATH
```

### Compile Rosin
```bash
./scripts/build.sh
```
The script will build the Rosin library, the Rosin coordinator (daemon), and all associated unit tests. This compilation typically completes within less than one minute.

Users can also build Rosin manually:
```bash
# Rosin C++ static library, Rosin coordinator (daemon), and unit tests.
make -j

# Rosin C library and bindings
cd bindings/c
make -j
make install # this will install the lib into bindings/c/lib
```

### Compile Ported Applications
We have also ported several applications to Rosin under the `apps` directory. We have also offered the `apps/build.sh` script for automated compilation.

```bash
cd apps/
./build_all.sh
# The compiled executables are under each application's directory, respectively.
```

### Run
Before running any application, one needs to start the Rosin coordinator on the host machine. The coordinator is responsible for managing the memory allocation and coordinate all running applications.

```bash
./scripts/run_daemon.sh
# Example terminal outputs:
# [kInfo]: Daemon starts listening...
```
By default, the Rosin coordinator is configured to utilize all available memory on the server. This is recommended because it maximized the utility for applications. However, for users who wish to manage system resources more conservatively, there is an option to set a hard limit on the maximum memory capacity that Rosin can harvest:
```bash
./scripts/set_memory_limit.sh <memory limit in MB>
```

With the Rosin coordinator running, users can launch applications and take advantage of soft state. Below is an example of how to start a storage server application ported to work with Rosin:
```bash
cd apps/storage
./setup_disk.sh  # Setup the disk to be served.
./storage_server
```
Users can run more applications following a similar process.

## Repo Structure

```txt
Github Repo Root
├── apps        # Ported applications.
├── bin         # Compiled unit tests.
├── bindings    # Bindings for the other languages. Currently only C is supported.
├── config      # Configuration files for the Rosin coordinator(daemon).
├── daemon      # Rosin coordinator that runs as a daemon process.
├── exp         # Scripts and instructions to reproduce results in the paper.
├── inc         # Rosin header files.
├── koord       # Rosin coordinator kernel module.
├── lib         # Compiled Rosin library.
├── LICENSE     # Rosin is open-sourced under the Apache-2.0 License.
├── Makefile    # For building the Rosin library and unit tests.
├── scripts     # Scripts to faciliate developing and using Rosin.
├── src         # Rosin source code.
└── test        # Unit tests for individual Rosin components.
```