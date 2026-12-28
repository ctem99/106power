/*
 * treetest: the firmware layer's own code that reads skiboot's flattened device tree and makes the kernel's,
 * as an ordinary program on the build machine, fed the tree of any machine:
 *	treetest <tree.dtb> <boot PIR> <tree's address> <end of the layer's image> <topOfKernelData> [64]
 * It runs skitree.h (the 64-bit part), then of OpenBIOS for PowerNV fdt.c, tree970.c and macosx.c's set_banks,
 * in the order init.c calls them, and prints the lines these print, then
 *	bank <n> <first page> <pages>
 *	node <path>
 *	prop <name> <bytes in hex, "-" for none>
 * for every bank of the kernel's boot_args and every node and property the code made. With "64" the kernel is
 * a 64-bit one with a segment at 4 GiB, a driver package, a disk image and the frame buffer in RAM: handover.c
 * and macosx.c's place_parts64 run instead of set_banks, for /chosen/powernv,memory and /chosen/memory-map.
 * The kernel's own range, the first of ranges-in-use, still has the size 0 there, as before the flattening.
 *
 * What is not the layer's here: the Forth words that make nodes (below), and powernv_fdt(), which on the
 * machine only checks that the tree lies below 4 GiB. On a little-endian machine the tree's header, the one
 * part the code reads as whole words, is turned round first; "reg" and "bank-sizes", which tree970.c builds as
 * arrays of words, and handover.c's lists, of 64-bit numbers, are turned round in the output, but not what is below
 * /powernv,opal, which is copied. pci.c, which needs the machine, is left out.
 * Exits 0 when all ran, 3 when the layer stops, 4 when it gives the kernel no banks.
 */
#include <stdlib.h>
#include "shim.h"
#include "powernv/powernv.h"
#include "powernv/fdt.h"
#include "treetest.h"

struct powernv_table powernv_table;
const struct powernv_range *powernv_reserved(void) { return treetest_reserved; }

static unsigned char *blob;
static uint32_t boot_pir;

uint32_t treetest_pir(void) { return boot_pir; }

const void *powernv_fdt(void) { return pnv_fdt_valid(blob) ? blob : NULL; }

static void die(const char *what, const char *arg)
{
	fprintf(stderr, "treetest: %s %s\n", what, arg);
	exit(2);
}

/* --- the kernel's tree --- */

struct prop {
	struct prop *next;
	char *name, *val;
	int len, words;		/* words: bytes of each number of an array the code built, 0 for bytes */
};

struct node {
	struct node *next;
	int parent;		/* phandle; 0 for the root */
	char name[80];
	struct prop *props;
};

#define MAX_NODES	65536
static struct node *nodes[MAX_NODES];	/* by phandle, from 1 */
static int nnodes, active;

static struct node *node(phandle_t ph)
{
	if (!ph || ph > (phandle_t)nnodes)
		die("no such node", "");
	return nodes[ph];
}

static int new_node(int parent, const char *name)
{
	if (nnodes + 1 == MAX_NODES || !(nodes[++nnodes] = calloc(1, sizeof(struct node))))
		die("too many nodes", "");
	nodes[nnodes]->parent = parent;
	snprintf(nodes[nnodes]->name, sizeof(nodes[nnodes]->name), "%s", name);
	return nnodes;
}

phandle_t find_dev(const char *path)
{
	int i, at = 1;

	while (*path == '/' && path[1]) {
		size_t len = strcspn(++path, "/");

		for (i = 2; i <= nnodes; i++)
			if (nodes[i]->parent == at && strlen(nodes[i]->name) == len && !memcmp(nodes[i]->name, path, len))
				break;
		if (i > nnodes)
			return 0;
		at = i;
		path += len;
	}
	return at;
}

static struct prop *find_prop(phandle_t ph, const char *name)
{
	struct prop *p;

	for (p = node(ph)->props; p && strcmp(p->name, name); p = p->next)
		;
	return p;
}

static struct prop *put_prop(phandle_t ph, const char *name, const void *val, int len)
{
	struct prop *p = find_prop(ph, name), **at;

	if (!p) {
		for (at = &node(ph)->props; *at; at = &(*at)->next)
			;
		p = *at = calloc(1, sizeof(*p));
		p->name = strdup(name);
	}
	free(p->val);
	p->val = malloc(len + 1);
	if (len)
		memcpy(p->val, val, len);
	p->len = len;
	p->words = 0;
	return p;
}

/* is the node one of those below /powernv,opal, which are skiboot's byte for byte? */
static int as_it_was(int ph)
{
	for (; ph > 1; ph = node(ph)->parent)
		if (!strcmp(node(ph)->name, "powernv,opal"))
			return 1;
	return 0;
}

void set_property(phandle_t ph, const char *name, const char *val, int len)
{
	put_prop(ph, name, val, len)->words = as_it_was(ph) ? 0 : !strcmp(name, "reg") || !strcmp(name, "bank-sizes") ? 4 :
		ph == find_dev("/chosen/powernv,memory") || ph == find_dev("/chosen/memory-map") ? 8 : 0;
}

void set_int_property(phandle_t ph, const char *name, uint32_t val)
{
	unsigned char b[4] = { val >> 24, val >> 16, val >> 8, val };

	put_prop(ph, name, b, 4);
}

