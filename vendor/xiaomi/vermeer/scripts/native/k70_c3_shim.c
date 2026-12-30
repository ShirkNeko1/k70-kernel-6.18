typedef unsigned long size_t;
typedef unsigned int uint32_t;
typedef unsigned long uint64_t;
typedef unsigned long uintptr_t;
typedef int int32_t;
typedef long int64_t;
typedef unsigned char uint8_t;
typedef unsigned char bool;
typedef int binder_status_t;
typedef int binder_exception_t;

#define true 1
#define false 0
#define NULL ((void *)0)
#define RTLD_NEXT ((void *)-1L)
#define STATUS_OK 0

#define DRM_IOCTL_MODE_ATOMIC            0xc03864bcUL
#define DRM_IOCTL_MODE_ADDFB2            0xc06864b8UL
#define DRM_IOCTL_PRIME_FD_TO_HANDLE     0xc00c642eUL
#define DRM_IOCTL_MODE_OBJ_GETPROPERTIES 0xc02064b9UL
#define DRM_IOCTL_MODE_GETPROPERTY       0xc04064aaUL
#define DRM_IOCTL_MODE_RMFB              0xc00464afUL
#define DRM_MODE_OBJECT_PLANE            0xeeeeeeeeU
#define DRM_FORMAT_NV12                  0x3231564eU
#define DRM_FORMAT_NV21                  0x3132564eU
#define DRM_FORMAT_YUYV                  0x56595559U
#define K70_HANDLE_MAGIC                 0x564d4742U
#define GRALLOC_USAGE_PROTECTED          0x4000U

struct AIBinder;
struct AIBinder_Class;
struct AParcel;
struct AStatus;

typedef void *(*AIBinder_Class_onCreate)(void *args);
typedef void (*AIBinder_Class_onDestroy)(void *userData);
typedef binder_status_t (*AIBinder_Class_onTransact)(
    struct AIBinder *binder, uint32_t code,
    const struct AParcel *in, struct AParcel *out);

extern void *dlsym(void *handle, const char *symbol);
extern int __android_log_print(int prio, const char *tag, const char *fmt, ...);
extern int strcmp(const char *a, const char *b);
extern int *__errno(void);
extern void *memset(void *s, int c, size_t n);
extern void *memcpy(void *dst, const void *src, size_t n);
extern int close(int fd);
extern int dup(int fd);
extern int pthread_mutex_lock(void *m);
extern int pthread_mutex_unlock(void *m);

extern struct AIBinder_Class *AIBinder_Class_define(
    const char *interfaceDescriptor, AIBinder_Class_onCreate onCreate,
    AIBinder_Class_onDestroy onDestroy, AIBinder_Class_onTransact onTransact);
extern struct AParcel *AParcel_create(void);
extern void AParcel_delete(struct AParcel *p);
extern void AParcel_reset(struct AParcel *p);
extern int32_t AParcel_getDataPosition(const struct AParcel *p);
extern int32_t AParcel_getDataSize(const struct AParcel *p);
extern binder_status_t AParcel_setDataPosition(const struct AParcel *p, int32_t pos);
extern binder_status_t AParcel_appendFrom(const struct AParcel *from, struct AParcel *to, int32_t start, int32_t size);
extern binder_status_t AParcel_readInt32(const struct AParcel *p, int32_t *val);
extern binder_status_t AParcel_readInt64(const struct AParcel *p, int64_t *val);
extern binder_status_t AParcel_readFloat(const struct AParcel *p, float *val);
extern binder_status_t AParcel_readBool(const struct AParcel *p, bool *val);
extern binder_status_t AParcel_readParcelFileDescriptor(const struct AParcel *p, int *fd);
extern binder_status_t AParcel_writeInt32(struct AParcel *p, int32_t val);
extern binder_status_t AParcel_writeInt64(struct AParcel *p, int64_t val);
extern binder_status_t AParcel_writeBool(struct AParcel *p, bool val);
extern binder_status_t AParcel_writeParcelFileDescriptor(struct AParcel *p, int fd);

struct drm_mode_obj_get_properties {
    uint64_t props_ptr;
    uint64_t prop_values_ptr;
    uint32_t count_props;
    uint32_t obj_id;
    uint32_t obj_type;
    uint32_t pad;
};
struct drm_mode_get_property {
    uint64_t values_ptr;
    uint64_t enum_blob_ptr;
    uint32_t prop_id;
    uint32_t flags;
    char name[32];
    uint32_t count_values;
    uint32_t count_enum_blobs;
};
struct drm_prime_handle {
    uint32_t handle;
    uint32_t flags;
    int32_t fd;
};
struct drm_mode_fb_cmd2 {
    uint32_t fb_id;
    uint32_t width;
    uint32_t height;
    uint32_t pixel_format;
    uint32_t flags;
    uint32_t handles[4];
    uint32_t pitches[4];
    uint32_t offsets[4];
    uint64_t modifier[4];
};
struct drm_mode_atomic {
    uint32_t flags;
    uint32_t count_objs;
    uint64_t objs_ptr;
    uint64_t count_props_ptr;
    uint64_t props_ptr;
    uint64_t prop_values_ptr;
    uint64_t reserved;
    uint64_t user_data;
};

struct plane_props {
    uint32_t id;
    uint32_t fb_id, crtc_id;
    uint32_t src_x, src_y, src_w, src_h;
    uint32_t crtc_x, crtc_y, crtc_w, crtc_h;
    uint32_t zpos;
};

struct slot_cache {
    int32_t slot;
    int dmabuf_fd;
    uint32_t width, height, pitch0, pitch1, off0, off1, fourcc;
    uint32_t fb_id;
    int fb_failed;
    int used;
};

