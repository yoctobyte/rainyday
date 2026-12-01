/* drivers/gpu: i915 built with CONFIG_ACPI (for its OpRegion: the panel's
   VBT and the ports' wiring, which an iGPU keeps there, host/pci.c's copy
   of the gate's region), without intel_acpi.c, which talks to the
   firmware's ACPI methods (_DSM, the video devices' _ADR) that a driver
   process cannot reach. Its functions as Linux has them without ACPI:
   nothing done. (intel_acpi_video_register: intel_freebsd.c's.) */
struct intel_display;

void intel_register_dsm_handler(void) {}
void intel_unregister_dsm_handler(void) {}
void intel_dsm_get_bios_data_funcs_supported(struct intel_display *display) { (void)display; }
void intel_acpi_device_id_update(struct intel_display *display) { (void)display; }
void intel_acpi_assign_connector_fwnodes(struct intel_display *display) { (void)display; }

/* the OpRegion's ACPI notifier (a firmware event for the video device):
   nothing comes to a driver process; as LinuxKPI's without DEV_ACPI */
struct notifier_block;
int register_acpi_notifier(struct notifier_block *nb) { (void)nb; return 0; }
int unregister_acpi_notifier(struct notifier_block *nb) { (void)nb; return 0; }
