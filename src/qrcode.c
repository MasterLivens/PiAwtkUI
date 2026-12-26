/**
 * \file qrcode.c
 * \brief 轻量纯 C ISO/IEC 18004 QR Code 编码器（Byte 模式，EC Level M，Version 1..10）。
 */
#include "qrcode.h"

#include <string.h>

typedef struct _qr_ver_spec_t {
  int32_t version;
  int32_t size;
  int32_t total_cw;
  int32_t ec_per_blk;
  int32_t g1_blks;
  int32_t g1_data;
  int32_t g2_blks;
  int32_t g2_data;
  int32_t align_n;
  int32_t align[3];
} qr_ver_spec_t;

/* ISO/IEC 18004 Table 9 (EC Level M) + Annex E alignment coordinates */
static const qr_ver_spec_t kVerM[10] = {
    {1,  21,  26, 10, 1, 16, 0,  0, 0, {0,  0,  0}},
    {2,  25,  44, 16, 1, 28, 0,  0, 2, {6, 18,  0}},
    {3,  29,  70, 26, 1, 44, 0,  0, 2, {6, 22,  0}},
    {4,  33, 100, 18, 2, 32, 0,  0, 2, {6, 26,  0}},
    {5,  37, 134, 24, 2, 43, 0,  0, 2, {6, 30,  0}},
    {6,  41, 172, 16, 4, 27, 0,  0, 2, {6, 34,  0}},
    {7,  45, 196, 18, 4, 31, 0,  0, 3, {6, 22, 38}},
    {8,  49, 242, 22, 2, 38, 2, 39, 3, {6, 24, 42}},
    {9,  53, 292, 22, 3, 36, 2, 37, 3, {6, 26, 46}},
    {10, 57, 346, 26, 4, 43, 1, 44, 3, {6, 28, 50}},
};

/* GF(256) with primitive polynomial x^8 + x^4 + x^3 + x^2 + 1 (0x11D) */
static uint8_t gf_mul(uint8_t a, uint8_t b) {
  uint8_t r = 0;
  int32_t i;
  for (i = 0; i < 8; i++) {
    if (b & 1) r ^= a;
    a = (uint8_t)((a << 1) ^ ((a & 0x80) ? 0x1D : 0));
    b >>= 1;
  }
  return r;
}

static void rs_compute_ec(const uint8_t* data, int32_t data_len, uint8_t* ec, int32_t ec_len) {
  uint8_t gen[32];
  int32_t i, j;
  uint8_t root = 1;
  memset(gen, 0, sizeof(gen));
  gen[ec_len - 1] = 1;
  for (i = 0; i < ec_len; i++) {
    for (j = 0; j < ec_len; j++) {
      gen[j] = gf_mul(gen[j], root);
      if (j + 1 < ec_len) gen[j] ^= gen[j + 1];
    }
    root = gf_mul(root, 2);
  }
  memset(ec, 0, (size_t)ec_len);
  for (i = 0; i < data_len; i++) {
    uint8_t factor = (uint8_t)(data[i] ^ ec[0]);
    memmove(ec, ec + 1, (size_t)(ec_len - 1));
    ec[ec_len - 1] = 0;
    for (j = 0; j < ec_len; j++) {
      ec[j] ^= gf_mul(gen[j], factor);
    }
  }
}

static void bit_push(uint8_t* buf, int32_t* bit_len, uint32_t val, int32_t nbits) {
  int32_t i;
  for (i = nbits - 1; i >= 0; i--) {
    int32_t pos = (*bit_len)++;
    if ((val >> i) & 1u) {
      buf[pos >> 3] |= (uint8_t)(1u << (7 - (pos & 7)));
    }
  }
}

static void set_func(uint8_t* mods, uint8_t* is_func, int32_t sz, int32_t x, int32_t y,
                     uint8_t dark) {
  if (x < 0 || y < 0 || x >= sz || y >= sz) return;
  mods[y * sz + x] = dark ? 1 : 0;
  is_func[y * sz + x] = 1;
}

