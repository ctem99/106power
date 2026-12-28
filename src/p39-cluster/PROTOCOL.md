# The protocol of powercluster

How the nodes of a cluster find each other, prove that they belong together, and hand each other their figures. Version 1. Nothing in it depends on the
byte order, the word size or the system of a node: everything is text in UTF-8, numbers are written in decimal digits.

## Terms

| Term | Meaning |
|---|---|
| node | one machine, or one partition or virtual machine, with a UUID of its own |
| cluster | the nodes that have the same cluster name and the same key |
| UUID | 36 characters, hexadecimal digits in capitals, as `26A44FB5-70FF-413E-88AB-F573AD3F88BB`; compared as text |
| key | 64 hexadecimal digits in small letters, made once from 32 random bytes. In a proof the 64 characters themselves are the key |
| asked, asker | the node that accepted a TCP connection, and the one that opened it |

A key file has three lines: `cluster <name>`, `uuid <UUID of the cluster>`, `key <key>`. Whoever has it can make a machine a node. The name of a cluster is
one line of at most 200 bytes.

## Finding

- Each node makes itself known by DNS-based service discovery over multicast DNS (RFC 6763, RFC 6762) in the domain `local`, with the service type
  `_powercluster._tcp`. The type is not in IANA's list of service names (looked up on 2026-12-29).
- The name of the service instance is the UUID of the node. A name that is taken is not changed to another: two machines with one UUID come from a copied
  disk, and the one that finds its name taken makes itself a new UUID.
- The port is any that the system gives; the SRV record has it.
- The TXT record has `txtvers=1` and `cluster=<name of the cluster>`. A node of another cluster is not asked.
- An IPv6 link-local address, with the port of the link as its scope, is taken before any other.

## Conversation

A connection carries one question. Lines end with one LF (0x0A), have at most 1024 bytes with it, and their words are separated by one space. `S` and `C` are
fresh random numbers of 32 hexadecimal digits.

| Step | Who | Line |
|---|---|---|
| 1 | asked | `powercluster <version> <S>` |
| 2 | asker | `<version> <question> <UUID of the asker> <UUID meant> <C> <proof>` |
| 3 | asked | one of the answers below; then it closes the connection |

| Question | UUID meant | Answer |
|---|---|---|
| `figures` | the asked node | `figures <length> <proof>`, followed by a property list of that many bytes, at most 1048576 |
| `forget` | the node to be taken out | `done`. A node that is up is taken out only when it asks for that itself |
| any | | `no`: the proof is wrong. `unknown`: the question, the version or the UUID meant is none the asked node answers |

The asked node gives in step 1 the highest version it speaks, and speaks all lower ones too; the asker gives in step 2 the one it uses, not higher than that. A
new key in the list does not make a new version; a changed meaning of what is there does.

A side waits 3 seconds for each step and 9 for the whole.

## Proof

HMAC-SHA256 (RFC 2104, FIPS 180-4), written as 64 hexadecimal digits in small letters. The key is the 64 characters of the cluster's key. The text is

    <name of the cluster> LF <S> LF <C> LF <said> LF <list>

- Step 2: `<said>` is the line up to the UUID meant, `<version> <question> <asker> <meant>`; `<list>` is empty.
- Step 3, after `figures`: `<said>` is the word `answer`; `<list>` is the property list, byte for byte.

An answer therefore holds for one question only, and a node hands out nothing to one that does not have the key. The conversation is proved, not hidden: who
can listen on the link can read the figures. The asker takes a list only when its `UUID` is that of the node it asked.

## Figures

An XML property list, a dictionary. Its elements are `dict`, `array`, `string`, `integer`, `real`, `true`, `false`, `date` (UTC, `2026-12-29T08:15:00Z`) and `data`
(base64), nested at most 16 deep.

A node leaves out what its system does not say. A node keeps keys it does not know, hands them on to the programs of its own machine, and does nothing else
with them. Required are `UUID`, `ClusterName`, `NodeName`, `Kind`, `Architecture` and `Abilities`.

