// VK_LAYER_KONKR_robustness2 —— 为 PanVK(v7/Bifrost) 模拟 VK_EXT_robustness2 的 nullDescriptor。
//
// 背景：gamescope 创建 device 时要求 VK_EXT_robustness2 + nullDescriptor=true，
// 而 Mesa 的 panvk 在 Bifrost(v7) 上没实现（源码 `PAN_ARCH >= 10`，且
// panvk_vX_nir_lower_descriptors.c 里有三处 "TODO/Bifrost: Null descriptors"）。
//
// 本层做三件事：
//   1. 向应用报告 VK_EXT_robustness2，并把 nullDescriptor 置 true；
//   2. vkCreateDevice 时把该扩展和特性结构从调用链里摘掉（驱动不支持）；
//   3. 拦截 vkUpdateDescriptorSets，把 VK_NULL_HANDLE 的 image/buffer
//      替换成 1x1 零像素图 / 64KiB 零 buffer —— 采样时得到 0，符合语义。
//
// 仅当环境变量 GAMESCOPE_VK_R2=1 时启用（见 manifest 的 enable_environment），
// 避免影响其它 Vulkan 程序。原型阶段假定单 instance + 单 device。

#define _GNU_SOURCE
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vulkan/vulkan.h>
#include <vulkan/vk_layer.h>

#define LAYER_NAME "VK_LAYER_KONKR_robustness2"
#define DUMMY_BUF_SIZE (64 * 1024)

#define EXPORT __attribute__((visibility("default")))

static void r2_log(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    fputs("[konkr-r2] ", stderr);
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
    va_end(ap);
}

typedef struct {
    VkInstance instance;
    PFN_vkGetInstanceProcAddr gipa;
} inst_state;

typedef struct {
    VkDevice device;
    PFN_vkGetDeviceProcAddr gdpa;

    PFN_vkCreateImage CreateImage;
    PFN_vkCreateImageView CreateImageView;
    PFN_vkCreateBuffer CreateBuffer;
    PFN_vkCreateBufferView CreateBufferView;
    PFN_vkGetImageMemoryRequirements GetImageMemoryRequirements;
    PFN_vkGetBufferMemoryRequirements GetBufferMemoryRequirements;
    PFN_vkGetPhysicalDeviceMemoryProperties GetPhysicalDeviceMemoryProperties;
    PFN_vkAllocateMemory AllocateMemory;
    PFN_vkBindImageMemory BindImageMemory;
    PFN_vkBindBufferMemory BindBufferMemory;
    PFN_vkMapMemory MapMemory;
    PFN_vkUnmapMemory UnmapMemory;
    PFN_vkCreateCommandPool CreateCommandPool;
    PFN_vkAllocateCommandBuffers AllocateCommandBuffers;
    PFN_vkBeginCommandBuffer BeginCommandBuffer;
    PFN_vkEndCommandBuffer EndCommandBuffer;
    PFN_vkCmdPipelineBarrier CmdPipelineBarrier;
    PFN_vkGetDeviceQueue GetDeviceQueue;
    PFN_vkQueueSubmit QueueSubmit;
    PFN_vkQueueWaitIdle QueueWaitIdle;
    PFN_vkDestroyImage DestroyImage;
    PFN_vkDestroyImageView DestroyImageView;
    PFN_vkDestroyBuffer DestroyBuffer;
    PFN_vkDestroyBufferView DestroyBufferView;
    PFN_vkFreeMemory FreeMemory;
    PFN_vkDestroyCommandPool DestroyCommandPool;
    PFN_vkUpdateDescriptorSets UpdateDescriptorSets;
    PFN_vkDestroyDevice DestroyDevice;

    VkPhysicalDevice phys;
    VkImage dummy_image;
    VkImageView dummy_image_view;
    VkDeviceMemory dummy_image_mem;
    VkBuffer dummy_buffer;
    VkDeviceMemory dummy_buffer_mem;
    VkBufferView dummy_buffer_view;
    int dummies_ready;
} dev_state;

