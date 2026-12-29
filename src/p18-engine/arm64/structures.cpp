// The family `structures` of forms.tsv: ld1 to ld4 and st1 to st4 of whole registers, of one lane of each, and ldNr, which fills all
// lanes. Memory is read and written in pieces of 16 bytes and one of 8 at the end, whatever the lanes; the pieces are turned into
// registers by shuffles, 2 for ld2, 6 for ld3 and 8 for ld4, as many as the stores need.
#include "frame.h"

namespace p18::arm64 {

using llvm::Value;

namespace {

struct structures {
    frame &f;
    const insn &i;
    llvm::IRBuilder<> &ir;
    Value *const base;
    const bool loads;

    structures(frame &f, const insn &i) : f(f), i(i), ir(f.ir), base(f.x(i.rn)), loads(i.word >> 22 & 1) {}

    u32 reg(u32 k) const { return (i.rd + k) % 32; }
    Value *at(u32 offset) const { return offset ? ir.CreateAdd(base, f.number(64, offset)) : base; }

    void whole_registers() const {
        const u32 bytes = i.whole ? 16 : 8, all = i.count * bytes, pieces = (all + 15) / 16, each = 128 / i.lane, lanes = bytes * 8 / i.lane;
        const bool parts = i.op != op_ld1 && i.op != op_st1;
        auto alike = [&](Value *a, Value *b, bool odd) {             // the even or the odd lanes of both
            std::vector<int> mask;
            for (u32 k = 0; k < each; k++)
                mask.push_back(int(2 * k + odd));
            return f.shuffle(a, b, mask);
        };
        auto between = [&](Value *a, Value *b, bool high) {          // lanes of both in turn
            std::vector<int> mask;
            for (u32 k = 0; k < each; k++)
                mask.push_back(int(k / 2 + (high ? each / 2 : 0) + (k & 1 ? each : 0)));
            return f.shuffle(a, b, mask);
        };
        // lanes from several values, one after another: `from` tells for each lane which value and which lane of it, or nothing
        auto gathered = [&](const std::vector<Value *> &v, llvm::function_ref<int(u32)> from) {
            Value *r = nullptr;
            for (u32 n = 0; n < v.size(); n += r && n ? 1 : 2) {
                std::vector<int> mask(each, -1);
                const bool first = !r;
                for (u32 k = 0; k < each; k++) {
                    const int s = from(k);
                    if (s < 0)
                        continue;
                    const u32 value = u32(s) / each, lane = u32(s) % each;
                    if (first ? value < 2 : value == n)
                        mask[k] = int(lane + (first ? value * each : each));
                    else if (!first && value < n)
                        mask[k] = int(k);
                }
                r = first ? f.shuffle(v[0], v.size() > 1 ? v[1] : v[0], mask) : f.shuffle(r, v[n], mask);
            }
            return r;
        };
        std::vector<Value *> piece(pieces), now(i.count);
        if (loads) {
            for (u32 k = 0; k < pieces; k++) {
                const bool half = all - 16 * k < 16;
                Value *v = f.guest_load(at(16 * k), half ? 64 : 128);
                piece[k] = f.as(half ? f.insert(f.nothing(64), v, 0) : v, ir.getIntNTy(i.lane));
            }
            for (u32 r = 0; r < i.count; r++) {
                if (!parts)
                    now[r] = i.whole ? piece[r] : f.shuffle(f.as_xmm(piece[r / 2]), f.nothing(64), {int(r % 2), 2});
                else if (!i.whole)
                    now[r] = f.lower(gathered(piece, [&](u32 k) { return k < lanes ? int(k * i.count + r) : -1; }));
                else if (i.count == 2)
                    now[r] = alike(piece[0], piece[1], r);
                else if (i.count == 3)
                    now[r] = gathered(piece, [&](u32 k) { return int(k * 3 + r); });
            }
            if (parts && i.whole && i.count == 4)
                for (u32 r = 0; r < 2; r++) {
                    Value *a = alike(piece[0], piece[1], r), *b = alike(piece[2], piece[3], r);
                    now[r] = alike(a, b, false), now[r + 2] = alike(a, b, true);
                }
            for (u32 r = 0; r < i.count; r++)
                f.set_v(reg(r), now[r]);
            return;
        }
        for (u32 r = 0; r < i.count; r++)
            now[r] = f.lanes(reg(r), i.lane);
        if (!parts && i.whole) {
            piece = now;
        } else if (!parts) {
            for (u32 k = 0; k < pieces; k++)
                piece[k] = 2 * k + 1 < i.count ? f.shuffle(f.as_xmm(now[2 * k]), f.as_xmm(now[2 * k + 1]), {0, 2}) : now[2 * k];
        } else if (i.whole && i.count == 4) {
            Value *a[] = {between(now[0], now[2], false), between(now[0], now[2], true)}, *b[] = {between(now[1], now[3], false), between(now[1], now[3], true)};
            for (u32 k = 0; k < 4; k++)
                piece[k] = between(a[k / 2], b[k / 2], k & 1);
        } else if (i.whole && i.count == 2) {
            piece = {between(now[0], now[1], false), between(now[0], now[1], true)};
        } else {
            for (u32 p = 0; p < pieces; p++)
                piece[p] = gathered(now, [&](u32 k) {
                    const u32 n = p * each + k;
                    return n < lanes * i.count ? int(n % i.count * each + n / i.count) : -1;
                });
        }
        for (u32 k = 0; k < pieces; k++)
            f.guest_store(at(16 * k), all - 16 * k < 16 ? f.extract(f.as_xmm(piece[k]), 0) : f.as_xmm(piece[k]));
    }

    void one_lane() const {
        const u32 bytes = i.lane / 8;
        const bool everywhere = i.element == no_element;             // ldNr
        if (!loads) {
            std::vector<Value *> v;
            for (u32 r = 0; r < i.count; r++)
                v.push_back(f.extract(f.lanes(reg(r), i.lane), i.element));
            for (u32 r = 0; r < i.count; r++)
                f.guest_store(at(r * bytes), v[r]);
            return;
        }
        std::vector<Value *> v;
        for (u32 r = 0; r < i.count; r++)
            v.push_back(f.guest_load(at(r * bytes), i.lane));
        for (u32 r = 0; r < i.count; r++) {
            Value *now = everywhere ? f.repeated(f.insert(f.nothing(i.lane), v[r], 0), 0) : f.insert(f.lanes(reg(r), i.lane), v[r], i.element);
            f.set_v(reg(r), everywhere && !i.whole ? f.lower(now) : now);
        }
    }
};

}  // namespace

outcome lift_structures(frame &f, const insn &i) {
    const structures s(f, i);
    Value *after = i.index != index_post ? nullptr : f.ir.CreateAdd(s.base, i.rm == zero ? f.number(64, u64(i.value)) : f.x(i.rm));
    if (i.layout == layout_asisdlse || i.layout == layout_asisdlsep)
        s.whole_registers();
    else
        s.one_lane();
    if (after)
        f.set_x(i.rn, after);
    return outcome::translated;
}

}  // namespace p18::arm64