char *get_property(phandle_t ph, const char *name, int *len)
{
	struct prop *p = find_prop(ph, name);

	if (len)
		*len = p ? p->len : -1;
	return p ? p->val : NULL;
}

/* --- the Forth words --- */

static const char *str;

void push_str(const char *s) { str = s; }
ucell treetest_pop(void) { return active; }
void device_end(void) { active = 0; }

void fword(const char *w)
{
	if (!strcmp(w, "find-device")) {
		if (!(active = find_dev(str)))
			die("no device", str);
	} else if (!strcmp(w, "new-device")) {
		active = new_node(active, "");
	} else if (!strcmp(w, "device-name")) {
		snprintf(node(active)->name, sizeof(node(active)->name), "%s", str);
		put_prop(active, "name", str, strlen(str) + 1);
	} else if (!strcmp(w, "device-type")) {
		put_prop(active, "device_type", str, strlen(str) + 1);
	} else if (!strcmp(w, "finish-device")) {
		active = node(active)->parent;
	} else if (strcmp(w, "active-package")) {
		die("a word it has not:", w);
	}
}

/* --- output --- */

static uint32_t word(const char *p)
{
	uint32_t v;

	memcpy(&v, p, 4);
	return v;
}

/* a node's path with the unit address as OpenBIOS shows it: one cell for a child's child, those of /cpus, else the two address cells, "0" for 0 */
static void path(int ph)
{
	struct prop *reg = find_prop(ph, "reg");
	int parent = node(ph)->parent;

	if (ph == 1)
		return;
	path(parent);
	printf("/%s", node(ph)->name);
	if (parent != 1 && reg) {
		unsigned char *b = (unsigned char *)reg->val;

		printf("@%x", (unsigned)b[0] << 24 | b[1] << 16 | b[2] << 8 | b[3]);
	} else if (reg && reg->len >= 8) {
		uint32_t hi = word(reg->val), lo = word(reg->val + 4);

		if (hi)
			printf("@%x,%x", hi, lo);
		else
			printf(lo ? "@0,%x" : "@0", lo);
	}
}

static void dump(void)
{
	struct prop *p;
	uint32_t one = 1;
	int i, j;

	for (i = 1; i <= nnodes; i++) {
		printf("node ");
		path(i);
		printf(i == 1 ? "/\n" : "\n");
		for (p = nodes[i]->props; p; p = p->next) {
			printf("prop %s ", p->name);
			for (j = 0; j < p->len; j++) {
				int at = p->words && *(unsigned char *)&one ? j ^ (p->words - 1) : j;

				printf("%02x", (unsigned char)p->val[at < p->len ? at : j]);
			}
			printf(p->len ? "\n" : "-\n");
		}
	}
}

int main(int argc, char **argv)
{
	static const char * const base[] = { "cpus", "memory", "chosen", "aliases", "openprom" };
	uint32_t bank[64][2], one = 1;
	unsigned long long at, end, top;
	unsigned int i;
	long size = 0;
	FILE *f;
	int n;

	if (argc != 6 && (argc != 7 || strcmp(argv[6], "64")))
		die("usage: treetest <tree.dtb> <boot PIR> <tree's address> <end of the layer's image>", "<topOfKernelData> [64]");
	if (!(f = fopen(argv[1], "rb")) || fseek(f, 0, SEEK_END) || (size = ftell(f)) < 40)
		die("cannot read", argv[1]);
	rewind(f);
	/* 16 bytes of zeros behind it */
	if (!(blob = calloc(1, size + 16)) || fread(blob, 1, size, f) != (size_t)size)
		die("cannot read", argv[1]);
	fclose(f);
	if (*(unsigned char *)&one)
		for (i = 0; i < 10; i++) {
			uint32_t v = (uint32_t)blob[4 * i] << 24 | blob[4 * i + 1] << 16 | blob[4 * i + 2] << 8 | blob[4 * i + 3];

			memcpy(blob + 4 * i, &v, 4);
		}
	if (!pnv_fdt_valid(blob) || word((char *)blob + 4) > (uint32_t)size)
		die("no whole version 17 device tree in", argv[1]);
	boot_pir = strtoul(argv[2], NULL, 0);
	at = strtoull(argv[3], NULL, 0);
	end = strtoull(argv[4], NULL, 0);
	top = strtoull(argv[5], NULL, 0);

	treetest_layer(blob, at, end);

	/* the nodes tree.fs makes, then what init.c calls */
	new_node(0, "/");
	for (i = 0; i < sizeof(base) / sizeof(base[0]); i++)
		new_node(1, base[i]);
	powernv_tree970_root();
	powernv_tree970_memory();
	powernv_tree970_cpus();
	powernv_tree970_interrupts();
	powernv_tree970_opal();
	powernv_tree970_parts();
	powernv_tree970_chosen();

	if (argc == 7) {
		n = treetest_memory(top);
		dump();
		return n ? 0 : 4;
	}
	n = treetest_banks(top, bank);
	for (i = 0; (int)i < n; i++)
		printf("bank %u 0x%x 0x%x\n", i, bank[i][0], bank[i][1]);
	dump();
	return n < 0 ? 4 : 0;
}
