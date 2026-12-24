// Render-thread-owned independent Android presentation target. The ordinary
// SDL swapchain is retained while the external target is selected. Old
// presentation resources are not freed merely because the rendering queue is idle.
#define EXTERNAL_RETIRED_MAX 4
typedef struct {
    VkSurfaceKHR surface;
    VkSwapchainKHR swapchain;
    VkImage images[VK_MAX_SWAP_IMAGES];
    VkImageView views[VK_MAX_SWAP_IMAGES];
    VkSemaphore acquire[FRAMES], done[VK_MAX_SWAP_IMAGES];
    uint64_t seq[FRAMES], last_seq;
    uint32_t count;
    VkExtent2D extent;
    VkFormat format;
    int slot;
    bool readback;
    ARTarget target;
    VkPrGeneration present;
    bool presented, reported, held;
    uint32_t held_image;
} ExternalOutput;

static ARTargetMailbox external_mailbox;
static pthread_once_t external_mailbox_once = PTHREAD_ONCE_INIT;
static bool external_mailbox_ok;
static atomic_bool external_available, external_requested, external_running;
static _Atomic(float) external_hz;
static ExternalOutput external_out, external_retired[EXTERNAL_RETIRED_MAX], saved_tablet;
static struct ANativeWindow *saved_tablet_ref;
static bool saved_prerot, saved_lost, saved_fifo120;
static uint32_t saved_prerot_n;
static bool external_failed, external_frame_valid, external_game_present;
static uint64_t external_epoch, external_timeout, external_attempt_start;
static VkSemaphore external_prepared_done;
static VkFence external_prepared_fence;
static void external_reset_timing(void);

static void external_retain(void *w) { ANativeWindow_acquire(w); }
static void external_release(void *w) { ANativeWindow_release(w); }
static void external_init_mailbox(void) {
    external_mailbox_ok = ar_target_init(&external_mailbox, external_retain, external_release) == 0;
}
static bool external_mailbox_ready(void) {
    pthread_once(&external_mailbox_once, external_init_mailbox);
    return external_mailbox_ok;
}
JNIEXPORT void JNICALL Java_com_botwrecompandroid_BOTWRecompAndroidActivity_nativeExternalAvailable(
        JNIEnv *env, jclass cls, jboolean available) {
    (void)env; (void)cls;
    atomic_store(&external_available, available == JNI_TRUE);
}
JNIEXPORT void JNICALL Java_com_botwrecompandroid_BOTWRecompAndroidActivity_nativeExternalRequestState(
        JNIEnv *env, jclass cls, jboolean requested) {
    (void)env; (void)cls;
    atomic_store(&external_requested, requested == JNI_TRUE);
}
JNIEXPORT void JNICALL Java_com_botwrecompandroid_BOTWRecompAndroidActivity_nativeExternalSurface(
        JNIEnv *env, jclass cls, jlong generation, jobject surface, jint w, jint h, jfloat hz) {
    (void)cls;
    if (generation <= 0 || !surface || !external_mailbox_ready()) return;
    struct ANativeWindow *aw = ANativeWindow_fromSurface(env, surface);
    if (aw) ar_target_publish(&external_mailbox, (ARTarget){
        .generation = (uint64_t)generation, .window = aw, .width = w, .height = h, .refresh_hz = hz});
}
JNIEXPORT void JNICALL Java_com_botwrecompandroid_BOTWRecompAndroidActivity_nativeExternalLost(
        JNIEnv *env, jclass cls, jlong generation) {
    (void)env; (void)cls;
    if (generation > 0 && external_mailbox_ready()) ar_target_revoke(&external_mailbox, (uint64_t)generation);
}

