#include "internal/h264_internal.h"

struct cavlc_vlc {
  uint16_t code;
  uint8_t bits;
  uint8_t val; /* for coeff_token: (tc << 2) | t1 */
};

/* ITU-T H.264 Table 9-5: coeff_token (0 <= nC < 2) */
static const struct cavlc_vlc k_ct_0[62] = {
    {0x01u, 1u, (0u << 2) | 0u},  {0x01u, 2u, (1u << 2) | 1u},
    {0x01u, 3u, (2u << 2) | 2u},  {0x03u, 5u, (3u << 2) | 3u},
    {0x05u, 6u, (1u << 2) | 0u},  {0x04u, 6u, (2u << 2) | 1u},
    {0x03u, 6u, (4u << 2) | 3u},  {0x05u, 7u, (3u << 2) | 2u},
    {0x04u, 7u, (5u << 2) | 3u},  {0x07u, 8u, (2u << 2) | 0u},
    {0x06u, 8u, (3u << 2) | 1u},  {0x05u, 8u, (4u << 2) | 2u},
    {0x04u, 8u, (6u << 2) | 3u},  {0x07u, 9u, (3u << 2) | 0u},
    {0x06u, 9u, (4u << 2) | 1u},  {0x05u, 9u, (5u << 2) | 2u},
    {0x04u, 9u, (7u << 2) | 3u},  {0x07u, 10u, (4u << 2) | 0u},
    {0x06u, 10u, (5u << 2) | 1u}, {0x05u, 10u, (6u << 2) | 2u},
    {0x04u, 10u, (8u << 2) | 3u}, {0x07u, 11u, (5u << 2) | 0u},
    {0x06u, 11u, (6u << 2) | 1u}, {0x05u, 11u, (7u << 2) | 2u},
    {0x04u, 11u, (9u << 2) | 3u}, {0x0Fu, 13u, (6u << 2) | 0u},
    {0x0Eu, 13u, (7u << 2) | 1u}, {0x0Du, 13u, (8u << 2) | 2u},
    {0x0Cu, 13u, (10u << 2) | 3u},{0x0Bu, 13u, (7u << 2) | 0u},
    {0x0Au, 13u, (8u << 2) | 1u}, {0x09u, 13u, (9u << 2) | 2u},
    {0x08u, 13u, (8u << 2) | 0u}, {0x0Fu, 14u, (9u << 2) | 0u},
    {0x0Eu, 14u, (9u << 2) | 1u}, {0x0Du, 14u, (10u << 2) | 2u},
    {0x0Cu, 14u, (11u << 2) | 3u},{0x0Bu, 14u, (10u << 2) | 0u},
    {0x0Au, 14u, (10u << 2) | 1u},{0x09u, 14u, (11u << 2) | 2u},
    {0x08u, 14u, (12u << 2) | 3u},{0x0Fu, 15u, (11u << 2) | 0u},
    {0x0Eu, 15u, (11u << 2) | 1u},{0x0Du, 15u, (12u << 2) | 2u},
    {0x0Cu, 15u, (13u << 2) | 3u},{0x0Bu, 15u, (12u << 2) | 0u},
    {0x0Au, 15u, (12u << 2) | 1u},{0x09u, 15u, (13u << 2) | 2u},
    {0x08u, 15u, (14u << 2) | 3u},{0x01u, 15u, (13u << 2) | 1u},
    {0x0Fu, 16u, (13u << 2) | 0u},{0x0Eu, 16u, (14u << 2) | 1u},
    {0x0Du, 16u, (14u << 2) | 2u},{0x0Cu, 16u, (15u << 2) | 3u},
    {0x0Bu, 16u, (14u << 2) | 0u},{0x0Au, 16u, (15u << 2) | 1u},
    {0x09u, 16u, (15u << 2) | 2u},{0x08u, 16u, (16u << 2) | 3u},
    {0x07u, 16u, (15u << 2) | 0u},{0x06u, 16u, (16u << 2) | 1u},
    {0x05u, 16u, (16u << 2) | 2u},{0x04u, 16u, (16u << 2) | 0u}
};

