/* fm4carfix: fixes of FM4's own car models, made on the player's PC from their own files
 * (among them). FM4ever Setup builds it in (core/src/car_fixes.cpp: reads the player's car
 * files, checks their SHA-256s, writes the fixed files into an override package);
 * fm4native exports the same functions for the byte proof against the reference prototype.
 * No byte of an FM4 file is in this source: the table names parts, the fix is made from
 * the player's own models, and every result is checked against its recorded SHA-256.
 *
 * The fault: FM4 picks a car's exhaust parts
 * by name over the merged part list of its loaded model files (sub_82911BD0) and shows every part of the chosen names.
 * A tip that exists, or is named, in only one of a car's two model files - <media>_lod0.carbin (top detail) and
 * <media>.carbin (LOD1-5) - is drawn at one level of detail and missing at the other. The operations, each on one of
 * the two files (FILE_TOP / FILE_LOWER):
 *   FM4CARFIX_LOD1_TO_LOD0  (top) a part of the lower-detail file copied in as a new part, its LOD1 mesh drawn at
 *                           LOD0: the vertex pool as it is, the LOD1 subsections only (LOD 0, indices widened to 32
 *                           bits, strip restarts 0xFFFF -> 0x00FFFFFF), each subsection's UV0 transform onto one point
 *                           (scale 0): the median UV0 of the top-detail part `b`'s subsection of the same material, as
 *                           stored (the lower file's UVs address the 1024 sheet, not the 2048 top-detail one), else of
 *                           the first top-detail part (file order) with a LOD0 subsection of that material;
 *   FM4CARFIX_COPY_MOVE     a part `a` of the file copied as a new part named `b`, moved by the other file's part `d`'s
 *                           offset minus its part `c`'s (the same tip Turn 10 placed elsewhere for a kit bumper): only
 *                           the part's offset changes; vertices, UVs, damage stream as they are;
 *   FM4CARFIX_RENAME        a part `a` renamed `b`.
 *   FM4CARFIX_UV_POINT      every subsection of material `b` in part `a`: its UV0 transform (the first 16 of the 32
 *                           bytes: u0, du, v0, dv) onto one point (u, 0, v, 0), so the whole subsection reads one
 *                           texel of the car's sheet; nothing else changes and the file keeps its size. Also on the
 *                           cockpit file (FILE_COCKPIT, <media>_cockpit.carbin), which a row then reads and checks.
 *   FM4CARFIX_TIP           a part `a` of the file copied as a new part named `b`, its tip moved and scaled: each
 *                           vertex of its pool for the file (LOD0 at top detail, LOD1-5 below) that a subsection of
 *                           material `c` or `d` of that file's LODs uses and that lies at z >= z0 goes to
 *                           T + k (p - E); the rest stay (the pipe tapers into the new tip). The part's center / box
 *                           are the new positions' (as floats) and every vertex is re-encoded against them (direction
 *                           shorts + length / extent); normals, UVs, SH, damage stream as they are.
 *   FM4CARFIX_PLACE         a part `a` of the file copied as a new part named `b`, moved by a fixed (x, y, z): only the
 *                           part's offset changes.
 *   FM4CARFIX_MIRROR        the same, mirrored across the car's centre plane first (x -> -x), every LOD, as Turn 10's own
 *                           left / right pairs are (measured on ACU_IntegraR_01's exhaustRb, whose two halves mirror each
 *                           other): the offset's and the vertices' x negated (the part's box is symmetric), the tangent
 *                           frame's quaternion (x, y, z, w) -> (y, x, -w, -z), the baked shade's x term and the damage
 *                           word's x negated, the part's mean-position x negated, every strip's first index doubled so
 *                           its triangles face outward again.
 *   FM4CARFIX_STRIPS        the strips of part `a`'s subsections of material `b` that read the sheet left of u (every
 *                           vertex's UV0 u, as the subsection's transform gives it, below `u`) moved to material `c`: a
 *                           new subsection per source one, at the end of the part's, a copy of it but for the material
 *                           and the index buffer. The vertices and the other strips stay. A subsection without such
 *                           strips (while others have them) stays whole and gets a copy of itself in material `c`.
 *   FM4CARFIX_PATCH         the strips of part `a`'s subsections of material `b` that read the sheet wholly inside a box
 *                           (u0..u1, v0..v1) moved to material `c`, in a new subsection as above, whose UV0 transform gives
 *                           k (uv - center): a part of the sheet replaced by a tiled material. A subsection without such
 *                           strips stays as it is.
 *   FM4CARFIX_PIECES        a new part named `b` put together from pieces of the file's parts, its header `a`'s. A piece: the
 *                           strips of one part's subsections of one material (the file's LODs) wholly inside a box in x and
 *                           z and not wholly inside a range of x, each vertex to T + k (p - E) per axis, then mirrored (as
 *                           FM4CARFIX_MIRROR) when asked. Its vertices are copied in the source's order, piece after piece;
 *                           each source subsection becomes one of the new part's (its pieces' strips in order). Center, box
 *                           and mean position are the new vertices', positions re-encoded as FM4CARFIX_TIP's. A piece of
 *                           a pipe can also have its edge made thinner and get another material (CarfixTube).
 *   FM4CARFIX_WIDEN         a piece of part `a` made wider in place: the vertices of the strips (every material) wholly inside
 *                           a box (|x|, y at most, z from, to) move sideways, both sides alike. By |x|: up to x0 not at all,
 *                           to x1 evenly more, x1 .. x2 by a fixed amount (a fin, its thickness kept), to x3 evenly more, and
 *                           from there on as a whole by d + s (y0 - y) (a side wall, its slant changed by s). The part's
 *                           center and box stay; the strips of material `b` (paint) get their UV0 u moved along by ku a meter,
 *                           the car's own mapping, so that a livery neither stretches nor shifts. The file keeps its size;
 *                           normals, UV1, SH and damage stream as they are.
 *   FM4CARFIX_POINT         (lower) the car's exhaust point number `u` (a 0x8C-byte record of the model's head: u32, i32, a 4x4
 *                           matrix whose last row is the place, another, u32) put at (x, y, z). The backfire flame and the
 *                           engine smoke start there, whatever the bumper and the detail level.
 *   FM4CARFIX_SQUEEZE       the vertices of part `a`'s subsections of material `b` (paint) that read the sheet inside a box
 *                           (u0..u1, v0..v1): their UV0 v goes to v + (k - 1) (v - vf), so that a strip of paint laid out
 *                           over something else on the sheet draws back toward the line v = vf, which stays (continuous when
 *                           vf is an edge of the box). In place: only those v's change, the file keeps its size.
 *   FM4CARFIX_MATERIAL      every subsection of material `b` in part `a` gets material `c` (both transparent or neither):
 *                           only its name changes.
 *   FM4CARFIX_PUSH          pieces of part `a` moved back in place: the vertices of those (strips that share vertices, every
 *                           material) wholly inside a box (|x| at most, y from, to, z from, to), of the LODs `u` to `v`, go to
 *                           z + dz, whole up to |x| = x0 and evenly less from there to x1, where nothing moves, and to
 *                           yc + ky (y - yc). The part's center and box stay, the file keeps its size; everything but the
 *                           position as it is. A piece that nowhere reaches |x| = `reach` stays; `lean` (y - yc) is added to z.
 *   FM4CARFIX_GRAFT         the strips of material `c` of part `b` (the file's LODs) copied into part `a`, moved by `u` in z: their
 *                           vertices, with their damage words, at the end of a's, positions re-encoded against a's center and
 *                           box (which must hold them); a new subsection per source one, at the end of a's.
 *   FM4CARFIX_LAYOUT        the vertices of part `a`'s subsections of material `b` (paint) that read the sheet inside a box
 *                           (u0..u1, v0..v1), misplaced on it: their UV0 to where the car's own flat layout of the front or the
 *                           back has their place, u = cu + ku x, v = cv + kv y. In place, as FM4CARFIX_SQUEEZE.
 *   FM4CARFIX_SORT          the strips of part `a`'s subsections of material `b`, each to the first of the operation's rules whose
 *                           box (|x| from, to, y from, to, z from, to) holds it whole: it gets the rule's material (transparent as
 *                           `b` or neither), its UV0 laid on flat, u = cu + ku x, v = cv + kv y, or, with ku = kv = 0, on the one
 *                           point (cu, cv). A strip without a rule stays as it is. The first kind a subsection has keeps its place,
 *                           each other kind gets a new subsection, a copy of it, at the end of the part's. A rule can leave the UV0 as
 *                           it is.
 *   FM4CARFIX_SWATCH        the same by what the strips read: each to the first of the rules whose box of the sheet (u0..u1,
 *                           v0..v1) holds it whole, onto the rule's one point (cu, cv). Also on the cockpit file. A rule can name a
 *                           material of its own to take strips from and the one they get, and can leave their UV0 as it is.
 *   FM4CARFIX_HATCH         a flap in the outer panel (a fuel door) made anew in another outline, per LOD: the triangles of part `a`'s
 *                           materials `b` (the panel), `c` (the flap) and `d` (the gap) on the car's right side that meet a box in
 *                           (z, y) go; the new outline's steps lie on the panel as it was, each on three of its vertices (weights),
 *                           which give it height, normal, baked shade and damage; rings of them, each at a distance across the outline
 *                           and a depth, its normal leaning, make the panel's edge, the gap and the flap; strips over the panel's own
 *                           vertices and a few loose points close the panel up to the first ring. The paint's UV0 is the car's own flat layout there (`tip`), so
 *                           a livery does not move. No new subsection; the old vertices stay in the pool, the new ones follow.
 *
 * Besides its models a row can change the car's shader settings (CarfixSettings, fm4carfix_settings): shadersettings.xml, which
 * the game reads for every paint, and colorshadersettings<n>.xml, which it adds for the car's factory color n alone, not for a custom
 * paint. Numbers are set in the player's own file, every other byte of it kept; a file the car doesn't have is written new.
 * And models of its own besides the three, the brakes (CarfixModel, fm4carfix_models): <media>_caliperlf_lod0.carbin and
 * the like, each with its operations, which are those of a top-detail file.
 * And a sheet of pictures (CarfixSheet, fm4carfix_sheets): boxes of one of the car's .xds files copied into another of the same
 * size and layout, block by block (DXT5, tiled), at the largest levels; nothing is decoded and nothing else in the file changes.
 * Every lookup is in the two files as read (an earlier operation's result is not seen by a later one); new parts go at
 * the end of the part list in the table's order, their subsections at the end of their LOD's draw lists.
 *
 * The .carbin layout (scripts\data\carbin.py, big-endian): a 0x154-byte body head (u32 2 first; a brake's 4 bytes, u32 1); the model: u32
 * version 0x10, a, b, n1, c, n1 x 0x8C, 0x340 bytes, u32 k, 2k u32-counted draw lists (0..k-1 transparent, k..2k-1
 * opaque, one per LOD of the file in order; entry = part << 16 | subsection), u32 d, u32 part count, the parts, a
 * 24-byte trailer. A part: u32 5, 36 bytes (offset: 3 floats, box), 28 bytes, u32 n + 16n bytes, 4 bytes, u32 m + 2m
 * bytes, 12 bytes, u8-length name, LOD1-5 pool, u32, u32 subsection count + subsections, LOD0 pool, u32, u8 flag (a
 * damage stream), two per-vertex pools. A pool: u32 version, count, stride (version >= 3: u32 flag, and a u32 value when
 * the flag is set), count x stride bytes. A subsection: 5 bytes, 32 bytes (UV transforms), 36 bytes, u32-length
 * material, i32 LOD, u32 primitive, 24 bytes, 32 bytes, the index buffer (u32 version, version >= 4: u32, i32 count, i32
 * size, count x size bytes), 4 bytes.
 *
 * Plain portable C99: no Python headers, no platform APIs. Arithmetic is the reference's (doubles, left to right, no
 * fused multiply-adds), rounded to float as struct.pack does. */
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#pragma STDC FP_CONTRACT OFF

#if defined(FM4NATIVE_STATIC)
#define FM4CARFIX_API
#elif defined(_WIN32)
#define FM4CARFIX_API __declspec(dllexport)
#else
#define FM4CARFIX_API __attribute__((visibility("default")))
#endif

/* The interface version: the C++ step and check it before use. 2: a row may change either file, and
 * Disc 1 cars (no package). */
/* 3: a third file, the cockpit model (row: its SHA-256 and the result's, "" when the row leaves it as it is; bound and
 * apply take it), and FM4CARFIX_UV_POINT. 4: a row's shader settings files (fm4carfix_settings and _settings_apply).
 * 5: a row's further models, the brakes (fm4carfix_models and _models_apply). 6: a row's sheets (fm4carfix_sheets and _sheets_apply). */
#define FM4CARFIX_VERSION 6

#define FM4CARFIX_LOD1_TO_LOD0 1
#define FM4CARFIX_RENAME 2
#define FM4CARFIX_COPY_MOVE 3
#define FM4CARFIX_UV_POINT 4
#define FM4CARFIX_TIP 5
#define FM4CARFIX_PLACE 6
#define FM4CARFIX_MIRROR 7
#define FM4CARFIX_STRIPS 8
#define FM4CARFIX_PATCH 9
#define FM4CARFIX_PIECES 10
#define FM4CARFIX_WIDEN 11
#define FM4CARFIX_POINT 12
#define FM4CARFIX_SQUEEZE 13
#define FM4CARFIX_MATERIAL 14
#define FM4CARFIX_PUSH 15
#define FM4CARFIX_GRAFT 16
#define FM4CARFIX_LAYOUT 17
#define FM4CARFIX_SORT 18
#define FM4CARFIX_SWATCH 19
#define FM4CARFIX_HATCH 20

#define FILE_TOP 0
#define FILE_LOWER 1
#define FILE_COCKPIT 2

/* What a piece of a pipe along z, its axis through E, can have besides (0 or NULL: not that): only the strips that reach
 * ahead to z = low; then, before it is moved, each vertex's distance d from the axis to r - s (r - d) (inside r0 evenly less,
 * down to 0) and its z behind `z` to z + k of the way beyond, which makes a thick rolled edge thin and flat; the material `to`
 * in place of its own, reading the one point (u, v) of the sheet. */
typedef struct {
  double low, r, s, r0, z, k;
  const char* to;
  double u, v;
} CarfixTube;

/* A piece of FM4CARFIX_PIECES: part, material; the box its strips lie in (x0, x1, z0, z1) and the range of x they don't
 * (n0, n1); E, T, k; mirrored; NULL or the pipe's. A rule of FM4CARFIX_SORT: NULL, the new material; the box (|x| from, to, z from,
 * to) and y from, to; (not used); cu, cv; ku, kv; `mirror` 1: the strips keep their UV0. One of FM4CARFIX_SWATCH: NULL (the operation's material) or the material it takes
 * strips from, the new material; the box (u0, u1, not used) and v0, v1; `mirror` 1: the strips keep their UV0. */
typedef struct {
  const char *part, *mat;
  double box[4], out[2], e[3], t[3], k[3];
  int mirror;
  const CarfixTube* tube;
} CarfixPiece;

/* FM4CARFIX_HATCH: a step of the outline: its place z, y and the way out of it across the outline nz, ny; three vertices of the
 * panel round it, the weights of the second and third. A ring: 0 the panel's, 1 the flap's, 2 the gap's; how far out, how deep, and
 * the sine of its normal's lean outward. Lengths in 1/100 mm, the rest in 1/10000. */
typedef struct {
  int32_t z, y, nz, ny, i, j, k, w1, w2;
} CarfixStep;

typedef struct {
  int32_t kind, out, deep, lean;
} CarfixRing;

/* One LOD: the box (z from, to, y from, to), the vertex whose place on the sheet the gap reads, the rings, the steps, behind them
 * n_loose loose points of the panel (so that it keeps its shape where the old flap was), and the strips of the panel (a vertex of the
 * pool, or -1 - n: step n of the first ring, a loose point from n_steps on; HATCH_END ends a strip). */
#define HATCH_END 0x7FFFFFFF
typedef struct {
  int32_t lod, box[4], ink;
  const CarfixRing* rings;
  int n_rings;
  const CarfixStep* steps;
  int n_steps, n_loose;
  const int32_t* panel;
  int n_panel;
} CarfixHatch;

typedef struct {
  int kind, file;
  const char *a, *b, *c, *d;
  double u, v;      /* FM4CARFIX_UV_POINT's point; FM4CARFIX_STRIPS' limit (u); FM4CARFIX_POINT's number (u);
                       FM4CARFIX_PUSH's LODs; FM4CARFIX_GRAFT's move in z (u) */
  const double* tip; /* FM4CARFIX_TIP: E x, y, z, T x, y, z, k, z0; FM4CARFIX_PLACE / _MIRROR: the move x, y, z;
                        FM4CARFIX_POINT: x, y, z;
                        FM4CARFIX_PATCH: u0, u1, v0, v1, center u, v, k u, v;
                        FM4CARFIX_SQUEEZE: u0, u1, v0, v1, vf, k;
                        FM4CARFIX_LAYOUT: u0, u1, v0, v1, cu, ku, cv, kv;
                        FM4CARFIX_WIDEN: the box |x|, y, z0, z1, x0, x1, x2, the fin's move, x3, d, s, y0, ku;
                        FM4CARFIX_PUSH: the box |x|, y0, y1, z0, z1, x0, x1, dz, yc, ky, reach, lean;
                        FM4CARFIX_HATCH: x from, the layout u = u0 + u1 z, v = v0 + v1 y */
  const CarfixPiece* pieces;
  int n_pieces;
  const CarfixHatch* hatches;
  int n_hatches;
} CarfixOp;

/* One number of the shader settings: <material><parameter value="..."/></material>. */
typedef struct {
  const char *material, *parameter, *value;
} CarfixSet;

/* A shader settings file of the car's folder: its name, the player's file's SHA-256 ("": the car has no such file), the result's. */
typedef struct {
  const char *name, *sha256, *out_sha256;
  const CarfixSet* sets;
  int n_sets;
} CarfixSettings;

/* A further model of the car: its name behind the MediaName, the player's file's SHA-256, the result's, its operations (FILE_TOP). */
typedef struct {
  const char *suffix, *sha256, *out_sha256;
  const CarfixOp* ops;
  int n_ops;
} CarfixModel;

/* A sheet of the car's folder a row changes: its name, the player's file's SHA-256, the sheet the boxes are copied from, its SHA-256, the
 * result's; the boxes (x0, y0, x1, y1 in texels of the largest level) and the smallest level they are copied at. At each level all blocks
 * a box touches go over. */
typedef struct {
  const char *name, *sha256, *from, *from_sha256, *out_sha256;
  const int32_t (*boxes)[4];
  int n_boxes;
  int32_t last;
} CarfixSheet;

typedef struct {
  const char* media;   /* the car's MediaName */
  const char* package; /* the FM4 package holding it, as installed in the content store; "" = Disc 1 */
  const char* zip;     /* the zip in that package ('/'-separated, below the package folder); "" for Disc 1, whose
                          car zip is Media/cars/<media>.zip with the files at its root */
  const char *lod0_sha256, *lod_sha256;  /* the player's two model files */
  const char *out0_sha256, *out1_sha256; /* the fixed files; "" for a file the row leaves as it is */
  const CarfixOp* ops;
  int n_ops;
  const char *cockpit_sha256, *out2_sha256; /* the cockpit model and its fixed file; NULL = the row doesn't use it */
  const CarfixSettings* settings;
  int n_settings;
  const CarfixModel* models;
  int n_models;
  const CarfixSheet* sheets;
  int n_sheets;
} CarfixRow;

#define L2L(part, uv) {FM4CARFIX_LOD1_TO_LOD0, FILE_TOP, part, uv, NULL, NULL, 0.0, 0.0, NULL, NULL, 0, NULL, 0}
#define REN(file, part, to) {FM4CARFIX_RENAME, file, part, to, NULL, NULL, 0.0, 0.0, NULL, NULL, 0, NULL, 0}
#define MOVE(file, src, name, from, to) {FM4CARFIX_COPY_MOVE, file, src, name, from, to, 0.0, 0.0, NULL, NULL, 0, NULL, 0}
#define UVP(file, part, mat, u, v) {FM4CARFIX_UV_POINT, file, part, mat, NULL, NULL, u, v, NULL, NULL, 0, NULL, 0}
#define TIP(file, src, name, mat1, mat2, params) {FM4CARFIX_TIP, file, src, name, mat1, mat2, 0.0, 0.0, params, NULL, 0, NULL, 0}
#define PLACE(file, src, name, move) {FM4CARFIX_PLACE, file, src, name, NULL, NULL, 0.0, 0.0, move, NULL, 0, NULL, 0}
#define MIRROR(file, src, name, move) {FM4CARFIX_MIRROR, file, src, name, NULL, NULL, 0.0, 0.0, move, NULL, 0, NULL, 0}
#define STRIPS(file, part, mat, to, u) {FM4CARFIX_STRIPS, file, part, mat, to, NULL, u, 0.0, NULL, NULL, 0, NULL, 0}
#define PATCH(file, part, mat, to, params) {FM4CARFIX_PATCH, file, part, mat, to, NULL, 0.0, 0.0, params, NULL, 0, NULL, 0}
#define WIDEN(file, part, paint, params) {FM4CARFIX_WIDEN, file, part, paint, NULL, NULL, 0.0, 0.0, params, NULL, 0, NULL, 0}
#define POINT(file, number, params) {FM4CARFIX_POINT, file, NULL, NULL, NULL, NULL, number, 0.0, params, NULL, 0, NULL, 0}
#define SQUEEZE(file, part, paint, params) {FM4CARFIX_SQUEEZE, file, part, paint, NULL, NULL, 0.0, 0.0, params, NULL, 0, NULL, 0}
#define LAYOUT(file, part, paint, params) {FM4CARFIX_LAYOUT, file, part, paint, NULL, NULL, 0.0, 0.0, params, NULL, 0, NULL, 0}
#define MATERIAL(file, part, mat, to) {FM4CARFIX_MATERIAL, file, part, mat, to, NULL, 0.0, 0.0, NULL, NULL, 0, NULL, 0}
#define PUSH(file, part, from, to, params) {FM4CARFIX_PUSH, file, part, NULL, NULL, NULL, from, to, params, NULL, 0, NULL, 0}
#define GRAFT(file, part, src, mat, dz) {FM4CARFIX_GRAFT, file, part, src, mat, NULL, dz, 0.0, NULL, NULL, 0, NULL, 0}
#define PIECES(file, head, name, list) \
  {FM4CARFIX_PIECES, file, head, name, NULL, NULL, 0.0, 0.0, NULL, list, (int)(sizeof list / sizeof list[0]), NULL, 0}
#define SORT(file, part, mat, list) \
  {FM4CARFIX_SORT, file, part, mat, NULL, NULL, 0.0, 0.0, NULL, list, (int)(sizeof list / sizeof list[0]), NULL, 0}
#define SWATCHES(file, part, mat, list) \
  {FM4CARFIX_SWATCH, file, part, mat, NULL, NULL, 0.0, 0.0, NULL, list, (int)(sizeof list / sizeof list[0]), NULL, 0}
#define HATCH(file, part, panel, flap, gap, params, list) \
  {FM4CARFIX_HATCH, file, part, panel, flap, gap, 0.0, 0.0, params, NULL, 0, list, (int)(sizeof list / sizeof list[0])}
#define HATCH_LOD(lod, z0, z1, y0, y1, ink, loose, rings, steps, panel) \
  {lod, {z0, z1, y0, y1}, ink, rings, (int)(sizeof rings / sizeof rings[0]), steps, (int)(sizeof steps / sizeof steps[0]) - loose, \
   loose, panel, (int)(sizeof panel / sizeof panel[0])}
#define ROW(media, pkg, zip, s0, s1, o0, o1, ops) \
  {media, pkg, zip, s0, s1, o0, o1, ops, (int)(sizeof ops / sizeof ops[0]), NULL, NULL, NULL, 0, NULL, 0, NULL, 0}
#define ROW3(media, pkg, zip, s0, s1, s2, o0, o1, o2, ops) \
  {media, pkg, zip, s0, s1, o0, o1, ops, (int)(sizeof ops / sizeof ops[0]), s2, o2, NULL, 0, NULL, 0, NULL, 0}
#define ROW3S(media, pkg, zip, s0, s1, s2, o0, o1, o2, ops, settings) \
  {media, pkg, zip, s0, s1, o0, o1, ops, (int)(sizeof ops / sizeof ops[0]), s2, o2, settings, \
   (int)(sizeof settings / sizeof settings[0]), NULL, 0, NULL, 0}
#define ROWMS(media, pkg, zip, s0, s1, o0, o1, ops, models, settings) \
  {media, pkg, zip, s0, s1, o0, o1, ops, (int)(sizeof ops / sizeof ops[0]), NULL, NULL, settings, \
   (int)(sizeof settings / sizeof settings[0]), models, (int)(sizeof models / sizeof models[0]), NULL, 0}
#define ROWP(media, pkg, zip, s0, s1, sheets) \
  {media, pkg, zip, s0, s1, "", "", NULL, 0, NULL, NULL, NULL, 0, NULL, 0, sheets, (int)(sizeof sheets / sizeof sheets[0])}

/* SEA_LeonCupra_07 (Disc 2's 2006-Current Model Year Car Pack): the ABT Sportsline rear bumper (bumperRc) has its
 * two round tips only in the lower-detail file; the stock tip is exhausta
 * at top detail and exhaustLa below. ("dual rounds look the best").*/
static const CarfixOp kLeon[] = {L2L("exhaustLc", "exhausta"), L2L("exhaustRc", "exhausta"),
                                 REN(FILE_TOP, "exhausta", "exhaustLa")};
/* (pictures):
 * CHE_Volt_11 (Disc 1): the stock tip is exhaust at top detail, exhaustLa below. */
static const CarfixOp kVolt[] = {REN(FILE_TOP, "exhaust", "exhaustLa")};
/* PEU_205T16_84 (downloaded pack 38): the stock tip's LOD1 mesh is the lower file's exhausta, its LOD2-4 exhaustLa. */
static const CarfixOp kPeu205[] = {REN(FILE_LOWER, "exhausta", "exhaustLa")};
/* ACU_NSX_05 (Disc 2 pack 2): bumper d's tips (3 cm above the stock ones) exist only at top detail. */
static const CarfixOp kNsx[] = {MOVE(FILE_LOWER, "exhaustLa", "exhaustLd", "exhaustLa", "exhaustLd"),
                                MOVE(FILE_LOWER, "exhaustRa", "exhaustRd", "exhaustRa", "exhaustRd")};
/* Kit tips that exist only in the lower-detail file, each Turn 10's stock tip moved: the stock top-detail tip moved
 * the same way. ACU_IntegraR_01 bumper j, FOR_FocusSVT_03 g (tip f moved), SUB_WRXSTi_04 b and d,
 * DOD_ChargerSRT8_06 b, MIN_CooperS_03 f, HON_CRXsi_91 f. */
/* ACU_IntegraR_01 also: the Erebuni rear bumper (f) has a cut-out on each side and FM4 draws the stock tip in the
 * right one only, 2.1 cm outward of its middle. A tip of the bumper's own on each side, in both files: the stock one, 2.13
 * cm in and 1.8 cm up, and its mirror (the bumper is symmetric). The muffler is part of the tip's part and comes along; the
 * model has no pipe to it. */
static const double kAcuraErebuniR[] = {-0.0213, 0.018, 0.0}, kAcuraErebuniL[] = {0.0213, 0.018, 0.0};
static const CarfixOp kIntegra[] = {MOVE(FILE_TOP, "exhaustRa", "exhaustRj", "exhaustRa", "exhaustRj"),
                                    PLACE(FILE_TOP, "exhaustRa", "exhaustRf", kAcuraErebuniR),
                                    MIRROR(FILE_TOP, "exhaustRa", "exhaustLf", kAcuraErebuniL),
                                    PLACE(FILE_LOWER, "exhaustRa", "exhaustRf", kAcuraErebuniR),
                                    MIRROR(FILE_LOWER, "exhaustRa", "exhaustLf", kAcuraErebuniL)};
/* HON_IntegraR_00 (Disc 1), the same bumpers as the Acura's, but only the stock tip (exhausta, on the right) for all
 * of them. Its own tip, in both files:
 *  - Bomex (b): a pair in the middle, where Turn 10 has the Acura's (exhaustRb: its stock tip 27.4 cm in and 4.3 cm
 *    forward, and that one's mirror), 2 cm lower so that it clears the bumper's underside;
 *  - Erebuni (f): a tip in the middle of each cut-out, as the Acura's (1.5 cm up);
 *  - Kaminari (j): the stock tip cuts into the bumper's lower edge; 4.93 cm lower, as Turn 10's exhaustRj on the Acura. */
static const double kHondaMidR[] = {-0.274, -0.020, -0.043}, kHondaMidL[] = {0.274, -0.020, -0.043};
static const double kHondaErebuniR[] = {-0.0213, 0.015, 0.0}, kHondaErebuniL[] = {0.0213, 0.015, 0.0};
static const double kHondaLow[] = {0.0, -0.0493, 0.0};
#define HONDA(file)                                                                                           \
  PLACE(file, "exhausta", "exhaustRb", kHondaMidR), MIRROR(file, "exhausta", "exhaustLb", kHondaMidL),        \
      PLACE(file, "exhausta", "exhaustRf", kHondaErebuniR),                                                   \
      MIRROR(file, "exhausta", "exhaustLf", kHondaErebuniL),                                                  \
      PLACE(file, "exhausta", "exhaustRj", kHondaLow)
static const CarfixOp kHonda[] = {HONDA(FILE_TOP), HONDA(FILE_LOWER)};
#undef HONDA
static const CarfixOp kFocus[] = {MOVE(FILE_TOP, "exhaustf", "exhaustg", "exhaustf", "exhaustg")};
static const CarfixOp kWrx[] = {MOVE(FILE_TOP, "exhausta", "exhaustb", "exhausta", "exhaustb"),
                                MOVE(FILE_TOP, "exhausta", "exhaustd", "exhausta", "exhaustd")};
static const CarfixOp kCharger[] = {MOVE(FILE_TOP, "exhaustLa", "exhaustLb", "exhaustLa", "exhaustLb"),
                                    MOVE(FILE_TOP, "exhaustRa", "exhaustRb", "exhaustRa", "exhaustRb")};
static const CarfixOp kMini[] = {MOVE(FILE_TOP, "exhausta", "exhaustf", "exhausta", "exhaustf")};
static const CarfixOp kCrx[] = {MOVE(FILE_TOP, "exhausta", "exhaustf", "exhausta", "exhaustf")};
/* MAZ_Miata_94 (Disc 1) rear bumper c: its own chrome tip, only in the lower-detail file.
 * Its first Garage Vary front bumper (bumperFc): the side markers are the stock bumper's, an orange reflector behind
 * an amber lens, but the reflector is in the lens's material at every LOD, so both are see-through and the marker is black.
 * The reflector (u 0.012 to 0.186 of the lights sheet; the lens is right of 0.332) back in the stock bumper's material. LOD5
 * has the lens alone, over a hole: a copy of it in that material behind it.*/
static const CarfixOp kMiata[] = {L2L("exhaustRc", "exhaustRa"),
                                  STRIPS(FILE_TOP, "bumperFc", "detail_glass_amber", "textured_reflector", 0.25),
                                  STRIPS(FILE_LOWER, "bumperFc", "detail_glass_amber", "textured_reflector", 0.25)};
/* NIS_SkylineMinesR34_02 (Disc 2 pack 2): the three wipers (material weatherstrip) read a blank white corner of the
 * sheet at top detail and in the cockpit model, so they draw white; the lower-detail file's read black. Both onto the
 * black point their own rubber blades read (0.094, 0.249; solid black for 16 texels around it on the 2048 sheet). */
static const CarfixOp kMinesR34[] = {UVP(FILE_TOP, "body", "weatherstrip", 0.094, 0.249),
                                     UVP(FILE_COCKPIT, "a_pillar", "weatherstrip", 0.094, 0.249)};
/* TOY_YarisS_08 (Disc 1): the VIS Racing street rear bumper (bumperRc) is cut open in an arch around the pipe, but the
 * only tip is the stock one (exhaustRa), 5 cm across and 13 cm inside the bumper's face. A tip of its own (exhaustRc,
 * shown only with that bumper) from the stock exhaust: the tip's end (center E, measured from the top-detail model)
 * centered in the arch at the face (T), 1.9 times the size.*/
static const double kYarisTip[] = {0.2843, 0.0573, 1.788, 0.325, 0.040, 1.925, 1.9, 1.695};
static const CarfixOp kYaris[] = {TIP(FILE_TOP, "exhaustRa", "exhaustRc", "chrome", "black", kYarisTip),
                                  TIP(FILE_LOWER, "exhaustRa", "exhaustRc", "chrome", "black", kYarisTip)};
