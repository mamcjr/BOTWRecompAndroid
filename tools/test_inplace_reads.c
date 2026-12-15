// Link just the in-place reads choice from the Android renderer, with a fake device, and the attachment feedback loop
// layout RADV reads through (exec.c fbl_setup), its barriers recorded.
#include <assert.h>
#include "../runtime/nvn/vulkan/vk.h"
#include "../runtime/nvn/vulkan/exec.c"

VkG g_vk;
static bool turnip, mali, radv, adreno_8xx;

bool vk_driver_is_turnip(void) { return turnip; }
bool vk_driver_is_mali(void) { return mali; }
bool vk_driver_is_radv(void) { return radv; }
bool vk_turnip_path_on(int setting) { return setting < 0 ? adreno_8xx : setting != 0; }

static VkImageMemoryBarrier2 bars[16];
static int nbars, ncalls;
static VKAPI_ATTR void VKAPI_CALL record_barrier(VkCommandBuffer cb, const VkDependencyInfo *di) {
    (void)cb;
    ncalls++;
    for (uint32_t i = 0; i < di->imageMemoryBarrierCount && nbars < 16; i++) bars[nbars++] = di->pImageMemoryBarriers[i];
}
PFN_vkCmdPipelineBarrier2 vkCmdPipelineBarrier2 = record_barrier;

static void gpu(bool is_turnip, bool is_mali, bool is_radv, uint32_t vendor, uint32_t device) {
    turnip = is_turnip, mali = is_mali, radv = is_radv;
    g_vk.props.vendorID = vendor, g_vk.props.deviceID = device;
}

enum { GEN = VK_IMAGE_LAYOUT_GENERAL, LOOP = VK_IMAGE_LAYOUT_ATTACHMENT_FEEDBACK_LOOP_OPTIMAL_EXT };
static NvnTexture tex[3];
static TexBackend back[3];
static VkRenderingAttachmentInfo ca[3];

// A pass drawing into textures pick[0..n) (-1: an empty slot; dropped: slots begin_pass left without a view, the same
// image in another), its first draw sampling arm[0..na) in place
static void pass(const int *pick, int n, const int *arm, int na, uint32_t shadow, uint32_t dropped) {
    nbars = ncalls = 0;
    st.rt.ncolor = n;
    for (int i = 0; i < n; i++) {
        st.rt.color[i] = pick[i] < 0 ? NULL : &tex[pick[i]];
        bool none = pick[i] < 0 || (dropped >> i & 1);
        ca[i] = (VkRenderingAttachmentInfo){.imageView = none ? VK_NULL_HANDLE : (VkImageView)(uintptr_t)(0x100 + pick[i]),
                                            .imageLayout = VK_IMAGE_LAYOUT_GENERAL};
    }
    ninplace = na;
    for (int i = 0; i < na; i++) inplace_tex[i] = &tex[arm[i]];
    fbl_setup((VkCommandBuffer)(uintptr_t)1, ca, (uint32_t)n, shadow);
    in_pass = true;
}
static bool bar(int i, int t, int from, int to) {
    const VkImageMemoryBarrier2 *b = &bars[i];
    return b->image == back[t].image && b->oldLayout == (VkImageLayout)from && b->newLayout == (VkImageLayout)to &&
           b->subresourceRange.aspectMask == VK_IMAGE_ASPECT_COLOR_BIT && b->subresourceRange.baseMipLevel == 0 &&
           b->subresourceRange.levelCount == VK_REMAINING_MIP_LEVELS && b->subresourceRange.layerCount == VK_REMAINING_ARRAY_LAYERS;
}

