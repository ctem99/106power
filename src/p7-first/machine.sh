# What runs in petitboot's shell on the machine. first.sh and first.py put these lines before this text: url= (empty when the machine does
# not reach the Mac), layer_sum=, bundle_sum=, layer_md5=, bundle_md5= and words=. It takes BusyBox's sh and tools as petitboot of 2017
# has them (Buildroot 2016.05, BusyBox 1.24.2, kexec-lite of June 2017); what a later one lacks is said and gone round.
#   sh machine.sh read           what the work on the Mac needs from the machine: each item is a file and is sent to first.py
#   sh machine.sh load [folder]  takes layer and bundle from that folder or from the Mac, compares their sums and gives them to kexec,
#                                which does not start them yet
#   sh machine.sh disk <path>    prints the folder <path> of a Linux on the disk at SCSI 0:2:2, where petitboot has it mounted
# Everything written lies in $here, in the memory petitboot's Linux runs from; "where" refuses any other place. No file system is
# mounted, no block device is opened, NVRAM, flash and the service processor's settings are not touched: only what /proc, /sys and
# petitboot's own read-only mounts show is read. One word is written to the kernel, "1" and "0" to a graphics card's rom file, which
# opens its ROM for reading. Lines for first.py begin with "first: ".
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

# By one POST; where wget does not take --post-file (BusyBox 1.33.0) the file goes as numbers in the addresses of many GETs; without a
# network the numbers of a small file go over the console.
numbers() { gzip -c "$1" | hexdump -v -e '48/1 "%02x" "\n"' | tr -d ' '; }
send() { # file, "console" when it is worth that way
  [ -s "$1" ] || { rm -f "$1"; say "nothing in $1"; return; }
  if [ -z "$url" ]; then
    [ "$2" = console ] || return
    echo "first= $1 begin"
    numbers "$1" | while read -r line; do echo "first= $1 $line"; done
    echo "first= $1 end $(sum "$1")"
    return
  fi
  sum=$(sum "$1")
  answer=$(wget -q -O - --post-file="$1" "$url/put/$1" 2> /dev/null)
  case $answer in *"$sum"*) say "sent $1 $(wc -c < "$1") bytes"; return ;; esac
  wget -q -O /dev/null "$url/new/$1"
  numbers "$1" | {
    n=0 part=
    while read -r line; do
      part=$part$line n=$((n + 1))
      if [ $n = 16 ]; then wget -q -O /dev/null "$url/add/$1/$part" || break; n=0 part=; fi
    done
    [ -z "$part" ] || wget -q -O /dev/null "$url/add/$1/$part"
  }
  answer=$(wget -q -O - "$url/end/$1")
  case $answer in *"$sum"*) say "sent $1 $(wc -c < "$1") bytes in pieces" ;; *) say "not sent: $1" ;; esac
}

item() { # name, command: what the command says is the file
  [ -n "$url" ] || return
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
  send s822.fdt console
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
  item disks.txt 'for d in /sys/class/scsi_device/*; do echo "${d##*/} $(ls $d/device/block 2> /dev/null) $(cat $d/device/vendor $d/device/model | tr "\n" " ") $(cat $d/device/block/*/size 2> /dev/null)"; done'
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
  say "surveillance: $(grep -i 'surv' /sys/firmware/opal/msglog | tail -n 3 | tr '\n' ' '); $(for f in /sys/firmware/opal/sysparams/*surv*; do echo "${f##*/} $(od -An -tx1 "$f")"; done 2> /dev/null)"
  say "read"
}

# The disk is found by its SCSI address on the machine's own SAS adapter, never by its letter, which changes from start to start
disk() { # path
  for d in /sys/class/scsi_device/*:2:2:0; do
    host=${d##*/} host=${host%%:*}
    [ "$(cat /sys/class/scsi_host/host$host/proc_name 2> /dev/null)" = ipr ] || continue
    for name in "$d"/device/block/*; do
      for at in /var/petitboot/mnt/dev/"${name##*/}"*; do
        [ -f "$at/$1/bundle" ] && { echo "first= disk $at/$1"; return; }
      done
    done
  done
  say "no $1 on a file system petitboot has mounted from SCSI 0:2:2"
  exit 1
}

right() { # file, sha256, md5
  got=$(sum "$1")
  [ "$got" = "$2" ] || [ "$got" = "$3" ]
}

fetch() { # name, sha256, md5, folder
  if [ -n "$4" ] && [ -f "$4/$1" ]; then
    # into memory first: petitboot takes its mounts away before the kexec
    cat "$4/$1" > "$1" && right "$1" "$2" "$3" && { say "$1 from $4, $(wc -c < "$1") bytes, the sum is right"; return; }
    say "$4/$1 is not the one of this start"
  fi
  [ -n "$url" ] || { say "not there: $1"; exit 1; }
  n=0
  until wget -q -O "$1" "$url/$1"; do
    n=$((n + 1))
    [ $n != 5 ] || { say "not fetched: $1"; exit 1; }
    sleep 3
  done
  right "$1" "$2" "$3" || { say "not whole: $1 ($got)"; exit 1; }
  say "fetched $1, $(wc -c < "$1") bytes, the sum is right"
}

load() { # folder or nothing
  fetch layer.elf "$layer_sum" "$layer_md5" "$1"
  fetch bundle "$bundle_sum" "$bundle_md5" "$1"
  # as petitboot does (discover/boot.c): -l, the only way of 2017; a later kernel that is locked down takes files alone, by -s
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
  load) load "$2" ;;
  disk) disk "$2" ;;
esac