/* MAZ_FamiliaMazdaspeed_01 (Disc 2 pack 2): the Erebuni rear bumper (bumperRd) has a round opening (an arch, open at
 * the bottom), but the only tip is the stock one (exhausta), 1.6 cm outward of the arch's middle and 1.8 cm above it. A tip
 * of the bumper's own (exhaustd, shown only with it) from the stock exhaust: the tip (center E, measured from the
 * top-detail model) moved to the opening's middle (T: 3 mm above the circle's, as the opening ends below it and the chase
 * camera shows the tip lower), its size kept. The muffler is behind the opening's middle already and stays; the pipe
 * between them follows.*/
static const double kFamiliaTip[] = {0.4145, 0.1199, 2.227, 0.3984, 0.1049, 2.227, 1.0, 1.95};
static const CarfixOp kFamilia[] = {TIP(FILE_TOP, "exhausta", "exhaustd", "chrome", "black", kFamiliaTip),
                                    TIP(FILE_LOWER, "exhausta", "exhaustd", "chrome", "black", kFamiliaTip)};
/* VW_SciroccoGT_09 (Disc 1), ABT Sportsline's bumpers.
 * Front (bumperFc): the vents beside the fog lamps read a mesh painted on the lower-detail sheet; the top-detail sheet is
 * blank white there. At top detail they get FM4's shared honeycomb (grille2), at the density of the 2011 Scirocco R's ABT
 * vents (54 x 63 repeats per meter; the vents' own mapping is 0.288 x 0.414 per meter).
 * Rear (bumperRc): its finned center piece, a mesh of its own, is 12 to 13 cm narrower on each side than on the real car and
 * on FM4's 2011 Scirocco R, whose measured shape is the target: the side walls out by 12.3 cm (6.5% more slant), the outer
 * fins by 2.65 cm. Then an opening on each side, but the only tips are the stock pair on the left. An exhaust of the bumper's
 * own (exhaustc, shown only with it), after the real car: two tips on each side, one above the other. All pieces are this
 * car's: the stock exhaust's outer tip with its pipe four times, 1.02 times the size (the real car's 7.3 cm), centered in the
 * openings, and the symmetric muffler of the exhaust for bumper d, taller and wider so that all four pipes come out of it,
 * and once more, small, behind each opening, which is dark on the real car.
 * The stock exhaust's inner tip and pipe lie in x -0.3755 .. -0.29.
 * The car's one exhaust point (flames, engine smoke), between the stock tips at (-0.3804, 0.1268, 2.030), is where the wider
 * center piece now stands. It goes to where the stock outer tip's opening and ABT's upper one meet, seen from behind: inside
 * the first, at the rim of the second, half way between their ends. */
static const double kSciroccoVent[] = {0.38, 0.55, 0.10, 0.16, 0.4646, 0.13, 188.6, 152.8};
static const double kSciroccoCenter[] = {0.3215, 0.2395, 1.87,  2.106, 0.012, 0.186, 0.208,
                                         0.0265, 0.232,  0.123, 0.065, 0.2,   0.2082};
static const double kSciroccoPoint[] = {-0.4403, 0.1467, 2.045};
#define SCI_E {-0.4215, 0.1268, 2.030}
#define SCI_K {1.02, 1.02, 1.02}
#define SCI_UP {-0.462, 0.170, 2.060}
#define SCI_LOW {-0.498, 0.097, 2.030}
#define SCI_TIP(to, mir)                                                                                        \
  {"exhausta", "chrome", {-9.0, 9.0, -9.0, 9.0}, {-0.3755, -0.29}, SCI_E, to, SCI_K, mir, NULL},                    \
      {"exhausta", "matte_colors", {-9.0, -0.37, 1.9, 9.0}, {9.0, 9.0}, SCI_E, to, SCI_K, mir, NULL}
#define SCI_CAN(mir)                                                                                      \
  {"exhaustd", "matte_colors", {-0.42, 0.42, -9.0, 1.93}, {9.0, 9.0}, {0.0, 0.124, 1.835}, {-0.46, 0.142, 1.820}, \
   {0.26, 1.55, 0.95}, mir, NULL}
static const CarfixPiece kSciroccoExhaust[] = {
    {"exhaustd", "matte_colors", {-0.42, 0.42, -9.0, 1.93}, {9.0, 9.0}, {0.0, 0.124, 1.835}, {0.0, 0.126, 1.7935},
     {1.2, 1.53, 0.895}, 0, NULL},
    SCI_TIP(SCI_UP, 0), SCI_TIP(SCI_LOW, 0), SCI_TIP(SCI_UP, 1), SCI_TIP(SCI_LOW, 1), SCI_CAN(0), SCI_CAN(1)};
static const CarfixOp kScirocco[] = {PIECES(FILE_TOP, "exhaustd", "exhaustc", kSciroccoExhaust),
                                     PATCH(FILE_TOP, "bumperFc", "plastic2", "grille2", kSciroccoVent),
                                     WIDEN(FILE_TOP, "bumperRc", "body", kSciroccoCenter),
                                     PIECES(FILE_LOWER, "exhaustd", "exhaustc", kSciroccoExhaust),
                                     WIDEN(FILE_LOWER, "bumperRc", "body", kSciroccoCenter),
                                     POINT(FILE_LOWER, 0, kSciroccoPoint)};
/* NIS_SkylineGTRVSpec_95 (Disc 1), Abflug's first front bumper (bumperFb). The car's sheet has the stock bumper's gray lower
 * lip on it, over the paint, where the side views' lowest 5 cm lie. Abflug's bumper is painted to its edge and reaches down
 * there, so the lip showed on its paint behind the front wheel on both sides, at every LOD. (Turn 10 laid the sides of the
 * bumpers e and f out 5 to 6 cm higher on the sheet instead; bumper c ends above the lip.) The sides' paint below y 0.25 is
 * squeezed to 78% on the sheet, so that the edge (y -0.031) reads it where y 0.03 did, clear of the lip; the seam with the
 * fender and all paint above stay (vinyls below that line come out 28% taller). The left side: v = 0.9717 - 0.1982 y,
 * the right: v = 0.3028 + 0.1973 y. */
static const double kSkylineLeft[] = {0.0, 0.15, 0.92215, 1.0, 0.92215, 0.783};
static const double kSkylineRight[] = {0.0, 0.15, 0.25, 0.352125, 0.352125, 0.783};
static const CarfixOp kSkylineR33[] = {SQUEEZE(FILE_TOP, "bumperFb", "body", kSkylineLeft),
                                       SQUEEZE(FILE_TOP, "bumperFb", "body", kSkylineRight),
                                       SQUEEZE(FILE_LOWER, "bumperFb", "body", kSkylineLeft),
                                       SQUEEZE(FILE_LOWER, "bumperFb", "body", kSkylineRight)};
/* NIS_SilviaKs_94 (Disc 2 pack 1), the Bomex front bumper (bumperFb) and the C-West one (bumperFh). Behind their openings (the
 * side ducts, Bomex's upper slots and side slits, the small holes at the corners) stand panels of matte_colors, as in the Trial
 * bumper, where they are near black; but these read the sheet's blank white margin (u below 0.0234), just left of the black
 * field that starts there, at every LOD and on the damaged sheets too. So does the panel behind the end of the scoop in
 * Bomex's side skirts (skirtLb, skirtRb). All of them onto that field, at (0.030, 0.018): near black for 5 texels around on
 * each of the four sheets. The bumpers' panels keep a hundredth of their own mapping; the intercooler in the middle, in the
 * same subsections, stays.
 * The race front bumper's tow hook (its only matte_colors subsection) reads a blank corner of the sheet at top detail, so it is
 * white there; at LOD1-3 it is race_kit_red, a fixed red, and farther away it is not drawn. That red at top detail too. */
static const double kSilviaDucts[] = {0.0, 0.03, 0.0, 0.03, -2.988, -1.787, 0.01, 0.01};
#define SILVIA(file)                                                       \
  PATCH(file, "bumperFb", "matte_colors", "matte_colors", kSilviaDucts),     \
      PATCH(file, "bumperFh", "matte_colors", "matte_colors", kSilviaDucts), \
      UVP(file, "skirtLb", "matte_colors", 0.030, 0.018), UVP(file, "skirtRb", "matte_colors", 0.030, 0.018)
static const CarfixOp kSilviaS14[] = {SILVIA(FILE_TOP), MATERIAL(FILE_TOP, "bumperFrace", "matte_colors", "race_kit_red"),
                                      SILVIA(FILE_LOWER)};
#undef SILVIA
/* NIS_SilviaK_92 (Disc 1), Origin Lab's two front bumpers (bumperFf and bumperFd). The car's crash beam (bumperFrameF, there with
 * every bumper) stands up to 44 mm (f) and 19 mm (d) in front of the mesh in their center openings, so a part of it showed as a
 * bar across the mesh, at every LOD but the farthest of d. Its middle, a piece of its own between two end blocks, goes 5 cm
 * back (4.3 in the lower file, whose beam stands up to 38 mm in front), less and less toward its ends, which stay in the blocks:
 * behind both meshes, and still there when the bumper is gone. At LOD1-4 the beam's arms also stick 12 mm through d's side
 * meshes, and into the stock and the race bumper's fog lamp opening on the left, where top detail has nothing: they go 28 mm back. */
static const double kSilviaBeam[] = {0.5305, 0.24, 0.345, -2.2, -1.9, 0.37, 0.51, 0.05, 0.0, 1.0, 0.0, 0.0};
static const double kSilviaBeamLow[] = {0.5305, 0.24, 0.345, -2.2, -1.9, 0.37, 0.51, 0.043, 0.0, 1.0, 0.0, 0.0};
static const double kSilviaArms[] = {0.68, 0.03, 0.303, -2.045, -1.88, 1.0, 1.0, 0.028, 0.0, 1.0, 0.0, 0.0};
/* Origin Lab's two rear bumpers (bumperRf, bumperRd): the rear crash beam (bumperFrameR) came through the first one's plate recess
 * at top detail (8 mm) and at LOD2-5 (its plate, 13 mm), and through both at LOD2-5: its upper bar is lower, taller and 2 cm
 * farther back there than at LOD1, where all is right. Top detail: the whole beam 14 mm forward (its ends a little less). LOD2-5: the plate and the bar
 * 19 and 21 mm forward, the bar 35% less tall, so that it ends above the recess.
 * The second one's panel behind the exhaust tips reads a blank part of the top-detail sheet: onto the black its lower levels read.
 * The first front bumper has no SILVIA badge at LOD1 (top detail has it, no bumper has one farther away): the stock one's, 1.5 mm
 * forward, clear of this bumper's grille lens, which is flatter. */
static const double kSilviaRear[] = {0.8, 0.1, 0.45, 1.9, 2.25, 0.7, 0.8, -0.014, 0.0, 1.0, 0.0, 0.0};
static const double kSilviaRearPlate[] = {0.73, 0.16, 0.3985, 1.95, 2.131, 1.0, 1.0, -0.019, 0.0, 1.0, 0.0, 0.0};
static const double kSilviaRearBar[] = {0.4145, 0.31, 0.408, 2.1, 2.215, 1.0, 1.0, -0.021, 0.394, 0.65, 0.0, 0.0};
static const CarfixOp kSilviaS13[] = {PUSH(FILE_TOP, "bumperFrameF", 0, 5, kSilviaBeam),
                                      PUSH(FILE_TOP, "bumperFrameR", 0, 5, kSilviaRear),
                                      UVP(FILE_TOP, "bumperRd", "plastic2", 0.0178, 0.9198),
                                      PUSH(FILE_LOWER, "bumperFrameF", 0, 5, kSilviaBeamLow),
                                      PUSH(FILE_LOWER, "bumperFrameF", 0, 5, kSilviaArms),
                                      PUSH(FILE_LOWER, "bumperFrameR", 2, 5, kSilviaRearPlate),
                                      PUSH(FILE_LOWER, "bumperFrameR", 2, 5, kSilviaRearBar),
                                      GRAFT(FILE_LOWER, "bumperFf", "bumperFa", "emblem", -0.0015)};
/* VW_GolfGTi_06 (Disc 2 pack 3), ABT Sportsline's rear bumper (bumperRe): an opening on each side, but the car's only exhaust
 * (exhausta) is the stock one, a pair of tips on the left. The real bumper has a pair on each side. An exhaust of its own
 * (exhauste, shown only with it): the stock one as it is, and its two pipes and tips once more, mirrored. The muffler, in the
 * middle, is there once; it reaches 19.4 cm to the right, and the mirrored pipes start 15.9 to 17.3 cm out, inside it.
 * The race front bumper's grilles around the fog lamps are the stock bumper's, black there and in the lower file; at top detail
 * they read a gray plate on the sheet here. Onto the black the stock one's read, keeping a hundredth of their own mapping. */
static const double kGolfGrilles[] = {0.0, 0.158, 0.655, 0.725, -1.1839, -24.8738, 0.01, 0.01};
#define GOLF(mat, mir) \
  {"exhausta", mat, {-9.0, 9.0, -9.0, 9.0}, {9.0, 9.0}, {0.0, 0.0, 0.0}, {0.0, 0.0, 0.0}, {1.0, 1.0, 1.0}, mir, NULL}
static const CarfixPiece kGolfExhaust[] = {GOLF("matte_colors", 0), GOLF("chrome", 0), GOLF("black", 0), GOLF("chrome", 1),
                                           GOLF("black", 1)};
#undef GOLF
static const CarfixOp kGolf[] = {PIECES(FILE_TOP, "exhausta", "exhauste", kGolfExhaust),
                                 PATCH(FILE_TOP, "bumperFrace", "plastic2", "plastic2", kGolfGrilles),
                                 PIECES(FILE_LOWER, "exhausta", "exhauste", kGolfExhaust)};
/* NIS_Skyline350GT_03 and INF_G35Coupe_03 (Disc 2 pack 2), the same car: the INGS rear bumper (bumperRd) has a round opening
 * (an arch, open at the bottom) on each side, but the only exhaust is the stock one (exhausta), whose tips are at the right
 * place sideways and too high: the bumper cuts off their upper inner part, so that they look pushed to the inside. An exhaust of
 * the bumper's own (exhaustd, shown only with it): the stock one, whole, 3.8 cm lower, where the real part has the tips (measured
 * from the maker's photos). Muffler, pipes and tips are one part and stay together.
 * The GReddy front bumper (bumperFe): at top detail the lower bar of the crash beam (bumperFrameF, there with every bumper) stands up
 * to 34 mm in front of the mesh in its center opening. The bar, a piece of its own, goes 4 cm back, behind that mesh, and less and less
 * beyond it toward its ends, which stay in the beam's arms. In the lower file it is behind the mesh already. (For the G35, below.) */
static const double kV35Lower[] = {0.0, -0.038, 0.0};
static const double kV35Beam[] = {0.565, 0.09, 0.168, -2.21, -2.03, 0.43, 0.5625, 0.04, 0.0, 1.0, 0.0, 0.0};
static const CarfixOp kV35[] = {PLACE(FILE_TOP, "exhausta", "exhaustd", kV35Lower),
                                PUSH(FILE_TOP, "bumperFrameF", 0, 5, kV35Beam),
                                PLACE(FILE_LOWER, "exhausta", "exhaustd", kV35Lower)};
/* INF_G35Coupe_03 alone, whose front bumpers differ from the 350GT's in their materials, and its beam in its place:
 *  - the Gialla front bumper (bumperFb), top detail: the beam's upper bar stands up to 44 mm in front of the mesh in the main grille,
 *    the radiator's sides 31 mm (on the 350GT both lean back). The bar goes 2.1 cm back at its foot and 6.4 at its top, still in front
 *    of the car's panel behind it. The radiator, with no room behind it, is made lower, to end below that grille; its own top and
 *    bottom (they do not reach |x| = 0.5) go with it, not with the bars;
 *  - the GReddy one (bumperFe), every LOD: the 350GT's mesh is there, as a plain black panel. In FM4's shared mesh, laid on as there;
 *  - the INGS one (bumperFd), LOD1-5: the chrome bars and the black surrounds in the side openings are in the mesh's material. The bars
 *    onto the chrome the main grille reads, the surrounds onto black;
 *  - the mesh of all others, LOD1-5: repeated 535 x 802 times a meter, too fine to be seen. As at top detail, 17.6 times. */
static const double kG35Lower[] = {0.565, 0.09, 0.168, -2.21, -2.03, 0.43, 0.5625, 0.04, 0.0, 1.0, 0.5, 0.0};
static const double kG35Upper[] = {0.557, 0.392, 0.4715, -2.17, -1.99, 1.0, 1.0, 0.021, 0.392, 1.0, 0.5, 0.55};
static const double kG35Radiator[] = {0.315, 0.14, 0.4705, -2.135, -2.087, 1.0, 1.0, 0.0, 0.14, 0.72, 0.0, 0.0};
#define RULE(mat, x0, x1, y0, y1, z0, z1, cu, cv, ku, kv) \
  {NULL, mat, {x0, x1, z0, z1}, {y0, y1}, {0.0, 0.0, 0.0}, {cu, cv, 0.0}, {ku, kv, 0.0}, 0, NULL}
static const CarfixPiece kG35Greddy[] = {
    RULE("grille1", 0.0, 0.7395, 0.085, 0.256, -2.192, -2.086, 0.5, 17.6272, 33.685, -61.053)};
static const CarfixPiece kG35Ings[] = {
    RULE("chrome", 0.17, 0.7405, 0.132, 0.192, -2.272, -2.113, 0.725, 0.100, 0.0, 0.0),
    RULE("grille1", 0.2185, 0.695, 0.1, 0.2145, -2.232, -2.08, 0.5138, 3.3, -17.6, -17.6),
    RULE("plastic2", 0.0, 0.8, 0.0, 0.3, -2.4, -2.0, 0.0074, 0.0065, 0.0, 0.0)};
static const CarfixPiece kG35Mesh[] = {RULE("grille1", 0.0, 0.76, 0.08, 0.5, -2.3, -2.0, 0.5138, 3.3, -17.6, -17.6)};
static const CarfixOp kG35[] = {PLACE(FILE_TOP, "exhausta", "exhaustd", kV35Lower),
                                PUSH(FILE_TOP, "bumperFrameF", 0, 5, kG35Lower),
                                PUSH(FILE_TOP, "bumperFrameF", 0, 5, kG35Upper),
                                PUSH(FILE_TOP, "bumperFrameF", 0, 5, kG35Radiator),
                                SORT(FILE_TOP, "bumperFe", "black", kG35Greddy),
                                PLACE(FILE_LOWER, "exhausta", "exhaustd", kV35Lower),
                                SORT(FILE_LOWER, "bumperFe", "black", kG35Greddy),
                                SORT(FILE_LOWER, "bumperFd", "grille1", kG35Ings),
                                SORT(FILE_LOWER, "bumperFa", "grille1", kG35Mesh),
                                SORT(FILE_LOWER, "bumperFb", "grille1", kG35Mesh),
                                SORT(FILE_LOWER, "bumperFc", "grille1", kG35Mesh),
                                SORT(FILE_LOWER, "bumperFrace", "grille1", kG35Mesh)};
/* VW_SciroccoR_11 (downloaded pack 25), Volkswagen's race front bumper and rear bumper (bumperFb, bumperRb): the red tow strap of
 * each is in `emblem`, the badges' material, which multiplies the surroundings' reflection by the red, so they shone like metal;
 * the real ones are woven straps. In matte_colors, which reflects nothing and in which FM4 draws such straps on its race cars,
 * they keep the red they read. The strap is the bumper's only `emblem`, at LOD0-4 (none farther away). */
#define STRAPS(file) MATERIAL(file, "bumperFb", "emblem", "matte_colors"), MATERIAL(file, "bumperRb", "emblem", "matte_colors")
static const CarfixOp kSciroccoR[] = {STRAPS(FILE_TOP), STRAPS(FILE_LOWER)};
#undef STRAPS
/* SUZ_SX4_11 (Disc 1), the rally concept's rear bumper (bumperRb): a round opening right of the middle, and Turn 10 made its
 * tip, but as `exhaustb`; the stock exhaust is `exhaustRa`, and FM4 looks for a tip without a side in its name only when
 * there is none with one. So the bumper got the stock pipe, hidden behind it, and an empty hole. An exhaust of its own under
 * the name FM4 looks for (exhaustRb, shown only with it): that tip, a pipe ahead of it up to the car's rear panel (seen only
 * when the bumper is gone), and the stock muffler without its own pipe on the right. The real car's pipe ends level with the
 * bumper, is dark and has a thin edge: the tip 2.5 cm further in, its rolled edge 2.4 mm wide in place of 8 (the inside moved
 * out, the outside kept) and a quarter as deep; all of it in the material and gray of the stock exhaust.
 * The race front bumper (bumperFrace): the panel behind its lower grille is the stock bumper's, a radiator on the car's sheet,
 * but laid out a quarter larger than the picture, so that the sheet's blank white shows around it. Onto the stock bumper's layout.
 * The tailgate's paint: at LOD1 three vertices of the plate's recess (body_2), under the handle, read the sheet 8 cm lower on
 * the car than they lie, so a livery was stretched and smeared there. Onto the car's own layout, which all others follow. */
#define SX4_ALL {-9.0, 9.0, -9.0, 9.0}
#define SX4_ZERO {0.0, 0.0, 0.0}
#define SX4_ONE {1.0, 1.0, 1.0}
#define SX4_TIP(mat, tube) \
  {"exhaustb", mat, SX4_ALL, {9.0, 9.0}, {0.1105, 0.2043, 2.055}, {0.1105, 0.2043, 2.045}, SX4_ONE, 0, tube}
static const CarfixTube kSx4Inside = {0.0, 0.037, 0.3, 0.02, 2.055, 0.25, NULL, 0.0, 0.0};
static const CarfixTube kSx4Pipe = {0.0, 0.037, 0.3, 0.02, 2.055, 0.25, "misc", 0.0455, 0.0265};
static const CarfixTube kSx4Ahead = {2.0, 0.0, 0.0, 0.0, 0.0, 0.0, "misc", 0.0455, 0.0265};
static const CarfixPiece kSx4Exhaust[] = {
    {"exhaustRa", "misc", {-0.2705, 0.2705, -9.0, 9.0}, {9.0, 9.0}, SX4_ZERO, SX4_ZERO, SX4_ONE, 0, NULL},
    SX4_TIP("chrome", &kSx4Pipe),
    {"exhaustb", "chrome", SX4_ALL, {9.0, 9.0}, {0.1105, 0.2043, 1.9603}, {0.1105, 0.2043, 1.862}, {0.97, 0.97, 1.15}, 0, &kSx4Ahead},
    SX4_TIP("black", &kSx4Inside)};
#undef SX4_TIP
#undef SX4_ALL
#undef SX4_ZERO
#undef SX4_ONE
static const double kSx4Recess[] = {0.82, 0.90, 0.1370, 0.1385, 0.8591039, 0.1909162, 0.2657463, -0.1909155};
static const double kSx4Radiator[] = {0.555, 0.836, 0.427, 0.4745, -0.14899, -0.10482, 0.81135, 0.81130};
static const double kSx4RadiatorLow[] = {0.555, 0.836, 0.427, 0.4745, -0.15959, -0.11255, 0.80279, 0.80281};
static const CarfixOp kSx4[] = {PIECES(FILE_TOP, "exhaustRa", "exhaustRb", kSx4Exhaust),
                                PATCH(FILE_TOP, "bumperFrace", "plastic2", "plastic2", kSx4Radiator),
                                PIECES(FILE_LOWER, "exhaustRa", "exhaustRb", kSx4Exhaust),
                                PATCH(FILE_LOWER, "bumperFrace", "plastic2", "plastic2", kSx4RadiatorLow),
                                LAYOUT(FILE_LOWER, "trunk", "body_2", kSx4Recess)};
/* MIT_FTO_98 (Disc 2 pack 1), Top Mix's second rear bumper (bumperRd): a round opening on each side, 23 cm across, but the car's only
 * exhaust (exhausta) is the stock one, a pair of 7 cm tips on the right. The one photo of the real bumper found has a single big
 * round pipe on the right, and the left opening's outline molded but not cut out; here both are open. An exhaust of its own
 * (exhaustd, shown only with it): one tip a side in the middle of the opening, the stock pair's inner one 1.9 times as wide (13 cm),
 * and its mirror. The muffler, in the middle, stays; on each side a pipe, the stock one's, wider, comes out of it and ends inside the tip.
 * Top detail has a pipe to each stock tip: the inner one's, but for the muffler's end, which lies in its box. The lower file has one trunk
 * that forks: the trunk and the inner fork. */
#define FTO_ZERO {0.0, 0.0, 0.0}
#define FTO_ONE {1.0, 1.0, 1.0}
#define FTO_NONE {9.0, 9.0}
#define FTO_STAY(mat, x1) {"exhausta", mat, {-9.0, x1, -9.0, 9.0}, FTO_NONE, FTO_ZERO, FTO_ZERO, FTO_ONE, 0, NULL}
#define FTO_TIP(mat, x0, mir) \
  {"exhausta", mat, {x0, 0.4885, -9.0, 9.0}, FTO_NONE, {0.4452, 0.1063, 2.139}, {0.502, 0.101, 2.139}, {1.9, 1.9, 0.9}, mir, NULL}
#define FTO_TOP(mir)                                                                                                     \
  FTO_TIP("chrome", -9.0, mir), FTO_TIP("black", 0.3, mir),                                                              \
      {"exhausta", "matte_colors", {0.2, 0.4885, 1.679, 9.0}, {0.2, 0.2275}, {0.4452, 0.1063, 1.9705}, {0.502, 0.101, 1.998}, \
       {1.6, 1.6, 1.25}, mir, NULL}
#define FTO_LOW(mir)                                                                                                     \
  FTO_TIP("chrome", -9.0, mir), FTO_TIP("black", 0.3, mir),                                                              \
      {"exhausta", "matte_colors", {0.41, 0.4885, 1.68, 9.0}, FTO_NONE, {0.4452, 0.1063, 1.9705}, {0.502, 0.107, 1.998},   \
       {1.6, 1.3, 1.15}, mir, NULL},                                                                                     \
      {"exhausta", "matte_colors", {0.2445, 0.4925, -9.0, 1.755}, FTO_NONE, {0.4452, 0.093, 1.676}, {0.502, 0.096, 1.669}, \
       {1.3, 1.1, 1.2}, mir, NULL}
static const CarfixPiece kFtoTop[] = {FTO_STAY("matte_colors", 0.2285), FTO_STAY("black", 0.0), FTO_TOP(0), FTO_TOP(1)};
static const CarfixPiece kFtoLow[] = {FTO_STAY("matte_colors", 0.2485), FTO_STAY("black", 0.0), FTO_LOW(0), FTO_LOW(1)};
#undef FTO_ZERO
#undef FTO_ONE
#undef FTO_NONE
#undef FTO_STAY
#undef FTO_TIP
#undef FTO_TOP
#undef FTO_LOW
static const CarfixOp kFto[] = {PIECES(FILE_TOP, "exhausta", "exhaustd", kFtoTop),
                                PIECES(FILE_LOWER, "exhausta", "exhaustd", kFtoLow)};
/* FER_360_99 (Disc 1), the engine under the rear glass: the two covers on the intake read a part of the sheet with nothing painted for
 * them (blank white, with bits of other pictures on it), so they are white with black marks; FM4's 360 Challenge Stradale has the
 * same engine and a red there, as the real cars. Its four engine colors, a red, a black and two grays, are side by side on the Modena's
 * sheets too: the covers onto that red (200, 4, 2; the Stradale's covers read 183, 4, 2 from LOD1 on), at every LOD that draws the engine
 * (LOD0 in the body, LOD1-2 in the interior; a picture with red covers beyond). The two caps in the Stradale's `misc`, on the light gray
 * they have at top detail, silver in place of flat white; the rear one read black at LOD1-2. The first rule holds the plate between the
 * covers (top detail: its edges), which lies in their box: on the gray it reads, at LOD1-2 in `misc` too, as dark as the picture of it
 * at top detail. */
static const CarfixPiece kModenaTop[] = {
    RULE("matte_colors", 0.044, 0.0515, 0.683, 0.6892, 0.944, 1.0505, 0.2528, 0.679, 0.0, 0.0),
    RULE("matte_colors", 0.0, 0.2186, 0.555, 0.697, 0.8195, 1.1751, 0.2832, 0.7051, 0.0, 0.0),
    RULE("misc", 0.0, 0.0435, 0.6045, 0.6275, 1.3985, 1.4845, 0.3174, 0.7422, 0.0, 0.0),
    RULE("misc", 0.0, 0.0375, 0.6785, 0.7135, 0.7455, 0.8185, 0.3174, 0.7422, 0.0, 0.0)};
static const CarfixPiece kModenaLow[] = {
    RULE("misc", 0.0, 0.0515, 0.683, 0.6985, 0.925, 1.0505, 0.043, 0.2168, 0.0, 0.0),
    RULE("matte_colors", 0.0, 0.2186, 0.555, 0.697, 0.8195, 1.1751, 0.0059, 0.1797, 0.0, 0.0),
    RULE("misc", 0.0, 0.0435, 0.604, 0.6275, 1.3975, 1.4855, 0.043, 0.2168, 0.0, 0.0),
    RULE("misc", 0.0, 0.0375, 0.6785, 0.7135, 0.7455, 0.8185, 0.043, 0.2168, 0.0, 0.0)};
static const CarfixOp kModena[] = {SORT(FILE_TOP, "body", "matte_colors", kModenaTop),
                                   SORT(FILE_LOWER, "interior", "matte_colors", kModenaLow)};
/* FER_355Challenge_95 (Disc 2 pack 1), the race seats' cloth reads a light gray in the cockpit; the real car's is red. Onto the red
 * beside it on the cockpit's sheet, which the belts' buckles read (seams too, red on red on the real seat). The lower file's seats,
 * seen from outside, are the F355's black ones: their front, sides and top onto the red of the car's own badge, the only one on that
 * sheet, 173, 16, 24, as much darker as the 360 Challenge Stradale's red seats are there. Its first rule holds the headrest's back,
 * which lies in the backrest's box: onto a spot of the black it reads. The shell stays black, as the cockpit's (carbon). */
static const CarfixPiece kF355Seat[] = {
    RULE("interior", 0.0, 0.61, 0.76, 0.905, 0.383, 0.411, 0.8022, 0.1992, 0.0, 0.0),
    RULE("interior", 0.0, 0.61, 0.2635, 0.353, -0.294, 0.175, 0.0820, 0.2314, 0.0, 0.0),
    RULE("interior", 0.0, 0.61, 0.2635, 0.905, 0.114, 0.411, 0.0820, 0.2314, 0.0, 0.0)};
static const CarfixOp kF355[] = {UVP(FILE_COCKPIT, "seatL", "cloth", 0.2441, 0.9922),
                                 UVP(FILE_COCKPIT, "seatR", "cloth", 0.2441, 0.9922),
                                 SORT(FILE_LOWER, "seatL", "interior", kF355Seat),
                                 SORT(FILE_LOWER, "seatR", "interior", kF355Seat)};
/* LAM_Murcielago_05 (Disc 2 pack 2), the cockpit's two-tone seats: the centers white and the bolsters,
 * headrests and backs black, where Turn 10 has them the other way round (their lower file's seats have light centers and black
 * bolsters, so it stays as it is). All of a seat's leather reads one of three things on the cockpit's sheet: the white cell and, for the
 * bolsters' seams, the white strip with stitches, both onto the black; or that black, which goes onto the white. */
static const CarfixPiece kMurcielagoSeat[] = {
    RULE("leather", 0.038, 0.041, 0.96, 0.963, 0.0, 0.0, 0.0275, 0.994, 0.0, 0.0),
    RULE("leather", 0.4, 1.0, 0.329, 0.3715, 0.0, 0.0, 0.0275, 0.994, 0.0, 0.0),
    RULE("leather", 0.026, 0.029, 0.99, 0.996, 0.0, 0.0, 0.0402, 0.9614, 0.0, 0.0)};
static const CarfixOp kMurcielago[] = {SWATCHES(FILE_COCKPIT, "seatL", "leather", kMurcielagoSeat),
                                       SWATCHES(FILE_COCKPIT, "seatR", "leather", kMurcielagoSeat)};
