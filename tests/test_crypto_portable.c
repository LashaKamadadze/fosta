// uses: base/base.c crypto/hash.c crypto/base64.c crypto/rsa.c
// The same vectors through the code for machines without AES instructions or AVX2.
#define CRYPTO_PORTABLE
#include "../src/crypto/aead.c"
#include "crypto/run_vectors.h"

static const char kept[] = {
#embed "crypto/vectors.txt"
};
int main(int argc, char **argv) {
    int bad = 0, count = 0;
    if (argc < 2) bad = run_vectors(kept, sizeof kept, "vectors.txt", &count);
    for (int i = 1; i < argc; i++) {
        Buf b = {0};
        if (!read_file(argv[i], &b)) die("cannot read %s", argv[i]);
        bad += run_vectors(b.p, b.n, argv[i], &count);
        buf_free(&b);
    }
    printf("%d vectors, %d wrong\n", count, bad);
    return bad || !count;
}
