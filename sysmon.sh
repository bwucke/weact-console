
#!/usr/bin/env bash

# 26 columns x 8 lines
INTERVAL=1
NET_MAX=12500000 # 100 Mbit/s in bytes/s
NET_IF=""

# Detect default network interface
NET_IF=$(ip route show default 2>/dev/null | awk 'NR==1 {print $5}')

prev_total=0
prev_idle=0
prev_rx=0
prev_tx=0

read_cpu() {
    read -r _ user nice system idle iowait irq softirq steal _ < /proc/stat
    CPU_TOTAL=$((user + nice + system + idle + iowait + irq + softirq + steal))
    CPU_IDLE=$((idle + iowait))

    if (( prev_total > 0 )); then
        local dt=$((CPU_TOTAL - prev_total))
        local di=$((CPU_IDLE - prev_idle))
        CPU=$(( (dt - di) * 100 / dt ))
    else
        CPU=0
    fi

    prev_total=$CPU_TOTAL
    prev_idle=$CPU_IDLE
}

read_mem() {
    local total available
    while read -r key value _; do
        case "$key" in
            MemTotal:) total=$value ;;
            MemAvailable:) available=$value ;;
        esac
    done < /proc/meminfo

    RAM=$(( (total - available) * 100 / total ))
}

read_swap() {
    local total=0 free=0
    while read -r key value _; do
        case "$key" in
            SwapTotal:) total=$value ;;
            SwapFree:) free=$value ;;
        esac
    done < /proc/meminfo

    SWP=0
    (( total > 0 )) && SWP=$(( (total - free) * 100 / total ))
}

read_net() {
    NET=0

    [[ -n "$NET_IF" ]] || return

    local rx tx
    read -r rx < "/sys/class/net/$NET_IF/statistics/rx_bytes"
    read -r tx < "/sys/class/net/$NET_IF/statistics/tx_bytes"

    if (( prev_rx > 0 )); then
        local rate=$(( (rx - prev_rx + tx - prev_tx) / INTERVAL ))
        NET=$(( rate * 100 / NET_MAX ))
        (( NET > 100 )) && NET=100
    fi

    prev_rx=$rx
    prev_tx=$tx
}

read_disk() {
    local used
    used=$(df -P / | awk 'NR==2 {gsub(/%/,"",$5); print $5}')
    SSD=${used:-0}
}

read_temp() {
    TEMP="--"
    local f value

    for f in /sys/class/thermal/thermal_zone*/temp; do
        [[ -r "$f" ]] || continue
        read -r value < "$f"
        if (( value > 0 )); then
            TEMP=$((value / 1000))
            break
        fi
    done
}

read_load() {
    read -r LOAD _ < /proc/loadavg
}

read_uptime() {
    local up
    read -r up _ < /proc/uptime
    up=${up%.*}
    UP="$((up / 86400))d $((up % 86400 / 3600))h $((up % 3600 / 60))m"
}

bar() {
    local value=$1
    local width=15
    local filled=$((value * width / 100))
    (( filled > width )) && filled=$width

    printf -v BAR '%*s' "$filled" ''
    BAR=${BAR// /#}
    printf -v BAR '%-15s' "$BAR"
}

while true; do
    read_cpu
    read_mem
    read_swap
    read_net
    read_disk
    read_temp
    read_load
    read_uptime

    bar "$CPU"
    printf -v L1 'CPU [%-15s] %3d%%' "$BAR" "$CPU"

    bar "$RAM"
    printf -v L2 'RAM [%-15s] %3d%%' "$BAR" "$RAM"

    bar "$SWP"
    printf -v L3 'SWP [%-15s] %3d%%' "$BAR" "$SWP"

    bar "$SSD"
    printf -v L4 'SSD [%-15s] %3d%%' "$BAR" "$SSD"

    bar "$NET"
    printf -v L5 'NET [%-15s] %3d%%' "$BAR" "$NET"

    printf -v L6 'LOAD %-20s' "$LOAD"
    printf -v L7 'TEMP %3s C' "$TEMP"
    printf -v L8 'UP   %-20s' "$UP"

    screen="$L1"$'\n'"$L2"$'\n'"$L3"$'\n'"$L4"$'\n'"$L5"$'\n'"$L6"$'\n'"$L7"$'\n'"$L8"

    printf '\033[H\033[2J%s' "$screen"

    sleep $INTERVAL
done
