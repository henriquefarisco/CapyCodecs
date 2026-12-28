/* Standard RFC 6386 VP8 probability, tree, filter, and quantizer tables. */
#ifndef CAPY_CODECS_VP8_TABLES_H
#define CAPY_CODECS_VP8_TABLES_H

#include <stdint.h>

static const uint16_t k_vp8p_dc_qlookup[128] = {
    4,5,6,7,8,9,10,10,11,12,13,14,15,16,17,17,18,19,20,20,21,21,22,22,23,23,24,
    25,25,26,27,28,29,30,31,32,33,34,35,36,37,37,38,39,40,41,42,43,44,45,46,46,
    47,48,49,50,51,52,53,54,55,56,57,58,59,60,61,62,63,64,65,66,67,68,69,70,71,
    72,73,74,75,76,76,77,78,79,80,81,82,83,84,85,86,87,88,89,91,93,95,96,98,100,
    101,102,104,106,108,110,112,114,116,118,122,124,126,128,130,132,134,136,138,
    140,143,145,148,151,154,157};

static const uint16_t k_vp8p_ac_qlookup[128] = {
    4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,
    31,32,33,34,35,36,37,38,39,40,41,42,43,44,45,46,47,48,49,50,51,52,53,54,55,
    56,57,58,60,62,64,66,68,70,72,74,76,78,80,82,84,86,88,90,92,94,96,98,100,
    102,104,106,108,110,112,114,116,119,122,125,128,131,134,137,140,143,146,149,
    152,155,158,161,164,167,170,173,177,181,185,189,193,197,201,205,209,213,217,
    221,225,229,234,239,245,249,254,259,264,269,274,279,284};

static const uint8_t k_vp8p_zigzag[16] = {
    0, 1, 4, 8, 5, 2, 3, 6, 9, 12, 13, 10, 7, 11, 14, 15};

static const uint8_t k_vp8p_cat1[2] = {159, 0};
static const uint8_t k_vp8p_cat2[3] = {165, 145, 0};
static const uint8_t k_vp8p_cat3[4] = {173, 148, 140, 0};
static const uint8_t k_vp8p_cat4[5] = {176, 155, 140, 135, 0};
static const uint8_t k_vp8p_cat5[6] = {180, 157, 141, 134, 130, 0};
static const uint8_t k_vp8p_cat6[12] = {
    254, 254, 243, 230, 196, 177, 153, 140, 133, 130, 129, 0};
static const uint8_t *const k_vp8p_cats[6] = {
    k_vp8p_cat1, k_vp8p_cat2, k_vp8p_cat3, k_vp8p_cat4, k_vp8p_cat5, k_vp8p_cat6};
static const uint8_t k_vp8p_cat_base[6] = {5, 7, 11, 19, 35, 67};

/* RFC 6386 §11.2 / §16.1 prediction mode probabilities. */
static const uint8_t k_vp8p_kf_ymode_prob[4] = {145, 156, 163, 128};
static const uint8_t k_vp8p_kf_uv_mode_prob[3] = {142, 114, 183};
static const uint8_t k_vp8p_def_ymode_prob[4] = {112, 86, 140, 37};
static const uint8_t k_vp8p_def_uv_mode_prob[3] = {162, 101, 204};
static const uint8_t k_vp8p_inter_bmode_prob[9] = {
    120, 90, 79, 133, 87, 85, 80, 111, 151};

/* RFC 6386 §16.1 / §16.2 / §16.4 / §17.1 trees. */
static const int8_t k_vp8p_bmode_tree[18] = {
    0, 2, -1, 4, -2, 6, 8, 12, -3, 10, -4, -5, -6, 14, -7, 16, -8, -9};
static const int8_t k_vp8p_mv_ref_tree[8] = {
    -7, 2, -5, 4, -6, 6, -8, -9}; /* ZEROMV(7), NEARESTMV(5), NEARMV(6), NEWMV(8), SPLITMV(9) */
static const int8_t k_vp8p_split_mv_tree[6] = {
    -3, 2, -2, 4, 0, -1}; /* 4x4(3), 8x8(2), 16x8(0), 8x16(1) */
static const int8_t k_vp8p_sub_mv_ref_tree[6] = {
    -0, 2, -1, 4, -2, -3}; /* LEFT4X4(0), ABOVE4X4(1), ZERO4X4(2), NEW4X4(3) */
static const int8_t k_vp8p_small_mv_tree[14] = {
    2, 8, 4, 6, 0, -1, -2, -3, 10, 12, -4, -5, -6, -7};

/* RFC 6386 §16.2 mode context probability table. */
static const uint8_t k_vp8p_mode_contexts[6][4] = {
    {  7,   1,   1, 143},
    { 14,  18,  14, 107},
    {135,  64,  57,  68},
    { 60,  56, 128,  65},
    {159, 134, 128,  34},
    {234, 188, 128,  28}};

/* RFC 6386 §16.4 sub-macroblock split probs and MV ref probs. */
static const uint8_t k_vp8p_split_mv_probs[3] = {110, 111, 150};
static const uint8_t k_vp8p_sub_mv_ref_prob[5][3] = {
    {147, 136,  18}, /* NORMAL */
    {106, 145,   1}, /* LEFT_ZERO */
    {179, 121,   1}, /* ABOVE_ZERO */
    {223,   1,  34}, /* LEFT_ABOVE_SAME */
    {208,   1,   1}};/* LEFT_ABOVE_ZERO */

/* Partition layouts (0=16x8, 1=8x16, 2=8x8, 3=4x4). */
static const uint8_t k_vp8p_mbsplit_count[4] = {2, 2, 4, 16};
static const uint8_t k_vp8p_mbsplits[4][16] = {
    {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 1, 1, 1, 1},
    {0, 0, 1, 1, 0, 0, 1, 1, 0, 0, 1, 1, 0, 0, 1, 1},
    {0, 0, 1, 1, 0, 0, 1, 1, 2, 2, 3, 3, 2, 2, 3, 3},
    {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15}};
/* Representative top-left 4x4 block index for each partition. */
static const uint8_t k_vp8p_mbsplit_first[4][16] = {
    {0, 8},
    {0, 2},
    {0, 2, 8, 10},
    {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15}};

/* RFC 6386 §17.2 MV default contexts and update probabilities. */
static const uint8_t k_vp8p_mv_update_probs[2][19] = {
    {237,246,253,253,254,254,254,254,254,254,254,254,254,254,250,250,252,254,254},
    {231,243,245,253,254,254,254,254,254,254,254,254,254,254,251,251,254,254,254}};

static const uint8_t k_vp8p_def_mv_probs[2][19] = {
    {162, 128, 225, 146, 172, 147, 214, 39, 156,
     128, 129, 132, 75, 145, 178, 206, 239, 254, 254},
    {164, 128, 204, 170, 119, 235, 140, 230, 228,
     128, 130, 130, 74, 148, 180, 203, 236, 254, 254}};

/* RFC 6386 §18.2 6-tap bicubic sub-pixel filters (sum == 128). */
static const int16_t k_vp8p_subpel_filters[8][6] = {
    { 0,   0, 128,   0,   0,  0},
    { 0,  -6, 123,  12,  -1,  0},
    { 2, -11, 108,  36,  -8,  1},
    { 0,  -9,  93,  50,  -6,  0},
    { 3, -16,  77,  77, -16,  3},
    { 0,  -6,  50,  93,  -9,  0},
    { 1,  -8,  36, 108, -11,  2},
    { 0,  -1,  12, 123,  -6,  0}};

#endif /* CAPY_CODECS_VP8_TABLES_H */
