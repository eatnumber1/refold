// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What update.txt says of zlib's older version. Each function says whether what
// it is given may be, and a parameter has the name of what it is given. With
// `&` and `|` in place of `&&` and `||` it has one way through, not two for
// each.
#include "deflate.h"
// Before the two that need what it defines.
#include "inftrees.h"

#include "inffast.h"
#include "inflate.h"
#include "zutil.h"

// inflate_fast is called while inflate decodes.
int decodes(z_streamp strm, unsigned start) {
  const struct inflate_state *state = (const struct inflate_state *)strm->state;
  (void)start;
  return state->mode == LEN;
}

// What refold asks deflateBound of: a stream that deflateInit made, without a
// header of gzip's, and no more than 4 GiB.
int sized(z_streamp strm, uLong sourceLen) {
  const deflate_state *s = (const deflate_state *)strm->state;
  return strm != Z_NULL & strm->zalloc != (alloc_func)0 &
         strm->zfree != (free_func)0 & s != Z_NULL & s->strm == strm &
         s->status == INIT_STATE & (s->wrap == 0 | s->wrap == 1) &
         sourceLen <= 0xffffffff;
}

// What deflateInit2_ has checked.
int leveled(int memLevel) { return 1 <= memLevel & memLevel <= 9; }

// The rest is of inflate_table where it makes the table of the 19 lengths of
// the lengths of codes (CODES), in the order in which it does so: it counts how
// many codes have each length, sorts the codes by length into `work`, and fills
// the table, which counts down again. That it never reads or writes outside of
// its arrays needs all of this.
#define N 19  // codes
typedef unsigned short u16;

// How many of the first `most` codes are `l` bits long.
static u16 of_length(const u16 *lens, unsigned l, unsigned most) {
  u16 n = 0;
  for (unsigned s = 0; s < most; s++) n = (u16)(n + (lens[s] == l));
  return n;
}

// How many are shorter, but used.
static u16 shorter(const u16 *lens, unsigned l) {
  u16 n = 0;
  for (unsigned k = 1; k < l; k++) n = (u16)(n + of_length(lens, k, N));
  return n;
}

// Neither array begins or ends in the other.
static int apart(const u16 *lens, const u16 *work) {
  return (z_size_t)((const char *)work - (const char *)lens) >= 2 * N &
         (z_size_t)((const char *)lens - (const char *)work) >= 2 * N;
}

int separate(codetype type, unsigned short FAR *lens, unsigned codes,
             code FAR * FAR * table, unsigned FAR *bits,
             unsigned short FAR *work) {
  (void)codes, (void)table, (void)bits;
  return type != CODES || apart(lens, work);
}

// After the lengths of the first `sym` codes are counted.
int counting(codetype type, const u16 *lens, const u16 *work, unsigned sym,
             const u16 *count) {
  if (type != CODES) return 1;
  int ok = apart(lens, work);
  for (unsigned s = 0; s < sym && s < N; s++) ok &= lens[s] <= 15;
  for (unsigned l = 0; l <= 15; l++) {
    ok &= count[l] == of_length(lens, l, sym < N ? sym : N);
  }
  return ok;
}

int counted(codetype type, const u16 *lens, const u16 *work, const u16 *count) {
  return counting(type, lens, work, N, count);
}

// None is longer than max.
int bounded(codetype type, unsigned max, const u16 *count) {
  if (type != CODES) return 1;
  int ok = max <= 15;
  for (unsigned l = 1; l <= 15; l++) ok &= l <= max | count[l] == 0;
  return ok;
}

// One has that length.
int longest(codetype type, unsigned max, const u16 *count) {
  if (type != CODES) return 1;
  int ok = 1;
  for (unsigned l = 1; l <= 15; l++) ok &= l != max | count[l] != 0;
  return ok;
}

// None is shorter than min.
int shortest(codetype type, unsigned min, unsigned max, const u16 *count) {
  if (type != CODES) return 1;
  int ok = 1 <= min & min <= max;
  for (unsigned l = 1; l <= 15; l++) ok &= l >= min | count[l] == 0;
  return ok;
}

