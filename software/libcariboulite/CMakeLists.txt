cmake_minimum_required(VERSION 3.15)
project(cariboulite 
        VERSION 1.2.0
        LANGUAGES C CXX
        DESCRIPTION "CaribouLite RpiSDR C API")
        
set(CMAKE_BUILD_TYPE Release)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")
include(CheckAtomic)

# Bring the headers
include_directories(./src)
include_directories(${PROJECT_SOURCE_DIR}/src)
add_compile_options(-Wall -Wextra -Wno-unused-variable -Wno-missing-braces)

# ------------------------------------
# MAIN - Source files for main library
# ------------------------------------
set(SOURCES_LIB src/cariboulite.c src/cariboulite_setup.c src/cariboulite_events.c src/cariboulite_radio.c)
set(TARGET_LINK_LIBS    datatypes
                        caribou_fpga
                        at86rf215
                        rffc507x
                        caribou_smi
                        caribou_prog
                        hat
                        io_utils
                        zf_log
                        rt
                        m
                        pthread
                        ${CARIBOULITE_ATOMIC_LIB})

set(SOURCES_CPP_LIB src/CaribouLiteCpp.cpp src/CaribouLiteRadioCpp.cpp)

# Add internal project dependencies
add_subdirectory(src/datatypes EXCLUDE_FROM_ALL)
add_subdirectory(src/caribou_programming EXCLUDE_FROM_ALL)
add_subdirectory(src/caribou_fpga EXCLUDE_FROM_ALL)
add_subdirectory(src/at86rf215 EXCLUDE_FROM_ALL)
add_subdirectory(src/caribou_smi EXCLUDE_FROM_ALL)
add_subdirectory(src/io_utils EXCLUDE_FROM_ALL)
add_subdirectory(src/rffc507x EXCLUDE_FROM_ALL)
add_subdirectory(src/hat EXCLUDE_FROM_ALL)
add_subdirectory(src/production_utils EXCLUDE_FROM_ALL)
add_subdirectory(src/zf_log EXCLUDE_FROM_ALL)

# Create the library cariboulite
add_library(cariboulite STATIC ${SOURCES_LIB} ${SOURCES_CPP_LIB})
target_link_libraries(cariboulite PRIVATE ${TARGET_LINK_LIBS})                                                                  
set_target_properties(cariboulite PROPERTIES PUBLIC_HEADER "src/cariboulite.h;src/cariboulite_radio.h;src/CaribouLite.hpp")
set_target_properties(cariboulite PROPERTIES OUTPUT_NAME cariboulite)

add_library(cariboulite_shared SHARED ${SOURCES_LIB} ${SOURCES_CPP_LIB})
target_link_libraries(cariboulite_shared PRIVATE ${TARGET_LINK_LIBS})                                                                  
set_target_properties(cariboulite_shared PROPERTIES PUBLIC_HEADER "src/cariboulite.h;src/cariboulite_radio.h;src/CaribouLite.hpp")
set_property(TARGET cariboulite_shared PROPERTY POSITION_INDEPENDENT_CODE 1)
set_target_properties(cariboulite_shared PROPERTIES OUTPUT_NAME cariboulite)
# Other libraries in the same program may use the same function names
target_link_options(cariboulite_shared PRIVATE -Wl,-Bsymbolic-functions)



#--------------------------------------
# create the Soapy shared object
#--------------------------------------
find_package(SoapySDR CONFIG)
if (NOT SoapySDR_FOUND)
    message(WARNING "SoapySDR development files not found (sudo apt install libsoapysdr-dev soapysdr-tools) - building without SoapySDR support")
endif ()

# Install next to SoapySDR. Both stay empty when SoapySDRUtil is missing.
execute_process (
    COMMAND bash -c "SoapySDRUtil --info | grep 'Search path' | cut -d':' -f2 | xargs | cut -d' ' -f1 | xargs"
    OUTPUT_VARIABLE SOAPY_DEST
)
string(STRIP "${SOAPY_DEST}" SOAPY_DEST)

execute_process (
    COMMAND bash -c "SoapySDRUtil --info | grep 'Search path' | cut -d':' -f2 | xargs | cut -d' ' -f1 | awk -F '/lib/' '{print $1}' | xargs"
    OUTPUT_VARIABLE BIN_DEST
)
string(STRIP "${BIN_DEST}" BIN_DEST)
if (NOT BIN_DEST)
    set(BIN_DEST ${CMAKE_INSTALL_PREFIX})
endif ()

if (SoapySDR_FOUND)
# The filters of the Soapy module come from a git submodule
if (NOT EXISTS "${PROJECT_SOURCE_DIR}/src/iir/CMakeLists.txt")
    get_filename_component(REPO_DIR "${PROJECT_SOURCE_DIR}/../.." ABSOLUTE)
    message(FATAL_ERROR "The git submodule src/iir is missing. Fetch it with:\n"
                        "  git -C \"${REPO_DIR}\" submodule update --init\n"
                        "This needs a git clone, a downloaded zip file does not work.")
