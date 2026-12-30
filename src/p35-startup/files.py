#!/usr/bin/env python3
"""Lists the files on a startup disk that are not Apple's, each with why it is there.

  files.py startup <folder>     the partition with the startup sets, mounted at <folder>
  files.py volume <folder>      the Mac OS X volume, mounted at <folder>

On the startup partition nothing is Apple's: every file is listed. On the volume a file is Apple's when one of the bills of materials
Apple's installer left in /Library/Receipts/boms names it with its size and its time, or with its size and its checksum; a link, when
one names it with its target. The others come in three lists: those a script of this project put there (PORT below); those none of them
did, which Apple's installer or a setting wrote; and, counted by folder only, what the running system keeps for itself (KEPT below).
A line is: sha256 (the first 16 digits), size, path, why. Exits 0; 1 when a folder cannot be read or has no bills of materials; 2 on a usage error.
"""
import collections
import fnmatch
import hashlib
import os
import subprocess
import sys

SETS = (
    ('grub.cfg', "petitboot's menu, src/p35-startup/set.sh"),
    ('kboot.conf', "petitboot's menu beside another system's, src/p35-startup/set.sh put --beside"),
    ('grubenv', None),
    ('osx/*/layer.elf', 'the firmware layer, src/p6-firmware'),
    ('osx/*/startup', 'the kernel and its drivers, src/p6-firmware/bundle.py'),
    ('osx/*/sums', 'the sha256 of the two, src/p35-startup/beside.sh'),
    ('osx/*/state', 'whether the set has worked, src/p35-startup/beside.sh'),
    ('osx/*/args', "the kernel's boot-args"),
)
CORES = 'counts CPUs, cores and threads apart, src/p36-leopard/levels.sh'
KEXTD = 'speaks with the 64-bit kernel, src/p20-kextd'
PORT = (
    ('System/Library/Extensions/System.kext/PlugIns/Private.kext/*', 'a library kextload looks for on the disk, src/p20-xnu/system_kext.py'),
    *((f'System/Library/Extensions/{k}.kext/*', f'runs in the 64-bit kernel, src/p17-kexts/{s}') for k, s in (
        ('autofs', 'autofs'), ('msdosfs', 'msdosfs'), ('cddafs', 'cddafs'), ('ntfs', 'ntfs'), ('smbfs', 'smbfs'), ('webdav_fs', 'webdav'))),
    ('usr/libexec/kextd', KEXTD), ('sbin/kextload', KEXTD), ('sbin/kextunload', KEXTD), ('usr/sbin/kextstat', KEXTD),
    ('System/Library/SystemProfiler/SPExtensionsReporter.spreporter/*', KEXTD),
    ('System/Library/LaunchDaemons/com.apple.kextd.plist', 'has the port over which the 64-bit kernel asks kextd, src/p36-leopard/disk.sh'),
    ('Library/LaunchDaemons/org.106power.serial-login.plist', "a login on the machine's serial line, src/p36-leopard/disk.sh"),
    ('mach_kernel.ctfsys', "the 64-bit kernel's types for DTrace, src/p36-leopard/types.py"),
    ('Library/SystemProfiler/SPHardwareReporter.spreporter/*', 'counts CPUs, cores and threads apart, src/p20-kextd'),
    ('System/Library/CoreServices/loginwindow.app/Contents/MacOS/loginwindow', CORES),
    ('System/Library/CoreServices/loginwindow.app/Contents/Resources/*.lproj/AboutThisMac.strings', CORES),
    ('System/Library/Frameworks/Accelerate.framework/*/vImage', CORES),
    ('usr/sbin/dtrace', CORES), ('usr/lib/libdtrace.dylib', CORES), ('usr/lib/dtrace/*.d', CORES),
    ('private/var/root/.profile', 'src/p36-leopard/profile.sh'),
    ('Users/user/.ssh/authorized_keys', 'the login over ssh, src/p2-guests/leopard-setup.sh'),
    ('private/etc/ssh_host_*', "this system's ssh keys, src/p2-guests/leopard-setup.sh"),
)
KEPT = ('.Spotlight-V100', '.fseventsd', '.hotfiles.btree', 'Library/Caches', 'Library/ColorSync/Profiles/Displays', 'Library/Keychains', 'Library/Logs',
        'Library/Preferences', 'Library/Receipts', 'System/Library/Caches', 'System/Library/Extensions/Caches', 'Users', 'private/tmp', 'private/var')