static inst_state g_inst;
static dev_state g_dev;

/* ------------------------------------------------------------------ */

static VkLayerInstanceCreateInfo *find_instance_link(const void *pNext)
{
    VkLayerInstanceCreateInfo *p = (VkLayerInstanceCreateInfo *)pNext;
    while (p) {
        if (p->sType == VK_STRUCTURE_TYPE_LOADER_INSTANCE_CREATE_INFO &&
            p->function == VK_LAYER_LINK_INFO)
            return p;
        p = (VkLayerInstanceCreateInfo *)p->pNext;
    }
    return NULL;
}

static VkLayerDeviceCreateInfo *find_device_link(const void *pNext)
{
    VkLayerDeviceCreateInfo *p = (VkLayerDeviceCreateInfo *)pNext;
    while (p) {
        if (p->sType == VK_STRUCTURE_TYPE_LOADER_DEVICE_CREATE_INFO &&
            p->function == VK_LAYER_LINK_INFO)
            return p;
        p = (VkLayerDeviceCreateInfo *)p->pNext;
    }
    return NULL;
}

static int is_robustness2(const VkBaseOutStructure *s)
{
    return s->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ROBUSTNESS_2_FEATURES_EXT;
}

/* 在单条链里摘掉 robustness2 节点，返回被摘掉的节点，*parent_out 为其前驱（可为 NULL）。 */
static VkBaseOutStructure *unlink_node(VkBaseOutStructure **phead, VkBaseOutStructure **parent_out)
{
    VkBaseOutStructure *prev = NULL;
    VkBaseOutStructure *cur = *phead;
    while (cur) {
        if (is_robustness2(cur)) {
            *phead = cur->pNext;
            if (parent_out)
                *parent_out = prev;
            return cur;
        }
        prev = cur;
        cur = cur->pNext;
    }
    if (parent_out)
        *parent_out = NULL;
    return NULL;
}

/* pNext 里可能嵌在 VkPhysicalDeviceFeatures2(KHR) 的链里，两种情况都处理。 */
typedef struct {
    VkBaseOutStructure *node;
    VkBaseOutStructure **head; /* 它所在的链头（可能是 &info.pNext 或 &features2->pNext） */
} removed_node;

static removed_node remove_robustness2(VkDeviceCreateInfo *info)
{
    removed_node r = { 0 };
    r.node = unlink_node((VkBaseOutStructure **)&info->pNext, NULL);
    if (r.node) {
        r.head = (VkBaseOutStructure **)&info->pNext;
        return r;
    }
    VkBaseOutStructure *n = (VkBaseOutStructure *)info->pNext;
    while (n) {
        if (n->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2 ||
            n->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2_KHR) {
            VkBaseOutStructure *node = unlink_node(&n->pNext, NULL);
            if (node) {
                r.node = node;
                r.head = &n->pNext;
                return r;
            }
        }
        n = n->pNext;
    }
    return r;
}

static uint32_t find_memory_type(VkPhysicalDevice phys, uint32_t bits, VkMemoryPropertyFlags props)
{
    VkPhysicalDeviceMemoryProperties mp;
    memset(&mp, 0, sizeof(mp));
    g_dev.GetPhysicalDeviceMemoryProperties(phys, &mp);
    for (uint32_t i = 0; i < mp.memoryTypeCount; i++)
        if ((bits & (1u << i)) && (mp.memoryTypes[i].propertyFlags & props) == props)
            return i;
    for (uint32_t i = 0; i < mp.memoryTypeCount; i++)
        if (bits & (1u << i))
            return i;
    return UINT32_MAX;
}

/* ------------------------------------------------------------------ */
/* dummy 资源                                                          */
/* ------------------------------------------------------------------ */

