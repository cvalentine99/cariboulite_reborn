cmake_minimum_required(VERSION 3.15)
project(cariboulite)
set(CMAKE_BUILD_TYPE Release)

# Bring the headers
#add_subdirectory(kernel "${CMAKE_CURRENT_BINARY_DIR}/kernel_build")

set(SUPER_DIR ${PROJECT_SOURCE_DIR}/..)
include_directories(/.)
include_directories(${SUPER_DIR})

# allows for wildcard additions:
set(SOURCES_LIB caribou_smi.c caribou_smi_rp1.c smi_utils.c caribou_smi_modules.c)
set(SOURCES ${SOURCES_LIB} test_caribou_smi.c)
set(EXTERN_LIBS ${SUPER_DIR}/io_utils/build/libio_utils.a ${SUPER_DIR}/zf_log/build/libzf_log.a -lpthread)
add_compile_options(-Wall -Wextra -Wno-unused-parameter -Wno-missing-braces -Wno-unused-function -O3)

# Generate the static library from the sources
add_library(caribou_smi STATIC ${SOURCES_LIB})
#add_dependencies(caribou_smi smi_modules)

# The Pi 5 / CM5 receive path needs piolib (package libpio-dev)
find_path(PIOLIB_INCLUDE_DIR piolib.h PATH_SUFFIXES piolib)
find_library(PIOLIB_LIBRARY pio)
unset(CARIBOU_SMI_PIOLIB_USABLE CACHE)    # test again, libpio-dev may have been updated
if (PIOLIB_INCLUDE_DIR AND PIOLIB_LIBRARY)
    # Older versions have no cyclic DMA
    include(CheckCSourceCompiles)
    set(CMAKE_REQUIRED_INCLUDES ${PIOLIB_INCLUDE_DIR})
    set(CMAKE_REQUIRED_LIBRARIES ${PIOLIB_LIBRARY})
    check_c_source_compiles("
        #include <piolib.h>
        int main(void)
        {
            return pio_sm_config_xfer_flags(pio0, 0, PIO_DIR_FROM_SM, 4096, 4, PIO_DMA_CYCLIC | PIO_DMA_FORCE_HEAVY);
        }" CARIBOU_SMI_PIOLIB_USABLE)
    unset(CMAKE_REQUIRED_INCLUDES)
    unset(CMAKE_REQUIRED_LIBRARIES)
    set(PIOLIB_PROBLEM "libpio-dev is too old, update it (sudo apt update && sudo apt full-upgrade)")
else ()
    set(PIOLIB_PROBLEM "libpio-dev not found (sudo apt install libpio-dev)")
endif ()

if (CARIBOU_SMI_PIOLIB_USABLE)
    target_compile_definitions(caribou_smi PRIVATE CARIBOU_SMI_HAVE_PIOLIB)
    target_include_directories(caribou_smi PRIVATE ${PIOLIB_INCLUDE_DIR})
    target_link_libraries(caribou_smi PUBLIC ${PIOLIB_LIBRARY})
else ()
    # Only the Pi 5 / CM5 (bcm2712) needs it
    execute_process(COMMAND grep -qz "brcm,bcm2712" /proc/device-tree/compatible
                    RESULT_VARIABLE NOT_BCM2712 ERROR_QUIET)
    if (NOT_BCM2712)
        set(PIOLIB_MESSAGE_TYPE STATUS)
    else ()
        set(PIOLIB_MESSAGE_TYPE WARNING)
    endif ()
    message(${PIOLIB_MESSAGE_TYPE} "${PIOLIB_PROBLEM} - building without Pi 5 / CM5 receive support")
endif ()

#add_executable(test_caribou_smi ${SOURCES})
#target_link_libraries(test_caribou_smi ${EXTERN_LIBS} m rt pthread)