/* ITU-T H.264 Table 9-5: coeff_token (2 <= nC < 4) */
static const struct cavlc_vlc k_ct_1[62] = {
    {0x03u, 2u, (0u << 2) | 0u},  {0x02u, 2u, (1u << 2) | 1u},
    {0x03u, 3u, (2u << 2) | 2u},  {0x05u, 4u, (3u << 2) | 3u},
    {0x04u, 4u, (4u << 2) | 3u},  {0x07u, 5u, (2u << 2) | 1u},
    {0x06u, 5u, (5u << 2) | 3u},  {0x0Bu, 6u, (1u << 2) | 0u},
    {0x0Au, 6u, (3u << 2) | 1u},  {0x09u, 6u, (3u << 2) | 2u},
    {0x08u, 6u, (6u << 2) | 3u},  {0x07u, 6u, (2u << 2) | 0u},
    {0x06u, 6u, (4u << 2) | 1u},  {0x05u, 6u, (4u << 2) | 2u},
    {0x04u, 6u, (7u << 2) | 3u},  {0x07u, 7u, (3u << 2) | 0u},
    {0x06u, 7u, (5u << 2) | 1u},  {0x05u, 7u, (5u << 2) | 2u},
    {0x04u, 7u, (8u << 2) | 3u},  {0x07u, 8u, (4u << 2) | 0u},
    {0x06u, 8u, (6u << 2) | 1u},  {0x05u, 8u, (6u << 2) | 2u},
    {0x04u, 8u, (5u << 2) | 0u},  {0x07u, 9u, (6u << 2) | 0u},
    {0x06u, 9u, (7u << 2) | 1u},  {0x05u, 9u, (7u << 2) | 2u},
    {0x04u, 9u, (9u << 2) | 3u},  {0x0Fu, 11u, (7u << 2) | 0u},
    {0x0Eu, 11u, (8u << 2) | 1u}, {0x0Du, 11u, (8u << 2) | 2u},
    {0x0Cu, 11u, (10u << 2) | 3u},{0x0Bu, 11u, (8u << 2) | 0u},
    {0x0Au, 11u, (9u << 2) | 1u}, {0x09u, 11u, (9u << 2) | 2u},
    {0x08u, 11u, (11u << 2) | 3u},{0x0Fu, 12u, (9u << 2) | 0u},
    {0x0Eu, 12u, (10u << 2) | 1u},{0x0Du, 12u, (10u << 2) | 2u},
    {0x0Cu, 12u, (12u << 2) | 3u},{0x0Bu, 12u, (10u << 2) | 0u},
    {0x0Au, 12u, (11u << 2) | 1u},{0x09u, 12u, (11u << 2) | 2u},
    {0x08u, 12u, (11u << 2) | 0u},{0x0Fu, 13u, (12u << 2) | 0u},
    {0x0Eu, 13u, (12u << 2) | 1u},{0x0Du, 13u, (12u << 2) | 2u},
    {0x0Cu, 13u, (13u << 2) | 3u},{0x0Bu, 13u, (13u << 2) | 0u},
    {0x0Au, 13u, (13u << 2) | 1u},{0x09u, 13u, (13u << 2) | 2u},
    {0x08u, 13u, (14u << 2) | 3u},{0x07u, 13u, (14u << 2) | 0u},
    {0x06u, 13u, (14u << 2) | 2u},{0x01u, 13u, (15u << 2) | 3u},
    {0x0Bu, 14u, (14u << 2) | 1u},{0x0Au, 14u, (15u << 2) | 2u},
    {0x09u, 14u, (15u << 2) | 0u},{0x08u, 14u, (15u << 2) | 1u},
    {0x07u, 14u, (16u << 2) | 0u},{0x06u, 14u, (16u << 2) | 1u},
    {0x05u, 14u, (16u << 2) | 2u},{0x04u, 14u, (16u << 2) | 3u}
};