static struct {
    char pad[64];
} g_lock_buf;
#define LOCK()   pthread_mutex_lock(&g_lock_buf)
#define UNLOCK() pthread_mutex_unlock(&g_lock_buf)

static int (*real_ioctl)(int, unsigned long, void *);
static struct AIBinder_Class *(*real_class_define)(
    const char *, AIBinder_Class_onCreate,
    AIBinder_Class_onDestroy, AIBinder_Class_onTransact);
static AIBinder_Class_onTransact g_orig_client_onTransact;

static int g_drm_fd = -1;
static int g_props_ready = 0;
static uint32_t g_primary_plane = 0;
static uint32_t g_vig0_plane = 53;
static struct plane_props g_prim_p, g_vig_p;
static uint32_t g_active_crtc = 0;
static int g_vig0_enabled = 0;
static int g_err_log_budget = 12;
static int64_t g_last_disp_id = 0;
static int64_t g_last_rewrote_layer = 0;
static int g_val_err_budget = 6;
static int g_scan_log_budget = 12;
static int g_atomic_err_budget = 8;

static int64_t g_sec_layer = 0;
static int g_sec_active = 0;
static int32_t g_sec_slot = -1;
static int32_t g_sec_dx = 0, g_sec_dy = 0, g_sec_dw = 0, g_sec_dh = 0;
static float g_sec_sx = 0, g_sec_sy = 0, g_sec_sw = 0, g_sec_sh = 0;
static struct slot_cache g_slots[16];
static int g_slot_count = 0;

static void clear_slots_locked(void) {
    for (int i = 0; i < g_slot_count; i++) {
        if (g_slots[i].fb_id && g_drm_fd >= 0 && real_ioctl) {
            uint32_t id = g_slots[i].fb_id;
            real_ioctl(g_drm_fd, DRM_IOCTL_MODE_RMFB, &id);
        }
        if (g_slots[i].used && g_slots[i].dmabuf_fd >= 0)
            close(g_slots[i].dmabuf_fd);
        g_slots[i].used = 0;
        g_slots[i].fb_id = 0;
        g_slots[i].fb_failed = 0;
        g_slots[i].dmabuf_fd = -1;
    }
    g_slot_count = 0;
    g_sec_slot = -1;
    g_sec_layer = 0;
    g_sec_active = 0;
}

static uint32_t lookup_prop(int fd, uint32_t plane_id, const char *name) {
    uint32_t props[64];
    uint64_t vals[64];
    memset(props, 0, sizeof(props));
    memset(vals, 0, sizeof(vals));
    struct drm_mode_obj_get_properties gp;
    memset(&gp, 0, sizeof(gp));
    gp.props_ptr = (uintptr_t)props;
    gp.prop_values_ptr = (uintptr_t)vals;
    gp.count_props = 64;
    gp.obj_id = plane_id;
    gp.obj_type = DRM_MODE_OBJECT_PLANE;
    if (real_ioctl(fd, DRM_IOCTL_MODE_OBJ_GETPROPERTIES, &gp) != 0)
        return 0;
    for (uint32_t i = 0; i < gp.count_props && i < 64; i++) {
        struct drm_mode_get_property p;
        memset(&p, 0, sizeof(p));
        p.prop_id = props[i];
        if (real_ioctl(fd, DRM_IOCTL_MODE_GETPROPERTY, &p) == 0 &&
            strcmp(p.name, name) == 0)
            return props[i];
    }
    return 0;
}

static void init_plane_props(int fd, uint32_t id, struct plane_props *pp) {
    pp->id = id;
    pp->fb_id = lookup_prop(fd, id, "FB_ID");
    pp->crtc_id = lookup_prop(fd, id, "CRTC_ID");
    pp->src_x = lookup_prop(fd, id, "SRC_X");
    pp->src_y = lookup_prop(fd, id, "SRC_Y");
    pp->src_w = lookup_prop(fd, id, "SRC_W");
    pp->src_h = lookup_prop(fd, id, "SRC_H");
    pp->crtc_x = lookup_prop(fd, id, "CRTC_X");
    pp->crtc_y = lookup_prop(fd, id, "CRTC_Y");
    pp->crtc_w = lookup_prop(fd, id, "CRTC_W");
    pp->crtc_h = lookup_prop(fd, id, "CRTC_H");
    pp->zpos = lookup_prop(fd, id, "zpos");
}

static int skip_parcelable(const struct AParcel *p) {
    int32_t start = AParcel_getDataPosition(p);
    int32_t total = AParcel_getDataSize(p);
    int32_t sz = 0;
    if (AParcel_readInt32(p, &sz) != STATUS_OK || sz < 4 || sz > total - start)
        return -1;
    return AParcel_setDataPosition(p, start + sz);
}

static int skip_nullable_parcelable(const struct AParcel *p) {
    int32_t nn = 0;
    if (AParcel_readInt32(p, &nn) != STATUS_OK)
        return -1;
    if (!nn)
        return 0;
    return skip_parcelable(p);
}

static int skip_parcelable_array(const struct AParcel *p) {
    int32_t cnt = -1;
    if (AParcel_readInt32(p, &cnt) != STATUS_OK)
        return -1;
    if (cnt < 0 || cnt > 256) return -1;
    for (int32_t i = 0; i < cnt; i++) {
        if (skip_nullable_parcelable(p) != 0)
            return -1;
    }
    return 0;
}

static int skip_float_array(const struct AParcel *p) {
    int32_t cnt = -1;
    if (AParcel_readInt32(p, &cnt) != STATUS_OK)
        return -1;
    if (cnt == -1)
        return 0;
    if (cnt < 0 || cnt > 1024)
        return -1;
    int32_t pos = AParcel_getDataPosition(p);
    return AParcel_setDataPosition(p, pos + cnt * 4);
}

