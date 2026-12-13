/*
 * Copyright 2026 The Chromium Authors
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 *
 * Full-input progressive JPEG reader for Shotium. The input order within
 * each scan is unchanged. Instead of storing coefficients for the whole
 * picture between scans, keep an entropy cursor per scan and apply all the
 * scans to a group of MCUs before giving it to the one-pass controller.
 *
 * Never change the caller's libjpeg object. On any unsupported feature,
 * warning or error the caller discards the output and uses the normal path.
 */
#define JPEG_INTERNALS
#include "jinclude.h"
#include "jpeglib.h"
#include "jrows.h"
#include <limits.h>
#include <setjmp.h>

#define ROW_BATCH 32
#define MAX_ROW_SCANS 16

typedef struct {
  struct jpeg_decompress_struct state;
  struct jpeg_source_mgr src;
  jpeg_component_info components[3];
  int component;
  const JOCTET *end;
} scan_cursor;

typedef struct {
  struct jpeg_entropy_decoder pub;
  unsigned long long *masks;
  scan_cursor *scans[MAX_ROW_SCANS];
  int count;
  JDIMENSION column, first, next, capacity;
  JBLOCKROW blocks;
} row_entropy;

typedef struct {
  struct jpeg_error_mgr pub;
  jmp_buf env;
} row_error;

static void abort_rows(j_common_ptr info)
{
  longjmp(((row_error *)info->err)->env, 1);
}

static void check_message(j_common_ptr info, int level)
{
  if (level < 0) abort_rows(info);
}

static void scan_start(j_decompress_ptr d)
{
  d->input_iMCU_row = 0;
}

/* Admit only complete, unbroken scans. Leave table and scan headers to
 * libjpeg. Stuffed FF bytes are data, not markers. */
static const JOCTET *next_marker(const struct jpeg_source_mgr *src)
{
  const JOCTET *p = src->next_input_byte;
  const JOCTET *end = p + src->bytes_in_buffer;
  while (p < end) {
    p = (const JOCTET *)memchr(p, 0xff, (size_t)(end - p));
    if (p == NULL || end - p < 2) return NULL;
    if (p[1] != 0)
      return p[1] == JPEG_EOI || p[1] == 0xda || p[1] == 0xc4 ? p : NULL;
    p += 2;
  }
  return NULL;
}

/* Initialise each scan with libjpeg's progression checks, component setup
 * and Huffman tables. Separate derived tables survive DHT redefinitions. */
static boolean collect_scans(j_decompress_ptr out, row_entropy *rows)
{
  struct jpeg_decompress_struct cur = *out;
  struct jpeg_d_coef_controller ctl = { 0 };
  jpeg_component_info components[3];
  int i, k;
  memcpy(components, out->comp_info, out->num_components * sizeof(*components));
  cur.comp_info = components;
  ctl.start_input_pass = scan_start;
  cur.coef = &ctl;
  cur.inputctl->has_multiple_scans = TRUE;
  for (;;) {
    scan_cursor *scan;
    const JOCTET *marker;
    int (*bits)[DCTSIZE2];
    if (rows->count == MAX_ROW_SCANS || cur.restart_interval ||
        (cur.comps_in_scan != 1 && cur.comps_in_scan != cur.num_components))
      return FALSE;
    marker = next_marker(cur.src);
    if (marker == NULL) return FALSE;
    scan = (scan_cursor *)(*out->mem->alloc_small)(
        (j_common_ptr)out, JPOOL_IMAGE, sizeof(*scan));
    rows->scans[rows->count++] = scan;
    scan->state = cur;
    scan->src = *cur.src;
    scan->end = marker;
    scan->src.bytes_in_buffer = (size_t)(marker - cur.src->next_input_byte) + 2;
    scan->state.src = &scan->src;
    scan->state.coef = NULL;
    scan->state.comp_info = scan->components;
    memcpy(scan->components, components,
           out->num_components * sizeof(*components));
    for (i = 0; i < cur.comps_in_scan; ++i) {
      const int ci = cur.cur_comp_info[i]->component_index;
      if (ci < 0 || ci >= out->num_components ||
          (cur.comps_in_scan != 1 && ci != i))
        return FALSE;
      scan->state.cur_comp_info[i] = &scan->components[ci];
    }
    scan->component = cur.cur_comp_info[0]->component_index;

    cur.src->bytes_in_buffer -= (size_t)(marker - cur.src->next_input_byte);
    cur.src->next_input_byte = marker;
    (*cur.inputctl->finish_input_pass)(&cur);
    if (marker[1] == JPEG_EOI) {
      if ((*cur.inputctl->consume_input)(&cur) != JPEG_REACHED_EOI)
        return FALSE;
      break;
    }
    if (marker[1] == 0xc4) {
      const JOCTET *p = marker;
      const JOCTET *end = marker + cur.src->bytes_in_buffer;
      do {
        size_t length;
        if (end - p < 4) return FALSE;
        length = p[2] * 256u + p[3];
        if (length < 2 || length + 4 > (size_t)(end - p)) return FALSE;
        p += 2 + length;
        if (p[0] != 0xff) return FALSE;
      } while (p[1] == 0xc4);
      if (p[1] != 0xda) return FALSE;
      /* The long-code path in a derived table references the original
       * huffval array. Preserve that array when redefining a table. */
      for (i = 0; i < NUM_HUFF_TBLS; ++i) {
        JHUFF_TBL *t = cur.ac_huff_tbl_ptrs[i];
        if (t) {
          cur.ac_huff_tbl_ptrs[i] = jpeg_alloc_huff_table((j_common_ptr)&cur);
          *cur.ac_huff_tbl_ptrs[i] = *t;
        }
        t = cur.dc_huff_tbl_ptrs[i];
        if (t) {
          cur.dc_huff_tbl_ptrs[i] = jpeg_alloc_huff_table((j_common_ptr)&cur);
          *cur.dc_huff_tbl_ptrs[i] = *t;
        }
      }
    }
    bits = cur.coef_bits;
    jinit_phuff_decoder(&cur);
    cur.coef_bits = bits;
    if ((*cur.inputctl->consume_input)(&cur) != JPEG_REACHED_SOS)
      return FALSE;
  }
  /* No unfinished bands and therefore no need for progressive smoothing. */
  for (i = 0; i < cur.num_components; ++i)
    for (k = 0; k < DCTSIZE2; ++k)
      if (cur.coef_bits[i][k] != 0) return FALSE;
  return TRUE;
}