static void draw_finder(uint8_t* mods, uint8_t* is_func, int32_t sz, int32_t cx, int32_t cy) {
  int32_t dy, dx;
  for (dy = -4; dy <= 4; dy++) {
    for (dx = -4; dx <= 4; dx++) {
      int32_t x = cx + dx;
      int32_t y = cy + dy;
      int32_t d = tk_max(tk_abs(dx), tk_abs(dy));
      if (x >= 0 && y >= 0 && x < sz && y < sz) {
        uint8_t dark = (d != 2 && d != 4) ? 1 : 0;
        set_func(mods, is_func, sz, x, y, dark);
      }
    }
  }
}

static void draw_alignment(uint8_t* mods, uint8_t* is_func, int32_t sz, int32_t cx, int32_t cy) {
  int32_t dy, dx;
  for (dy = -2; dy <= 2; dy++) {
    for (dx = -2; dx <= 2; dx++) {
      int32_t d = tk_max(tk_abs(dx), tk_abs(dy));
      set_func(mods, is_func, sz, cx + dx, cy + dy, (d != 1) ? 1 : 0);
    }
  }
}

static void draw_format_bits(uint8_t* mods, uint8_t* is_func, int32_t sz, int32_t mask) {
  /* EC Level M = 0b00, 3-bit mask => 5-bit data */
  uint32_t data = (0u << 3) | (uint32_t)(mask & 7);
  uint32_t rem = data;
  uint32_t bits;
  int32_t i;
  for (i = 0; i < 10; i++) {
    rem = (rem << 1) ^ ((rem >> 9) * 0x537u);
  }
  bits = ((data << 10) | rem) ^ 0x5412u;

  /* Top-left copy */
  for (i = 0; i <= 5; i++) set_func(mods, is_func, sz, 8, i, (uint8_t)((bits >> i) & 1u));
  set_func(mods, is_func, sz, 8, 7, (uint8_t)((bits >> 6) & 1u));
  set_func(mods, is_func, sz, 8, 8, (uint8_t)((bits >> 7) & 1u));
  set_func(mods, is_func, sz, 7, 8, (uint8_t)((bits >> 8) & 1u));
  for (i = 9; i < 15; i++) set_func(mods, is_func, sz, 14 - i, 8, (uint8_t)((bits >> i) & 1u));

  /* Top-right & bottom-left copy */
  for (i = 0; i < 8; i++) set_func(mods, is_func, sz, sz - 1 - i, 8, (uint8_t)((bits >> i) & 1u));
  for (i = 8; i < 15; i++)
    set_func(mods, is_func, sz, 8, sz - 15 + i, (uint8_t)((bits >> i) & 1u));
  set_func(mods, is_func, sz, 8, sz - 8, 1); /* dark module */
}

static void draw_version_bits(uint8_t* mods, uint8_t* is_func, int32_t sz, int32_t version) {
  uint32_t rem = (uint32_t)version;
  uint32_t bits;
  int32_t i;
  if (version < 7) return;
  for (i = 0; i < 12; i++) {
    rem = (rem << 1) ^ ((rem >> 11) * 0x1F25u);
  }
  bits = ((uint32_t)version << 12) | rem;
  for (i = 0; i < 18; i++) {
    uint8_t bit = (uint8_t)((bits >> i) & 1u);
    int32_t a = sz - 11 + (i % 3);
    int32_t b = i / 3;
    set_func(mods, is_func, sz, a, b, bit);
    set_func(mods, is_func, sz, b, a, bit);
  }
}

static bool_t mask_bit(int32_t mask, int32_t x, int32_t y) {
  switch (mask) {
    case 0: return ((x + y) % 2) == 0;
    case 1: return (y % 2) == 0;
    case 2: return (x % 3) == 0;
    case 3: return ((x + y) % 3) == 0;
    case 4: return ((y / 2 + x / 3) % 2) == 0;
    case 5: return ((x * y) % 2 + (x * y) % 3) == 0;
    case 6: return (((x * y) % 2 + (x * y) % 3) % 2) == 0;
    case 7: return (((x + y) % 2 + (x * y) % 3) % 2) == 0;
    default: return FALSE;
  }
}

