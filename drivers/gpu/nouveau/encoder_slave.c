/* drivers/gpu/nouveau: the i2c slave encoder helpers (Linux's
   drm_encoder_slave.c) for nv04-era TV-out and TMDS chips (ch7006,
   sil164): those chips' drivers are not here, so no encoder is made
   (init fails, and nouveau goes on without that output) */
#include <linux/types.h>
#include <linux/errno.h>
#include <drm/drm_encoder.h>
#include <drm/drm_connector.h>
#include <drm/drm_modes.h>
#include <drm/drm_encoder_slave.h>

int drm_i2c_encoder_init(struct drm_device *dev, struct drm_encoder_slave *encoder,
			 struct i2c_adapter *adap, const struct i2c_board_info *info)
{
	(void)dev; (void)encoder; (void)adap; (void)info;
	return -ENODEV;
}

void drm_i2c_encoder_destroy(struct drm_encoder *encoder) { (void)encoder; }
void drm_i2c_encoder_dpms(struct drm_encoder *encoder, int mode) { (void)encoder; (void)mode; }
bool drm_i2c_encoder_mode_fixup(struct drm_encoder *encoder, const struct drm_display_mode *mode,
				struct drm_display_mode *adjusted_mode)
{
	(void)encoder; (void)mode; (void)adjusted_mode;
	return false;
}
void drm_i2c_encoder_prepare(struct drm_encoder *encoder) { (void)encoder; }
void drm_i2c_encoder_commit(struct drm_encoder *encoder) { (void)encoder; }
void drm_i2c_encoder_mode_set(struct drm_encoder *encoder, struct drm_display_mode *mode,
			      struct drm_display_mode *adjusted_mode)
{
	(void)encoder; (void)mode; (void)adjusted_mode;
}
enum drm_connector_status drm_i2c_encoder_detect(struct drm_encoder *encoder, struct drm_connector *connector)
{
	(void)encoder; (void)connector;
	return connector_status_disconnected;
}
void drm_i2c_encoder_save(struct drm_encoder *encoder) { (void)encoder; }
void drm_i2c_encoder_restore(struct drm_encoder *encoder) { (void)encoder; }
