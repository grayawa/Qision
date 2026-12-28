// SPDX-License-Identifier: GPL-3.0-or-later
// Failure after a direct submit. With Vulkan headers, no loader or GPU:
// cc -std=gnu11 -Wall -Wextra -Werror tests/host/vulkandirectfailtest.c -pthread -o directfail
#include <assert.h>
#include <fcntl.h>
#include <unistd.h>

static int no_copy(int fd) {
    assert(fd >= 0);
    return -1;
}
#ifdef __APPLE__
// No timed waits in this test. macOS has no pthread_condattr_setclock.
#define pthread_condattr_setclock(attr, clock) ((void)0)
#endif
#define dup no_copy
#include "../../gpu/host/vulkan_direct.c"
#undef dup

static VkResult submission, exporting;
static VkFence pending;
static int file, imported, delivered;

static VkResult VKAPI_CALL submit_one(VkQueue queue, uint32_t n, const VkSubmitInfo* info, VkFence fence) {
    (void)queue;
    assert(n == 1 && info->signalSemaphoreCount == 1);
    if (submission == VK_SUCCESS) pending = fence;
    return submission;
}

static VkResult VKAPI_CALL export_one(VkDevice d, const VkSemaphoreGetFdInfoKHR* info, int* out) {
    (void)d;
    assert(submission == VK_SUCCESS && info->handleType == VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT);
    if (exporting == VK_SUCCESS) *out = file;
    return exporting;
}

static VkResult VKAPI_CALL import_one(VkDevice d, const VkImportFenceFdInfoKHR* info) {
    (void)d;
    imported = info->fd;
    assert(imported >= 0 && close(imported) == 0);
    return VK_SUCCESS;
}

static void picture(void* context, uint32_t set_id, uint32_t index, int fd) {
    (void)context;
    assert(set_id == 1 && index == 0);
    ++delivered;
    if (fd >= 0) close(fd);
    not_sent();
}

int main(void) {
    const struct IdroidDirectHost hooks = {.presented = picture};
    idroid_vulkan_direct(&hooks);
    dev.submit = submit_one;
    dev.semaphore_file = export_one;
    dev.import_fence = import_one;
    struct Chain c = {.set = 1, .app_set = 1, .count = 1, .own = 3};
    c.images[0].last = -1;
    chains = &c;
    told.id = 1;
    VkFence fence = (VkFence)(uintptr_t)1;
    VkSwapchainPresentFenceInfoEXT fences = {.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_PRESENT_FENCE_INFO_EXT,
                                            .swapchainCount = 1, .pFences = &fence};
    VkPresentInfoKHR info = {.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR, .swapchainCount = 1,
                             .pSwapchains = &c.raw, .pImageIndices = &c.own};

    for (int with_fence = 0; with_fence <= 1; ++with_fence) {
        info.pNext = with_fence ? &fences : NULL;
        submission = VK_ERROR_OUT_OF_HOST_MEMORY;
        offers.drawn = kDirectDrawn;
        assert(present(NULL, &info) == submission && !pending && !offers.drawn);
        submission = VK_SUCCESS;
        exporting = VK_ERROR_OUT_OF_HOST_MEMORY;
        offers.drawn = kDirectDrawn;
        // The caller retains a submitted fence on OUT_OF_DATE, but frees it on ordinary errors.
        assert(present(NULL, &info) == VK_ERROR_OUT_OF_DATE_KHR);
        assert(pending == (with_fence ? fence : VK_NULL_HANDLE));
        assert(!delivered && !offers.drawn && !offers.free);
        pending = VK_NULL_HANDLE;
    }
    exporting = VK_ERROR_DEVICE_LOST;
    assert(present(NULL, &info) == VK_ERROR_DEVICE_LOST);

    // The only fd must stay with the image if it cannot be duplicated for the app.
    exporting = VK_SUCCESS;
    file = open("/dev/null", O_RDONLY);
    assert(file >= 0 && direct_offer_made(&offers, 1, 0, 0));
    assert(direct_offer_take(&offers, 1, 0) == 0);
    assert(present(NULL, &info) == VK_SUCCESS);
    assert(!delivered && offers.free && c.images[0].last == file);
    uint32_t index;
    assert(acquire(NULL, c.raw, 0, VK_NULL_HANDLE, fence, &index) == VK_SUCCESS);
    assert(index == c.own && imported == file && c.images[0].last == -1);
    assert(fcntl(file, F_GETFD) < 0);
    // A successful export of -1 means already signalled and can still be delivered.
    file = -1;
    assert(present(NULL, &info) == VK_SUCCESS && delivered == 1);
    puts("direct present failures: ok");
    return 0;
}
