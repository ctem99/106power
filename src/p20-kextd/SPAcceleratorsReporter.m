/* The part Accelerators of System Profiler for Mac OS X 10.5.8 on an IBM machine: what a POWER8 has beside its cores' ordinary units.
 *   Memory Compression (842)   the coprocessor NX of each chip, compatible with ibm,power-nx, with ibm,842-coprocessor-type and -instance,
 *                              once OPAL has set its engine up (skiboot doc/device-tree/nx.rst, hw/nx-842.c)
 *   Encryption (AES)           in each core: the instructions vcipher and others of the Power ISA 2.07, category V.AES, which POWER8 has
 *                              (POWER8 Processor User's Manual, "Crypto unit"); known by the processor's version, 0x4b to 0x4d
 *   Random Number Generator    hwrng of each chip (doc/device-tree/nx.rst)
 *   Coherent Accelerator Processor Interface (CAPI)   the PCI host bridges with ibm,capi-flags (hw/phb3.c)
 * Mac OS X, this kernel and Leopard's programs, uses none of them yet: the line is changed with the first driver that does.
 * src/p36-leopard/levels.sh makes the bundle. */
#import "opaltree.h"

@interface SPAcceleratorsReporter : SPReporter
@end

static void add(NSMutableArray *items, NSString *name, NSString *line, unsigned count)
{
    if (count) [items addObject:[NSDictionary dictionaryWithObjectsAndKeys:name, @"_name", [NSString stringWithFormat:@"%u", count], line, @"no", @"accelerator_used", nil]];
}

@implementation SPAcceleratorsReporter

- (id)updateDictionary:(NSDictionary *)request
{
    NSMutableDictionary *report = [super updateDictionary:request];
    NSMutableArray *items = [report objectForKey:@"_items"];
    NSEnumerator *all;
    NSDictionary *node;
    NSMutableSet *cores = [NSMutableSet set];
    unsigned engines = 0, bridges = 0;
    uint64_t number, core;

    [items removeAllObjects];
    all = [opalNodes(@"nx") objectEnumerator];
    while ((node = [all nextObject])) engines += numberOf(node, @"ibm,842-coprocessor-instance", &number);
    add(items, @"842", @"accelerator_engines", engines);
    all = [childrenOf(@"/cpus", nil) objectEnumerator];
    while ((node = [all nextObject]))
        if (numberOf(node, @"cpu-version", &number) && number >> 16 >= 0x4b && number >> 16 <= 0x4d && numberOf(node, @"powernv,core", &core))
            [cores addObject:[NSNumber numberWithUnsignedLongLong:core]];
    if (firmware(@"powernv,model")) add(items, @"aes", @"accelerator_cores", [cores count]);
    add(items, @"rng", @"accelerator_chips", [opalNodes(@"hwrng") count]);
    all = [childrenOf(@"/", @"pciex") objectEnumerator];
    while ((node = [all nextObject])) bridges += [[node objectForKey:@"properties"] objectForKey:@"ibm,capi-flags"] != nil;
    add(items, @"capi", @"accelerator_bridges", bridges);
    return report;
}

@end
