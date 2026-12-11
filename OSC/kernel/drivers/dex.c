/* dex.c - mini-ART: a minimal Dalvik interpreter for Rebound OS.
 *
 * See dex.h for the honest scope. This file parses DEX 035 and
 * executes a small opcode subset against framework stubs
 * (Activity, TextView, Bundle). It is a compatibility shim for
 * simple apps, not a replacement for ART.
 *
 * DEX 035 layout (all little-endian):
 *   header (112 bytes): magic "dex\n035\0", then string_ids,
 *   type_ids, proto_ids, field_ids, method_ids, class_defs
 *   tables (count + offset each). string_ids are offsets to
 *   string_data items (uleb128 length + MUTF-8 bytes + NUL).
 *   method_ids: class_idx u16, proto_idx u16, name_idx u32.
 *   class_defs: class_idx, access_flags, superclass_idx,
 *   interfaces_off, source_file_idx, annotations_off,
 *   class_data_off, static_values_off. class_data: uleb128
 *   counts, then field/method entries with diff-encoded indices
 *   and code offsets. code item: registers_size, ins_size,
 *   outs_size, tries_size (u16s), debug_info_off u32,
 *   insns_size u32, insns[] u16.
 *
 * Instruction formats used here:
 *   0x0e return-void            (1 unit)
 *   0x1a const-string  vAA, str@BBBB   (21c, 2 units)
 *   0x22 new-instance  vAA, type@BBBB  (21c, 2 units)
 *   0x6e invoke-virtual {vC..}  meth@BBBB  (35c, 3 units)
 *   0x6f invoke-super   {vC..}  meth@BBBB  (35c, 3 units)
 *   0x70 invoke-direct  {vC..}  meth@BBBB  (35c, 3 units)
 * 35c units: [op|A] [method_idx] [nibbles vC,vD,vE,vF,vG].
 *
 * Freestanding: no libc, no heap. All state static.
 * No profanity anywhere: FisixOS is the professional-vibe project.
 */
#include "dex.h"
#include "apk.h"
#include "apk_embedded.h"

/* ---------- local helpers (no libc) ---------- */
static int d_strcmp(const char *a, const char *b)
{
    while (*a && *a == *b) { a++; b++; }
    return (int)(unsigned char)*a - (int)(unsigned char)*b;
}

static void d_strcpy_cap(char *d, const char *s, uint32_t cap)
{
    uint32_t i = 0;
    if (!cap) return;
    while (i + 1 < cap && s[i]) { d[i] = s[i]; i++; }
    d[i] = 0;
}

static void d_memset(uint8_t *d, uint8_t v, uint32_t n)
{
    uint32_t i;
    for (i = 0; i < n; i++) d[i] = v;
}

static uint16_t d_rd16(const uint8_t *p)
{
    return (uint16_t)(p[0] | (p[1] << 8));
}

static uint32_t d_rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

/* ---------- error reporting ---------- */
static char g_err[192];
static uint8_t g_err_opcode;

static void d_set_err(const char *msg)
{
    d_strcpy_cap(g_err, msg, sizeof(g_err));
}

static void d_set_err_op(uint8_t op)
{
    static const char hex[] = "0123456789abcdef";
    char tmp[64];
    uint32_t i = 0;
    const char *p = "unsupported opcode 0x";
    while (*p) tmp[i++] = *p++;
    tmp[i++] = hex[(op >> 4) & 0xF];
    tmp[i++] = hex[op & 0xF];
    tmp[i] = 0;
    d_strcpy_cap(g_err, tmp, sizeof(g_err));
    g_err_opcode = op;
}

const char *dex_last_error(void)
{
    return g_err;
}

uint8_t dex_last_opcode(void)
{
    return g_err_opcode;
}