static void parse_buffer(const struct AParcel *p, int64_t layer) {
    int32_t start = AParcel_getDataPosition(p);
    int32_t total = AParcel_getDataSize(p);
    int32_t sz = 0, slot = -1, nn = 0;
    if (AParcel_readInt32(p, &sz) != STATUS_OK || sz < 4 || sz > total - start)
        return;
    if (AParcel_readInt32(p, &slot) != STATUS_OK)
        goto out;
    if (AParcel_readInt32(p, &nn) != STATUS_OK || !nn) {
        /* cached slot reuse */
        LOCK();
        if (layer == g_sec_layer && slot >= 0) {
            g_sec_slot = slot;
            g_sec_active = 1;
        }
        UNLOCK();
        goto out;
    }
    int32_t nh_start = AParcel_getDataPosition(p);
    int32_t nh_sz = 0, nfds = -1, nints = -1;
    int fds[4] = { -1, -1, -1, -1 };
    int32_t ints[40];
    memset(ints, 0, sizeof(ints));
    if (AParcel_readInt32(p, &nh_sz) != STATUS_OK || nh_sz < 4 || nh_sz > total - nh_start)
        goto out;
    if (AParcel_readInt32(p, &nfds) != STATUS_OK || nfds < 0 || nfds > 16)
        goto out;
    for (int32_t i = 0; i < nfds; i++) {
        int fd = -1;
        /* AParcel_readParcelFileDescriptor reads the nullable int32 itself. */
        if (AParcel_readParcelFileDescriptor(p, &fd) != STATUS_OK)
            break;
        if (fd >= 0) {
            if (i < 4) fds[i] = fd;
            else close(fd);
        }
    }
    if (AParcel_readInt32(p, &nints) == STATUS_OK && nints > 0 && nints <= 256) {
        for (int32_t i = 0; i < nints; i++) {
            int32_t v = 0;
            if (AParcel_readInt32(p, &v) != STATUS_OK)
                break;
            if (i < 40) ints[i] = v;
        }
    }
    AParcel_setDataPosition(p, nh_start + nh_sz);

    /* Detect Vermeer allocator protected handle: magic=0x564d4742, ints[23] & 0x4000 */
    bool is_prot = false;
    if (nfds >= 1 && nints >= 25 && (uint32_t)ints[0] == K70_HANDLE_MAGIC) {
        if ((uint32_t)ints[23] & GRALLOC_USAGE_PROTECTED)
            is_prot = true;
    }
    if (is_prot && fds[0] >= 0) {
        /* Vermeer gralloc native_handle_t layout (confirmed live):
         * i0=magic, i2=width, i3=height, i5=hal_fmt, i6=drm_fourcc,
         * i7=num_planes, i8=aligned_w, i9=pitch0, i10=pitch1,
         * i13=off0, i14=off1, i23=usage_lo, i24=usage_hi, i25=alloc_size.
         */
        uint32_t w = (uint32_t)(ints[2] > 0 && ints[2] <= 4096 ? ints[2] : 640);
        uint32_t h = (uint32_t)(ints[3] > 0 && ints[3] <= 4096 ? ints[3] : 480);
        uint32_t pitch0 = (uint32_t)(ints[9] >= (int32_t)w && ints[9] <= 8192 ? ints[9] : w);
        uint32_t pitch1 = (uint32_t)(ints[10] >= (int32_t)w && ints[10] <= 8192 ? ints[10] : pitch0);
        uint32_t off0 = (uint32_t)(ints[13] >= 0 && ints[13] < (16 << 20) ? ints[13] : 0);
        uint32_t off1 = (uint32_t)(ints[14] > 0 && ints[14] < (16 << 20) ? ints[14] : pitch0 * h);
        uint32_t fourcc = (uint32_t)ints[6];
        if (fourcc != DRM_FORMAT_NV12 && fourcc != DRM_FORMAT_NV21)
            fourcc = DRM_FORMAT_NV12;
        LOCK();
        if (g_sec_layer != 0 && g_sec_layer != layer)
            clear_slots_locked();
        g_sec_layer = layer;
        g_sec_slot = slot;
        g_sec_active = 1;
        int idx = -1;
        for (int i = 0; i < g_slot_count; i++) {
            if (g_slots[i].slot == slot) { idx = i; break; }
        }
        if (idx < 0 && g_slot_count < 16)
            idx = g_slot_count++;
        if (idx >= 0) {
            if (g_slots[idx].fb_id && g_drm_fd >= 0 && real_ioctl) {
                uint32_t id = g_slots[idx].fb_id;
                real_ioctl(g_drm_fd, DRM_IOCTL_MODE_RMFB, &id);
                g_slots[idx].fb_id = 0;
            }
            if (g_slots[idx].used && g_slots[idx].dmabuf_fd >= 0)
                close(g_slots[idx].dmabuf_fd);
            g_slots[idx].used = 1;
            g_slots[idx].slot = slot;
            g_slots[idx].dmabuf_fd = dup(fds[0]);
            g_slots[idx].width = w;
            g_slots[idx].height = h;
            g_slots[idx].pitch0 = pitch0;
            g_slots[idx].pitch1 = pitch1;
            g_slots[idx].off0 = off0;
            g_slots[idx].off1 = off1;
            g_slots[idx].fourcc = fourcc;
            g_slots[idx].fb_id = 0;
            g_slots[idx].fb_failed = 0;
        }
        UNLOCK();
    }
    for (int i = 0; i < 4; i++) {
        if (fds[i] >= 0) close(fds[i]);
    }
out:
    AParcel_setDataPosition(p, start + sz);
}

