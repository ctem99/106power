/* The part Accelerators of System Profiler for Mac OS X 10.5.8 on an IBM machine: what its processors have beside the cores' ordinary units.
 *   Memory Compression (842)   the coprocessor NX of each chip, once OPAL has set its engine up: on POWER8 it has ibm,842-coprocessor-instance,
 *                              on POWER9 the queues ibm,842-high-fifo and -normal-fifo (skiboot doc/device-tree/nx.rst, hw/nx-842.c)
 *   Compression (gzip)         the same coprocessor's second engine on POWER9, ibm,gzip-high-fifo (hw/nx-gzip.c); POWER8 has none
 *   Encryption (AES)           in each core: the instructions vcipher and others of the Power ISA from 2.07 on ("In-core: user invocation
 *                              encryption (AES, SHA)", User's Manuals of POWER8 and POWER9); known by the processor's version, 0x4b to 0x4f
 *   Random Number Generator    hwrng of each chip (nx.rst, hw/nx-rng.c)
 * What needs an additional card is not among them. Mac OS X, this kernel and Leopard's programs, uses none of them yet: the line is changed
 * with the first driver that does. src/p36-leopard/levels.sh makes the bundle. */
#import "opaltree.h"

@interface SPAcceleratorsReporter : SPReporter
@end

static void add(NSMutableArray *items, NSString *name, NSString *line, unsigned count)
{
    if (count) [items addObject:[NSDictionary dictionaryWithObjectsAndKeys:name, @"_name", [NSString stringWithFormat:@"%u", count], line, @"no", @"accelerator_used", nil]];
}

/* Has the coprocessor a queue of that name? */
static BOOL hasQueue(NSDictionary *nx, NSString *name)
{
    NSArray *children = [nx objectForKey:@"children"];
    unsigned i;

    for (i = 0; i < [children count]; i++)
        if ([[[children objectAtIndex:i] objectForKey:@"name"] isEqualToString:name]) return YES;
    return NO;
}

@implementation SPAcceleratorsReporter

- (id)updateDictionary:(NSDictionary *)request
{
    NSMutableDictionary *report = [super updateDictionary:request];
    NSMutableArray *items = [report objectForKey:@"_items"];
    NSEnumerator *all;
    NSDictionary *node;
    NSMutableSet *cores = [NSMutableSet set];
    unsigned engines = 0, gzip = 0;
    uint64_t number, core;

    [items removeAllObjects];
    all = [opalNodes(@"nx") objectEnumerator];
    while ((node = [all nextObject])) {
        engines += numberOf(node, @"ibm,842-coprocessor-instance", &number) || hasQueue(node, @"ibm,842-high-fifo");
        gzip += hasQueue(node, @"ibm,gzip-high-fifo");
    }
    add(items, @"842", @"accelerator_engines", engines);
    add(items, @"gzip", @"accelerator_engines", gzip);
    all = [childrenOf(@"/cpus", nil) objectEnumerator];
    while ((node = [all nextObject]))
        if (numberOf(node, @"powernv,cpu-version", &number) && number >> 16 >= 0x4b && number >> 16 <= 0x4f && numberOf(node, @"powernv,core", &core))
            [cores addObject:[NSNumber numberWithUnsignedLongLong:core]];
    if (firmware(@"powernv,model")) add(items, @"aes", @"accelerator_cores", [cores count]);
    add(items, @"rng", @"accelerator_chips", [opalNodes(@"hwrng") count]);
    return report;
}

@end