/* ITU-T H.264 Table 9-5: coeff_token (4 <= nC < 8) */
static const struct cavlc_vlc k_ct_2[62] = {
    {0x0Fu, 4u, (0u << 2) | 0u},  {0x0Eu, 4u, (1u << 2) | 1u},
    {0x0Du, 4u, (2u << 2) | 2u},  {0x0Cu, 4u, (3u << 2) | 3u},
    {0x0Bu, 4u, (4u << 2) | 3u},  {0x0Au, 4u, (5u << 2) | 3u},
    {0x09u, 4u, (6u << 2) | 3u},  {0x08u, 4u, (7u << 2) | 3u},
    {0x0Fu, 5u, (2u << 2) | 1u},  {0x0Eu, 5u, (3u << 2) | 2u},
    {0x0Du, 5u, (8u << 2) | 3u},  {0x0Cu, 5u, (3u << 2) | 1u},
    {0x0Bu, 5u, (4u << 2) | 2u},  {0x0Au, 5u, (4u << 2) | 1u},
    {0x09u, 5u, (5u << 2) | 2u},  {0x08u, 5u, (5u << 2) | 1u},
    {0x0Fu, 6u, (1u << 2) | 0u},  {0x0Eu, 6u, (6u << 2) | 1u},
    {0x0Du, 6u, (6u << 2) | 2u},  {0x0Cu, 6u, (9u << 2) | 3u},
    {0x0Bu, 6u, (2u << 2) | 0u},  {0x0Au, 6u, (7u << 2) | 1u},
    {0x09u, 6u, (7u << 2) | 2u},  {0x08u, 6u, (3u << 2) | 0u},
    {0x0Fu, 7u, (4u << 2) | 0u},  {0x0Eu, 7u, (8u << 2) | 1u},
    {0x0Du, 7u, (8u << 2) | 2u},  {0x0Cu, 7u, (10u << 2) | 3u},
    {0x0Bu, 7u, (5u << 2) | 0u},  {0x0Au, 7u, (9u << 2) | 2u},
    {0x09u, 7u, (6u << 2) | 0u},  {0x08u, 7u, (7u << 2) | 0u},
    {0x0Fu, 8u, (8u << 2) | 0u},  {0x0Eu, 8u, (9u << 2) | 1u},
    {0x0Du, 8u, (10u << 2) | 2u}, {0x0Cu, 8u, (11u << 2) | 3u},
    {0x0Bu, 8u, (9u << 2) | 0u},  {0x0Au, 8u, (10u << 2) | 1u},
    {0x09u, 8u, (11u << 2) | 2u}, {0x08u, 8u, (12u << 2) | 3u},
    {0x0Fu, 9u, (10u << 2) | 0u}, {0x0Eu, 9u, (11u << 2) | 1u},
    {0x0Du, 9u, (12u << 2) | 2u}, {0x0Cu, 9u, (13u << 2) | 3u},
    {0x0Bu, 9u, (11u << 2) | 0u}, {0x0Au, 9u, (12u << 2) | 1u},
    {0x09u, 9u, (13u << 2) | 2u}, {0x08u, 9u, (12u << 2) | 0u},
    {0x07u, 9u, (13u << 2) | 1u}, {0x0Du, 10u, (13u << 2) | 0u},
    {0x0Cu, 10u, (14u << 2) | 1u},{0x0Bu, 10u, (14u << 2) | 2u},
    {0x0Au, 10u, (14u << 2) | 3u},{0x09u, 10u, (14u << 2) | 0u},
    {0x08u, 10u, (15u << 2) | 1u},{0x07u, 10u, (15u << 2) | 2u},
    {0x06u, 10u, (15u << 2) | 3u},{0x05u, 10u, (15u << 2) | 0u},
    {0x04u, 10u, (16u << 2) | 1u},{0x03u, 10u, (16u << 2) | 2u},
    {0x02u, 10u, (16u << 2) | 3u},{0x01u, 10u, (16u << 2) | 0u}
};

/* ITU-T H.264 Table 9-5: coeff_token (Chroma DC, nC == -1) */
static const struct cavlc_vlc k_ct_cdc[14] = {
    {0x01u, 1u, (1u << 2) | 1u}, {0x01u, 2u, (0u << 2) | 0u},
    {0x01u, 3u, (2u << 2) | 2u}, {0x07u, 6u, (1u << 2) | 0u},
    {0x06u, 6u, (2u << 2) | 1u}, {0x05u, 6u, (3u << 2) | 3u},
    {0x04u, 6u, (2u << 2) | 0u}, {0x03u, 6u, (3u << 2) | 0u},
    {0x02u, 6u, (4u << 2) | 0u}, {0x03u, 7u, (3u << 2) | 1u},
    {0x02u, 7u, (3u << 2) | 2u}, {0x03u, 8u, (4u << 2) | 1u},
    {0x02u, 8u, (4u << 2) | 2u}, {0x00u, 7u, (4u << 2) | 3u}
};