/* ---------- DEX context ---------- */
typedef struct {
    const uint8_t *dex;
    uint32_t len;
    uint32_t string_ids_off, string_ids_count;
    uint32_t type_ids_off, type_ids_count;
    uint32_t method_ids_off, method_ids_count;
    uint32_t class_defs_off, class_defs_count;
} dex_ctx_t;

static int d_uleb(const uint8_t *p, uint32_t end, uint32_t *pos,
                  uint32_t *out)
{
    uint32_t result = 0, shift = 0;
    while (*pos < end) {
        uint8_t b = p[(*pos)++];
        result |= (uint32_t)(b & 0x7F) << shift;
        if (!(b & 0x80)) {
            *out = result;
            return 0;
        }
        shift += 7;
        if (shift >= 32) return -1;
    }
    return -1;
}

static int dex_parse_header(dex_ctx_t *c, const uint8_t *dex, uint32_t len)
{
    if (!dex || len < 112) return DEX_ERR_BAD_DEX;
    if (dex[0] != 'd' || dex[1] != 'e' || dex[2] != 'x' || dex[3] != '\n' ||
        dex[4] != '0' || dex[5] != '3' || dex[6] != '5' || dex[7] != 0)
        return DEX_ERR_BAD_DEX;
    if (d_rd32(dex + 32) != len) {
        /* file_size mismatch: tolerate it (some tools lie), but
         * the length we were given is the truth. */
    }
    c->dex = dex;
    c->len = len;
    c->string_ids_count = d_rd32(dex + 56);
    c->string_ids_off = d_rd32(dex + 60);
    c->type_ids_count = d_rd32(dex + 64);
    c->type_ids_off = d_rd32(dex + 68);
    c->method_ids_count = d_rd32(dex + 88);
    c->method_ids_off = d_rd32(dex + 92);
    c->class_defs_count = d_rd32(dex + 96);
    c->class_defs_off = d_rd32(dex + 100);
    return DEX_OK;
}

/* Resolve a string index to its MUTF-8 text (ASCII in practice).
 * Returns a pointer into a small static buffer (overwritten by
 * the next call). */
static char g_strbuf[512];

static const char *dex_string(dex_ctx_t *c, uint32_t idx)
{
    uint32_t off, pos, n = 0;
    uint32_t ulen = 0;
    if (idx >= c->string_ids_count) return "";
    off = d_rd32(c->dex + c->string_ids_off + idx * 4);
    if (off >= c->len) return "";
    pos = off;
    if (d_uleb(c->dex, c->len, &pos, &ulen) != 0) return "";
    while (pos < c->len && c->dex[pos] && n + 1 < sizeof(g_strbuf))
        g_strbuf[n++] = (char)c->dex[pos++];
    g_strbuf[n] = 0;
    return g_strbuf;
}

/* Type descriptor for a type index, e.g. "Landroid/widget/TextView;".
 * Returns a pointer into a static buffer (overwritten per call). */
static char g_typebuf[256];

static const char *dex_type(dex_ctx_t *c, uint32_t idx)
{
    uint32_t sidx;
    char tmp[256];
    if (idx >= c->type_ids_count) return "";
    sidx = d_rd32(c->dex + c->type_ids_off + idx * 4);
    d_strcpy_cap(tmp, dex_string(c, sidx), sizeof(tmp));
    d_strcpy_cap(g_typebuf, tmp, sizeof(g_typebuf));
    return g_typebuf;
}

/* ---------- object pool ---------- */
#define DEX_MAX_OBJECTS 16
#define DEX_MAX_TEXT 256

#define OBJ_GENERIC 0
#define OBJ_ACTIVITY 1
#define OBJ_TEXTVIEW 2
#define OBJ_STRING 3
#define OBJ_BUNDLE 4

typedef struct {
    uint8_t used;
    uint8_t kind;
    uint16_t type_idx;
    char text[DEX_MAX_TEXT]; /* TextView text / String value */
    uint32_t content_view;   /* Activity: object handle of content view */
} dex_obj_t;