static void parse_layer_command(const struct AParcel *p) {
    int32_t start = AParcel_getDataPosition(p);
    int32_t total = AParcel_getDataSize(p);
    int32_t sz = 0;
    int64_t layer = 0;
    if (AParcel_readInt32(p, &sz) != STATUS_OK || sz < 4 || sz > total - start)
        return;
    if (AParcel_readInt64(p, &layer) != STATUS_OK)
        goto out;
    /* cursorPosition */
    if (skip_nullable_parcelable(p) != 0) goto out;
    /* buffer */
    {
        int32_t nn = 0;
        if (AParcel_readInt32(p, &nn) != STATUS_OK) goto out;
        if (nn) parse_buffer(p, layer);
    }
    /* damage */
    if (skip_parcelable_array(p) != 0) goto out;
    /* blendMode, color, composition, dataspace */
    if (skip_nullable_parcelable(p) != 0) goto out;
    if (skip_nullable_parcelable(p) != 0) goto out;
    if (skip_nullable_parcelable(p) != 0) goto out;
    if (skip_nullable_parcelable(p) != 0) goto out;
    /* displayFrame (Rect: left, top, right, bottom) */
    {
        int32_t nn = 0;
        if (AParcel_readInt32(p, &nn) != STATUS_OK) goto out;
        if (nn) {
            int32_t rs = AParcel_getDataPosition(p), rsz = 0;
            int32_t l = 0, t = 0, r = 0, b = 0;
            if (AParcel_readInt32(p, &rsz) == STATUS_OK && rsz >= 20) {
                AParcel_readInt32(p, &l);
                AParcel_readInt32(p, &t);
                AParcel_readInt32(p, &r);
                AParcel_readInt32(p, &b);
                LOCK();
                if (layer == g_sec_layer) {
                    g_sec_dx = l; g_sec_dy = t;
                    g_sec_dw = r - l; g_sec_dh = b - t;
                    if (g_sec_dw <= 0 || g_sec_dh <= 0)
                        g_sec_active = 0;
                }
                UNLOCK();
            }
            AParcel_setDataPosition(p, rs + rsz);
        }
    }
    /* planeAlpha, sidebandStream */
    if (skip_nullable_parcelable(p) != 0) goto out;
    if (skip_nullable_parcelable(p) != 0) goto out;
    /* sourceCrop (FRect: left, top, right, bottom) */
    {
        int32_t nn = 0;
        if (AParcel_readInt32(p, &nn) != STATUS_OK) goto out;
        if (nn) {
            int32_t rs = AParcel_getDataPosition(p), rsz = 0;
            float l = 0, t = 0, r = 0, b = 0;
            if (AParcel_readInt32(p, &rsz) == STATUS_OK && rsz >= 20) {
                AParcel_readFloat(p, &l);
                AParcel_readFloat(p, &t);
                AParcel_readFloat(p, &r);
                AParcel_readFloat(p, &b);
                LOCK();
                if (layer == g_sec_layer) {
                    g_sec_sx = l; g_sec_sy = t;
                    g_sec_sw = r - l; g_sec_sh = b - t;
                }
                UNLOCK();
            }
            AParcel_setDataPosition(p, rs + rsz);
        }
    }
out:
    AParcel_setDataPosition(p, start + sz);
}

static bool scan_execute_commands(const struct AParcel *in) {
    bool saw_validate = false;
    int32_t orig_pos = AParcel_getDataPosition(in);
    int32_t total = AParcel_getDataSize(in);
    int32_t num_disp = 0;
    int32_t last_nl = -1;
    int32_t fail_step = 0;
    bool saw_val = false, saw_pov = false;
    int64_t last_disp = -1;
    if (orig_pos < 0 || orig_pos >= total)
        goto done;
    if (AParcel_readInt32(in, &num_disp) != STATUS_OK || num_disp <= 0 || num_disp > 8)
        goto done;
    for (int32_t d = 0; d < num_disp; d++) {
        int32_t nn = 0;
        if (AParcel_readInt32(in, &nn) != STATUS_OK) { fail_step = 1; break; }
        if (!nn) continue;
        int32_t start = AParcel_getDataPosition(in);
        int32_t sz = 0;
        int64_t display = 0;
        if (AParcel_readInt32(in, &sz) != STATUS_OK || sz < 4 || sz > total - start) { fail_step = 2; break; }
        if (AParcel_readInt64(in, &display) != STATUS_OK) { fail_step = 3; goto next_d; }
        last_disp = display;
        g_last_disp_id = display;
        int32_t nl = 0;
        if (AParcel_readInt32(in, &nl) != STATUS_OK || nl < 0 || nl > 128) { fail_step = 4; goto next_d; }
        last_nl = nl;
        for (int32_t l = 0; l < nl; l++) {
            int32_t lnn = 0;
            if (AParcel_readInt32(in, &lnn) != STATUS_OK) { fail_step = 5; goto next_d; }
            if (lnn) parse_layer_command(in);
        }
        /* colorTransformMatrix, brightness, clientTarget, virtualDisplayOutputBuffer, expectedPresentTime */
        if (skip_float_array(in) != 0) { fail_step = 6; goto next_d; }
        if (skip_nullable_parcelable(in) != 0) { fail_step = 7; goto next_d; }
        if (skip_nullable_parcelable(in) != 0) { fail_step = 8; goto next_d; }
        if (skip_nullable_parcelable(in) != 0) { fail_step = 9; goto next_d; }
        if (skip_nullable_parcelable(in) != 0) { fail_step = 10; goto next_d; }
        bool val = false, acc = false, pres = false, pov = false;
        AParcel_readBool(in, &val);
        AParcel_readBool(in, &acc);
        AParcel_readBool(in, &pres);
        AParcel_readBool(in, &pov);
        if (val) saw_val = true;
        if (pov) saw_pov = true;
        if (val || pov) saw_validate = true;
    next_d:
        AParcel_setDataPosition(in, start + sz);
    }
done:
    if (g_sec_active && g_scan_log_budget > 0) {
        g_scan_log_budget--;
        __android_log_print(4, "K70SHIM", "SCAN nd=%d disp=%lld nl=%d fail=%d val=%d pov=%d",
            num_disp, (long long)last_disp, last_nl, fail_step, saw_val ? 1 : 0, saw_pov ? 1 : 0);
    }
    AParcel_setDataPosition(in, orig_pos);
    return saw_validate;
}