static int make_dummy_image(void)
{
    VkImageCreateInfo ici = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
        .imageType = VK_IMAGE_TYPE_2D,
        .format = VK_FORMAT_R8G8B8A8_UNORM,
        .extent = { 1, 1, 1 },
        .mipLevels = 1,
        .arrayLayers = 1,
        .samples = VK_SAMPLE_COUNT_1_BIT,
        .tiling = VK_IMAGE_TILING_OPTIMAL,
        .usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
        .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
        .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
    };
    if (g_dev.CreateImage(g_dev.device, &ici, NULL, &g_dev.dummy_image) != VK_SUCCESS) {
        r2_log("CreateImage(dummy) failed");
        return -1;
    }
    VkMemoryRequirements mr;
    g_dev.GetImageMemoryRequirements(g_dev.device, g_dev.dummy_image, &mr);
    VkMemoryAllocateInfo mai = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
        .allocationSize = mr.size,
        .memoryTypeIndex = find_memory_type(g_dev.phys, mr.memoryTypeBits,
                                            VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT),
    };
    if (g_dev.AllocateMemory(g_dev.device, &mai, NULL, &g_dev.dummy_image_mem) != VK_SUCCESS) {
        r2_log("AllocateMemory(dummy image) failed");
        return -1;
    }
    g_dev.BindImageMemory(g_dev.device, g_dev.dummy_image, g_dev.dummy_image_mem, 0);

    VkImageViewCreateInfo vci = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
        .image = g_dev.dummy_image,
        .viewType = VK_IMAGE_VIEW_TYPE_2D,
        .format = VK_FORMAT_R8G8B8A8_UNORM,
        .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 },
    };
    if (g_dev.CreateImageView(g_dev.device, &vci, NULL, &g_dev.dummy_image_view) != VK_SUCCESS) {
        r2_log("CreateImageView(dummy) failed");
        return -1;
    }

    VkCommandPoolCreateInfo pci = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
        .queueFamilyIndex = 0,
    };
    VkCommandPool pool;
    if (g_dev.CreateCommandPool(g_dev.device, &pci, NULL, &pool) != VK_SUCCESS)
        return -1;
    VkCommandBufferAllocateInfo cbai = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
        .commandPool = pool,
        .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
        .commandBufferCount = 1,
    };
    VkCommandBuffer cb;
    if (g_dev.AllocateCommandBuffers(g_dev.device, &cbai, &cb) != VK_SUCCESS) {
        g_dev.DestroyCommandPool(g_dev.device, pool, NULL);
        return -1;
    }
    VkCommandBufferBeginInfo bi = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    g_dev.BeginCommandBuffer(cb, &bi);
    VkImageMemoryBarrier b = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
        .srcAccessMask = 0,
        .dstAccessMask = VK_ACCESS_SHADER_READ_BIT,
        .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
        .newLayout = VK_IMAGE_LAYOUT_GENERAL,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = g_dev.dummy_image,
        .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 },
    };
    g_dev.CmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                             VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0, NULL, 1, &b);
    g_dev.EndCommandBuffer(cb);

    VkQueue q = VK_NULL_HANDLE;
    g_dev.GetDeviceQueue(g_dev.device, 0, 0, &q);
    VkSubmitInfo si = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
                        .commandBufferCount = 1,
                        .pCommandBuffers = &cb };
    if (q) {
        g_dev.QueueSubmit(q, 1, &si, VK_NULL_HANDLE);
        g_dev.QueueWaitIdle(q);
    }
    g_dev.DestroyCommandPool(g_dev.device, pool, NULL);
    return 0;
}