static dex_obj_t g_objs[DEX_MAX_OBJECTS];

static uint32_t dex_alloc(uint16_t type_idx, uint8_t kind)
{
    uint32_t i;
    for (i = 0; i < DEX_MAX_OBJECTS; i++) {
        if (!g_objs[i].used) {
            d_memset((uint8_t *)&g_objs[i], 0, sizeof(g_objs[i]));
            g_objs[i].used = 1;
            g_objs[i].kind = kind;
            g_objs[i].type_idx = type_idx;
            return i + 1; /* handles are 1-based; 0 = null */
        }
    }
    return 0;
}

static dex_obj_t *dex_obj(uint32_t handle)
{
    if (!handle || handle > DEX_MAX_OBJECTS) return 0;
    if (!g_objs[handle - 1].used) return 0;
    return &g_objs[handle - 1];
}

static uint8_t dex_kind_for_type(const char *desc)
{
    if (d_strcmp(desc, "Landroid/widget/TextView;") == 0)
        return OBJ_TEXTVIEW;
    if (d_strcmp(desc, "Landroid/os/Bundle;") == 0)
        return OBJ_BUNDLE;
    if (d_strcmp(desc, "Ljava/lang/String;") == 0)
        return OBJ_STRING;
    return OBJ_GENERIC;
}

/* ---------- method lookup ---------- */
typedef struct {
    uint32_t code_off;
    uint16_t registers_size;
    uint16_t ins_size;
} dex_code_t;

/* Find a method by name in a class's direct+virtual methods.
 * Returns 0 on success and fills code (code_off 0 = no code). */
static int dex_find_method(dex_ctx_t *c, uint32_t class_idx,
                           const char *name, dex_code_t *code,
                           uint32_t *method_idx_out)
{
    uint32_t i;
    for (i = 0; i < c->class_defs_count; i++) {
        const uint8_t *cd = c->dex + c->class_defs_off + i * 32;
        uint32_t this_class, class_data_off;
        uint32_t pos, end;
        uint32_t n, dcount = 0, vcount = 0;
        uint32_t method_idx;
        if (c->class_defs_off + i * 32 + 32 > c->len) return DEX_ERR_BAD_DEX;
        this_class = d_rd32(cd);
        if (this_class != class_idx) continue;
        class_data_off = d_rd32(cd + 24);
        if (!class_data_off || class_data_off >= c->len)
            return DEX_ERR_NO_METHOD;
        pos = class_data_off;
        end = c->len;
        /* static_fields, instance_fields, direct_methods,
         * virtual_methods counts (uleb128 each). */
        if (d_uleb(c->dex, end, &pos, &n) != 0) return DEX_ERR_BAD_DEX;
        {
            uint32_t f;
            for (f = 0; f < n; f++) {
                uint32_t a, b;
                if (d_uleb(c->dex, end, &pos, &a) != 0 ||
                    d_uleb(c->dex, end, &pos, &b) != 0)
                    return DEX_ERR_BAD_DEX;
            }
        }
        if (d_uleb(c->dex, end, &pos, &n) != 0) return DEX_ERR_BAD_DEX;
        {
            uint32_t f;
            for (f = 0; f < n; f++) {
                uint32_t a, b;
                if (d_uleb(c->dex, end, &pos, &a) != 0 ||
                    d_uleb(c->dex, end, &pos, &b) != 0)
                    return DEX_ERR_BAD_DEX;
            }
        }
        if (d_uleb(c->dex, end, &pos, &dcount) != 0) return DEX_ERR_BAD_DEX;
        if (d_uleb(c->dex, end, &pos, &vcount) != 0) return DEX_ERR_BAD_DEX;
        /* direct methods, then virtual methods. Index diffs are
         * cumulative within each section. */
        method_idx = 0;
        {
            uint32_t m;
            for (m = 0; m < dcount + vcount; m++) {
                uint32_t diff, access, off;
                char mname[128], tmp[128];
                uint32_t midx;
                const uint8_t *mi;
                if (m == dcount) method_idx = 0; /* virtual resets */
                if (d_uleb(c->dex, end, &pos, &diff) != 0 ||
                    d_uleb(c->dex, end, &pos, &access) != 0 ||
                    d_uleb(c->dex, end, &pos, &off) != 0)
                    return DEX_ERR_BAD_DEX;
                method_idx += diff;
                (void)access;
                if (method_idx >= c->method_ids_count)
                    return DEX_ERR_BAD_DEX;
                mi = c->dex + c->method_ids_off + method_idx * 8;
                midx = d_rd32(mi + 4);
                d_strcpy_cap(tmp, dex_string(c, midx), sizeof(tmp));
                d_strcpy_cap(mname, tmp, sizeof(mname));
                if (d_strcmp(mname, name) == 0) {
                    code->code_off = off;
                    code->registers_size = 0;
                    code->ins_size = 0;
                    if (off) {
                        const uint8_t *ci = c->dex + off;
                        if (off + 16 > c->len) return DEX_ERR_BAD_DEX;
                        code->registers_size = d_rd16(ci);
                        code->ins_size = d_rd16(ci + 2);
                    }
                    if (method_idx_out) *method_idx_out = method_idx;
                    return 0;
                }
            }
        }
        return DEX_ERR_NO_METHOD;
    }
    return DEX_ERR_NO_CLASS;
}