static void write_changed_comp_payload(struct AParcel *dst, int64_t display, int64_t sec_layer,
                                       int32_t n_in, int64_t *l_ids, int32_t *l_comps) {
    bool found = false;
    for (int32_t i = 0; i < n_in; i++) {
        if (l_ids[i] == sec_layer) {
            found = true;
            break;
        }
    }
    int32_t n_out = n_in + (found ? 0 : 1);
    AParcel_writeInt32(dst, 1); /* CommandResultPayload element non-null */
    AParcel_writeInt32(dst, 1); /* tag: changedCompositionTypes */
    AParcel_writeInt32(dst, 1); /* non-null */
    int32_t start = AParcel_getDataPosition(dst);
    AParcel_writeInt32(dst, 0);
    AParcel_writeInt64(dst, display);
    AParcel_writeInt32(dst, n_out);
    for (int32_t i = 0; i < n_in; i++) {
        int32_t c = (l_ids[i] == sec_layer) ? 2 /* DEVICE */ : l_comps[i];
        AParcel_writeInt32(dst, 1); /* non-null */
        AParcel_writeInt32(dst, 16);
        AParcel_writeInt64(dst, l_ids[i]);
        AParcel_writeInt32(dst, c);
    }
    if (!found) {
        AParcel_writeInt32(dst, 1); /* non-null */
        AParcel_writeInt32(dst, 16);
        AParcel_writeInt64(dst, sec_layer);
        AParcel_writeInt32(dst, 2 /* DEVICE */);
    }
    int32_t end = AParcel_getDataPosition(dst);
    AParcel_setDataPosition(dst, start);
    AParcel_writeInt32(dst, end - start);
    AParcel_setDataPosition(dst, end);
}

static void write_disp_req_payload(struct AParcel *dst, int64_t display, int64_t sec_layer) {
    AParcel_writeInt32(dst, 1); /* CommandResultPayload element non-null */
    AParcel_writeInt32(dst, 2); /* tag: displayRequests */
    AParcel_writeInt32(dst, 1); /* non-null */
    int32_t start = AParcel_getDataPosition(dst);
    AParcel_writeInt32(dst, 0);
    AParcel_writeInt64(dst, display);
    AParcel_writeInt32(dst, 0); /* displayRequestMask */
    AParcel_writeInt32(dst, 1); /* 1 layerRequest */
    AParcel_writeInt32(dst, 1); /* non-null */
    AParcel_writeInt32(dst, 16);
    AParcel_writeInt64(dst, sec_layer);
    AParcel_writeInt32(dst, 2); /* CLEAR_CLIENT_TARGET */
    int32_t end = AParcel_getDataPosition(dst);
    AParcel_setDataPosition(dst, start);
    AParcel_writeInt32(dst, end - start);
    AParcel_setDataPosition(dst, end);
}

