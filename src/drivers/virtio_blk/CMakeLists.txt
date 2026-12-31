add_library(moss_driver_virtio_blk OBJECT)
target_sources(
    moss_driver_virtio_blk
    PUBLIC FILE_SET CXX_MODULES FILES src/virtio_blk.cppm
)
target_link_libraries(
    moss_driver_virtio_blk
    PRIVATE moss_core
            moss_aal
            moss_platform
            moss_hal_timer
            moss_logging
            moss_mm
)
