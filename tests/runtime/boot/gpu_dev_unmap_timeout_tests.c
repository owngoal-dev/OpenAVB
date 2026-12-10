#include "../../../src/runtime/boot/gpu_dev_unmap_timeout.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static unsigned checks;
#define CHECK(x) do { checks++; if (!(x)) { \
    fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #x); exit(1); \
} } while (0)

/* kc:20A362 IDASQL bytes, configureDevice initializer and neighbors.
 * Only the two MOV words are candidates for modification. */
static const uint32_t fixture[] = {
    0x3d85fe60, 0x529a3008, 0x72a11e08, 0x52830289,
    0x38296a7f, 0xf90c0268, 0xb9181a7f, 0xb918127f
};

static void put_fixture(uint8_t *p)
{
    for (unsigned i = 0; i < 8; i++) gpu_dev_unmap_wr32(p + 4 * i, fixture[i]);
}

static void parse_case(const char *s, int expected, uint32_t expected_ns)
{
    uint32_t ns = 123;
    CHECK(gpu_dev_unmap_parse(s, strlen(s) + 1, &ns) == expected);
    if (expected >= 0) CHECK(ns == expected_ns);
}

static void parser_tests(void)
{
    parse_case("", 0, 0);
    parse_case("serial=3 -v", 0, 0);
    parse_case("other-gpu-dev-unmap-timeout-ms=1500", 0, 0);
    parse_case("gpu-dev-unmap-timeout-ms-extra=1500", 0, 0);
    parse_case("gpu-dev-unmap-timeout-ms=off", 0, 0);
    parse_case("gpu-dev-unmap-timeout-ms=0", 0, 0);
    parse_case("gpu-dev-unmap-timeout-ms=150", 1, 150000000);
    parse_case("serial=3 gpu-dev-unmap-timeout-ms=1500 -v", 1, 1500000000);
    parse_case("\tgpu-dev-unmap-timeout-ms=4294\t-v", 1, 4294000000U);
    const char *bad[] = {
        "gpu-dev-unmap-timeout-ms", "gpu-dev-unmap-timeout-ms=",
        "gpu-dev-unmap-timeout-ms=-1", "gpu-dev-unmap-timeout-ms=+1500",
        "gpu-dev-unmap-timeout-ms=149", "gpu-dev-unmap-timeout-ms=4295",
        "gpu-dev-unmap-timeout-ms=5000", "gpu-dev-unmap-timeout-ms=1500ms",
        "gpu-dev-unmap-timeout-ms=42949672960", "gpu-dev-unmap-timeout-ms=OFF",
        "gpu-dev-unmap-timeout-ms=1500 gpu-dev-unmap-timeout-ms=1500",
        "gpu-dev-unmap-timeout-ms=off gpu-dev-unmap-timeout-ms=0"
    };
    for (unsigned i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) parse_case(bad[i], -1, 0);
    const char *truncated = "gpu-dev-unmap-timeout-ms=1500";
    uint32_t ns;
    CHECK(gpu_dev_unmap_parse(truncated, strlen(truncated), &ns) == -1);
}

static void matcher_tests(void)
{
    uint8_t text[128], before[128];
    uint64_t offset;
    memset(text, 0, sizeof(text));
    put_fixture(text + 16);
    memcpy(before, text, sizeof(text));
    CHECK(gpu_dev_unmap_apply(text, sizeof(text), 0, &offset) == 0);
    CHECK(memcmp(text, before, sizeof(text)) == 0);
    CHECK(gpu_dev_unmap_apply(text, sizeof(text), 1500000000, &offset) == 1);
    CHECK(offset == 20);
    /* Matches the independently assembled MOVZ/MOVK, not just an inverse
     * of the implementation's encoding arithmetic. */
    CHECK(gpu_dev_unmap_rd32(text + 20) == 0x5285e008);
    CHECK(gpu_dev_unmap_rd32(text + 24) == 0x72ab2d08);
    CHECK(memcmp(text, before, 20) == 0);
    CHECK(memcmp(text + 28, before + 28, sizeof(text) - 28) == 0);
    CHECK(gpu_dev_unmap_apply(text, sizeof(text), 1500000000, &offset) == -2);

    memcpy(text, before, sizeof(text));
    put_fixture(text + 64);
    memcpy(before, text, sizeof(text));
    CHECK(gpu_dev_unmap_apply(text, sizeof(text), 1500000000, &offset) == -3);
    CHECK(memcmp(text, before, sizeof(text)) == 0);
    CHECK(gpu_dev_unmap_apply(text, sizeof(text), 149000000, &offset) == -1);
    CHECK(gpu_dev_unmap_apply(text, sizeof(text), UINT32_MAX, &offset) == -1);
    CHECK(memcmp(text, before, sizeof(text)) == 0);

    /* Reject every corrupted neighbor/default, short tail and unaligned
     * accidental copy; in each case failure must leave every byte intact. */
    for (unsigned word = 0; word < 8; word++) {
        memset(text, 0, sizeof(text)); put_fixture(text + 16);
        text[16 + word * 4 + 3] ^= 0x80;
        memcpy(before, text, sizeof(text));
        CHECK(gpu_dev_unmap_apply(text, sizeof(text), 1500000000, &offset) == -2);
        CHECK(memcmp(text, before, sizeof(text)) == 0);
    }
    memset(text, 0, sizeof(text)); put_fixture(text + 16);
    CHECK(gpu_dev_unmap_apply(text, 47, 1500000000, &offset) == -2);
    memset(text, 0, sizeof(text)); put_fixture(text + 1);
    CHECK(gpu_dev_unmap_apply(text, sizeof(text), 1500000000, &offset) == -2);
}

static void image_test(const char *path)
{
    FILE *f = fopen(path, "rb");
    CHECK(f != NULL);
    CHECK(fseek(f, 0, SEEK_END) == 0);
    long size = ftell(f);
    CHECK(size > 0 && size < 512 * 1024 * 1024);
    CHECK(fseek(f, 0, SEEK_SET) == 0);
    uint8_t *bytes = malloc((size_t)size), *original = malloc((size_t)size);
    CHECK(bytes && original);
    CHECK(fread(bytes, 1, (size_t)size, f) == (size_t)size);
    CHECK(fclose(f) == 0);
    memcpy(original, bytes, (size_t)size);
    uint64_t offset;
    CHECK(gpu_dev_unmap_apply(bytes, (uint64_t)size, 1500000000, &offset) == 1);
    CHECK(offset + 8 <= (uint64_t)size);
    CHECK(memcmp(bytes, original, (size_t)offset) == 0);
    CHECK(memcmp(bytes + offset + 8, original + offset + 8,
                 (size_t)size - (size_t)offset - 8) == 0);
    CHECK(gpu_dev_unmap_rd32(bytes + offset) == 0x5285e008);
    CHECK(gpu_dev_unmap_rd32(bytes + offset + 4) == 0x72ab2d08);
    printf("actual image: one verified initializer at file offset 0x%llx; only two MOV words changed in private host buffer\n",
           (unsigned long long)offset);
    free(bytes); free(original);
}

int main(int argc, char **argv)
{
    parser_tests(); matcher_tests();
    if (argc == 2) image_test(argv[1]);
    printf("gpu development unmap timeout: %u checks passed\n", checks);
    return 0;
}