/* ITU-T H.264 Tables 9-7 & 9-8: total_zeros 4x4, packed (bits<<4)|code? No, code can be up to 9 bits! */
struct tz_entry {
  uint8_t code;
  uint8_t bits;
};

static const struct tz_entry k_tz4x4[15][16] = {
    /* tc=1 */
    {{1u,1u},{3u,3u},{2u,3u},{3u,4u},{2u,4u},{3u,5u},{2u,5u},{3u,6u},
     {2u,6u},{3u,7u},{2u,7u},{3u,8u},{2u,8u},{3u,9u},{2u,9u},{1u,9u}},
    /* tc=2 */
    {{7u,3u},{6u,3u},{5u,3u},{4u,3u},{3u,3u},{5u,4u},{4u,4u},{3u,4u},
     {2u,4u},{3u,5u},{2u,5u},{3u,6u},{2u,6u},{1u,6u},{0u,6u},{0u,0u}},
    /* tc=3 */
    {{5u,4u},{7u,3u},{6u,3u},{5u,3u},{4u,4u},{3u,4u},{4u,3u},{3u,3u},
     {2u,4u},{3u,5u},{2u,5u},{1u,6u},{1u,5u},{0u,6u},{0u,0u},{0u,0u}},
    /* tc=4 */
    {{3u,5u},{7u,3u},{5u,4u},{4u,4u},{6u,3u},{5u,3u},{4u,3u},{3u,4u},
     {3u,3u},{2u,4u},{2u,5u},{1u,5u},{0u,5u},{0u,0u},{0u,0u},{0u,0u}},
    /* tc=5 */
    {{5u,4u},{4u,4u},{3u,4u},{7u,3u},{6u,3u},{5u,3u},{4u,3u},{3u,3u},
     {2u,4u},{1u,5u},{1u,4u},{0u,5u},{0u,0u},{0u,0u},{0u,0u},{0u,0u}},
    /* tc=6 */
    {{1u,6u},{1u,5u},{7u,3u},{6u,3u},{5u,3u},{4u,3u},{3u,3u},{2u,3u},
     {1u,4u},{1u,3u},{0u,6u},{0u,0u},{0u,0u},{0u,0u},{0u,0u},{0u,0u}},
    /* tc=7 */
    {{1u,6u},{1u,5u},{5u,3u},{4u,3u},{3u,3u},{3u,2u},{2u,3u},{1u,4u},
     {1u,3u},{0u,6u},{0u,0u},{0u,0u},{0u,0u},{0u,0u},{0u,0u},{0u,0u}},
    /* tc=8 */
    {{1u,6u},{1u,4u},{1u,5u},{3u,3u},{3u,2u},{2u,2u},{2u,3u},{1u,3u},
     {0u,6u},{0u,0u},{0u,0u},{0u,0u},{0u,0u},{0u,0u},{0u,0u},{0u,0u}},
    /* tc=9 */
    {{1u,6u},{0u,6u},{1u,4u},{3u,2u},{2u,2u},{1u,3u},{1u,2u},{1u,5u},
     {0u,0u},{0u,0u},{0u,0u},{0u,0u},{0u,0u},{0u,0u},{0u,0u},{0u,0u}},
    /* tc=10 */
    {{1u,5u},{0u,5u},{1u,3u},{3u,2u},{2u,2u},{1u,2u},{1u,4u},{0u,0u},
     {0u,0u},{0u,0u},{0u,0u},{0u,0u},{0u,0u},{0u,0u},{0u,0u},{0u,0u}},
    /* tc=11 */
    {{0u,4u},{1u,4u},{1u,3u},{2u,3u},{1u,1u},{3u,3u},{0u,0u},{0u,0u},
     {0u,0u},{0u,0u},{0u,0u},{0u,0u},{0u,0u},{0u,0u},{0u,0u},{0u,0u}},
    /* tc=12 */
    {{0u,4u},{1u,4u},{1u,2u},{1u,1u},{1u,3u},{0u,0u},{0u,0u},{0u,0u},
     {0u,0u},{0u,0u},{0u,0u},{0u,0u},{0u,0u},{0u,0u},{0u,0u},{0u,0u}},
    /* tc=13 */
    {{0u,3u},{1u,3u},{1u,1u},{1u,2u},{0u,0u},{0u,0u},{0u,0u},{0u,0u},
     {0u,0u},{0u,0u},{0u,0u},{0u,0u},{0u,0u},{0u,0u},{0u,0u},{0u,0u}},
    /* tc=14 */
    {{0u,2u},{1u,2u},{1u,1u},{0u,0u},{0u,0u},{0u,0u},{0u,0u},{0u,0u},
     {0u,0u},{0u,0u},{0u,0u},{0u,0u},{0u,0u},{0u,0u},{0u,0u},{0u,0u}},
    /* tc=15 */
    {{0u,1u},{1u,1u},{0u,0u},{0u,0u},{0u,0u},{0u,0u},{0u,0u},{0u,0u},
     {0u,0u},{0u,0u},{0u,0u},{0u,0u},{0u,0u},{0u,0u},{0u,0u},{0u,0u}}
};