static void maybe_rewrite_out(struct AParcel *out, int64_t sec_layer) {
    int32_t exc = -1, cnt = -1;
    int32_t orig_out_pos = AParcel_getDataPosition(out);
    int32_t total = AParcel_getDataSize(out);
    if (total < 8) return;
    AParcel_setDataPosition(out, 0);
    if (AParcel_readInt32(out, &exc) != STATUS_OK || exc != 0) goto end;
    if (AParcel_readInt32(out, &cnt) != STATUS_OK || cnt < 0 || cnt > 16) goto end;

    bool has_changed = false;
    int64_t disp_id = g_last_disp_id;
    int32_t n_layers = 0;
    int64_t l_ids[32];
    int32_t l_comps[32];
    int32_t pov_res = -1;
    int64_t pov_disp = 0;
    bool has_pov = false;
    bool can_rewrite = true;
    int32_t tags[8] = { -1, -1, -1, -1, -1, -1, -1, -1 };

    for (int32_t i = 0; i < cnt; i++) {
        int32_t elem_nn = 0, tag = -1, nn = 0;
        if (AParcel_readInt32(out, &elem_nn) != STATUS_OK) { can_rewrite = false; break; }
        if (!elem_nn) continue;
        if (AParcel_readInt32(out, &tag) != STATUS_OK) { can_rewrite = false; break; }
        if (i < 8) tags[i] = tag;
        if (tag == 1) {
            if (AParcel_readInt32(out, &nn) != STATUS_OK || !nn) { can_rewrite = false; break; }
            int32_t s = AParcel_getDataPosition(out), sz = 0;
            if (AParcel_readInt32(out, &sz) != STATUS_OK || sz < 4 || sz > total - s) { can_rewrite = false; break; }
            AParcel_readInt64(out, &disp_id);
            int32_t nl = 0;
            AParcel_readInt32(out, &nl);
            if (nl < 0 || nl > 32) { can_rewrite = false; break; }
            for (int32_t j = 0; j < nl; j++) {
                int32_t lnn = 0;
                AParcel_readInt32(out, &lnn);
                if (!lnn) continue;
                int32_t es = AParcel_getDataPosition(out), esz = 0;
                if (AParcel_readInt32(out, &esz) != STATUS_OK || esz < 4 || esz > total - es) { can_rewrite = false; break; }
                AParcel_readInt64(out, &l_ids[n_layers]);
                AParcel_readInt32(out, &l_comps[n_layers]);
                n_layers++;
                AParcel_setDataPosition(out, es + esz);
            }
            if (!can_rewrite) break;
            AParcel_setDataPosition(out, s + sz);
            has_changed = true;
        } else if (tag == 2) {
            if (skip_nullable_parcelable(out) != 0) { can_rewrite = false; break; }
        } else if (tag == 5 /* presentOrValidateResult */) {
            int32_t pnn = 0;
            if (AParcel_readInt32(out, &pnn) != STATUS_OK || !pnn) { can_rewrite = false; break; }
            int32_t ps = AParcel_getDataPosition(out), psz = 0;
            if (AParcel_readInt32(out, &psz) != STATUS_OK || psz < 13 || psz > total - ps) { can_rewrite = false; break; }
            int64_t pdisp = 0;
            int32_t pb = 0;
            AParcel_readInt64(out, &pdisp);
            AParcel_readInt32(out, &pb);
            pov_res = pb & 0xff;
            pov_disp = pdisp;
            has_pov = true;
            if (!has_changed && disp_id == 0)
                disp_id = pdisp;
            AParcel_setDataPosition(out, ps + psz);
        } else {
            /* Keep it safe: if fences/presented appear in same call, don't rewrite */
            can_rewrite = false;
            break;
        }
    }
    if (!can_rewrite) {
        if (g_val_err_budget > 0) {
            g_val_err_budget--;
            __android_log_print(5, "K70SHIM", "VAL_SKIP cnt=%d nl=%d t0=%d t1=%d t2=%d pov=%d disp=%lld",
                cnt, n_layers, tags[0], tags[1], tags[2], pov_res, (long long)disp_id);
        }
        goto end;
    }
    if (!has_changed && disp_id == 0 && !has_pov) goto end;

    struct AParcel *tmp = AParcel_create();
    if (!tmp) goto end;
    AParcel_writeInt32(tmp, 0); /* STATUS_OK */
    AParcel_writeInt32(tmp, (has_pov ? 1 : 0) + 2);
    if (has_pov) {
        /* Force Result::Validated (0) so SF applies DEVICE + CLEAR_CLIENT_TARGET */
        AParcel_writeInt32(tmp, 1); /* elem non-null */
        AParcel_writeInt32(tmp, 5); /* tag: presentOrValidateResult */
        AParcel_writeInt32(tmp, 1); /* non-null */
        AParcel_writeInt32(tmp, 16);
        AParcel_writeInt64(tmp, pov_disp);
        AParcel_writeInt32(tmp, 0); /* Validated */
    }
    write_changed_comp_payload(tmp, disp_id, sec_layer, n_layers, l_ids, l_comps);
    write_disp_req_payload(tmp, disp_id, sec_layer);
    AParcel_reset(out);
    AParcel_appendFrom(tmp, out, 0, AParcel_getDataSize(tmp));
    AParcel_delete(tmp);
    if (g_last_rewrote_layer != sec_layer) {
        g_last_rewrote_layer = sec_layer;
        __android_log_print(4, "K70SHIM", "rewrote validate out: sec_layer=%lld -> DEVICE + CLEAR_CLIENT_TARGET (n=%d pov=%d disp=%lld last_disp=%lld)",
            (long long)sec_layer, n_layers, pov_res, (long long)disp_id, (long long)g_last_disp_id);
    }
    AParcel_setDataPosition(out, 0);
    return;
end:
    AParcel_setDataPosition(out, orig_out_pos);
}

static binder_status_t shim_client_onTransact(
    struct AIBinder *binder, uint32_t code,
    const struct AParcel *in, struct AParcel *out) {
    if (code == 3 /* destroyLayer */) {
        int32_t pos = AParcel_getDataPosition(in);
        int64_t d = 0, l = 0;
        if (AParcel_readInt64(in, &d) == STATUS_OK &&
            AParcel_readInt64(in, &l) == STATUS_OK) {
            LOCK();
            if (l == g_sec_layer) {
                g_last_rewrote_layer = 0;
                __android_log_print(4, "K70SHIM", "destroyLayer sec_layer=%lld", (long long)l);
                clear_slots_locked();
            }
            UNLOCK();
        }
        AParcel_setDataPosition(in, pos);
        return g_orig_client_onTransact(binder, code, in, out);
    }
    if (code == 5 /* executeCommands */) {
        bool saw_validate = scan_execute_commands(in);
        binder_status_t st = g_orig_client_onTransact(binder, code, in, out);
        if (st == STATUS_OK && saw_validate) {
            LOCK();
            int64_t sl = g_sec_active ? g_sec_layer : 0;
            UNLOCK();
            if (sl)
                maybe_rewrite_out(out, sl);
        }
        return st;
    }
    return g_orig_client_onTransact(binder, code, in, out);
}

struct AIBinder_Class *AIBinder_Class_define(
    const char *desc, AIBinder_Class_onCreate onCreate,
    AIBinder_Class_onDestroy onDestroy, AIBinder_Class_onTransact onTransact) {
    if (!real_class_define)
        real_class_define = dlsym(RTLD_NEXT, "AIBinder_Class_define");
    if (desc && strcmp(desc, "android.hardware.graphics.composer3.IComposerClient") == 0) {
        g_orig_client_onTransact = onTransact;
        __android_log_print(4, "K70SHIM", "wrapped IComposerClient onTransact=%p", onTransact);
        return real_class_define(desc, onCreate, onDestroy, shim_client_onTransact);
    }
    return real_class_define(desc, onCreate, onDestroy, onTransact);
}