#undef RULE
/* FER_F50_95 (Disc 1), the seats by the car's paint, as the real cars': black, with red centers on the two reds and on the black
 * car, all black on the yellow one and in any custom paint. In the cockpit they were gray with black centers, on every paint; in the
 * lower file, seen from outside, black with red centers, on every paint.
 *  - Cockpit: a seat's leather (gray, and its strip with stitches) onto the black that Turn 10's own black leather reads; the center
 *    panels (`mottled`, on a dark cell of their own; the cloth beside the headrest reads another and stays) onto the sheet's red, in
 *    `stitching`, which nothing else of this cockpit has. It draws as `leather` does: texel x PaintScale, and a soft sheen. The
 *    interior's gray leather, the panel between the seats and the door pulls among it, onto the same black (its two gray cells).
 *  - Lower file: the seats' front, the strips that read the picture's red part and the black round it, in `matte`, which nothing else of
 *    this car has; they keep the picture.
 *  - PaintScale is the switch: 0 in the car's own settings, the red in those of factory colors 1, 2 (a darker one, Rosso Barchetta)
 *    and 4. `matte` at 0.2 without a highlight is `interior` to the last bit (its FinalScale), so the red ones look as they did. */
#define CELL(from, to, u0, u1, v0, v1, cu, cv) \
  {from, to, {u0, u1, 0.0, 0.0}, {v0, v1}, {0.0, 0.0, 0.0}, {cu, cv, 0.0}, {0.0, 0.0, 0.0}, 0, NULL}
#define KEEP(from, to, u0, u1, v0, v1) \
  {from, to, {u0, u1, 0.0, 0.0}, {v0, v1}, {0.0, 0.0, 0.0}, {0.0, 0.0, 0.0}, {0.0, 0.0, 0.0}, 1, NULL}
static const CarfixPiece kF50Seat[] = {CELL("leather", "leather", 0.878, 0.981, 0.973, 0.993, 0.9445, 0.982),
                                       CELL("leather", "leather", -0.01, 0.39, 0.813, 0.865, 0.9445, 0.982),
                                       CELL("mottled", "stitching", 0.895, 0.897, 0.98, 0.983, 0.7734, 0.9844)};
static const CarfixPiece kF50Inside[] = {CELL("leather", "leather", 0.904, 0.923, 0.975, 0.993, 0.9445, 0.982),
                                         CELL("leather", "leather", 0.881, 0.884, 0.981, 0.986, 0.9445, 0.982)};
static const CarfixPiece kF50Front[] = {KEEP("interior", "matte", 0.0, 0.105, 0.175, 0.39)};
static const CarfixOp kF50[] = {SWATCHES(FILE_COCKPIT, "seatL", "leather", kF50Seat), SWATCHES(FILE_COCKPIT, "seatR", "leather", kF50Seat),
                                SWATCHES(FILE_COCKPIT, "interior", "leather", kF50Inside),
                                SWATCHES(FILE_LOWER, "seatL", "interior", kF50Front),
                                SWATCHES(FILE_LOWER, "seatR", "interior", kF50Front)};
#undef CELL
#undef KEEP
static const CarfixSet kF50Every[] = {{"cockpit_stitching", "PaintScale", "0.000000"},
                                      {"cockpit_stitching", "CockpitSpecularAmount", "0.000000"},
                                      {"cockpit_stitching", "CockpitSpecularAmount2", "0.020000"},
                                      {"cockpit_stitching", "CockpitSpecularPower2", "2.000000"},
                                      {"matte", "PaintScale", "0.000000"},
                                      {"matte", "SpecularAmount", "0.000000"}};
static const CarfixSet kF50Red[] = {{"cockpit_stitching", "PaintScale", "0.500000"}, {"matte", "PaintScale", "0.200000"}};
static const CarfixSet kF50DarkRed[] = {{"cockpit_stitching", "PaintScale", "0.280000"}, {"matte", "PaintScale", "0.112000"}};
#define SETS(list) list, (int)(sizeof list / sizeof list[0])
static const CarfixSettings kF50Settings[] = {
    {"shadersettings.xml", "3761cfc41484ccb33b5782a41f833e66370478580fa7858b1f81ff25c8aa2fd8", "b0642784c888f1d640c46317b097eb3c5ee4619224a12a55357c88db33eccc86", SETS(kF50Every)},
    {"colorshadersettings1.xml", "", "5b399e4f37e228a1ba413c21c1953d81cf8ea9102418b2b4d96feae8a7bcce29", SETS(kF50Red)},
    {"colorshadersettings2.xml", "", "3baee9e47ad5bc1d8cc9af0f182ba0d80598fa7a0944405f5c397c2d923beade", SETS(kF50DarkRed)},
    {"colorshadersettings4.xml", "", "5b399e4f37e228a1ba413c21c1953d81cf8ea9102418b2b4d96feae8a7bcce29", SETS(kF50Red)}};
/* CHR_GTX_71 (downloaded pack 17), the orange air cleaner under the Air Grabber: seen through the raised lid's opening it was flat
 * and bright, as if it glowed. It is in `frame`, which draws the sheet at full strength; its baked light is that of a car without a
 * hood, open to the whole sky; and the car's shadow map is too coarse for the few centimeters under the lid, so the sun reaches it as
 * well. Its strips, the orange lid and rim and the mesh round them, go into `matte`, which nothing else of this car has, at a quarter
 * of the strength and without a highlight; they keep the picture. The rest of the bay, read elsewhere on the sheet, stays in `frame`.
 * The body has it at LOD0 to LOD4, the cockpit file in `a_pillar`; its LOD0 sheet has the mesh in another place. */
#define KEEP(from, to, u0, u1, v0, v1) \
  {from, to, {u0, u1, 0.0, 0.0}, {v0, v1}, {0.0, 0.0, 0.0}, {0.0, 0.0, 0.0}, {0.0, 0.0, 0.0}, 1, NULL}
static const CarfixPiece kGtxTop[] = {KEEP("frame", "matte", 0.97, 1.0, 0.0, 0.03), KEEP("frame", "matte", 0.405, 0.4274, 0.02, 0.145)};
static const CarfixPiece kGtxLow[] = {KEEP("frame", "matte", 0.97, 1.0, 0.0, 0.03), KEEP("frame", "matte", 0.74, 0.775, 0.56, 0.65)};
#undef KEEP
static const CarfixOp kGtx[] = {SWATCHES(FILE_TOP, "body", "frame", kGtxTop), SWATCHES(FILE_LOWER, "body", "frame", kGtxLow),
                                SWATCHES(FILE_COCKPIT, "a_pillar", "frame", kGtxTop)};
static const CarfixSet kGtxShade[] = {{"matte", "PaintScale", "0.250000"}, {"matte", "SpecularAmount", "0.000000"}};
static const CarfixSettings kGtxSettings[] = {
    {"shadersettings.xml", "b887133335f4b2e8ae2e430ee36f3b5ad2d383f6c31a19bd0ed5b6c5060a6b8b", "34e400bad83a66f99f3984266e3014f4ae38445bf51914badd88ac55a2f0c974", SETS(kGtxShade)}};
/* VW_BoraVR6_03 (Disc 2 pack 2), two fixes that don't touch each other.
 *  - The fuel door (kBoraDoor): FM4's is a sharp-cornered 14 x 13 cm one, 7 cm too far back. The real one, off two photos: 16.7 x 12.4 cm
 *    in the gap's middle, corners of 3.75 cm radius, sides that bow out by 2 mm, its middle at z 1.452, y 0.6865. At LOD0 to LOD4 (LOD5
 *    has none). Top detail: a rounded edge on both sides and a dark gap of 2.3 mm between them, as the car's own door gaps; farther
 *    away a dark line. The steps, vertices and strips are made by scratch scripts.
 *  - The brakes (kBoraModels, kBoraSettings): the calipers read a light gray in `misc`, as bright as the discs. Onto the dark gray in
 *    the same row of the sheet, in `caliper`, the dull material of FM4's other cars' calipers, at 0.65 of its strength: a dark gray
 *    casting. The spring clip read the white of the V6 badge: onto the calipers' old light gray. The discs stay. */
static const CarfixStep kBoraDoorSteps0[] = {
    {144255, 74862, -177, 9998, 1085, 1080, 1081, 4003, 5005}, {142364, 74795, -530, 9986, 1085, 1080, 1081, 92, 5651},
    {140474, 74661, -884, 9961, 1085, 1081, 1086, 2471, 4719}, {139881, 74560, -2466, 9691, 1085, 1081, 1086, 1443, 6802},
    {139311, 74365, -3984, 9172, 1086, 1081, 1082, 238, 218}, {138781, 74082, -5399, 8417, 2434, 2427, 2430, 354, 6672},
    {138302, 73717, -6676, 7445, 2434, 2427, 2430, 985, 2518}, {137888, 73281, -7781, 6282, 2433, 2425, 2434, 1503, 8235},
    {137548, 72784, -8685, 4957, 2433, 2425, 2434, 1945, 6006}, {137293, 72239, -9366, 3504, 2433, 2425, 2434, 2280, 3713},
    {137128, 71661, -9806, 1961, 2433, 2425, 2434, 2501, 1413}, {136904, 70155, -9952, 981, 2432, 2422, 2433, 2659, 6103},
    {136830, 68650, -10000, 0, 2432, 2422, 2433, 2776, 1775}, {136904, 67145, -9952, -981, 2432, 8006, 2422, 2779, 471},
    {137128, 65639, -9806, -1961, 2432, 8005, 8006, 3899, 1200}, {137293, 65061, -9366, -3504, 2432, 8005, 8006, 5601, 154},
    {137548, 64516, -8685, -4957, 8012, 8005, 2432, 5143, 2827}, {137888, 64019, -7781, -6282, 8012, 8005, 2432, 4094, 1400},
    {138302, 63583, -6676, -7445, 8012, 8005, 2432, 2807, 150}, {138781, 63218, -5399, -8417, 8011, 8005, 8012, 1319, 6172},
    {139311, 62935, -3984, -9172, 1037, 1038, 1039, 189, 4595}, {139881, 62740, -2466, -9691, 1037, 1038, 1039, 1192, 5181},
    {140474, 62639, -884, -9961, 1037, 1038, 1039, 2240, 4963}, {142364, 62505, -530, -9986, 1037, 1038, 1039, 5585, 2739},
    {144255, 62438, -177, -9998, 1037, 1068, 1038, 33, 8900}, {146145, 62438, 177, -9998, 1042, 1038, 12906, 4323, 4642},
    {148036, 62505, 530, -9986, 1044, 10173, 12906, 993, 8506}, {149926, 62639, 884, -9961, 1044, 12906, 12908, 7403, 583},
    {150519, 62740, 2466, -9691, 1044, 12906, 12908, 6807, 1048}, {151089, 62935, 3984, -9172, 1044, 12906, 12908, 6232, 1608},
    {151619, 63218, 5399, -8417, 1044, 12906, 12908, 5694, 2246}, {152098, 63583, 6676, -7445, 1044, 12906, 12908, 5206, 2947},
    {152512, 64019, 7781, -6282, 1044, 12906, 12908, 4782, 3694}, {152852, 64516, 8685, -4957, 1044, 12906, 12908, 4431, 4466},
    {153107, 65061, 9366, -3504, 1044, 12906, 12908, 4162, 5243}, {153272, 65639, 9806, -1961, 1044, 12906, 12908, 3984, 6007},
    {153496, 67145, 9952, -981, 12908, 12907, 12909, 3569, 190}, {153570, 68650, 10000, 0, 12818, 12908, 12909, 5893, 3676},
    {153496, 70155, 9952, 981, 12818, 12908, 12909, 3846, 3716}, {153272, 71661, 9806, 1961, 12818, 12908, 12909, 1715, 3908},
    {153107, 72239, 9366, 3504, 12818, 12908, 12909, 852, 4062}, {152852, 72784, 8685, 4957, 12909, 12818, 12911, 5690, 41},
    {152512, 73281, 7781, 6282, 12909, 12818, 12911, 5342, 2255}, {152098, 73717, 6676, 7445, 12909, 12818, 12911, 4917, 4367},
    {151619, 74082, 5399, 8417, 12818, 12911, 12913, 3294, 2280}, {151089, 74365, 3984, 9172, 12818, 12911, 12913, 169, 5948},
    {150519, 74560, 2466, 9691, 12818, 992, 12913, 763, 6697}, {149926, 74661, 884, 9961, 12818, 992, 12913, 1221, 7303},
    {148036, 74795, 530, 9986, 992, 994, 12913, 1018, 8230}, {146145, 74862, 177, 9998, 1080, 994, 12918, 822, 6232},
    {157630, 74430, 0, 0, 12818, 12819, 12824, 3645, 22}, {157630, 64030, 0, 0, 1044, 1022, 12908, 683, 6123},
    {156030, 66430, 0, 0, 1044, 12906, 12908, 1204, 8541}, {153630, 74430, 0, 0, 12818, 12911, 12913, 116, 3391},
    {158430, 69630, 0, 0, 12822, 12824, 12908, 7505, 1476}, {158430, 67230, 0, 0, 12822, 12824, 12908, 408, 1455},
    {148830, 58430, 0, 0, 1042, 10173, 12906, 7030, 2866}, {159230, 74430, 0, 0, 12819, 1006, 12820, 1699, 6500}};
static const int32_t kBoraDoorPanel0[] = {
    -5, -6, 1084, -7, 2437, -8, 2429, -9, 2427, -10, 2425, -11, 2422, -12, 8006, -13, -14, HATCH_END, 1047, 1046, 1025, -52, 1022, -56, 1021, -55,
    1020, -58, 1009, 1006, HATCH_END, -16, -17, 8005, -18, 8004, -19, 2214, -20, -21, HATCH_END, -24, -25, 8010, -26, 1042, -27, -57, -28, -29,
    HATCH_END, -44, -45, -54, -46, 992, -47, 994, -48, -49, HATCH_END, -38, -39, -55, -40, -51, -41, -54, -42, -43, HATCH_END, -21, -22, 2214, -23,
    2216, -24, 2218, 8010, HATCH_END, 2212, 8002, 8004, 8003, 8005, -15, -16, HATCH_END, -31, -32, 1044, -33, -52, -34, -35, HATCH_END, -50, -1, 997,
    -2, 1084, -3, -4, HATCH_END, -54, 992, -51, 990, -58, 988, 987, HATCH_END, 8004, 2214, 2212, 2213, 2211, HATCH_END, -31, 1044, -30, -57, -29,
    HATCH_END, -35, -36, -53, -37, -38, HATCH_END, -38, -55, -53, -56, -52, HATCH_END, 8003, 8006, -15, -14, HATCH_END, 997, 994, -50, -49,
    HATCH_END, 1048, 1047, 1025, HATCH_END, 1084, -4, -5, HATCH_END, 1046, 1044, -52, HATCH_END, -35, -53, -52, HATCH_END, -43, -44, -54, HATCH_END,
    1044, 1042, -57, HATCH_END, 987, 1006, -58, HATCH_END, -55, -51, -58};
static const CarfixRing kBoraDoorTop[] = {
    {0, 320, 0, 0}, {0, 200, 0, 1500}, {0, 140, 35, 6500}, {0, 115, 200, 9500}, {2, 115, 200, 0}, {2, -115, 200, 0}, {1, -115, 200, -9500},
    {1, -140, 35, -6500}, {1, -200, 0, -1500}, {1, -320, 0, 0}};
static const CarfixHatch kBoraDoorTopHatch[] = {
    HATCH_LOD(0, 135630, 159800, 61230, 76070, 21104, 8, kBoraDoorTop, kBoraDoorSteps0, kBoraDoorPanel0)};
static const CarfixStep kBoraDoorSteps1[] = {
    {143625, 74847, -295, 9996, 1261, 1210, 4049, 6377, 3490}, {140474, 74661, -884, 9961, 1211, 1210, 1212, 5819, 3304},
    {139311, 74365, -3984, 9172, 1211, 1210, 1212, 5080, 3401}, {138302, 73717, -6676, 7445, 1211, 1210, 1212, 3889, 4023},
    {137548, 72784, -8685, 4957, 1211, 1210, 1212, 2369, 5106}, {137128, 71661, -9806, 1961, 1211, 1210, 1212, 675, 6540},
    {137128, 65639, -9806, -1961, 1205, 1212, 1207, 2932, 6568}, {137548, 64516, -8685, -4957, 1207, 1212, 1214, 1754, 703},
    {138302, 63583, -6676, -7445, 1207, 1212, 1214, 428, 3132}, {139311, 62935, -3984, -9172, 1207, 1214, 1215, 3856, 1070},
    {140474, 62639, -884, -9961, 1207, 1214, 1215, 4612, 1955}, {143625, 62453, -295, -9996, 1214, 1215, 4044, 2403, 2327},
    {146775, 62453, 295, -9996, 1215, 1220, 4042, 681, 9206}, {149926, 62639, 884, -9961, 1218, 4042, 4050, 7586, 238},
    {151089, 62935, 3984, -9172, 1218, 4042, 4050, 6709, 616}, {152098, 63583, 6676, -7445, 1218, 4042, 4050, 5919, 1228},
    {152852, 64516, 8685, -4957, 1218, 4042, 4050, 5298, 2013}, {153272, 65639, 9806, -1961, 1218, 4042, 4050, 4909, 2889},
    {153272, 71661, 9806, 1961, 4049, 4042, 4050, 1059, 5459}, {152852, 72784, 8685, 4957, 4049, 1261, 4050, 1379, 3937},
    {152098, 73717, 6676, 7445, 4049, 1261, 4050, 4785, 304}, {151089, 74365, 3984, 9172, 1261, 1210, 4049, 1181, 4137},
    {149926, 74661, 884, 9961, 1261, 1210, 4049, 2216, 3728}, {146775, 74847, 295, 9996, 1261, 1210, 4049, 4392, 3479},
    {158830, 74030, 0, 0, 1218, 4042, 4050, 220, 9771}, {126830, 69230, 0, 0, 1205, 1212, 1207, 1947, 711}};
static const int32_t kBoraDoorPanel1[] = {
    -7, -8, 1207, -9, 1217, -10, 1216, -11, 1215, -12, -13, HATCH_END, -2, -3, 1210, -4, 1211, -5, -26, -6, -7, HATCH_END, -16, -17, 1218, -18, -25,
    -19, -20, HATCH_END, -21, -22, 1261, -23, 1210, -24, -1, HATCH_END, 1234, 1218, 1237, -25, 1239, 1261, HATCH_END, 1215, -14, 1218, -15, -16,
    HATCH_END, 1207, 1205, -26, 1213, 1211, HATCH_END, -21, 1261, -20, -25, HATCH_END, 1210, -1, -2, HATCH_END, -13, -14, 1215, HATCH_END, 1207, -26,
    -7};
static const CarfixStep kBoraDoorSteps2[] = {
    {140474, 74661, -884, 9961, 8919, 8920, 8921, 925, 5361}, {138952, 74186, -4941, 8694, 8919, 8920, 8921, 1814, 3831},
    {137766, 73122, -8106, 5857, 8919, 8920, 8921, 2527, 1654}, {137128, 71661, -9806, 1961, 8922, 8923, 8924, 7144, 1491},
    {137128, 65639, -9806, -1961, 9579, 9580, 9581, 2439, 3861}, {137766, 64178, -8106, -5857, 9579, 9580, 9581, 452, 6258},
    {138952, 63114, -4941, -8694, 9165, 9166, 9167, 1966, 2609}, {140474, 62639, -884, -9961, 9165, 9166, 9167, 2855, 1617},
    {149926, 62639, 884, -9961, 4042, 4047, 9147, 2307, 389}, {151448, 63114, 4941, -8694, 4042, 4047, 9147, 3851, 16},
    {152634, 64178, 8106, -5857, 4049, 4047, 4045, 5003, 3878}, {153272, 65639, 9806, -1961, 4049, 4047, 4045, 5495, 1226},
    {153272, 71661, 9806, 1961, 4051, 4048, 4049, 5499, 1015}, {152634, 73122, 8106, 5857, 4051, 4050, 4048, 2097, 2909},
    {151448, 74186, 4941, 8694, 4051, 4050, 4048, 3821, 268}, {149926, 74661, 884, 9961, 4051, 4050, 8911, 1824, 1217},
    {154330, 63130, 0, 0, 4042, 4047, 9147, 6086, 100}};
static const int32_t kBoraDoorPanel2[] = {
    -4, -5, 9583, -6, 9898, -7, 9897, -8, -9, HATCH_END, 10220, 9151, 10612, -17, 10213, 10417, 10205, HATCH_END, -2, -3, 8920, -4, 8924, 9583, 8918,
    HATCH_END, 9897, -9, 9151, -10, -17, -11, -12, HATCH_END, -14, -15, 10417, -16, 8915, -1, -2, HATCH_END, -17, -12, 10417, -13, -14, HATCH_END,
    8915, -2, 8920};
static const CarfixStep kBoraDoorSteps3[] = {
    {140474, 74661, -884, 9961, 9167, 8792, 11448, 2195, 7102}, {138302, 73717, -6676, 7445, 9167, 8792, 11448, 2327, 5957},
    {137128, 71661, -9806, 1961, 9167, 8792, 11448, 1279, 5126}, {137128, 65639, -9806, -1961, 9167, 11448, 11474, 1165, 3816},
    {138302, 63583, -6676, -7445, 9167, 9152, 11474, 1693, 4214}, {140474, 62639, -884, -9961, 9167, 9152, 11474, 3723, 3683},
    {149926, 62639, 884, -9961, 11460, 9147, 11468, 389, 7304}, {152098, 63583, 6676, -7445, 11460, 4050, 11468, 392, 5614},
    {153272, 65639, 9806, -1961, 11460, 4050, 11468, 2243, 4673}, {153272, 71661, 9806, 1961, 11448, 4050, 11468, 5328, 2423},
    {152098, 73717, 6676, 7445, 11448, 4050, 11468, 4388, 731}, {149926, 74661, 884, 9961, 11448, 4050, 11468, 2649, 12},
    {156130, 63330, 0, 0, 11994, 11993, 11995, 7630, 1952}};
static const int32_t kBoraDoorPanel3[] = {
    -1, -2, 8792, -3, 9167, -4, 1208, -5, 9152, -6, -7, HATCH_END, 9799, 9147, 1234, -13, 1261, -10, -11, HATCH_END, 9152, -7, 9147, -8, -13, -9,
    -10, HATCH_END, -11, -12, 1261, -1, 8792, HATCH_END, 1261, 1239, 1234, HATCH_END, 8918, 8792, 9167};
static const CarfixStep kBoraDoorSteps4[] = {
    {140474, 74661, -884, 9961, 1206, 1210, 11474, 7905, 794}, {138302, 73717, -6676, 7445, 1206, 1210, 11474, 7049, 250},
    {137128, 71661, -9806, 1961, 1206, 1210, 11474, 5442, 834}, {137128, 65639, -9806, -1961, 1206, 1210, 11474, 986, 4255},
    {138302, 63583, -6676, -7445, 1206, 9152, 11474, 1693, 4214}, {140474, 62639, -884, -9961, 1206, 9152, 11474, 3723, 3683},
    {149926, 62639, 884, -9961, 11460, 9147, 11468, 389, 7304}, {152098, 63583, 6676, -7445, 12487, 4051, 12484, 375, 4400},
    {153272, 65639, 9806, -1961, 12487, 4051, 12484, 2145, 5406}, {153272, 71661, 9806, 1961, 11450, 4051, 11468, 1841, 2553},
    {152098, 73717, 6676, 7445, 11450, 4051, 11468, 4560, 705}, {149926, 74661, 884, 9961, 4051, 8795, 11450, 870, 2214},
    {136130, 62530, 0, 0, 1206, 9152, 11474, 5214, 8}, {156930, 63330, 0, 0, 11460, 9147, 11468, 9, 1745}};
static const int32_t kBoraDoorPanel4[] = {
    -12, -1, 1210, -2, 8792, -3, 1206, -4, -13, -5, -6, HATCH_END, -13, -6, 9152, -7, 9147, -8, -14, -9, -10, HATCH_END, 9799, 9147, 1234, -14, 8795,
    -10, -11, HATCH_END, 1210, 8795, -12, -11, HATCH_END, 1206, -13, 9169, 9152, HATCH_END, 8795, 1239, 1234};
static const CarfixRing kBoraDoorNear[] = {
    {0, 135, 0, 0}, {2, 135, 0, 0}, {2, -135, 0, 0}, {1, -135, 0, 0}};
static const CarfixRing kBoraDoorFar[] = {
    {0, 200, 0, 0}, {2, 200, 0, 0}, {2, -200, 0, 0}, {1, -200, 0, 0}};
static const CarfixHatch kBoraDoorLowHatch[] = {
    HATCH_LOD(1, 136030, 159800, 61630, 75670, 5982, 2, kBoraDoorNear, kBoraDoorSteps1, kBoraDoorPanel1),
    HATCH_LOD(2, 136330, 159800, 61930, 75600, 10874, 1, kBoraDoorFar, kBoraDoorSteps2, kBoraDoorPanel2),
    HATCH_LOD(3, 136530, 159800, 62130, 75600, 12063, 1, kBoraDoorFar, kBoraDoorSteps3, kBoraDoorPanel3),
    HATCH_LOD(4, 136530, 159800, 62130, 75600, 12421, 2, kBoraDoorFar, kBoraDoorSteps4, kBoraDoorPanel4)};
static const double kBoraDoorTopAt[] = {0.6, 0.55127, 0.20749, 0.21808, 0.20745}, kBoraDoorLowAt[] = {0.6, 0.55187, 0.20745, 0.21639, 0.20746};
static const CarfixOp kBoraDoor[] = {HATCH(FILE_TOP, "body", "body", "body_2", "black", kBoraDoorTopAt, kBoraDoorTopHatch),
                                     HATCH(FILE_LOWER, "body", "body", "body_2", "black", kBoraDoorLowAt, kBoraDoorLowHatch)};
#define CELL(from, to, u0, u1, v0, v1, cu, cv) \
  {from, to, {u0, u1, 0.0, 0.0}, {v0, v1}, {0.0, 0.0, 0.0}, {cu, cv, 0.0}, {0.0, 0.0, 0.0}, 0, NULL}
static const CarfixPiece kBoraFront[] = {CELL("misc", "caliper", 0.0, 0.045, 0.29, 0.32, 0.0176, 0.2798),
                                         CELL("misc", "misc", 0.07, 0.085, 0.39, 0.405, 0.0112, 0.3064)};
static const CarfixPiece kBoraRear[] = {CELL("misc", "caliper", 0.0, 0.045, 0.29, 0.32, 0.0176, 0.2798)};
static const CarfixOp kBoraLf[] = {SWATCHES(FILE_TOP, "caliperLF", "misc", kBoraFront)};
static const CarfixOp kBoraRf[] = {SWATCHES(FILE_TOP, "caliperRF", "misc", kBoraFront)};
static const CarfixOp kBoraLr[] = {SWATCHES(FILE_TOP, "caliperLR", "misc", kBoraRear)};
static const CarfixOp kBoraRr[] = {SWATCHES(FILE_TOP, "caliperRR", "misc", kBoraRear)};
#define MODEL(corner, had, made, ops) {"_caliper" corner "_lod0.carbin", had, made, ops, (int)(sizeof ops / sizeof ops[0])}
static const CarfixModel kBoraModels[] = {
    MODEL("lf", "b00c4198940c66048d082c572e993d203e6d7795bd2c8ea8e4343671db92499e", "36ac9ff1a5803f21b5f8b20cd0ef8e3ce24bc0424cafe8907b9f397dd8595d05", kBoraLf),
    MODEL("rf", "84a353cc25d4d481b1c10a2c8acbeef9ba1a5d717fe62da17653fe916772aafb", "90f1a350ba09f00899abfd9fcd4d62217ed57cd36c9122440e500699a17a6406", kBoraRf),
    MODEL("lr", "c91211ec4e3e534798f882eac2fc05b51b71ec229d70bd0a5a23876e91b5e881", "2f182f434495690c184780b853b74dbf034e6db8e695245000e0468cd058f015", kBoraLr),
    MODEL("rr", "e015f33223153da6b01b54965be5ca79bb73e85c2510e1f9fb69117e099af7ac", "0e2cd62516d72a8f2dee847aaf803922cd9d8b56e45445045d510b222e17a688", kBoraRr)};
#undef MODEL
static const CarfixSet kBoraDull[] = {{"caliper", "PaintScale", "0.650000"}};
static const CarfixSettings kBoraSettings[] = {
    {"shadersettings.xml", "c6f138836166d8c90c3b9cbd71bfbf700bebc3376b17271d71586357834d34b7", "5961993ce5de39152d162c95d13a6ee378dcc74a89247e572c93df9026d07c18", SETS(kBoraDull)}};
/* BUG_Veyron_09 (Disc 1), two pieces in `misc`, which on this car has a strong, broad highlight that comes on top of the picture
 * (SpecularAmount 1.1, SpecularPower 5; FM4's own values: 0.2, 20): in direct light they turned white.
 *  - The plate inside the center exhaust, a picture of its two dark pipes: into `matte`, which nothing else of this car has, at the 0.15
 *    `misc` has here and without a highlight; it keeps the picture. So it looks as it did in the shade, in any light.
 *  - The triangle ahead of each door mirror: at top detail (the body and the cockpit file's `a_pillar`) it read a light gray; the lower
 *    file has it on the dark gray that the mirrors' black plastic reads, in `matte_colors`. In that material and on that gray everywhere.
 * The exhaust's rim, its walls and the perforated plate round it stay. */
#define PLACED(to, x0, x1, y0, y1, z0, z1) \
  {NULL, to, {x0, x1, z0, z1}, {y0, y1}, {0.0, 0.0, 0.0}, {0.0, 0.0, 0.0}, {0.0, 0.0, 0.0}, 1, NULL}
static const CarfixPiece kVeyronTop[] = {
    CELL("misc", "matte_colors", 0.599, 0.6097, 0.006, 0.007, 0.635, 0.008),
    {"misc", "matte", {0.28, 0.37, 0.0, 0.0}, {0.90, 0.99}, {0.0, 0.0, 0.0}, {0.0, 0.0, 0.0}, {0.0, 0.0, 0.0}, 1, NULL}};
static const CarfixPiece kVeyronLow[] = {PLACED("matte_colors", 0.72, 0.795, 0.73, 0.845, -0.776, -0.586),
                                         PLACED("matte", 0.0, 0.072, 0.176, 0.297, 2.12, 2.132)};
static const CarfixPiece kVeyronCockpit[] = {CELL("misc", "matte_colors", 0.599, 0.6097, 0.006, 0.007, 0.635, 0.008)};
#undef PLACED
#undef CELL
static const CarfixOp kVeyron[] = {SWATCHES(FILE_TOP, "body", "misc", kVeyronTop), SORT(FILE_LOWER, "body", "misc", kVeyronLow),
                                   SWATCHES(FILE_COCKPIT, "a_pillar", "misc", kVeyronCockpit)};
static const CarfixSet kVeyronHole[] = {{"matte", "PaintScale", "0.150000"}, {"matte", "SpecularAmount", "0.000000"}};
static const CarfixSettings kVeyronSettings[] = {
    {"shadersettings.xml", "c5030c3800c9528de98148747e11b4b0c60722cd3f53f045730a3f58c0189f1d", "16d36d367c80a07f56f41470a2805a1a9d47ba1335543c85e6c54bcfcfbc1daa", SETS(kVeyronHole)}};
#undef SETS

/* VW_GolfR32_03 (Disc 2 pack 2), white brake calipers, blue on the real car, and brake discs that show the dashboard. The brakes, which exist at top detail only, read a
 * corner of the car's sheet that Turn 10 filled the wrong way round: the lower sheet, which no brake reads, has the brakes' pictures
 * there (the disc, its edge, a red and a blue cell), the top-detail sheet the cabin as seen from outside, and blank white where the blue
 * cell belongs. Both damaged sheets have it right. So the blue cell, the disc and its edge from the damaged top-detail sheet into the clean
 * one; brakes are `misc`, as before, and the models don't change. The disc goes in steps round its circle (center 146.5, 138.5, radius
 * 124.6 texels): one front bumper's black plastic reads the sheet just above it (x 193 to 207, y 7 to 14). */
static const int32_t kGolfR32Brakes[][4] = {{556, 60, 596, 100}, {108, 12, 188, 16},  {68, 16, 224, 40},
                                           {20, 40, 276, 236},  {68, 236, 224, 264}, {80, 276, 212, 300}};
static const CarfixSheet kGolfR32Sheets[] = {
    {"nodamage_lod0.xds", "165307a302b8cf7c3db4bbb05311d0a8058536fb92ef0b778156cd32978fd386", "damage_lod0.xds", "2ddbe3ec71a3bf90618d7630077db3a659ee3ccce841990f1d18af9339b10a32", "54b8c6668863cca8c44d8a8ee7317c677bfe1fc52b7dbf4c07187a6d56e5b8f6", kGolfR32Brakes,
     (int)(sizeof kGolfR32Brakes / sizeof kGolfR32Brakes[0]), 3}};

