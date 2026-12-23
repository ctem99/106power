#!/bin/sh
# P6: the guest's side of src/p6-xnu/build.sh --host guest, which sends it over ssh to a Leopard 10.5.8 guest with Xcode 3.1.4
# and runs it there as root:
#   mount <folder>   mounts the disk whose volume is XNU at <folder>, so that the paths in the kernel are those of a build on
#                    the Mac; ends what takes the processor from the compilers (Spotlight, sleep)
#   tools <folder> <tag>   builds, with the guest's own compilers, what the tag's makefiles call and Xcode does not bring, from
#                    the sources in <folder>/tools, and installs it where the makefiles look for it: relpath, decomment,
#                    seg_hack, ctfconvert, ctfmerge, ctfdump and kextsymboltool in /usr/local/bin; libkld.a in /usr/local/lib,
#                    against the kernel headers that the tag's makefiles install. What is there already is not built again
#   build <folder> <tag>   starts the build of <folder>/<tag> in the background, RELEASE PPC, one compiler, by the tag's own
#                    makefiles without any variable of ours but MAKEJOBS and WERROR; the objects go to <folder>/<tag>.obj
#   progress <folder>   how many files were compiled, the last line of the log, and after the end "exit <status>"
#   products <folder> <tag>   a tar of the objects, the kernels among them, and the log on stdout
#   shutdown         shuts the guest down
export PATH=/usr/bin:/bin:/usr/sbin:/sbin
umask 022
dir=$2 tag=$3
log=$dir/tools.log
quietly() { echo "+ $*" >> $log; "$@" >> $log 2>&1 || { echo "guest: $1 failed:"; tail -15 $log; exit 1; }; }
make_env() {      # make_env <objects> <products> <make's arguments>: nothing of the caller's environment reaches the makefiles
  obj=$1 dst=$2
  shift 2
  mkdir -p $dir/$obj $dir/$tag.sym
  (cd $dir/$tag && env -i HOME=/var/root LC_ALL=C TZ=UTC PATH=$PATH SRCROOT=$dir/$tag OBJROOT=$dir/$obj SYMROOT=$dir/$tag.sym \
    DSTROOT=$dir/$dst /usr/bin/make WERROR= MAKEJOBS=--jobs=1 TARGET_CONFIGS="RELEASE PPC DEFAULT" "$@")
}

case $1 in
mount)
  mdutil -a -i off > /dev/null 2>&1
  launchctl unload -w /System/Library/LaunchDaemons/com.apple.metadata.mds.plist 2> /dev/null
  killall Spotlight 2> /dev/null
  pmset -a sleep 0 displaysleep 0 disksleep 0 > /dev/null 2>&1
  disk=$(diskutil list | awk '$2 ~ /^Apple_HFS/ && $3 == "XNU" { print $NF }')
  [ -n "$disk" ] || { echo "guest: no disk with the volume XNU"; diskutil list; exit 1; }
  diskutil unmount /dev/$disk > /dev/null 2>&1
  mkdir -p "$dir"
  mount -t hfs /dev/$disk "$dir" || exit 1
  ls "$dir"
  ;;
