#ifndef AVP_GPU_DEV_UNMAP_TIMEOUT_H
#define AVP_GPU_DEV_UNMAP_TIMEOUT_H

#include <stddef.h>
#include <stdint.h>

/* Explicit development option; no option/off preserves the shipped budget.
 * kc:20A362 AGXSecureGart passes this value in W1 (uint32 nanoseconds),
 * even though configureDevice initializes a uint64 object field. */
#define GPU_DEV_UNMAP_DEFAULT_NS UINT32_C(150000000)
#define GPU_DEV_UNMAP_MAX_MS 4294u
#define GPU_DEV_UNMAP_FN static __attribute__((no_stack_protector))

/* 0: absent/off, 1: configured, -1: malformed/duplicate/out of range. */
GPU_DEV_UNMAP_FN int gpu_dev_unmap_parse(
    const volatile char *line, size_t limit, uint32_t *ns)
{
    static const char key[] = "gpu-dev-unmap-timeout-ms";
    size_t i = 0;
    int seen = 0;
    uint32_t value = 0;

    *ns = 0;
    while (i < limit && line[i]) {
        size_t begin, end, k;
        while (i < limit && (line[i] == ' ' || line[i] == '\t')) i++;
        begin = i;
        while (i < limit && line[i] && line[i] != ' ' && line[i] != '\t') i++;
        end = i;
        for (k = 0; k + 1 < sizeof(key) && begin + k < end; k++) {
            if (line[begin + k] != key[k]) break;
        }
        if (k + 1 != sizeof(key)) continue;
        if (begin + k == end) return -1;
        if (line[begin + k] != '=') continue;
        if (seen++ || end == limit) return -1;
        begin += sizeof(key);
        if (end - begin == 3 && line[begin] == 'o' &&
            line[begin + 1] == 'f' && line[begin + 2] == 'f') continue;
        if (begin == end) return -1;
        value = 0;
        for (; begin < end; begin++) {
            unsigned digit = (unsigned char)line[begin] - (unsigned)'0';
            if (digit > 9 || value > (GPU_DEV_UNMAP_MAX_MS - digit) / 10)
                return -1;
            value = value * 10 + digit;
        }
        if (value && value < 150) return -1;
        *ns = value * UINT32_C(1000000);
    }
    if (seen && i == limit) return -1;
    return *ns ? 1 : 0;
}

GPU_DEV_UNMAP_FN uint32_t gpu_dev_unmap_rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 |
           (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

GPU_DEV_UNMAP_FN void gpu_dev_unmap_wr32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

/* kc:20A362 configureDevice, IDASQL-exported initializer shape:
 * STR Qn,[base,field-16]; MOVZ/MOVK Wt,150000000;
 * MOV Wi,field+20; STRB WZR,[base,Xi]; STR Xt,[base,field];
 * STR WZR,[base,field+24]; STR WZR,[base,field+16].
 * Registers and field displacement are derived from the candidate, not
 * frozen addresses/build IDs. All eight instructions must agree. */
GPU_DEV_UNMAP_FN int gpu_dev_unmap_shape(const uint8_t *p)
{
    uint32_t q = gpu_dev_unmap_rd32(p);
    uint32_t lo = gpu_dev_unmap_rd32(p + 4);
    uint32_t hi = gpu_dev_unmap_rd32(p + 8);
    uint32_t idx = gpu_dev_unmap_rd32(p + 12);
    uint32_t store = gpu_dev_unmap_rd32(p + 20);
    unsigned temp = lo & 31, index = idx & 31;
    unsigned base = (store >> 5) & 31;
    unsigned field = ((store >> 10) & 4095) * 8;

    if (temp == 31 || index == 31 || temp == index || base == 31 ||
        base == temp || base == index || field < 16 || field > 16356 ||
        (field & 15)) return 0;
    if (lo != (UINT32_C(0x529a3000) | temp) ||
        hi != (UINT32_C(0x72a11e00) | temp) ||
        idx != (UINT32_C(0x52800000) | (field + 20) << 5 | index) ||
        store != (UINT32_C(0xf9000000) | (field / 8) << 10 | base << 5 | temp))
        return 0;
    if (q != (UINT32_C(0x3d800000) | ((field - 16) / 16) << 10 |
              base << 5 | (q & 31))) return 0;
    return gpu_dev_unmap_rd32(p + 16) ==
               (UINT32_C(0x38206800) | index << 16 | base << 5 | 31) &&
           gpu_dev_unmap_rd32(p + 24) ==
               (UINT32_C(0xb9000000) | ((field + 24) / 4) << 10 | base << 5 | 31) &&
           gpu_dev_unmap_rd32(p + 28) ==
               (UINT32_C(0xb9000000) | ((field + 16) / 4) << 10 | base << 5 | 31);
}

/* Two passes: reject missing/ambiguous input before changing any byte.
 * Return 1 on success, 0 if disabled, -1 for invalid value, -2 for missing
 * shape, -3 for ambiguity. Offset points to the first rewritten MOV. */
GPU_DEV_UNMAP_FN int gpu_dev_unmap_apply(
    uint8_t *text, uint64_t length, uint32_t ns, uint64_t *offset)
{
    uint64_t at, match = 0;
    unsigned count = 0;
    uint32_t reg;

    *offset = 0;
    if (!ns) return 0;
    if (ns < GPU_DEV_UNMAP_DEFAULT_NS || ns % UINT32_C(1000000)) return -1;
    if (length < 32) return -2;
    for (at = 0; at <= length - 32; at += 4) {
        if (gpu_dev_unmap_shape(text + at)) {
            match = at;
            if (++count > 1) return -3;
        }
    }
    if (!count) return -2;
    reg = gpu_dev_unmap_rd32(text + match + 4) & 31;
    gpu_dev_unmap_wr32(text + match + 4,
                      UINT32_C(0x52800000) | (ns & 65535) << 5 | reg);
    gpu_dev_unmap_wr32(text + match + 8,
                      UINT32_C(0x72a00000) | (ns >> 16) << 5 | reg);
    *offset = match + 4;
    return 1;
}

#undef GPU_DEV_UNMAP_FN
#endif
