/*
 * Android 11 libion.so -> Linux 6.1 DMA-BUF Heap compatibility shim
 * Target: OPPO Watch X2 (OWW251, Android 11) on Samsung Galaxy Watch Ultra (SM-L705F, Linux 6.1 GKI).
 *
 * OWW251's Android 11 libcodec2_vndk.so only ships C2AllocatorIon (C2DmaBufAllocator was added
 * in Android 12) and calls libion.so (ion_open -> ion_is_legacy -> ion_alloc_fd -> mmap).
 * SM-L705F runs Linux 6.1 GKI where /dev/ion has been removed in favor of /dev/dma_heap/system
 * (0444 system:system). When /dev/ion returns ENOENT, this drop-in libion.so transparently opens
 * /dev/dma_heap/system (O_RDONLY | O_CLOEXEC), reports modern ION (ion_is_legacy == 0 so
 * C2AllocationIon::ImplV2 uses direct mmap on the returned dma-buf fd), and fulfills
 * ion_alloc_fd() via DMA_HEAP_IOCTL_ALLOC (O_RDWR | O_CLOEXEC).
 */

#define LOG_TAG "ion"

#include <errno.h>
#include <fcntl.h>
#include <linux/dma-heap.h>
#include <linux/ioctl.h>
#include <linux/types.h>
#include <stdatomic.h>
#include <stdint.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/types.h>
#include <unistd.h>

#include <log/log.h>

typedef int ion_user_handle_t;

/* Legacy & 4.12+ ION UAPI structs/ioctls preserved for real /dev/ion fallback. */
struct ion_allocation_data_legacy {
    size_t len;
    size_t align;
    unsigned int heap_id_mask;
    unsigned int flags;
    ion_user_handle_t handle;
};

struct ion_fd_data_legacy {
    ion_user_handle_t handle;
    int fd;
};

struct ion_handle_data_legacy {
    ion_user_handle_t handle;
};

struct ion_new_allocation_data_uapi {
    __u64 len;
    __u32 heap_id_mask;
    __u32 flags;
    __u32 fd;
    __u32 unused;
};

struct ion_heap_data_uapi {
    char name[32];
    __u32 type;
    __u32 heap_id;
    __u32 reserved0;
    __u32 reserved1;
    __u32 reserved2;
};

struct ion_heap_query_uapi {
    __u32 cnt;
    __u32 reserved0;
    __u64 heaps;
    __u32 reserved1;
    __u32 reserved2;
};

#define ION_IOC_MAGIC 'I'
#define ION_IOC_ALLOC_LEGACY  _IOWR(ION_IOC_MAGIC, 0, struct ion_allocation_data_legacy)
#define ION_IOC_FREE_LEGACY   _IOWR(ION_IOC_MAGIC, 1, struct ion_handle_data_legacy)
#define ION_IOC_MAP_LEGACY    _IOWR(ION_IOC_MAGIC, 2, struct ion_fd_data_legacy)
#define ION_IOC_SHARE_LEGACY  _IOWR(ION_IOC_MAGIC, 4, struct ion_fd_data_legacy)
#define ION_IOC_IMPORT_LEGACY _IOWR(ION_IOC_MAGIC, 5, struct ion_fd_data_legacy)
#define ION_IOC_SYNC_LEGACY   _IOWR(ION_IOC_MAGIC, 7, struct ion_fd_data_legacy)
#define ION_IOC_NEW_ALLOC     _IOWR(ION_IOC_MAGIC, 0, struct ion_new_allocation_data_uapi)
#define ION_IOC_HEAP_QUERY    _IOWR(ION_IOC_MAGIC, 8, struct ion_heap_query_uapi)
#define ION_IOC_ABI_VERSION   _IOR(ION_IOC_MAGIC, 9, __u32)

#define ION_ABI_VERSION_MODULAR_HEAPS 2
#define ION_HEAP_TYPE_SYSTEM_ID 0

_Static_assert(sizeof(struct dma_heap_allocation_data) == 24,
               "dma_heap_allocation_data must be 24 bytes for ARM32/ARM64 compat ioctl");

enum ion_version {
    ION_VERSION_UNKNOWN = 0,
    ION_VERSION_MODERN = 1,
    ION_VERSION_LEGACY = 2,
};

static atomic_int g_ion_version = ATOMIC_VAR_INIT(ION_VERSION_UNKNOWN);
static atomic_int g_dmabuf_mode = ATOMIC_VAR_INIT(0);
static atomic_int g_logged_dmabuf = ATOMIC_VAR_INIT(0);

static int ion_ioctl_raw(int fd, unsigned long req, void* arg) {
    int ret;
    do {
        ret = ioctl(fd, req, arg);
    } while (ret < 0 && errno == EINTR);
    if (ret < 0) {
        int err = errno;
        ALOGE("ioctl %lx failed with code %d: %s", req, ret, strerror(err));
        return -err;
    }
    return ret;
}

