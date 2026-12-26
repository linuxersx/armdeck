#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include <sys/mman.h>
#include <sys/ioctl.h>
#include <drm/drm.h>
#include <drm/drm_mode.h>
#include <drm/drm_fourcc.h>

int main(int argc, char **argv)
{
	const char *dev = argc > 1 ? argv[1] : "/dev/dri/card1";
	setvbuf(stdout, NULL, _IONBF, 0);
	int fd = open(dev, O_RDWR);
	if (fd < 0) { perror("open"); return 1; }

	struct drm_mode_card_res res = {0};
	if (ioctl(fd, DRM_IOCTL_MODE_GETRESOURCES, &res)) { perror("getres"); return 1; }
	uint32_t *cids = calloc(res.count_connectors ? res.count_connectors : 1, sizeof(*cids));
	uint32_t *crtcs = calloc(res.count_crtcs ? res.count_crtcs : 1, sizeof(*crtcs));
	uint32_t *fbs = calloc(res.count_fbs ? res.count_fbs : 1, sizeof(*fbs));
	uint32_t *encs = calloc(res.count_encoders ? res.count_encoders : 1, sizeof(*encs));
	res.connector_id_ptr = (uintptr_t)cids;
	res.crtc_id_ptr = (uintptr_t)crtcs;
	/* 内核会为每个 count>0 的类别 copy_to_user，指针必须全部有效 */
	res.fb_id_ptr = (uintptr_t)fbs;
	res.encoder_id_ptr = (uintptr_t)encs;
	if (ioctl(fd, DRM_IOCTL_MODE_GETRESOURCES, &res)) { perror("getres2"); return 1; }
	printf("conns=%u crtcs=%u\n", res.count_connectors, res.count_crtcs);

	int done = 0;
	for (uint32_t i = 0; i < res.count_connectors && !done; i++) {
		struct drm_mode_get_connector c = { .connector_id = cids[i] };
		ioctl(fd, DRM_IOCTL_MODE_GETCONNECTOR, &c);
		uint32_t *mids = calloc(c.count_modes ? c.count_modes : 1, sizeof(*mids));
		uint32_t *pids = calloc(c.count_props ? c.count_props : 1, sizeof(*pids));
		uint64_t *pvals = calloc(c.count_props ? c.count_props : 1, sizeof(*pvals));
		uint32_t *eids = calloc(c.count_encoders ? c.count_encoders : 1, sizeof(*eids));
		c.modes_ptr = (uintptr_t)mids;
		c.props_ptr = (uintptr_t)pids;
		c.prop_values_ptr = (uintptr_t)pvals;
		c.encoders_ptr = (uintptr_t)eids;
		if (ioctl(fd, DRM_IOCTL_MODE_GETCONNECTOR, &c)) { perror("getconn"); continue; }
		printf("conn %u: modes=%u enc=%u conn=%d\n", c.connector_id, c.count_modes, c.encoder_id, c.connection);
		if (!c.count_modes) continue;

		struct drm_mode_modeinfo *mm = calloc(c.count_modes, sizeof(*mm));
		c.modes_ptr = (uintptr_t)mm;
		if (ioctl(fd, DRM_IOCTL_MODE_GETCONNECTOR, &c)) { perror("getconn2"); continue; }
		for (uint32_t j = 0; j < c.count_modes; j++)
			printf("  mode %u: %ux%u@%u clock=%u\n", j, mm[j].hdisplay, mm[j].vdisplay, mm[j].vrefresh, mm[j].clock);

		uint32_t crtc_id = 0;
		if (c.encoder_id) {
			struct drm_mode_get_encoder e = { .encoder_id = c.encoder_id };
			if (!ioctl(fd, DRM_IOCTL_MODE_GETENCODER, &e)) crtc_id = e.crtc_id;
		}
		if (!crtc_id && res.count_crtcs) crtc_id = crtcs[0];

		struct drm_mode_create_dumb cd = { .width = mm[0].hdisplay, .height = mm[0].vdisplay, .bpp = 32 };
		if (ioctl(fd, DRM_IOCTL_MODE_CREATE_DUMB, &cd)) { perror("createdumb"); continue; }
		printf("dumb handle=%u pitch=%u size=%llu\n", cd.handle, cd.pitch, (unsigned long long)cd.size);
		struct drm_mode_map_dumb md = { .handle = cd.handle };
		if (ioctl(fd, DRM_IOCTL_MODE_MAP_DUMB, &md)) { perror("mapdumb"); continue; }
		void *map = mmap(NULL, cd.size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, md.offset);
		if (map == MAP_FAILED) { perror("mmap"); continue; }
		for (uint32_t y = 0; y < mm[0].vdisplay; y++) {
			uint32_t *row = (uint32_t *)((char *)map + (size_t)y * cd.pitch);
			for (uint32_t x = 0; x < mm[0].hdisplay; x++)
				row[x] = 0x00FF0000u | (x & 0xFF);
		}
		msync(map, cd.size, MS_SYNC);
		munmap(map, cd.size);

		struct drm_mode_fb_cmd2 fb = {
			.width = mm[0].hdisplay, .height = mm[0].vdisplay,
			.pixel_format = DRM_FORMAT_XRGB8888,
			.handles = { cd.handle }, .pitches = { cd.pitch },
		};
		if (ioctl(fd, DRM_IOCTL_MODE_ADDFB2, &fb)) { perror("addfb"); continue; }
		printf("fb_id=%u\n", fb.fb_id);

		struct drm_mode_crtc crtc = {
			.set_connectors_ptr = (uintptr_t)&c.connector_id,
			.count_connectors = 1,
			.crtc_id = crtc_id,
			.fb_id = fb.fb_id,
			.mode = mm[0],
			.mode_valid = 1,
		};
		if (ioctl(fd, DRM_IOCTL_MODE_SETCRTC, &crtc)) { perror("setcrtc"); continue; }
		printf("SETCRTC OK crtc=%u fb=%u %ux%u\n", crtc_id, fb.fb_id, mm[0].hdisplay, mm[0].vdisplay);
		done = 1;
		sleep(60);
	}
	if (!done) { printf("nothing to set\n"); return 1; }
	return 0;
}
