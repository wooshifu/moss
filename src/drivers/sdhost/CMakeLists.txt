add_library(moss_driver_sdhost OBJECT)
target_sources(
    moss_driver_sdhost
    PUBLIC FILE_SET CXX_MODULES FILES src/sdhost.cppm
)
target_link_libraries(
    moss_driver_sdhost
    PUBLIC moss_core moss_platform
)
