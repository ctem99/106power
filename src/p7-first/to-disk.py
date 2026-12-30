#!/usr/bin/env python3
"""Brings a startup disk of src/p35-startup, a raw image as large as the machine's disk, onto one of the project's volumes on the S822.

  to-disk.py send <disk.raw>                                         on this Mac: writes a stream to stdout
  to-disk.py look <SCSI address> <device id>                         on the machine, as root: says what it finds, writes nothing
  to-disk.py write <SCSI address> <device id> < stream               the same, then writes and compares

Together:  to-disk.py send <disk.raw> | ssh root@<machine> "python3 to-disk.py write 0:2:5 <device id>"

send takes only what holds something: the partition table and its copy at the disk's end, the whole startup partition, and of the Mac OS X
volume the blocks its own allocation map has as taken, with its two headers. The rest is free space of the volume, which stays on the
machine's disk as it was. Zeros in a taken block are sent as zeros, since the disk may hold something else there.
write refuses every address but 0:2:3, 0:2:5 and 0:2:6, a volume whose device_id is not the given one (when a volume is missing the numbers move),
one with AIX's label (C9C2D4C1 at sector 0, "_LVM" at sector 7), one that is mounted, swap or held by another device, and one of another size than
the image. The volume is found by its address below the SAS adapter, never by its letter. It is opened so that nothing else can have it
(O_EXCL), and all of it is looked at again after that and before the first write. At the end every piece is read back from the disk itself and
the sha256 of all of them is compared with the one of the stream.
TO_DISK_ROOT=<folder>: another / for /sys, /proc and /dev, for a trial. Exits 0; 1 refused or failed; 2 on usage.
"""
import concurrent.futures, glob, hashlib, os, struct, subprocess, sys, time, uuid, zlib

ROOT = os.environ.get("TO_DISK_ROOT", "")
OURS = ("0:2:3", "0:2:5", "0:2:6")
MAGIC = b"P7DISK1\n"
PIECE = 1 << 20
SECTOR = 512
HFS = uuid.UUID("48465300-0000-11AA-AA11-00306543ECAC")


def fail(why):
    sys.exit(f"to-disk: {why}")


def say(text):
    print(f"to-disk: {text}", file=sys.stderr, flush=True)


# --- what is sent

def ranges(fd, size):
    """(offset, length) of all that holds something, in order."""
    head = os.pread(fd, 34 * SECTOR, 0)
    if head[SECTOR:SECTOR + 8] != b"EFI PART" or struct.unpack_from("<Q", head, SECTOR + 32)[0] != size // SECTOR - 1:
        fail("the image has no GUID partition table that reaches to its end")
    found = [(0, 34 * SECTOR), (size - 33 * SECTOR, 33 * SECTOR)]
    volumes = 0
    for at in range(2 * SECTOR, 34 * SECTOR, 128):
        kind, first, last = head[at:at + 16], *struct.unpack_from("<QQ", head, at + 32)
        if kind == bytes(16):
            continue
        start, length = first * SECTOR, (last - first + 1) * SECTOR
        if uuid.UUID(bytes_le=kind) != HFS:
            found.append((start, length))
            continue
        volumes += 1
        found += [(start + a, n) for a, n in taken(fd, start, length)]
    if volumes != 1:
        fail(f"{volumes} Mac OS X volumes in the image, not one")
    return sorted(found)


