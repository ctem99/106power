// p18-run: the runtime linked without a program. It runs an x86-64 program from its kept file (cache/format.h), and has the
// translator make that file when there is none or when the one there is refused.
//
//   p18-run [--kept FOLDER] [--translator FILE] [--order barrier|barrier-strict|sao] [--report FILE] PROGRAM [ARGUMENT...]
//
// --kept: where the kept files are, /var/cache/p18 when not given. --translator: p18-program, /usr/libexec/p18/p18-program
// when not given. --order: how the code has to keep x86's order (order.h), barrier when not given. --report: a file that
// gets a line for a file that was refused, with the reason, one with the number of regions that this start translated, and at
// the end one with what the JIT did.
//
// A sum shows damage, not who wrote a file. So a kept file is taken only from root or from the user the program runs as, and
// only when nobody else may write to it. A program with the rights of another user (AT_SECURE) gets less: no options, files
// of root's in the system's folder only, the program's file as the system opened it, and no translation; root makes the
// file by starting the program once.
#include "../order.h"
#include "../runtime/runtime.h"
#include "p18-version.h"
#include "sha256.h"

namespace p18 {

extern "C" {
void *memcpy(void *, const void *, unsigned long);
void *memset(void *, int, unsigned long);
u64 p18_trap(state *, u64, u64);
u64 p18_untranslated(state *);
extern u32 p18_across;
}

constexpr bool little_host = __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__;

static const u8 system_folder[] = "/var/cache/p18", system_translator[] = "/usr/libexec/p18/p18-program";

// asm-generic/fcntl.h with x86's numbers, asm-generic/mman-common.h, linux/stat.h, linux/sched.h: see system_call
enum : u64 { write_only = 1, create = 0x40, append = 0x400, not_blocking = 0x800, no_link = 0x20000, close_on_exec = 0x80000 };
enum : u64 { private_file = 2, fixed_no_replace = 0x100000 };
enum : u32 { type_bits = 0170000, ordinary_file = 0100000, others_write = 022 };
constexpr u64 child_ended = 17;                       // SIGCHLD
constexpr s64 not_there = -2, no_child = -10;

struct file_status { u32 mode, owner; u64 size; };

static u64 number(const void *p) { return reinterpret_cast<u64>(p); }

static bool status(u64 file, file_status *s) {
    u64 all[18];                                      // asm/stat.h: device, inode, links, mode and owner, group, device, size
    if (system_call(linux_fstat, file, number(all)) < 0)
        return false;
    const u32 *half = reinterpret_cast<const u32 *>(all);
    *s = {half[6], half[7], all[6]};
    return true;
}

static bool read_all(u64 file, void *to, u64 size) {
    for (u64 done = 0; done < size;) {
        const s64 r = system_call(linux_pread64, file, number(to) + done, size - done, done);
        if (r <= 0 && r != interrupted)
            return false;
        done += r > 0 ? u64(r) : 0;
    }
    return true;
}

static bool same(const void *a, const void *b, u64 size) {
    for (u64 k = 0; k < size; k++)
        if (static_cast<const u8 *>(a)[k] != static_cast<const u8 *>(b)[k])
            return false;
    return true;
}

static u64 length(const u8 *text) {
    u64 n = 0;
    while (text[n])
        n++;
    return n;
}

static bool is(const u8 *text, const char *other) { return same(text, other, length(reinterpret_cast<const u8 *>(other)) + 1); }

static const char *characters(const u8 *text) { return reinterpret_cast<const char *>(text); }

// the options, and the names of the files

struct request {
    const u8 *folder = system_folder, *translator = system_translator, *order_name = reinterpret_cast<const u8 *>("barrier"), *report = nullptr;
    enum order order = order::barrier;
    const u8 *program = nullptr;
    char kept[4096 + 256];                            // the kept file's name
};

static void read_options(request &r, start_values &v) {
    u64 k = 1;
    for (; k < v.arguments && v.argument[k][0] == '-' && v.argument[k][1] == '-'; k += 2) {
        const u8 *name = v.argument[k], *value = k + 1 < v.arguments ? v.argument[k + 1] : nullptr;
        if (v.secure)
            (say() << "no options for a program with the rights of another user").end();
        if (is(name, "--kept") && value)
            r.folder = value;
        else if (is(name, "--translator") && value)
            r.translator = value;
        else if (is(name, "--report") && value)
            r.report = value;
        else if (is(name, "--order") && value && (is(value, "barrier") || is(value, "barrier-strict") || is(value, "sao")))
            r.order_name = value, r.order = is(value, "sao") ? order::sao : is(value, "barrier") ? order::barrier : order::barrier_strict;
        else
            (say() << "not understood: " << characters(name)).end();
    }
    if (k >= v.arguments)
        (say() << "usage: p18-run [--kept FOLDER] [--translator FILE] [--order barrier|barrier-strict|sao] [--report FILE] PROGRAM [ARGUMENT...]").end();
    v.arguments -= k;
    v.argument += k;
    v.path = r.program = v.argument[0];
}

// The program's own name and 16 digits of the sha256 of where it lies, so that a program that changed finds its old file.
static void name_kept(request &r, u64 file) {
    char link[] = "/proc/self/fd/\0\0\0\0\0\0\0\0\0\0\0";
    u32 end = sizeof link - 12, digits = 1;
    for (u64 n = file; n >= 10; n /= 10)
        digits++;
    for (u64 n = file, k = digits; k--; n /= 10)
        link[end + k] = char('0' + n % 10);
    u8 path[4096];
    const s64 size = system_call(linux_readlink, number(link), number(path), sizeof path);
    if (size <= 0 || size == s64(sizeof path))
        (say() << characters(r.program) << ": where it lies is not to be had from /proc").end();
    u64 base = u64(size);
    while (base && path[base - 1] != '/')
        base--;
    const u64 folder = length(r.folder);
    if (folder + u64(size) - base + 19 > sizeof r.kept)
        (say() << "the name of the kept file is too long").end();
    char *to = r.kept;
    memcpy(to, r.folder, folder);
    to[folder] = '/';
    to += folder + 1;
    memcpy(to, path + base, u64(size) - base);
    to += u64(size) - base;
    *to++ = '-';
    const sha256 s = sum_of(path, u64(size));
    for (u32 k = 0; k < 16; k++)
        *to++ = "0123456789abcdef"[s.byte[k / 2] >> (k % 2 ? 0 : 4) & 15];
    *to = 0;
}

// the check

static const kept_contents &contents() { return *reinterpret_cast<const kept_contents *>(kept_base + sizeof(kept_head)); }

template <class T> static const T *listed(const kept_list &l) { return reinterpret_cast<const T *>(kept_base + l.at); }

// Whether the file is what `wanted` states and whole; it is mapped then. If not, `why` has the reason.
static bool accept(const request &r, const start_values &v, const kept_head &wanted, message &why) {
    const s64 opened = system_call(linux_open, number(r.kept), no_link | not_blocking | close_on_exec);
    if (opened < 0) {
        if (opened == not_there)
            why << "there is none";
        else
            why << "it cannot be opened, error " << u64(-opened);
        return false;
    }
    const u64 file = u64(opened);
    struct closed {
        u64 file;
        ~closed() { system_call(linux_close, file); }
    } at_the_end{file};

    file_status s;
    kept_head h;
    if (!status(file, &s) || (s.mode & type_bits) != ordinary_file)
        return why << "it is no ordinary file", false;
    if (s.owner && (v.secure || s.owner != v.effective_user))
        return why << "its owner is user " << u64{s.owner}, false;
    if (s.mode & others_write)
        return why << "others than its owner may write to it", false;
    if (s.size < sizeof h || !read_all(file, &h, sizeof h))
        return why << "its length is " << s.size << ", less than a head has", false;
    if (!same(h.magic, wanted.magic, sizeof h.magic))
        return why << "it is no kept translation", false;
    if (h.byte_order != wanted.byte_order)
        return why << "it is for a host of the other byte order", false;
    if (h.format != wanted.format)
        return why << "its format is " << u64{h.format} << ", not " << u64{wanted.format}, false;
    if (!same(h.engine, wanted.engine, sizeof h.engine))
        return why << "another version of the engine made it", false;
    if (h.options.processor != wanted.options.processor)
        return why << "its code is for processor level " << h.options.processor << ", not " << wanted.options.processor, false;
    if (h.options.order != wanted.options.order)
        return why << "it was made with other options: order " << h.options.order << ", not " << wanted.options.order, false;
    if (h.options.denormals != wanted.options.denormals)
        return why << "it was made with other options: denormals " << h.options.denormals << ", not " << wanted.options.denormals, false;
    if (h.options.guest_level != wanted.options.guest_level)
        return why << "it was made with other options: guest level " << h.options.guest_level << ", not " << wanted.options.guest_level, false;
    if (h.input_size != wanted.input_size || !same(h.input, wanted.input, sizeof h.input))
        return why << "it was made of another input", false;
    if (h.owner != s.owner)
        return why << "user " << h.owner << " made it, and it belongs to user " << u64{s.owner}, false;
    if (h.length != s.size || h.length < sizeof(kept_head) + sizeof(kept_contents))
        return why << "its length is " << s.size << ", not " << h.length, false;

    if (u64(system_call(linux_mmap, kept_base, h.length, 1, private_file | fixed_no_replace, file, 0)) != kept_base)
        (say() << "the memory at " << hex{kept_base} << ", " << h.length << " bytes, is not to be had").end();
    const sha256 sum = sum_of_pieces(reinterpret_cast<const u8 *>(kept_base) + sizeof h, h.length - sizeof h, kept_piece);
    if (!same(sum.byte, h.sum, sizeof h.sum)) {
        system_call(linux_munmap, kept_base, h.length);
        return why << "its content is damaged: the sum is another one", false;
    }
    kept_end = kept_base + h.length;
    return true;
}

// the translator

static void translate(const request &r) {
    const s64 child = system_call(linux_clone, child_ended);
    if (child == 0) {
        const u64 nothing = u64(system_call(linux_open, number("/dev/null"), 2));
        const u8 *const arguments[] = {
            r.translator, reinterpret_cast<const u8 *>("--kept"), reinterpret_cast<const u8 *>("--order"), r.order_name, r.program,
            reinterpret_cast<const u8 *>(r.kept), little_host ? reinterpret_cast<const u8 *>("--little") : nullptr, nullptr};
        const u8 *const variables[] = {nullptr};
        system_call(linux_dup2, nothing, 0);          // what it reads and says is not the program's
        system_call(linux_dup2, nothing, 1);
        const s64 error = system_call(linux_execve, number(r.translator), number(arguments), number(variables));
        (say() << "the translator " << characters(r.translator) << " cannot be started, error " << u64(-error)).end();
    }
    if (child < 0)
        (say() << "the translator cannot be started, error " << u64(-child)).end();
    u32 how = 0;
    s64 ended;
    do
        ended = system_call(linux_wait4, u64(child), number(&how));
    while (ended == interrupted);
    if (how || (ended < 0 && ended != no_child))      // the signal's number in the lowest 7 bits, the exit status in the next byte
        (say() << characters(r.program) << " is not translated: the translator ended with "
               << (how & 127 ? "signal " : "status ") << (how & 127 ? how & 127 : how >> 8 & 255)).end();
}

static void report(const request &r, const message &m) {
    if (!r.report)
        return;
    const s64 file = system_call(linux_open, number(r.report), write_only | create | append | close_on_exec, 0644);
    if (file < 0)
        (say() << characters(r.report) << " cannot be written").end();
    m.write(u64(file));
    system_call(linux_close, u64(file));
}

// the places that hold addresses

static void fill_tables(const kept_contents &c) {
    static const void *const symbols[] = {
#define P18_ADDRESS(name) reinterpret_cast<const void *>(&name),
        P18_RUNTIME_SYMBOLS(P18_ADDRESS)
#undef P18_ADDRESS
    };
    if (!c.tables.count)
        return;
    bool right = system_protect(kept_base + c.tables.at, c.tables.count, true, false);
    if (right) {
        const kept_move *move = listed<kept_move>(c.moves);
        for (u64 k = 0; k < c.moves.count; k++)
            *reinterpret_cast<u64 *>(kept_base + move[k]) += kept_base;
        const kept_import *import = listed<kept_import>(c.imports);
        for (u64 k = 0; k < c.imports.count; k++) {
            const void *symbol = symbols[import[k].symbol];
            if (import[k].whole)
                memcpy(reinterpret_cast<void *>(kept_base + import[k].at), symbol, 24);
            else
                *reinterpret_cast<const void **>(kept_base + import[k].at) = symbol;
        }
        right = system_protect(kept_base + c.tables.at, c.tables.count, false, false);
    }
    if (!right)
        (say() << "the tables of the kept code cannot be written").end();
}

static u8 *input;                                     // the program's file; its segments are copied from it
static u64 input_size;
static guest_segment segments[64];

void open_kept(start_values &v) {
    request r;
    read_options(r, v);
    if (v.secure && v.file == no_file)
        (say() << characters(r.program) << ": the system did not hand over the opened file of a program with the rights of another user").end();
    const u64 file = v.file != no_file ? v.file : u64(system_call(linux_open, number(r.program), close_on_exec));
    file_status s;
    if (s64(file) < 0 || !status(file, &s) || (s.mode & type_bits) != ordinary_file || !s.size)
        (say() << characters(r.program) << " cannot be read").end();
    input_size = s.size;
    input = reinterpret_cast<u8 *>(system_memory(input_size));
    if (!input || !read_all(file, input, s.size))
        (say() << characters(r.program) << " cannot be read, " << s.size << " bytes").end();
    name_kept(r, file);
    system_call(linux_close, file);

    kept_head wanted{};
    memcpy(wanted.magic, kept_magic, sizeof kept_magic);
    wanted.byte_order = little_host ? kept_little : kept_big;
    wanted.format = kept_format;
    memcpy(wanted.engine, engine_version, sizeof engine_version);
    wanted.options = {kept_processor, u64(r.order), kept_denormals, kept_guest_level};
    const sha256 sum = sum_of(input, s.size);
    memcpy(wanted.input, sum.byte, sizeof sum);
    wanted.input_size = s.size;

    message why;
    const bool kept_one = accept(r, v, wanted, why);
    if (!kept_one) {
        report(r, message() << r.kept << ": refused: " << why.text());
        if (v.secure)
            (say() << r.kept << ": " << why.text() << "; root makes it by starting the program once").end();
        translate(r);
        message again;
        if (!accept(r, v, wanted, again))
            (say() << r.kept << ", made just now, is refused: " << again.text()).end();
    }

    const kept_contents &c = contents();
    report(r, message() << r.kept << ": regions " << c.entries.count << ", translated by this start " << (kept_one ? 0 : c.entries.count));
    fill_tables(c);
    if (!system_run(kept_base + c.code.at, c.code.count))
        (say() << "the kept code cannot be made to run").end();
    if (c.segments.count > sizeof segments / sizeof *segments)
        (say() << characters(r.program) << " has " << c.segments.count << " segments").end();
    for (u64 k = 0; k < c.segments.count; k++) {
        const kept_segment &g = listed<kept_segment>(c.segments)[k];
        segments[k] = {g.address, g.size, g.filled, input + g.from, g.rights};
    }
    program = {c.entry, c.headers, c.header_size, c.header_count, wanted.options.order, c.segments.count, segments, c.entries.count, nullptr,
               c.code_pages.count, listed<guest_code_page>(c.code_pages), listed<u32>(c.page_regions)};
    kept_entries = listed<kept_entry>(c.entries);
    kept_faults = listed<kept_fault>(c.faults);
    kept_fault_count = c.faults.count;
    kept_values = listed<u8>(c.values);
    if (r.report)
        report_file = r.report;
}

void close_input() {
    if (input)
        system_call(linux_munmap, number(input), input_size);
}

}  // namespace p18
