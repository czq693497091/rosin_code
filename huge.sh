sudo cat /sys/kernel/mm/transparent_hugepage/enabled
sudo echo always > /sys/kernel/mm/transparent_hugepage/enabled
sudo echo 4096 > /proc/sys/vm/nr_hugepages