def taken(fd, start, length):
    """The taken blocks of an HFS+ volume (Apple TN1150: volume header at 1024, allocation file's first extents at 112 + 16 of it)."""
    header = os.pread(fd, 512, start + 1024)
    if header[:2] not in (b"H+", b"HX"):
        fail("the Mac OS X volume is not HFS+")
    block, blocks, free = struct.unpack_from(">3I", header, 40)
    if not struct.unpack_from(">I", header, 4)[0] & 0x100:
        fail("the Mac OS X volume was not unmounted")
    bits, need = b"", (blocks + 7) // 8
    for i in range(8):
        first, count = struct.unpack_from(">2I", header, 112 + 16 + 8 * i)
        bits += os.pread(fd, count * block, start + first * block) if count else b""
    if len(bits) < need:
        fail("the volume's allocation map has more than eight pieces")
    runs, begin = [], None
    for at in range(0, need, 4096):                         # whole stretches of 4096 bytes at once: most of the map is empty
        part = bits[at:min(at + 4096, need)]
        if part == bytes(len(part)) and begin is None:
            continue
        if part == b"\xff" * len(part) and begin is not None:
            continue
        for i, byte in enumerate(part):
            for bit in range(8):
                number = (at + i) * 8 + bit
                if number < blocks and byte & 0x80 >> bit:
                    begin = number if begin is None else begin
                elif begin is not None:
                    runs.append((begin * block, (number - begin) * block))
                    begin = None
    if begin is not None:
        runs.append((begin * block, (blocks - begin) * block))
    if sum(n for _, n in runs) != (blocks - free) * block:
        fail("the volume's allocation map and its header do not agree on the free blocks")
    return [(0, 1536), *runs, (length - 1024, 1024)]        # the headers' blocks are taken anyway


def pieces(all_ranges):
    for start, length in all_ranges:
        for at in range(start, start + length, PIECE):
            yield at, min(PIECE, start + length - at)


def pack(fd, at, length):
    data = os.pread(fd, length, at)
    if len(data) != length:
        fail(f"the image is cut short at {at}")
    return at, data, b"" if data == bytes(length) else zlib.compress(data, 1)


def send(name):
    out = sys.stdout.buffer
    if out.isatty():
        fail("the stream is not for a terminal")
    with open(name, "rb") as f:
        fd, size = f.fileno(), os.path.getsize(name)
        where = ranges(fd, size)
        whole = sum(n for _, n in where)
        say(f"{whole / 1e9:.2f} GB of {size / 1e9:.2f} GB hold something")
        total, sent = hashlib.sha256(), 0
        out.write(MAGIC + struct.pack(">QQ", size, whole))
        with concurrent.futures.ThreadPoolExecutor() as workers:
            waiting, todo = [], pieces(where)
            while True:
                while len(waiting) < 32 and (one := next(todo, None)):
                    waiting.append(workers.submit(pack, fd, *one))
                if not waiting:
                    break
                at, data, packed = waiting.pop(0).result()
                total.update(struct.pack(">QI", at, len(data)) + data)
                out.write(struct.pack(">QII", at, len(data), len(packed)) + packed)
                sent += 16 + len(packed)
        out.write(struct.pack(">QII", 0, 0, 32) + total.digest())
        out.flush()
    say(f"{sent / 1e9:.2f} GB sent, sha256 {total.hexdigest()}")


# --- where it goes

def read(path):
    with open(ROOT + path) as f:
        return f.read().strip()


def find(address, wanted):
    """Name and size of the volume, every reason against it looked at."""
    if address not in OURS:
        fail(f"{address} is not one of the project's volumes ({', '.join(OURS)})")
    found = []
    for d in glob.glob(f"{ROOT}/sys/class/scsi_device/*:{address[2:]}:0"):
        host = os.path.basename(d).split(":")[0]
        if read(f"/sys/class/scsi_host/host{host}/proc_name") == "ipr":
            found += [(d[len(ROOT):] + "/device", name) for name in os.listdir(d + "/device/block")]
    if len(found) != 1:
        fail(f"{len(found)} volumes at {address}, not one")
    at, name = found[0]
    device = int(read(f"{at}/device_id"), 16)
    if device != int(wanted, 16):
        fail(f"the volume at {address} is {device:x}, not {wanted}: the numbers have moved, or it is another one")
    for table in "/proc/mounts", "/proc/swaps":
        if any(line.startswith(f"/dev/{name}") for line in read(table).split("\n")):
            fail(f"{address} is in use: {table}")
    for holder in glob.glob(f"{ROOT}/sys/block/{name}/holders/*") + glob.glob(f"{ROOT}/sys/block/{name}/{name}*/holders/*"):
        fail(f"{address} is held by {os.path.basename(holder)}")
    size = int(read(f"/sys/block/{name}/size")) * SECTOR
    parts = [os.path.basename(p) for p in glob.glob(f"{ROOT}/sys/block/{name}/{name}*")]
    say(f"{address} is /dev/{name}, device id {device:x}, {read(at + '/vendor')} {read(at + '/model')}, {size} bytes, partitions: {' '.join(sorted(parts)) or 'none'}")
    return name, size


