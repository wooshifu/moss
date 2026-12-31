cmake_minimum_required(VERSION 3.31)
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    set(CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY)
    project(moss_runtime LANGUAGES C CXX ASM)
endif()

# Isolate userspace from kernel code models, SIMD restrictions and linker scripts.
foreach(lang C CXX ASM)
    set(CMAKE_${lang}_FLAGS "")
    foreach(config DEBUG RELEASE RELWITHDEBINFO MINSIZEREL)
        set(CMAKE_${lang}_FLAGS_${config} "")
    endforeach()
endforeach()
set(CMAKE_EXE_LINKER_FLAGS "")
foreach(config DEBUG RELEASE RELWITHDEBINFO MINSIZEREL)
    set(CMAKE_EXE_LINKER_FLAGS_${config} "")
endforeach()
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)
set_property(DIRECTORY PROPERTY COMPILE_DEFINITIONS "")
if(MOSS_COVERAGE)
    set_property(DIRECTORY PROPERTY COMPILE_OPTIONS "")
endif()
get_filename_component(MOSS_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)
set(MOSS_THIRD_PARTY "${MOSS_ROOT}/third_party")
if(MOSS_TARGET_ARCH STREQUAL "X64")
    set(MLIBC_CPU x86_64)
    set(MLIBC_ARCH_FLAGS --target=x86_64-unknown-elf -mcmodel=large -fPIC)
elseif(MOSS_TARGET_ARCH STREQUAL "ARM64")
    set(MLIBC_CPU aarch64)
    set(MLIBC_ARCH_FLAGS --target=aarch64-unknown-elf -mno-outline-atomics)
elseif(MOSS_TARGET_ARCH STREQUAL "RISCV64")
    set(MLIBC_CPU riscv64)
    set(MLIBC_ARCH_FLAGS --target=riscv64-unknown-elf -march=rv64imac -mabi=lp64 -mcmodel=medany)
else()
    message(FATAL_ERROR "Set MOSS_TARGET_ARCH to ARM64, X64 or RISCV64")
endif()
set(MLIBC_SYSROOT "${CMAKE_CURRENT_BINARY_DIR}/sysroot")
set(MLIBC_GENERATED "${CMAKE_CURRENT_BINARY_DIR}/include")
configure_file(../syscall.h "${MLIBC_GENERATED}/moss-syscall.h" COPYONLY)
configure_file(../moss_process_protocol.h "${MLIBC_GENERATED}/moss-process-protocol.h" COPYONLY)
file(MAKE_DIRECTORY "${MLIBC_GENERATED}/moss")
configure_file(
    "${MOSS_ROOT}/src/abi/include/moss/syscall_numbers.def" "${MLIBC_GENERATED}/moss/syscall_numbers.def" COPYONLY
)
configure_file("${MOSS_ROOT}/src/abi/include/moss/startup_auxv.h" "${MLIBC_GENERATED}/moss/startup_auxv.h" COPYONLY)
configure_file("${MOSS_ROOT}/src/abi/include/moss/domain_spawn.h" "${MLIBC_GENERATED}/moss/domain_spawn.h" COPYONLY)
configure_file("${MOSS_ROOT}/src/abi/include/moss/monitor.h" "${MLIBC_GENERATED}/moss/monitor.h" COPYONLY)
configure_file("${MOSS_ROOT}/src/abi/include/moss/poll.h" "${MLIBC_GENERATED}/moss/poll.h" COPYONLY)
configure_file("${MOSS_ROOT}/src/abi/include/moss/terminal.h" "${MLIBC_GENERATED}/moss/terminal.h" COPYONLY)
find_program(LLVM_STRIP llvm-strip REQUIRED)
add_subdirectory("${MOSS_THIRD_PARTY}/mlibc" mlibc)
add_subdirectory("${MOSS_THIRD_PARTY}/compiler-rt" builtins)
set(MLIBC_BUILTINS_TARGET "clang_rt.builtins-${MLIBC_CPU}")
add_custom_target(compiler-rt-builtins DEPENDS ${MLIBC_BUILTINS_TARGET})

