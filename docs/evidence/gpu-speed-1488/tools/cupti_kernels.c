/* CUPTI injection library: one CSV line per GPU kernel run (#1488).
 *
 * build:  gcc -O2 -shared -fPIC -o cupti_kernels.so cupti_kernels.c \
 *           -I/usr/local/cuda/include -I/usr/local/cuda/extras/CUPTI/include \
 *           -L/usr/local/cuda/extras/CUPTI/lib64 -lcupti -ldl
 * use:    CUDA_INJECTION64_PATH=$PWD/cupti_kernels.so KPROF_OUT=k.csv <program>
 *
 * Columns: start_ns,end_ns,grid x,y,z,block x,y,z,graph id,name. Times are the
 * GPU's. Nothing is changed in the profiled program. */
#include <cupti.h>
#include <stdio.h>
#include <stdlib.h>

#define BUF (8u << 20)
static FILE *out;

static void CUPTIAPI req(uint8_t **buf, size_t *size, size_t *maxrec)
{
    *buf = aligned_alloc(8, BUF);
    *size = *buf ? BUF : 0;
    *maxrec = 0;
}

static void CUPTIAPI done(CUcontext ctx, uint32_t stream, uint8_t *buf, size_t size, size_t valid)
{
    (void)size;
    CUpti_Activity *r = NULL;
    while (cuptiActivityGetNextRecord(buf, valid, &r) == CUPTI_SUCCESS) {
        if (r->kind != CUPTI_ACTIVITY_KIND_CONCURRENT_KERNEL && r->kind != CUPTI_ACTIVITY_KIND_KERNEL) continue;
        const CUpti_ActivityKernel9 *k = (const CUpti_ActivityKernel9 *)r;
        fprintf(out, "%llu,%llu,%d,%d,%d,%d,%d,%d,%u,\"%s\"\n", (unsigned long long)k->start,
                (unsigned long long)k->end, k->gridX, k->gridY, k->gridZ, k->blockX, k->blockY,
                k->blockZ, k->graphId, k->name ? k->name : "?");
    }
    size_t dropped = 0;
    if (cuptiActivityGetNumDroppedRecords(ctx, stream, &dropped) == CUPTI_SUCCESS && dropped)
        fprintf(out, "# dropped %zu\n", dropped);
    free(buf);
}

static void finish(void)
{
    cuptiActivityFlushAll(1);
    fclose(out);
}

int InitializeInjection(void)
{
    const char *p = getenv("KPROF_OUT");
    out = fopen(p ? p : "kernels.csv", "w");
    if (!out) return 0;
    fprintf(out, "start_ns,end_ns,gx,gy,gz,bx,by,bz,graph,name\n");
    if (cuptiActivityRegisterCallbacks(req, done) != CUPTI_SUCCESS ||
        cuptiActivityEnable(CUPTI_ACTIVITY_KIND_CONCURRENT_KERNEL) != CUPTI_SUCCESS) {
        fprintf(stderr, "cupti_kernels: could not enable kernel records\n");
        return 0;
    }
    atexit(finish);
    return 1;
}
