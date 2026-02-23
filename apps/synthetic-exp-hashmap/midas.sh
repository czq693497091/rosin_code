echo $1
nohup ./synthetic configs/$1.json > results/exp1/rosin/$1.log 2>&1 &