static int make_dummy_buffer(void)
{
    VkBufferCreateInfo bci = {
        .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
        .size = DUMMY_BUF_SIZE,
        .usage = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                 VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_TEXEL_BUFFER_BIT |
                 VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT,
        .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
    };
    if (g_dev.CreateBuffer(g_dev.device, &bci, NULL, &g_dev.dummy_buffer) != VK_SUCCESS) {
        r2_log("CreateBuffer(dummy) failed");
        return -1;
    }
    VkMemoryRequirements mr;
    g_dev.GetBufferMemoryRequirements(g_dev.device, g_dev.dummy_buffer, &mr);
    VkMemoryAllocateInfo mai = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
        .allocationSize = mr.size,
        .memoryTypeIndex = find_memory_type(g_dev.phys, mr.memoryTypeBits,
                                            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                                VK_MEMORY_PROPERTY_HOST_COHERENT_BIT),
    };
    if (g_dev.AllocateMemory(g_dev.device, &mai, NULL, &g_dev.dummy_buffer_mem) != VK_SUCCESS) {
        r2_log("AllocateMemory(dummy buffer) failed");
        return -1;
    }
    g_dev.BindBufferMemory(g_dev.device, g_dev.dummy_buffer, g_dev.dummy_buffer_mem, 0);
    void *p = NULL;
    if (g_dev.MapMemory(g_dev.device, g_dev.dummy_buffer_mem, 0, VK_WHOLE_SIZE, 0, &p) == VK_SUCCESS && p) {
        memset(p, 0, DUMMY_BUF_SIZE);
        g_dev.UnmapMemory(g_dev.device, g_dev.dummy_buffer_mem);
    }
    VkBufferViewCreateInfo bvci = {
        .sType = VK_STRUCTURE_TYPE_BUFFER_VIEW_CREATE_INFO,
        .buffer = g_dev.dummy_buffer,
        .format = VK_FORMAT_R8G8B8A8_UNORM,
        .offset = 0,
        .range = 4096,
    };
    g_dev.CreateBufferView(g_dev.device, &bvci, NULL, &g_dev.dummy_buffer_view);
    return 0;
}

static int ensure_dummies(void)
{
    if (g_dev.dummies_ready)
        return 0;
    if (make_dummy_image() != 0 || make_dummy_buffer() != 0)
        return -1;
    g_dev.dummies_ready = 1;
    r2_log("dummy resources ready");
    return 0;
}

/* ------------------------------------------------------------------ */
/* device 拦截                                                         */
/* ------------------------------------------------------------------ */

