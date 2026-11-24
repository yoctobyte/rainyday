/* drivers/gpu/drm: what drivers built with CONFIG_DEBUG_FS (amdgpu) call
   in the DRM core and TTM, which are built without it: nothing, as no
   debugfs is here. (Their headers make these static inlines without
   CONFIG_DEBUG_FS: none included.) */
#include <linux/types.h>

struct drm_crtc;
struct ttm_pool;
struct seq_file;
struct drm_suballoc_manager;
struct drm_printer;

int drm_crtc_add_crc_entry(struct drm_crtc *crtc, bool has_frame, uint32_t frame, uint32_t *crcs);
int ttm_pool_debugfs(struct ttm_pool *pool, struct seq_file *m);
void drm_suballoc_dump_debug_info(struct drm_suballoc_manager *sa_manager, struct drm_printer *p,
				  unsigned long long suballoc_base);

int drm_crtc_add_crc_entry(struct drm_crtc *crtc, bool has_frame, uint32_t frame, uint32_t *crcs)
{
	(void)crtc; (void)has_frame; (void)frame; (void)crcs;
	return 0;
}

int ttm_pool_debugfs(struct ttm_pool *pool, struct seq_file *m)
{
	(void)pool; (void)m;
	return 0;
}

void drm_suballoc_dump_debug_info(struct drm_suballoc_manager *sa_manager, struct drm_printer *p,
				  unsigned long long suballoc_base)
{
	(void)sa_manager; (void)p; (void)suballoc_base;
}
