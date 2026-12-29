#!/bin/bash
# Run by src/p36-leopard/disk.sh as root in the guest: makes the programs of Mac OS X 10.5.8 that show or count processors tell
# CPUs, chips, cores and threads apart on the 64-bit kernel, and call them POWER8. They were made when a processor was one core
# with one thread, and take one of these numbers for another.
#   System Profiler   a Hardware list of its own: /Library/SystemProfiler/SPHardwareReporter.spreporter, a copy of Mac OS X's
#                     bundle made here with the program SPHardwareReporter (src/p20-kextd/) and its lines in it. It has the same
#                     identifier, so System Profiler takes it in the place of the one in /System/Library
#                     Beside it the parts Cluster, Firmware, Vital Product Data, Sensors and Accelerators, with data types and keys that
#                     Mac OS X has for nothing, 10.5.8, 10.6 and macOS 27 looked through. Every other page is Mac OS X's own
#   About This Mac    (loginwindow) is called About This System in English, after IBM's Power Systems; the other languages keep their
#                     words. It counts hw.packages, as it does for a processor it does not know, and describes one as IBM does, its
#                     cores first and the speed cut after two decimals: 10-core 3.42 GHz POWER8, 2 x 10-core 3.42 GHz POWER8;
#                     a single core is not named: 3.42 GHz POWER8.
#                     The L3 cache is a core's, and below it stand the threads of a core: 8 threads per core, 1 thread per core.
#                     The code is about.s
#   vImage            starts a thread for each hardware thread, not for each core. The shared cache of libraries, which has it too,
#                     is made again; dyld takes a library from the disk whose file is not the one in the cache
#   dtrace            curcpu's cpu_id is the thread's number and cpu_chip the chip's. The kernel's types, /mach_kernel.ctfsys, come
#                     from src/p36-leopard/types.py with the kexts; libdtrace gives the pointers in them the size of the program's
#                     long, and dtrace takes long to have 64 bits unless -arch ppc is given: D programs read a 64-bit kernel
# A file of Mac OS X is changed only when its checksum is that of 10.5.8's. The changed ones no longer match their signature,
# which this system does not ask for when it starts a program.
#
# Usage: levels.sh <folder of the programs SP*Reporter>
# Exits 0 when all is in place, 1 when a file is another than expected or a step fails.
set -euo pipefail

