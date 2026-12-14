"""Driveclub adapter for the pinned NeuralScale layer. No change to model dimensions."""
def tune(name, s):
    if name.endswith('fsr412_lite.h'):
        return s.replace('VkImage dc_lite_post_input', '''void dc_lite_frame(WlFsr412Lite*, VkImage, VkImageView, void*, void (*)(void*,int));
int dc_lite_shared(WlFsr412Lite*);
int dc_lite_select(WlFsr412Lite*, int);
VkImage dc_lite_post_input''')
    if not name.endswith('fsr412_lite.c'):
        return s
    def once(a,b):
        nonlocal s
        if s.count(a)!=1: raise ValueError(('Lite runtime drift',a,s.count(a)))
        s=s.replace(a,b)
    once('    VkImage post_input;', '''    VkImage post_input, saved_color, shared_img[2];
    VkImageView saved_view, shared_view[2];
    int shared_post, perf;
    VkPipeline fast_pre, fast_k1, fast_k2, tile_pre, tile_k1, tile_k2;
    void *dc_user;
    void (*dc_mark)(void*,int);
    uint64_t dc_wait_us, dc_calls, dc_events, dc_ready, dc_shared;''')
    once('VkImage dc_lite_post_input(', '''void dc_lite_frame(WlFsr412Lite* c, VkImage img, VkImageView view,
                   void* user, void (*mark)(void*,int)) {
    c->saved_color = img;
    c->saved_view = view;
    c->dc_user = user;
    c->dc_mark = mark;
    c->shared_post = 0;
}
int dc_lite_shared(WlFsr412Lite* c) { return c->shared_post; }
int dc_lite_select(WlFsr412Lite* c, int request) {
    c->perf = 0;
    if (request && c->fast_pre && c->fast_k1 && c->fast_k2)
        c->perf = (c->tile_pre && c->tile_k1 && c->tile_k2) ? request : 1;
    return c->perf;
}
static void dc_timing(WlFsr412Lite *c, int stage) {
    if (c->dc_mark) c->dc_mark(c->dc_user,stage);
}
VkImage dc_lite_post_input(''')
    # The two output stages stay separate to limit simultaneous live registers.
    once('        c->pipe[i] = l4_load_pipe', '''        if (i == 1u)
            c->fast_pre = l4_load_pipe(vk, fsr4_dir, "perf0.spv", pd->entry, c->pl[i], pass_sg32);
        if (i == 1u)
            c->tile_pre = l4_load_pipe(vk, fsr4_dir, "tile0.spv", pd->entry, c->pl[i], pass_sg32);
        if (i == 10u) {
            c->tile_k1 = l4_load_pipe(vk, fsr4_dir, "tile9.spv", pd->entry, c->pl[i], 0);
            c->tile_k2 = l4_load_pipe(vk, fsr4_dir, "tile13.spv", pd->entry, c->pl[i], 0);
            c->fast_k1 = l4_load_pipe(vk, fsr4_dir, "perf9.spv", pd->entry, c->pl[i], 0);
            c->fast_k2 = l4_load_pipe(vk, fsr4_dir, "perf13.spv", pd->entry, c->pl[i], 0);
        }
        c->pipe[i] = l4_load_pipe''')
    once('    c->vk.CmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pipe);', '''    if (c->perf && rw == 640u && rh == 360u && (pass == 1u || pass == 10u)) {
        // K2 may be consuming the preceding frame. Check its own jitter.
        float j[2];
        memcpy(j, c->ubo.mapped + ((VkDeviceSize)slot * L4_PASSES + pass) * c->ubo_stride + 24u, sizeof j);
        const int mask = j[0]>=-0.5f && j[0]<=0.5f && j[1]>=-0.5f && j[1]<=0.5f ? c->perf - 1 : 0;
        if (pass == 1u) pipe = (mask & 1) ? c->tile_pre : c->fast_pre;
        if (pass == 10u) pipe = pipe == c->pipe_k2 ? ((mask & 2) ? c->tile_k2 : c->fast_k2)
                                                    : ((mask & 2) ? c->tile_k1 : c->fast_k1);
    }
    c->vk.CmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pipe);''')
    once('        c->vk.CmdDispatch(cb, g[0], g[1], g[2]);', '''        if (pass == 10u && (pipe == c->fast_k1 || pipe == c->fast_k2 || pipe == c->tile_k1 || pipe == c->tile_k2))
            c->vk.CmdDispatch(cb, 40u, 90u, 1u);
        else
            c->vk.CmdDispatch(cb, g[0], g[1], g[2]);''')
    once('    if (c->pipe_k2) vk->DestroyPipeline', '''    if (c->tile_pre) vk->DestroyPipeline(vk->device,c->tile_pre,NULL);
    if (c->tile_k1) vk->DestroyPipeline(vk->device,c->tile_k1,NULL);
    if (c->tile_k2) vk->DestroyPipeline(vk->device,c->tile_k2,NULL);
    if (c->fast_pre) vk->DestroyPipeline(vk->device,c->fast_pre,NULL);
    if (c->fast_k1) vk->DestroyPipeline(vk->device,c->fast_k1,NULL);
    if (c->fast_k2) vk->DestroyPipeline(vk->device,c->fast_k2,NULL);
    if (c->pipe_k2) vk->DestroyPipeline''')
    once('            l4_run_pass(c, cb, c->pipe_k2,  10u, pslot', '''            dc_timing(c, 0);
            dc_timing(c, 6);
            l4_run_pass(c, cb, c->pipe_k2,  10u, pslot''')
    # DriveAA already transitions its three inputs to GENERAL and synchronizes writes.
    s=s.replace('VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL','VK_IMAGE_LAYOUT_GENERAL')
    # Reuse the motion validator's unfiltered HDR+depth image. Only RGB is sampled.
    once('if (prev_ready && c->npu_color_copy[prev].view) {', '''if (prev_ready && (c->shared_view[prev] || c->npu_color_copy[prev].view)) {
            c->shared_post = c->shared_view[prev] != VK_NULL_HANDLE;''')
    once('c->post_input = c->npu_color_copy[prev].img;', '''c->post_input = c->shared_post ? c->shared_img[prev] : c->npu_color_copy[prev].img;''')
    once('c->npu_color_copy[prev].view, VK_IMAGE_LAYOUT_GENERAL, (1u << 10)',
         '(c->shared_post ? c->shared_view[prev] : c->npu_color_copy[prev].view), VK_IMAGE_LAYOUT_GENERAL, (1u << 10)')
    once('        l4_ensure_color_copy(c, cb, cur, color_fmt, rw, rh);', '''        c->shared_img[cur] = c->saved_color;
        c->shared_view[cur] = c->saved_view;
        if (!c->saved_view) {
        l4_ensure_color_copy(c, cb, cur, color_fmt, rw, rh);''')
    once('        c->npu_prev_c[cur] = k;', '''        }
        c->npu_prev_c[cur] = k;''')
    # A completed host write predating submission only needs visibility. Keep the GPU
    # event for outstanding inferences. Never read the slot before worker completion.
    once('        int prev_ready = 0;', '        int prev_ready = 0, done_before_submit = 0;')
    once('            prev_ready = (c->npu_slot_submitted[prev] && c->npu_slot_meta_valid[prev]);','''            prev_ready = (c->npu_slot_submitted[prev] && c->npu_slot_meta_valid[prev]);
            if (prev_ready) {
                pthread_mutex_lock(&c->npu_mu);
                done_before_submit = c->npu_slot_done[prev];
                pthread_mutex_unlock(&c->npu_mu);
            }''')
    once('            if (use_gpu_event_async) {\n                wl_gpu_timer_pause', '''            dc_timing(c, 1);
            if (use_gpu_event_async && !done_before_submit) {
                ++c->dc_events;
                wl_gpu_timer_pause''')
    once('            l4_run_pass(c, cb, c->pipe[10], 10u, pslot', '''            dc_timing(c, 0);
            if (done_before_submit) ++c->dc_ready;
            if (c->shared_post) ++c->dc_shared;
            dc_timing(c, 2);
            l4_run_pass(c, cb, c->pipe[10], 10u, pslot''')
    once('            wrote_out = 1;\n        }\n\n        // Reset ev_async_done', '''            dc_timing(c, 0);
            wrote_out = 1;
        }

        // Reset ev_async_done''')
    once('        c->diag_cpu_wait_us += cw_us;', '''        c->diag_cpu_wait_us += cw_us;
        c->dc_wait_us += cw_us;
        if (++c->dc_calls == 240) {
            printf("PERF_HTP frames=240 sync_cpu_us_avg=%.2f event_waits=%u already_done=%u reused=%u perf=%d\\n",
                   c->dc_wait_us / 240.0, (unsigned)c->dc_events, (unsigned)c->dc_ready,
                   (unsigned)c->dc_shared, c->perf);
            c->dc_wait_us = c->dc_calls = c->dc_events = c->dc_ready = c->dc_shared = 0;
        }''')
    start=s.index('        // 2. Run prepass(N)')
    i=s.index('        if (run_spd) l4_run_pass',start)
    j=s.index('        l4_mem_bar',i)
    s=s[:i]+'''        if (run_spd) {
            dc_timing(c, 3);
            l4_run_pass(c, cb, c->pipe[0], 0u, slot, rw, rh, 0);
            dc_timing(c, 0);
        }
        dc_timing(c, 4);
        l4_run_pass(c, cb, c->pipe[1], 1u, slot, rw, rh, run_spd ? 1 : 0);
        dc_timing(c, 0);
        dc_timing(c, 5);
'''+s[j:]
    once('        c->npu_prev_c[cur] = k;', '''        dc_timing(c, 0);
        c->npu_prev_c[cur] = k;''')
    return s
