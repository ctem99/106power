# What runs in petitboot's shell on the machine, fetched by first.py, which puts the lines url=, layer_sum=, bundle_sum=, layer_md5=,
# bundle_md5= and words= before this text. BusyBox's sh of any age; what it lacks is said and gone round.
#   sh machine.sh read    what the work on the Mac needs from the machine: each item is a file and is sent to first.py
#   sh machine.sh load    fetches layer and bundle, compares their sums and gives them to kexec, which does not start them yet
# Everything written lies in $here, in the memory petitboot's Linux runs from; "where" refuses any other place. No file system is
# mounted, no block device is opened, NVRAM, flash and the service processor's settings are not touched: only what /proc and /sys
# show is read. One word is written to the kernel, "1" and "0" to a graphics card's rom file, which opens its ROM for reading.
# Lines for first.py begin with "first: ".
here=/tmp/first
say() { echo "first: $*"; }

where() {
  mkdir -p $here && cd $here || { say "no $here"; exit 1; }
  at='' kind=none
  while read -r _ folder type _; do
    case $here/ in "${folder%/}"/*) [ ${#folder} -lt ${#at} ] || at=$folder kind=$type ;; esac
  done < /proc/mounts
  case $kind in
    tmpfs|rootfs|ramfs) ;;
    *) say "$here is not in memory but on $kind at $at"; exit 1 ;;
  esac
}

sum() { # file: its sha256, or its md5 where there is no sha256sum
  if command -v sha256sum > /dev/null; then set -- $(sha256sum "$1"); else set -- $(md5sum "$1"); fi
  echo "$1"
}

# First by one POST; a wget without --post-file sends the file as numbers in the addresses of many GETs.
send() { # file
  [ -s "$1" ] || { rm -f "$1"; say "nothing in $1"; return; }
  sum=$(sum "$1")
  answer=$(wget -q -O - --post-file="$1" "$url/put/$1" 2> /dev/null)
  case $answer in *"$sum"*) say "sent $1 $(wc -c < "$1") bytes"; return ;; esac
  wget -q -O /dev/null "$url/new/$1"
  gzip -c "$1" > "$1.gz"
  od -An -v -tx1 "$1.gz" | tr -d ' ' | {
    n=0 part=
    while read -r line; do
      part=$part$line n=$((n + 1))
      if [ $n = 48 ]; then wget -q -O /dev/null "$url/add/$1/$part" || break; n=0 part=; fi
    done
    [ -z "$part" ] || wget -q -O /dev/null "$url/add/$1/$part"
  }
  rm -f "$1.gz"
  answer=$(wget -q -O - "$url/end/$1")
  case $answer in *"$sum"*) say "sent $1 $(wc -c < "$1") bytes in pieces" ;; *) say "not sent: $1" ;; esac
}

item() { # name, command: what the command says is the file
  sh -c "$2" > "$1" 2>&1
  send "$1"
}

read_machine() {
  if [ -r /sys/firmware/fdt ]; then
    cat /sys/firmware/fdt > s822.fdt
  else
    say "no /sys/firmware/fdt, the tree as files"
    tar -c -h -f device-tree.tar -C /proc device-tree 2> /dev/null
    send device-tree.tar
  fi
  send s822.fdt
  item versions.txt 'cd /proc/device-tree; for f in model compatible ibm,opal/compatible ibm,firmware-versions/* ibm,opal/firmware/*version openprom/ibm,fw-*; do
    [ ! -f "$f" ] || { echo "$f: $(tr "\0" " " < "$f")"; }; done; cat /proc/version /etc/os-release; kexec --version; busybox | head -n 1'
  item opal.txt 'cat /sys/firmware/opal/msglog'
  item opal-files.txt 'ls -lR /sys/firmware/opal | head -n 200'
  item linux.txt 'dmesg'
  item cpuinfo.txt 'cat /proc/cpuinfo'
  item memory.txt 'cat /proc/meminfo /proc/iomem; ls /sys/devices/system/node /sys/devices/system/cpu'
  item interrupts.txt 'cat /proc/interrupts'
  item running.txt 'cat /proc/cmdline /proc/mounts /proc/partitions /proc/modules; date; uptime; ps'
  item network.txt 'ip addr; ip route; for i in /sys/class/net/*; do echo "$i $(cat $i/address $i/carrier $i/speed 2> /dev/null | tr "\n" " ") $(readlink $i/device)"; done'
  item sensors.txt 'for f in /sys/class/hwmon/hwmon*/*_input /sys/class/hwmon/hwmon*/*_label; do echo "$f $(cat $f)"; done'
  item pci.txt 'lspci -nn; lspci -vvv -nn'
  item pci-config.txt 'for d in /sys/bus/pci/devices/*; do echo "== $d $(cat $d/class $d/vendor $d/device | tr "\n" " ")"; cat $d/resource; od -An -v -tx1 $d/config; done'
  [ ! -r /proc/config.gz ] || { cat /proc/config.gz > linux-config.gz; send linux-config.gz; }
  for d in /sys/bus/pci/devices/*; do
    case $(cat "$d/class") in 0x03*) ;; *) continue ;; esac
    [ -e "$d/rom" ] || { say "no ROM at $d"; continue; }
    name=rom-$(basename "$d" | tr ':' '-')
    echo 1 > "$d/rom" && cat "$d/rom" > "$name"
    echo 0 > "$d/rom"
    send "$name"
  done
  say "processors $(grep -c '^processor' /proc/cpuinfo), $(grep '^timebase' /proc/cpuinfo | tr -d '\t')"
  say "memory $(grep MemTotal /proc/meminfo | tr -s ' ')"
  say "disks: $(ls /sys/block | grep -v '^\(loop\|ram\|dm-\|zram\)' | tr '\n' ' ')"
  say "read"
}

fetch() { # name, sha256, md5
  n=0
  until wget -q -O "$1" "$url/$1"; do
    n=$((n + 1))
    [ $n != 5 ] || { say "not fetched: $1"; exit 1; }
    sleep 3
  done
  got=$(sum "$1")
  [ "$got" = "$2" ] || [ "$got" = "$3" ] || { say "not whole: $1 ($got)"; exit 1; }
  say "fetched $1, $(wc -c < "$1") bytes, the sum is right"
}

load() {
  fetch layer.elf "$layer_sum" "$layer_md5"
  fetch bundle "$bundle_sum" "$bundle_md5"
  # as petitboot does (discover/boot.c): the system call that loads from memory, then the one that takes files
  for way in -l -s; do
    if kexec $way --initrd=$here/bundle "--append=$words" $here/layer.elf; then
      say "loaded by kexec $way"
      return
    fi
  done
  say "not loaded: kexec takes the layer neither by -l nor by -s"
  exit 1
}

where
case $1 in
  read) read_machine ;;
  load) load ;;
esac