tools)
  t=$dir/tools
  flags="-O2 -std=gnu89 -w"
  mkdir -p /usr/local/bin /usr/local/lib $dir/o
  : > $log
  objects() {      # objects <folder> <options> -- <files>
    out=$dir/o/$1 options=
    shift
    mkdir -p $out
    while [ "$1" != -- ]; do options="$options $1"; shift; done
    shift
    for f in "$@"; do quietly cc $options -c $f -o $out/$(basename $f .c).o; done
  }
  for n in relpath decomment; do
    [ -x /usr/local/bin/$n ] || quietly cc $flags -o /usr/local/bin/$n $t/boot-72/$n.tproj/$n.c
  done
  if [ ! -x /usr/local/bin/seg_hack ]; then
    d=$t/cctools
    objects seg_hack $flags -I$d/include -- $(ls $d/libstuff/*.c | grep -v '/lto\.c$') $d/misc/seg_hack.c
    echo 'char apple_version[] = "cctools-698.1";' > $dir/o/vers.c
    quietly cc -o /usr/local/bin/seg_hack $dir/o/seg_hack/*.o $dir/o/vers.c
  fi
  if [ ! -x /usr/local/bin/kextsymboltool ]; then
    mkdir -p $dir/o/h/IOKit/kext $dir/o/h/mach-o
    cp $t/iokituser/kext.subproj/*.h $dir/o/h/IOKit/kext/
    : > $dir/o/h/mach-o/kld.h      # included, nothing of it used
    quietly cc $flags -I$dir/o/h -framework CoreFoundation -lstdc++ -o /usr/local/bin/kextsymboltool $t/kst-117.4/kextsymboltool.c
  fi
  if [ ! -x /usr/local/bin/ctfdump ]; then
    d=$t/dtrace c=$t/dtrace/tools/ctfconvert
    options="$flags -D_INT64_TYPE -D_LONGLONG_TYPE -D_ILP32 -I$d/head -I$d/sys -I$d/libelf -I$d/libdwarf -I$d/libdwarf/cmplrs -I$c"
    objects elf $options -- $(ls $d/libelf/*.c | grep -v '/lintsup\.c$')
    objects dwarf $options -- $(ls $d/libdwarf/*.c | grep -v '/malloc_check\.c$')
    # its list of processors has no PowerPC; the text goes into a function that these three programs do not call
    sed 's/^#error Unknown ISA$/strlcpy( buf, "ppc", count );/' $d/darwin_shim.c > $dir/o/darwin_shim.c
    objects ctf $options -- $c/*.c $dir/o/darwin_shim.c
    i=$t/iberty
    objects iberty $flags -DHAVE_STDLIB_H -DHAVE_STRING_H -DHAVE_ALLOCA_H -I$i/include -- \
      $i/libiberty/cplus-dem.c $i/libiberty/cp-demangle.c $i/libiberty/xmalloc.c $i/libiberty/xstrdup.c $i/libiberty/safe-ctype.c
    quietly libtool -static -o $dir/o/lib.a $dir/o/elf/*.o $dir/o/dwarf/*.o $dir/o/iberty/*.o
    program() {      # program <name> <objects>
      n=$1 list=
      shift
      for x in "$@" darwin_shim alist ctf fifo hash iidesc input list memory output stack strtab symbol tdata traverse util; do
        list="$list $dir/o/ctf/$x.o"
      done
      quietly cc -o /usr/local/bin/$n $list $dir/o/lib.a -lz -lstdc++
    }
    program ctfconvert ctfconvert stabs merge st_parse st_bugs dwarf
    program ctfmerge ctfmerge merge utils dwarf st_bugs st_parse stabs barrier
    program ctfdump dump utils
  fi
  if [ ! -f /usr/local/lib/libkld.a ]; then
    make_env headers.obj headers.dst installhdrs >> $log 2>&1 || { echo "guest: installhdrs failed:"; tail -15 $log; exit 1; }
    h=$dir/headers.dst/System/Library/Frameworks/Kernel.framework
    d=$t/kld
    mkdir -p $dir/o/architecture
    cp -R /usr/include/architecture $dir/o/architecture/
    kern="-O -g -I$d/ld -I$d/include -static -DRLD -fno-builtin -finline -fno-keep-inline-functions -fsigned-bitfields
      -force_cpusubtype_ALL -msoft-float -nostdinc -I$h/PrivateHeaders/libsa -I$h/PrivateHeaders -I$h/Headers/libsa
      -I$h/Headers/bsd -I$h/Headers -DKERNEL -DKERNEL_PRIVATE -DAPPLE -DNeXT -DLIBSA_PRIVATE -w
      -idirafter $dir/o/architecture -idirafter $dir/$tag/osfmk -idirafter $dir/$tag/bsd"
    for part in ld:-DKLD libstuff:-DSA_RLD libmacho:-DSA_RLD; do
      p=${part%:*} files=
      for f in $(sed -nE '/^CFILES *=/,/[^\\]$/{s/^CFILES *=//;s/\\$//;p;}' $d/$p/Makefile); do files="$files $d/$p/$f"; done
      objects k-$p $kern ${part#*:} -- $files
    done
    for p in libstuff libmacho; do quietly libtool -static -o $dir/o/$p.a $dir/o/k-$p/*.o; done
    quietly ld -r -o $dir/o/kld.o $dir/o/k-ld/*.o $dir/o/libstuff.a $dir/o/libmacho.a
    quietly nmedit -p $dir/o/kld.o
    quietly /usr/local/bin/seg_hack __KLD $dir/o/kld.o -o $dir/o/libkld.o
    quietly libtool -static -o /usr/local/lib/libkld.a $dir/o/libkld.o
  fi
  ls /usr/local/bin /usr/local/lib
  ;;
build)
  (trap '' HUP; make_env $tag.obj $tag.dst all > $dir/build.log 2>&1; echo $? > $dir/build.rc; sync) > /dev/null 2>&1 < /dev/null &
  ;;
progress)
  echo "$(egrep -c '^(CC|C\+\+|AS|MIG) ' $dir/build.log) files, $(tail -1 $dir/build.log)"
  [ ! -s $dir/build.rc ] || echo "exit $(cat $dir/build.rc)"
  ;;
products)
  cd $dir && gnutar -cf - build.log $tag.obj
  ;;
shutdown)
  shutdown -h now
  ;;
*)
  echo "guest: no such command: $1"
  exit 2
  ;;
esac