/* ITU-T H.264 Table 9-9: total_zeros Chroma DC 2x2 */
static const struct tz_entry k_tz_cdc[3][4] = {
    {{1u,1u},{1u,2u},{1u,3u},{0u,3u}},
    {{1u,1u},{1u,2u},{0u,2u},{0u,0u}},
    {{1u,1u},{0u,1u},{0u,0u},{0u,0u}}
};

/* ITU-T H.264 Table 9-10: run_before for zerosLeft = 1..6 */
static const struct tz_entry k_rb[6][7] = {
    {{1u,1u},{0u,1u},{0u,0u},{0u,0u},{0u,0u},{0u,0u},{0u,0u}},
    {{1u,1u},{1u,2u},{0u,2u},{0u,0u},{0u,0u},{0u,0u},{0u,0u}},
    {{3u,2u},{2u,2u},{1u,2u},{0u,2u},{0u,0u},{0u,0u},{0u,0u}},
    {{3u,2u},{2u,2u},{1u,2u},{1u,3u},{0u,3u},{0u,0u},{0u,0u}},
    {{3u,2u},{2u,2u},{3u,3u},{2u,3u},{1u,3u},{0u,3u},{0u,0u}},
    {{3u,2u},{0u,3u},{1u,3u},{3u,3u},{2u,3u},{5u,3u},{4u,3u}}
};

/* Zig-zag scan order for 4x4 block (row*4 + col) */
static const uint8_t k_zigzag4x4[16] = {
    0u, 1u, 4u, 8u, 5u, 2u, 3u, 6u, 9u, 12u, 13u, 10u, 7u, 11u, 14u, 15u
};

/* ITU-T H.264 Table 8-15: Chroma QP mapping (qPi 0..51 -> qPc 0..39) */
static const uint8_t k_qpc_table[52] = {
    0u,  1u,  2u,  3u,  4u,  5u,  6u,  7u,  8u,  9u,  10u, 11u, 12u,
    13u, 14u, 15u, 16u, 17u, 18u, 19u, 20u, 21u, 22u, 23u, 24u, 25u,
    26u, 27u, 28u, 29u, 29u, 30u, 31u, 32u, 32u, 33u, 34u, 34u, 35u,
    35u, 36u, 36u, 37u, 37u, 37u, 38u, 38u, 38u, 39u, 39u, 39u, 39u
};

/* ITU-T H.264 Table 8-14 dequant v-matrix for qp % 6 (pos_type 0,1,2) */
static const int16_t k_dequant_v[6][3] = {
    {10, 16, 13}, {11, 18, 14}, {13, 20, 16},
    {14, 23, 18}, {16, 25, 20}, {18, 29, 23}
};

static int match_vlc_table(struct h264_bs *bs, const struct cavlc_vlc *tbl,
                           size_t cnt, uint8_t *out_val) {
  uint32_t peek = h264_bs_peek_bits(bs, 16);
  size_t i;
  for (i = 0u; i < cnt; ++i) {
    uint8_t b = tbl[i].bits;
    if ((peek >> (16u - b)) == (uint32_t)tbl[i].code) {
      h264_bs_skip_bits(bs, (int)b);
      *out_val = tbl[i].val;
      return !bs->error;
    }
  }
  bs->error = 1;
  return 0;
}