__attribute__((visibility("default")))
int ion_open(void) {
    int fd = open("/dev/ion", O_RDONLY | O_CLOEXEC);
    if (fd >= 0) {
        return fd;
    }
    int ion_err = errno;
    if (ion_err == ENOENT) {
        fd = open("/dev/dma_heap/system", O_RDONLY | O_CLOEXEC);
        if (fd >= 0) {
            atomic_store_explicit(&g_dmabuf_mode, 1, memory_order_release);
            atomic_store_explicit(&g_ion_version, ION_VERSION_MODERN, memory_order_release);
            if (!atomic_exchange(&g_logged_dmabuf, 1)) {
                ALOGI("ion_open: /dev/ion absent (Linux 6.1 GKI), bridged to /dev/dma_heap/system");
            }
            return fd;
        }
        ALOGE("open /dev/dma_heap/system failed: %s", strerror(errno));
        return fd;
    }
    ALOGE("open /dev/ion failed: %s", strerror(ion_err));
    errno = ion_err;
    return fd;
}

__attribute__((visibility("default")))
int ion_close(int fd) {
    int ret = close(fd);
    if (ret < 0) return -errno;
    return ret;
}

__attribute__((visibility("default")))
int ion_free(int fd, ion_user_handle_t handle) {
    if (atomic_load_explicit(&g_dmabuf_mode, memory_order_acquire)) {
        return -ENOTTY;
    }
    struct ion_handle_data_legacy data = {
        .handle = handle,
    };
    return ion_ioctl_raw(fd, ION_IOC_FREE_LEGACY, &data);
}

__attribute__((visibility("default")))
int ion_is_legacy(int fd) {
    if (atomic_load_explicit(&g_dmabuf_mode, memory_order_acquire)) {
        return 0;
    }
    int version = atomic_load_explicit(&g_ion_version, memory_order_acquire);
    if (version == ION_VERSION_UNKNOWN) {
        int err = ion_free(fd, (ion_user_handle_t)0);
        version = (err == -ENOTTY) ? ION_VERSION_MODERN : ION_VERSION_LEGACY;
        atomic_store_explicit(&g_ion_version, version, memory_order_release);
    }
    return version == ION_VERSION_LEGACY;
}

__attribute__((visibility("default")))
int ion_is_using_modular_heaps(int fd) {
    if (atomic_load_explicit(&g_dmabuf_mode, memory_order_acquire)) {
        return 0;
    }
    __u32 ion_abi_version = 0;
    int ret = ion_ioctl_raw(fd, ION_IOC_ABI_VERSION, &ion_abi_version);
    return (ret == 0 && ion_abi_version >= ION_ABI_VERSION_MODULAR_HEAPS);
}

__attribute__((visibility("default")))
int ion_alloc(int fd, size_t len, size_t align, unsigned int heap_mask, unsigned int flags,
              ion_user_handle_t* handle) {
    if ((handle == NULL) || (!ion_is_legacy(fd))) return -EINVAL;

    struct ion_allocation_data_legacy data = {
        .len = len,
        .align = align,
        .heap_id_mask = heap_mask,
        .flags = flags,
        .handle = 0,
    };

    int ret = ion_ioctl_raw(fd, ION_IOC_ALLOC_LEGACY, &data);
    if (ret < 0) return ret;

    *handle = data.handle;
    return ret;
}

__attribute__((visibility("default")))
int ion_map(int fd, ion_user_handle_t handle, size_t length, int prot, int flags, off_t offset,
            unsigned char** ptr, int* map_fd) {
    if (!ion_is_legacy(fd)) return -EINVAL;
    if (map_fd == NULL || ptr == NULL) return -EINVAL;

    struct ion_fd_data_legacy data = {
        .handle = handle,
        .fd = -1,
    };
    int ret = ion_ioctl_raw(fd, ION_IOC_MAP_LEGACY, &data);
    if (ret < 0) return ret;
    if (data.fd < 0) {
        ALOGE("map ioctl returned negative fd");
        return -EINVAL;
    }
    unsigned char* tmp_ptr = mmap(NULL, length, prot, flags, data.fd, offset);
    if (tmp_ptr == MAP_FAILED) {
        int err = errno;
        ALOGE("mmap failed: %s", strerror(err));
        return -err;
    }
    *map_fd = data.fd;
    *ptr = tmp_ptr;
    return ret;
}

__attribute__((visibility("default")))
int ion_share(int fd, ion_user_handle_t handle, int* share_fd) {
    if (!ion_is_legacy(fd)) return -EINVAL;
    if (share_fd == NULL) return -EINVAL;

    struct ion_fd_data_legacy data = {
        .handle = handle,
        .fd = -1,
    };
    int ret = ion_ioctl_raw(fd, ION_IOC_SHARE_LEGACY, &data);
    if (ret < 0) return ret;
    if (data.fd < 0) {
        ALOGE("share ioctl returned negative fd");
        return -EINVAL;
    }
    *share_fd = data.fd;
    return ret;
}

