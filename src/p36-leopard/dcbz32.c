/* Finds the 32-byte dcbz a guest executes: a plugin for qemu-system-ppc64. dcbz with bit 10 clear cleared 32 bytes on the 970
 * under HID5; POWER8 ignores the bit and clears 128. For each address a line at its first execution, "dcbz32 <address> <word>
 * at insn <instructions so far>", and at the end the times each ran. An address of a program may be another's in another
 * address space: the lines name addresses, not programs.
 * Build and use, <install> being the QEMU's folder:
 *   cc -shared -fPIC -undefined dynamic_lookup -I<install>/include $(pkg-config --cflags glib-2.0) -o dcbz32.so dcbz32.c
 *   qemu-system-ppc64 ... -plugin dcbz32.so,out=<file> */
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <qemu-plugin.h>

QEMU_PLUGIN_EXPORT int qemu_plugin_version = QEMU_PLUGIN_VERSION;

struct place {
    uint64_t address, times;
    uint32_t word;
    struct place *next;
};
static struct place *places;
static struct qemu_plugin_scoreboard *executed;
static FILE *out;

static void clears(unsigned int vcpu, void *userdata)
{
    struct place *p = userdata;

    if (p->times++ == 0) {
        fprintf(out, "dcbz32 %08" PRIx64 " %08" PRIx32 " at insn %" PRIu64 "\n", p->address, p->word,
                qemu_plugin_u64_sum(qemu_plugin_scoreboard_u64(executed)));
        fflush(out);
    }
}

static void translated(struct qemu_plugin_tb *tb, void *userdata)
{
    size_t n = qemu_plugin_tb_n_insns(tb);

    qemu_plugin_register_vcpu_tb_exec_inline_per_vcpu(tb, QEMU_PLUGIN_INLINE_ADD_U64, qemu_plugin_scoreboard_u64(executed), n);
    for (size_t i = 0; i < n; i++) {
        struct qemu_plugin_insn *insn = qemu_plugin_tb_get_insn(tb, i);
        uint64_t address = qemu_plugin_insn_vaddr(insn);
        struct place *p;
        uint8_t b[4];

        if (qemu_plugin_insn_data(insn, b, 4) != 4) {
            continue;
        }
        uint32_t word = (uint32_t)b[0] << 24 | b[1] << 16 | b[2] << 8 | b[3];
        if ((word & 0xfc2007fe) != 0x7c0007ec) {
            continue;
        }
        for (p = places; p && (p->address != address || p->word != word); p = p->next) {
        }
        if (!p) {
            p = calloc(1, sizeof *p);
            if (!p) {
                abort();
            }
            *p = (struct place){ address, 0, word, places };
            places = p;
        }
        qemu_plugin_register_vcpu_insn_exec_cb(insn, clears, QEMU_PLUGIN_CB_NO_REGS, p);
    }
}

static void ended(void *userdata)
{
    for (struct place *p = places; p; p = p->next) {
        fprintf(out, "total %08" PRIx64 " %" PRIu64 "\n", p->address, p->times);
    }
    fprintf(out, "end at insn %" PRIu64 "\n", qemu_plugin_u64_sum(qemu_plugin_scoreboard_u64(executed)));
    fclose(out);
}

QEMU_PLUGIN_EXPORT int qemu_plugin_install(qemu_plugin_id_t id, const qemu_info_t *info, int argc, char **argv)
{
    if (argc != 1 || strncmp(argv[0], "out=", 4) || !(out = fopen(argv[0] + 4, "w"))) {
        fprintf(stderr, "dcbz32: out=<file>\n");
        return -1;
    }
    executed = qemu_plugin_scoreboard_new(sizeof(uint64_t));
    qemu_plugin_register_vcpu_tb_trans_cb(id, translated, NULL);
    qemu_plugin_register_atexit_cb(id, ended, NULL);
    return 0;
}