/* Find a class_def index by descriptor string. */
static int dex_find_class(dex_ctx_t *c, const char *desc,
                          uint32_t *class_idx_out)
{
    uint32_t i;
    for (i = 0; i < c->class_defs_count; i++) {
        const uint8_t *cd = c->dex + c->class_defs_off + i * 32;
        uint32_t tdx;
        char tmp[256];
        if (c->class_defs_off + i * 32 + 32 > c->len) return DEX_ERR_BAD_DEX;
        tdx = d_rd32(cd);
        d_strcpy_cap(tmp, dex_type(c, tdx), sizeof(tmp));
        if (d_strcmp(tmp, desc) == 0) {
            *class_idx_out = tdx;
            return 0;
        }
    }
    return DEX_ERR_NO_CLASS;
}

/* ---------- interpreter ---------- */
#define DEX_MAX_STEPS 100000

static int dex_exec(dex_ctx_t *c, uint32_t class_idx,
                    const dex_code_t *code, uint32_t *regs);

static int dex_invoke(dex_ctx_t *c, uint32_t method_idx,
                      uint32_t *args, uint32_t nargs,
                      uint32_t *regs)
{
    const uint8_t *mi;
    uint32_t cls_idx, name_idx;
    char cls[256], mname[128], tmp[256];
    (void)regs;
    if (method_idx >= c->method_ids_count) return DEX_ERR_BAD_DEX;
    mi = c->dex + c->method_ids_off + method_idx * 8;
    cls_idx = d_rd16(mi);
    name_idx = d_rd32(mi + 4);
    d_strcpy_cap(tmp, dex_type(c, cls_idx), sizeof(tmp));
    d_strcpy_cap(cls, tmp, sizeof(cls));
    d_strcpy_cap(mname, dex_string(c, name_idx), sizeof(mname));

    /* Framework stubs, by method name. These are the only
     * framework methods the test apps call. */
    if (d_strcmp(mname, "<init>") == 0) {
        return DEX_OK; /* object already allocated by new-instance */
    }
    if (d_strcmp(mname, "onCreate") == 0) {
        return DEX_OK; /* Activity.onCreate: no-op stub */
    }
    if (d_strcmp(mname, "setText") == 0) {
        dex_obj_t *tv, *str;
        if (nargs < 2) { d_set_err("setText called with no arguments"); return DEX_ERR_BAD_ARG; }
        tv = dex_obj(args[0]);
        str = dex_obj(args[1]);
        if (!tv || tv->kind != OBJ_TEXTVIEW) { d_set_err("setText on a non-TextView"); return DEX_ERR_BAD_ARG; }
        if (!str || str->kind != OBJ_STRING) { d_set_err("setText with a non-string"); return DEX_ERR_BAD_ARG; }
        d_strcpy_cap(tv->text, str->text, sizeof(tv->text));
        return DEX_OK;
    }
    if (d_strcmp(mname, "setContentView") == 0) {
        dex_obj_t *act;
        if (nargs < 2) { d_set_err("setContentView called with no arguments"); return DEX_ERR_BAD_ARG; }
        act = dex_obj(args[0]);
        if (!act) { d_set_err("setContentView on null"); return DEX_ERR_BAD_ARG; }
        act->content_view = args[1];
        return DEX_OK;
    }
    /* Anything else: if the declaring class has real code for it
     * in this DEX, run it; otherwise say so, naming the method. */
    {
        dex_code_t mc;
        int rc = dex_find_method(c, cls_idx, mname, &mc, 0);
        char detail[192];
        uint32_t i = 0;
        const char *p;
        if (rc == 0 && mc.code_off) {
            uint32_t sub[32];
            uint32_t n = nargs < 32 ? nargs : 32;
            for (i = 0; i < n; i++) sub[i] = args[i];
            return dex_exec(c, cls_idx, &mc, sub);
        }
        p = "unsupported method ";
        i = 0;
        while (*p && i + 1 < sizeof(detail)) detail[i++] = *p++;
        p = cls;
        while (*p && i + 1 < sizeof(detail)) detail[i++] = *p++;
        if (i + 1 < sizeof(detail)) detail[i++] = '.';
        p = mname;
        while (*p && i + 1 < sizeof(detail)) detail[i++] = *p++;
        detail[i] = 0;
        d_set_err(detail);
        return DEX_ERR_UNSUPPORTED_METHOD;
    }
}