static uint32_t get_or_import_fb_locked(int fd) {
    int idx = -1;
    for (int i = 0; i < g_slot_count; i++) {
        if (g_slots[i].slot == g_sec_slot) { idx = i; break; }
    }
    if (idx < 0 || g_slots[idx].dmabuf_fd < 0)
        return 0;
    if (g_slots[idx].fb_id)
        return g_slots[idx].fb_id;
    if (g_slots[idx].fb_failed)
        return 0;
    struct drm_prime_handle ph;
    memset(&ph, 0, sizeof(ph));
    ph.fd = g_slots[idx].dmabuf_fd;
    if (real_ioctl(fd, DRM_IOCTL_PRIME_FD_TO_HANDLE, &ph) != 0) {
        g_slots[idx].fb_failed = 1;
        if (g_err_log_budget > 0) {
            g_err_log_budget--;
            __android_log_print(6, "K70SHIM", "PRIME_FD_TO_HANDLE failed slot=%d fd=%d",
                g_slots[idx].slot, g_slots[idx].dmabuf_fd);
        }
        return 0;
    }
    struct drm_mode_fb_cmd2 fb;
    memset(&fb, 0, sizeof(fb));
    fb.width = g_slots[idx].width;
    fb.height = g_slots[idx].height;
    fb.pixel_format = g_slots[idx].fourcc;
    fb.handles[0] = ph.handle;
    fb.handles[1] = ph.handle;
    fb.pitches[0] = g_slots[idx].pitch0;
    fb.pitches[1] = g_slots[idx].pitch1;
    fb.offsets[0] = g_slots[idx].off0;
    fb.offsets[1] = g_slots[idx].off1;
    if (real_ioctl(fd, DRM_IOCTL_MODE_ADDFB2, &fb) != 0) {
        g_slots[idx].fb_failed = 1;
        if (g_err_log_budget > 0) {
            g_err_log_budget--;
            __android_log_print(6, "K70SHIM", "ADDFB2 failed %ux%u p=%u/%u off=%u/%u fmt=0x%x",
                fb.width, fb.height, fb.pitches[0], fb.pitches[1],
                fb.offsets[0], fb.offsets[1], fb.pixel_format);
        }
        return 0;
    }
    g_slots[idx].fb_id = fb.fb_id;
    __android_log_print(4, "K70SHIM", "imported sec fb_id=%u %ux%u p=%u/%u off=%u/%u fmt=0x%x dst=%d,%d %dx%d src=%d,%d %dx%d",
        fb.fb_id, fb.width, fb.height, fb.pitches[0], fb.pitches[1],
        fb.offsets[0], fb.offsets[1], fb.pixel_format,
        g_sec_dx, g_sec_dy, g_sec_dw, g_sec_dh,
        (int)g_sec_sx, (int)g_sec_sy, (int)g_sec_sw, (int)g_sec_sh);
    return fb.fb_id;
}