static VKAPI_ATTR void VKAPI_CALL r2_vkUpdateDescriptorSets(
    VkDevice device, uint32_t writeCount, const VkWriteDescriptorSet *pWrites,
    uint32_t copyCount, const VkCopyDescriptorSet *pCopies)
{
    if (writeCount == 0 || !g_dev.UpdateDescriptorSets || ensure_dummies() != 0) {
        g_dev.UpdateDescriptorSets(device, writeCount, pWrites, copyCount, pCopies);
        return;
    }

    VkWriteDescriptorSet *writes = calloc(writeCount, sizeof(*writes));
    if (!writes) {
        g_dev.UpdateDescriptorSets(device, writeCount, pWrites, copyCount, pCopies);
        return;
    }
    memcpy(writes, pWrites, writeCount * sizeof(*writes));

    void *allocs[512] = { 0 };
    uint32_t nallocs = 0;
    uint32_t replaced = 0;

    for (uint32_t i = 0; i < writeCount; i++) {
        VkWriteDescriptorSet *w = &writes[i];
        if (w->descriptorCount == 0 || !w->pImageInfo && !w->pBufferInfo && !w->pTexelBufferView)
            continue;

        switch (w->descriptorType) {
        case VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER:
        case VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE:
        case VK_DESCRIPTOR_TYPE_STORAGE_IMAGE:
        case VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT: {
            if (!w->pImageInfo)
                break;
            int need = 0;
            for (uint32_t k = 0; k < w->descriptorCount; k++)
                if (w->pImageInfo[k].imageView == VK_NULL_HANDLE)
                    need = 1;
            if (!need)
                break;
            VkDescriptorImageInfo *copy = malloc(w->descriptorCount * sizeof(*copy));
            if (!copy)
                break;
            memcpy(copy, w->pImageInfo, w->descriptorCount * sizeof(*copy));
            for (uint32_t k = 0; k < w->descriptorCount; k++) {
                if (copy[k].imageView == VK_NULL_HANDLE) {
                    copy[k].imageView = g_dev.dummy_image_view;
                    copy[k].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
                    replaced++;
                }
            }
            w->pImageInfo = copy;
            if (nallocs < 512)
                allocs[nallocs++] = copy;
            break;
        }
        case VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER:
        case VK_DESCRIPTOR_TYPE_STORAGE_BUFFER:
        case VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC:
        case VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC: {
            if (!w->pBufferInfo)
                break;
            int need = 0;
            for (uint32_t k = 0; k < w->descriptorCount; k++)
                if (w->pBufferInfo[k].buffer == VK_NULL_HANDLE)
                    need = 1;
            if (!need)
                break;
            VkDescriptorBufferInfo *copy = malloc(w->descriptorCount * sizeof(*copy));
            if (!copy)
                break;
            memcpy(copy, w->pBufferInfo, w->descriptorCount * sizeof(*copy));
            for (uint32_t k = 0; k < w->descriptorCount; k++) {
                if (copy[k].buffer == VK_NULL_HANDLE) {
                    copy[k].buffer = g_dev.dummy_buffer;
                    copy[k].offset = 0;
                    copy[k].range = DUMMY_BUF_SIZE;
                    replaced++;
                }
            }
            w->pBufferInfo = copy;
            if (nallocs < 512)
                allocs[nallocs++] = copy;
            break;
        }
        case VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER:
        case VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER: {
            if (!w->pTexelBufferView)
                break;
            int need = 0;
            for (uint32_t k = 0; k < w->descriptorCount; k++)
                if (w->pTexelBufferView[k] == VK_NULL_HANDLE)
                    need = 1;
            if (!need)
                break;
            VkBufferView *copy = malloc(w->descriptorCount * sizeof(*copy));
            if (!copy)
                break;
            memcpy(copy, w->pTexelBufferView, w->descriptorCount * sizeof(*copy));
            for (uint32_t k = 0; k < w->descriptorCount; k++) {
                if (copy[k] == VK_NULL_HANDLE) {
                    copy[k] = g_dev.dummy_buffer_view;
                    replaced++;
                }
            }
            w->pTexelBufferView = copy;
            if (nallocs < 512)
                allocs[nallocs++] = copy;
            break;
        }
        default:
            break;
        }
    }

    if (replaced)
        r2_log("replaced %u null descriptor(s)", replaced);

    g_dev.UpdateDescriptorSets(device, writeCount, writes, copyCount, pCopies);

    for (uint32_t i = 0; i < nallocs; i++)
        free(allocs[i]);
    free(writes);
}

static VKAPI_ATTR void VKAPI_CALL r2_vkDestroyDevice(VkDevice device, const VkAllocationCallbacks *pAllocator)
{
    PFN_vkDestroyDevice next = g_dev.DestroyDevice;
    if (!next)
        return;
    if (device == g_dev.device && g_dev.dummies_ready) {
        g_dev.DestroyBufferView(g_dev.device, g_dev.dummy_buffer_view, NULL);
        g_dev.DestroyBuffer(g_dev.device, g_dev.dummy_buffer, NULL);
        g_dev.FreeMemory(g_dev.device, g_dev.dummy_buffer_mem, NULL);
        g_dev.DestroyImageView(g_dev.device, g_dev.dummy_image_view, NULL);
        g_dev.DestroyImage(g_dev.device, g_dev.dummy_image, NULL);
        g_dev.FreeMemory(g_dev.device, g_dev.dummy_image_mem, NULL);
        memset(&g_dev, 0, sizeof(g_dev));
    }
    next(device, pAllocator);
}

/* ------------------------------------------------------------------ */
/* 创建 / 枚举                                                         */
/* ------------------------------------------------------------------ */