static int dex_exec(dex_ctx_t *c, uint32_t class_idx,
                    const dex_code_t *code, uint32_t *args)
{
    uint32_t regs[64];
    uint32_t pc = 0, steps = 0;
    uint32_t insns_size;
    const uint8_t *ci;
    const uint16_t *insns;
    uint32_t i;
    (void)class_idx;
    if (!code->code_off) return DEX_ERR_NO_METHOD;
    if (code->registers_size > 64) return DEX_ERR_BAD_DEX;
    ci = c->dex + code->code_off;
    if (code->code_off + 16 > c->len) return DEX_ERR_BAD_DEX;
    insns_size = d_rd32(ci + 12);
    if (code->code_off + 16 + insns_size * 2 > c->len)
        return DEX_ERR_BAD_DEX;
    insns = (const uint16_t *)(ci + 16);
    for (i = 0; i < 64; i++) regs[i] = 0;
    /* Parameters are the last ins_size registers. */
    if (code->ins_size > code->registers_size) return DEX_ERR_BAD_DEX;
    for (i = 0; i < code->ins_size && i < 32; i++)
        regs[code->registers_size - code->ins_size + i] = args[i];
    while (pc < insns_size) {
        uint16_t u0, u1, u2;
        uint8_t op;
        if (++steps > DEX_MAX_STEPS) {
            d_set_err("step limit exceeded (infinite loop?)");
            return DEX_ERR_UNSUPPORTED_OPCODE;
        }
        u0 = insns[pc];
        op = (uint8_t)(u0 & 0xFF);
        u1 = (pc + 1 < insns_size) ? insns[pc + 1] : 0;
        u2 = (pc + 2 < insns_size) ? insns[pc + 2] : 0;
        switch (op) {
        case 0x0e: /* return-void */
            return DEX_OK;
        case 0x1a: { /* const-string vAA, string@BBBB */
            uint32_t dst = (u0 >> 8) & 0xFF;
            uint32_t sidx = u1;
            uint32_t h;
            char tmp[DEX_MAX_TEXT];
            if (dst >= 64) return DEX_ERR_BAD_DEX;
            h = dex_alloc(0, OBJ_STRING);
            if (!h) return DEX_ERR_NO_MEMORY;
            d_strcpy_cap(tmp, dex_string(c, sidx), sizeof(tmp));
            d_strcpy_cap(g_objs[h - 1].text, tmp, sizeof(g_objs[h - 1].text));
            regs[dst] = h;
            pc += 2;
            break;
        }
        case 0x22: { /* new-instance vAA, type@BBBB */
            uint32_t dst = (u0 >> 8) & 0xFF;
            uint32_t tidx = u1;
            uint32_t h;
            char tmp[256];
            if (dst >= 64) return DEX_ERR_BAD_DEX;
            d_strcpy_cap(tmp, dex_type(c, tidx), sizeof(tmp));
            h = dex_alloc((uint16_t)tidx, dex_kind_for_type(tmp));
            if (!h) return DEX_ERR_NO_MEMORY;
            regs[dst] = h;
            pc += 2;
            break;
        }
        case 0x6e: /* invoke-virtual */
        case 0x6f: /* invoke-super */
        case 0x70: { /* invoke-direct */
            /* 35c: the arg count A is the HIGH nibble of the
             * second byte (e.g. 0x6f20 = op 0x6f, A = 2). */
            uint32_t argc = (u0 >> 12) & 0x0F;
            uint32_t midx = u1;
            uint32_t call_args[5];
            uint32_t a;
            int rc;
            if (argc > 5) return DEX_ERR_BAD_DEX;
            /* 35c nibbles: vC is the low nibble of u2, then
             * vD, vE, vF, vG in successive 4-bit fields. */
            call_args[0] = u2 & 0xF;
            call_args[1] = (u2 >> 4) & 0xF;
            call_args[2] = (u2 >> 8) & 0xF;
            call_args[3] = (u2 >> 12) & 0xF;
            call_args[4] = 0;
            for (a = 0; a < argc; a++) {
                if (call_args[a] >= 64) return DEX_ERR_BAD_DEX;
                call_args[a] = regs[call_args[a]];
            }
            rc = dex_invoke(c, midx, call_args, argc, regs);
            if (rc != DEX_OK) return rc;
            pc += 3;
            break;
        }
        default:
            d_set_err_op(op);
            return DEX_ERR_UNSUPPORTED_OPCODE;
        }
    }
    d_set_err("fell off the end of a method without return");
    return DEX_ERR_UNSUPPORTED_OPCODE;
}