fail() { echo "levels: $*" >&2; exit 1; }
[ $# -eq 1 ] || fail "usage: levels.sh <folder of the programs SP*Reporter>"
programs=$(cd "$1" && pwd)
new=$(mktemp -d /tmp/levels.XXXXXX)
trap 'rm -rf "$new"' EXIT

# take <file> <checksum and size>: a copy of it to change, $copy
take() {
  file=$1 copy=$new/$(basename "$1")
  [ "$(cksum < "$1")" = "$2" ] || fail "$1 is not Mac OS X 10.5.8's: its checksum is $(cksum < "$1"), not $2; nothing of it is changed"
  cp -p "$1" "$copy"
}
code() { printf %s "$2" | xxd -r -p | dd of="$copy" bs=1 seek=$(($1)) conv=notrunc 2> /dev/null; }   # code <offset> <hex>
text() {   # text <offset> <room> <text>: the text and zeros up to the length of the one that was there
  local hex=$(printf %b "$3" | xxd -p | tr -d '\n')
  [ ${#hex} -lt $(($2 * 2)) ] || fail "no room for: $3"
  while [ ${#hex} -lt $(($2 * 2)) ]; do hex=${hex}00; done
  code "$1" "$hex"
}
# the changed copy takes the file's place at once: a new file, by which dyld sees that its cache is older
give() { chown root:wheel "$copy" && mv -f "$copy" "$file" && cksum "$file"; }

# edit <file of names, UTF-16> <sed's arguments>
edit() {
  local f=$1; shift
  iconv -f UTF-16 -t UTF-8 "$f" | sed "$@" | iconv -f UTF-8 -t UTF-16 > "$new/strings"
  plutil -lint -s "$new/strings" || fail "$f does not take the new names"
  cat "$new/strings" > "$f"
}

take /System/Library/CoreServices/loginwindow.app/Contents/MacOS/loginwindow '1728915374 946736'
code 0xb51e8 4800004c             # the G5's branch goes to where hw.packages is read
text 0xd1448 11 POWER8
text 0xd1454 12 POWER8
# about.s, and its two callers: the line of speed and name, the line of the L3 cache
code $((0xb59b8 +   0)) 3800000a7fc903961fde000a4800012c7c0802a6900100089421ffb09081003838c0000038e0000090c1003c90c10040
code $((0xb59b8 +  48)) 38000004900100443881003c38a1004448006441806100383881004038a1004438c0000038e00000480064298061003c
code $((0xb59b8 +  96)) 812100402f890001419c00087c634b9638210050800100087c0803a64e8000207c0802a6900100089421ff40bc610038
code $((0xb59b8 + 144)) 387ffcc03c9f00023884b7204bffff759061004c2f830001409e00103cbf000238a5f52090a10040b8610038382100c0
code $((0xb59b8 + 192)) 800100087c0803a648004a287c0802a6900100089421ff40bc610038429f00057d2802a63869004f3889003c4bffff25
code $((0xb59b8 + 240)) 906100487d2802a639297132200300017d2901949121004cb8610038382100c0800100087c0803a64bfeff0268772e70
code $((0xb59b8 + 288)) 6879736963616c6370755f6d61780068772e6e63707500
code 0xb6078 4bfff9c1
code 0xa013c 48015949
# two formats under names of its own: Finder, System UI Server, Setup Assistant and others read AppleSystemInfo.strings too, and find Mac OS X's lines there
text 0xd1660 19 CoresAndTypeFormat
text 0xd1674 12 2xCPUNumber
give
for f in /System/Library/CoreServices/Resources/*.lproj/AppleSystemInfo.strings; do
  edit "$f" -E -e '/^"2xCPUFormat"/{' -e p -e 's/^"2xCPUFormat"([[:space:]]*=[[:space:]]*).*/"2xCPUNumber"\1"2 x %@";/' -e '}' \
    -e '/^"SpeedAndTypeFormat"/{' -e p -e 's/^"Speed/"Cores/' -e 's/= *"/= "%3$d-core /' -e '}'
  [ "$(iconv -f UTF-16 -t UTF-8 "$f" | grep -cE -e '^"2xCPUNumber".*= "2 x %@";' -e '^"CoresAndTypeFormat".*= "%3[$]d-core %')" = 2 ] || fail "$f has other lines for the processor"
done
# renamed <file> <how many>: the title in a file of text
renamed() {
  [ "$(grep -c '>About This Mac<' "$1")" = "$2" ] || fail "$1 has another title for About This Mac"
  sed 's/>About This Mac</>About This System</' "$1" > "$new/titles"
  cat "$new/titles" > "$1"
}
nib=/System/Library/CoreServices/loginwindow.app/Contents/Resources/English.lproj/AboutThisMac.nib/keyedobjects.nib
plutil -convert xml1 -o "$new/window" "$nib"
renamed "$new/window" 2
# one line more, 14 high, for the threads below the L3 cache: the window, its content, the field, and all that stands above it
placed() {
  [ "$(grep -cF ">$1<" "$new/window")" = 1 ] || fail "the window has another layout: $1"
  sed "s/>$1</>$2</" "$new/window" > "$new/titles"
  cat "$new/titles" > "$new/window"
}
placed '{{412, 449}, {307, 377}}' '{{412, 449}, {307, 391}}'
placed '{{1, 9}, {307, 377}}' '{{1, 9}, {307, 391}}'
placed '{{97, 154}, {171, 14}}' '{{97, 154}, {171, 28}}'
placed '{{0, 168}, {307, 194}}' '{{0, 182}, {307, 194}}'
plutil -convert binary1 -o "$nib" "$new/window"
renamed /System/Library/Frameworks/Carbon.framework/Frameworks/HIToolbox.framework/Resources/English.lproj/StandardMenus.nib/objects.xib 1
for f in /System/Library/CoreServices/loginwindow.app/Contents/Resources/*.lproj/AboutThisMac.strings; do
  edit "$f" -E 's/^("ABOUT_BOX_[A-Z_]*_L3CACHE_FORMAT"[[:space:]]*=[[:space:]]*).*/\1"%@ L3 cache per core\\n%d thread%s per core";/'
  names=$(iconv -f UTF-16 -t UTF-8 "$f")
  [ "$(grep -c '^"ABOUT_BOX_[A-Z_]*_L3CACHE_FORMAT"' <<< "$names")" = "$(grep -cF '"%@ L3 cache per core\n%d thread%s per core";' <<< "$names")" ] ||
    fail "$f has another line for the L3 cache"
done

take /System/Library/Frameworks/Accelerate.framework/Versions/A/Frameworks/vImage.framework/Versions/A/vImage '398916870 4217264'
for at in 0x115fe8 0x24cfe8; do text $at 24 hw.logicalcpu_max; done       # for ppc and for ppc64
give

take /usr/lib/libdtrace.dylib '687631610 1480704'
code 0x21b24 839d0014             # the size of a pointer: the tracing program's, not 2 to the power of 2
give
take /usr/sbin/dtrace '3271731337 205712'
code 0x4150 3c000100              # the architecture when none is given: that of 64-bit programs
give
take /usr/lib/dtrace/sched.d '1339949222 1586'
sed -i '' -e '27s/P->cpu_num;/P->cpu_id;/' -e '29s/P->cpu_num;.*/P->processor_set->pset_chip;/' "$copy"
give
take /usr/lib/dtrace/darwin.d '3507870175 13016'
sed -i '' '300,301s/->cpu_num/->cpu_id/' "$copy"
give

from=/System/Library/SystemProfiler/SPPlatformReporter.spreporter
to=/Library/SystemProfiler/SPHardwareReporter.spreporter
rm -rf "$to" && mkdir -p /Library/SystemProfiler
ditto "$from" "$to"
rm -r "$to/Contents/_CodeSignature" "$to/Contents/MacOS/SPPlatformReporter"
[ ! -e "$to/Contents/CodeResources" ] && [ ! -L "$to/Contents/CodeResources" ] || rm "$to/Contents/CodeResources"
install -m 755 "$programs/SPHardwareReporter" "$to/Contents/MacOS/SPHardwareReporter"
for key in CFBundleExecutable CFBundleName NSPrincipalClass; do
  /usr/libexec/PlistBuddy -c "Set :$key SPHardwareReporter" "$to/Contents/Info.plist"
done
# lines of its own: their place in the list, and their names, in English everywhere, or those of a line of Mac OS X in each language (=<key>). Of two lines
# with one place the key first in the alphabet comes first: l1d_cache_core before Mac OS X's l2_cache_core
while read -r key order name; do
  /usr/libexec/PlistBuddy -c "Delete :$key" "$to/Contents/Resources/SPProperties.plist" > /dev/null 2>&1 || true
  /usr/libexec/PlistBuddy -c "Add :$key dict" -c "Add :$key:_order string $order" "$to/Contents/Resources/SPProperties.plist"
  case $name in
    =*) printf '/^"*%s"* *=/d\n/^"*%s"* *=/{\np\ns/%s/%s/\n}\n' "$key" "${name#=}" "${name#=}" "$key" >> "$new/lines" ;;
    *) printf '"%s" = "%s";\n' "$key" "$name" >> "$new/names" ;;
  esac
done << 'E'
system_name 10 =machine_name
system_model 11 =machine_model
packages 20 =number_cpus
number_chips 21 Number Of Chips
number_threads 23 Total Number Of Threads
threads_core 24 Threads (per core)
l1i_cache_core 25 L1 Instruction Cache (per core)
l1d_cache_core 26 L1 Data Cache (per core)
l3_cache_core 27 L3 Cache (per core)
l3_cache_cpu 28 L3 Cache (per CPU)
l4_cache 29 L4 Cache
E
# entries of Mac OS X's reporter that the page says otherwise: programs find them in the XML, the page has no line for them
for key in machine_name machine_model number_cpus l2_cache_size l3_cache_size bus_speed; do
  /usr/libexec/PlistBuddy -c "Add :$key:org.106power.notShown bool true" "$to/Contents/Resources/SPProperties.plist"
done
for f in "$to"/Contents/Resources/*.lproj/Localizable.strings; do
  edit "$f" -f "$new/lines" -e "\$r $new/names"
  [ "$(iconv -f UTF-16 -t UTF-8 "$f" | grep -cE '^"?(system_name|system_model|packages)"? *=')" = 3 ] || fail "$f has other names for the lines"
done
plutil -lint "$to/Contents/Info.plist" "$to/Contents/Resources/SPProperties.plist"
cksum "$to/Contents/MacOS/SPHardwareReporter"

buddy() { /usr/libexec/PlistBuddy "$@" > /dev/null; }
# program <program> <bundle>: the bundle's program, and the names under which its Info.plist has it
program() {
  mkdir -p "$2/Contents/MacOS"
  install -m 755 "$programs/$1" "$2/Contents/MacOS/$1"
  buddy -c "Set :CFBundleExecutable $1" -c "Set :CFBundleName $1" -c "Set :NSPrincipalClass $1" "$2/Contents/Info.plist"
}
# lines <bundle>: from stdin the lines of a page, "key order how name": their place in the list, how they are shown (c, a column of the table
# above; o, the column whose entries lie in each other; s, a line with a serial number, which a short report leaves out; - for none), and
# their names, which go to $new/names, one with a blank at its end in quotation marks. An order of - is a text without a place: a value, or a
# sentence
lines() {
  local key order how name plist=$1/Contents/Resources/SPProperties.plist
  : > "$new/names"
  while read -r key order how name; do
    if [ "$order" != - ]; then
      buddy -c "Add :$key dict" -c "Add :$key:_order string $order" "$plist"
      case $how in *c*) buddy -c "Add :$key:_isColumn string YES" "$plist" ;; esac
      case $how in *o*) buddy -c "Add :$key:_isOutlineColumn string YES" "$plist" ;; esac
      case $how in *s*) buddy -c "Add :$key:_detailLevel string 0" "$plist" ;; esac
    fi
    case $name in \"*\") ;; *) name=\"$name\" ;; esac
    printf '"%s" = %s;\n' "$key" "$name" >> "$new/names"
  done
}
# whole <bundle>: its files are well made
whole() {
  plutil -lint "$1/Contents/Info.plist" "$1/Contents/Resources/SPProperties.plist" "$1/Contents/Resources/English.lproj/Localizable.strings"
  cksum "$1"/Contents/MacOS/*
}

# page <program> <data type> [<bundle>]: a part below Hardware, made as the part Disc Burning is, with the program and, from stdin, its lines,
# behind those of another bundle when one is given. The sentences are those of ATA, Serial-ATA and SAS for what a machine has not and for
# what cannot be read
page() {
  local to=/Library/SystemProfiler/$1.spreporter
  rm -rf "$to"
  mkdir -p "$to/Contents/Resources/English.lproj"
  cp /System/Library/SystemProfiler/SPDiscBurningReporter.spreporter/Contents/Info.plist "$to/Contents/"
  program "$1" "$to"
  buddy -c "Set :CFBundleIdentifier org.106power.SystemProfiler.$1" -c "Set :SPDataType $2" "$to/Contents/Info.plist"
  : > "$new/texts"
  if [ $# -gt 2 ]; then
    cp "$3/Contents/Resources/SPProperties.plist" "$to/Contents/Resources/"
    iconv -f UTF-16 -t UTF-8 "$3/Contents/Resources/English.lproj/Localizable.strings" | grep -v '^SPHardwareDataType' > "$new/texts"
  fi
  lines "$to"
  cat "$new/names" >> "$new/texts"
  iconv -f UTF-8 -t UTF-16 "$new/texts" > "$to/Contents/Resources/English.lproj/Localizable.strings"
  whole "$to"
}
# a node has the lines of the Hardware list, by its names and in its order, and those of Software and Network as Mac OS X names them
page SPClusterReporter SPClusterDataType /Library/SystemProfiler/SPHardwareReporter.spreporter << 'E'
_name 0 c Node Name
node_state 1 c State Of Node
_cpus 2 c CPUs
_cores 3 c Cores
_threads 4 c Threads
_memory 5 c Memory
node_local 6 - Local Node
node_contact 7 - Last Contact
node_uuid 8 s Node UUID
node_host 9 - Host Of Node
node_partition 9 - Partition
cluster_name 1 - Cluster Name
cluster_uuid 2 s Cluster UUID
cluster_nodes 3 - Number Of Nodes In Cluster
cluster_nodes_up 4 - Number Of Nodes Up
cluster_cpus 5 - Total Number Of CPUs In Cluster
cluster_cores 6 - Total Number Of Cores In Cluster
cluster_threads 7 - Total Number Of Threads In Cluster
cluster_memory 8 - Total Memory In Cluster
os_version 110 - System Version
kernel_version 120 - Kernel Version
uptime 130 - Time since boot
node_programs 140 - Programs
interface 1 - BSD Device Name
ethernet_address 2 s Ethernet Address
ip_address 3 - IPv4 Addresses
ipv6_addresses 4 - IPv6 Addresses
link_cable 5 - Cable Type
link_speed 6 - Speed
link_status 7 - Status
link_rtt 8 - Smoothed RTT To Node
SPClusterDataType - - Cluster
cluster_overview - - Cluster Overview
uptime_days_format - - "%d days "
uptime_one_day_format - - 1 day
uptime_hours_and_minutes_format - - %d:%02d
uptime_minutes_format - - %d minutes
uptime_one_minute_format - - 1 minute
uptime_seconds_format - - %d seconds
no_info_found - - This system does not contain any cluster nodes. If you have any cluster nodes installed, please check that they are connected and powered on.
reporter_error - - There was an error while scanning for cluster nodes.
E
page SPFirmwareReporter SPFirmwareDataType << 'E'
SPFirmwareDataType - - Firmware
_name 10 c Component
firmware_version 20 c Version
firmware_temporary 30 - Temporary Side
firmware_permanent 40 - Permanent Side
no_info_found - - This system does not contain any firmware components. If you have any firmware components installed, please check that they are connected and powered on.
reporter_error - - There was an error while scanning for firmware components.
E
page SPVitalProductDataReporter SPVitalProductDataType << 'E'
SPVitalProductDataType - - Vital Product Data
_name 10 co Part
vpd_description 20 c Description
vpd_place 30 c Location
vpd_location 40 s Location Code
vpd_ccin 50 - CCIN
vpd_fru 60 - FRU Number
vpd_part 70 - Part Number
vpd_l4_cache 75 - L4 Cache
vpd_serial 80 s Serial Number
vpd_identify 85 - Service Indicator (Identify)
vpd_fault 90 - Service Indicator (Fault)
vpd_attention 100 - System Attention Indicator
on - - On
off - - Off
no_info_found - - This system does not contain any parts with vital product data. If you have any parts with vital product data installed, please check that they are connected and powered on.
reporter_error - - There was an error while scanning for parts with vital product data.
E
page SPSensorsReporter SPSensorsDataType << 'E'
SPSensorsDataType - - Sensors
_name 10 co Sensor
sensor_value 20 c Value
sensor_status 30 c Status
sensor_minimum 40 - Minimum
sensor_maximum 50 - Maximum
sensor_location 60 s Location Code
temperatures - - Temperatures
fans - - Fans
power_supplies - - Power Supplies
ok - - OK
fault - - Fault
warning - - Warning
critical - - Critical
fatal - - Fatal
no_info_found - - This system does not contain any sensors. If you have any sensors installed, please check that they are connected and powered on.
reporter_error - - There was an error while scanning for sensors.
E
page SPAcceleratorsReporter SPAcceleratorsDataType << 'E'
SPAcceleratorsDataType - - Accelerators
_name 10 c Accelerator
accelerator_used 20 c Used By Mac OS X
accelerator_engines 30 - Number Of Engines
accelerator_cores 40 - Number Of Cores
accelerator_chips 50 - Number Of Chips
842 - - Memory Compression (842)
gzip - - Compression (gzip)
aes - - Encryption (AES)
rng - - Random Number Generator
no - - No
no_info_found - - This system does not contain any accelerators. If you have any accelerators installed, please check that they are connected and powered on.
reporter_error - - There was an error while scanning for accelerators.
E
chown -R root:wheel /Library/SystemProfiler
chmod -R u=rwX,go=rX /Library/SystemProfiler

update_dyld_shared_cache -arch ppc
ls -l /var/db/dyld
