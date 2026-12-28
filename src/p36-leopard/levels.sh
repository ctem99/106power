#!/bin/bash
# Run by src/p36-leopard/disk.sh as root in the guest: makes the programs of Mac OS X 10.5.8 that show or count processors tell
# CPUs, chips, cores and threads apart on the 64-bit kernel, and call them POWER8. They were made when a processor was one core
# with one thread, and take one of these numbers for another.
#   System Profiler   a Hardware list of its own: /Library/SystemProfiler/SPHardwareReporter.spreporter, a copy of Mac OS X's
#                     bundle made here with the program SPHardwareReporter (src/p20-kextd/) and its lines in it. It has the same
#                     identifier, so System Profiler takes it in the place of the one in /System/Library
#                     Beside it the part Cluster, /Library/SystemProfiler/SPClusterReporter.spreporter
#   About This Mac    (loginwindow) is called About This System in English, after IBM's Power Systems; the other languages keep their
#                     words. It counts hw.packages, as it does for a processor it does not know, and describes one as IBM does, its
#                     cores first and the speed cut after two decimals: 10-core 3.42 GHz POWER8, 2 x 10-core 3.42 GHz POWER8;
#                     a single core is not named: 3.42 GHz POWER8.
#                     The L3 cache is a core's, and below it stand the threads of a core. The code is about.s
#   vImage            starts a thread for each hardware thread, not for each core. The shared cache of libraries, which has it too,
#                     is made again; dyld takes a library from the disk whose file is not the one in the cache
#   dtrace            curcpu's cpu_id is the thread's number and cpu_chip the chip's. The kernel's types, /mach_kernel.ctfsys, come
#                     from src/p36-leopard/types.py with the kexts; libdtrace gives the pointers in them the size of the program's
#                     long, and dtrace takes long to have 64 bits unless -arch ppc is given: D programs read a 64-bit kernel
# A file of Mac OS X is changed only when its checksum is that of 10.5.8's. The changed ones no longer match their signature,
# which this system does not ask for when it starts a program.
#
# Usage: levels.sh <SPHardwareReporter> <SPClusterReporter>
# Exits 0 when all is in place, 1 when a file is another than expected or a step fails.
set -euo pipefail