int main(void) {
    enum { AUTOMATIC = -1, OFF = 0, ON = 1 };
    // The layout on RADV only, where the driver has it, with dynamic rendering and synchronization2; the switch over that.
    const char *why;
    assert(vk_feedback_loop_want(VK_DRIVER_ID_MESA_RADV, true, true, true, false, NULL, &why) && !strcmp(why, "RADV"));
    assert(!vk_feedback_loop_want(VK_DRIVER_ID_MESA_TURNIP, true, true, true, false, NULL, NULL));
    assert(!vk_feedback_loop_want(VK_DRIVER_ID_ARM_PROPRIETARY, true, true, true, false, NULL, NULL));
    assert(!vk_feedback_loop_want(VK_DRIVER_ID_SAMSUNG_PROPRIETARY, true, true, true, false, NULL, NULL));
    assert(!vk_feedback_loop_want(VK_DRIVER_ID_MESA_RADV, false, true, true, false, "1", &why) && !strcmp(why, "the driver lacks it"));
    assert(!vk_feedback_loop_want(VK_DRIVER_ID_MESA_RADV, true, false, true, false, NULL, NULL));
    assert(!vk_feedback_loop_want(VK_DRIVER_ID_MESA_RADV, true, true, false, false, NULL, NULL));
    assert(!vk_feedback_loop_want(VK_DRIVER_ID_MESA_RADV, true, true, true, false, "0", NULL));
    assert(vk_feedback_loop_want(VK_DRIVER_ID_MESA_TURNIP, true, true, true, false, "1", NULL));
    assert(vk_feedback_loop_want(VK_DRIVER_ID_MESA_RADV, true, true, true, false, "x", NULL));  // (not a number: the driver's)
    // Without DCC instead of the layout, on RADV only, where the driver has image compression control; the switch over
    // that. The layout then off, unless asked for.
    assert(vk_inplace_nodcc_want(VK_DRIVER_ID_MESA_RADV, true, NULL, &why) && !strcmp(why, "RADV"));
    assert(!vk_inplace_nodcc_want(VK_DRIVER_ID_MESA_TURNIP, true, NULL, NULL));
    assert(!vk_inplace_nodcc_want(VK_DRIVER_ID_ARM_PROPRIETARY, true, NULL, NULL));
    assert(!vk_inplace_nodcc_want(VK_DRIVER_ID_SAMSUNG_PROPRIETARY, true, NULL, NULL));
    assert(!vk_inplace_nodcc_want(VK_DRIVER_ID_MESA_RADV, false, "1", &why) && !strcmp(why, "the driver lacks it"));
    assert(!vk_inplace_nodcc_want(VK_DRIVER_ID_MESA_RADV, true, "0", NULL));
    assert(vk_inplace_nodcc_want(VK_DRIVER_ID_MESA_TURNIP, true, "1", NULL));
    assert(!vk_feedback_loop_want(VK_DRIVER_ID_MESA_RADV, true, true, true, true, NULL, &why) &&
           !strcmp(why, "the targets without DCC instead"));
    assert(vk_feedback_loop_want(VK_DRIVER_ID_MESA_RADV, true, true, true, true, "1", NULL));

    // RADV on the Xclipse 960: Automatic samples in place, the targets without DCC or through the feedback loop layout,
    // On samples in place, Off copies; the launcher shows Automatic as on (vk_xclipse960_inplace).
    gpu(false, false, true, 0x144D, 0x04600200);
    assert(vk_xclipse960_radv());
    g_vk.inplace_nodcc = true;
    assert(vk_xclipse960_inplace() && inplace_reads_on(AUTOMATIC) && inplace_reads_on(ON) && !inplace_reads_on(OFF));
    g_vk.inplace_nodcc = false;
    g_vk.feedback_loop = true;
    assert(vk_xclipse960_inplace() && inplace_reads_on(AUTOMATIC) && inplace_reads_on(ON) && !inplace_reads_on(OFF));
    g_vk.feedback_loop = false;  // (a driver with neither: copies unless On, and the launcher says so)
    assert(!vk_xclipse960_inplace() && !inplace_reads_on(AUTOMATIC) && inplace_reads_on(ON) && !inplace_reads_on(OFF));
    g_vk.feedback_loop = true;
    // Samsung's driver on the same GPU, RADV on another Samsung GPU or on an AMD one: copies, as before.
    gpu(false, false, false, 0x144D, 0x04600200);
    assert(!vk_xclipse960_radv() && !vk_xclipse960_inplace() && !inplace_reads_on(AUTOMATIC) && !inplace_reads_on(ON));
    gpu(false, false, true, 0x144D, 0x1);
    assert(!vk_xclipse960_radv() && !vk_xclipse960_inplace() && !inplace_reads_on(AUTOMATIC) && !inplace_reads_on(ON));
    gpu(false, false, true, 0x1002, 0x04600200);
    assert(!vk_xclipse960_radv() && !vk_xclipse960_inplace() && !inplace_reads_on(AUTOMATIC) && !inplace_reads_on(ON));
    // Turnip and Mali unchanged.
    gpu(true, false, false, 0x5143, 0x1);
    adreno_8xx = true;
    assert(inplace_reads_on(AUTOMATIC) && inplace_reads_on(ON) && !inplace_reads_on(OFF));
    adreno_8xx = false;
    assert(!inplace_reads_on(AUTOMATIC) && inplace_reads_on(ON) && !inplace_reads_on(OFF));
    gpu(false, true, false, 0x13B5, 0x1);
    assert(inplace_reads_on(AUTOMATIC) && inplace_reads_on(ON) && !inplace_reads_on(OFF));
    puts("in-place reads choice PASS");

    // Three render targets made with the feedback loop usage (textures.c), A B C.
    for (int i = 0; i < 3; i++) {
        back[i] = (TexBackend){.image = (VkImage)(uintptr_t)(0xA0 + i), .aspect = VK_IMAGE_ASPECT_COLOR_BIT, .fbl = true};
        tex[i].backend = &back[i];
    }
    enum { A, B, C };
    // A pass whose first draw samples A in place: A goes into the layout, as attachment and in descriptors.
    pass((int[]){A, B, C}, 3, (int[]){A}, 1, 0, 0);
    assert(ca[0].imageLayout == (VkImageLayout)LOOP && ca[1].imageLayout == GEN && ca[2].imageLayout == GEN);
    assert(ncalls == 1 && nbars == 1 && bar(0, A, GEN, LOOP) && stat_fbl_enter == 1);
    assert(fbl_slots == 1 && fbl_able == 7 && nfbl == 1);
    assert(fbl_sampled_layout(&tex[A]) == (VkImageLayout)LOOP && fbl_sampled_layout(&tex[B]) == GEN);
    // Its draws sampling B in place end it (B in GENERAL there); sampling A in place, not.
    assert(fbl_ends_pass(1u << B) && !fbl_ends_pass(1u << A));
    st.rt_dirty = true;
    assert(!fbl_ends_pass(1u << B));  // (ending already)
    st.rt_dirty = false;
    // The next pass begin_pass opens over the same targets keeps A there, without another barrier (on RADV each one
    // into the layout decompresses the image): its first draw samples B, which goes in too.
    fbl_keep = true;
    assert(fbl_kept());
    wb_npass = 1;  // (write-backs copy the targets in GENERAL right after the pass: not kept)
    assert(!fbl_kept());
    wb_npass = 0;
    fbl_keep = false;
    assert(!fbl_kept());
    pass((int[]){A, B, C}, 3, (int[]){B}, 1, 0, 0);
    assert(ca[0].imageLayout == (VkImageLayout)LOOP && ca[1].imageLayout == (VkImageLayout)LOOP && ca[2].imageLayout == GEN);
    assert(ncalls == 1 && nbars == 1 && bar(0, B, GEN, LOOP) && stat_fbl_enter == 2 && nfbl == 2);
    // A pass not drawing into A: A goes back to GENERAL, B stays in the layout (no barrier for it).
    pass((int[]){B, C}, 2, NULL, 0, 0, 0);
    assert(ca[0].imageLayout == (VkImageLayout)LOOP && ca[1].imageLayout == GEN);
    assert(nbars == 1 && bar(0, A, LOOP, GEN) && nfbl == 1 && fbl_img[0].image == back[B].image);
    // The end of the pass, a submission: everything back to GENERAL.
    nbars = ncalls = 0;
    fbl_release((VkCommandBuffer)(uintptr_t)1);
    assert(ncalls == 1 && nbars == 1 && bar(0, B, LOOP, GEN) && nfbl == 0 && fbl_slots == 0);
    assert(fbl_sampled_layout(&tex[B]) == GEN);
    in_pass = false;
    assert(!fbl_ends_pass(1u << B));  // (no pass open: the next one puts it there)

    // A drawn into through a BC shadow (another image), and C without the usage: neither goes in, nor ends a pass.
    back[C].fbl = false;
    pass((int[]){A, B, C}, 3, (int[]){A, C}, 2, 1u << A, 0);
    assert(ca[0].imageLayout == GEN && ca[2].imageLayout == GEN && nbars == 0 && fbl_able == 2 && fbl_slots == 0);
    assert(!fbl_ends_pass(1u << A) && !fbl_ends_pass(1u << C) && fbl_ends_pass(1u << B));
    back[C].fbl = true;
    // The same image in two slots (one dropped by begin_pass): one barrier, the slot with a view in the layout.
    pass((int[]){A, A, -1}, 3, (int[]){A}, 1, 0, 1u << 1);
    assert(nbars == 1 && bar(0, A, GEN, LOOP) && ca[0].imageLayout == (VkImageLayout)LOOP && fbl_slots == 1);
    pass((int[]){A, A}, 2, (int[]){A}, 1, 0, 0);  // (both slots with their views: both in the layout, still one image)
    assert(nbars == 0 && fbl_slots == 3 && nfbl == 1);
    // A made again since (a new size): not kept - the new image goes in, the old one gets no barrier.
    back[A].image = (VkImage)(uintptr_t)0xA9;
    pass((int[]){A, B}, 2, NULL, 0, 0, 0);
    assert(nbars == 0 && nfbl == 0 && ca[0].imageLayout == GEN);
    pass((int[]){A, B}, 2, (int[]){A}, 1, 0, 0);
    assert(nbars == 1 && bar(0, A, GEN, LOOP));
    // A freed while in the layout (textures.c, vk_alias_texture_destroyed): forgotten, no barrier for it.
    fbl_forget(&back[A]);
    nbars = ncalls = 0;
    fbl_release((VkCommandBuffer)(uintptr_t)1);
    assert(nbars == 0 && ncalls == 0 && nfbl == 0);
    // Without the extension nothing changes: GENERAL everywhere, no barriers.
    g_vk.feedback_loop = false;
    pass((int[]){A, B, C}, 3, (int[]){A}, 1, 0, 0);
    assert(ncalls == 0 && ca[0].imageLayout == GEN && fbl_slots == 0 && fbl_able == 0 && nfbl == 0);
    assert(!fbl_ends_pass(1u << A));
    puts("feedback loop layout PASS");
    return 0;
}