static boolean decode_group(j_decompress_ptr out, row_entropy *rows,
                            JDIMENSION count)
{
  const int n = out->blocks_in_MCU;
  int s;
  memset(rows->blocks, 0, (size_t)count * n * sizeof(JBLOCK));
  memset(rows->masks, 0, (size_t)count * n * sizeof(*rows->masks));
  for (s = 0; s < rows->count; ++s) {
    scan_cursor *scan = rows->scans[s];
    j_decompress_ptr d = &scan->state;
    JDIMENSION col;
    if (d->comps_in_scan > 1) {
      JBLOCKROW mcu[D_MAX_BLOCKS_IN_MCU];
      int b;
      if (d->blocks_in_MCU != n) return FALSE;
      for (col = 0; col < count; ++col) {
        for (b = 0; b < n; ++b)
          mcu[b] = rows->blocks + col * n + b;
        if (!(*d->entropy->decode_mcu)(d, mcu)) return FALSE;
      }
    } else {
      /* Noninterleaved scans omit right/bottom padding and visit all the
       * top blocks before the second row of a 4:2:0 MCU. */
      const jpeg_component_info *comp = out->comp_info + scan->component;
      const int h = comp->h_samp_factor, v = comp->v_samp_factor;
      int y, x, base = 0, i;
      for (i = 0; i < scan->component; ++i)
        base += out->comp_info[i].h_samp_factor * out->comp_info[i].v_samp_factor;
      if (base + h * v > n) return FALSE;
      for (y = 0; y < v; ++y) {
        if (out->input_iMCU_row * v + y >= comp->height_in_blocks) break;
        for (col = 0; col < count; ++col) {
          JBLOCKROW b = rows->blocks + col * n + base + y * h;
          for (x = 0; x < h; ++x, ++b) {
            if ((rows->column + col) * h + x >= comp->width_in_blocks) break;
            if (!(*d->entropy->decode_mcu)(d, &b)) return FALSE;
          }
        }
      }
    }
  }
  return TRUE;
}

static boolean read_mcu(j_decompress_ptr out, JBLOCKROW *mcu)
{
  row_entropy *rows = (row_entropy *)out->entropy;
  const int n = out->blocks_in_MCU;
  if (rows->column == rows->next) {
    JDIMENSION count = out->MCUs_per_row - rows->column;
    if (count > rows->capacity) count = rows->capacity;
    if (!decode_group(out, rows, count)) return FALSE;
    rows->first = rows->column;
    rows->next += count;
  }
  /* The one-pass controller provides a contiguous array of blocks. */
  memcpy(mcu[0], rows->blocks + (rows->column - rows->first) * n,
         (size_t)n * sizeof(JBLOCK));
  if (++rows->column == out->MCUs_per_row) rows->column = rows->next = 0;
  return TRUE;
}