/* Each row: MediaName, package, zip (both "" for a Disc 1 car), the two model files' SHA-256s, the fixed files'. The
 * packages: Disc 2's packs 1-3 (4d5309100000000N), the downloaded packs 17, 25 and 38 (their content file names). */
static const CarfixRow kRows[] = {
    ROW("SEA_LeonCupra_07", "4d53091000000003", "Media/DLCZips/0003_pri_65.zip", "1f07f64322b0f4514609e3e3b304745cc34d71ef17c96b773513ec6575559b63",
        "10de9c977d434ba1dc972583cb2dbf0aa8cd92039a5c3811712ba454fa542e73",
        "ce8d1421abab3e782fb1f28440565bda1c9f2b39fd1434eed047a6e1c22a1faf", "", kLeon),
    ROW("CHE_Volt_11", "", "", "6681c2109d2165870927ee314a6be914a9ea9e3ad4fd7765829804b3992b8c1c",
        "08dd92eaccb6d2c843c1f2246927bf81586f7d0bd0294cea4be43f288bddb13f",
        "01c3b8aaaeb47dcca84840e3ba5aec8cb3fcb9cbd992d3bc9c06cdf6cd1cb3e3", "", kVolt),
    ROW("PEU_205T16_84", "D620E4F8AFFB94F47E8E307CDAF7DFAFB344C35C4D", "Media/DLCZips/38_pri_65.zip", "b8b70e1f764c71c03fe432aa248af09bfde02b338c96d1dbd1af883d72a00fa8",
        "bc79e30e0a6991028d13f51c9639fa56d5a6f0542862c0b4d7bc48456d7d1dec", "",
        "aa04bc6233a774e3e8aa032f906186eb25cf67fd882135d0d586b1a0bad272ba", kPeu205),
    ROW("ACU_NSX_05", "4d53091000000002", "Media/DLCZips/0002_pri_65.zip", "632ec11c78ec55dbe21d787dc9b7c5baced541d74841ce9d449011c3c201a8e6",
        "e83bc4732b3cb715089a6e997b09a9b4079013ae4f3600f79a12b689d184aac9", "",
        "d594472e1b6f010e2c6e27e65cc703fb56fee68343435c9db51d3f4f7626addd", kNsx),
    ROW("ACU_IntegraR_01", "4d53091000000002", "Media/DLCZips/0002_pri_65.zip", "5ab62c466429b361de9039ef0b5aa83efe51e25bed3958d7300201cc3fdce5d8",
        "2079a7c1ca3e0f9913bacb3d0c597f9da5d1ea42f49212bcc9990593bf2c030f",
        "2e8abc4c63c553d1fe18851f82027279fdadf0439023a386732b31e892e4f8f4",
        "b9e7cbd32c7933e60ea79a09908760a3aad2bfedb76337e789a05ba3594d0816", kIntegra),
    ROW("HON_IntegraR_00", "", "", "1c67d72b01c4901bde4e3cfe503085b57a97c28e6962ae3d12c9cf5567acd381",
        "4937dd1a7454381ce1bbb3654eb13608f798df04ca1f246cb70be6b396d13531", "ea098024d940ff7cd6039cb99f09d56a4190e32ecb725edddd55faa3596d16e8",
        "c699d7b1ce5595109e4057f832848b8a834318cf5ea2d9d4f5afcb54dbc647cc", kHonda),
    ROW("FOR_FocusSVT_03", "4d53091000000002", "Media/DLCZips/0002_pri_65.zip", "e5ba75c1cec111f12c378073d36f521b82498d9fbb8076f4fd77b78e90e9603e",
        "c3f75c55616f45c0215c4fdba719d28fdcfa7f0d9843fb23201945b96d6c71aa",
        "e048c41becd65257381a5b8bec79a4b7441d72d0718b450c3f9a14fd2309da42", "", kFocus),
    ROW("SUB_WRXSTi_04", "4d53091000000002", "Media/DLCZips/0002_pri_65.zip", "ddf610194761bec93cc40ace0589ac0f4712745ce43358a4b4194061cb4d4afd",
        "e0ec74b9155cbad20010dfea744dd5776ee256f5c97c12bb8c492cfe200f6ef8",
        "d623b9a5908a02288dfcc015d962c185ecd1e8c893a5963158d257e5d5d73746", "", kWrx),
    ROW("DOD_ChargerSRT8_06", "4d53091000000003", "Media/DLCZips/0003_pri_65.zip", "a25a243812507738791c6a542d1b26f70c9e263421e44143be49e2536a9ba982",
        "f07c5c0cbcf14bb8638c143af448d919e962db1c407e632d73562a3538a0c805",
        "4813e630f129c0ed8c79b36aebae38436482f2a48edddaffc4623b04f373727a", "", kCharger),
    ROW("MIN_CooperS_03", "4d53091000000002", "Media/DLCZips/0002_pri_65.zip", "65db45606347ea30c080afac3d39cb520eaf3411715264fbec3cffd922de256c",
        "c5cb71b2c9c2ef0aa733c215ba20e954f8e11ae75baad608e26f876f9fd3747b",
        "81c9038df2419e62b4ea50754175358c0cb0e4fc24d13ab5aba44d9499243417", "", kMini),
    ROW("HON_CRXsi_91", "4d53091000000001", "Media/DLCZips/0001_pri_65.zip", "618b79e45c6b93466e6f454e7f008c9578b1183fc11f56492eac607893ec5c3f",
        "5e73107db635973443b429e0a2b3b2bc0eb59f0d90c6b0b17c30fd4bf4da92ac",
        "9de390e28430bbe493d3e6704a47f489feb7ceb7f61f6a9cde8246a2ec54271d", "", kCrx),
    ROW("MAZ_Miata_94", "", "", "ace8f48bc233f754e2ff0e594f7e45d66360d2c9da5863eb662dbc3c804a1ee0",
        "1102bfa1dd6cb5ea3f2c0db14d477c4346fb58a21fe38b8a871965cd362283ed",
        "7443ac291aefdda4fb1feae2a93f6665de1ddd3b1f0bbf44d99e2e159059d6ee",
        "7c52badd2bc01269760fd33c99434af4367e49cc2d4653313ef2ea948c6480af", kMiata),
    ROW3("NIS_SkylineMinesR34_02", "4d53091000000002", "Media/DLCZips/0002_pri_65.zip",
         "185e9ea5bd86d59e4cd54508cd6166886638f90c12ad6d2ff389942530310f76",
         "c394448db5a5af8866d803c4d4f3c85ee21a48c680355448768f5bf466dcd04d",
         "4005ddba106ac264d37f96de325fb8047d7b36fd7bfa5ccda47050030e0cc883",
         "927dee1ff46c3e3ec4a8de59c4c910fb743d21f5c8404125daa8c4260af6153f", "",
         "113b97d17ed47bc0334ccba4d24f4d9172b6987f1be50aa6fdf1ad8d46bf9a43", kMinesR34),
    ROW("TOY_YarisS_08", "", "", "3af095f92979308ddd84fcf84616673aaed7644af40d3aeddc10caab4447d59c",
        "91fba81593e3859db9c24661c030363fb58d7d613810ccf8ea805b29022ea671",
        "2f568a6770b73be6eb02cac29e679bee520dd2ff103684f9e871f281fba0a14a",
        "55ae8b8b545977509fae83aebdfe32a394c920e152d96ec6bc7931f16f789a29", kYaris),
    ROW("MAZ_FamiliaMazdaspeed_01", "4d53091000000002", "Media/DLCZips/0002_pri_65.zip",
        "10ae23826a3f41ce4c74c757cf6154c4fed98d4c686bf9e4f4d186665f68cbed",
        "1857100c5ccd965f28c5307d8ddd15ec759ca0c6ad0f2e63e866eab553082953",
        "fb2b2f4ed7ddf4beda122a4450c8a75a9fba16b5687fe61c2c6b10cf94b3bef4",
        "f0168f7b9b565ca8527ef60268344401c621e1c3b7a8782eff9555ae349b960c", kFamilia),
    ROW("VW_SciroccoGT_09", "", "", "261022f3a1ba499c01f17120b61ae1165823e1f82d5c87384323fe16a1204f09",
        "96b2a9fd8d4d5ef9b991e19245291abd53be33bb2780fefad7c1c63395a4e081",
        "4924f78bc7ee57888513a8da88c38decb8033b2647207a8d2d62eaf22ac26869",
        "091d5ed67eb0349e531ddedf2fa768b7d5d8cbf9284b37fd2232430fa0cc0462", kScirocco),
    ROW("NIS_SkylineGTRVSpec_95", "", "", "d3779eb6eee660e29a76defc2b7fe6f8a4aabcba62a25344cce369bf65d8d2fc",
        "bea6d2cafdb156e7dde8a8f732e699740173855d2a14ce81a008494d22e1b611",
        "3f779aa33aa9fd5df343bcf24fae29fe9030a98b9944c6a35f03fed7e1a5aba4",
        "0a73d9bcc9d67ba86401bb107043b3b7e5a937c45568f1bc4d43598f2accd210", kSkylineR33),
    ROW("NIS_SilviaKs_94", "4d53091000000001", "Media/DLCZips/0001_pri_65.zip",
        "b4e011a28bd2ea4c14e0054029ccd89024411a84f030b2d0651e135286b13d7d",
        "81d1f11e70f226c3c4b5759e1c645fb0198bb9669d46ae1d0f79570779b8fd2e",
        "b228967fb7b43d4f5e84d01608e7d7798c1eefab8aa20e7cb0f231d2bcbd05cf",
        "a425668e0240bfcca27d94352121310317da2eb27301e7b98b5e2d00e5122ed2", kSilviaS14),
    ROW("NIS_SilviaK_92", "", "", "a7dc108975c70208f1badaa30b1caf6d789a09292c30de2ec765afa11952d166",
        "080eb75badfd28dd2162e157b4f1ae1fdba8a34de3520db93e8a020d7e9749e6",
        "9b07d585365d98051f79f401e77eeb6cb84053cf280532005d107989785c7c22",
        "87a48874d41af8cafc51590dc9c5a4053388cb3c25917f5fb82bca73201df940", kSilviaS13),
    ROW("VW_GolfGTi_06", "4d53091000000003", "Media/DLCZips/0003_pri_65.zip",
        "d934ab9770e8ed7c0e9826b24f1f53d067b4b4005ac58a1c969666b8dab4cb83",
        "db038628933ce40d82578a98991c7b4b6186be992139a07bd2cb26d138891616",
        "8eabb27d43e17a52c4586941de4eb8b8b66520c088de768d206bee236dedcf83",
        "14f24b9585c2d5dc50792b4d2af18b8b177842830d53a0af9dbfa4104287e658", kGolf),
    ROW("NIS_Skyline350GT_03", "4d53091000000002", "Media/DLCZips/0002_pri_65.zip",
        "6522ac4bd24a419282963435c6cfd983ecff4442ef01e1ca4e308d8f3d44e611",
        "38784f0c58e7728144f44608acb2bbd4b66ebc6dae37bb529cc58085dd30bde3",
        "92c9a4654f3549ce538e71c418bbeeca5315cdf2e2a58f6310cb2c08bbd0f833",
        "1598e5b4c98e21509a2982ab325061d306963b36c4bab16b38b7e692d7246072", kV35),
    ROW("INF_G35Coupe_03", "4d53091000000002", "Media/DLCZips/0002_pri_65.zip",
        "1864afbd25562d9096b992dabbfb1cdb0477dbffe1558048393acee4f11fd2df",
        "d160a16c31e8e739bff48b0f3517c62931142fdceae69573e61969ee7ffd25cf",
        "b7711410cfa831cdef7cb8c178f32c6be06c7702c11ad58c73e36d0e7a20dbad",
        "b79cf0b55bb26dc3c940afc9465384da43151cba32c1a8904734b1ff63b79d22", kG35),
    ROW("VW_SciroccoR_11", "7C0F4CA8637A2D21DADF8CFFD95FE4030DBC39994D", "Media/DLCZips/5c00_pri_65.zip",
        "bb012462a1914b79422306438097ed07a4a693e8268d6d790ee79cb6660eeb2c",
        "fa3869927a9911edf6061f0069abb168e08de29eeccc7d2745a3bee23eb9f344",
        "2651dfa33dc50c5d98bcc5eabe168f28c187ee4708ac514b724e572b61038bed",
        "391c7af0ad7a584699cab4bf3f509b39a6257ee1d36802df3136ad0a4bfd8020", kSciroccoR),
    ROW("SUZ_SX4_11", "", "", "bf649f905b86661534f819bbc65714880bbb4817421dfa6a8bb01f64264ab6fc",
        "bcddf9258595decdbb3b1633ccb6077eac2f7632a04e9d0bd65000cbc9380540",
        "9382735b9641beb86aff66fbb2bdd254d3ec9d94c05ee44a7e4a17a9227078f9",
        "5400022dce8b1f91c1c5cb4fa1ff0f269679bd45a4320f6fe2c552cb023b1301", kSx4),
    ROW("FER_360_99", "", "", "9f2b2dab8741bd69bf1587e36c72be92dc169b7a3e1a8ea9c80e7ac2c36abdb1",
        "c4520f7425f001dad813ff98fe65f2e2828eae8aac53223c22a5b007cba355ee",
        "664c695d458fba854ae4da5dba547bcc849020e7dd8a3c6d7383b4476eed291c", "cb040f1c00a113b25c2a815b27b17a03f3317eb714569706a1368b47b3032724", kModena),
    ROW3("FER_355Challenge_95", "4d53091000000001", "Media/DLCZips/0001_pri_65.zip",
         "bf56e741a9a57a14404b95aebdb2dfdc5fe92f51c91d9cce24e4b7876d93dc0f",
         "9845c561be2d55608a8744a79e27c8cde23b1f3927ea002848af5649e5a7ba6a",
         "8f520580d865603a7362a5f21068664e9b18c4baed3edfa188e92cb4dde762a0", "",
         "ab59fe00745db307e9fa14289d170cf07649757970cb1fe3ddc4a9a865da8aaf",
         "dce97e3b6267d8854dfc7e0d00cfd408072b970c7020d9a2db4b4ffc4c9514a9", kF355),
    ROW3("LAM_Murcielago_05", "4d53091000000002", "Media/DLCZips/0002_pri_65.zip",
         "a9b137aeae8bba1d7bbc8100c9d4b4ae65a4629048f5b4acdc38b61e48f05869",
         "8ed4e04f32c0aa993b7b35b28a34909d55c5162bb4b3ccb87a30fa312dfffa33",
         "99cf2841ad262229af04d3dcc46934e8f7ec8803d2f2474d46611a15c276c915", "", "",
         "f74f05bcd3624a6670fb1a58a16da7e0477e6d71ccaeef0d7e8b65719b54b54a", kMurcielago),
    ROW3S("FER_F50_95", "", "", "8ec61c964a3065a5b34835d92d11144bb21ef6576926815ed522f6b4ace96837",
          "0dcd5d9b7b8fb0b85afa9bb576933212ae8d51c90e0fbab79fa8c1cc53a95da9",
          "ea9abd89e4fca5e2449143b89b07b4c2aa791a42b199ceeeb6e95b69e9b10c43", "", "36e399490bd86a64a1e5d8a3dcc6d90dedb94743e72aa8859450a96fcb56e0a3", "590f96dfdef6b4ecbe02cabce92ead5a357afb5d61538aea945bf9d6c8781969", kF50, kF50Settings),
    ROW("MIT_FTO_98", "4d53091000000001", "Media/DLCZips/0001_pri_65.zip",
        "13804fc4c7dad8ac8caa6120ab420570238867d748ac8cc791dfe8429c704de1",
        "6c41b451387ff5141c0eb29549813596eed4976fd8f10a489fd779105e1799d3",
        "95b0357efb755e4ac413e3d213ddbc11aa755cc671c84fe257fb328de31c2398",
        "74c31a68fb95b2055d920c668cdb14883da700c9b9693f7141218ff38964f088", kFto),
    ROW3S("CHR_GTX_71", "D1DADAA63AB240414B1F622085D1F510E88B69664D", "Media/DLCZips/0017_pri_65.zip",
          "fb993a1f9decaed423e4c6b3a73d71bbd55c0ec9bd706d8bd8273d15de756ebc",
          "a2422eb2411951fc8583bd3d5764405b5f3d0c1a34c9992910659fa8d52c67ec",
          "c90555362f7e8fc14c848140b60de4801e7e7d5c605cfa4d1e5526b4a44dc320", "3765627b806b5d031a9017dd56b9b15ac7ad4a89db96fc8adfce0d597d60f59a", "579ee6148c766869d576fffdafe5f9bceefa72d0724cd553bbd86298711dd207", "e9ecfbb04052d8e7177264b89da14f3f0d396b86a8d1ea91c4f1d7c900f3dd36", kGtx, kGtxSettings),
    ROWMS("VW_BoraVR6_03", "4d53091000000002", "Media/DLCZips/0002_pri_65.zip",
          "dbcf62ece93123274b123aa1a8b53dd85af5af10fa8846eb3568a2c95f33fc55",
          "a916ba1372e99c3760f3bdf52990707ca77ac3461c955113ffd04b625349be6a", "eb7b4e40969d46522aa2a705cd755a595ea35355984dc9d9679cf990046a23f0",
          "a790547ec097570edd7188ee7cad12d304639c484d965a5b56afc121a7893ff1", kBoraDoor, kBoraModels, kBoraSettings),
    ROW3S("BUG_Veyron_09", "", "", "68fa632eec0600fa5a49d69d9258f13dce351f330c1234387fae18a0c90ab076",
          "bee205e299847fb44438e19ed07c4c07c04b4096b884fe381580bc572686f8ba",
          "5a7c17c61d264f4951b7d4560962c5927fb987ecea3770b5a1062f993b2b93e0", "df05e2cde23cc30b373fa80d38eca298cb3484887d6b3b14607d424ee9598820", "fc5f1d3b7545fe8d73daf822bcc249b82ce5b49a0675a8ad35a471c59e056eba", "13d00bab1e484511782c510d2335074ffe06e80faf8b6c0ce3c6d9db0ae1ca95", kVeyron, kVeyronSettings),
    ROWP("VW_GolfR32_03", "4d53091000000002", "Media/DLCZips/0002_pri_65.zip",
         "a770100850ab0c3ce775e57a102ab2e0c252db5ed02fe0b74dd6aec83e8270ce",
         "204e4c6b6290b652f58c218836a8351fd0ab08d2694e791eb8a85a6e091eabb5", kGolfR32Sheets),
};
#define N_ROWS ((int)(sizeof kRows / sizeof kRows[0]))

/* ---------------------------------------------------------------------------------------------------------------
 * Reading */

typedef struct {
  const uint8_t* d;
  size_t n, p;
  int bad;
} Rd;

static uint32_t rd_u32(Rd* r) {
  uint32_t v;
  if (r->bad || r->p > r->n || r->n - r->p < 4) {
    r->bad = 1;
    return 0;
  }
  v = ((uint32_t)r->d[r->p] << 24) | ((uint32_t)r->d[r->p + 1] << 16) | ((uint32_t)r->d[r->p + 2] << 8) | r->d[r->p + 3];
  r->p += 4;
  return v;
}

static uint8_t rd_u8(Rd* r) {
  if (r->bad || r->p >= r->n) {
    r->bad = 1;
    return 0;
  }
  return r->d[r->p++];
}

static void rd_skip(Rd* r, uint64_t k) {
  if (r->bad || r->p > r->n || k > (uint64_t)(r->n - r->p)) {
    r->bad = 1;
    return;
  }
  r->p += (size_t)k;
}