def label(fd, address):
    first = os.pread(fd, 8 * SECTOR, 0)
    if first[:4] == b"\xc9\xc2\xd4\xc1" or first[7 * SECTOR:7 * SECTOR + 4] == b"_LVM":
        fail(f"{address} has AIX's label")


def get(stream, length):
    data = stream.read(length)
    if len(data) != length:
        fail("THE STREAM ENDED EARLY: the volume is written in part")
    return data


def write(address, wanted):
    stream = sys.stdin.buffer
    head = stream.read(len(MAGIC) + 16)
    if head[:len(MAGIC)] != MAGIC:
        fail("no stream of this program on stdin")
    size, whole = struct.unpack(">QQ", head[len(MAGIC):])
    name, room = find(address, wanted)
    if size != room:
        fail(f"the image has {size} bytes, the volume {room}")
    try:
        fd = os.open(f"{ROOT}/dev/{name}", os.O_RDWR | os.O_EXCL)
    except OSError as e:
        fail(f"{address} is in use or cannot be opened: {e.strerror}")
    if find(address, wanted) != (name, room):
        fail("the volume has another name than a moment ago")
    label(fd, address)
    total, done, where, began, told = hashlib.sha256(), 0, [], time.monotonic(), 0
    while True:
        at, length, packed = struct.unpack(">QII", get(stream, 16))
        data = get(stream, packed)
        if not length:
            right = data
            break
        data = zlib.decompress(data) if packed else bytes(length)
        if len(data) != length or at + length > room:
            fail(f"THE STREAM IS DAMAGED at {at}: the volume is written in part")
        total.update(struct.pack(">QI", at, length) + data)
        while data:                                         # a write may take a part
            n = os.pwrite(fd, data, at)
            data, at = data[n:], at + n
        where.append((at - length, length))
        done += length
        if time.monotonic() - told > 30:
            told = time.monotonic()
            say(f"{done / 1e9:.1f} of {whole / 1e9:.1f} GB")
    if total.digest() != right or done != whole:
        fail("THE STREAM IS DAMAGED: the volume is written, but not with what was sent")
    os.fsync(fd)
    say(f"{done / 1e9:.2f} GB written in {time.monotonic() - began:.0f} s; reading them back from the disk")
    os.posix_fadvise(fd, 0, 0, os.POSIX_FADV_DONTNEED)
    if not ROOT:
        subprocess.run(["blockdev", "--flushbufs", f"/dev/{name}"], check=True)     # what is read now comes from the disk
    back = hashlib.sha256()
    for at, length in where:
        back.update(struct.pack(">QI", at, length) + os.pread(fd, length, at))
    if back.digest() != right:
        fail("NOT EQUAL: the volume does not hold what was sent")
    os.close(fd)
    if not ROOT:
        subprocess.run(["blockdev", "--rereadpt", f"/dev/{name}"])                   # the partitions for Linux; the disk is right without
    say(f"written and compared: {address}, sha256 {back.hexdigest()}")


def main():
    a = sys.argv[1:]
    if len(a) == 2 and a[0] == "send":
        send(a[1])
    elif len(a) == 3 and a[0] in ("look", "write"):
        try:
            int(a[2], 16)
        except ValueError:
            fail(f"{a[2]} is no device id")
        if a[0] == "write":
            write(a[1], a[2])
        else:
            name, _ = find(a[1], a[2])
            with open(f"{ROOT}/dev/{name}", "rb") as f:
                label(f.fileno(), a[1])
            say("no reason against it; nothing was written")
    else:
        sys.stderr.write(__doc__)
        return 2
    return 0


if __name__ == "__main__":
    sys.exit(main())