static int decode_coeff_token(struct h264_bs *bs, int nC, int *tc, int *t1) {
  uint8_t val = 0u;
  if (nC == -1) {
    if (!match_vlc_table(bs, k_ct_cdc, 14u, &val)) return 0;
  } else if (nC >= 8) {
    uint32_t c = h264_bs_read_bits(bs, 6);
    if (bs->error) return 0;
    if (c == 3u) {
      *tc = 0;
      *t1 = 0;
      return 1;
    }
    *tc = (int)((c >> 2) + 1u);
    *t1 = (int)(c & 3u);
    return 1;
  } else {
    const struct cavlc_vlc *tbl = (nC < 2) ? k_ct_0 : (nC < 4) ? k_ct_1 : k_ct_2;
    if (!match_vlc_table(bs, tbl, 62u, &val)) return 0;
  }
  *tc = (int)(val >> 2);
  *t1 = (int)(val & 3u);
  return 1;
}

static int decode_tz(struct h264_bs *bs, const struct tz_entry *row, int cnt,
                     int *out_tz) {
  uint32_t peek = h264_bs_peek_bits(bs, 9);
  int i;
  for (i = 0; i < cnt; ++i) {
    uint8_t b = row[i].bits;
    if (b == 0u) continue;
    if ((peek >> (9u - b)) == (uint32_t)row[i].code) {
      h264_bs_skip_bits(bs, (int)b);
      *out_tz = i;
      return !bs->error;
    }
  }
  bs->error = 1;
  return 0;
}

static int decode_run_before(struct h264_bs *bs, int zeros_left, int *out_run) {
  if (zeros_left <= 0) {
    *out_run = 0;
    return 1;
  }
  if (zeros_left <= 6) {
    return decode_tz(bs, k_rb[zeros_left - 1], zeros_left + 1, out_run);
  }
  {
    uint32_t p3 = h264_bs_peek_bits(bs, 3);
    if (p3 != 0u) {
      h264_bs_skip_bits(bs, 3);
      *out_run = (int)(7u - p3);
      return !bs->error;
    }
    h264_bs_skip_bits(bs, 3);
    {
      int lz = 0;
      while (lz < 12 && !bs->error) {
        if (h264_bs_read_u1(bs) != 0u) break;
        lz++;
      }
      if (bs->error || lz > 7) {
        bs->error = 1;
        return 0;
      }
      *out_run = 7 + lz;
      return 1;
    }
  }
}

