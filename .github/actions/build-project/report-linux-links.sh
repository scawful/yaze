#!/usr/bin/env bash
# Run beside the build so samples reach the job log while Ninja is linking.
set -u

cgroup=$(awk -F: '$1 == 0 {print $3; exit}' /proc/self/cgroup)
while sleep 5; do
  if ! linkers=$(ps -C ld,ld.bfd,ld.gold,ld.lld -o pid=,rss=,comm=); then
    continue
  fi
  printf '[linux-link] %s (PID, RSS KiB, command)\n%s\n' \
    "$(date -u +%FT%TZ)" "$linkers"
  awk '/^(MemAvailable|SwapFree):/ {print}' /proc/meminfo
  for metric in memory.current memory.max memory.events; do
    path="/sys/fs/cgroup${cgroup%/}/$metric"
    if [[ "$cgroup" == /* && -r "$path" ]]; then
      printf '[linux-link] cgroup %s\n' "$metric"
      cat "$path"
    fi
  done
  df -Pk .
  df -Pi .
done