endif ()
set(CMAKE_POLICY_VERSION_MINIMUM 3.5)   # CMake 4 refuses the version iir asks for
add_subdirectory(src/iir EXCLUDE_FROM_ALL)
unset(CMAKE_POLICY_VERSION_MINIMUM)

if(CMAKE_COMPILER_IS_GNUCXX)
    include(CheckCXXCompilerFlag)
    CHECK_CXX_COMPILER_FLAG("-std=c++11" HAS_STD_CXX11)
    if(HAS_STD_CXX11)
        set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -std=c++11 -O3")
    else(HAS_STD_CXX11)
        set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -std=c++0x -O3")
    endif()
    #Thread support enabled (not the same as -lpthread)
    list(APPEND SOAPY_CARIBOULITE_LIBRARIES)
    add_definitions(-Wno-unused-parameter -Wno-missing-field-initializers -Wno-parentheses -Wno-psabi)
endif(CMAKE_COMPILER_IS_GNUCXX)

SOAPY_SDR_MODULE_UTIL(
    TARGET SoapyCariboulite
    SOURCES
        src/soapy_api/SoapyCariboulite.cpp
        src/soapy_api/Cariboulite.cpp
        src/soapy_api/Cariboulite.hpp
        src/soapy_api/CaribouliteConverters.hpp
        src/soapy_api/CaribouliteStreamFunctions.cpp
        src/soapy_api/CaribouliteStream.cpp
        src/soapy_api/CaribouliteSession.cpp
        src/soapy_api/CaribouliteSensors.cpp
    LIBRARIES cariboulite iir_static ${CARIBOULITE_ATOMIC_LIB}
    DESTINATION "${SOAPY_DEST}"
    PREFIX ""
)
# SoapySDR loads the drivers of all radios into one program. Hide every internal
# symbol (including weak libstdc++ templates) so nothing collides across driver plugins.
target_compile_options(SoapyCariboulite PRIVATE -fvisibility=hidden -fvisibility-inlines-hidden)
target_link_options(SoapyCariboulite PRIVATE
    -Wl,-Bsymbolic-functions
    -Wl,--exclude-libs,ALL
    -Wl,--version-script=${CMAKE_CURRENT_SOURCE_DIR}/cmake/SoapyModule.ver)
endif (SoapySDR_FOUND)

# ----------------------------------
# TESTS - source files for the tests
# ----------------------------------
set(SOURCES_CARIBOU_PROGRAMMER test/caribou_programmer.c)
set(SOURCES_TEST_MAIN src/cariboulite_test_app.c src/app_menu.c)
set(SOURCES_MAIN src/cariboulite_util.c)
set(SOURCES_PROD src/cariboulite_production.c)

add_executable(caribou_programmer ${SOURCES_CARIBOU_PROGRAMMER})
add_executable(cariboulite_test_app ${SOURCES_TEST_MAIN})
add_executable(cariboulite_util ${SOURCES_MAIN})
add_executable(test_converters test/test_converters.cpp)
add_executable(test_tx_loopback test/test_tx_loopback.c)

target_link_libraries(caribou_programmer cariboulite)
target_link_libraries(cariboulite_test_app cariboulite)
target_link_libraries(cariboulite_util cariboulite)
target_link_libraries(test_converters m)
target_link_libraries(test_tx_loopback cariboulite)

enable_testing()
add_test(NAME test_converters COMMAND test_converters)
set_tests_properties(test_converters PROPERTIES LABELS cariboulite)

set_target_properties( caribou_programmer PROPERTIES RUNTIME_OUTPUT_DIRECTORY test)

# ------------
# INSTALLATION
# ------------

install(TARGETS cariboulite 
        LIBRARY DESTINATION "${BIN_DEST}/lib/"
        ARCHIVE DESTINATION "${BIN_DEST}/lib/"
        PUBLIC_HEADER DESTINATION "${BIN_DEST}/include/")
        
install(TARGETS cariboulite_shared
        LIBRARY DESTINATION "${BIN_DEST}/lib/"
        ARCHIVE DESTINATION "${BIN_DEST}/lib/"
        PUBLIC_HEADER DESTINATION "${BIN_DEST}/include/")

# generate pc file for pkg-config
set(PC_FILE cariboulite)
configure_file(cariboulite.pc.in
               cariboulite.pc @ONLY)        
install(FILES ${CMAKE_BINARY_DIR}/cariboulite.pc 
        DESTINATION "${BIN_DEST}/lib/pkgconfig/")
        
#install(TARGETS cariboulite_test_app DESTINATION ${BIN_DEST}/bin/)
install(TARGETS cariboulite_util DESTINATION "${BIN_DEST}/bin/")