function(add_moss_runtime_program TARGET SOURCE OUTPUT)
    add_executable(${TARGET} EXCLUDE_FROM_ALL ${SOURCE} $<TARGET_OBJECTS:mlibc-crt1>)
    # Validation probes are outside the coverage baseline. libc_validation's sysinfo test compares free RAM around its
    # own allocations, so extra instrumented pages would make that assertion measure coverage overhead.
    set(_coverage_probe FALSE)
    if(OUTPUT STREQUAL "libc_validation" OR OUTPUT STREQUAL "loader_libc_probe")
        set(_coverage_probe TRUE)
    endif()
    set(_compile_options ${MLIBC_ARCH_FLAGS} -O2 -ffreestanding -fno-stack-protector)
    if(MOSS_COVERAGE AND NOT _coverage_probe)
        list(
            APPEND
            _compile_options
            -fprofile-instr-generate
            -fcoverage-mapping
            -mllvm
            --profile-correlate=binary
        )
    endif()
    target_compile_options(${TARGET} PRIVATE ${_compile_options})
    target_include_directories(${TARGET} PRIVATE "${MOSS_ROOT}/src/abi/include")
    target_include_directories(${TARGET} SYSTEM PRIVATE "${MLIBC_SYSROOT}/usr/include")
    target_link_libraries(${TARGET} PRIVATE mlibc ${MLIBC_BUILTINS_TARGET})
    if(MOSS_COVERAGE AND NOT _coverage_probe)
        set(_coverage_target moss_coverage_user_${TARGET})
        add_library(${_coverage_target} OBJECT ${MOSS_ROOT}/src/coverage/user_coverage.c)
        target_compile_options(
            ${_coverage_target}
            PRIVATE ${MLIBC_ARCH_FLAGS}
                    -O2
                    -ffreestanding
                    -fno-stack-protector
                    -fno-profile-instr-generate
                    -fno-coverage-mapping
        )
        target_compile_definitions(${_coverage_target} PRIVATE MOSS_COVERAGE_PROGRAM_ID="${OUTPUT}")
        target_include_directories(
            ${_coverage_target} PRIVATE "${MOSS_ROOT}/src/abi/include" "${MOSS_ROOT}/src/userspace"
        )
        target_link_libraries(${TARGET} PRIVATE ${_coverage_target})
    endif()
    target_link_options(
        ${TARGET}
        PRIVATE
        ${MLIBC_ARCH_FLAGS}
        -nostdlib
        -static
        -fuse-ld=lld
        # Match userspace.ld: 8 GiB keeps code above inherited kernel identity mappings; 4096-byte segment alignment
        # permits distinct permissions on base pages.
        -Wl,--image-base=0x200000000,-z,max-page-size=4096
    )
    set_target_properties(
        ${TARGET}
        PROPERTIES OUTPUT_NAME ${OUTPUT}.unstripped
                   SUFFIX .elf
                   LINKER_LANGUAGE C
                   RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}"
    )
    add_custom_command(
        TARGET ${TARGET}
        POST_BUILD
        # The boot archive is copied before the shell starts. Runtime ELF loading uses program headers; keep symbols in
        # the companion .unstripped.elf instead of copying them into the boot archive.
        COMMAND ${LLVM_STRIP} --strip-all -o "${CMAKE_CURRENT_BINARY_DIR}/${OUTPUT}.elf" $<TARGET_FILE:${TARGET}>
        BYPRODUCTS "${CMAKE_CURRENT_BINARY_DIR}/${OUTPUT}.elf"
        VERBATIM
    )
endfunction()

add_moss_runtime_program(mlibc-validation ../libc_validation.c libc_validation)
target_compile_definitions(
    mlibc-validation PRIVATE MOSS_TEST_RELEASE="${CMAKE_PROJECT_VERSION}"
                             MOSS_TEST_VERSION="${CMAKE_PROJECT_VERSION}-${CMAKE_BUILD_TYPE}"
)
add_subdirectory("${MOSS_THIRD_PARTY}/busybox" busybox)
add_moss_runtime_program(moss-init ../moss_init.c init)
add_moss_runtime_program(moss-code-authority-service ../moss_code_authority_service.c code-authority-service)
add_moss_runtime_program(moss-loader-service ../moss_loader_service.c loader-service)
add_moss_runtime_program(moss-loader-libc-probe ../loader_libc_probe.c loader_libc_probe)
add_moss_runtime_program(moss-file-service ../moss_file_service.c file-service)
add_moss_runtime_program(moss-namespace-service ../moss_namespace_service.c namespace-service)
add_moss_runtime_program(moss-file ../moss_file.c moss-file)
add_moss_runtime_program(moss-domain ../moss_domain.c moss-domain)
add_moss_runtime_program(moss-process-service ../moss_process_service.c process-service)
add_moss_runtime_program(moss-process ../moss_process.c moss-process)
add_moss_runtime_program(moss-pipe-service ../moss_pipe_service.c pipe-service)
add_moss_runtime_program(moss-console-service ../moss_console_service.c console-service)