| Key | Type | Meaning |
|---|---|---|
| `UUID` | string | of the node |
| `ClusterName` | string | |
| `NodeName` | string | the name of the machine on the network, without a domain |
| `Abilities` | array of strings | what the node does for others. `figures`: it answers this question. Names a node does not know are passed over |
| `Kind` | string | the system: `macosx`, `aix`, `linux`, `freebsd`, `netbsd`, `openbsd`, `ibmi`, or its own name in small letters |
| `Architecture` | string | that of the kernel: `ppc`, `ppc64`, `ppc64le`, `x86_64`, `arm64` |
| `SystemVersion` | string | name and version as the system writes them |
| `KernelVersion` | string | |
| `SecondsSinceBoot` | integer | seconds, at the time of the answer |
| `HostUUID` | string | in a partition or virtual machine: the UUID of the node it runs on, when that is a node too. Its processors and memory are then not counted beside those of that node |
| `HostName` | string | the name of the machine it runs on |
| `Partition` | string | name or number of the partition or virtual machine |
| `Hardware` | dictionary | below |
| `Processor` | dictionary | below |
| `ByteOrder` | string | that of the kernel: `big` or `little` |
| `ByteOrders` | array of strings | those a thread can have, the kernel's first |
| `PageBytes` | integer | bytes of a page of memory, as programs see it |
| `Programs` | dictionary | the kinds of programs the node runs: `ppc`, `ppc64`, `ppc64le`, `i386`, `x86_64`, `arm64`, each with `native` or `translated` |
| `Interfaces` | array of dictionaries | the Ethernet ports, below |

`Hardware`:

| Key | Type | Meaning |
|---|---|---|
| `ModelName`, `ModelIdentifier` | string | as `IBM Power System S822` and `8284-22A` |
| `ProcessorName` | string | as the system writes it |
| `ProcessorHertz` | integer | Hz, the highest |
| `CPUs`, `Chips`, `Cores`, `Threads` | integer | processor packages in their sockets; chips in them; cores; threads of all cores |
| `L2BytesPerCore`, `L3BytesPerCore` | integer | bytes |
| `MemoryBytes` | integer | bytes |
| `SerialNumber`, `HardwareUUID` | string | |
| `MacOSX` | dictionary of strings | Mac OS X only: the Hardware list of its System Profiler under that program's own keys, as `system_profiler -xml` gives it |

`Processor`:

| Key | Type | Meaning |
|---|---|---|
| `Generation` | string | `POWER8`, `POWER9`, `Power10`, `Power11`, `PowerPC G5`, or the name of another processor |
| `Version` | string | as `2.0` |
| `ThreadsPerCore`, `MostThreadsPerCore` | integer | in use now, and the most this system can use |
| `Features` | array of strings | what the kernel lets programs use: `vmx`, `vsx`, `dfp`, `htm`, `crypto`, `842`, `rng`, `mma` |

Each of `Interfaces`:

| Key | Type | Meaning |
|---|---|---|
| `Name` | string | the system's name of the port, as `en1`; required |
| `EthernetAddress` | string | six pairs of hexadecimal digits in small letters with colons |
| `IPv4`, `IPv6` | array of strings | the addresses, without a scope |
| `Link` | true or false | whether a link is there |
| `Cable` | string | `Copper` or `Fiber Optic` |
| `BitsPerSecond` | integer | bits a second |

## State of a node

- Each node asks every other one every 5 seconds, over each link on which it was found. A node is up while its last answer is less than 20 seconds old, else down.
- The round trip is the time the connection takes to be made, from the first packet to the answer of the other side's kernel; smoothed as RFC 6298 smooths it:
  the first value as it is, then 7/8 of the mean and 1/8 of the new value. The first connection after a silence of 20 seconds is not counted.
- A node that is down keeps its last figures, over restarts of the asker too, until `forget` takes it out.

## On one machine

Programs of the machine ask the service over the socket `/var/run/org.106power.cluster`: one line, then the answer as a property list, then the end of the connection.

| Line | Answer |
|---|---|
| `nodes` | `ClusterName`, `ClusterUUID`, and `Nodes`: the figures of each node, this one first, with `Local` and `Up` (true or false), `LastContact` (date), and in `Interfaces` `SmoothedRTT` (integer, microseconds) at the port a link ends at |
| `forget <UUID>` | only for root. `Told` of the `Others` (integers): how many of the other nodes took it out. With the UUID of this node: it is taken out itself |

A machine whose settings make it no node answers with `Problem` (string), or with nothing in the dictionary when no cluster is named.

## The parts of the program

`node.c`, `plist.c` and `proof.c` hold all of the above but the finding, in C99 for POSIX.1-2008 (pthreads, sockets) with nothing of Mac OS X; `bonjour.c` holds the
finding and needs `dns_sd.h`. A program for another system brings the two functions at the end of `node.h`: its figures, and where a node answers on a link.
