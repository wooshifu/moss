cmake_minimum_required(VERSION 3.31)

if(NOT MOSS_CONFIGURED_BY_PRESET)
    message(FATAL_ERROR "Moss must be configured with a CMake preset. Run: cmake --preset <name>")
endif()

set(_SUPPORTED_BUILD_TYPES "Debug" "Release" "RelWithDebInfo")
if(NOT CMAKE_BUILD_TYPE IN_LIST _SUPPORTED_BUILD_TYPES)
    message(FATAL_ERROR "Unsupported CMAKE_BUILD_TYPE: ${CMAKE_BUILD_TYPE}. Supported: ${_SUPPORTED_BUILD_TYPES}")
endif()

project(
    moss
    VERSION 0.9.9
    LANGUAGES C CXX ASM
)

set(CMAKE_CXX_SCAN_FOR_MODULES ON)

# Configure C++26 standard with strict settings
set(CMAKE_CXX_STANDARD 26)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# 包含多架构支持模块
list(APPEND CMAKE_MODULE_PATH "${CMAKE_SOURCE_DIR}/cmake")
include(arch_support)
include(ensure_prerequisites)
include(toolchain_detection)
include(compiler_cache)

# === 多架构配置 ===
message(STATUS "开始配置 Moss 内核构建系统...")

# Bootstrap: ensure uv is available, then run full prerequisite check
moss_ensure_uv()
moss_check_prerequisites(${MOSS_TARGET_ARCH})

# 初始化 Clang 工具链
moss_initialize_clang_toolchain(${MOSS_TARGET_ARCH})

# 有 sccache 时自动作为编译器 launcher（含 ASM）；未安装则直接跳过
moss_enable_compiler_cache()

# Validate target architecture
if(NOT MOSS_TARGET_ARCH)
    message(FATAL_ERROR "MOSS_TARGET_ARCH must be set. Supported: ARM64, X64, RISCV64")
endif()
set(_SUPPORTED_ARCHITECTURES "ARM64" "X64" "RISCV64")
if(NOT MOSS_TARGET_ARCH IN_LIST _SUPPORTED_ARCHITECTURES)
    message(FATAL_ERROR "Unsupported architecture: ${MOSS_TARGET_ARCH}. Supported: ${_SUPPORTED_ARCHITECTURES}")
endif()

# === 架构特定配置 ===
if(MOSS_TARGET_ARCH STREQUAL "ARM64")
    add_compile_definitions(MOSS_ARCH_ARM64=1)
elseif(MOSS_TARGET_ARCH STREQUAL "X64")
    add_compile_definitions(MOSS_ARCH_X64=1)
elseif(MOSS_TARGET_ARCH STREQUAL "RISCV64")
    add_compile_definitions(MOSS_ARCH_RISCV64=1)
    # RISC-V 64 ISA extension feature macros (derived from CMAKE_CXX_FLAGS -march=)
    if(CMAKE_CXX_FLAGS MATCHES "-march=rv64[^ ]*m")
        add_compile_definitions(MOSS_RISCV64_M_EXT=1)
    endif()
    if(CMAKE_CXX_FLAGS MATCHES "-march=rv64[^ ]*a")
        add_compile_definitions(MOSS_RISCV64_A_EXT=1)
    endif()
    if(CMAKE_CXX_FLAGS MATCHES "-march=rv64[^ ]*c")
        add_compile_definitions(MOSS_RISCV64_C_EXT=1)
    endif()
    if(CMAKE_CXX_FLAGS MATCHES "-march=rv64[^ ]*f")
        add_compile_definitions(MOSS_RISCV64_F_EXT=1)
    endif()
    if(CMAKE_CXX_FLAGS MATCHES "-march=rv64[^ ]*d")
        add_compile_definitions(MOSS_RISCV64_D_EXT=1)
    endif()
else()
    message(FATAL_ERROR "Unsupported architecture: ${MOSS_TARGET_ARCH}")
endif()

option(MOSS_BUILD_TESTS "构建MOSS内核单元测试" ON)
option(MOSS_COVERAGE "Build LLVM source-based coverage targets" OFF)
set(MOSS_COVERAGE_ARENA_MIB
    32
    CACHE STRING "Kernel arena budget for userspace coverage counters"
)