def why(path, table):
    return next((reason for pattern, reason in table if fnmatch.fnmatchcase(path, pattern)), '')


def line(root, path, reason):
    full = os.path.join(root, path)
    if os.path.islink(full):
        return f'{"a link":16} {"":>11}  /{path} -> {os.readlink(full)}  {reason}'.rstrip()
    if not os.path.isfile(full):
        return f'{"no file":16} {"":>11}  /{path}  {reason}'
    h = hashlib.sha256()
    with open(full, 'rb') as f:
        while block := f.read(1 << 20):
            h.update(block)
    return f'{h.hexdigest()[:16]} {os.path.getsize(full):11}  /{path}  {reason}'.rstrip()


def files(root, closed):
    """every file and link below root, by its path from there; folders this user may not read are added to closed"""
    def stop(e):
        if not isinstance(e, PermissionError):
            raise e
        closed.append('/' + os.path.relpath(e.filename, root))
    for folder, folders, names in os.walk(root, onerror=stop):
        for n in names + [d for d in folders if os.path.islink(os.path.join(folder, d))]:
            yield os.path.relpath(os.path.join(folder, n), root)


def apples(root):
    """what Apple's bills of materials say of each path: size, time, checksum, target of a link"""
    boms, known = os.path.join(root, 'Library/Receipts/boms'), collections.defaultdict(list)
    for n in sorted(os.listdir(boms)):
        if n.startswith('com.apple.') and n.endswith('.bom'):
            out = subprocess.run(['/usr/bin/lsbom', '-p', 'fstcL', os.path.join(boms, n)], stdout=subprocess.PIPE, check=True).stdout
            for entry in out.decode('utf-8', 'surrogateescape').splitlines():
                path, *rest = entry.split('\t')
                known[os.path.normpath(path)].append((rest + [''] * 4)[:4])
    if not known:
        raise OSError(f'no bills of materials in {boms}')
    return known


def is_apples(root, path, entries):
    full = os.path.join(root, path)
    if os.path.islink(full):
        return f'"{os.readlink(full)}"' in [e[3] for e in entries]      # lsbom puts it in quotes
    s = os.stat(full)
    same = [e for e in entries if e[0] == str(s.st_size)]
    if any(e[1] == str(int(s.st_mtime)) for e in same):
        return True
    return bool(same) and subprocess.run(['/usr/bin/cksum', full], stdout=subprocess.PIPE, check=True).stdout.split()[0].decode() in [e[2] for e in same]


def startup(sets):
    print('On the startup partition:')
    for p in sorted(files(sets, [])):
        reason = why(p, SETS)
        if p == 'grubenv':
            with open(os.path.join(sets, p), encoding='latin-1') as f:
                reason = 'whether the newest set has worked: ' + ' '.join(w for w in f.read().split('\n') if w and w[0] != '#')
        print(line(sets, p, reason or 'not put there by src/p35-startup/set.sh'))


def system(volume):
    known, port, others, kept, closed = apples(volume), [], [], collections.Counter(), []
    for p in sorted(files(volume, closed)):
        if is_apples(volume, p, known.get(p, [])):
            continue
        reason, folder = why(p, PORT), next((k for k in KEPT if p == k or p.startswith(k + '/')), '')
        if reason:
            port.append(line(volume, p, reason))
        elif folder:
            kept[folder] += 1
        else:
            others.append(line(volume, p, "otherwise than in Apple's package" if p in known else "in none of Apple's packages"))
    print("On the Mac OS X volume, put there by this project:", *port, sep='\n')
    print("On the Mac OS X volume, written by Apple's installer or a setting:", *others, sep='\n')
    print("On the Mac OS X volume, what the running system keeps for itself: " + ', '.join(f'/{k} {n}' for k, n in sorted(kept.items())) + ' files')
    if closed:
        print('On the Mac OS X volume, folders only root may read, not looked into: ' + ', '.join(sorted(closed)))


lists = {'startup': startup, 'volume': system}
if len(sys.argv) != 3 or sys.argv[1] not in lists:
    sys.stderr.write(__doc__)
    sys.exit(2)
try:
    lists[sys.argv[1]](sys.argv[2])
except (OSError, subprocess.CalledProcessError) as e:
    sys.exit(f'files: {e}')