fail() { echo "levels: $*" >&2; exit 1; }
[ $# -eq 2 ] || fail "usage: levels.sh <SPHardwareReporter> <SPClusterReporter>"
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
code $((0xb59b8 +   0)) 3800000a7fc903961fde000a4800012c7c0802a6900100089421ffb090810038380000009001003c9001004038000004
code $((0xb59b8 +  48)) 900100443881003c38a1004438c0000038e000004800643d806100383881004038a1004438c0000038e0000048006425
code $((0xb59b8 +  96)) 8061003c812100402f890001419c00087c634b9638210050800100087c0803a64e8000207c0802a6900100089421ff40
code $((0xb59b8 + 144)) bc610038387ffcb03c9f00023884b7204bffff719061004c2f830001409e00103cbf000238a5f52090a10040b8610038
code $((0xb59b8 + 192)) 382100c0800100087c0803a648004a247c0802a6900100089421ff40bc610038429f00057d2802a63869003b38890028
code $((0xb59b8 + 240)) 4bffff2190610048b8610038382100c0800100087c0803a64bfeff0268772e706879736963616c6370755f6d61780068
code $((0xb59b8 + 288)) 772e6c6f676963616c6370755f6d617800
code 0xb6078 4bfff9c5
code 0xa013c 4801594d
# two formats under names of its own: Finder, System UI Server, Setup Assistant and others read AppleSystemInfo.strings too, and find Mac OS X's lines there
text 0xd1660 19 CoresAndTypeFormat
text 0xd1674 12 2xCPUNumber
give
for f in /System/Library/CoreServices/Resources/*.lproj/AppleSystemInfo.strings; do
  edit "$f" -E -e '/^"2xCPUFormat"/{' -e p -e 's/^"2xCPUFormat"([[:space:]]*=[[:space:]]*).*/"2xCPUNumber"\1"2 x %@";/' -e '}' \
    -e '/^"SpeedAndTypeFormat"/{' -e p -e 's/^"Speed/"Cores/' -e 's/= *"/= "%3$d-core /' -e '}'
  [ "$(iconv -f UTF-16 -t UTF-8 "$f" | grep -cF -e '= "2 x %@";' -e '= "%3$d-core %')" = 2 ] || fail "$f has other lines for the processor"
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
  edit "$f" -E 's/^("ABOUT_BOX_[A-Z_]*_L3CACHE_FORMAT"[[:space:]]*=[[:space:]]*).*/\1"%@ L3 cache per core\\n%d threads per core";/'
  names=$(iconv -f UTF-16 -t UTF-8 "$f")
  [ "$(grep -c '^"ABOUT_BOX_[A-Z_]*_L3CACHE_FORMAT"' <<< "$names")" = "$(grep -cF '"%@ L3 cache per core\n%d threads per core";' <<< "$names")" ] ||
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
install -m 755 "$1" "$to/Contents/MacOS/SPHardwareReporter"
for key in CFBundleExecutable CFBundleName NSPrincipalClass; do
  /usr/libexec/PlistBuddy -c "Set :$key SPHardwareReporter" "$to/Contents/Info.plist"
done
# lines of its own: their place in the list, and their names, in English everywhere, or those of a line of Mac OS X in each language (=<key>)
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
l3_cache_core 27 L3 Cache (per core)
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

# the part Cluster, made as the part Disc Burning is; its sentences are those of ATA, Serial-ATA and SAS for what a machine has not. A node has the lines
# of the Hardware list above, by its names and in its order, and those of Software and Network as Mac OS X names them
hardware=$to/Contents/Resources
disc=/System/Library/SystemProfiler/SPDiscBurningReporter.spreporter
to=/Library/SystemProfiler/SPClusterReporter.spreporter
rm -rf "$to" && mkdir -p "$to/Contents/MacOS" "$to/Contents/Resources/English.lproj"
install -m 755 "$2" "$to/Contents/MacOS/SPClusterReporter"
cp "$disc/Contents/Info.plist" "$to/Contents/"
/usr/libexec/PlistBuddy -c "Set :CFBundleExecutable SPClusterReporter" -c "Set :CFBundleName SPClusterReporter" -c "Set :NSPrincipalClass SPClusterReporter" \
  -c "Set :CFBundleIdentifier org.106power.SystemProfiler.SPClusterReporter" -c "Set :SPDataType SPClusterDataType" "$to/Contents/Info.plist"
cp "$hardware/SPProperties.plist" "$to/Contents/Resources/"
iconv -f UTF-16 -t UTF-8 "$hardware/English.lproj/Localizable.strings" | grep -v '^SPHardwareDataType' > "$new/cluster"
# a line: its place, c for a column of the table or 0 for one of the full profile alone, its name
while read -r key order kind name; do
  /usr/libexec/PlistBuddy -c "Add :$key dict" -c "Add :$key:_order string $order" "$to/Contents/Resources/SPProperties.plist"
  [ "$kind" != c ] || /usr/libexec/PlistBuddy -c "Add :$key:_isColumn string YES" "$to/Contents/Resources/SPProperties.plist"
  [ "$kind" != 0 ] || /usr/libexec/PlistBuddy -c "Add :$key:_detailLevel string 0" "$to/Contents/Resources/SPProperties.plist"
  printf '"%s" = "%s";\n' "$key" "$name" >> "$new/cluster"
done << 'E'
_name 0 c Node Name
node_state 1 c State Of Node
_cpus 2 c CPUs
_cores 3 c Cores
_threads 4 c Threads
_memory 5 c Memory
node_local 6 - Local Node
node_contact 7 - Last Contact
node_uuid 8 0 Node UUID
node_host 9 - Host Of Node
node_partition 9 - Partition
cluster_name 1 - Cluster Name
cluster_uuid 2 0 Cluster UUID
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
ethernet_address 2 0 Ethernet Address
ip_address 3 - IPv4 Addresses
ipv6_addresses 4 - IPv6 Addresses
link_cable 5 - Cable Type
link_speed 6 - Speed
link_status 7 - Status
link_rtt 8 - Smoothed RTT To Node
E
cat >> "$new/cluster" << 'E'
SPClusterDataType = "Cluster";
cluster_overview = "Cluster Overview";
uptime_days_format = "%d days ";
uptime_one_day_format = "1 day";
uptime_hours_and_minutes_format = "%d:%02d";
uptime_minutes_format = "%d minutes";
uptime_one_minute_format = "1 minute";
uptime_seconds_format = "%d seconds";
no_info_found = "This system does not contain any cluster nodes. If you have any cluster nodes installed, please check that they are connected and powered on.";
reporter_error = "There was an error while scanning for cluster nodes.";
E
iconv -f UTF-8 -t UTF-16 "$new/cluster" > "$to/Contents/Resources/English.lproj/Localizable.strings"
plutil -lint "$to/Contents/Info.plist" "$to/Contents/Resources/SPProperties.plist" "$to/Contents/Resources/English.lproj/Localizable.strings"
cksum "$to/Contents/MacOS/SPClusterReporter"
chown -R root:wheel /Library/SystemProfiler
chmod -R u=rwX,go=rX /Library/SystemProfiler

update_dyld_shared_cache -arch ppc
ls -l /var/db/dyld