int h264_cavlc_decode_block(struct h264_bs *bs, int nC, int max_coeff,
                            int16_t *out_level, uint8_t *out_nz) {
  int tc = 0, t1 = 0, i;
  int32_t levels[16];
  int runs[16];
  int total_zeros = 0, zeros_left, pos;
  int start_idx = (max_coeff == 15) ? 1 : 0;

  for (i = 0; i < (max_coeff == 4 ? 4 : 16); ++i) out_level[i] = 0;
  if (out_nz) *out_nz = 0u;
  if (!decode_coeff_token(bs, nC, &tc, &t1)) return CAPY_VIDEO_ERR_CORRUPT_DATA;
  if (tc > max_coeff || t1 > tc || t1 > 3) return CAPY_VIDEO_ERR_CORRUPT_DATA;
  if (out_nz) *out_nz = (uint8_t)tc;
  if (tc == 0) return CAPY_VIDEO_OK;

  for (i = 0; i < t1; ++i) {
    levels[i] = h264_bs_read_u1(bs) ? -1 : 1;
  }
  if (bs->error) return CAPY_VIDEO_ERR_TRUNCATED_DATA;

  {
    int suffix_len = (tc > 10 && t1 < 3) ? 1 : 0;
    for (i = t1; i < tc; ++i) {
      int prefix = 0;
      int suf_size;
      uint32_t suf = 0u, lcode;
      int32_t lvl, absl;
      while (prefix < 30 && !bs->error) {
        if (h264_bs_read_u1(bs) != 0u) break;
        prefix++;
      }
      if (bs->error || prefix >= 28) return CAPY_VIDEO_ERR_CORRUPT_DATA;
      suf_size = suffix_len;
      if (prefix == 14 && suffix_len == 0) suf_size = 4;
      else if (prefix >= 15) suf_size = prefix - 3;
      if (suf_size > 0) suf = h264_bs_read_bits(bs, suf_size);
      if (bs->error) return CAPY_VIDEO_ERR_TRUNCATED_DATA;
      lcode = ((uint32_t)(prefix < 15 ? prefix : 15) << suffix_len) + suf;
      if (prefix >= 15 && suffix_len == 0) lcode += 15u;
      if (prefix >= 16) lcode += ((uint32_t)1u << (prefix - 3)) - 4096u;
      if (i == t1 && t1 < 3) lcode += 2u;
      if ((lcode & 1u) == 0u) lvl = (int32_t)((lcode + 2u) >> 1);
      else lvl = -(int32_t)((lcode + 1u) >> 1);
      levels[i] = lvl;
      if (suffix_len == 0) suffix_len = 1;
      absl = (lvl < 0) ? -lvl : lvl;
      if (absl > (3 << (suffix_len - 1)) && suffix_len < 6) suffix_len++;
    }
  }

  if (tc < max_coeff) {
    if (max_coeff == 4) {
      if (!decode_tz(bs, k_tz_cdc[tc - 1], 4 - tc + 1, &total_zeros)) {
        return CAPY_VIDEO_ERR_CORRUPT_DATA;
      }
    } else {
      if (!decode_tz(bs, k_tz4x4[tc - 1], 16 - tc + 1, &total_zeros)) {
        return CAPY_VIDEO_ERR_CORRUPT_DATA;
      }
    }
    if (total_zeros > max_coeff - tc) return CAPY_VIDEO_ERR_CORRUPT_DATA;
  }

  zeros_left = total_zeros;
  for (i = 0; i < tc - 1; ++i) {
    int rb = 0;
    if (zeros_left > 0) {
      if (!decode_run_before(bs, zeros_left, &rb)) {
        return CAPY_VIDEO_ERR_CORRUPT_DATA;
      }
      if (rb > zeros_left) return CAPY_VIDEO_ERR_CORRUPT_DATA;
      zeros_left -= rb;
    }
    runs[i] = rb;
  }
  runs[tc - 1] = zeros_left;

  pos = tc + total_zeros - 1;
  for (i = 0; i < tc; ++i) {
    int scan_idx = start_idx + pos;
    int32_t v = h264_clip_i32(levels[i], -32768, 32767);
    if (scan_idx < 0 || scan_idx >= (max_coeff == 4 ? 4 : 16)) {
      return CAPY_VIDEO_ERR_CORRUPT_DATA;
    }
    if (max_coeff == 4) out_level[scan_idx] = (int16_t)v;
    else out_level[k_zigzag4x4[scan_idx]] = (int16_t)v;
    pos -= runs[i] + 1;
  }
  return CAPY_VIDEO_OK;
}

uint8_t h264_chroma_qp(int32_t qp_y, int8_t offset) {
  int32_t qpi = h264_clip_i32(qp_y + (int32_t)offset, 0, 51);
  return k_qpc_table[qpi];
}

void h264_inv_hadamard_luma_dc(int16_t coeff[16], int32_t qp) {
  int32_t tmp[16], f[16];
  int i, qdiv = qp / 6, qrem = qp % 6;
  int32_t v0 = (int32_t)k_dequant_v[qrem][0];

  for (i = 0; i < 4; ++i) {
    int32_t c0 = coeff[i * 4 + 0], c1 = coeff[i * 4 + 1];
    int32_t c2 = coeff[i * 4 + 2], c3 = coeff[i * 4 + 3];
    int32_t s0 = c0 + c2, s1 = c0 - c2;
    int32_t s2 = c1 - c3, s3 = c1 + c3;
    tmp[i * 4 + 0] = s0 + s3;
    tmp[i * 4 + 1] = s1 + s2;
    tmp[i * 4 + 2] = s1 - s2;
    tmp[i * 4 + 3] = s0 - s3;
  }
  for (i = 0; i < 4; ++i) {
    int32_t c0 = tmp[0 + i], c1 = tmp[4 + i];
    int32_t c2 = tmp[8 + i], c3 = tmp[12 + i];
    int32_t s0 = c0 + c2, s1 = c0 - c2;
    int32_t s2 = c1 - c3, s3 = c1 + c3;
    f[0 + i] = s0 + s3;
    f[4 + i] = s1 + s2;
    f[8 + i] = s1 - s2;
    f[12 + i] = s0 - s3;
  }
  for (i = 0; i < 16; ++i) {
    int32_t val;
    if (qp >= 36) {
      val = (int32_t)((uint32_t)(f[i] * v0) << (qdiv - 2));
    } else {
      val = h264_asr(f[i] * 16 * v0 + (1 << (5 - qdiv)), 6 - qdiv);
    }
    coeff[i] = (int16_t)h264_clip_i32(val, -32768, 32767);
  }
}