static boolean read_complete(j_decompress_ptr d, const JOCTET *data, size_t size,
                             const struct jpeg_decompress_struct *params,
                             JSAMPLE *pixels, size_t stride, row_error *error,
                             ShotJpegConsumeRows consume, void *context)
{
  row_entropy rows = { 0 };
  unsigned int pending = 0;
  int i;
  d->err = jpeg_std_error(&error->pub);
  d->err->error_exit = abort_rows;
  d->err->emit_message = check_message;
  if (setjmp(error->env)) return FALSE;
  jpeg_create_decompress(d);
  if (!size || size > ULONG_MAX) return FALSE;
  jpeg_mem_src(d, data, (unsigned long)size);
  if (jpeg_read_header(d, TRUE) != JPEG_HEADER_OK ||
      !d->progressive_mode || d->arith_code || d->restart_interval ||
      d->data_precision != 8 || d->Ss != 0 || d->Se != 0 || d->Ah != 0 ||
      d->num_components != d->comps_in_scan ||
      !(d->num_components == 3 || d->num_components == 1) ||
      d->image_width != params->image_width ||
      d->image_height != params->image_height ||
      d->jpeg_color_space != params->jpeg_color_space)
    return FALSE;
  for (i = 0; i < d->num_components; ++i) {
    const jpeg_component_info *c = &d->comp_info[i];
    const int max_sampling = i == 0 && d->num_components > 1 ? 2 : 1;
    if (d->cur_comp_info[i] != c ||
        c->h_samp_factor < 1 || c->h_samp_factor > max_sampling ||
        c->v_samp_factor < 1 || c->v_samp_factor > max_sampling)
      return FALSE;
  }
  d->out_color_space = params->out_color_space;
  d->scale_num = params->scale_num;
  d->scale_denom = params->scale_denom;
  d->dct_method = params->dct_method;
  d->do_fancy_upsampling = params->do_fancy_upsampling;
  /* The entropy adapter supplies fully refined blocks to the same one-pass
   * IDCT, upsampler and colour converter as a sequential image. */
  d->inputctl->has_multiple_scans = FALSE;
  if (!jpeg_start_decompress(d) || d->output_components != 4 ||
      d->output_width != params->output_width ||
      d->output_height != params->output_height ||
      d->output_width * 4u > stride || !d->MCUs_per_row ||
      d->blocks_in_MCU <= 0 || d->blocks_in_MCU > D_MAX_BLOCKS_IN_MCU)
    return FALSE;
  if (!collect_scans(d, &rows)) return FALSE;
  rows.capacity = d->MCUs_per_row;
  if (d->max_v_samp_factor == 1 && rows.capacity > ROW_BATCH)
    rows.capacity = ROW_BATCH;
  rows.blocks = (JBLOCKROW)(*d->mem->alloc_large)(
      (j_common_ptr)d, JPOOL_IMAGE,
      (size_t)rows.capacity * d->blocks_in_MCU * sizeof(JBLOCK));
  rows.masks = (unsigned long long *)(*d->mem->alloc_large)(
      (j_common_ptr)d, JPOOL_IMAGE,
      (size_t)rows.capacity * d->blocks_in_MCU * sizeof(*rows.masks));
  for (i = 0; i < rows.count; ++i)
    ShotJpegTrackBlocks(&rows.scans[i]->state, rows.blocks, rows.masks);
  rows.pub.decode_mcu = read_mcu;
  d->entropy = &rows.pub;
  while (d->output_scanline < d->output_height) {
    JSAMPROW row = pixels + stride * pending;
    if (jpeg_read_scanlines(d, &row, 1) != 1) return FALSE;
    ++pending;
    if (consume && (pending == 2 || d->output_scanline == d->output_height)) {
      consume(context, pending);
      pending = 0;
    }
  }
  for (i = 0; i < rows.count; ++i)
    if (rows.scans[i]->src.next_input_byte < rows.scans[i]->end)
      return FALSE;
  return jpeg_finish_decompress(d);
}

int ShotJpegReadProgressive(const unsigned char *data, size_t size,
                           const struct jpeg_decompress_struct *params,
                           unsigned char *pixels, size_t stride)
{
  return ShotJpegReadProgressiveBatches(data, size, params, pixels, stride,
                                        NULL, NULL);
}

int ShotJpegReadProgressiveBatches(
    const unsigned char *data, size_t size,
    const struct jpeg_decompress_struct *params, unsigned char *pixels,
    size_t stride, ShotJpegConsumeRows consume, void *context)
{
  struct jpeg_decompress_struct d = { 0 };
  row_error error;
  int result = read_complete(&d, data, size, params, pixels, stride, &error,
                             consume, context);
  jpeg_destroy_decompress(&d);
  return result;
}