if(MOSS_COVERAGE)
    if(NOT CMAKE_BUILD_TYPE STREQUAL "RelWithDebInfo")
        message(FATAL_ERROR "MOSS_COVERAGE requires CMAKE_BUILD_TYPE=RelWithDebInfo")
    endif()
    if(NOT MOSS_BUILD_TESTS)
        message(FATAL_ERROR "MOSS_COVERAGE requires MOSS_BUILD_TESTS=ON")
    endif()
    add_compile_definitions(MOSS_COVERAGE=1)
    add_compile_options(-fprofile-instr-generate -fcoverage-mapping -mllvm --profile-correlate=binary)
endif()

# Clang 24 的实验性诊断也会标记 UniquePtr::release() 等合法的所有权转移。
if(CMAKE_CXX_COMPILER_VERSION VERSION_GREATER_EQUAL 24)
    add_compile_options($<$<COMPILE_LANGUAGE:CXX>:-Wno-lifetime-safety-experimental-field-origin-escape>)
endif()

# === 添加子模块（按依赖顺序）===
# intrinsics 是零依赖的基础模块，必须最先编译
add_subdirectory(src/intrinsics)
add_subdirectory(src/core)
add_subdirectory(src/abi)
add_subdirectory(src/aal)
add_subdirectory(src/platform)
add_subdirectory(src/drivers/serial)
add_subdirectory(src/drivers/irqchip)
add_subdirectory(src/drivers/timer)
add_subdirectory(src/drivers/sdhost)
add_subdirectory(src/hal)
add_subdirectory(src/fdt)
add_subdirectory(src/initramfs)
add_subdirectory(src/containers)
add_subdirectory(src/mm)
add_subdirectory(src/drivers/virtio_blk)
add_subdirectory(src/capability)
add_subdirectory(src/drivers)
add_subdirectory(src/interrupts)
add_subdirectory(src/logging)
add_subdirectory(src/timer)
add_subdirectory(src/process)
add_subdirectory(src/vfs)
if(MOSS_COVERAGE)
    add_subdirectory(src/coverage)
endif()
add_subdirectory(src/kernel)
add_subdirectory(src/boot)

# === 创建最终内核可执行文件 ===
add_executable(moss.elf)

target_link_libraries(
    moss.elf
    PRIVATE moss_core
            moss_abi
            moss_aal
            moss_platform
            moss_driver_uart
            moss_driver_irqchip
            moss_driver_timer
            moss_driver_sdhost
            moss_driver_virtio_blk
            moss_hal_mmu
            moss_hal_intc
            moss_hal_uart
            moss_hal_timer
            moss_logging
            moss_fdt
            moss_initramfs
            moss_libfdt_c
            moss_boot
            moss_kernel
            moss_containers
            moss_mm
            moss_capability
            moss_driver_console
            moss_interrupts
            moss_timer
            moss_process
            moss_vfs
)

if(MOSS_COVERAGE)
    math(EXPR MOSS_COVERAGE_ARENA_BYTES "${MOSS_COVERAGE_ARENA_MIB} * 1024 * 1024")
    target_compile_definitions(moss_coverage PRIVATE MOSS_COVERAGE_ARENA_BYTES=${MOSS_COVERAGE_ARENA_BYTES})
    target_link_libraries(moss.elf PRIVATE moss_coverage)
    target_link_options(
        moss.elf PRIVATE "-Wl,--wrap=moss_validation_call" "-Wl,--wrap=moss_validation_address_space_retiring"
    )
endif()

# 设置输出目录
set_target_properties(moss.elf PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)
string(TOLOWER "${MOSS_TARGET_ARCH}" _link_arch)
set(MOSS_LINKER_SCRIPT "${CMAKE_SOURCE_DIR}/src/linker/kernel_${_link_arch}.ld")
set_property(
    TARGET moss.elf
    APPEND
    PROPERTY LINK_DEPENDS "${MOSS_LINKER_SCRIPT}"
)

# LLVM tool paths are set by moss_check_prerequisites() in ensure_prerequisites.cmake
set(OBJDUMP_CMD "${MOSS_LLVM_OBJDUMP}")
set(OBJCOPY_CMD "${MOSS_LLVM_OBJCOPY}")