/* ---------- public API ---------- */
void dex_selftest(void (*print)(const char *))
{
    const uint8_t *data;
    uint32_t len = 0, dex_len = 0;
    apk_info_t info;
    static uint8_t dexbuf[DEX_MAX_SIZE];
    char text[256];
    int i, rc;
    if (!print) return;
    if (apk_embedded_count() == 0) {
        print("[FisixOS] DEX SELFTEST: SKIP (no APK embedded)\n");
        return;
    }
    for (i = 0; i < apk_embedded_count(); i++) {
        int a;
        const char *act = 0;
        if (!apk_embedded_find(i, &data, &len)) break;
        rc = apk_parse(data, len, &info);
        if (rc != APK_OK) {
            print("[FisixOS] DEX SELFTEST: APK parse failed\n");
            continue;
        }
        /* LAUNCHER activity first, else the first activity. */
        for (a = 0; a < info.activity_count; a++) {
            if (info.activity_launcher[a]) {
                act = info.activities[a];
                break;
            }
        }
        if (!act && info.activity_count > 0) act = info.activities[0];
        if (!act) {
            print("[FisixOS] DEX SELFTEST: no activity in ");
            print(info.package);
            print("\n");
            continue;
        }
        rc = apk_extract_file(data, len, "classes.dex", dexbuf,
                              sizeof(dexbuf), &dex_len);
        if (rc != APK_OK) {
            print("[FisixOS] DEX SELFTEST: no classes.dex in ");
            print(info.package);
            print("\n");
            continue;
        }
        rc = dex_run_activity(dexbuf, dex_len, act, text, sizeof(text));
        print("[FisixOS] DEX SELFTEST: ");
        print(info.package);
        print(" -> ");
        if (rc == DEX_OK) {
            print("TextView='");
            print(text);
            print("'\n");
        } else {
            print("FAIL: ");
            print(dex_last_error());
            print("\n");
        }
    }
}