static int32_t score_penalty(const uint8_t* mods, int32_t sz) {
  int32_t pen = 0;
  int32_t y, x, dark = 0;

  /* Rule 1: runs of 5+ same-color modules in rows & cols */
  for (y = 0; y < sz; y++) {
    int32_t run = 1;
    uint8_t prev = mods[y * sz];
    for (x = 1; x < sz; x++) {
      uint8_t cur = mods[y * sz + x];
      if (cur == prev) {
        run++;
      } else {
        if (run >= 5) pen += 3 + (run - 5);
        prev = cur;
        run = 1;
      }
    }
    if (run >= 5) pen += 3 + (run - 5);
  }
  for (x = 0; x < sz; x++) {
    int32_t run = 1;
    uint8_t prev = mods[x];
    for (y = 1; y < sz; y++) {
      uint8_t cur = mods[y * sz + x];
      if (cur == prev) {
        run++;
      } else {
        if (run >= 5) pen += 3 + (run - 5);
        prev = cur;
        run = 1;
      }
    }
    if (run >= 5) pen += 3 + (run - 5);
  }

  /* Rule 2: 2x2 blocks */
  for (y = 0; y < sz - 1; y++) {
    for (x = 0; x < sz - 1; x++) {
      uint8_t c = mods[y * sz + x];
      if (c == mods[y * sz + x + 1] && c == mods[(y + 1) * sz + x] &&
          c == mods[(y + 1) * sz + x + 1]) {
        pen += 3;
      }
    }
  }

  /* Rule 4: balance of dark modules */
  for (y = 0; y < sz * sz; y++) {
    if (mods[y]) dark++;
  }
  {
    int32_t total = sz * sz;
    int32_t k = tk_abs(dark * 20 - total * 10) / total;
    pen += k * 10;
  }
  return pen;
}