# 生成反汇编、符号表和二进制文件
add_custom_command(
    TARGET moss.elf
    POST_BUILD
    COMMAND ${OBJDUMP_CMD} -Cd $<TARGET_FILE:moss.elf> > moss.dis
    COMMAND ${OBJDUMP_CMD} -Ct $<TARGET_FILE:moss.elf> | sort > moss.sym
    COMMAND ${OBJCOPY_CMD} -O binary $<TARGET_FILE:moss.elf> moss.bin
    COMMAND ${OBJCOPY_CMD} -O binary -j .text.boot $<TARGET_FILE:moss.elf> moss_boot.bin
    COMMAND ${OBJCOPY_CMD} -O binary -j .text.boot -j .text -j .rodata -j .data -j .bss $<TARGET_FILE:moss.elf>
            moss_code.bin
    WORKING_DIRECTORY ${CMAKE_BINARY_DIR}
    COMMENT "Generating disassembly, symbol table, and binary images for ${MOSS_TARGET_ARCH}"
)

# Check the static boot header and every runtime relocation before handoff.
if(MOSS_TARGET_ARCH STREQUAL "ARM64" OR MOSS_TARGET_ARCH STREQUAL "RISCV64")
    add_custom_command(
        TARGET moss.elf
        POST_BUILD
        COMMAND uv run ${CMAKE_SOURCE_DIR}/scripts/verify_linux_image.py ${CMAKE_BINARY_DIR}/moss.bin --elf
                $<TARGET_FILE:moss.elf>
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
        COMMENT "Verifying native Linux Image header and bootstrap relocations"
    )
endif()
message(STATUS "将生成文件: moss.dis, moss.sym, moss.bin, moss_boot.bin, moss_code.bin")

# === Userspace programs + initramfs CPIO ===
if(MOSS_TARGET_ARCH STREQUAL "ARM64"
   OR MOSS_TARGET_ARCH STREQUAL "RISCV64"
   OR MOSS_TARGET_ARCH STREQUAL "X64"
)
    add_subdirectory(src/userspace)
    add_dependencies(moss.elf initramfs)
endif()

# 清理目标
add_custom_target(
    clean-all
    COMMAND ${CMAKE_COMMAND} -E remove_directory ${CMAKE_BINARY_DIR}
    COMMENT "Cleaning all build files"
)