static VKAPI_ATTR VkResult VKAPI_CALL r2_vkCreateDevice(
    VkPhysicalDevice physicalDevice, const VkDeviceCreateInfo *pCreateInfo,
    const VkAllocationCallbacks *pAllocator, VkDevice *pDevice)
{
    VkLayerDeviceCreateInfo *link = find_device_link(pCreateInfo->pNext);
    if (!link)
        return VK_ERROR_INITIALIZATION_FAILED;
    PFN_vkGetInstanceProcAddr next_gipa = link->u.pLayerInfo->pfnNextGetInstanceProcAddr;
    PFN_vkGetDeviceProcAddr next_gdpa = link->u.pLayerInfo->pfnNextGetDeviceProcAddr;
    PFN_vkCreateDevice next_create =
        (PFN_vkCreateDevice)next_gipa(g_inst.instance, "vkCreateDevice");
    link->u.pLayerInfo = link->u.pLayerInfo->pNext;
    if (!next_create)
        return VK_ERROR_INITIALIZATION_FAILED;

    const char **names = NULL;
    uint32_t name_count = 0;
    if (pCreateInfo->enabledExtensionCount) {
        names = malloc(pCreateInfo->enabledExtensionCount * sizeof(char *));
        if (names) {
            for (uint32_t i = 0; i < pCreateInfo->enabledExtensionCount; i++) {
                const char *n = pCreateInfo->ppEnabledExtensionNames[i];
                if (n && !strcmp(n, VK_EXT_ROBUSTNESS_2_EXTENSION_NAME))
                    continue;
                names[name_count++] = n;
            }
        }
    }

    VkDeviceCreateInfo info = *pCreateInfo;
    if (names) {
        info.enabledExtensionCount = name_count;
        info.ppEnabledExtensionNames = names;
    }

    removed_node rm = remove_robustness2(&info);

    VkResult r = next_create(physicalDevice, &info, pAllocator, pDevice);

    if (rm.node) {
        rm.node->pNext = *rm.head;
        *rm.head = rm.node;
    }
    free(names);

    if (r != VK_SUCCESS)
        return r;

    memset(&g_dev, 0, sizeof(g_dev));
    g_dev.device = *pDevice;
    g_dev.gdpa = next_gdpa;
    g_dev.phys = physicalDevice;

    PFN_vkGetDeviceProcAddr g = next_gdpa;
#define LOAD(field, name) g_dev.field = (PFN_vk##name)g(*pDevice, "vk" #name)
    LOAD(DestroyDevice, DestroyDevice);
    LOAD(CreateImage, CreateImage);
    LOAD(CreateImageView, CreateImageView);
    LOAD(CreateBuffer, CreateBuffer);
    LOAD(CreateBufferView, CreateBufferView);
    LOAD(GetImageMemoryRequirements, GetImageMemoryRequirements);
    LOAD(GetBufferMemoryRequirements, GetBufferMemoryRequirements);
    LOAD(AllocateMemory, AllocateMemory);
    LOAD(BindImageMemory, BindImageMemory);
    LOAD(BindBufferMemory, BindBufferMemory);
    LOAD(MapMemory, MapMemory);
    LOAD(UnmapMemory, UnmapMemory);
    LOAD(CreateCommandPool, CreateCommandPool);
    LOAD(AllocateCommandBuffers, AllocateCommandBuffers);
    LOAD(BeginCommandBuffer, BeginCommandBuffer);
    LOAD(EndCommandBuffer, EndCommandBuffer);
    LOAD(CmdPipelineBarrier, CmdPipelineBarrier);
    LOAD(GetDeviceQueue, GetDeviceQueue);
    LOAD(QueueSubmit, QueueSubmit);
    LOAD(QueueWaitIdle, QueueWaitIdle);
    LOAD(DestroyImage, DestroyImage);
    LOAD(DestroyImageView, DestroyImageView);
    LOAD(DestroyBuffer, DestroyBuffer);
    LOAD(DestroyBufferView, DestroyBufferView);
    LOAD(FreeMemory, FreeMemory);
    LOAD(DestroyCommandPool, DestroyCommandPool);
    LOAD(UpdateDescriptorSets, UpdateDescriptorSets);
#undef LOAD

    /* instance 级函数，必须走 GIPA，不能用 vkGetDeviceProcAddr */
    g_dev.GetPhysicalDeviceMemoryProperties =
        (PFN_vkGetPhysicalDeviceMemoryProperties)g_inst.gipa(
            g_inst.instance, "vkGetPhysicalDeviceMemoryProperties");

    r2_log("device created (robustness2 stripped, nullDescriptor emulated)");
    return VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL r2_vkEnumerateDeviceExtensionProperties(
    VkPhysicalDevice physicalDevice, const char *pLayerName, uint32_t *pPropertyCount,
    VkExtensionProperties *pProperties)
{
    PFN_vkEnumerateDeviceExtensionProperties next =
        (PFN_vkEnumerateDeviceExtensionProperties)g_inst.gipa(
            g_inst.instance, "vkEnumerateDeviceExtensionProperties");
    if (!next)
        return VK_ERROR_INITIALIZATION_FAILED;

    r2_log("EnumerateDeviceExtensionProperties(layer=%s)", pLayerName ? pLayerName : "app");
    if (pLayerName)
        return next(physicalDevice, pLayerName, pPropertyCount, pProperties);

    uint32_t count = 0;
    VkResult r = next(physicalDevice, NULL, &count, NULL);
    if (r != VK_SUCCESS && r != VK_INCOMPLETE)
        return r;

    if (!pProperties) {
        *pPropertyCount = count + 1;
        return VK_SUCCESS;
    }

    /* 第二次调用：绝不能让下层写超过应用给的容量 */
    uint32_t avail = *pPropertyCount;
    uint32_t filled = avail;
    VkResult r2 = next(physicalDevice, NULL, &filled, pProperties);
    if (r2 != VK_SUCCESS && r2 != VK_INCOMPLETE)
        return r2;
    if (filled > avail)
        filled = avail;

    int have = 0;
    for (uint32_t i = 0; i < filled; i++)
        if (!strcmp(pProperties[i].extensionName, VK_EXT_ROBUSTNESS_2_EXTENSION_NAME))
            have = 1;
    if (have) {
        *pPropertyCount = filled;
        return VK_SUCCESS;
    }

    if (avail < filled + 1) {
        *pPropertyCount = filled;
        return VK_INCOMPLETE;
    }

    pProperties[filled].specVersion = 1;
    memset(pProperties[filled].extensionName, 0, sizeof(pProperties[filled].extensionName));
    strncpy(pProperties[filled].extensionName, VK_EXT_ROBUSTNESS_2_EXTENSION_NAME,
            sizeof(pProperties[filled].extensionName) - 1);
    *pPropertyCount = filled + 1;
    return VK_SUCCESS;
}

static void patch_features2(VkBaseOutStructure *p)
{
    while (p) {
        if (is_robustness2(p))
            ((VkPhysicalDeviceRobustness2FeaturesEXT *)p)->nullDescriptor = VK_TRUE;
        if (p->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2 ||
            p->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2_KHR) {
            /* 结构体内部还有一条特性链，继续深入 */
            VkBaseOutStructure *inner = p->pNext;
            while (inner) {
                if (is_robustness2(inner))
                    ((VkPhysicalDeviceRobustness2FeaturesEXT *)inner)->nullDescriptor = VK_TRUE;
                inner = inner->pNext;
            }
        }
        p = p->pNext;
    }
}

static VKAPI_ATTR void VKAPI_CALL r2_vkGetPhysicalDeviceFeatures2(
    VkPhysicalDevice physicalDevice, VkPhysicalDeviceFeatures2 *pFeatures)
{
    PFN_vkGetPhysicalDeviceFeatures2 next =
        (PFN_vkGetPhysicalDeviceFeatures2)g_inst.gipa(g_inst.instance,
                                                      "vkGetPhysicalDeviceFeatures2");
    if (next)
        next(physicalDevice, pFeatures);
    patch_features2((VkBaseOutStructure *)pFeatures);
}

static VKAPI_ATTR void VKAPI_CALL r2_vkGetPhysicalDeviceFeatures2KHR(
    VkPhysicalDevice physicalDevice, VkPhysicalDeviceFeatures2 *pFeatures)
{
    r2_vkGetPhysicalDeviceFeatures2(physicalDevice, pFeatures);
}

static VKAPI_ATTR VkResult VKAPI_CALL r2_vkCreateInstance(
    const VkInstanceCreateInfo *pCreateInfo, const VkAllocationCallbacks *pAllocator,
    VkInstance *pInstance)
{
    VkLayerInstanceCreateInfo *link = find_instance_link(pCreateInfo->pNext);
    if (!link)
        return VK_ERROR_INITIALIZATION_FAILED;
    PFN_vkGetInstanceProcAddr next_gipa = link->u.pLayerInfo->pfnNextGetInstanceProcAddr;
    PFN_vkCreateInstance next_create = (PFN_vkCreateInstance)next_gipa(NULL, "vkCreateInstance");
    link->u.pLayerInfo = link->u.pLayerInfo->pNext;
    if (!next_create)
        return VK_ERROR_INITIALIZATION_FAILED;

    VkResult r = next_create(pCreateInfo, pAllocator, pInstance);
    r2_log("CreateInstance -> %d", r);
    if (r == VK_SUCCESS) {
        g_inst.instance = *pInstance;
        g_inst.gipa = next_gipa;
    }
    return r;
}

/* ------------------------------------------------------------------ */
/* 入口点                                                              */
/* ------------------------------------------------------------------ */

EXPORT VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL r2_vkGetDeviceProcAddr(VkDevice, const char *);

EXPORT VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL
r2_vkGetInstanceProcAddr(VkInstance instance, const char *pName)
{
    if (!strcmp(pName, "vkGetInstanceProcAddr"))
        return (PFN_vkVoidFunction)r2_vkGetInstanceProcAddr;
    if (!strcmp(pName, "vkCreateInstance"))
        return (PFN_vkVoidFunction)r2_vkCreateInstance;
    if (!strcmp(pName, "vkCreateDevice"))
        return (PFN_vkVoidFunction)r2_vkCreateDevice;
    if (!strcmp(pName, "vkEnumerateDeviceExtensionProperties"))
        return (PFN_vkVoidFunction)r2_vkEnumerateDeviceExtensionProperties;
    if (!strcmp(pName, "vkGetPhysicalDeviceFeatures2"))
        return (PFN_vkVoidFunction)r2_vkGetPhysicalDeviceFeatures2;
    if (!strcmp(pName, "vkGetPhysicalDeviceFeatures2KHR"))
        return (PFN_vkVoidFunction)r2_vkGetPhysicalDeviceFeatures2KHR;
    if (!strcmp(pName, "vkGetDeviceProcAddr"))
        return (PFN_vkVoidFunction)r2_vkGetDeviceProcAddr;
    if (instance && g_inst.gipa)
        return g_inst.gipa(instance, pName);
    return NULL;
}

EXPORT VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL
r2_vkGetDeviceProcAddr(VkDevice device, const char *pName)
{
    if (!strcmp(pName, "vkUpdateDescriptorSets"))
        return (PFN_vkVoidFunction)r2_vkUpdateDescriptorSets;
    if (!strcmp(pName, "vkDestroyDevice"))
        return (PFN_vkVoidFunction)r2_vkDestroyDevice;
    if (g_dev.gdpa)
        return g_dev.gdpa(device, pName);
    return NULL;
}

EXPORT VKAPI_ATTR VkResult VKAPI_CALL
r2_vkNegotiateLoaderLayerInterfaceVersion(VkNegotiateLayerInterface *pVersionStruct)
{
    if (pVersionStruct->sType != LAYER_NEGOTIATE_INTERFACE_STRUCT)
        return VK_ERROR_INITIALIZATION_FAILED;
    if (pVersionStruct->loaderLayerInterfaceVersion >= 2) {
        pVersionStruct->loaderLayerInterfaceVersion = 2;
        pVersionStruct->pfnGetInstanceProcAddr = r2_vkGetInstanceProcAddr;
        pVersionStruct->pfnGetDeviceProcAddr = r2_vkGetDeviceProcAddr;
        pVersionStruct->pfnGetPhysicalDeviceProcAddr = NULL;
    }
    return VK_SUCCESS;
}