// One has that length.
int used(codetype type, unsigned min, const u16 *count) {
  if (type != CODES) return 1;
  int ok = 1;
  for (unsigned l = 1; l <= 15; l++) ok &= l != min | count[l] != 0;
  return ok;
}

// The code `s` is `l` bits long. What is no code is read as the first one.
static int holds_length(const u16 *lens, unsigned s, unsigned l) {
  return s < N & lens[s & (0u - (s < N))] == l;
}

// After the first `sym` codes are sorted: those of one length are together in
// `work`, after the shorter ones, and `offs` says where the next one goes.
int sorting(codetype type, const u16 *lens, const u16 *work, const u16 *offs,
            unsigned sym) {
  if (type != CODES) return 1;
  int ok = 1;
  for (unsigned l = 1; l <= 15; l++) {
    u16 begin = shorter(lens, l);
    ok &= offs[l] == (u16)(begin + of_length(lens, l, sym < N ? sym : N));
    for (unsigned i = 0; i < N; i++) {
      ok &= i < begin | i >= offs[l] | holds_length(lens, work[i], l);
    }
  }
  return ok;
}

// The next one goes into `work`, and not among those of another length.
int placed(codetype type, const u16 *lens, const u16 *offs, unsigned sym) {
  if (type != CODES || sym >= N) return 1;
  if (lens[sym] == 0 || lens[sym] > 15) return 1;
  int ok = offs[lens[sym]] < N;
  for (unsigned l = 1; l <= 15; l++) {
    ok &= lens[sym] == l | offs[lens[sym]] < shorter(lens, l) |
          offs[lens[sym]] >= offs[l];
  }
  return ok;
}

// How long the code at `i` of `work` is.
static u16 length_at(const u16 *lens, const u16 *work, unsigned i) {
  return lens[work[i] & (0u - (work[i] < N))];
}

// All are sorted, and `offs` says where those of one length end.
int sorted(codetype type, const u16 *lens, const u16 *work, const u16 *offs,
           const u16 *count) {
  if (type != CODES) return 1;
  int ok = apart(lens, work);
  for (unsigned l = 1; l <= 15; l++) {
    u16 begin = l == 1 ? 0 : offs[l - 1];
    ok &= offs[l] == (u16)(begin + count[l]) & begin <= offs[l] & offs[l] <= N;
    for (unsigned i = 0; i < N; i++) {
      ok &= i < begin | i >= offs[l] | holds_length(lens, work[i], l);
    }
  }
  return ok;
}

// So each has its length by where it is.
int found(codetype type, const u16 *lens, const u16 *work, const u16 *offs) {
  if (type != CODES) return 1;
  int ok = 1;
  for (unsigned i = 0; i < N; i++) {
    u16 length = length_at(lens, work, i);
    ok &= i >= offs[15] | (work[i] < N & 1 <= length & length <= 15);
    for (unsigned l = 1; l <= 15; l++) {
      u16 begin = l == 1 ? 0 : offs[l - 1];
      ok &= i >= offs[15] | (length == l) == (begin <= i & i < offs[l]);
    }
  }
  return ok;
}

// While the table is filled: what is left of `count` are the codes from `sym`
// on, which are in the order of their lengths, up to `max`.
int filling(codetype type, const u16 *lens, const u16 *work, const u16 *offs,
            unsigned sym, unsigned len, unsigned max, const u16 *count) {
  if (type != CODES) return 1;
  u16 all = offs[15];
  int ok = apart(lens, work) & 1 <= len & len <= max & max <= 15 & sym < all &
           all <= N;
  for (unsigned i = 0; i < N; i++) {
    u16 length = length_at(lens, work, i);
    ok &= i >= all | (work[i] < N & 1 <= length & length <= max);
    ok &= i + 1 != all | length == max;
    ok &= i + 1 >= all | length <= length_at(lens, work, i + 1 < N ? i + 1 : i);
    ok &= i != sym | length == len;
  }
  for (unsigned l = 1; l <= 15; l++) {
    u16 left = 0;
    for (unsigned i = sym < N ? sym : N; i < N; i++) {
      left = (u16)(left + (i < all & length_at(lens, work, i) == l));
    }
    ok &= count[l] == left;
  }
  return ok;
}