__attribute__((visibility("default")))
int ion_alloc_fd(int fd, size_t len, size_t align, unsigned int heap_mask, unsigned int flags,
                 int* handle_fd) {
    if (!handle_fd) return -EINVAL;

    if (atomic_load_explicit(&g_dmabuf_mode, memory_order_acquire)) {
        if (len == 0) return -EINVAL;
        size_t alloc_len = len;
        if (align > 1 && (align & (align - 1)) == 0) {
            if (alloc_len > SIZE_MAX - (align - 1)) return -ENOMEM;
            alloc_len = (alloc_len + (align - 1)) & ~(align - 1);
        }
        struct dma_heap_allocation_data heap_data;
        memset(&heap_data, 0, sizeof(heap_data));
        heap_data.len = (__u64)alloc_len;
        heap_data.fd_flags = O_RDWR | O_CLOEXEC;
        heap_data.heap_flags = 0;

        int ret;
        do {
            ret = ioctl(fd, DMA_HEAP_IOCTL_ALLOC, &heap_data);
        } while (ret < 0 && errno == EINTR);
        if (ret < 0) {
            int err = errno;
            ALOGE("DMA_HEAP_IOCTL_ALLOC(fd=%d, len=%zu) failed: %s",
                  fd, alloc_len, strerror(err));
            return -err;
        }
        *handle_fd = (int)heap_data.fd;
        return 0;
    }

    int ret;
    if (!ion_is_legacy(fd)) {
        struct ion_new_allocation_data_uapi data = {
            .len = (__u64)len,
            .heap_id_mask = heap_mask,
            .flags = flags,
            .fd = 0,
            .unused = 0,
        };
        ret = ion_ioctl_raw(fd, ION_IOC_NEW_ALLOC, &data);
        if (ret < 0) return ret;
        *handle_fd = (int)data.fd;
    } else {
        ion_user_handle_t handle = 0;
        ret = ion_alloc(fd, len, align, heap_mask, flags, &handle);
        if (ret < 0) return ret;
        ret = ion_share(fd, handle, handle_fd);
        ion_free(fd, handle);
    }
    return ret;
}

__attribute__((visibility("default")))
int ion_import(int fd, int share_fd, ion_user_handle_t* handle) {
    if (!ion_is_legacy(fd)) return -EINVAL;
    if (handle == NULL) return -EINVAL;

    struct ion_fd_data_legacy data = {
        .handle = 0,
        .fd = share_fd,
    };
    int ret = ion_ioctl_raw(fd, ION_IOC_IMPORT_LEGACY, &data);
    if (ret < 0) return ret;
    *handle = data.handle;
    return ret;
}

__attribute__((visibility("default")))
int ion_sync_fd(int fd, int handle_fd) {
    if (!ion_is_legacy(fd)) return -EINVAL;
    struct ion_fd_data_legacy data = {
        .handle = 0,
        .fd = handle_fd,
    };
    return ion_ioctl_raw(fd, ION_IOC_SYNC_LEGACY, &data);
}

__attribute__((visibility("default")))
int ion_query_heap_cnt(int fd, int* cnt) {
    if (!cnt) return -EINVAL;
    if (atomic_load_explicit(&g_dmabuf_mode, memory_order_acquire)) {
        *cnt = 1;
        return 0;
    }
    struct ion_heap_query_uapi query;
    memset(&query, 0, sizeof(query));
    int ret = ion_ioctl_raw(fd, ION_IOC_HEAP_QUERY, &query);
    if (ret < 0) return ret;
    *cnt = (int)query.cnt;
    return ret;
}

__attribute__((visibility("default")))
int ion_query_get_heaps(int fd, int cnt, void* buffers) {
    if (atomic_load_explicit(&g_dmabuf_mode, memory_order_acquire)) {
        if (cnt <= 0 || buffers == NULL) return -EINVAL;
        struct ion_heap_data_uapi* heaps = (struct ion_heap_data_uapi*)buffers;
        memset(heaps, 0, sizeof(*heaps));
        strncpy(heaps[0].name, "ion_system_heap", sizeof(heaps[0].name) - 1);
        heaps[0].type = ION_HEAP_TYPE_SYSTEM_ID;
        heaps[0].heap_id = 0;
        return 0;
    }
    struct ion_heap_query_uapi query;
    memset(&query, 0, sizeof(query));
    query.cnt = (__u32)cnt;
    query.heaps = (__u64)(uintptr_t)buffers;
    return ion_ioctl_raw(fd, ION_IOC_HEAP_QUERY, &query);
}