int dex_run_activity(const uint8_t *dex, uint32_t dex_len,
                     const char *activity_dotted,
                     char *text_out, uint32_t text_cap)
{
    dex_ctx_t ctx;
    char desc[256];
    uint32_t class_idx = 0, i = 0, j = 0;
    dex_code_t code;
    uint32_t act_handle, args[2];
    dex_obj_t *act;
    int rc;
    if (!dex || !dex_len || !activity_dotted || !text_out || !text_cap)
        return DEX_ERR_BAD_ARG;
    text_out[0] = 0;
    g_err[0] = 0;
    g_err_opcode = 0;
    if (dex_len > DEX_MAX_SIZE) return DEX_ERR_TOO_BIG;
    d_memset((uint8_t *)g_objs, 0, sizeof(g_objs));
    rc = dex_parse_header(&ctx, dex, dex_len);
    if (rc != DEX_OK) {
        d_set_err("bad DEX header (not DEX 035 or truncated)");
        return rc;
    }
    /* dotted name -> descriptor: com.a.B -> Lcom/a/B; */
    desc[i++] = 'L';
    while (activity_dotted[j] && i + 1 < sizeof(desc)) {
        desc[i++] = activity_dotted[j] == '.' ? '/' : activity_dotted[j];
        j++;
    }
    if (i + 1 < sizeof(desc)) desc[i++] = ';';
    desc[i] = 0;
    rc = dex_find_class(&ctx, desc, &class_idx);
    if (rc != DEX_OK) {
        d_set_err("activity class not found in DEX");
        return rc;
    }
    /* Run <init> first (it just calls the Activity super-init). */
    rc = dex_find_method(&ctx, class_idx, "<init>", &code, 0);
    act_handle = dex_alloc((uint16_t)class_idx, OBJ_ACTIVITY);
    if (!act_handle) return DEX_ERR_NO_MEMORY;
    if (rc == 0 && code.code_off) {
        uint32_t a[1];
        a[0] = act_handle;
        rc = dex_exec(&ctx, class_idx, &code, a);
        if (rc != DEX_OK) return rc;
    }
    /* Then onCreate(null Bundle). */
    rc = dex_find_method(&ctx, class_idx, "onCreate", &code, 0);
    if (rc != DEX_OK) {
        d_set_err("onCreate not found in activity");
        return rc;
    }
    if (!code.code_off) {
        d_set_err("onCreate has no code");
        return DEX_ERR_NO_METHOD;
    }
    args[0] = act_handle;
    args[1] = 0; /* null Bundle */
    rc = dex_exec(&ctx, class_idx, &code, args);
    if (rc != DEX_OK) return rc;
    act = dex_obj(act_handle);
    if (!act || !act->content_view) {
        d_set_err("onCreate set no content view");
        return DEX_ERR_NO_CONTENT_VIEW;
    }
    {
        dex_obj_t *view = dex_obj(act->content_view);
        if (!view || view->kind != OBJ_TEXTVIEW) {
            d_set_err("content view is not a TextView");
            return DEX_ERR_NO_CONTENT_VIEW;
        }
        d_strcpy_cap(text_out, view->text, text_cap);
    }
    return DEX_OK;
}