static void external_java(const char *name, const char *sig, uint64_t generation, bool value) {
    JNIEnv *env = (JNIEnv *)SDL_GetAndroidJNIEnv();
    jobject activity = (jobject)SDL_GetAndroidActivity();
    if (!env || !activity) return;
    jclass c = (*env)->GetObjectClass(env, activity);
    jmethodID m = c ? (*env)->GetStaticMethodID(env, c, name, sig) : NULL;
    if (m) {
        if (generation) (*env)->CallStaticVoidMethod(env, c, m, (jlong)generation, value ? JNI_TRUE : JNI_FALSE);
        else (*env)->CallStaticVoidMethod(env, c, m, value ? JNI_TRUE : JNI_FALSE);
    }
    if ((*env)->ExceptionCheck(env)) {
        (*env)->ExceptionClear(env);
        atomic_store(&external_requested, false);
    }
    if (c) (*env)->DeleteLocalRef(env, c);
    (*env)->DeleteLocalRef(env, activity);
}
int vk_external_output_state(void) {
    if (atomic_load(&external_requested)) return atomic_load(&external_running) ? 3 : 2;
    return atomic_load(&external_available) ? 1 : 0;
}
void vk_external_output_request(bool selected) {
    atomic_store(&external_requested, selected);
    external_java("selectExternalDisplay", "(Z)V", 0, selected);
}
static bool external_active(void) { return atomic_load(&external_running); }
bool vk_external_output_active(void) { return external_active(); }
static float external_refresh(void) { return atomic_load(&external_hz); }
static bool external_current(void) {
    return !external_failed && atomic_load(&external_requested) &&
        ar_target_current(&external_mailbox, external_out.target.generation);
}
static void external_output_fail(const char *why) {
    if (external_failed) return;
    external_failed = true;
    atomic_store(&external_requested, false);
    LOG("[external] %s; returning to tablet\n", why);
    if (external_out.target.generation)
        external_java("externalFrame", "(JZ)V", external_out.target.generation, false);
}
static void external_capture(ExternalOutput *out) {
    out->surface = g_vk.surface; out->swapchain = g_vk.swapchain;
    out->format = g_vk.sc_format; out->extent = g_vk.sc_extent; out->count = g_vk.sc_count;
    memcpy(out->images, g_vk.sc_images, sizeof out->images);
    memcpy(out->views, g_vk.sc_views, sizeof out->views);
    memcpy(out->acquire, acquire_sem, sizeof out->acquire);
    memcpy(out->done, done_sem, sizeof out->done);
    memcpy(out->seq, slot_seq, sizeof out->seq);
    out->slot = slot; out->readback = swapchain_readback;
    for (int i = 0; i < FRAMES; i++) if (out->seq[i] > out->last_seq) out->last_seq = out->seq[i];
}
static void external_install(const ExternalOutput *out) {
    g_vk.surface = out->surface; g_vk.swapchain = out->swapchain;
    g_vk.sc_format = out->format; g_vk.sc_extent = out->extent; g_vk.sc_count = out->count;
    memcpy(g_vk.sc_images, out->images, sizeof out->images);
    memcpy(g_vk.sc_views, out->views, sizeof out->views);
    memcpy(acquire_sem, out->acquire, sizeof out->acquire);
    memcpy(done_sem, out->done, sizeof out->done);
    memcpy(slot_seq, out->seq, sizeof out->seq);
    slot = out->slot; swapchain_readback = out->readback;
}
// Acquired images may have GPU submissions pending even when present failed.
// A present fence is separate from the renderer's timeline. Legacy drivers
// cannot prove all presents completed; retain those chains, with a finite cap.
static bool external_destroy(ExternalOutput *out) {
    if (!out->target.window) return true;
    if (out->last_seq && vk_completed_seq() < out->last_seq) return false;
    if (out->presented && !out->present.id) return false;
    if (out->held) {
        if (!out->present.id || (!vkReleaseSwapchainImagesEXT && !vkReleaseSwapchainImagesKHR)) return false;
        VkReleaseSwapchainImagesInfoEXT ri = {.sType = VK_STRUCTURE_TYPE_RELEASE_SWAPCHAIN_IMAGES_INFO_EXT,
          .swapchain = out->swapchain, .imageIndexCount = 1, .pImageIndices = &out->held_image};
        VkResult r = vkReleaseSwapchainImagesEXT ? vkReleaseSwapchainImagesEXT(g_vk.dev, &ri) :
            vkReleaseSwapchainImagesKHR(g_vk.dev, &ri);
        if (r != VK_SUCCESS && r != VK_ERROR_SURFACE_LOST_KHR) return false;
        out->held = false;
    }
    if (out->present.id) {
        vk_pr_begin_retire(&out->present);
        if (vk_pr_destroy_retired(&out->present, true) != VK_SUCCESS) return false;
    }
    for (uint32_t i = 0; i < out->count; i++) {
        if (out->views[i]) {
            vk_rp_forget_view(out->views[i]);
            vkDestroyImageView(g_vk.dev, out->views[i], NULL);
        }
        if (out->done[i]) vkDestroySemaphore(g_vk.dev, out->done[i], NULL);
    }
    for (int i = 0; i < FRAMES; i++) if (out->acquire[i]) vkDestroySemaphore(g_vk.dev, out->acquire[i], NULL);
    if (out->swapchain) vkDestroySwapchainKHR(g_vk.dev, out->swapchain, NULL);
    if (out->surface) vkDestroySurfaceKHR(g_vk.inst, out->surface, NULL);
    ar_target_release(&external_mailbox, &out->target);
    *out = (ExternalOutput){0};
    return true;
}
static ExternalOutput *external_free_retired(void) {
    for (int i = 0; i < EXTERNAL_RETIRED_MAX; i++) {
        if (external_retired[i].target.window) external_destroy(&external_retired[i]);
        if (!external_retired[i].target.window) return &external_retired[i];
    }
    return NULL;
}
static bool external_make(ExternalOutput *out, ARTarget target) {
    *out = (ExternalOutput){.target=target};
    VkAndroidSurfaceCreateInfoKHR si = {.sType=VK_STRUCTURE_TYPE_ANDROID_SURFACE_CREATE_INFO_KHR,
        .window=target.window};
    VkBool32 supported = VK_FALSE;
    VkSurfaceCapabilitiesKHR caps;
    if (vkCreateAndroidSurfaceKHR(g_vk.inst, &si, NULL, &out->surface) != VK_SUCCESS ||
        vkGetPhysicalDeviceSurfaceSupportKHR(g_vk.phys, g_vk.qfam, out->surface, &supported) != VK_SUCCESS ||
        !supported || vkGetPhysicalDeviceSurfaceCapabilitiesKHR(g_vk.phys, out->surface, &caps) != VK_SUCCESS)
        goto fail;
    VkExtent2D ext = {(uint32_t)target.width,(uint32_t)target.height};
    // Refuse questionable geometry rather than output the handset's aspect or a rotated picture.
    if (!ext.width || !ext.height || (uint64_t)ext.width * 9 != (uint64_t)ext.height * 16 ||
        (caps.currentExtent.width != UINT32_MAX &&
            (ext.width != caps.currentExtent.width || ext.height != caps.currentExtent.height)) ||
        ext.width < caps.minImageExtent.width || ext.height < caps.minImageExtent.height ||
        ext.width > caps.maxImageExtent.width || ext.height > caps.maxImageExtent.height ||
        !(caps.supportedTransforms & VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR) ||
        caps.currentTransform != VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR) goto fail;
    uint32_t n = 64;
    VkSurfaceFormatKHR fmts[64], fmt = {.format=VK_FORMAT_UNDEFINED};
    VkResult fr = vkGetPhysicalDeviceSurfaceFormatsKHR(g_vk.phys, out->surface, &n, fmts);
    if (fr != VK_SUCCESS && fr != VK_INCOMPLETE) goto fail;
    for (uint32_t i=0; i<n; i++) {
        if ((fmts[i].format == g_vk.sc_format || (n == 1 && fmts[i].format == VK_FORMAT_UNDEFINED)) &&
            fmts[i].colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) {
            fmt = fmts[i]; fmt.format = g_vk.sc_format; break;
        }
    }
    if (fmt.format == VK_FORMAT_UNDEFINED) goto fail;  // ImGui pipelines keep their tablet color format
    VkImageUsageFlags usage = vk_backend_swapchain_usage(caps.supportedUsageFlags);
    VkCompositeAlphaFlagBitsKHR alpha = vk_backend_composite_alpha(caps.supportedCompositeAlpha);
    uint32_t count = caps.minImageCount+1;
    if (caps.maxImageCount && count > caps.maxImageCount) count = caps.maxImageCount;
    if (!usage || !alpha || count > VK_MAX_SWAP_IMAGES) goto fail;
    // FIFO is mandatory and matches the independently clocked display. The
    // user's tablet present-mode settings are left untouched.
    VkSwapchainCreateInfoKHR ci = {.sType=VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR,
      .surface=out->surface,.minImageCount=count,.imageFormat=fmt.format,.imageColorSpace=fmt.colorSpace,
      .imageExtent=ext,.imageArrayLayers=1,.imageUsage=usage,.imageSharingMode=VK_SHARING_MODE_EXCLUSIVE,
      .preTransform=VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR,.compositeAlpha=alpha,
      .presentMode=VK_PRESENT_MODE_FIFO_KHR,.clipped=VK_TRUE};
    if (vkCreateSwapchainKHR(g_vk.dev,&ci,NULL,&out->swapchain)!=VK_SUCCESS) goto fail;
    n = 0;
    if (vkGetSwapchainImagesKHR(g_vk.dev,out->swapchain,&n,NULL)!=VK_SUCCESS || !n || n>VK_MAX_SWAP_IMAGES) goto fail;
    out->count = n;
    if (vkGetSwapchainImagesKHR(g_vk.dev,out->swapchain,&out->count,out->images)!=VK_SUCCESS) goto fail;
    for (uint32_t i=0;i<out->count;i++) {
        VkImageViewCreateInfo vi = {.sType=VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,.image=out->images[i],
          .viewType=VK_IMAGE_VIEW_TYPE_2D,.format=fmt.format,.subresourceRange={VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1}};
        if (vkCreateImageView(g_vk.dev,&vi,NULL,&out->views[i])!=VK_SUCCESS) goto fail;
    }
    if (external_present_fences) {
        VkPrDispatch dispatch = {.device=g_vk.dev, .create_fence=vkCreateFence, .destroy_fence=vkDestroyFence,
          .fence_status=vkGetFenceStatus,.reset_fences=vkResetFences,
          .create_semaphore=vkCreateSemaphore,.destroy_semaphore=vkDestroySemaphore};
        if (vk_pr_init(&out->present,true,dispatch,target.generation,out->count)!=VK_SUCCESS) goto fail;
    }
    out->extent=ext; out->format=fmt.format; out->readback=(usage & VK_IMAGE_USAGE_TRANSFER_SRC_BIT)!=0;
    return true;
fail:
    LOG("[external] unsupported external surface or swapchain\n");
    external_destroy(out);  // no acquired image or submission
    return false;
}
static void external_return(void) {
    external_capture(&external_out);
    // A slot was reserved before entering external mode. Never overwrite a retained chain.
    ExternalOutput *retired = external_free_retired();
    if (!external_destroy(&external_out)) {
        if (!retired) FATAL("External display retirement invariant failed\n");
        *retired=external_out;
        external_out=(ExternalOutput){0};
    }
    external_install(&saved_tablet);
    saved_tablet=(ExternalOutput){0};
    prerot=saved_prerot; prerot_n=saved_prerot_n; g_sc_fifo120=saved_fifo120;
    surface_lost=saved_lost || android_window()!=surface_aw;
    if (saved_tablet_ref) ANativeWindow_release(saved_tablet_ref);
    saved_tablet_ref=NULL;
    atomic_store(&external_running,false);
    atomic_store(&external_hz,0.0f);
    external_failed=false; external_timeout=0; ++external_epoch;
    external_reset_timing();
    LOG("[external] tablet output restored\n");
}
static void external_output_update(void) {
    if (external_active()) {
        if (!external_current() || surface_lost) external_return();
        return;
    }
    if (!atomic_load(&external_requested) || !external_mailbox_ready()) return;
    ARTarget target=ar_target_snapshot(&external_mailbox);
    if (!target.window) return;  // wait until the UI has a real Surface
    if (!external_free_retired() || !android_window() || android_window() != surface_aw || surface_lost || !g_vk.swapchain) {
        LOG("[external] no safe retirement slot or tablet fallback; restart or reconnect\n");
        atomic_store(&external_requested,false);
        external_java("externalFrame","(JZ)V",target.generation,false);
        ar_target_release(&external_mailbox,&target);
        return;
    }
    uint64_t gen=target.generation;
    if (!external_make(&external_out,target)) {
        atomic_store(&external_requested,false);
        external_java("externalFrame","(JZ)V",gen,false);
        return;
    }
    if (!atomic_load(&external_requested) || !ar_target_current(&external_mailbox,gen)) {
        external_destroy(&external_out);
        return;
    }
    external_capture(&saved_tablet);
    saved_prerot=prerot; saved_prerot_n=prerot_n; saved_lost=surface_lost; saved_fifo120=g_sc_fifo120;
    saved_tablet_ref=surface_aw;
    if (saved_tablet_ref) ANativeWindow_acquire(saved_tablet_ref);
    external_install(&external_out);
    prerot=false; prerot_n=0; surface_lost=false;
    atomic_store(&external_hz,target.refresh_hz);
    atomic_store(&external_running,true);
    external_failed=false; external_timeout=0; external_attempt_start=plat_now_ns(); ++external_epoch;
    external_reset_timing();
    LOG("[external] generation %llu: %ux%u, %.1f Hz, present fences %s\n",
        (unsigned long long)gen, external_out.extent.width, external_out.extent.height,
        target.refresh_hz, external_out.present.id ? "yes" : "legacy retained");
}
static void external_acquire_error(VkResult r) {
    if (r == VK_TIMEOUT || r == VK_NOT_READY) {
        uint64_t now=plat_now_ns();
        if (!external_timeout) external_timeout=now;
        if (now-external_timeout < 1000000000ull) return;
    }
    external_output_fail("external acquire unavailable");
}
static bool external_acquired(uint32_t image, VkSemaphore acquired) {
    external_timeout=0;
    external_out.held=true; external_out.held_image=image;
    external_frame_valid=false;
    if (!external_out.present.id) return true;
    VkResult r=vk_pr_prepare(&external_out.present,image,&external_prepared_done,&external_prepared_fence);
    if (r == VK_NOT_READY) {
        VkFence fence=external_out.present.slot[image].fence;
        if (vkWaitForFences(g_vk.dev,1,&fence,VK_TRUE,30000000ull)==VK_SUCCESS)
            r=vk_pr_prepare(&external_out.present,image,&external_prepared_done,&external_prepared_fence);
    }
    if (r==VK_SUCCESS) return true;
    // The acquire was successful: consume its semaphore before retiring.
    uint64_t seq=vk_pending_seq();
    vk_submit_extra(acquired,VK_NULL_HANDLE,VK_NULL_HANDLE);
    if (seq>external_out.last_seq) external_out.last_seq=seq;
    external_output_fail("external present fence not ready");
    return false;
}
static VkSemaphore external_done(void) { return external_prepared_done; }
static VkFence *external_fence(void) { return &external_prepared_fence; }
static void external_presented(uint32_t img,VkResult r,uint64_t seq) {
    if (seq>external_out.last_seq) external_out.last_seq=seq;
    external_out.presented=true;
    external_out.held=(r==VK_ERROR_OUT_OF_HOST_MEMORY || r==VK_ERROR_OUT_OF_DEVICE_MEMORY);
    if (external_out.present.id) vk_pr_present_result(&external_out.present,img,r);
    if (r==VK_SUCCESS || r==VK_SUBOPTIMAL_KHR) {
        if (!external_out.reported && external_frame_valid && external_current()) {
            external_out.reported=true;
            external_java("externalFrame","(JZ)V",external_out.target.generation,true);
        } else if (!external_out.reported && plat_now_ns() - external_attempt_start > 5000000000ull) {
            external_output_fail("no valid external game frame");
        }
    } else external_output_fail("external present failed");
}