int ioctl(int fd, unsigned long req, void *arg) {
    if (!real_ioctl)
        real_ioctl = dlsym(RTLD_NEXT, "ioctl");
    if (req == DRM_IOCTL_MODE_ATOMIC && arg) {
        struct drm_mode_atomic *a = (struct drm_mode_atomic *)arg;
        LOCK();
        g_drm_fd = fd;
        if (!g_props_ready && a->count_objs > 0) {
            uint32_t *objs = (uint32_t *)(uintptr_t)a->objs_ptr;
            uint32_t *cnts = (uint32_t *)(uintptr_t)a->count_props_ptr;
            uint32_t *pr = (uint32_t *)(uintptr_t)a->props_ptr;
            uint64_t *pv = (uint64_t *)(uintptr_t)a->prop_values_ptr;
            uint32_t off = 0;
            for (uint32_t i = 0; i < a->count_objs; i++) {
                if (!g_primary_plane && (objs[i] == 41 || objs[i] == 47)) {
                    g_primary_plane = objs[i];
                    init_plane_props(fd, g_primary_plane, &g_prim_p);
                }
                if (objs[i] == g_primary_plane && !g_active_crtc && g_prim_p.crtc_id) {
                    uint32_t ps[64]; uint64_t vs[64];
                    memset(ps, 0, sizeof(ps)); memset(vs, 0, sizeof(vs));
                    struct drm_mode_obj_get_properties gp; memset(&gp, 0, sizeof(gp));
                    gp.props_ptr = (uintptr_t)ps; gp.prop_values_ptr = (uintptr_t)vs;
                    gp.count_props = 64; gp.obj_id = g_primary_plane; gp.obj_type = DRM_MODE_OBJECT_PLANE;
                    if (real_ioctl(fd, DRM_IOCTL_MODE_OBJ_GETPROPERTIES, &gp) == 0) {
                        for (uint32_t k = 0; k < gp.count_props && k < 64; k++)
                            if (ps[k] == g_prim_p.crtc_id && vs[k]) g_active_crtc = (uint32_t)vs[k];
                    }
                }
                for (uint32_t j = 0; j < cnts[i]; j++) {
                    if (objs[i] == g_primary_plane && pr[off + j] == g_prim_p.crtc_id && pv[off + j])
                        g_active_crtc = (uint32_t)pv[off + j];
                }
                off += cnts[i];
            }
            if (g_primary_plane) {
                init_plane_props(fd, g_vig0_plane, &g_vig_p);
                if (!g_active_crtc) g_active_crtc = 101;
                g_props_ready = 1;
                __android_log_print(4, "K70SHIM", "props ready prim=%u(z=%u) vig0=%u(fb=%u,crtc=%u,z=%u) crtc=%u",
                    g_primary_plane, g_prim_p.zpos, g_vig0_plane,
                    g_vig_p.fb_id, g_vig_p.crtc_id, g_vig_p.zpos, g_active_crtc);
            }
        }
        bool need_sec = (g_props_ready && g_sec_active && g_active_crtc && g_sec_dw > 0 && g_sec_dh > 0);
        bool need_dis = (!need_sec && g_props_ready && g_vig0_enabled);
        if (need_sec || need_dis) {
            uint32_t fb_id = need_sec ? get_or_import_fb_locked(fd) : 0;
            if (need_sec && !fb_id) {
                UNLOCK();
                return real_ioctl(fd, req, arg);
            }
            uint32_t objs[16], cnts[16], props[128];
            uint64_t vals[128];
            uint32_t no = a->count_objs, np = 0;
            uint32_t *in_o = (uint32_t *)(uintptr_t)a->objs_ptr;
            uint32_t *in_c = (uint32_t *)(uintptr_t)a->count_props_ptr;
            uint32_t *in_p = (uint32_t *)(uintptr_t)a->props_ptr;
            uint64_t *in_v = (uint64_t *)(uintptr_t)a->prop_values_ptr;
            if (no + 1 < 16) {
                uint32_t ioff = 0;
                for (uint32_t i = 0; i < no && np + 16 < 128; i++) {
                    objs[i] = in_o[i];
                    uint32_t nc = 0;
                    for (uint32_t j = 0; j < in_c[i]; j++) {
                        props[np] = in_p[ioff + j];
                        vals[np] = in_v[ioff + j];
                        np++; nc++;
                    }
                    ioff += in_c[i];
                    if (objs[i] == g_primary_plane && g_prim_p.zpos) {
                        props[np] = g_prim_p.zpos;
                        vals[np] = need_sec ? 1 : 0;
                        np++; nc++;
                    }
                    cnts[i] = nc;
                }
                objs[no] = g_vig0_plane;
                uint32_t vc = 0;
                props[np] = g_vig_p.fb_id; vals[np] = fb_id; np++; vc++;
                props[np] = g_vig_p.crtc_id; vals[np] = fb_id ? g_active_crtc : 0; np++; vc++;
                if (fb_id) {
                    int32_t sw = (int32_t)(g_sec_sw > 0 ? g_sec_sw : 640);
                    int32_t sh = (int32_t)(g_sec_sh > 0 ? g_sec_sh : 480);
                    props[np] = g_vig_p.src_x; vals[np] = ((uint64_t)(uint32_t)(int32_t)g_sec_sx) << 16; np++; vc++;
                    props[np] = g_vig_p.src_y; vals[np] = ((uint64_t)(uint32_t)(int32_t)g_sec_sy) << 16; np++; vc++;
                    props[np] = g_vig_p.src_w; vals[np] = ((uint64_t)(uint32_t)sw) << 16; np++; vc++;
                    props[np] = g_vig_p.src_h; vals[np] = ((uint64_t)(uint32_t)sh) << 16; np++; vc++;
                    props[np] = g_vig_p.crtc_x; vals[np] = (uint64_t)(uint32_t)g_sec_dx; np++; vc++;
                    props[np] = g_vig_p.crtc_y; vals[np] = (uint64_t)(uint32_t)g_sec_dy; np++; vc++;
                    props[np] = g_vig_p.crtc_w; vals[np] = (uint64_t)(uint32_t)g_sec_dw; np++; vc++;
                    props[np] = g_vig_p.crtc_h; vals[np] = (uint64_t)(uint32_t)g_sec_dh; np++; vc++;
                    if (g_vig_p.zpos) { props[np] = g_vig_p.zpos; vals[np] = 0; np++; vc++; }
                }
                cnts[no] = vc;
                no++;
                struct drm_mode_atomic ma = *a;
                ma.count_objs = no;
                ma.objs_ptr = (uintptr_t)objs;
                ma.count_props_ptr = (uintptr_t)cnts;
                ma.props_ptr = (uintptr_t)props;
                ma.prop_values_ptr = (uintptr_t)vals;
                int rc = real_ioctl(fd, req, &ma);
                if (rc == 0) {
                    if (g_vig0_enabled != (fb_id ? 1 : 0))
                        __android_log_print(4, "K70SHIM", "ATOMIC VIG0 ok fb=%u dst=%d,%d %dx%d", fb_id, g_sec_dx, g_sec_dy, g_sec_dw, g_sec_dh);
                    g_vig0_enabled = fb_id ? 1 : 0;
                    g_atomic_err_budget = 8;
                } else if (g_atomic_err_budget > 0) {
                    int err = *__errno();
                    if (err != 16) {
                        g_atomic_err_budget--;
                        __android_log_print(6, "K70SHIM", "ATOMIC VIG0 failed rc=%d errno=%d flags=0x%x fb=%u dst=%d,%d %dx%d",
                            rc, err, a->flags, fb_id, g_sec_dx, g_sec_dy, g_sec_dw, g_sec_dh);
                    }
                }
                UNLOCK();
                return rc;
            }
        }
        UNLOCK();
    }
    return real_ioctl(fd, req, arg);
}

__attribute__((constructor)) static void init_c3_shim(void) {
    real_ioctl = dlsym(RTLD_NEXT, "ioctl");
    real_class_define = dlsym(RTLD_NEXT, "AIBinder_Class_define");
    __android_log_print(4, "K70SHIM", "loaded ioctl=%p cls=%p", real_ioctl, real_class_define);
}
