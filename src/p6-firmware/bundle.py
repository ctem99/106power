#!/usr/bin/env python3
"""Makes the one file the firmware layer's `boot` starts a kernel from together with its drivers and a memory disk.

usage: bundle.py -o <bundle> [--drivers <mkext>] [--disk <image>] <kernel>

<kernel> is a mach_kernel for ppc or ppc64, --drivers a driver package (mkext), --disk a disk image that xnu shows as
/dev/md0. Of a fat kernel or a fat mkext the ppc slice is taken, as BootX-81 does (fs.subproj/fs.c LoadThinFatFile); of
a kernel without one the ppc64 slice. The disk image must be whole 4096-byte pages: xnu takes its size in pages
(xnu-1228.15.4 iokit/bsddev/IOKitBSDInit.cpp line 572). The layer reads the file as its initrd: QEMU's -initrd, at most
128 MiB (hw/ppc/pnv.c INITRD_MAX_SIZE), so a larger one is refused.

The format, read by build/openbios-mini/patches/powernv/0020 (macosx.h BUNDLE_*), 32-bit words big-endian: "OSXBUNDL",
version 1, length of the whole file, then offset and length of kernel, driver package and disk (0 and 0 for one left
out), then the Adler-32 sum of the whole file with 0 in the sum's own place (powernv/0180), by which the layer knows a
damaged file; each part starts at a multiple of 4096, the first at 4096.

Exit status: 0 written; 1 refused, with the reason, and nothing written; 2 a usage, read or write error. A file that
is there already is not written over.
"""
import argparse
import os
import struct
import sys
import zlib

MAGIC, VERSION, PAGE = b'OSXBUNDL', 1, 4096
QEMU_INITRD_MAX = 128 << 20
FAT_MAGIC, CPU_TYPE_POWERPC, CPU_TYPE_POWERPC64 = 0xCAFEBABE, 18, 0x01000012
KERNELS = ((0xFEEDFACE, CPU_TYPE_POWERPC), (0xFEEDFACF, CPU_TYPE_POWERPC64))     # magic and cputype


def stop(status, text):
    print('bundle: ' + text, file=sys.stderr)
    sys.exit(status)


def read(path):
    try:
        with open(path, 'rb') as f:
            data = f.read()
    except OSError as e:
        stop(2, 'cannot read %s: %s' % (path, e.strerror))
    if not data:
        stop(1, 'refused: %s is empty' % path)
    return data


def ppc_slice(path, data, cputypes=(CPU_TYPE_POWERPC,)):
    """the slice of a fat file for the first of these processors it has one for, any other file as it is"""
    if len(data) < 8 or struct.unpack_from('>I', data)[0] != FAT_MAGIC:
        return data
    slices = {}
    for i in range(struct.unpack_from('>I', data, 4)[0]):
        if 28 + 20 * i > len(data):
            break
        cputype, _, off, size, _ = struct.unpack_from('>5I', data, 8 + 20 * i)
        slices.setdefault(cputype, (off, size))
    for cputype in cputypes:
        if cputype in slices:
            off, size = slices[cputype]
            if off + size > len(data):
                stop(1, 'refused: the ppc slice of %s runs past its end' % path)
            return data[off:off + size]
    stop(1, 'refused: %s is a fat file without a ppc slice' % path)


def main():
    p = argparse.ArgumentParser(usage=__doc__.split('usage: ')[1].split('\n')[0])
    p.add_argument('-o', dest='out', required=True)
    p.add_argument('--drivers')
    p.add_argument('--disk')
    p.add_argument('kernel')
    a = p.parse_args()

    kernel = ppc_slice(a.kernel, read(a.kernel), (CPU_TYPE_POWERPC, CPU_TYPE_POWERPC64))
    if len(kernel) < 28 or struct.unpack_from('>II', kernel) not in KERNELS:
        stop(1, 'refused: %s is not a ppc or ppc64 Mach-O kernel' % a.kernel)
    drivers = ppc_slice(a.drivers, read(a.drivers)) if a.drivers else b''
    disk = read(a.disk) if a.disk else b''
    if len(disk) % PAGE:
        stop(1, 'refused: %s is %d bytes, not whole pages of %d' % (a.disk, len(disk), PAGE))

    table, body, end = [], [], PAGE
    for part in (kernel, drivers, disk):
        table += [end, len(part)] if part else [0, 0]
        body += [part, bytes(-len(part) % PAGE)]
        end += -(-len(part) // PAGE) * PAGE
    if end > QEMU_INITRD_MAX:
        stop(1, 'refused: %d bytes, more than the %d QEMU takes as -initrd' % (end, QEMU_INITRD_MAX))
    header = MAGIC + struct.pack('>8I', VERSION, end, *table)
    total = zlib.adler32(header.ljust(PAGE, b'\0'))
    for part in body:
        total = zlib.adler32(part, total)
    header += struct.pack('>I', total)

    if os.path.lexists(a.out):
        stop(2, '%s exists already' % a.out)
    part_file = '%s.part-%d' % (a.out, os.getpid())
    try:
        with open(part_file, 'xb') as f:
            f.write(header.ljust(PAGE, b'\0'))
            f.writelines(body)
        os.replace(part_file, a.out)
    except OSError as e:
        if os.path.exists(part_file):
            os.unlink(part_file)
        stop(2, 'cannot write %s: %s' % (a.out, e.strerror))
    print('bundle: %s, %d bytes: kernel %d, driver package %d, disk %d' % (a.out, end, len(kernel), len(drivers), len(disk)))


if __name__ == '__main__':
    main()
