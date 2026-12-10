/* Preserve the Android readback and shared allocation hooks without editing
 * the x86 bytes after recompilation. The compiler declares the matching slots. */
typedef enum { AOT_ALLOC, AOT_GET, AOT_GET_COUNTED } AotGpuCall;
typedef struct {
    uintptr_t site, function;
    AotGpuCall kind;
    int tail;
} AotGpuHook;

static uint32_t aot_gpu_call(void *context, GuestRegsEx *regs) {
    const AotGpuHook *hook = context;
    const uint64_t *gpr = regs->gpr;
    uint64_t result;
    if (hook->kind == AOT_ALLOC) {
        typedef uint64_t (ABI *Allocate)(uint32_t, uint32_t, uint32_t, uint32_t);
        result = ((Allocate)hook->function)(gpr[GUEST_RDI], gpr[GUEST_RSI], gpr[GUEST_RDX], hook->site);
    } else {
        void *object = (void *)(uintptr_t)gpr[GUEST_RDI];
        void **out = (void **)(uintptr_t)gpr[GUEST_RDX];
        uint32_t *count = (uint32_t *)(uintptr_t)gpr[GUEST_RCX];
        if (hook->kind == AOT_GET_COUNTED) {
            typedef _Bool (ABI *Get)(void *, uint32_t, void **, uint32_t *, uint32_t);
            result = ((Get)hook->function)(object, gpr[GUEST_RSI], out, count, gpr[GUEST_R14]);
        } else {
            typedef _Bool (ABI *Get)(void *, uint32_t, void **, uint32_t *);
            result = ((Get)hook->function)(object, gpr[GUEST_RSI], out, count);
        }
    }
    regs->gpr[GUEST_RAX] = result;
    regs->rip = (uintptr_t)image + hook->site + 5;
    return hook->tail ? GUEST_HOOK_RETURN : GUEST_HOOK_JUMP;
}

static int aot_gpu_hook_matches(AotGpuHook *hook, uint64_t size, uintptr_t target,
                                const unsigned char *prefix, size_t prefix_size) {
    if (!hook->function || hook->site < prefix_size || hook->site + 5 > size || target >= size) return 0;
    const unsigned char *at = image + hook->site;
    int32_t displacement;
    memcpy(&displacement, at + 1, sizeof(displacement));
    hook->tail = hook->kind == AOT_ALLOC && at[0] == 0xe9;
    return (at[0] == 0xe8 || hook->tail) && (int64_t)hook->site + 5 + displacement == (int64_t)target &&
           (!prefix_size || !memcmp(at - prefix_size, prefix, prefix_size)) &&
           guest_cpu_has_hook_slot((uintptr_t)at);
}

static int aot_gpu_hook_install(AotGpuHook *hook) {
    return guest_cpu_hook_slot((uintptr_t)image + hook->site, 5, aot_gpu_call, hook);
}

static void aot_install_gpu_hooks(uint64_t size) {
    static AotGpuHook allocations[] = {
        { .site = 0x744379 }, { .site = 0x744c8c }, { .site = 0x75848e }, { .site = 0x7584c4 },
        { .site = 0x100acff }, { .site = 0x100ad1c }, { .site = 0x7584e1 },
    };
    const uintptr_t base = (uintptr_t)image;
    const uintptr_t allocator = 0x753a80, video = 0x753b40, getter = 0x758980;
    const char *pad = getenv("BB_SHARED_PAD");
    const unsigned padding = pad ? (unsigned)strtoul(pad, NULL, 0) : 3;
    const int log = BB_DIAGNOSTIC_ENV("BB_SHARED_LOG") != NULL;
    unsigned alloc_count = 0;
    if (size > video && (padding || log)) {
        const uintptr_t wrapper = bbgpu_shared_alloc_hook(base + allocator, base);
        for (size_t i = 0; i < sizeof(allocations) / sizeof(*allocations); ++i) {
            AotGpuHook *hook = &allocations[i];
            const int payload = hook->site == 0x75848e || hook->site == 0x7584c4;
            const int count = hook->site == 0x7584e1;
            if (!(log && !count) && !((padding & 1) && payload) && !((padding & 2) && count)) continue;
            hook->function = wrapper;
            if (aot_gpu_hook_matches(hook, size, count ? video : allocator, NULL, 0))
                alloc_count += aot_gpu_hook_install(hook);
        }
    }
    if (size <= getter) return;
    static AotGpuHook exposure[] = {
        { .site = 0x702ab9, .kind = AOT_GET }, { .site = 0x702ae3, .kind = AOT_GET },
        { .site = 0x702b0d, .kind = AOT_GET },
    };
    static const unsigned char clear_count[] = {0x31, 0xc9}, query_count[] = {0x4c, 0x89, 0xf9};
    int exposure_valid = 1;
    for (unsigned i = 0; i < 3; ++i) {
        exposure[i].function = bbgpu_exposure_exact_hook(base + getter, i);
        exposure_valid &= aot_gpu_hook_matches(&exposure[i], size, getter, clear_count, sizeof(clear_count));
    }
    unsigned exposure_count = 0;
    if (exposure_valid) {
        for (unsigned i = 0; i < 3; ++i) exposure_count += aot_gpu_hook_install(&exposure[i]);
        if (exposure_count != 3) {
            for (unsigned i = 0; i < 3; ++i) guest_cpu_hook_slot_clear(base + exposure[i].site);
            exposure_count = 0;
        }
    }
    static AotGpuHook cloud = { .site = 0x60265e, .kind = AOT_GET_COUNTED };
    static AotGpuHook query = { .site = 0x1051f3c, .kind = AOT_GET_COUNTED };
    static AotGpuHook crowd = { .site = 0x574d79, .kind = AOT_GET };
    const char *cloud_exact = getenv("BB_CLOUD_EXACT");
    cloud.kind = cloud_exact && cloud_exact[0] == '0' ? AOT_GET : AOT_GET_COUNTED;
    cloud.function = bbgpu_cloud_hook(base);
    query.function = bbgpu_query_hook(base);
    crowd.function = bbgpu_crowd_hook(base);
    int cloud_installed = cloud.site >= 7 && cloud.site + 5 <= size &&
        !memcmp(image + cloud.site - 7, "\x48\x8d", 2) &&
        aot_gpu_hook_matches(&cloud, size, getter, NULL, 0) && aot_gpu_hook_install(&cloud);
    int query_installed = aot_gpu_hook_matches(&query, size, getter, query_count, sizeof(query_count)) &&
        aot_gpu_hook_install(&query);
    int crowd_installed = aot_gpu_hook_matches(&crowd, size, getter, clear_count, sizeof(clear_count)) &&
        aot_gpu_hook_install(&crowd);
    printf("AOT GPU hooks: shared allocations=%u exposure=%u clouds=%d queries=%d crowds=%d\n",
           alloc_count, exposure_count, cloud_installed, query_installed, crowd_installed);
}