# === 单元测试支持 (独立的 moss.test.elf) ===
if(MOSS_BUILD_TESTS)
    message(STATUS "启用单元测试构建 (独立 moss.test.elf)")
    add_subdirectory(src/test)

    enable_testing()
    set(_validation
        uv
        run
        ${CMAKE_SOURCE_DIR}/scripts/kernel_validation.py
        run
        --manifest
        ${CMAKE_BINARY_DIR}/moss-artifacts.json
    )
    if(MOSS_COVERAGE)
        set(MOSS_TEST_TIMEOUT_SCALE 3)
    else()
        set(MOSS_TEST_TIMEOUT_SCALE 1)
    endif()
    math(EXPR MOSS_SHORT_TEST_TIMEOUT "5 * ${MOSS_TEST_TIMEOUT_SCALE}")
    # Routine CTest keeps only guests measured below 5 s. Long production, application, GDB, PVH, benchmark and
    # stability probes are deleted from the default target; their runner CLIs remain available for explicit runs.
    function(moss_add_functional_suite workload)
        if(workload STREQUAL "irqchip")
            # The IRQ controller fixture still changes live MMIO state.
            set(_suite_cpus --cpus 1)
        else()
            set(_suite_cpus)
        endif()
        add_test(NAME moss-functional-${workload} COMMAND ${_validation} ${_suite_cpus} --workload ${workload})
        set_tests_properties(
            moss-functional-${workload}
            PROPERTIES TIMEOUT
                       ${MOSS_SHORT_TEST_TIMEOUT}
                       LABELS
                       "kernel;functional"
                       WORKING_DIRECTORY
                       ${CMAKE_SOURCE_DIR}
        )
    endfunction()
    set(_short_functional
        drivers
        storage
        resources
        mm
        mm.permissions
        mm.transactions
        mm.lifetime
        mm.concurrent
        mm.uaccess
        mm.tlb_broadcast
        heap
        containers
        containers.smp
        vfs.smp
        interrupts.smp
        vfs
        timers
        scheduler
        scheduler.smp
        process
        users
        users.vm
        users.frame
        users.timers
        users.libc
        users.sysinfo
        users.exec
    )
    if(MOSS_TARGET_ARCH STREQUAL "X64" OR MOSS_TARGET_ARCH STREQUAL "RISCV64")
        list(APPEND _short_functional mm.tlb_join.request_first mm.tlb_join.cpu_first)
    endif()
    if(MOSS_TARGET_ARCH STREQUAL "ARM64" OR MOSS_TARGET_ARCH STREQUAL "X64")
        list(APPEND _short_functional users.console_irq)
    endif()
    if(MOSS_TARGET_ARCH STREQUAL "ARM64" OR MOSS_TARGET_ARCH STREQUAL "RISCV64")
        list(APPEND _short_functional storage.virtio)
    endif()
    if(MOSS_COVERAGE)
        # Coverage starts from the complete functional catalog, not the short routine-test subset, so the reported
        # baseline represents all existing validation suites rather than only the fast smoke set.
        list(
            APPEND
            _short_functional
            fdt
            internals
            page_table
            syscall_contracts
            pfa
            users.uaccess
            users.signals
            users.lifecycle
            users.ipc
            users.busybox
        )
        if(MOSS_TARGET_ARCH STREQUAL "ARM64")
            list(APPEND _short_functional irqchip)
        endif()
    endif()
    foreach(workload IN LISTS _short_functional)
        moss_add_functional_suite(${workload})
    endforeach()
    if(MOSS_COVERAGE)
        # Coverage suites run the full edge matrix in one guest; the routine 5 s budget only covers the smoke subset.
        foreach(
            workload IN
            ITEMS syscall_contracts
                  containers
                  internals
                  vfs
                  users.ipc
        )
            set_tests_properties(moss-functional-${workload} PROPERTIES TIMEOUT 30)
        endforeach()
    endif()
    function(moss_add_selftest name workload)
        add_test(NAME moss-framework-${name} COMMAND ${_validation} --workload ${workload} --case-timeout 2)
        set_tests_properties(
            moss-framework-${name}
            PROPERTIES TIMEOUT
                       ${MOSS_SHORT_TEST_TIMEOUT}
                       LABELS
                       "kernel"
                       WORKING_DIRECTORY
                       ${CMAKE_SOURCE_DIR}
        )
    endfunction()
    moss_add_selftest(self self)
    moss_add_selftest(fail self.fail)
    moss_add_selftest(panic self.panic)
    moss_add_selftest(timeout self.timeout)
    if(MOSS_TARGET_ARCH STREQUAL "ARM64")
        moss_add_selftest(fault self.fault)
    endif()
    if(MOSS_COVERAGE AND MOSS_TARGET_ARCH STREQUAL "ARM64")
        add_test(NAME moss-functional-internals-gicv3 COMMAND ${_validation} --machine virt,gic-version=3 --cpus 4
                                                              --workload internals
        )
        set_tests_properties(
            moss-functional-internals-gicv3
            PROPERTIES TIMEOUT
                       ${MOSS_SHORT_TEST_TIMEOUT}
                       LABELS
                       "kernel;functional"
                       WORKING_DIRECTORY
                       ${CMAKE_SOURCE_DIR}
        )
        foreach(workload IN ITEMS fdt)
            add_test(NAME moss-functional-${workload}-raspi3b COMMAND ${_validation} --machine raspi3b --workload
                                                                      ${workload}
            )
            set_tests_properties(
                moss-functional-${workload}-raspi3b
                PROPERTIES TIMEOUT
                           30
                           LABELS
                           "kernel;functional"
                           WORKING_DIRECTORY
                           ${CMAKE_SOURCE_DIR}
            )
        endforeach()
    endif()
    add_test(NAME moss-supervisor-reset COMMAND uv run ${CMAKE_SOURCE_DIR}/scripts/check_supervisor_reset.py --manifest
                                                ${CMAKE_BINARY_DIR}/moss-artifacts.json
    )
    set_tests_properties(
        moss-supervisor-reset
        PROPERTIES TIMEOUT
                   ${MOSS_SHORT_TEST_TIMEOUT}
                   LABELS
                   "kernel"
                   WORKING_DIRECTORY
                   ${CMAKE_SOURCE_DIR}
    )
    if(MOSS_COVERAGE)
        set(_coverage_deps moss-supervisor-reset)
        foreach(workload IN LISTS _short_functional)
            list(APPEND _coverage_deps moss-functional-${workload})
        endforeach()
        if(MOSS_TARGET_ARCH STREQUAL "ARM64")
            list(APPEND _coverage_deps moss-functional-internals-gicv3 moss-functional-fdt-raspi3b)
        endif()
        foreach(name IN ITEMS self fail panic timeout)
            list(APPEND _coverage_deps moss-framework-${name})
        endforeach()
        if(MOSS_TARGET_ARCH STREQUAL "ARM64")
            list(APPEND _coverage_deps moss-framework-fault)
        endif()
        if(MOSS_TARGET_ARCH STREQUAL "ARM64")
            set(_coverage_gate_args)
        else()
            # Only the ARM64 job is a gate; other architectures publish the same report without failing on the
            # threshold.
            set(_coverage_gate_args --no-gate)
        endif()
        add_test(NAME moss-coverage-report COMMAND uv run ${CMAKE_SOURCE_DIR}/scripts/coverage.py --build-dir
                                                   ${CMAKE_BINARY_DIR} ${_coverage_gate_args}
        )
        set_tests_properties(
            moss-coverage-report
            PROPERTIES TIMEOUT
                       300
                       RUN_SERIAL
                       TRUE
                       DEPENDS
                       "${_coverage_deps}"
                       LABELS
                       "coverage"
                       WORKING_DIRECTORY
                       ${CMAKE_SOURCE_DIR}
        )
    endif()

    add_custom_target(
        test-kernel
        COMMAND ${CMAKE_CTEST_COMMAND} --test-dir ${CMAKE_BINARY_DIR} -L kernel --output-on-failure --parallel 4
        DEPENDS moss.test.elf moss.elf
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
        COMMENT "Running MOSS kernel validation (${MOSS_TARGET_ARCH})"
    )
