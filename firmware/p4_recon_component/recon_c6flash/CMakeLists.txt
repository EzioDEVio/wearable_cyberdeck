# One-tap C6 firmware update. Embeds the integrated C6 image and flashes it via
# recon_ota (no-adapter SDIO OTA).
#
# BEFORE BUILDING (Phase 2 only): copy the integrated C6 image into this folder:
#   copy C:\Users\moham\src\c6_onboard\build\network_adapter.bin
#        <app>\components\recon_c6flash\network_adapter.bin
# The file is intentionally NOT committed (it's a ~1.2 MB build artifact of
# firmware/c6_onboard). EMBED_FILES below will fail the build if it's missing,
# which is the reminder to copy it. Add this component to the app's main REQUIRES
# only for the C6-flash (Phase 2) build.
idf_component_register(
    SRCS "recon_c6flash.c"
    INCLUDE_DIRS "include"
    REQUIRES recon_ota recon_client
    EMBED_FILES "network_adapter.bin"
)