static uint32_t be32(const uint8_t* p) {
  return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

typedef struct {
  size_t start, end; /* the whole pool record */
  uint32_t version, count, stride;
  size_t data; /* its vertex bytes */
} Pool;

typedef struct {
  size_t start, end;
  size_t uvx;                  /* the 32 UV-transform bytes */
  size_t mat;                  /* the material's bytes */
  uint32_t mat_len;
  int32_t lod;
  size_t ib;                   /* the index buffer record's start */
  uint32_t ib_version;
  int32_t ib_count, ib_size;
  size_t ib_data;
  size_t tail;                 /* the 4 bytes after the index buffer */
} Sub;

#define MAX_SUBS 512

typedef struct {
  size_t start, end;
  size_t name;                 /* the name's length byte */
  uint8_t name_len;
  Pool pool_lod, pool_lod0, aux_lod, aux_lod0;
  size_t subs_count_at;        /* the u32 subsection count */
  int n_subs;
  Sub subs[MAX_SUBS];
  size_t after_pool_lod0;      /* the u32 after the LOD0 pool */
  uint8_t flag;
} Part;

static void read_pool(Rd* r, Pool* p) {
  p->start = r->p;
  p->version = rd_u32(r);
  p->count = rd_u32(r);
  p->stride = rd_u32(r);
  if (p->version >= 3) {
    if (rd_u32(r)) rd_skip(r, 4);
  }
  p->data = r->p;
  rd_skip(r, (uint64_t)p->count * p->stride);
  p->end = r->p;
}

static void read_part(Rd* r, Part* p) {
  uint32_t n16, m2, ns;
  int i;
  p->start = r->p;
  if (rd_u32(r) != 5) r->bad = 1;
  rd_skip(r, 36 + 28);
  n16 = rd_u32(r);
  rd_skip(r, (uint64_t)16 * n16);
  rd_skip(r, 4);
  m2 = rd_u32(r);
  rd_skip(r, (uint64_t)2 * m2);
  rd_skip(r, 12);
  p->name = r->p;
  p->name_len = rd_u8(r);
  rd_skip(r, p->name_len);
  read_pool(r, &p->pool_lod);
  rd_skip(r, 4);
  p->subs_count_at = r->p;
  ns = rd_u32(r);
  if (ns > MAX_SUBS) {
    r->bad = 1;
    return;
  }
  p->n_subs = (int)ns;
  for (i = 0; i < p->n_subs && !r->bad; ++i) {
    Sub* s = &p->subs[i];
    s->start = r->p;
    rd_skip(r, 5);
    s->uvx = r->p;
    rd_skip(r, 32 + 36);
    s->mat_len = rd_u32(r);
    if (s->mat_len > 256) r->bad = 1;
    s->mat = r->p;
    rd_skip(r, s->mat_len);
    s->lod = (int32_t)rd_u32(r);
    rd_skip(r, 4 + 24 + 32);
    s->ib = r->p;
    s->ib_version = rd_u32(r);
    if (s->ib_version >= 4) rd_skip(r, 4);
    s->ib_count = (int32_t)rd_u32(r);
    s->ib_size = (int32_t)rd_u32(r);
    if (s->ib_count < 0 || (s->ib_size != 2 && s->ib_size != 4)) r->bad = 1;
    s->ib_data = r->p;
    rd_skip(r, (uint64_t)(uint32_t)s->ib_count * (uint32_t)s->ib_size);
    s->tail = r->p;
    rd_skip(r, 4);
    s->end = r->p;
  }
  read_pool(r, &p->pool_lod0);
  p->after_pool_lod0 = r->p;
  rd_skip(r, 4);
  p->flag = rd_u8(r);
  read_pool(r, &p->aux_lod);
  read_pool(r, &p->aux_lod0);
  p->end = r->p;
}

#define BODY_HEAD 0x154
#define BRAKE_HEAD 4
#define TRAILER 24
#define POINT_SIZE 0x8C
#define POINT_PLACE 56 /* the place's offset in an exhaust point: after u32, i32 and three rows of the matrix */
#define MAX_PARTS 1024
#define MAX_LISTS 64

typedef struct {
  const uint8_t* d;
  size_t n;
  size_t points_at;            /* the exhaust points, n_points of POINT_SIZE bytes */
  uint32_t n_points;
  size_t lists_k_at;           /* the u32 k */
  uint32_t k;
  size_t lists_at[MAX_LISTS];  /* each list's u32 length */
  uint32_t list_len[MAX_LISTS];
  size_t d_at;                 /* the u32 d after the lists */
  int n_parts;
  Part* parts;                 /* n_parts */
  size_t trailer;
} Model;

static int read_model(const uint8_t* d, size_t n, Model* m, char* err, size_t err_size) {
  Rd r;
  uint32_t ver, n1, i, np;
  memset(m, 0, sizeof *m);
  m->d = d;
  m->n = n;
  r.d = d;
  r.n = n;
  r.p = 0;
  r.bad = 0;
  if (n < BODY_HEAD + 4 || (be32(d) != 2 && be32(d) != 1)) {
    snprintf(err, err_size, "not an FM4 body or brake model");
    return -1;
  }
  r.p = be32(d) == 2 ? BODY_HEAD : BRAKE_HEAD;
  ver = rd_u32(&r);
  if (ver != 0x10) {
    snprintf(err, err_size, "model version %#x", (unsigned)ver);
    return -1;
  }
  rd_skip(&r, 8);
  n1 = rd_u32(&r);
  rd_skip(&r, 4);
  m->points_at = r.p;
  m->n_points = n1;
  rd_skip(&r, (uint64_t)POINT_SIZE * n1 + 0x340);
  m->lists_k_at = r.p;
  m->k = rd_u32(&r);
  if (m->k == 0 || 2 * m->k > MAX_LISTS) {
    snprintf(err, err_size, "%u draw-list LODs", (unsigned)m->k);
    return -1;
  }
  for (i = 0; i < 2 * m->k && !r.bad; ++i) {
    m->lists_at[i] = r.p;
    m->list_len[i] = rd_u32(&r);
    rd_skip(&r, (uint64_t)4 * m->list_len[i]);
  }
  m->d_at = r.p;
  rd_skip(&r, 4);
  np = rd_u32(&r);
  if (r.bad || np > MAX_PARTS) {
    snprintf(err, err_size, "a damaged model header");
    return -1;
  }
  m->parts = (Part*)calloc(np ? np : 1, sizeof(Part));
  if (!m->parts) {
    snprintf(err, err_size, "out of memory");
    return -1;
  }
  m->n_parts = (int)np;
  for (i = 0; i < np && !r.bad; ++i) read_part(&r, &m->parts[i]);
  m->trailer = r.p;
  rd_skip(&r, TRAILER);
  if (r.bad || r.p != n) {
    snprintf(err, err_size, "the model does not read to its end");
    free(m->parts);
    m->parts = NULL;
    return -1;
  }
  return 0;
}

static int name_is(const Model* m, const Part* p, const char* name) {
  return name && p->name_len == strlen(name) && memcmp(m->d + p->name + 1, name, p->name_len) == 0;
}

static int find_part(const Model* m, const char* name) {
  int i;
  for (i = 0; i < m->n_parts; ++i) {
    if (name_is(m, &m->parts[i], name)) return i;
  }
  return -1;
}

/* ---------------------------------------------------------------------------------------------------------------
 * Writing */

typedef struct {
  uint8_t* d;
  size_t cap, n;
  int bad;
} Wr;

static void put(Wr* w, const void* src, size_t k) {
  if (w->bad || k > w->cap - w->n) {
    w->bad = 1;
    return;
  }
  if (k) memcpy(w->d + w->n, src, k);
  w->n += k;
}

static void put_u32(Wr* w, uint32_t v) {
  uint8_t b[4];
  b[0] = (uint8_t)(v >> 24);
  b[1] = (uint8_t)(v >> 16);
  b[2] = (uint8_t)(v >> 8);
  b[3] = (uint8_t)v;
  put(w, b, 4);
}

static void put_f32(Wr* w, float f) {
  uint32_t v;
  memcpy(&v, &f, 4);
  put_u32(w, v);
}

static int cmp_double(const void* a, const void* b) {
  const double x = *(const double*)a, y = *(const double*)b;
  return (x > y) - (x < y);
}

static float f32_at(const uint8_t* p) {
  uint32_t v = be32(p);
  float f;
  memcpy(&f, &v, 4);
  return f;
}

static double median(double* v, size_t n) {
  qsort(v, n, sizeof(double), cmp_double);
  if (n & 1) return v[n / 2];
  return (v[n / 2 - 1] + v[n / 2]) / 2;
}

/* The median UV0 (as stored) of part p's first LOD0 subsection of `material`: 0 and (u, v); 1 if p has none; -1 on a
 * fault. */
static int part_point_uv(const Model* m, const Part* p, const uint8_t* mat, uint32_t mat_len, double* u, double* v) {
  int i;
  for (i = 0; i < p->n_subs; ++i) {
    const Sub* s = &p->subs[i];
    double t0, t1, t2, t3, *us, *vs;
    uint8_t* seen;
    size_t k, nv = 0;
    if (s->lod != 0 || s->mat_len != mat_len || memcmp(m->d + s->mat, mat, mat_len) != 0) continue;
    t0 = f32_at(m->d + s->uvx);
    t1 = f32_at(m->d + s->uvx + 4);
    t2 = f32_at(m->d + s->uvx + 8);
    t3 = f32_at(m->d + s->uvx + 12);
    if (!p->pool_lod0.count || p->pool_lod0.stride != 32) return -1;
    seen = (uint8_t*)calloc(p->pool_lod0.count, 1);
    us = (double*)malloc(sizeof(double) * p->pool_lod0.count);
    vs = (double*)malloc(sizeof(double) * p->pool_lod0.count);
    if (!seen || !us || !vs) {
      free(seen);
      free(us);
      free(vs);
      return -1;
    }
    for (k = 0; k < (size_t)s->ib_count; ++k) {
      const uint8_t* q = m->d + s->ib_data + k * (size_t)s->ib_size;
      uint32_t idx = s->ib_size == 2 ? ((uint32_t)q[0] << 8 | q[1]) : be32(q);
      const uint8_t* vx;
      if (idx == 0xFFFFu || idx == 0x00FFFFFFu) continue; /* the reference skips both restart values */
      if (idx >= p->pool_lod0.count) {
        free(seen);
        free(us);
        free(vs);
        return -1;
      }
      if (seen[idx]) continue;
      seen[idx] = 1;
      vx = m->d + p->pool_lod0.data + (size_t)idx * 32;
      us[nv] = t0 + (double)((uint32_t)vx[8] << 8 | vx[9]) / 65535.0 * t1;
      vs[nv] = t2 + (double)((uint32_t)vx[10] << 8 | vx[11]) / 65535.0 * t3;
      ++nv;
    }
    if (nv) {
      *u = median(us, nv);
      *v = median(vs, nv);
    }
    free(seen);
    free(us);
    free(vs);
    return nv ? 0 : -1;
  }
  return 1;
}

/* The UV point for a material: the named part's subsection, else the first part (file order) that has one. */
static int point_uv(const Model* m, int named, const uint8_t* mat, uint32_t mat_len, double* u, double* v) {
  int i, rc = part_point_uv(m, &m->parts[named], mat, mat_len, u, v);
  for (i = 0; rc == 1 && i < m->n_parts; ++i) {
    if (i != named) rc = part_point_uv(m, &m->parts[i], mat, mat_len, u, v);
  }
  return rc;
}

/* A new part's subsection, for the draw lists. */
typedef struct {
  const uint8_t* mat;
  uint32_t mat_len;
  int32_t lod;
  int part, sub; /* the new part's index among the new parts (a part of the file: its index - the file's part count), the
                    subsection's index in it */
} NewSub;

#define MAX_NEW_SUBS (MAX_SUBS * 4)

static int add_new_sub(NewSub* ns, int* n, const uint8_t* mat, uint32_t mat_len, int32_t lod, int part, int sub,
                       char* err, size_t err_size) {
  if (*n >= MAX_NEW_SUBS) {
    snprintf(err, err_size, "too many subsections");
    return -1;
  }
  ns[*n].mat = mat;
  ns[*n].mat_len = mat_len;
  ns[*n].lod = lod;
  ns[*n].part = part;
  ns[*n].sub = sub;
  ++*n;
  return 0;
}

/* FM4CARFIX_LOD1_TO_LOD0: the lower-detail part src as a top-detail part, written to w. */
static int write_lod1_part(Wr* w, const Model* lo, const Part* src, const Model* top, int uvp, int new_index,
                           NewSub* ns, int* n_ns, char* err, size_t err_size) {
  const uint8_t* d = lo->d;
  int i, n = 0, j = 0;
  if (src->flag) {
    snprintf(err, err_size, "a part with a damage stream is not handled");
    return -1;
  }
  /* version .. name: as it is */
  put(w, d + src->start, src->name + 1 + src->name_len - src->start);
  /* LOD1-5 pool: the source's (empty) LOD0 pool record */
  put(w, d + src->pool_lod0.start, src->pool_lod0.end - src->pool_lod0.start);
  /* the u32 before the subsection count */
  put(w, d + src->subs_count_at - 4, 4);
  for (i = 0; i < src->n_subs; ++i) n += src->subs[i].lod == 1;
  put_u32(w, (uint32_t)n);
  for (i = 0; i < src->n_subs; ++i) {
    const Sub* s = &src->subs[i];
    double u = 0, v = 0;
    int32_t k;
    if (s->lod != 1) continue;
    if (point_uv(top, uvp, d + s->mat, s->mat_len, &u, &v) != 0) {
      snprintf(err, err_size, "no %.*s subsection to take the UVs from", (int)s->mat_len, (const char*)(d + s->mat));
      return -1;
    }
    if (s->ib_version >= 4) {
      snprintf(err, err_size, "an index buffer of version %u", (unsigned)s->ib_version);
      return -1;
    }
    put(w, d + s->start, 5);
    put_f32(w, (float)u);
    put_f32(w, 0.0f);
    put_f32(w, (float)v);
    put_f32(w, 0.0f);
    put(w, d + s->uvx + 16, 16 + 36 + 4 + s->mat_len); /* the rest of the UV transforms .. the material */
    put_u32(w, 0);                                       /* LOD 0 */
    put(w, d + s->mat + s->mat_len + 4, 4 + 24 + 32);    /* primitive .. the 32 bytes */
    put_u32(w, s->ib_version);
    put_u32(w, (uint32_t)s->ib_count);
    put_u32(w, 4);
    for (k = 0; k < s->ib_count; ++k) {
      const uint8_t* q = d + s->ib_data + (size_t)k * (size_t)s->ib_size;
      uint32_t idx = s->ib_size == 2 ? ((uint32_t)q[0] << 8 | q[1]) : be32(q);
      put_u32(w, idx == 0xFFFFu ? 0x00FFFFFFu : idx);
    }
    put(w, d + s->tail, 4);
    if (add_new_sub(ns, n_ns, d + s->mat, s->mat_len, 0, new_index, j++, err, err_size) != 0) return -1;
  }
  /* LOD0 pool: the source's LOD1-5 pool; then its u32, flag, and both per-vertex pools as the source's empty LOD0 one */
  put(w, d + src->pool_lod.start, src->pool_lod.end - src->pool_lod.start);
  put(w, d + src->after_pool_lod0, 5);
  put(w, d + src->aux_lod0.start, src->aux_lod0.end - src->aux_lod0.start);
  put(w, d + src->aux_lod0.start, src->aux_lod0.end - src->aux_lod0.start);
  return w->bad ? -1 : 0;
}

/* FM4CARFIX_COPY_MOVE: part src of m as a new part `name`, its offset moved by other's `to` offset minus `from`'s. */
static int write_moved_part(Wr* w, const Model* m, const Part* src, const char* name, const Model* other,
                            const Part* from, const Part* to, int new_index, NewSub* ns, int* n_ns, char* err,
                            size_t err_size) {
  const uint8_t* d = m->d;
  const uint8_t len = (uint8_t)strlen(name);
  int k;
  put(w, d + src->start, 4);
  for (k = 0; k < 3; ++k) {
    const double f = f32_at(d + src->start + 4 + 4 * k);
    const double a = f32_at(other->d + from->start + 4 + 4 * k);
    const double b = f32_at(other->d + to->start + 4 + 4 * k);
    put_f32(w, (float)(f + (b - a)));
  }
  put(w, d + src->start + 16, src->name - (src->start + 16));
  put(w, &len, 1);
  put(w, name, len);
  put(w, d + src->name + 1 + src->name_len, src->end - (src->name + 1 + src->name_len));
  for (k = 0; k < src->n_subs; ++k) {
    const Sub* s = &src->subs[k];
    if (add_new_sub(ns, n_ns, d + s->mat, s->mat_len, s->lod, new_index, k, err, err_size) != 0) return -1;
  }
  return w->bad ? -1 : 0;
}

/* Python's max(-32767, min(32767, int(round(v * 32767.0)))): round half to even is nearbyint in the default mode. */
static int16_t tip_s16(double v) {
  double r = nearbyint(v * 32767.0);
  if (r > 32767.0) r = 32767.0;
  if (r < -32767.0) r = -32767.0;
  return (int16_t)r;
}

static int mat_is(const Model* m, const Sub* s, const char* name) {
  return name && s->mat_len == strlen(name) && memcmp(m->d + s->mat, name, s->mat_len) == 0;
}

/* FM4CARFIX_TIP: part src of m (file `top`: its LOD0 pool, else its LOD1-5 pool) as a new part `op->b`, written to w. */
static int write_tip_part(Wr* w, const Model* m, const Part* src, int top, const CarfixOp* op, int new_index,
                          NewSub* ns, int* n_ns, char* err, size_t err_size) {
  const uint8_t* d = m->d;
  const Pool* pool = top ? &src->pool_lod0 : &src->pool_lod;
  const double* t = op->tip;
  const uint8_t len = (uint8_t)strlen(op->b);
  const uint8_t* fl = d + src->start + 4;
  double off[3], hb[3], hm, lo[3], hi[3], half[3], hm2;
  float cen[3], halff[3];
  double* pos = NULL;
  uint8_t* tip = NULL;
  size_t i, base;
  int k, s, rc = -1;
  if (!pool->count || pool->stride != 32) {
    snprintf(err, err_size, "%s has no 32-byte vertex pool for this file", op->a);
    return -1;
  }
  pos = (double*)malloc(sizeof(double) * 3 * pool->count);
  tip = (uint8_t*)calloc(pool->count, 1);
  if (!pos || !tip) {
    snprintf(err, err_size, "out of memory");
    goto out;
  }
  for (k = 0; k < 3; ++k) {
    off[k] = f32_at(fl + 4 * k);
    hb[k] = f32_at(fl + 24 + 4 * k);
  }
  hm = sqrt(hb[0] * hb[0] + hb[1] * hb[1] + hb[2] * hb[2]);
  for (i = 0; i < pool->count; ++i) {
    const uint8_t* q = d + pool->data + i * 32;
    const double sc = (double)(int16_t)(q[6] << 8 | q[7]) * hm / (32767.0 * 32767.0);
    for (k = 0; k < 3; ++k) pos[3 * i + k] = off[k] + (double)(int16_t)(q[2 * k] << 8 | q[2 * k + 1]) * sc;
  }
  for (s = 0; s < src->n_subs; ++s) {
    const Sub* sub = &src->subs[s];
    int32_t j;
    if ((sub->lod == 0) != top || !(mat_is(m, sub, op->c) || mat_is(m, sub, op->d))) continue;
    for (j = 0; j < sub->ib_count; ++j) {
      const uint8_t* q = d + sub->ib_data + (size_t)j * (size_t)sub->ib_size;
      const uint32_t idx = sub->ib_size == 2 ? ((uint32_t)q[0] << 8 | q[1]) : be32(q);
      if (idx < pool->count && pos[3 * idx + 2] >= t[7]) tip[idx] = 1;
    }
  }
  for (i = 0; i < pool->count; ++i) {
    if (!tip[i]) continue;
    for (k = 0; k < 3; ++k) pos[3 * i + k] = t[3 + k] + t[6] * (pos[3 * i + k] - t[k]);
  }
  for (k = 0; k < 3; ++k) {
    lo[k] = hi[k] = pos[k];
    for (i = 1; i < pool->count; ++i) {
      if (pos[3 * i + k] < lo[k]) lo[k] = pos[3 * i + k];
      if (pos[3 * i + k] > hi[k]) hi[k] = pos[3 * i + k];
    }
    cen[k] = (float)((lo[k] + hi[k]) / 2);
    halff[k] = (float)(hi[k] - (double)cen[k]);
    half[k] = halff[k];
  }
  hm2 = sqrt(half[0] * half[0] + half[1] * half[1] + half[2] * half[2]);
  /* the part: version, the new center / box, the bytes up to the name, the new name, the rest */
  put(w, d + src->start, 4);
  for (k = 0; k < 3; ++k) put_f32(w, cen[k]);
  for (k = 0; k < 3; ++k) put_f32(w, -halff[k]);
  for (k = 0; k < 3; ++k) put_f32(w, halff[k]);
  put(w, d + src->start + 40, src->name - (src->start + 40));
  put(w, &len, 1);
  put(w, op->b, len);
  base = w->n;
  put(w, d + src->name + 1 + src->name_len, src->end - (src->name + 1 + src->name_len));
  if (w->bad) {
    snprintf(err, err_size, "the new parts do not fit");
    goto out;
  }
  base += pool->data - (src->name + 1 + src->name_len);
  for (i = 0; i < pool->count; ++i) {
    double loc[3], ln;
    int16_t e[4] = {0, 0, 0, 0};
    uint8_t* o = w->d + base + i * 32;
    for (k = 0; k < 3; ++k) loc[k] = pos[3 * i + k] - (double)cen[k];
    ln = sqrt(loc[0] * loc[0] + loc[1] * loc[1] + loc[2] * loc[2]);
    if (ln > 0) {
      const double f = ln / hm2;
      e[0] = tip_s16(loc[0] / ln);
      e[1] = tip_s16(loc[1] / ln);
      e[2] = tip_s16(loc[2] / ln);
      e[3] = tip_s16(f < 1.0 ? f : 1.0);
    }
    for (k = 0; k < 4; ++k) {
      o[2 * k] = (uint8_t)((uint16_t)e[k] >> 8);
      o[2 * k + 1] = (uint8_t)e[k];
    }
  }
  for (s = 0; s < src->n_subs; ++s) {
    const Sub* sub = &src->subs[s];
    if (add_new_sub(ns, n_ns, d + sub->mat, sub->mat_len, sub->lod, new_index, s, err, err_size) != 0) goto out;
  }
  rc = 0;
out:
  free(pos);
  free(tip);
  return rc;
}

static int16_t neg16(const uint8_t* q) {
  const int v = (int16_t)((uint16_t)q[0] << 8 | q[1]);
  return (int16_t)(v < -32767 ? 32767 : -v);
}

static void set16(uint8_t* q, int16_t v) {
  q[0] = (uint8_t)((uint16_t)v >> 8);
  q[1] = (uint8_t)v;
}

/* A written vertex pool mirrored in place: position x, the frame's quaternion, the baked shade's x term. */
static void mirror_vertices(uint8_t* v, uint32_t count) {
  uint32_t i;
  for (i = 0; i < count; ++i, v += 32) {
    uint8_t q[8];
    set16(v, neg16(v));
    memcpy(q, v + 16, 8);
    memcpy(v + 16, q + 2, 2);
    memcpy(v + 18, q, 2);
    set16(v + 20, neg16(q + 6));
    set16(v + 22, neg16(q + 4));
    set16(v + 30, neg16(v + 30));
  }
}

/* A written damage stream mirrored in place: the word's low 11 bits (x, signed) negated. */
static void mirror_damage(uint8_t* v, uint32_t count) {
  uint32_t i;
  for (i = 0; i < count; ++i, v += 4) {
    const uint32_t w = be32(v);
    int x = (int)(w & 0x7FFu);
    uint32_t o;
    if (x & 0x400) x -= 0x800;
    x = x < -1023 ? 1023 : -x;
    o = (w & ~0x7FFu) | ((uint32_t)x & 0x7FFu);
    v[0] = (uint8_t)(o >> 24);
    v[1] = (uint8_t)(o >> 16);
    v[2] = (uint8_t)(o >> 8);
    v[3] = (uint8_t)o;
  }
}

/* FM4CARFIX_PLACE / FM4CARFIX_MIRROR: part src of m as a new part `op->b`, (mirrored and) moved, written to w. */
static int write_placed_part(Wr* w, const Model* m, const Part* src, const CarfixOp* op, int new_index, NewSub* ns,
                             int* n_ns, char* err, size_t err_size) {
  const uint8_t* d = m->d;
  const int mir = op->kind == FM4CARFIX_MIRROR;
  const uint8_t len = (uint8_t)strlen(op->b);
  const uint8_t* fl = d + src->start + 4;
  const Pool* vp[2];
  const Pool* dp[2];
  size_t at = src->name + 1 + src->name_len, base;
  int k, s;
  vp[0] = &src->pool_lod;
  vp[1] = &src->pool_lod0;
  dp[0] = &src->aux_lod;
  dp[1] = &src->aux_lod0;
  if (mir) {
    int bad = fabs((double)f32_at(fl + 12) + (double)f32_at(fl + 24)) > 1e-5; /* the box's x: -h .. h */
    for (k = 0; k < 2; ++k) bad |= (vp[k]->count && vp[k]->stride != 32) || (dp[k]->count && dp[k]->stride != 4);
    for (s = 0; s < src->n_subs; ++s) {
      const Sub* sub = &src->subs[s];
      bad |= be32(d + sub->mat + sub->mat_len + 4) != 6; /* triangle strips */
    }
    if (bad) {
      snprintf(err, err_size, "%s is not of a shape the mirror handles", op->a);
      return -1;
    }
  }
  put(w, d + src->start, 4);
  for (k = 0; k < 3; ++k) {
    const double f = f32_at(fl + 4 * k);
    put_f32(w, (float)((mir && k == 0 ? -f : f) + op->tip[k]));
  }
  put(w, d + src->start + 16, 24 + 4); /* the box, the first of the 28 bytes' floats */
  if (mir)
    put_f32(w, -f32_at(d + src->start + 44)); /* the vertices' mean x */
  else
    put(w, d + src->start + 44, 4);
  put(w, d + src->start + 48, src->name - (src->start + 48));
  put(w, &len, 1);
  put(w, op->b, len);
  base = w->n;
  put(w, d + at, src->pool_lod.end - at);
  if (mir && !w->bad) mirror_vertices(w->d + base + (src->pool_lod.data - at), src->pool_lod.count);
  at = src->pool_lod.end;
  for (s = 0; mir && s < src->n_subs; ++s) {
    const Sub* sub = &src->subs[s];
    const uint32_t restart = sub->ib_size == 2 ? 0xFFFFu : 0x00FFFFFFu;
    const size_t z = (size_t)sub->ib_size;
    int32_t j, runs = 0;
    int pass, fresh;
    for (pass = 0; pass < 2; ++pass) {
      if (pass == 1) {
        put(w, d + at, sub->ib_data - 8 - at);
        put_u32(w, (uint32_t)(sub->ib_count + runs));
        put_u32(w, (uint32_t)sub->ib_size);
      }
      for (j = 0, fresh = 1; j < sub->ib_count; ++j) {
        const uint8_t* q = d + sub->ib_data + (size_t)j * z;
        const uint32_t idx = z == 2 ? ((uint32_t)q[0] << 8 | q[1]) : be32(q);
        const int first = fresh && idx != restart;
        fresh = idx == restart;
        if (pass == 0) {
          runs += first;
        } else {
          if (first) put(w, q, z);
          put(w, q, z);
        }
      }
    }
    at = sub->tail;
  }
  base = w->n;
  put(w, d + at, src->end - at);
  if (w->bad) {
    snprintf(err, err_size, "the new parts do not fit");
    return -1;
  }
  if (mir) {
    mirror_vertices(w->d + base + (src->pool_lod0.data - at), src->pool_lod0.count);
    for (k = 0; k < 2; ++k) mirror_damage(w->d + base + (dp[k]->data - at), dp[k]->count);
  }
  for (s = 0; s < src->n_subs; ++s) {
    const Sub* sub = &src->subs[s];
    if (add_new_sub(ns, n_ns, d + sub->mat, sub->mat_len, sub->lod, new_index, s, err, err_size) != 0) return -1;
  }
  return 0;
}

/* A subsection's index k; *restart: whether it is a strip restart. */
static uint32_t sub_index(const Model* m, const Sub* s, int32_t k, int* restart) {
  const uint8_t* q = m->d + s->ib_data + (size_t)k * (size_t)s->ib_size;
  const uint32_t idx = s->ib_size == 2 ? ((uint32_t)q[0] << 8 | q[1]) : be32(q);
  *restart = idx == (s->ib_size == 2 ? 0xFFFFu : 0x00FFFFFFu);
  return idx;
}

/* FM4CARFIX_STRIPS / FM4CARFIX_PATCH: which strips of subsection s of part p read the sheet left of `limit`, or, with a
 * box (u0, u1, v0, v1), inside it: pick (ib_count bytes) gets 1 for their indices, 0 for the others'. The number of such
 * strips and of the others; -1 on a fault (a strip on both sides, a shape it does not handle). */
static int pick_strips(const Model* m, const Part* p, const Sub* s, double limit, const double* box, uint8_t* pick,
                       int* n_pick, int* n_rest) {
  const Pool* pool = s->lod == 0 ? &p->pool_lod0 : &p->pool_lod;
  const double t0 = f32_at(m->d + s->uvx), t1 = f32_at(m->d + s->uvx + 4);
  const double t2 = f32_at(m->d + s->uvx + 8), t3 = f32_at(m->d + s->uvx + 12);
  int32_t k = 0;
  *n_pick = *n_rest = 0;
  if (pool->stride != 32 || s->ib_version >= 4 || be32(m->d + s->mat + s->mat_len + 4) != 6) return -1;
  while (k < s->ib_count) {
    int32_t e, j;
    int stop = 0, left = 0;
    for (e = k; e < s->ib_count; ++e) {
      const uint32_t idx = sub_index(m, s, e, &stop);
      const uint8_t* vx;
      double u, v;
      if (stop) break;
      if (idx >= pool->count) return -1;
      vx = m->d + pool->data + (size_t)idx * 32;
      u = t0 + (double)((uint32_t)vx[8] << 8 | vx[9]) / 65535.0 * t1;
      v = t2 + (double)((uint32_t)vx[10] << 8 | vx[11]) / 65535.0 * t3;
      left += box ? u >= box[0] && u <= box[1] && v >= box[2] && v <= box[3] : u < limit;
    }
    if (left && left != e - k) return -1;
    if (left)
      ++*n_pick;
    else if (e > k)
      ++*n_rest;
    for (j = k; j < e; ++j) pick[j] = left != 0;
    k = e + 1;
  }
  return 0;
}

/* Subsection s's index buffer and the 4 bytes after it, with the strips pick[] == want alone. */
static void write_picked(Wr* w, const Model* m, const Sub* s, const uint8_t* pick, int want) {
  int32_t k, n = 0;
  int pass, stop;
  for (pass = 0; pass < 2; ++pass) {
    int gap = 0; /* a strip ended: a restart before the next one */
    if (pass == 1) {
      put_u32(w, s->ib_version);
      put_u32(w, (uint32_t)n);
      put_u32(w, (uint32_t)s->ib_size);
    }
    for (k = 0, n = 0; k < s->ib_count; ++k) {
      const uint8_t* q = m->d + s->ib_data + (size_t)k * (size_t)s->ib_size;
      sub_index(m, s, k, &stop);
      if (stop) {
        gap = n > 0;
        continue;
      }
      if (pick[k] != want) continue;
      if (gap) {
        static const uint8_t r2[2] = {0xFF, 0xFF}, r4[4] = {0x00, 0xFF, 0xFF, 0xFF};
        if (pass == 1) put(w, s->ib_size == 2 ? r2 : r4, (size_t)s->ib_size);
        ++n;
        gap = 0;
      }
      if (pass == 1) put(w, q, (size_t)s->ib_size);
      ++n;
    }
  }
  put(w, m->d + s->tail, 4);
}

/* Subsection s of m, its material `mat` when not NULL (and with uv, a center u, v and k u, v, its UV0 k (uv - center)), its
 * index buffer the strips pick[] == want alone. */
static void write_sub_strips(Wr* w, const Model* m, const Sub* s, const char* mat, const double* uv, const uint8_t* pick,
                             int want) {
  if (mat) {
    put(w, m->d + s->start, s->uvx - s->start);
    if (uv) {
      put_f32(w, (float)(((double)f32_at(m->d + s->uvx) - uv[0]) * uv[2]));
      put_f32(w, (float)((double)f32_at(m->d + s->uvx + 4) * uv[2]));
      put_f32(w, (float)(((double)f32_at(m->d + s->uvx + 8) - uv[1]) * uv[3]));
      put_f32(w, (float)((double)f32_at(m->d + s->uvx + 12) * uv[3]));
    } else {
      put(w, m->d + s->uvx, 16);
    }
    put(w, m->d + s->uvx + 16, s->mat - 4 - (s->uvx + 16));
    put_u32(w, (uint32_t)strlen(mat));
    put(w, mat, strlen(mat));
    put(w, m->d + s->mat + s->mat_len, s->ib - (s->mat + s->mat_len));
  } else {
    put(w, m->d + s->start, s->ib - s->start);
  }
  write_picked(w, m, s, pick, want);
}

/* FM4CARFIX_STRIPS / FM4CARFIX_PATCH on part pi of m. Without w: the check, and the new subsections' draw-list entries added to ns. With
 * w: the whole part written. */
static int strips_part(Wr* w, const Model* m, int pi, const CarfixOp* op, NewSub* ns, int* n_ns, char* err,
                       size_t err_size) {
  const Part* p = &m->parts[pi];
  const double* box = op->kind == FM4CARFIX_PATCH ? op->tip : NULL;
  int s, pass, made = 0, split = 0, rc = -1;
  uint8_t* pick = NULL;
  int32_t most = 1;
  for (s = 0; s < p->n_subs; ++s) {
    if (p->subs[s].ib_count > most) most = p->subs[s].ib_count;
  }
  pick = (uint8_t*)calloc((size_t)most, 1);
  if (!pick) {
    snprintf(err, err_size, "out of memory");
    return -1;
  }
  for (pass = 0; pass < (w ? 3 : 1); ++pass) { /* 0: count; 1: the part's own subsections; 2: the new ones */
    if (w && pass == 1) {
      put(w, m->d + p->start, p->subs_count_at - p->start);
      put_u32(w, (uint32_t)(p->n_subs + made));
    }
    for (s = 0; s < p->n_subs; ++s) {
      const Sub* sub = &p->subs[s];
      int n_pick = 0, n_rest = 0;
      if (mat_is(m, sub, op->b)) {
        if (pick_strips(m, p, sub, op->u, box, pick, &n_pick, &n_rest) != 0 || (n_pick && !n_rest)) {
          snprintf(err, err_size, "%s's %s strips do not part at u %g", op->a, op->b, box ? box[0] : op->u);
          goto out;
        }
        if (box && !n_pick) n_rest = 0; /* left as it is */
      }
      if (pass == 0 && n_pick + n_rest) {
        split += n_pick != 0;
        if (!w && add_new_sub(ns, n_ns, (const uint8_t*)op->c, (uint32_t)strlen(op->c), sub->lod, pi - m->n_parts,
                              p->n_subs + made, err, err_size) != 0)
          goto out;
        ++made;
      }
      if (pass == 1 && !n_pick) put(w, m->d + sub->start, sub->end - sub->start);
      if (pass == 1 && n_pick) write_sub_strips(w, m, sub, NULL, NULL, pick, 0);
      if (pass == 2 && n_pick + n_rest) write_sub_strips(w, m, sub, op->c, box ? box + 4 : NULL, pick, n_pick != 0);
    }
    if (pass == 0 && !split) {
      snprintf(err, err_size, "no %s strips of %s %s u %g", op->b, op->a, box ? "from" : "left of",
               box ? box[0] : op->u);
      goto out;
    }
  }
  if (w) put(w, m->d + p->pool_lod0.start, p->end - p->pool_lod0.start);
  rc = 0;
out:
  free(pick);
  return rc;
}

/* ---- FM4CARFIX_PIECES */

typedef struct {
  int part;     /* the source part */
  double* pos;  /* its pool's positions */
  int32_t* at;  /* each source vertex's index in the new part, -1: not used */
} PieceSrc;

/* The strip of subsection s from index k on (restarts skipped): its first index and length (0: no more). */
static int32_t next_strip(const Model* m, const Sub* s, int32_t k, int32_t* first) {
  int32_t e;
  int stop = 1;
  for (; k < s->ib_count; ++k) {
    sub_index(m, s, k, &stop);
    if (!stop) break;
  }
  *first = k;
  for (e = k; e < s->ib_count; ++e) {
    sub_index(m, s, e, &stop);
    if (stop) break;
  }
  return e - k;
}

/* Whether the strip of n indices from k is the piece's; -1: an index outside the pool (count vertices). */
static int piece_strip(const Model* m, const Sub* s, int32_t k, int32_t n, const CarfixPiece* pc, const double* pos,
                       uint32_t count) {
  double x0 = 0, x1 = 0, z0 = 0, z1 = 0;
  int32_t j;
  int stop;
  for (j = 0; j < n; ++j) {
    const uint32_t idx = sub_index(m, s, k + j, &stop);
    double x, z;
    if (idx >= count) return -1;
    x = pos[3 * idx];
    z = pos[3 * idx + 2];
    if (!j || x < x0) x0 = x;
    if (!j || x > x1) x1 = x;
    if (!j || z < z0) z0 = z;
    if (!j || z > z1) z1 = z;
  }
  if (x0 < pc->box[0] || x1 > pc->box[1] || z0 < pc->box[2] || z1 > pc->box[3]) return 0;
  if (pc->tube && pc->tube->low != 0 && z0 > pc->tube->low) return 0;
  return !(x0 >= pc->out[0] && x1 <= pc->out[1]);
}

/* A vertex p of a piece, its pipe's edge made thinner (CarfixTube), before the piece is moved. */
static void tube_vertex(const CarfixPiece* pc, double* p) {
  const CarfixTube* t = pc->tube;
  if (!t) return;
  if (t->s != 0) {
    const double x = p[0] - pc->e[0], y = p[1] - pc->e[1], q = sqrt(x * x + y * y);
    const double f = q <= 0 ? 0.0 : q < t->r0 ? (t->r - t->s * (t->r - t->r0)) / t->r0 : (t->r - t->s * (t->r - q)) / q;
    p[0] = pc->e[0] + f * x;
    p[1] = pc->e[1] + f * y;
  }
  if (t->k != 0 && p[2] > t->z) p[2] = t->z + t->k * (p[2] - t->z);
}

/* The material a piece's strips get in place of their own, NULL: none; and whether two pieces' is the same. */
static const CarfixTube* piece_to(const CarfixPiece* pc) { return pc->tube && pc->tube->to ? pc->tube : NULL; }

static int same_to(const CarfixTube* a, const CarfixTube* b) {
  return a == b || (a && b && strcmp(a->to, b->to) == 0 && a->u == b->u && a->v == b->v);
}

/* A pool record of the new part: src's header, n vertices (their bytes the caller's). */
static void put_pool_head(Wr* w, const Model* m, const Pool* src, uint32_t n) {
  put(w, m->d + src->start, 4);
  put_u32(w, n);
  put(w, m->d + src->start + 8, src->data - (src->start + 8));
}

static int write_pieces_part(Wr* w, const Model* m, int top, const CarfixOp* op, int new_index, NewSub* ns, int* n_ns,
                             char* err, size_t err_size) {
  const uint8_t* d = m->d;
  const int head_at = find_part(m, op->a), n_pc = op->n_pieces;
  const Part* head;
  const uint8_t len = (uint8_t)strlen(op->b);
  PieceSrc* ps = NULL;
  int *sp = NULL, *ss = NULL; /* the new subsections' source parts and subsections, and materials in place of theirs */
  const CarfixTube** st = NULL;
  double *pos = NULL, lo[3], hi[3], half[3], sum[3] = {0, 0, 0}, hm;
  uint8_t *vert = NULL, *dmg = NULL;
  float cen[3], halff[3];
  uint32_t n = 0, i;
  int pc, s, k, n_sub = 0, pass, rc = -1;
  if (head_at < 0 || n_pc <= 0) {
    snprintf(err, err_size, "no %s for the new part's header", op->a);
    return -1;
  }
  head = &m->parts[head_at];
  ps = (PieceSrc*)calloc((size_t)n_pc, sizeof(PieceSrc));
  sp = (int*)calloc(MAX_SUBS, sizeof(int));
  ss = (int*)calloc(MAX_SUBS, sizeof(int));
  st = (const CarfixTube**)calloc(MAX_SUBS, sizeof(*st));
  if (!ps || !sp || !ss || !st) goto memory;
  /* which vertices and subsections */
  for (pc = 0; pc < n_pc; ++pc) {
    const CarfixPiece* q = &op->pieces[pc];
    const Part* p;
    const Pool *vp, *dp;
    double off[3], hb[3], hs;
    int any = 0;
    ps[pc].part = find_part(m, q->part);
    if (ps[pc].part < 0) {
      snprintf(err, err_size, "no %s to take a piece of", q->part);
      goto out;
    }
    p = &m->parts[ps[pc].part];
    vp = top ? &p->pool_lod0 : &p->pool_lod;
    dp = top ? &p->aux_lod0 : &p->aux_lod;
    if (!vp->count || vp->stride != 32 || !p->flag || !head->flag || dp->count != vp->count || dp->stride != 4) {
      snprintf(err, err_size, "%s is not of a shape a piece can be taken from", q->part);
      goto out;
    }
    ps[pc].pos = (double*)malloc(sizeof(double) * 3 * vp->count);
    ps[pc].at = (int32_t*)malloc(sizeof(int32_t) * vp->count);
    if (!ps[pc].pos || !ps[pc].at) goto memory;
    for (k = 0; k < 3; ++k) {
      off[k] = f32_at(d + p->start + 4 + 4 * k);
      hb[k] = f32_at(d + p->start + 28 + 4 * k);
    }
    hs = sqrt(hb[0] * hb[0] + hb[1] * hb[1] + hb[2] * hb[2]);
    for (i = 0; i < vp->count; ++i) {
      const uint8_t* v = d + vp->data + (size_t)i * 32;
      const double sc = (double)(int16_t)(v[6] << 8 | v[7]) * hs / (32767.0 * 32767.0);
      for (k = 0; k < 3; ++k) ps[pc].pos[3 * i + k] = off[k] + (double)(int16_t)(v[2 * k] << 8 | v[2 * k + 1]) * sc;
      ps[pc].at[i] = -1;
    }
    for (s = 0; s < p->n_subs; ++s) {
      const Sub* sub = &p->subs[s];
      int32_t at = 0, first, c;
      int used = 0;
      if ((sub->lod == 0) != top || !mat_is(m, sub, q->mat)) continue;
      if (sub->ib_version >= 4 || be32(d + sub->mat + sub->mat_len + 4) != 6) {
        snprintf(err, err_size, "%s is not of triangle strips", q->part);
        goto out;
      }
      for (; (c = next_strip(m, sub, at, &first)) != 0; at = first + c) {
        const int mine = piece_strip(m, sub, first, c, q, ps[pc].pos, vp->count);
        int32_t j;
        int stop;
        if (mine < 0) {
          snprintf(err, err_size, "%s has an index outside its vertices", q->part);
          goto out;
        }
        if (!mine) continue;
        used = 1;
        for (j = 0; j < c; ++j) ps[pc].at[sub_index(m, sub, first + j, &stop)] = 0;
      }
      if (!used) continue;
      any = 1;
      for (k = 0; k < n_sub && !(sp[k] == ps[pc].part && ss[k] == s && same_to(st[k], piece_to(q))); ++k) {
      }
      if (k == n_sub) {
        if (n_sub == MAX_SUBS) {
          snprintf(err, err_size, "too many subsections");
          goto out;
        }
        sp[n_sub] = ps[pc].part;
        st[n_sub] = piece_to(q);
        ss[n_sub++] = s;
      }
    }
    if (!any) {
      snprintf(err, err_size, "no %s piece of %s", q->mat, q->part);
      goto out;
    }
    for (i = 0; i < vp->count; ++i) {
      if (ps[pc].at[i] == 0) ps[pc].at[i] = (int32_t)n++;
    }
  }
  if (!top && n >= 0xFFFFu) {
    snprintf(err, err_size, "too many vertices");
    goto out;
  }
  /* the vertices */
  pos = (double*)malloc(sizeof(double) * 3 * n);
  vert = (uint8_t*)malloc((size_t)32 * n);
  dmg = (uint8_t*)malloc((size_t)4 * n);
  if (!pos || !vert || !dmg) goto memory;
  for (pc = 0; pc < n_pc; ++pc) {
    const CarfixPiece* q = &op->pieces[pc];
    const Part* p = &m->parts[ps[pc].part];
    const Pool *vp = top ? &p->pool_lod0 : &p->pool_lod, *dp = top ? &p->aux_lod0 : &p->aux_lod;
    for (i = 0; i < vp->count; ++i) {
      const int32_t to = ps[pc].at[i];
      double at[3];
      if (to < 0) continue;
      for (k = 0; k < 3; ++k) at[k] = ps[pc].pos[3 * i + k];
      tube_vertex(q, at);
      for (k = 0; k < 3; ++k) pos[3 * to + k] = q->t[k] + q->k[k] * (at[k] - q->e[k]);
      memcpy(vert + (size_t)to * 32, d + vp->data + (size_t)i * 32, 32);
      memcpy(dmg + (size_t)to * 4, d + dp->data + (size_t)i * 4, 4);
      if (q->mirror) {
        pos[3 * to] = -pos[3 * to];
        mirror_vertices(vert + (size_t)to * 32, 1);
        mirror_damage(dmg + (size_t)to * 4, 1);
      }
    }
  }
  for (k = 0; k < 3; ++k) {
    lo[k] = hi[k] = pos[k];
    for (i = 1; i < n; ++i) {
      if (pos[3 * i + k] < lo[k]) lo[k] = pos[3 * i + k];
      if (pos[3 * i + k] > hi[k]) hi[k] = pos[3 * i + k];
    }
    cen[k] = (float)((lo[k] + hi[k]) / 2);
    halff[k] = (float)(hi[k] - (double)cen[k]);
    half[k] = halff[k];
  }
  hm = sqrt(half[0] * half[0] + half[1] * half[1] + half[2] * half[2]);
  for (i = 0; i < n; ++i) {
    double loc[3], ln;
    for (k = 0; k < 3; ++k) {
      loc[k] = pos[3 * i + k] - (double)cen[k];
      sum[k] += loc[k];
    }
    ln = sqrt(loc[0] * loc[0] + loc[1] * loc[1] + loc[2] * loc[2]);
    for (k = 0; k < 3; ++k) set16(vert + (size_t)i * 32 + 2 * k, ln > 0 ? tip_s16(loc[k] / ln) : 0);
    set16(vert + (size_t)i * 32 + 6, ln > 0 ? tip_s16(ln / hm < 1.0 ? ln / hm : 1.0) : 0);
  }
  /* the part: version, center, box, a float, the mean position, the rest up to the name */
  put(w, d + head->start, 4);
  for (k = 0; k < 3; ++k) put_f32(w, cen[k]);
  for (k = 0; k < 3; ++k) put_f32(w, -halff[k]);
  for (k = 0; k < 3; ++k) put_f32(w, halff[k]);
  put(w, d + head->start + 40, 4);
  for (k = 0; k < 3; ++k) put_f32(w, (float)(sum[k] / n));
  put(w, d + head->start + 56, head->name - (head->start + 56));
  put(w, &len, 1);
  put(w, op->b, len);
  if (top) {
    put(w, d + head->pool_lod.start, head->pool_lod.end - head->pool_lod.start);
  } else {
    put_pool_head(w, m, &head->pool_lod, n);
    put(w, vert, (size_t)32 * n);
  }
  put(w, d + head->subs_count_at - 4, 4);
  put_u32(w, (uint32_t)n_sub);
  for (k = 0; k < n_sub; ++k) {
    const Sub* sub = &m->parts[sp[k]].subs[ss[k]];
    const uint32_t restart = sub->ib_size == 2 ? 0xFFFFu : 0x00FFFFFFu;
    int32_t total = 0;
    if (!st[k]) {
      put(w, d + sub->start, sub->ib - sub->start);
    } else {
      put(w, d + sub->start, sub->uvx - sub->start);
      put_f32(w, (float)st[k]->u);
      put_f32(w, 0.0f);
      put_f32(w, (float)st[k]->v);
      put_f32(w, 0.0f);
      put(w, d + sub->uvx + 16, sub->mat - 4 - (sub->uvx + 16));
      put_u32(w, (uint32_t)strlen(st[k]->to));
      put(w, st[k]->to, strlen(st[k]->to));
      put(w, d + sub->mat + sub->mat_len, sub->ib - (sub->mat + sub->mat_len));
    }
    for (pass = 0; pass < 2; ++pass) {
      int32_t c, at, first, out = 0;
      if (pass == 1) {
        put_u32(w, sub->ib_version);
        put_u32(w, (uint32_t)total);
        put_u32(w, (uint32_t)sub->ib_size);
      }
      for (pc = 0; pc < n_pc; ++pc) {
        const CarfixPiece* q = &op->pieces[pc];
        const Part* p = &m->parts[ps[pc].part];
        if (ps[pc].part != sp[k] || !mat_is(m, sub, q->mat) || !same_to(st[k], piece_to(q))) continue;
        for (at = 0; (c = next_strip(m, sub, at, &first)) != 0; at = first + c) {
          int32_t j;
          int stop;
          if (piece_strip(m, sub, first, c, q, ps[pc].pos, (top ? &p->pool_lod0 : &p->pool_lod)->count) != 1) continue;
          for (j = out ? -1 : 0; j < c + (q->mirror != 0); ++j) { /* a restart between strips; mirrored: the first twice */
            const int32_t src = q->mirror && j > 0 ? j - 1 : j;
            const uint32_t v = j < 0 ? restart : (uint32_t)ps[pc].at[sub_index(m, sub, first + src, &stop)];
            ++out;
            if (pass == 0) continue;
            if (sub->ib_size == 2) {
              uint8_t b[2];
              set16(b, (int16_t)(uint16_t)v);
              put(w, b, 2);
            } else {
              put_u32(w, v);
            }
          }
        }
      }
      total = out;
    }
    put(w, d + sub->tail, 4);
    if (add_new_sub(ns, n_ns, st[k] ? (const uint8_t*)st[k]->to : d + sub->mat, st[k] ? (uint32_t)strlen(st[k]->to) : sub->mat_len,
                    sub->lod, new_index, k, err, err_size) != 0)
      goto out;
  }
  if (top) {
    put_pool_head(w, m, &head->pool_lod0, n);
    put(w, vert, (size_t)32 * n);
  } else {
    put(w, d + head->pool_lod0.start, head->pool_lod0.end - head->pool_lod0.start);
  }
  put(w, d + head->after_pool_lod0, 5);
  if (top) {
    put(w, d + head->aux_lod.start, head->aux_lod.end - head->aux_lod.start);
    put_pool_head(w, m, &head->aux_lod0, n);
    put(w, dmg, (size_t)4 * n);
  } else {
    put_pool_head(w, m, &head->aux_lod, n);
    put(w, dmg, (size_t)4 * n);
    put(w, d + head->aux_lod0.start, head->aux_lod0.end - head->aux_lod0.start);
  }
  if (w->bad) {
    snprintf(err, err_size, "the new parts do not fit");
    goto out;
  }
  rc = 0;
  goto out;
memory:
  snprintf(err, err_size, "out of memory");
out:
  for (pc = 0; ps && pc < n_pc; ++pc) {
    free(ps[pc].pos);
    free(ps[pc].at);
  }
  free(ps);
  free(sp);
  free(ss);
  free(st);
  free(pos);
  free(vert);
  free(dmg);
  return rc;
}

/* FM4CARFIX_WIDEN: how far a vertex at (x, y) moves sideways. */
static double widen_shift(double x, double y, const double* t) {
  const double a = fabs(x), d = t[9] + t[10] * (t[11] - y);
  double f;
  if (a <= t[4])
    f = 0.0;
  else if (a < t[5])
    f = t[7] * (a - t[4]) / (t[5] - t[4]);
  else if (a <= t[6])
    f = t[7];
  else if (a < t[8])
    f = t[7] + (d - t[7]) * (a - t[6]) / (t[8] - t[6]);
  else
    f = d;
  return x < 0 ? -f : f;
}

/* FM4CARFIX_PUSH: how far a vertex at x moves in z. */
static double push_shift(double x, const double* t) {
  const double a = fabs(x);
  return a <= t[5] ? t[7] : a < t[6] ? t[7] * (t[6] - a) / (t[6] - t[5]) : 0.0;
}

/* FM4CARFIX_PUSH: use[] gets 1 for the vertices of part p's pieces wholly in the box and the LODs, 2 for the others that a
 * strip uses. How many the first are; -1: an index outside the pool. */
static long push_pieces(const Model* m, const Part* p, const Pool* pool, int top, const CarfixOp* op, const double* pos,
                        uint8_t* use) {
  const double* t = op->tip;
  long n = 0;
  uint32_t i;
  int s, more = 1;
  while (more) { /* a strip outside the box, or sharing a vertex with one, marks its vertices */
    more = 0;
    for (s = 0; s < p->n_subs; ++s) {
      const Sub* sub = &p->subs[s];
      int32_t at, first, c, j;
      int stop;
      if ((sub->lod == 0) != top) continue;
      for (at = 0; (c = next_strip(m, sub, at, &first)) != 0; at = first + c) {
        int in = sub->lod >= op->u && sub->lod <= op->v;
        for (j = 0; j < c; ++j) {
          const uint32_t idx = sub_index(m, sub, first + j, &stop);
          const double* q = pos + 3 * (size_t)idx;
          if (idx >= pool->count) return -1;
          in &= use[idx] != 2 && fabs(q[0]) <= t[0] && q[1] >= t[1] && q[1] <= t[2] && q[2] >= t[3] && q[2] <= t[4];
        }
        for (j = 0; j < c; ++j) {
          const uint32_t idx = sub_index(m, sub, first + j, &stop);
          more |= !in && use[idx] != 2;
          use[idx] = in ? 1 : 2;
        }
      }
    }
  }
  for (more = 1; more;) { /* 3: in a piece that reaches |x| = t[10]; the others in the box stay */
    more = 0;
    for (s = 0; s < p->n_subs; ++s) {
      const Sub* sub = &p->subs[s];
      int32_t at, first, c, j;
      int stop;
      if ((sub->lod == 0) != top) continue;
      for (at = 0; (c = next_strip(m, sub, at, &first)) != 0; at = first + c) {
        int far = 0;
        if (use[sub_index(m, sub, first, &stop)] == 2) continue;
        for (j = 0; j < c; ++j) {
          const uint32_t idx = sub_index(m, sub, first + j, &stop);
          far |= use[idx] == 3 || fabs(pos[3 * (size_t)idx]) >= t[10];
        }
        for (j = 0; j < c && far; ++j) {
          const uint32_t idx = sub_index(m, sub, first + j, &stop);
          more |= use[idx] != 3;
          use[idx] = 3;
        }
      }
    }
  }
  for (i = 0; i < pool->count; ++i) {
    use[i] = use[i] == 3 ? 1 : use[i] ? 2 : 0;
    n += use[i] == 1;
  }
  return n;
}

/* FM4CARFIX_WIDEN / FM4CARFIX_PUSH on part p of m (file `top`), just written to out at out_base as it was read: its vertices
 * changed in place. 0, or -1 with err (nothing in the box, a vertex shared with the rest or moved already, a shape it does not
 * handle). */
static int widen_part(uint8_t* out, size_t out_base, const Model* m, const Part* p, int top, const CarfixOp* op, char* err,
                      size_t err_size) {
  const uint8_t* d = m->d;
  const Pool* pool = top ? &p->pool_lod0 : &p->pool_lod;
  const double* t = op->tip;
  const int push = op->kind == FM4CARFIX_PUSH;
  double off[3], hb[3], hm, *pos = NULL, *du = NULL;
  uint8_t* use = NULL; /* 1: in a strip inside the box, 2: in another */
  uint32_t i;
  int k, s, any = 0, rc = -1;
  if (!pool->count || pool->stride != 32) {
    snprintf(err, err_size, "%s has no 32-byte vertex pool for this file", op->a);
    return -1;
  }
  pos = (double*)malloc(sizeof(double) * 3 * pool->count);
  du = (double*)calloc(pool->count, sizeof(double));
  use = (uint8_t*)calloc(pool->count, 1);
  if (!pos || !du || !use) {
    snprintf(err, err_size, "out of memory");
    goto out;
  }
  for (k = 0; k < 3; ++k) {
    off[k] = f32_at(d + p->start + 4 + 4 * k);
    hb[k] = f32_at(d + p->start + 28 + 4 * k);
  }
  hm = sqrt(hb[0] * hb[0] + hb[1] * hb[1] + hb[2] * hb[2]);
  for (i = 0; i < pool->count; ++i) {
    const uint8_t* v = d + pool->data + (size_t)i * 32;
    const double sc = (double)(int16_t)(v[6] << 8 | v[7]) * hm / (32767.0 * 32767.0);
    for (k = 0; k < 3; ++k) pos[3 * i + k] = off[k] + (double)(int16_t)(v[2 * k] << 8 | v[2 * k + 1]) * sc;
  }
  if (push) any = push_pieces(m, p, pool, top, op, pos, use) > 0;
  for (s = 0; s < p->n_subs && !push; ++s) {
    const Sub* sub = &p->subs[s];
    const int paint = mat_is(m, sub, op->b);
    int32_t at, first, c, j;
    int stop;
    if ((sub->lod == 0) != top) continue;
    for (at = 0; (c = next_strip(m, sub, at, &first)) != 0; at = first + c) {
      int in = 1;
      for (j = 0; j < c; ++j) {
        const uint32_t idx = sub_index(m, sub, first + j, &stop);
        const double* q = pos + 3 * (size_t)idx;
        if (idx >= pool->count) {
          snprintf(err, err_size, "%s has an index outside its vertices", op->a);
          goto out;
        }
        in &= fabs(q[0]) <= t[0] && q[1] <= t[1] && q[2] >= t[2] && q[2] <= t[3];
      }
      any |= in;
      for (j = 0; j < c; ++j) {
        const uint32_t idx = sub_index(m, sub, first + j, &stop);
        use[idx] |= in ? 1 : 2;
        if (in && paint) du[idx] = f32_at(d + sub->uvx + 4);
      }
    }
  }
  for (i = 0; i < pool->count; ++i) any &= use[i] != 3;
  if (!any) {
    snprintf(err, err_size, "%s has no piece of its own to %s", op->a, push ? "push back" : "widen");
    goto out;
  }
  for (i = 0; i < pool->count; ++i) {
    uint8_t* o = out + out_base + (pool->data - p->start) + (size_t)i * 32;
    const double* q = pos + 3 * (size_t)i;
    double dx, loc[3], ln;
    if (use[i] != 1) continue;
    if (memcmp(o, d + pool->data + (size_t)i * 32, 8) != 0) {
      snprintf(err, err_size, "a vertex of %s would move twice", op->a);
      goto out;
    }
    dx = push ? 0.0 : widen_shift(q[0], q[1], t);
    loc[0] = q[0] + dx - off[0];
    loc[1] = (push ? t[8] + t[9] * (q[1] - t[8]) : q[1]) - off[1];
    loc[2] = q[2] + (push ? push_shift(q[0], t) + t[11] * (q[1] - t[8]) : 0.0) - off[2];
    ln = sqrt(loc[0] * loc[0] + loc[1] * loc[1] + loc[2] * loc[2]);
    if (push && ln > hm) {
      snprintf(err, err_size, "a vertex of %s would leave its box", op->a);
      goto out;
    }
    for (k = 0; k < 3; ++k) set16(o + 2 * k, ln > 0 ? tip_s16(loc[k] / ln) : 0);
    set16(o + 6, ln > 0 ? tip_s16(ln / hm < 1.0 ? ln / hm : 1.0) : 0);
    if (du[i] != 0) {
      double u = nearbyint((double)((uint32_t)o[8] << 8 | o[9]) + dx * t[12] / du[i] * 65535.0);
      if (u < 0.0) u = 0.0;
      if (u > 65535.0) u = 65535.0;
      o[8] = (uint8_t)((uint32_t)u >> 8);
      o[9] = (uint8_t)(uint32_t)u;
    }
  }
  rc = 0;
out:
  free(pos);
  free(du);
  free(use);
  return rc;
}

/* FM4CARFIX_SQUEEZE on part p of m (file `top`), just written to out at out_base as it was read: its vertices' v changed in
 * place. 0, or -1 with err (nothing in the box, a vertex another material or another transform uses, a shape it does not
 * handle). */
static int squeeze_part(uint8_t* out, size_t out_base, const Model* m, const Part* p, int top, const CarfixOp* op,
                        char* err, size_t err_size) {
  const uint8_t* d = m->d;
  const Pool* pool = top ? &p->pool_lod0 : &p->pool_lod;
  const double* t = op->tip;
  int32_t* to = NULL; /* the new v; -1: not in the box, -2: no strip uses it */
  uint32_t i;
  int32_t k;
  int s, any = 0, rc = -1;
  if (!pool->count || pool->stride != 32) {
    snprintf(err, err_size, "%s has no 32-byte vertex pool for this file", op->a);
    return -1;
  }
  to = (int32_t*)malloc(sizeof(int32_t) * pool->count);
  if (!to) {
    snprintf(err, err_size, "out of memory");
    return -1;
  }
  for (i = 0; i < pool->count; ++i) to[i] = -2;
  for (s = 0; s < p->n_subs; ++s) {
    const Sub* sub = &p->subs[s];
    const int paint = mat_is(m, sub, op->b);
    const double a0 = f32_at(d + sub->uvx), a1 = f32_at(d + sub->uvx + 4), a2 = f32_at(d + sub->uvx + 8),
                 a3 = f32_at(d + sub->uvx + 12);
    if ((sub->lod == 0) != top) continue;
    for (k = 0; k < sub->ib_count; ++k) {
      int stop;
      const uint32_t idx = sub_index(m, sub, k, &stop);
      int32_t want = -1;
      if (stop) continue;
      if (idx >= pool->count) {
        snprintf(err, err_size, "%s has an index outside its vertices", op->a);
        goto out;
      }
      if (paint) {
        const uint8_t* v = d + pool->data + (size_t)idx * 32;
        const double uu = a0 + (double)((uint32_t)v[8] << 8 | v[9]) / 65535.0 * a1;
        const double vv = a2 + (double)((uint32_t)v[10] << 8 | v[11]) / 65535.0 * a3;
        if (uu >= t[0] && uu <= t[1] && vv >= t[2] && vv <= t[3] && a3 != 0) {
          double r = nearbyint((t[4] + t[5] * (vv - t[4]) - a2) / a3 * 65535.0);
          if (r < 0.0) r = 0.0;
          if (r > 65535.0) r = 65535.0;
          want = (int32_t)r;
          any = 1;
        }
      }
      if (to[idx] != -2 && to[idx] != want) {
        snprintf(err, err_size, "a vertex of %s in the box is used in two ways", op->a);
        goto out;
      }
      to[idx] = want;
    }
  }
  if (!any) {
    snprintf(err, err_size, "no %s of %s in the box", op->b, op->a);
    goto out;
  }
  for (i = 0; i < pool->count; ++i) {
    uint8_t* o = out + out_base + (pool->data - p->start) + (size_t)i * 32;
    if (to[i] < 0) continue;
    o[10] = (uint8_t)((uint32_t)to[i] >> 8);
    o[11] = (uint8_t)(uint32_t)to[i];
  }
  rc = 0;
out:
  free(to);
  return rc;
}

/* FM4CARFIX_LAYOUT on part p of m (file `top`), just written to out at out_base as it was read: its vertices' UV0 changed in
 * place. 0, or -1 with err (nothing in the box, a vertex another material or another transform uses, a place the transform
 * does not reach, a shape it does not handle). */
static int layout_part(uint8_t* out, size_t out_base, const Model* m, const Part* p, int top, const CarfixOp* op, char* err,
                       size_t err_size) {
  const uint8_t* d = m->d;
  const Pool* pool = top ? &p->pool_lod0 : &p->pool_lod;
  const double* t = op->tip;
  int32_t* to = NULL; /* vertex i's new u at 2i, its v after it; -1: not in the box, -2: no strip uses it */
  double hm = 0.0;
  uint32_t i;
  int32_t k;
  int s, any = 0, rc = -1;
  if (!pool->count || pool->stride != 32) {
    snprintf(err, err_size, "%s has no 32-byte vertex pool for this file", op->a);
    return -1;
  }
  to = (int32_t*)malloc(sizeof(int32_t) * 2 * pool->count);
  if (!to) {
    snprintf(err, err_size, "out of memory");
    return -1;
  }
  for (i = 0; i < 2 * pool->count; ++i) to[i] = -2;
  for (k = 0; k < 3; ++k) {
    const double h = f32_at(d + p->start + 28 + 4 * k);
    hm += h * h;
  }
  hm = sqrt(hm);
  for (s = 0; s < p->n_subs; ++s) {
    const Sub* sub = &p->subs[s];
    const int paint = mat_is(m, sub, op->b);
    double a[4];
    for (k = 0; k < 4; ++k) a[k] = f32_at(d + sub->uvx + 4 * k);
    if ((sub->lod == 0) != top) continue;
    for (k = 0; k < sub->ib_count; ++k) {
      int stop, j;
      const uint32_t idx = sub_index(m, sub, k, &stop);
      int32_t want[2] = {-1, -1};
      if (stop) continue;
      if (idx >= pool->count) {
        snprintf(err, err_size, "%s has an index outside its vertices", op->a);
        goto out;
      }
      if (paint) {
        const uint8_t* v = d + pool->data + (size_t)idx * 32;
        const double uu = a[0] + (double)((uint32_t)v[8] << 8 | v[9]) / 65535.0 * a[1];
        const double vv = a[2] + (double)((uint32_t)v[10] << 8 | v[11]) / 65535.0 * a[3];
        if (uu >= t[0] && uu <= t[1] && vv >= t[2] && vv <= t[3]) {
          const double sc = (double)(int16_t)(v[6] << 8 | v[7]) * hm / (32767.0 * 32767.0);
          for (j = 0; j < 2; ++j) {
            const double at = f32_at(d + p->start + 4 + 4 * j) + (double)(int16_t)(v[2 * j] << 8 | v[2 * j + 1]) * sc;
            const double r = a[2 * j + 1] != 0 ? nearbyint((t[4 + 2 * j] + t[5 + 2 * j] * at - a[2 * j]) / a[2 * j + 1] * 65535.0) : -1.0;
            if (!(r >= 0.0 && r <= 65535.0)) {
              snprintf(err, err_size, "a vertex of %s has its place outside the %s's part of the sheet", op->a, op->b);
              goto out;
            }
            want[j] = (int32_t)r;
          }
          any = 1;
        }
      }
      if (to[2 * idx] != -2 && (to[2 * idx] != want[0] || to[2 * idx + 1] != want[1])) {
        snprintf(err, err_size, "a vertex of %s in the box is used in two ways", op->a);
        goto out;
      }
      to[2 * idx] = want[0];
      to[2 * idx + 1] = want[1];
    }
  }
  if (!any) {
    snprintf(err, err_size, "no %s of %s in the box", op->b, op->a);
    goto out;
  }
  for (i = 0; i < pool->count; ++i) {
    uint8_t* o = out + out_base + (pool->data - p->start) + (size_t)i * 32 + 8;
    if (to[2 * i] < 0) continue;
    for (k = 0; k < 2; ++k) {
      o[2 * k] = (uint8_t)((uint32_t)to[2 * i + k] >> 8);
      o[2 * k + 1] = (uint8_t)(uint32_t)to[2 * i + k];
    }
  }
  rc = 0;
out:
  free(to);
  return rc;
}

/* A pool record as it is, or, with a source, with the source's vertices that at[] numbers (their order the pool's) at its end.
 * frame: the part's center and box diagonal, the source part's (moved); their positions are re-encoded against the first (NULL:
 * a damage stream, copied). */
static void put_grown(Wr* w, const Model* m, const Pool* p, const Pool* src, const int32_t* at, uint32_t n,
                      const double* frame) {
  uint32_t i;
  int k;
  if (!src) {
    put(w, m->d + p->start, p->end - p->start);
    return;
  }
  put_pool_head(w, m, p, p->count + n);
  put(w, m->d + p->data, p->end - p->data);
  for (i = 0; i < src->count; ++i) {
    const uint8_t* v = m->d + src->data + (size_t)i * src->stride;
    if (at[i] < 0) continue;
    if (frame) {
      const double sc = (double)(int16_t)(v[6] << 8 | v[7]) * frame[7] / (32767.0 * 32767.0);
      double loc[3], ln;
      uint8_t b[8];
      for (k = 0; k < 3; ++k) loc[k] = frame[4 + k] + (double)(int16_t)(v[2 * k] << 8 | v[2 * k + 1]) * sc - frame[k];
      ln = sqrt(loc[0] * loc[0] + loc[1] * loc[1] + loc[2] * loc[2]);
      for (k = 0; k < 3; ++k) set16(b + 2 * k, ln > 0 ? tip_s16(loc[k] / ln) : 0);
      set16(b + 6, ln > 0 ? tip_s16(ln / frame[3]) : 0);
      if (ln > frame[3]) w->bad = 1; /* outside the box */
      put(w, b, 8);
      put(w, v + 8, src->stride - 8);
    } else {
      put(w, v, src->stride);
    }
  }
}

/* FM4CARFIX_GRAFT on part pi of m (file `top`). Without w: the check, and the new subsections' draw-list entries added to ns.
 * With w: the whole part written. */
static int graft_part(Wr* w, const Model* m, int pi, int top, const CarfixOp* op, NewSub* ns, int* n_ns, char* err,
                      size_t err_size) {
  const uint8_t* d = m->d;
  const Part* p = &m->parts[pi];
  const int from = find_part(m, op->b);
  const Part* q;
  const Pool *vp, *sp, *dp, *sd;
  double frame[8];
  int32_t* at; /* each source vertex's index in the grown pool, -1: not used */
  uint32_t n = 0, i;
  int s, k, made = 0, rc = -1;
  if (from < 0) {
    snprintf(err, err_size, "no %s", op->b);
    return -1;
  }
  q = &m->parts[from];
  vp = top ? &p->pool_lod0 : &p->pool_lod;
  sp = top ? &q->pool_lod0 : &q->pool_lod;
  dp = top ? &p->aux_lod0 : &p->aux_lod;
  sd = top ? &q->aux_lod0 : &q->aux_lod;
  if (!vp->count || !sp->count || vp->stride != 32 || sp->stride != 32 || !p->flag || !q->flag || dp->count != vp->count ||
      sd->count != sp->count || dp->stride != 4 || sd->stride != 4) {
    snprintf(err, err_size, "%s is not of a shape to take from %s", op->a, op->b);
    return -1;
  }
  for (k = 0; k < 2; ++k) {
    const uint8_t* fl = d + (k ? q : p)->start + 4;
    double h2 = 0;
    int c;
    for (c = 0; c < 3; ++c) {
      const double h = f32_at(fl + 24 + 4 * c);
      frame[4 * k + c] = f32_at(fl + 4 * c);
      h2 += h * h;
    }
    frame[4 * k + 3] = sqrt(h2);
  }
  frame[6] += op->u;
  at = (int32_t*)malloc(sizeof(int32_t) * sp->count);
  if (!at) {
    snprintf(err, err_size, "out of memory");
    return -1;
  }
  for (i = 0; i < sp->count; ++i) at[i] = -1;
  for (s = 0; s < q->n_subs; ++s) {
    const Sub* sub = &q->subs[s];
    int32_t j;
    int stop;
    if ((sub->lod == 0) != top || !mat_is(m, sub, op->c)) continue;
    for (j = 0; j < sub->ib_count; ++j) {
      const uint32_t idx = sub_index(m, sub, j, &stop);
      if (stop) continue;
      if (idx >= sp->count || sub->ib_version >= 4) {
        snprintf(err, err_size, "%s's %s can't be read", op->b, op->c);
        goto out;
      }
      at[idx] = 0;
    }
    if (!w && add_new_sub(ns, n_ns, d + sub->mat, sub->mat_len, sub->lod, pi - m->n_parts, p->n_subs + made, err, err_size) != 0)
      goto out;
    ++made;
  }
  for (i = 0; i < sp->count; ++i) {
    if (at[i] == 0) at[i] = (int32_t)(vp->count + n++);
  }
  if (!n || (!top && vp->count + n >= 0xFFFFu)) {
    snprintf(err, err_size, "no %s in %s that fits into %s", op->c, op->b, op->a);
    goto out;
  }
  if (w) {
    put(w, d + p->start, p->pool_lod.start - p->start);
    put_grown(w, m, &p->pool_lod, top ? NULL : sp, at, n, frame);
    put(w, d + p->pool_lod.end, p->subs_count_at - p->pool_lod.end);
    put_u32(w, (uint32_t)(p->n_subs + made));
    put(w, d + p->subs_count_at + 4, p->pool_lod0.start - (p->subs_count_at + 4));
    for (s = 0; s < q->n_subs; ++s) {
      const Sub* sub = &q->subs[s];
      int32_t j;
      if ((sub->lod == 0) != top || !mat_is(m, sub, op->c)) continue;
      put(w, d + sub->start, sub->ib_data - sub->start);
      for (j = 0; j < sub->ib_count; ++j) {
        int stop;
        uint32_t idx = sub_index(m, sub, j, &stop);
        if (!stop) idx = (uint32_t)at[idx];
        if (sub->ib_size == 2) {
          uint8_t b[2];
          b[0] = (uint8_t)(idx >> 8);
          b[1] = (uint8_t)idx;
          put(w, b, 2);
        } else {
          put_u32(w, idx);
        }
      }
      put(w, d + sub->tail, 4);
    }
    put_grown(w, m, &p->pool_lod0, top ? sp : NULL, at, n, frame);
    put(w, d + p->after_pool_lod0, 5);
    put_grown(w, m, &p->aux_lod, top ? NULL : sd, at, n, NULL);
    put_grown(w, m, &p->aux_lod0, top ? sd : NULL, at, n, NULL);
    if (w->bad) {
      snprintf(err, err_size, "%s of %s does not lie in %s's box", op->c, op->b, op->a);
      goto out;
    }
  }
  rc = 0;
out:
  free(at);
  return rc;
}

static int is_transparent(const uint8_t* mat, uint32_t len) {
  static const char* t[] = {"window", "glass", "detail_glass_red", "detail_glass_clear", "detail_glass_amber",
                            "blur_rim", "chrome_blur_rim", "lights_glass", "red_glass", "window_2", "glass_2",
                            "frontwindow", "frontwindow_2", "inside_window", "cockpit_glass"};
  size_t i, j;
  for (i = 0; i < sizeof t / sizeof t[0]; ++i) {
    if (strlen(t[i]) != len) continue;
    for (j = 0; j < len; ++j) {
      char c = (char)mat[j];
      if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
      if (c != t[i][j]) break;
    }
    if (j == len) return 1;
  }
  return 0;
}

/* ---- FM4CARFIX_SORT, FM4CARFIX_SWATCH */

static double sort_at(const Model* m, const Part* p, const uint8_t* v, double hm, int k) {
  const double sc = (double)(int16_t)(v[6] << 8 | v[7]) * hm / (32767.0 * 32767.0);
  return f32_at(m->d + p->start + 4 + 4 * k) + (double)(int16_t)(v[2 * k] << 8 | v[2 * k + 1]) * sc;
}

static int sort_flat(const CarfixPiece* r) { return r->k[0] != 0.0 || r->k[1] != 0.0; }

static const char* sort_from(const CarfixOp* op, const CarfixPiece* r) { return r->part ? r->part : op->b; }

/* The kinds of subsection s's strips: pick[] (ib_count entries) gets each index's rule + 1, 0 without one. have[] (n_pieces + 1
 * entries) the kinds there are. -1 on a shape it does not handle. */
static int sort_strips(const Model* m, const Part* p, const Sub* s, const CarfixOp* op, double hm, uint8_t* pick, uint8_t* have) {
  const Pool* pool = s->lod == 0 ? &p->pool_lod0 : &p->pool_lod;
  int32_t at, first, c, j;
  int stop, r, of = 0;
  for (r = 0; r < op->n_pieces; ++r) of |= mat_is(m, s, sort_from(op, &op->pieces[r]));
  memset(have, 0, (size_t)op->n_pieces + 1);
  memset(pick, 0, (size_t)s->ib_count);
  if (pool->stride != 32 || (of && (s->ib_version >= 4 || be32(m->d + s->mat + s->mat_len + 4) != 6))) return -1;
  for (at = 0; (c = next_strip(m, s, at, &first)) != 0; at = first + c) {
    for (r = of ? 0 : op->n_pieces; r < op->n_pieces; ++r) {
      const CarfixPiece* q = &op->pieces[r];
      int in = mat_is(m, s, sort_from(op, q));
      for (j = 0; j < c && in; ++j) {
        const uint32_t idx = sub_index(m, s, first + j, &stop);
        const uint8_t* v = m->d + pool->data + (size_t)idx * 32;
        double x, y, z;
        if (idx >= pool->count) return -1;
        if (op->kind == FM4CARFIX_SWATCH) { /* what it reads, not where it is */
          const uint8_t* t = m->d + s->uvx;
          x = f32_at(t) + (double)((uint32_t)v[8] << 8 | v[9]) / 65535.0 * f32_at(t + 4);
          y = f32_at(t + 8) + (double)((uint32_t)v[10] << 8 | v[11]) / 65535.0 * f32_at(t + 12);
          in = x >= q->box[0] && x <= q->box[1] && y >= q->out[0] && y <= q->out[1];
          continue;
        }
        x = fabs(sort_at(m, p, v, hm, 0));
        y = sort_at(m, p, v, hm, 1);
        z = sort_at(m, p, v, hm, 2);
        in = x >= q->box[0] && x <= q->box[1] && y >= q->out[0] && y <= q->out[1] && z >= q->box[2] && z <= q->box[3];
      }
      if (in) break;
    }
    r = r < op->n_pieces ? r + 1 : 0;
    have[r] = 1;
    for (j = 0; j < c; ++j) pick[first + j] = (uint8_t)r;
  }
  return 0;
}

/* FM4CARFIX_SORT / FM4CARFIX_SWATCH on part pi of m. Without w: the check, and the new subsections' draw-list entries added to ns. With w: the whole
 * part written. */
static int sort_part(Wr* w, const Model* m, int pi, const CarfixOp* op, NewSub* ns, int* n_ns, char* err, size_t err_size) {
  const uint8_t* d = m->d;
  const Part* p = &m->parts[pi];
  const Pool* pools[2];
  int32_t* claim[2] = {NULL, NULL}; /* each vertex of the two pools: -1 free, 0 as it is, else its flat rule + 1 */
  uint8_t *pick = NULL, have[16], hit[16];
  double hm = 0.0;
  int32_t most = 1, k;
  size_t base[2] = {0, 0};
  int s, r, x, pass, made = 0, rc = -1;
  pools[0] = &p->pool_lod0;
  pools[1] = &p->pool_lod;
  if (op->n_pieces < 1 || op->n_pieces > 15) {
    snprintf(err, err_size, "too many rules for %s", op->a);
    return -1;
  }
  for (r = 0; r < op->n_pieces; ++r) {
    const char* from = sort_from(op, &op->pieces[r]);
    hit[r] = 0;
    if (is_transparent((const uint8_t*)from, (uint32_t)strlen(from)) !=
        is_transparent((const uint8_t*)op->pieces[r].mat, (uint32_t)strlen(op->pieces[r].mat))) {
      snprintf(err, err_size, "%s of %s can't be %s", from, op->a, op->pieces[r].mat);
      return -1;
    }
  }
  for (k = 0; k < 3; ++k) {
    const double h = f32_at(d + p->start + 28 + 4 * k);
    hm += h * h;
  }
  hm = sqrt(hm);
  for (s = 0; s < p->n_subs; ++s) {
    if (p->subs[s].ib_count > most) most = p->subs[s].ib_count;
  }
  pick = (uint8_t*)malloc((size_t)most);
  for (x = 0; x < 2; ++x) {
    uint32_t i;
    claim[x] = (int32_t*)malloc(sizeof(int32_t) * (pools[x]->count + 1));
    if (!claim[x] || !pick) {
      snprintf(err, err_size, "out of memory");
      goto out;
    }
    for (i = 0; i < pools[x]->count; ++i) claim[x][i] = -1;
  }
  for (pass = 0; pass < (w ? 3 : 1); ++pass) { /* 0: count, claim; 1: the part's own subsections; 2: the new ones */
    if (pass == 1) {
      base[1] = w->n + (p->pool_lod.data - p->start);
      put(w, d + p->start, p->subs_count_at - p->start);
      put_u32(w, (uint32_t)(p->n_subs + made));
    }
    for (s = 0; s < p->n_subs; ++s) {
      const Sub* sub = &p->subs[s];
      int kind, kinds = 0, seen = 0;
      if (sort_strips(m, p, sub, op, hm, pick, have) != 0) {
        snprintf(err, err_size, "%s has a shape whose %s can't be sorted", op->a, op->b);
        goto out;
      }
      for (kind = 0; kind <= op->n_pieces; ++kind) kinds += have[kind];
      for (k = 0; pass == 0 && k < sub->ib_count; ++k) {
        int stop;
        const uint32_t idx = sub_index(m, sub, k, &stop);
        int32_t* c;
        if (stop || (pick[k] && !sort_flat(&op->pieces[pick[k] - 1]))) continue;
        if (idx >= pools[sub->lod != 0]->count) {
          snprintf(err, err_size, "%s has an index outside its vertices", op->a);
          goto out;
        }
        c = &claim[sub->lod != 0][idx];
        if (*c >= 0 && *c != pick[k]) {
          snprintf(err, err_size, "a vertex of %s is used in two ways", op->a);
          goto out;
        }
        *c = pick[k];
      }
      if (pass == 1 && !kinds) put(w, d + sub->start, sub->end - sub->start); /* no strip at all */
      for (kind = 0; kind <= op->n_pieces; ++kind) {
        const CarfixPiece* q = kind ? &op->pieces[kind - 1] : NULL;
        const int own = !seen;
        if (!have[kind]) continue;
        seen = 1;
        if (pass == 0) {
          if (q) hit[kind - 1] = 1;
          if (own) continue;
          if (!w && add_new_sub(ns, n_ns, q ? (const uint8_t*)q->mat : d + sub->mat, q ? (uint32_t)strlen(q->mat) : sub->mat_len,
                                sub->lod, pi - m->n_parts, p->n_subs + made, err, err_size) != 0)
            goto out;
          ++made;
          continue;
        }
        if (own != (pass == 1)) continue;
        if (q) {
          put(w, d + sub->start, sub->uvx - sub->start);
          for (k = 0; k < 2 && !q->mirror; ++k) {
            const double lo = k ? q->out[0] : -q->box[1], hi = k ? q->out[1] : q->box[1], b = q->k[k];
            put_f32(w, (float)(b >= 0.0 ? q->t[k] + b * lo : q->t[k] + b * hi));
            put_f32(w, (float)(b >= 0.0 ? b * (hi - lo) : b * (lo - hi)));
          }
          if (q->mirror) put(w, d + sub->uvx, 16); /* its UV0 as it is */
          put(w, d + sub->uvx + 16, sub->mat - 4 - (sub->uvx + 16));
          put_u32(w, (uint32_t)strlen(q->mat));
          put(w, q->mat, strlen(q->mat));
          put(w, d + sub->mat + sub->mat_len, sub->ib - (sub->mat + sub->mat_len));
        } else {
          put(w, d + sub->start, sub->ib - sub->start);
        }
        if (kinds == 1)
          put(w, d + sub->ib, sub->end - sub->ib); /* all of one kind: its indices as they are */
        else
          write_picked(w, m, sub, pick, kind);
      }
    }
    for (r = 0; pass == 0 && r < op->n_pieces; ++r) {
      if (hit[r]) continue;
      snprintf(err, err_size, "no %s of %s to be %s", sort_from(op, &op->pieces[r]), op->a, op->pieces[r].mat);
      goto out;
    }
  }
  if (w) {
    base[0] = w->n + (p->pool_lod0.data - p->pool_lod0.start);
    put(w, d + p->pool_lod0.start, p->end - p->pool_lod0.start);
    for (x = 0; x < 2 && !w->bad; ++x) {
      uint32_t i;
      for (i = 0; i < pools[x]->count; ++i) {
        const uint8_t* v = d + pools[x]->data + (size_t)i * 32;
        uint8_t* o = w->d + base[x] + (size_t)i * 32 + 8;
        if (claim[x][i] <= 0) continue;
        for (k = 0; k < 2; ++k) {
          const CarfixPiece* q = &op->pieces[claim[x][i] - 1];
          const double lo = k ? q->out[0] : -q->box[1], hi = k ? q->out[1] : q->box[1], a = sort_at(m, p, v, hm, k);
          const uint32_t raw = (uint32_t)nearbyint((q->k[k] > 0.0 ? a - lo : hi - a) / (hi - lo) * 65535.0);
          o[2 * k] = (uint8_t)(raw >> 8);
          o[2 * k + 1] = (uint8_t)raw;
        }
      }
    }
  }
  rc = 0;
out:
  free(pick);
  free(claim[0]);
  free(claim[1]);
  return rc;
}

/* ---- FM4CARFIX_HATCH */

static int hatch_meets(const double* t, const double* b) { /* a triangle (z, y) x 3 and a box (z0, z1, y0, y1) overlap */
  int i, k;
  for (k = 0; k < 2; ++k) {
    const double lo = fmin(t[k], fmin(t[2 + k], t[4 + k])), hi = fmax(t[k], fmax(t[2 + k], t[4 + k]));
    if (hi <= b[2 * k] || lo >= b[2 * k + 1]) return 0;
  }
  for (i = 0; i < 3; ++i) {
    const double *p = t + 2 * i, *q = t + 2 * ((i + 1) % 3);
    const double nz = q[1] - p[1], ny = p[0] - q[0];
    double t0 = 0, t1 = 0, b0 = 0, b1 = 0;
    if (nz == 0.0 && ny == 0.0) continue; /* an edge straight across: a wall of the gap */
    for (k = 0; k < 4; ++k) {
      const double e = b[k & 1] * nz + b[2 + (k >> 1)] * ny;
      if (k < 3) {
        const double d = t[2 * k] * nz + t[2 * k + 1] * ny;
        t0 = !k || d < t0 ? d : t0;
        t1 = !k || d > t1 ? d : t1;
      }
      b0 = !k || e < b0 ? e : b0;
      b1 = !k || e > b1 ? e : b1;
    }
    if (t1 <= b0 || t0 >= b1) return 0;
  }
  return 1;
}

/* An index buffer in the making: strips with a restart between them. */
typedef struct {
  uint32_t* d;
  size_t n, cap;
  uint32_t stop;
} Strips;

static void strip_put(Strips* s, uint32_t v) {
  if (s->n < s->cap) s->d[s->n] = v;
  ++s->n;
}

static void strip_new(Strips* s) {
  if (s->n) strip_put(s, s->stop);
}

static void hatch_index(Wr* w, uint32_t v, int size) {
  uint8_t b[4];
  b[0] = (uint8_t)(v >> 24);
  b[1] = (uint8_t)(v >> 16);
  b[2] = (uint8_t)(v >> 8);
  b[3] = (uint8_t)v;
  put(w, b + 4 - size, (size_t)size);
}

static double hatch_mix(const double* w, double a, double b, double c) { return w[0] * a + w[1] * b + w[2] * c; }

static double hatch_s16(const uint8_t* v) { return (double)(int16_t)((uint16_t)v[0] << 8 | v[1]); }

/* The new vertices of one LOD, ring after ring, into v (32 bytes each) and the damage words into dmg. -1: outside the part's box, or a
 * vertex that is not there. */
static int hatch_vertices(const Model* m, const Part* p, const Pool* pool, const Pool* aux, const CarfixOp* op, const CarfixHatch* h,
                          const Sub* const* subs, uint8_t* v, uint8_t* dmg) {
  const uint8_t *vx = m->d + pool->data, *dx = m->d + aux->data, *fl = m->d + p->start + 4;
  double cen[3], hm = 0.0;
  int r, s, k, c;
  for (k = 0; k < 3; ++k) {
    const double b = f32_at(fl + 24 + 4 * k);
    cen[k] = f32_at(fl + 4 * k);
    hm += b * b;
  }
  hm = sqrt(hm);
  if (h->ink < 0 || (uint32_t)h->ink >= pool->count) return -1;
  for (r = 0; r <= h->n_rings; ++r) { /* the rings, then the loose points */
    static const CarfixRing kLoose = {0, 0, 0, 0};
    const CarfixRing* g = r < h->n_rings ? &h->rings[r] : &kLoose;
    const int first = r < h->n_rings ? 0 : h->n_steps, end = r < h->n_rings ? h->n_steps : h->n_steps + h->n_loose;
    const double out = g->out / 1e5, deep = g->deep / 1e5, sn = g->lean / 1e4, cs = sqrt(1.0 - sn * sn);
    const double hs = sn < 0 ? -sqrt((1.0 - cs) / 2.0) : sqrt((1.0 - cs) / 2.0), hc = sqrt((1.0 + cs) / 2.0);
    const uint8_t* t = m->d + subs[g->kind]->uvx;
    for (s = first; s < end; ++s, v += 32, dmg += 4) {
      const CarfixStep* e = &h->steps[s];
      const double z = e->z / 1e5, y = e->y / 1e5, nz = e->nz / 1e4, ny = e->ny / 1e4, w1 = e->w1 / 1e4, w2 = e->w2 / 1e4;
      const double w[3] = {1.0 - w1 - w2, w1, w2};
      const int32_t at[3] = {e->i, e->j, e->k};
      const uint8_t* q[3];
      double f[4], a[4], N[3], T[3], X[3], P[3], loc[3], l, x;
      uint32_t word = 0;
      for (k = 0; k < 3; ++k) {
        if (at[k] < 0 || (uint32_t)at[k] >= pool->count) return -1;
        q[k] = vx + (size_t)at[k] * 32;
      }
      for (c = 0; c < 4; ++c) {
        f[c] = hatch_mix(w, hatch_s16(q[0] + 16 + 2 * c) / 32767.0, hatch_s16(q[1] + 16 + 2 * c) / 32767.0,
                         hatch_s16(q[2] + 16 + 2 * c) / 32767.0);
      }
      l = sqrt(f[0] * f[0] + f[1] * f[1] + f[2] * f[2] + f[3] * f[3]);
      for (c = 0; c < 4; ++c) a[c] = f[c] / l;
      N[0] = 1.0 - 2.0 * (a[1] * a[1] + a[2] * a[2]);
      N[1] = 2.0 * (a[0] * a[1] + a[2] * a[3]);
      N[2] = 2.0 * (a[0] * a[2] - a[1] * a[3]);
      if (!(N[0] > 0.1)) return -1;
      x = -(N[1] * ny + N[2] * nz) / N[0]; /* along the panel, not straight out */
      P[0] = hatch_mix(w, sort_at(m, p, q[0], hm, 0), sort_at(m, p, q[1], hm, 0), sort_at(m, p, q[2], hm, 0)) + out * x;
      P[1] = y + out * ny;
      P[2] = z + out * nz;
      l = r < h->n_rings ? sqrt(x * x + ny * ny + nz * nz) : 1.0;
      T[0] = x / l;
      T[1] = ny / l;
      T[2] = nz / l;
      X[0] = hs * (N[1] * T[2] - N[2] * T[1]); /* the frame turned about the outline's direction */
      X[1] = hs * (N[2] * T[0] - N[0] * T[2]);
      X[2] = hs * (N[0] * T[1] - N[1] * T[0]);
      f[0] = hc * a[0] + X[0] * a[3] + X[1] * a[2] - X[2] * a[1];
      f[1] = hc * a[1] - X[0] * a[2] + X[1] * a[3] + X[2] * a[0];
      f[2] = hc * a[2] + X[0] * a[1] - X[1] * a[0] + X[2] * a[3];
      f[3] = hc * a[3] - X[0] * a[0] - X[1] * a[1] - X[2] * a[2];
      for (k = 0; k < 3; ++k) loc[k] = P[k] - deep * N[k] - cen[k];
      l = sqrt(loc[0] * loc[0] + loc[1] * loc[1] + loc[2] * loc[2]);
      if (!(l > 0) || l > hm) return -1;
      for (k = 0; k < 3; ++k) set16(v + 2 * k, tip_s16(loc[k] / l));
      set16(v + 6, tip_s16(l / hm));
      memcpy(v + 8, vx + (size_t)h->ink * 32 + 8, 4);
      for (k = 0; k < 2 && g->kind != 2; ++k) {
        const double uv = op->tip[1 + 2 * k] + op->tip[2 + 2 * k] * P[2 - k];
        const double raw = nearbyint((uv - f32_at(t + 8 * k)) / f32_at(t + 8 * k + 4) * 65535.0);
        const uint32_t n = raw <= 0.0 ? 0u : raw >= 65535.0 ? 65535u : (uint32_t)raw;
        v[8 + 2 * k] = (uint8_t)(n >> 8);
        v[9 + 2 * k] = (uint8_t)n;
      }
      memcpy(v + 12, q[0] + 12, 4);
      for (c = 0; c < 4; ++c) set16(v + 16 + 2 * c, tip_s16(f[c]));
      for (c = 0; c < 4; ++c) {
        set16(v + 24 + 2 * c, (int16_t)nearbyint(hatch_mix(w, hatch_s16(q[0] + 24 + 2 * c), hatch_s16(q[1] + 24 + 2 * c),
                                                           hatch_s16(q[2] + 24 + 2 * c))));
      }
      for (c = 0; c < 3; ++c) { /* the damage word: x, the amount, z, 11, 11 and 10 bits, signed */
        const int bits = c < 2 ? 11 : 10;
        double g3[3];
        for (k = 0; k < 3; ++k) {
          int b = (int)(be32(dx + (size_t)at[k] * 4) >> (11 * c) & ((1u << bits) - 1u));
          if (b >> (bits - 1)) b -= 1 << bits;
          g3[k] = b;
        }
        word |= ((uint32_t)(int32_t)nearbyint(hatch_mix(w, g3[0], g3[1], g3[2])) & ((1u << bits) - 1u)) << (11 * c);
      }
      dmg[0] = (uint8_t)(word >> 24);
      dmg[1] = (uint8_t)(word >> 16);
      dmg[2] = (uint8_t)(word >> 8);
      dmg[3] = (uint8_t)word;
    }
  }
  return 0;
}

/* The indices of subsection sub (role 0 panel, 1 flap, 2 gap) of one LOD: its strips without the triangles in the box, then the new
 * ones, whose first vertex is `base`. The triangles left out; -1 on a fault. */
static long hatch_indices(const Model* m, const Part* p, const Pool* pool, const CarfixOp* op, const CarfixHatch* h, const Sub* sub,
                          int role, uint32_t base, Strips* o) {
  const int32_t n = h->n_steps;
  const double box[4] = {h->box[0] / 1e5, h->box[1] / 1e5, h->box[2] / 1e5, h->box[3] / 1e5};
  double hm = 0.0;
  int32_t at, first, c, i, j;
  long gone = 0;
  int k, r, stop;
  for (k = 0; k < 3; ++k) {
    const double b = f32_at(m->d + p->start + 28 + 4 * k);
    hm += b * b;
  }
  hm = sqrt(hm);
  for (at = 0; (c = next_strip(m, sub, at, &first)) != 0; at = first + c) {
    int open = 0;
    for (i = 0; i + 2 < c; ++i) {
      uint32_t x[3];
      double t[6];
      int off = 1;
      for (k = 0; k < 3; ++k) {
        const uint8_t* v;
        x[k] = sub_index(m, sub, first + i + k, &stop);
        if (x[k] >= pool->count) return -1;
        v = m->d + pool->data + (size_t)x[k] * 32;
        t[2 * k] = sort_at(m, p, v, hm, 2);
        t[2 * k + 1] = sort_at(m, p, v, hm, 1);
        off = off && sort_at(m, p, v, hm, 0) > op->tip[0];
      }
      if (off && x[0] != x[1] && x[1] != x[2] && x[0] != x[2] && hatch_meets(t, box)) {
        ++gone;
        open = 0;
        continue;
      }
      if (!open) {
        strip_new(o);
        if (i & 1) strip_put(o, x[0]); /* an odd triangle first: its winding kept */
        strip_put(o, x[0]);
        strip_put(o, x[1]);
      }
      strip_put(o, x[2]);
      open = 1;
    }
  }
  for (i = 0, stop = 1; role == 0 && i < h->n_panel; ++i) {
    const int32_t v = h->panel[i];
    if (v == HATCH_END) {
      stop = 1;
      continue;
    }
    if (v >= 0 ? (uint32_t)v >= pool->count : -1 - v >= n + h->n_loose) return -1;
    if (stop) strip_new(o);
    stop = 0;
    strip_put(o, v >= 0 ? (uint32_t)v : base + (uint32_t)(-1 - v < n ? -1 - v : (h->n_rings - 1) * n - 1 - v));
  }
  for (r = 0; r + 1 < h->n_rings; ++r) { /* from ring to ring */
    if (h->rings[r].kind != role || h->rings[r + 1].kind != role) continue;
    strip_new(o);
    for (j = 0; j <= n; ++j) {
      strip_put(o, base + (uint32_t)(r * n + j % n));
      strip_put(o, base + (uint32_t)((r + 1) * n + j % n));
    }
  }
  if (role == 1) { /* the flap inside its last ring, side to side: step j and step n - 1 - j lie at one height */
    const uint32_t last = base + (uint32_t)((h->n_rings - 1) * n);
    strip_new(o);
    for (j = 0; j < n / 2; ++j) {
      strip_put(o, last + (uint32_t)j);
      strip_put(o, last + (uint32_t)(n - 1 - j));
    }
  }
  return gone;
}

/* FM4CARFIX_HATCH on part pi of m (file `top`). Without w: the check. With w: the whole part written. */
static int hatch_part(Wr* w, const Model* m, int pi, int top, const CarfixOp* op, char* err, size_t err_size) {
  const uint8_t* d = m->d;
  const Part* p = &m->parts[pi];
  const Pool *vp = top ? &p->pool_lod0 : &p->pool_lod, *dp = top ? &p->aux_lod0 : &p->aux_lod;
  const Sub* subs[8][3];
  uint32_t base[9], fresh;
  uint8_t *v = NULL, *g = NULL;
  Strips o;
  int i, k, s, x, rc = -1;
  o.d = NULL;
  if (!vp->count || vp->stride != 32 || !p->flag || dp->count != vp->count || dp->stride != 4 || op->n_hatches > 8) {
    snprintf(err, err_size, "%s is not of a shape for a flap", op->a);
    return -1;
  }
  base[0] = vp->count;
  for (i = 0; i < op->n_hatches; ++i) {
    const CarfixHatch* h = &op->hatches[i];
    const char* mats[3];
    mats[0] = op->b;
    mats[1] = op->c;
    mats[2] = op->d;
    base[i + 1] = base[i] + (uint32_t)(h->n_rings * h->n_steps + h->n_loose);
    for (k = 0; k < 3; ++k) {
      subs[i][k] = NULL;
      for (s = 0; s < p->n_subs; ++s) {
        const Sub* sub = &p->subs[s];
        if (sub->lod != h->lod || !mat_is(m, sub, mats[k])) continue;
        if (subs[i][k] || (sub->lod == 0) != top || sub->ib_version >= 4 || be32(d + sub->mat + sub->mat_len + 4) != 6) {
          snprintf(err, err_size, "%s's %s can't be cut at LOD%d", op->a, mats[k], (int)h->lod);
          return -1;
        }
        subs[i][k] = sub;
      }
      if (!subs[i][k]) {
        snprintf(err, err_size, "no %s in %s at LOD%d", mats[k], op->a, (int)h->lod);
        return -1;
      }
    }
  }
  fresh = base[op->n_hatches] - base[0];
  if (!top && base[op->n_hatches] >= 0xFFFFu) {
    snprintf(err, err_size, "%s has no room for a flap", op->a);
    return -1;
  }
  o.cap = 65536;
  for (s = 0; s < p->n_subs; ++s) o.cap += 4 * (size_t)p->subs[s].ib_count;
  o.d = (uint32_t*)malloc(sizeof(uint32_t) * o.cap);
  v = (uint8_t*)malloc((size_t)fresh * 32);
  g = (uint8_t*)malloc((size_t)fresh * 4);
  if (!o.d || !v || !g) {
    snprintf(err, err_size, "out of memory");
    goto out;
  }
  for (i = 0; i < op->n_hatches; ++i) {
    const size_t from = base[i] - base[0];
    if (hatch_vertices(m, p, vp, dp, op, &op->hatches[i], subs[i], v + from * 32, g + from * 4) != 0) {
      snprintf(err, err_size, "%s has no panel for a flap at LOD%d", op->a, (int)op->hatches[i].lod);
      goto out;
    }
  }
  if (w) {
    put(w, d + p->start, p->pool_lod.start - p->start);
    for (x = 0; x < 2; ++x) { /* the two pools, the subsections between them */
      const Pool* q = x ? &p->pool_lod0 : &p->pool_lod;
      if ((x == 1) == top) {
        put_pool_head(w, m, q, q->count + fresh);
        put(w, d + q->data, q->end - q->data);
        put(w, v, (size_t)fresh * 32);
      } else {
        put(w, d + q->start, q->end - q->start);
      }
      if (x == 0) put(w, d + q->end, p->subs_count_at + 4 - q->end);
      for (s = 0; x == 0 && s < p->n_subs; ++s) {
        const Sub* sub = &p->subs[s];
        size_t j;
        for (i = 0, k = 3; i < op->n_hatches; ++i) {
          for (k = 0; k < 3 && subs[i][k] != sub; ++k) {
          }
          if (k < 3) break;
        }
        if (k == 3) {
          put(w, d + sub->start, sub->end - sub->start);
          continue;
        }
        o.n = 0;
        o.stop = sub->ib_size == 2 ? 0xFFFFu : 0x00FFFFFFu;
        if (hatch_indices(m, p, vp, op, &op->hatches[i], sub, k, base[i], &o) < 0 || o.n > o.cap) {
          snprintf(err, err_size, "%s's strips can't be cut at LOD%d", op->a, (int)sub->lod);
          goto out;
        }
        put(w, d + sub->start, sub->ib - sub->start);
        put_u32(w, sub->ib_version);
        put_u32(w, (uint32_t)o.n);
        put_u32(w, (uint32_t)sub->ib_size);
        for (j = 0; j < o.n; ++j) hatch_index(w, o.d[j], sub->ib_size);
        put(w, d + sub->tail, 4);
      }
    }
    put(w, d + p->after_pool_lod0, 5);
    for (x = 0; x < 2; ++x) {
      const Pool* q = x ? &p->aux_lod0 : &p->aux_lod;
      if ((x == 1) == top) {
        put_pool_head(w, m, q, q->count + fresh);
        put(w, d + q->data, q->end - q->data);
        put(w, g, (size_t)fresh * 4);
      } else {
        put(w, d + q->start, q->end - q->start);
      }
    }
  } else {
    for (i = 0; i < op->n_hatches; ++i) {
      long gone;
      o.n = 0;
      o.stop = 0;
      gone = hatch_indices(m, p, vp, op, &op->hatches[i], subs[i][1], 1, base[i], &o);
      if (gone <= 0 || o.n > o.cap) {
        snprintf(err, err_size, "no flap in %s at LOD%d", op->a, (int)op->hatches[i].lod);
        goto out;
      }
    }
  }
  rc = 0;
out:
  free(o.d);
  free(v);
  free(g);
  return rc;
}

/* FM4CARFIX_MATERIAL on part p of m: how many subsections it has of the operation's material. With w: the part written, those
 * in the new one. */
static int material_part(Wr* w, const Model* m, const Part* p, const CarfixOp* op) {
  size_t from = p->start;
  int s, n = 0;
  for (s = 0; s < p->n_subs; ++s) {
    const Sub* sub = &p->subs[s];
    if (!mat_is(m, sub, op->b)) continue;
    ++n;
    if (!w) continue;
    put(w, m->d + from, sub->mat - 4 - from);
    put_u32(w, (uint32_t)strlen(op->c));
    put(w, op->c, strlen(op->c));
    from = sub->mat + sub->mat_len;
  }
  if (w) put(w, m->d + from, p->end - from);
  return n;
}

/* ---------------------------------------------------------------------------------------------------------------
 * Shader settings: <ShaderSettings><material><parameter value="..."/>...</material>...</ShaderSettings> */

typedef struct {
  size_t at, end; /* the tag, '<' to behind '>' */
  const char* name;
  size_t len;
  int close, empty; /* </name>, <name/> */
} Tag;

/* The next tag from *at on, comments and <? ?> skipped: 1 and *at behind it, 0 at the end, -1 for text that isn't XML of this kind. */
static int next_tag(const char* d, size_t n, size_t* at, Tag* t) {
  size_t i = *at;
  for (;;) {
    while (i < n && d[i] != '<') {
      if (d[i] == '>' || d[i] == 0) return -1;
      ++i;
    }
    if (i >= n) return 0;
    if (n - i >= 4 && memcmp(d + i, "<!--", 4) == 0) {
      for (i += 4; n - i >= 3 && memcmp(d + i, "-->", 3) != 0; ++i) {
      }
      if (n - i < 3) return -1;
      i += 3;
    } else if (n - i >= 2 && d[i + 1] == '?') {
      for (i += 2; n - i >= 2 && memcmp(d + i, "?>", 2) != 0; ++i) {
      }
      if (n - i < 2) return -1;
      i += 2;
    } else {
      break;
    }
  }
  t->at = i++;
  t->close = i < n && d[i] == '/';
  if (t->close) ++i;
  t->name = d + i;
  while (i < n && ((d[i] >= 'a' && d[i] <= 'z') || (d[i] >= 'A' && d[i] <= 'Z') || (d[i] >= '0' && d[i] <= '9') || d[i] == '_')) ++i;
  t->len = (size_t)(d + i - t->name);
  if (!t->len) return -1;
  for (; i < n && d[i] != '>'; ++i) {
    if (d[i] == '<' || d[i] == 0) return -1;
    if (d[i] == '"') {
      for (++i; i < n && d[i] != '"'; ++i) {
      }
    }
  }
  if (i >= n) return -1;
  t->empty = !t->close && d[i - 1] == '/';
  t->end = *at = i + 1;
  return 1;
}

static int tag_is(const Tag* t, const char* name) { return t->len == strlen(name) && memcmp(t->name, name, t->len) == 0; }

/* Where a new line goes in ahead of the tag at `at`: the start of its line, or the tag itself when something stands before it. */
static size_t line_start(const char* d, size_t at) {
  size_t i = at;
  while (i > 0 && (d[i - 1] == ' ' || d[i - 1] == '\t')) --i;
  return i == 0 || d[i - 1] == '\n' ? i : at;
}

/* One number set in a settings text (n 0: none yet): the last block of the material (the one that counts when there are several) gets
 * the parameter, in the place of the one it has; without a block, a new one at the end. The rest as it is. 0, or -1 with err. */
static int settings_set(const char* d, size_t n, const CarfixSet* set, Wr* w, char* err, size_t err_size) {
  static const char kNone[] = "<ShaderSettings>\r\n</ShaderSettings>\r\n";
  const char* nl;
  Tag open[8], t;
  size_t at = 0, from = 0, to = 0;
  int depth = 0, r, roots = 0, where = 0; /* 1: a new block; 2: a new parameter; 3: in the place of one */
  char line[256];
  int k;
  if (!n) {
    d = kNone;
    n = sizeof kNone - 1;
  }
  nl = memchr(d, '\r', n) ? "\r\n" : "\n";
  while ((r = next_tag(d, n, &at, &t)) == 1) {
    if (t.close) {
      if (!depth || t.len != open[depth - 1].len || memcmp(t.name, open[depth - 1].name, t.len) != 0) break;
      --depth;
      if (depth == 1 && tag_is(&t, set->material) && where < 2) {
        from = to = line_start(d, t.at);
        where = 2;
      }
      if (depth == 0 && !where) {
        from = to = line_start(d, t.at);
        where = 1;
      }
      continue;
    }
    if (depth == 0 && (roots++ || !tag_is(&t, "ShaderSettings"))) break;
    if (depth == 1 && tag_is(&t, set->material)) {
      where = 0;
      if (t.empty) break;
    }
    if (depth == 2 && open[1].len == strlen(set->material) && memcmp(open[1].name, set->material, open[1].len) == 0 &&
        tag_is(&t, set->parameter)) {
      if (!t.empty) break;
      from = t.at;
      to = t.end;
      where = 3;
    }
    if (t.empty) continue;
    if (depth == 8) break;
    open[depth++] = t;
  }
  if (r != 0 || depth || !where) {
    snprintf(err, err_size, "the shader settings can't be read (at %d of %d)", (int)at, (int)n);
    return -1;
  }
  k = where == 1   ? snprintf(line, sizeof line, "  <%s>%s    <%s value=\"%s\"/>%s  </%s>%s", set->material, nl, set->parameter,
                              set->value, nl, set->material, nl)
      : where == 2 ? snprintf(line, sizeof line, "    <%s value=\"%s\"/>%s", set->parameter, set->value, nl)
                   : snprintf(line, sizeof line, "<%s value=\"%s\"/>", set->parameter, set->value);
  if (k < 0 || (size_t)k >= sizeof line) {
    snprintf(err, err_size, "too long a setting");
    return -1;
  }
  put(w, d, from);
  put(w, line, (size_t)k);
  put(w, d + to, n - to);
  return 0;
}

static int settings_sets(const uint8_t* src, size_t n, const CarfixSet* sets, int n_sets, uint8_t* out, size_t out_cap, size_t* out_size,
                         char* err, size_t err_size) {
  Wr w[2];
  int k, rc = -1;
  const size_t cap = n + 256 * (size_t)n_sets + 256;
  if (err && err_size) err[0] = 0;
  w[0].d = (uint8_t*)malloc(cap);
  w[1].d = (uint8_t*)malloc(cap);
  w[0].cap = w[1].cap = cap;
  w[0].bad = w[1].bad = 0;
  w[0].n = 0;
  if (!w[0].d || !w[1].d) {
    snprintf(err, err_size, "out of memory");
    goto out;
  }
  put(&w[0], src, n);
  for (k = 0; k < n_sets; ++k) {
    w[(k + 1) & 1].n = 0;
    if (settings_set((const char*)w[k & 1].d, w[k & 1].n, &sets[k], &w[(k + 1) & 1], err, err_size) != 0) goto out;
  }
  k = n_sets & 1;
  if (w[0].bad || w[1].bad || w[k].n > out_cap) {
    snprintf(err, err_size, "the shader settings do not fit");
    goto out;
  }
  memcpy(out, w[k].d, w[k].n);
  *out_size = w[k].n;
  rc = 0;
out:
  free(w[0].d);
  free(w[1].d);
  return rc;
}

/* ---------------------------------------------------------------------------------------------------------------
 * Sheets (.xds: a 0x34-byte header, big-endian, whose last six u32 are the GPU's texture fetch constant; then the levels) */

#define XDS_HEADER 0x34
#define XDS_FETCH 0x1C

static uint32_t sheet_u32(const uint8_t* p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

/* The byte offset of block (x, y) of a tiled level of 16-byte blocks, `pitch` blocks wide (a multiple of 32). */
static size_t sheet_tiled(uint32_t x, uint32_t y, uint32_t pitch) {
  const uint32_t macro = ((x >> 5) + (y >> 5) * (pitch >> 5)) << 11;
  const uint32_t micro = ((x & 7) + ((y & 0xE) << 2)) << 4;
  const uint32_t offset = macro + ((micro & ~0xFu) << 1) + (micro & 0xF) + ((y & 1) << 4);
  return ((size_t)(offset & ~0x1FFu) << 3) + ((y & 16) << 7) + ((offset & 0x1C0) << 2) +
         (((((y & 8) >> 2) + (x >> 3)) & 3) << 6) + (offset & 0x3F);
}

/* The boxes of `from` into a copy of `src`, at the levels 0 to `last`: every 4 x 4 block a box touches. Both must be tiled DXT5 sheets with
 * the same header and size, their sides powers of two, and have those levels outside the packed tail. */
static int sheet_copy(const uint8_t* src, size_t n, const uint8_t* from, size_t from_n, const int32_t (*boxes)[4], int n_boxes, int32_t last,
                      uint8_t* out, size_t out_cap, size_t* out_size, char* err, size_t err_size) {
  uint32_t f[6], w, h, side, k;
  size_t mips;
  int32_t l;
  int b;
  if (n < XDS_HEADER || n != from_n || memcmp(src, from, XDS_HEADER) != 0) {
    snprintf(err, err_size, "the two sheets are not alike");
    return -1;
  }
  for (k = 0; k < 6; ++k) f[k] = sheet_u32(src + XDS_FETCH + 4 * k);
  w = (f[2] & 0x1FFF) + 1;
  h = ((f[2] >> 13) & 0x1FFF) + 1;
  side = w < h ? w : h;
  if ((f[0] & 3) != 2 || !(f[0] >> 31) || ((f[1] & 0x3F) != 20 && (f[1] & 0x3F) != 53) || f[1] >> 12 || ((f[5] >> 9) & 3) != 1 || (w & (w - 1)) || (h & (h - 1)) ||
      side < 128 || ((f[0] >> 22) & 0x1FF) << 5 != w) {
    snprintf(err, err_size, "not a sheet of the expected kind");
    return -1;
  }
  if (n_boxes < 1 || last < 0 || last > (int32_t)((f[4] >> 6) & 15) || side >> last <= 16) {
    snprintf(err, err_size, "no box, or no such level");
    return -1;
  }
  for (b = 0; b < n_boxes; ++b) {
    const int32_t* box = boxes[b];
    if (box[0] < 0 || box[1] < 0 || box[0] >= box[2] || box[1] >= box[3] || box[2] > (int32_t)w || box[3] > (int32_t)h) {
      snprintf(err, err_size, "a box is outside the sheet");
      return -1;
    }
  }
  if (out_cap < n) {
    snprintf(err, err_size, "the output does not fit");
    return -1;
  }
  memcpy(out, src, n);
  mips = XDS_HEADER + ((size_t)(f[5] >> 12) << 12);
  for (l = 0; l <= last; ++l) {
    const uint32_t bw = (w >> l) / 4, bh = (h >> l) / 4, pitch = (bw + 31) & ~31u, rows = (bh + 31) & ~31u;
    const int32_t q = 4 << l;
    const size_t base = l ? mips : XDS_HEADER, size = ((size_t)pitch * rows * 16 + 4095) & ~(size_t)4095;
    int32_t x, y;
    if (base > n || n - base < size) {
      snprintf(err, err_size, "a cut sheet");
      return -1;
    }
    for (b = 0; b < n_boxes; ++b) {
      for (y = boxes[b][1] / q; y * q < boxes[b][3]; ++y) {
        for (x = boxes[b][0] / q; x * q < boxes[b][2]; ++x) {
          const size_t at = base + sheet_tiled((uint32_t)x, (uint32_t)y, pitch);
          memcpy(out + at, from + at, 16);
        }
      }
    }
    if (l) mips += size;
  }
  *out_size = n;
  return 0;
}

/* ---------------------------------------------------------------------------------------------------------------
 * Interface */

FM4CARFIX_API int fm4carfix_version(void) { return FM4CARFIX_VERSION; }

FM4CARFIX_API int fm4carfix_count(void) { return N_ROWS; }

/* Row i's facts (static strings; package and zip "" for a Disc 1 car, an out hash "" for a file the row leaves as it
 * is); -1 for no such row. */
FM4CARFIX_API int fm4carfix_row(int i, const char** media, const char** package, const char** zip,
                                const char** lod0_sha256, const char** lod_sha256, const char** out0_sha256,
                                const char** out1_sha256, const char** cockpit_sha256, const char** out2_sha256) {
  if (i < 0 || i >= N_ROWS) return -1;
  if (media) *media = kRows[i].media;
  if (package) *package = kRows[i].package;
  if (zip) *zip = kRows[i].zip;
  if (lod0_sha256) *lod0_sha256 = kRows[i].lod0_sha256;
  if (lod_sha256) *lod_sha256 = kRows[i].lod_sha256;
  if (out0_sha256) *out0_sha256 = kRows[i].out0_sha256;
  if (out1_sha256) *out1_sha256 = kRows[i].out1_sha256;
  if (cockpit_sha256) *cockpit_sha256 = kRows[i].cockpit_sha256 ? kRows[i].cockpit_sha256 : "";
  if (out2_sha256) *out2_sha256 = kRows[i].out2_sha256 ? kRows[i].out2_sha256 : "";
  return 0;
}

/* Row i's shader settings file k: its name in the car's folder, the player's file's SHA-256 ("": the car has none) and the
 * result's; -1 when the row has no such one. */
FM4CARFIX_API int fm4carfix_settings(int i, int k, const char** name, const char** sha256, const char** out_sha256) {
  if (i < 0 || i >= N_ROWS || k < 0 || k >= kRows[i].n_settings) return -1;
  if (name) *name = kRows[i].settings[k].name;
  if (sha256) *sha256 = kRows[i].settings[k].sha256;
  if (out_sha256) *out_sha256 = kRows[i].settings[k].out_sha256;
  return 0;
}

/* That file made from the player's (src, n; n 0 when the car has none) into out (n + 65536 bytes are enough): 0 and *out_size, -1
 * with err. The hashes are the caller's check. */
FM4CARFIX_API int fm4carfix_settings_apply(int i, int k, const uint8_t* src, size_t n, uint8_t* out, size_t out_cap,
                                           size_t* out_size, char* err, size_t err_size) {
  if (i < 0 || i >= N_ROWS || k < 0 || k >= kRows[i].n_settings) {
    snprintf(err, err_size, "no settings %d of fix %d", k, i);
    return -1;
  }
  return settings_sets(src, n, kRows[i].settings[k].sets, kRows[i].settings[k].n_sets, out, out_cap, out_size, err, err_size);
}

/* The same with one number of the caller's own: proof on made-up files.*/
FM4CARFIX_API int fm4carfix_settings_set(const char* material, const char* parameter, const char* value, const uint8_t* src,
                                         size_t n, uint8_t* out, size_t out_cap, size_t* out_size, char* err, size_t err_size) {
  CarfixSet s;
  s.material = material;
  s.parameter = parameter;
  s.value = value;
  return settings_sets(src, n, &s, 1, out, out_cap, out_size, err, err_size);
}

/* Row i's sheet k: its name in the car's folder, the player's file's SHA-256, the sheet it takes from, that one's SHA-256 and the result's;
 * -1 when the row has no such one. */
FM4CARFIX_API int fm4carfix_sheets(int i, int k, const char** name, const char** sha256, const char** from, const char** from_sha256,
                                   const char** out_sha256) {
  if (i < 0 || i >= N_ROWS || k < 0 || k >= kRows[i].n_sheets) return -1;
  if (name) *name = kRows[i].sheets[k].name;
  if (sha256) *sha256 = kRows[i].sheets[k].sha256;
  if (from) *from = kRows[i].sheets[k].from;
  if (from_sha256) *from_sha256 = kRows[i].sheets[k].from_sha256;
  if (out_sha256) *out_sha256 = kRows[i].sheets[k].out_sha256;
  return 0;
}

/* That sheet made from the player's two (src, n; from, from_n) into out (n bytes are enough): 0 and *out_size, -1 with err. The hashes are
 * the caller's check. */
FM4CARFIX_API int fm4carfix_sheets_apply(int i, int k, const uint8_t* src, size_t n, const uint8_t* from, size_t from_n, uint8_t* out,
                                         size_t out_cap, size_t* out_size, char* err, size_t err_size) {
  if (i < 0 || i >= N_ROWS || k < 0 || k >= kRows[i].n_sheets) {
    snprintf(err, err_size, "no sheet %d of fix %d", k, i);
    return -1;
  }
  return sheet_copy(src, n, from, from_n, kRows[i].sheets[k].boxes, kRows[i].sheets[k].n_boxes, kRows[i].sheets[k].last, out, out_cap,
                    out_size, err, err_size);
}

/* The same with boxes of the caller's own: proof on made-up files.*/
FM4CARFIX_API int fm4carfix_sheets_copy(const int32_t (*boxes)[4], int n_boxes, int32_t last, const uint8_t* src, size_t n,
                                        const uint8_t* from, size_t from_n, uint8_t* out, size_t out_cap, size_t* out_size, char* err,
                                        size_t err_size) {
  return sheet_copy(src, n, from, from_n, boxes, n_boxes, last, out, out_cap, out_size, err, err_size);
}

/* Room enough for row i's output, any file, from model files of these sizes. */
FM4CARFIX_API size_t fm4carfix_bound(int i, size_t lod0_size, size_t lod_size, size_t cockpit_size) {
  (void)i;
  return 2 * lod0_size + 2 * lod_size + cockpit_size + 65536;
}

/* FM4CARFIX_UV_POINT's check: the part `a` of m and how many subsections of material `b` it has (-1: no such part). */
static int uv_point_count(const Model* m, const CarfixOp* op) {
  const int pi = find_part(m, op->a);
  const size_t len = strlen(op->b);
  int s, n = 0;
  if (pi < 0) return -1;
  for (s = 0; s < m->parts[pi].n_subs; ++s) {
    const Sub* sub = &m->parts[pi].subs[s];
    n += sub->mat_len == len && memcmp(m->d + sub->mat, op->b, len) == 0;
  }
  return n;
}

/* FM4CARFIX_UV_POINT on part p of m, just written to out at out_base with its bytes after the name moved by delta (a
 * rename): each matching subsection's UV0 transform rewritten in place. */
static void uv_point_write(uint8_t* out, size_t out_base, long delta, const Model* m, const Part* p, const CarfixOp* op) {
  const size_t len = strlen(op->b);
  int s;
  for (s = 0; s < p->n_subs; ++s) {
    const Sub* sub = &p->subs[s];
    Wr w;
    if (sub->mat_len != len || memcmp(m->d + sub->mat, op->b, len) != 0) continue;
    w.d = out;
    w.n = (size_t)((long)(out_base + (sub->uvx - p->start)) + delta);
    w.cap = w.n + 16;
    w.bad = 0;
    put_f32(&w, (float)op->u);
    put_f32(&w, 0.0f);
    put_f32(&w, (float)op->v);
    put_f32(&w, 0.0f);
  }
}

static int apply_row(const CarfixRow* row, int file, const uint8_t* lod0, size_t lod0_size, const uint8_t* lod, size_t lod_size,
                     const uint8_t* cockpit, size_t cockpit_size, uint8_t* out, size_t out_cap, size_t* out_size, char* err,
                     size_t err_size) {
  Model top, lo, ck;
  const Model *m, *other;
  Wr w, pw;
  NewSub* ns = NULL;
  int n_ns = 0, n_new = 0, o, pi, rc = -1, any = 0;
  const char* new_names[64];
  int32_t lods[64];
  int n_lods = 0;
  uint32_t li;
  pw.d = NULL;
  ck.parts = NULL;
  if (err && err_size) err[0] = 0;
  for (o = 0; o < row->n_ops; ++o) any |= row->ops[o].file == file;
  if (!any) {
    *out_size = 0;
    return 1;
  }
  if (file == FILE_COCKPIT && !cockpit) {
    snprintf(err, err_size, "no cockpit model given");
    return -1;
  }
  if (read_model(lod0, lod0_size, &top, err, err_size) != 0) return -1;
  if (read_model(lod, lod_size, &lo, err, err_size) != 0) {
    free(top.parts);
    return -1;
  }
  if (file == FILE_COCKPIT && read_model(cockpit, cockpit_size, &ck, err, err_size) != 0) {
    free(top.parts);
    free(lo.parts);
    return -1;
  }
  m = file == FILE_TOP ? &top : file == FILE_LOWER ? &lo : &ck;
  other = file == FILE_LOWER ? &top : &lo;
  ns = (NewSub*)calloc(MAX_NEW_SUBS, sizeof(NewSub));
  pw.cap = 2 * (lod0_size + lod_size) + 65536;
  pw.d = (uint8_t*)malloc(pw.cap);
  pw.n = 0;
  pw.bad = 0;
  if (!ns || !pw.d) {
    snprintf(err, err_size, "out of memory");
    goto done;
  }
  /* The new parts first, into a buffer of their own: their subsections are needed for the draw lists, which come
   * before the parts. */
  for (o = 0; o < row->n_ops; ++o) {
    const CarfixOp* op = &row->ops[o];
    int k;
    if (op->file != file) continue;
    if (op->kind == FM4CARFIX_UV_POINT) {
      const int n = uv_point_count(m, op);
      if (n <= 0) {
        snprintf(err, err_size, "no %s subsection in %s", op->b, op->a);
        goto done;
      }
      continue;
    }
    if (file == FILE_COCKPIT && op->kind != FM4CARFIX_SWATCH) {
      snprintf(err, err_size, "only UV points and swatches on the cockpit model");
      goto done;
    }
    if (op->kind == FM4CARFIX_STRIPS || op->kind == FM4CARFIX_PATCH || op->kind == FM4CARFIX_GRAFT) {
      const int sp = find_part(m, op->a);
      int x;
      if (sp < 0) {
        snprintf(err, err_size, "no %s", op->a);
        goto done;
      }
      for (x = 0; x < row->n_ops; ++x) { /* the part is written whole by this operation */
        const CarfixOp* q = &row->ops[x];
        if (x != o && q->file == file && find_part(m, q->a) == sp &&
            (q->kind == FM4CARFIX_STRIPS || q->kind == FM4CARFIX_PATCH || q->kind == FM4CARFIX_RENAME ||
             q->kind == FM4CARFIX_UV_POINT || q->kind == FM4CARFIX_GRAFT || op->kind == FM4CARFIX_GRAFT)) {
          snprintf(err, err_size, "two changes of %s", op->a);
          goto done;
        }
      }
      if ((op->kind == FM4CARFIX_GRAFT ? graft_part(NULL, m, sp, file == FILE_TOP, op, ns, &n_ns, err, err_size)
                                       : strips_part(NULL, m, sp, op, ns, &n_ns, err, err_size)) != 0)
        goto done;
      continue;
    }
    if (op->kind == FM4CARFIX_SORT || op->kind == FM4CARFIX_SWATCH) {
      const int sp = find_part(m, op->a);
      int x;
      for (x = 0; sp >= 0 && x < row->n_ops; ++x) { /* the part is written whole by this operation */
        const CarfixOp* q = &row->ops[x];
        if (x != o && q->file == file && q->kind != FM4CARFIX_POINT && find_part(m, q->a) == sp) break;
      }
      if (sp < 0 || x < row->n_ops) {
        snprintf(err, err_size, sp < 0 ? "no %s" : "two changes of %s", op->a);
        goto done;
      }
      if (sort_part(NULL, m, sp, op, ns, &n_ns, err, err_size) != 0) goto done;
      continue;
    }
    if (op->kind == FM4CARFIX_HATCH) {
      const int hp = find_part(m, op->a);
      int x;
      for (x = 0; hp >= 0 && x < row->n_ops; ++x) { /* the part is written whole by this operation */
        const CarfixOp* q = &row->ops[x];
        if (x != o && q->file == file && q->kind != FM4CARFIX_POINT && find_part(m, q->a) == hp) break;
      }
      if (hp < 0 || x < row->n_ops) {
        snprintf(err, err_size, hp < 0 ? "no %s" : "two changes of %s", op->a);
        goto done;
      }
      if (hatch_part(NULL, m, hp, file == FILE_TOP, op, err, err_size) != 0) goto done;
      continue;
    }
    if (op->kind == FM4CARFIX_MATERIAL) {
      const int mp = find_part(m, op->a);
      int x;
      for (x = 0; mp >= 0 && x < row->n_ops; ++x) { /* the part is written whole by this operation */
        const CarfixOp* q = &row->ops[x];
        if (x != o && q->file == file && find_part(m, q->a) == mp &&
            (q->kind == FM4CARFIX_STRIPS || q->kind == FM4CARFIX_PATCH || q->kind == FM4CARFIX_RENAME ||
             q->kind == FM4CARFIX_UV_POINT || q->kind == FM4CARFIX_WIDEN || q->kind == FM4CARFIX_SQUEEZE ||
             q->kind == FM4CARFIX_PUSH || q->kind == FM4CARFIX_MATERIAL || q->kind == FM4CARFIX_LAYOUT))
          break;
      }
      if (mp < 0 || x < row->n_ops) {
        snprintf(err, err_size, mp < 0 ? "no %s" : "two changes of %s", op->a);
        goto done;
      }
      if (material_part(NULL, m, &m->parts[mp], op) == 0 ||
          is_transparent((const uint8_t*)op->b, (uint32_t)strlen(op->b)) !=
              is_transparent((const uint8_t*)op->c, (uint32_t)strlen(op->c))) {
        snprintf(err, err_size, "no %s of %s that can be %s", op->b, op->a, op->c);
        goto done;
      }
      continue;
    }
    if (op->kind == FM4CARFIX_POINT) {
      if (op->u >= m->n_points) {
        snprintf(err, err_size, "no exhaust point %d", (int)op->u);
        goto done;
      }
      continue;
    }
    if (op->kind == FM4CARFIX_WIDEN || op->kind == FM4CARFIX_SQUEEZE || op->kind == FM4CARFIX_PUSH || op->kind == FM4CARFIX_LAYOUT) {
      const int wp = find_part(m, op->a);
      int x;
      for (x = 0; wp >= 0 && x < row->n_ops; ++x) { /* its vertices are changed in place, the part as it was read */
        const CarfixOp* q = &row->ops[x];
        if (x != o && q->file == file && find_part(m, q->a) == wp &&
            (q->kind == FM4CARFIX_STRIPS || q->kind == FM4CARFIX_PATCH || q->kind == FM4CARFIX_RENAME ||
             q->kind == FM4CARFIX_WIDEN || q->kind == FM4CARFIX_LAYOUT || op->kind == FM4CARFIX_LAYOUT ||
             (q->kind == FM4CARFIX_SQUEEZE && op->kind != FM4CARFIX_SQUEEZE) ||
             (q->kind == FM4CARFIX_PUSH && op->kind != FM4CARFIX_PUSH)))
          break; /* several squeezes or pushes of one part: each its own box */
      }
      if (wp < 0 || x < row->n_ops) {
        snprintf(err, err_size, wp < 0 ? "no %s" : "two changes of %s", op->a);
        goto done;
      }
      continue;
    }
    if (op->kind == FM4CARFIX_RENAME) {
      if (find_part(m, op->a) < 0 || strlen(op->b) > 255) {
        snprintf(err, err_size, "no %s to rename", op->a);
        goto done;
      }
      continue;
    }
    if (op->kind != FM4CARFIX_LOD1_TO_LOD0 && op->kind != FM4CARFIX_COPY_MOVE && op->kind != FM4CARFIX_TIP &&
        op->kind != FM4CARFIX_PLACE && op->kind != FM4CARFIX_MIRROR && op->kind != FM4CARFIX_PIECES) {
      snprintf(err, err_size, "an unknown operation");
      goto done;
    }
    {
      const char* name = op->kind == FM4CARFIX_LOD1_TO_LOD0 ? op->a : op->b;
      if (find_part(m, name) >= 0 || strlen(name) > 255 || n_new >= 64) {
        snprintf(err, err_size, "%s is in the file already", name);
        goto done;
      }
      for (k = 0; k < n_new; ++k) {
        if (strcmp(new_names[k], name) == 0) {
          snprintf(err, err_size, "%s is made twice", name);
          goto done;
        }
      }
      new_names[n_new] = name;
    }
    if (op->kind == FM4CARFIX_LOD1_TO_LOD0) {
      const int sp = find_part(&lo, op->a), up = find_part(&top, op->b);
      if (file != FILE_TOP || sp < 0 || up < 0) {
        snprintf(err, err_size, "no %s to copy, or no %s", op->a, op->b);
        goto done;
      }
      if (write_lod1_part(&pw, &lo, &lo.parts[sp], &top, up, n_new, ns, &n_ns, err, err_size) != 0) goto done;
    } else if (op->kind == FM4CARFIX_TIP) {
      const int sp = find_part(m, op->a);
      if (sp < 0 || !op->tip) {
        snprintf(err, err_size, "no %s to copy", op->a);
        goto done;
      }
      if (write_tip_part(&pw, m, &m->parts[sp], file == FILE_TOP, op, n_new, ns, &n_ns, err, err_size) != 0)
        goto done;
    } else if (op->kind == FM4CARFIX_PLACE || op->kind == FM4CARFIX_MIRROR) {
      const int sp = find_part(m, op->a);
      if (sp < 0 || !op->tip) {
        snprintf(err, err_size, "no %s to copy", op->a);
        goto done;
      }
      if (write_placed_part(&pw, m, &m->parts[sp], op, n_new, ns, &n_ns, err, err_size) != 0) goto done;
    } else if (op->kind == FM4CARFIX_PIECES) {
      if (write_pieces_part(&pw, m, file == FILE_TOP, op, n_new, ns, &n_ns, err, err_size) != 0) goto done;
    } else {
      const int sp = find_part(m, op->a), fp = find_part(other, op->c), tp = find_part(other, op->d);
      if (sp < 0 || fp < 0 || tp < 0) {
        snprintf(err, err_size, "no %s to copy, or no %s / %s in the other file", op->a, op->c, op->d);
        goto done;
      }
      if (write_moved_part(&pw, m, &m->parts[sp], op->b, other, &other->parts[fp], &other->parts[tp], n_new, ns,
                           &n_ns, err, err_size) != 0)
        goto done;
    }
    ++n_new;
  }
  if (pw.bad) {
    snprintf(err, err_size, "the new parts do not fit");
    goto done;
  }
  /* The file's LODs in order (the reference: every subsection's LOD, the new ones included), one draw-list pair each. */
  for (pi = 0; pi <= m->n_parts; ++pi) {
    int s, n = pi < m->n_parts ? m->parts[pi].n_subs : n_ns;
    for (s = 0; s < n; ++s) {
      const int32_t lv = pi < m->n_parts ? m->parts[pi].subs[s].lod : ns[s].lod;
      int a, b;
      for (a = 0; a < n_lods && lods[a] < lv; ++a) {
      }
      if (a < n_lods && lods[a] == lv) continue;
      if (n_lods >= 64) {
        snprintf(err, err_size, "too many LODs");
        goto done;
      }
      for (b = n_lods; b > a; --b) lods[b] = lods[b - 1];
      lods[a] = lv;
      ++n_lods;
    }
  }
  /* the output: head .. lists */
  w.d = out;
  w.cap = out_cap;
  w.n = 0;
  w.bad = 0;
  put(&w, m->d, m->lists_k_at + 4);
  for (o = 0; o < row->n_ops && !w.bad; ++o) {
    const CarfixOp* op = &row->ops[o];
    Wr q;
    int k;
    if (op->file != file || op->kind != FM4CARFIX_POINT) continue;
    q.d = out;
    q.n = m->points_at + (size_t)op->u * POINT_SIZE + POINT_PLACE;
    q.cap = q.n + 12;
    q.bad = 0;
    for (k = 0; k < 3; ++k) put_f32(&q, (float)op->tip[k]);
  }
  for (li = 0; li < 2 * m->k; ++li) {
    uint32_t add = 0;
    int s, pass;
    for (pass = 0; pass < 2; ++pass) {
      if (pass == 1) {
        put_u32(&w, m->list_len[li] + add);
        put(&w, m->d + m->lists_at[li] + 4, (size_t)4 * m->list_len[li]);
      }
      for (s = 0; s < n_ns; ++s) {
        int x;
        uint32_t target;
        for (x = 0; x < n_lods && lods[x] != ns[s].lod; ++x) {
        }
        if ((uint32_t)x >= m->k) {
          snprintf(err, err_size, "LOD%d has no draw list", (int)ns[s].lod);
          goto done;
        }
        target = is_transparent(ns[s].mat, ns[s].mat_len) ? (uint32_t)x : m->k + (uint32_t)x;
        if (target != li) continue;
        if (pass == 0)
          ++add;
        else
          put_u32(&w, ((uint32_t)(m->n_parts + ns[s].part) << 16) | (uint32_t)ns[s].sub);
      }
    }
  }
  put(&w, m->d + m->d_at, 4);
  put_u32(&w, (uint32_t)(m->n_parts + n_new));
  for (pi = 0; pi < m->n_parts; ++pi) {
    const Part* p = &m->parts[pi];
    const char* to = NULL;
    const CarfixOp *strips = NULL, *material = NULL, *graft = NULL, *sort = NULL, *hatch = NULL;
    const size_t base = w.n;
    long delta = 0;
    for (o = 0; o < row->n_ops; ++o) {
      const CarfixOp* op = &row->ops[o];
      if (op->file == file && op->kind == FM4CARFIX_RENAME && find_part(m, op->a) == pi) to = op->b; /* the first */
      if (op->file == file && (op->kind == FM4CARFIX_STRIPS || op->kind == FM4CARFIX_PATCH) && find_part(m, op->a) == pi)
        strips = op;
      if (op->file == file && op->kind == FM4CARFIX_MATERIAL && find_part(m, op->a) == pi) material = op;
      if (op->file == file && op->kind == FM4CARFIX_GRAFT && find_part(m, op->a) == pi) graft = op;
      if (op->file == file && (op->kind == FM4CARFIX_SORT || op->kind == FM4CARFIX_SWATCH) && find_part(m, op->a) == pi)
        sort = op;
      if (op->file == file && op->kind == FM4CARFIX_HATCH && find_part(m, op->a) == pi) hatch = op;
    }
    if (strips) {
      if (strips_part(&w, m, pi, strips, NULL, NULL, err, err_size) != 0) goto done;
    } else if (graft) {
      if (graft_part(&w, m, pi, file == FILE_TOP, graft, NULL, NULL, err, err_size) != 0) goto done;
    } else if (sort) {
      if (sort_part(&w, m, pi, sort, NULL, NULL, err, err_size) != 0) goto done;
    } else if (hatch) {
      if (hatch_part(&w, m, pi, file == FILE_TOP, hatch, err, err_size) != 0) goto done;
    } else if (material) {
      material_part(&w, m, p, material);
    } else if (!to) {
      put(&w, m->d + p->start, p->end - p->start);
    } else {
      const uint8_t len = (uint8_t)strlen(to);
      put(&w, m->d + p->start, p->name - p->start);
      put(&w, &len, 1);
      put(&w, to, len);
      put(&w, m->d + p->name + 1 + p->name_len, p->end - (p->name + 1 + p->name_len));
      delta = (long)len - (long)p->name_len;
    }
    if (w.bad) continue;
    for (o = 0; o < row->n_ops; ++o) {
      const CarfixOp* op = &row->ops[o];
      if (op->file == file && op->kind == FM4CARFIX_UV_POINT && find_part(m, op->a) == pi)
        uv_point_write(out, base, delta, m, p, op);
      if (op->file == file && (op->kind == FM4CARFIX_WIDEN || op->kind == FM4CARFIX_PUSH) && find_part(m, op->a) == pi &&
          widen_part(out, base, m, p, file == FILE_TOP, op, err, err_size) != 0)
        goto done;
      if (op->file == file && op->kind == FM4CARFIX_SQUEEZE && find_part(m, op->a) == pi &&
          squeeze_part(out, base, m, p, file == FILE_TOP, op, err, err_size) != 0)
        goto done;
      if (op->file == file && op->kind == FM4CARFIX_LAYOUT && find_part(m, op->a) == pi &&
          layout_part(out, base, m, p, file == FILE_TOP, op, err, err_size) != 0)
        goto done;
    }
  }
  put(&w, pw.d, pw.n);
  put(&w, m->d + m->trailer, TRAILER);
  if (w.bad) {
    snprintf(err, err_size, "the output does not fit");
    goto done;
  }
  /* the result must read back as a model */
  {
    Model chk;
    if (read_model(out, w.n, &chk, err, err_size) != 0) goto done;
    if (chk.n_parts != m->n_parts + n_new) {
      snprintf(err, err_size, "the result has %d parts", chk.n_parts);
      free(chk.parts);
      goto done;
    }
    free(chk.parts);
  }
  *out_size = w.n;
  rc = 0;
done:
  free(pw.d);
  free(ns);
  free(top.parts);
  free(lo.parts);
  free(ck.parts);
  return rc;
}

/* Row i's fixed file `file` (0 the top-detail file, 1 the lower-detail one, 2 the cockpit) from the car's model files
 * (their hashes are the caller's check; the cockpit only for a row that records one, else NULL / 0): 0 and *out_size;
 * 1 when the row leaves that file as it is (nothing written); -1 with err. out: fm4carfix_bound bytes. */
FM4CARFIX_API int fm4carfix_apply(int i, int file, const uint8_t* lod0, size_t lod0_size, const uint8_t* lod,
                                  size_t lod_size, const uint8_t* cockpit, size_t cockpit_size, uint8_t* out,
                                  size_t out_cap, size_t* out_size, char* err, size_t err_size) {
  if (i < 0 || i >= N_ROWS || (file != FILE_TOP && file != FILE_LOWER && file != FILE_COCKPIT)) {
    snprintf(err, err_size, "no fix %d / file %d", i, file);
    return -1;
  }
  return apply_row(&kRows[i], file, lod0, lod0_size, lod, lod_size, cockpit, cockpit_size, out, out_cap, out_size, err, err_size);
}

/* Row i's further model k: its name behind the MediaName, the player's file's SHA-256 and the result's; -1 when the row has no such one. */
FM4CARFIX_API int fm4carfix_models(int i, int k, const char** suffix, const char** sha256, const char** out_sha256) {
  if (i < 0 || i >= N_ROWS || k < 0 || k >= kRows[i].n_models) return -1;
  if (suffix) *suffix = kRows[i].models[k].suffix;
  if (sha256) *sha256 = kRows[i].models[k].sha256;
  if (out_sha256) *out_sha256 = kRows[i].models[k].out_sha256;
  return 0;
}

/* That model made from the player's (src, n) into out (2 n + 65536 bytes are enough): 0 and *out_size, -1 with err. The hashes are the
 * caller's check. */
FM4CARFIX_API int fm4carfix_models_apply(int i, int k, const uint8_t* src, size_t n, uint8_t* out, size_t out_cap, size_t* out_size,
                                         char* err, size_t err_size) {
  CarfixRow row;
  if (i < 0 || i >= N_ROWS || k < 0 || k >= kRows[i].n_models) {
    snprintf(err, err_size, "no model %d of fix %d", k, i);
    return -1;
  }
  memset(&row, 0, sizeof row);
  row.ops = kRows[i].models[k].ops;
  row.n_ops = kRows[i].models[k].n_ops;
  return apply_row(&row, FILE_TOP, src, n, src, n, NULL, 0, out, out_cap, out_size, err, err_size);
}