else()
    message(STATUS "跳过单元测试构建")
endif()

# Generic artifact metadata: no runner executable, machine or runtime settings.
if(MOSS_TARGET_ARCH STREQUAL "ARM64")
    set(_boot_protocol "linux-image")
    set(_kernel_image "moss.bin")
    set(_validation_image "moss.test.bin")
elseif(MOSS_TARGET_ARCH STREQUAL "RISCV64")
    set(_boot_protocol "sbi")
    set(_kernel_image "moss.bin")
    set(_validation_image "moss.test.bin")
else()
    set(_boot_protocol "xen-pvh")
    set(_kernel_image "bin/moss.elf")
    set(_validation_image "bin/moss.test.elf")
endif()
if(MOSS_BUILD_TESTS)
    set(_validation_json "\"${_validation_image}\"")
    set(_validation_initrd_json "\"validation-initramfs.cpio\"")
    set(_validation_symbols_json "\"bin/moss.test.symbols.elf\"")
else()
    set(_validation_json "null")
    set(_validation_initrd_json "null")
    set(_validation_symbols_json "null")
endif()
if(MOSS_COVERAGE)
    set(_coverage_json "true")
else()
    set(_coverage_json "false")
endif()
string(TOUPPER "${CMAKE_BUILD_TYPE}" _build_config)
# JSON escaping also handles Windows paths and quoted compiler flags.
function(moss_json_string out value)
    string(REPLACE "\\" "\\\\" value "${value}")
    string(REPLACE "\"" "\\\"" value "${value}")
    string(REPLACE "\n" "\\n" value "${value}")
    set(${out}
        "\"${value}\""
        PARENT_SCOPE
    )
endfunction()
moss_json_string(_compiler "${CMAKE_CXX_COMPILER_ID} ${CMAKE_CXX_COMPILER_VERSION}")
moss_json_string(_compile_flags "${CMAKE_CXX_FLAGS} ${CMAKE_CXX_FLAGS_${_build_config}}")
moss_json_string(_link_flags "${CMAKE_EXE_LINKER_FLAGS} ${CMAKE_EXE_LINKER_FLAGS_${_build_config}}")
file(
    GENERATE
    OUTPUT "${CMAKE_BINARY_DIR}/moss-artifacts.json"
    CONTENT
        "{\n  \"schema_version\": 1,
  \"target\": { \"architecture\": \"${MOSS_TARGET_ARCH}\", \"boot_protocol\": \"${_boot_protocol}\" },
  \"build\": { \"type\": \"${CMAKE_BUILD_TYPE}\", \"coverage\": ${_coverage_json}, \"compiler\": ${_compiler}, \"flags\": { \"compile\": ${_compile_flags}, \"link\": ${_link_flags} } },
  \"artifacts\": {
    \"kernel\": \"${_kernel_image}\", \"debug_symbols\": \"bin/moss.elf\",
    \"initramfs\": \"initramfs.cpio\",
    \"validation_kernel\": ${_validation_json}, \"validation_initramfs\": ${_validation_initrd_json},
    \"validation_debug_symbols\": ${_validation_symbols_json}
  }\n}\n"
)

# === 配置摘要 ===
moss_print_config_summary()

message(STATUS "=== 模块化构建配置完成 ===")
message(STATUS "主可执行文件: moss.elf")
message(STATUS "===============================")
