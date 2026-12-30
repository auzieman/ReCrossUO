# CMake toolchain for AmigaOS 4 (adtools ppc-amigaos-gcc, clib4 or newlib), as found in
# walkero/amigagccondocker:os4-gcc13-3.7.0.
set(CMAKE_SYSTEM_NAME AmigaOS)
set(CMAKE_SYSTEM_PROCESSOR ppc)

set(AMIGA_PREFIX /opt/ppc-amigaos CACHE PATH "adtools install prefix")
set(CMAKE_C_COMPILER ${AMIGA_PREFIX}/bin/ppc-amigaos-gcc)
set(CMAKE_CXX_COMPILER ${AMIGA_PREFIX}/bin/ppc-amigaos-g++)
set(CMAKE_AR ${AMIGA_PREFIX}/bin/ppc-amigaos-ar CACHE FILEPATH "")
set(CMAKE_RANLIB ${AMIGA_PREFIX}/bin/ppc-amigaos-ranlib CACHE FILEPATH "")

set(AMIGA_SDK ${AMIGA_PREFIX}/ppc-amigaos/SDK)
# C runtime: clib4 or newlib
set(AMIGA_CRT clib4 CACHE STRING "AmigaOS C runtime: clib4 or newlib")
set(CMAKE_FIND_ROOT_PATH ${AMIGA_SDK}/local/${AMIGA_CRT} ${AMIGA_SDK}/local/common ${AMIGA_SDK}/${AMIGA_CRT})
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)

set(CMAKE_C_FLAGS_INIT "-mcrt=${AMIGA_CRT}")
set(CMAKE_CXX_FLAGS_INIT "-mcrt=${AMIGA_CRT}")
if(AMIGA_CRT STREQUAL "newlib")
    set(CMAKE_EXE_LINKER_FLAGS_INIT "-mcrt=newlib -athread=native")
else()
    # libstdc++ for clib4 uses adtools' native thread model (__gthread_*)
    set(CMAKE_EXE_LINKER_FLAGS_INIT "-mcrt=${AMIGA_CRT} -athread=native")
endif()

# Platform/AmigaOS.cmake describes the target (library layout, no libdl).
list(APPEND CMAKE_MODULE_PATH ${CMAKE_CURRENT_LIST_DIR})
set(CURL_USE_STATIC_LIBS ON)