bool_t pigui_qr_encode(const char* text, pigui_qr_t* out) {
  size_t len;
  int32_t vi;
  const qr_ver_spec_t* sp = NULL;
  uint8_t data_cw[256];
  uint8_t all_cw[360];
  uint8_t ec_blks[5][32];
  const uint8_t* data_ptrs[5];
  int32_t data_lens[5];
  int32_t n_blks;
  int32_t max_data_len;
  int32_t bit_len = 0;
  int32_t data_cap;
  int32_t count_bits;
  int32_t i, b, sz;
  uint8_t base_mods[PIGUI_QR_MAX_SIZE * PIGUI_QR_MAX_SIZE];
  uint8_t is_func[PIGUI_QR_MAX_SIZE * PIGUI_QR_MAX_SIZE];
  uint8_t cand[PIGUI_QR_MAX_SIZE * PIGUI_QR_MAX_SIZE];
  int32_t best_mask = 0;
  int32_t best_pen = 0x7fffffff;

  if (text == NULL || out == NULL) return FALSE;
  len = strlen(text);
  if (len == 0 || len > 213) return FALSE;

  for (vi = 0; vi < 10; vi++) {
    int32_t cap = kVerM[vi].g1_blks * kVerM[vi].g1_data + kVerM[vi].g2_blks * kVerM[vi].g2_data;
    int32_t cb = (kVerM[vi].version >= 10) ? 16 : 8;
    int32_t need_bits = 4 + cb + (int32_t)len * 8;
    if (need_bits <= cap * 8) {
      sp = &kVerM[vi];
      break;
    }
  }
  if (sp == NULL) return FALSE;

  /* 1) 组装 Byte 模式数据码字 */
  memset(data_cw, 0, sizeof(data_cw));
  data_cap = sp->g1_blks * sp->g1_data + sp->g2_blks * sp->g2_data;
  count_bits = (sp->version >= 10) ? 16 : 8;
  bit_push(data_cw, &bit_len, 0x4u, 4); /* Byte mode */
  bit_push(data_cw, &bit_len, (uint32_t)len, count_bits);
  for (i = 0; i < (int32_t)len; i++) {
    bit_push(data_cw, &bit_len, (uint8_t)text[i], 8);
  }
  /* Terminator (up to 4 zero bits) + pad to byte boundary */
  {
    int32_t term = tk_min(4, data_cap * 8 - bit_len);
    if (term > 0) bit_push(data_cw, &bit_len, 0, term);
    if (bit_len & 7) bit_push(data_cw, &bit_len, 0, 8 - (bit_len & 7));
  }
  {
    uint8_t pad = 0xEC;
    while (bit_len < data_cap * 8) {
      bit_push(data_cw, &bit_len, pad, 8);
      pad = (pad == 0xEC) ? 0x11 : 0xEC;
    }
  }

  /* 2) 分块计算 Reed-Solomon 纠错码字并交织 */
  n_blks = sp->g1_blks + sp->g2_blks;
  {
    int32_t off = 0;
    for (b = 0; b < n_blks; b++) {
      int32_t dl = (b < sp->g1_blks) ? sp->g1_data : sp->g2_data;
      data_ptrs[b] = data_cw + off;
      data_lens[b] = dl;
      rs_compute_ec(data_ptrs[b], dl, ec_blks[b], sp->ec_per_blk);
      off += dl;
    }
  }
  max_data_len = tk_max(sp->g1_data, sp->g2_data);
  {
    int32_t out_i = 0;
    for (i = 0; i < max_data_len; i++) {
      for (b = 0; b < n_blks; b++) {
        if (i < data_lens[b]) all_cw[out_i++] = data_ptrs[b][i];
      }
    }
    for (i = 0; i < sp->ec_per_blk; i++) {
      for (b = 0; b < n_blks; b++) {
        all_cw[out_i++] = ec_blks[b][i];
      }
    }
  }

  /* 3) 绘制功能图形（定位、定时、对齐、版本、格式占位） */
  sz = sp->size;
  memset(base_mods, 0, sizeof(base_mods));
  memset(is_func, 0, sizeof(is_func));
  for (i = 0; i < sz; i++) {
    set_func(base_mods, is_func, sz, 6, i, (uint8_t)((i & 1) == 0));
    set_func(base_mods, is_func, sz, i, 6, (uint8_t)((i & 1) == 0));
  }
  draw_finder(base_mods, is_func, sz, 3, 3);
  draw_finder(base_mods, is_func, sz, sz - 4, 3);
  draw_finder(base_mods, is_func, sz, 3, sz - 4);
  if (sp->align_n > 0) {
    int32_t r, c;
    for (r = 0; r < sp->align_n; r++) {
      for (c = 0; c < sp->align_n; c++) {
        if ((r == 0 && c == 0) || (r == 0 && c == sp->align_n - 1) ||
            (r == sp->align_n - 1 && c == 0)) {
          continue;
        }
        draw_alignment(base_mods, is_func, sz, sp->align[c], sp->align[r]);
      }
    }
  }
  draw_format_bits(base_mods, is_func, sz, 0);
  draw_version_bits(base_mods, is_func, sz, sp->version);

  /* 4) 按标准蛇形路径填充数据与纠错比特 */
  {
    int32_t bit_idx = 0;
    int32_t total_bits = sp->total_cw * 8;
    int32_t right;
    for (right = sz - 1; right >= 1; right -= 2) {
      int32_t vert;
      if (right == 6) right = 5;
      for (vert = 0; vert < sz; vert++) {
        int32_t y = (((right + 1) & 2) == 0) ? (sz - 1 - vert) : vert;
        int32_t j;
        for (j = 0; j < 2; j++) {
          int32_t x = right - j;
          if (!is_func[y * sz + x]) {
            uint8_t bit = 0;
            if (bit_idx < total_bits) {
              bit = (uint8_t)((all_cw[bit_idx >> 3] >> (7 - (bit_idx & 7))) & 1u);
            }
            base_mods[y * sz + x] = bit;
            bit_idx++;
          }
        }
      }
    }
  }

  /* 5) 评估 8 种掩码，选惩罚分最低者 */
  for (i = 0; i < 8; i++) {
    int32_t y, x, pen;
    memcpy(cand, base_mods, (size_t)(sz * sz));
    for (y = 0; y < sz; y++) {
      for (x = 0; x < sz; x++) {
        if (!is_func[y * sz + x] && mask_bit(i, x, y)) {
          cand[y * sz + x] ^= 1;
        }
      }
    }
    draw_format_bits(cand, is_func, sz, i);
    pen = score_penalty(cand, sz);
    if (pen < best_pen) {
      best_pen = pen;
      best_mask = i;
      memcpy(out->modules, cand, (size_t)(sz * sz));
    }
  }
  (void)best_mask;
  out->size = sz;
  return TRUE;
}

bool_t pigui_qr_get(const pigui_qr_t* qr, int32_t x, int32_t y) {
  if (qr == NULL || qr->size <= 0 || x < 0 || y < 0 || x >= qr->size || y >= qr->size) {
    return FALSE;
  }
  return qr->modules[y * qr->size + x] ? TRUE : FALSE;
}