void h264_inv_hadamard_chroma_dc(int16_t coeff[4], int32_t qpc) {
  int32_t c0 = coeff[0], c1 = coeff[1], c2 = coeff[2], c3 = coeff[3];
  int32_t f[4];
  int i, qdiv = qpc / 6, qrem = qpc % 6;
  int32_t v0 = (int32_t)k_dequant_v[qrem][0];

  f[0] = c0 + c1 + c2 + c3;
  f[1] = c0 - c1 + c2 - c3;
  f[2] = c0 + c1 - c2 - c3;
  f[3] = c0 - c1 - c2 + c3;
  for (i = 0; i < 4; ++i) {
    int32_t val = (qpc >= 6) ? (int32_t)((uint32_t)(f[i] * v0) << (qdiv - 1))
                             : h264_asr(f[i] * v0, 1);
    coeff[i] = (int16_t)h264_clip_i32(val, -32768, 32767);
  }
}

void h264_idct4x4_add(uint8_t *dst, uint32_t stride, const int16_t coeff[16],
                      int32_t qp, int has_dc_override, int16_t dc_val) {
  int32_t d[16], h[16];
  int r, c, qdiv = qp / 6, qrem = qp % 6;

  for (r = 0; r < 4; ++r) {
    for (c = 0; c < 4; ++c) {
      int idx = r * 4 + c;
      if (idx == 0 && has_dc_override) {
        d[0] = (int32_t)dc_val;
      } else {
        int pt = ((r & 1) == 0 && (c & 1) == 0) ? 0
                 : ((r & 1) == 1 && (c & 1) == 1) ? 1
                                                  : 2;
        d[idx] = (int32_t)((uint32_t)((int32_t)coeff[idx] * (int32_t)k_dequant_v[qrem][pt]) << qdiv);
      }
    }
  }
  for (r = 0; r < 4; ++r) {
    int32_t d0 = d[r * 4 + 0], d1 = d[r * 4 + 1];
    int32_t d2 = d[r * 4 + 2], d3 = d[r * 4 + 3];
    int32_t e0 = d0 + d2, e1 = d0 - d2;
    int32_t e2 = h264_asr(d1, 1) - d3;
    int32_t e3 = d1 + h264_asr(d3, 1);
    h[r * 4 + 0] = e0 + e3;
    h[r * 4 + 1] = e1 + e2;
    h[r * 4 + 2] = e1 - e2;
    h[r * 4 + 3] = e0 - e3;
  }
  for (c = 0; c < 4; ++c) {
    int32_t f0 = h[0 + c], f1 = h[4 + c], f2 = h[8 + c], f3 = h[12 + c];
    int32_t g0 = f0 + f2, g1 = f0 - f2;
    int32_t g2 = h264_asr(f1, 1) - f3;
    int32_t g3 = f1 + h264_asr(f3, 1);
    int32_t r0 = h264_asr(g0 + g3 + 32, 6);
    int32_t r1 = h264_asr(g1 + g2 + 32, 6);
    int32_t r2 = h264_asr(g1 - g2 + 32, 6);
    int32_t r3 = h264_asr(g0 - g3 + 32, 6);
    dst[0u * stride + (uint32_t)c] = h264_clip_u8((int32_t)dst[0u * stride + (uint32_t)c] + r0);
    dst[1u * stride + (uint32_t)c] = h264_clip_u8((int32_t)dst[1u * stride + (uint32_t)c] + r1);
    dst[2u * stride + (uint32_t)c] = h264_clip_u8((int32_t)dst[2u * stride + (uint32_t)c] + r2);
    dst[3u * stride + (uint32_t)c] = h264_clip_u8((int32_t)dst[3u * stride + (uint32_t)c] + r3);
  }
}
