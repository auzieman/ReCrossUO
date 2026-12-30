# AmigaOS 4 on the A1222 (P1022, e500v2: SPE, no classic FPU). gcc 6.4 adtools
# with clib4's SPE flags: classic FPU instructions trap into the kernel's
# emulator (~3.5 us each), soft-float calls cost ~0.4 us. Image:
# tabor-os4-spe-sdk:sdl3-20261226 (SDL3 in SDK/local/clib4-spe).
set(AMIGA_PREFIX /opt/ppc-amigaos CACHE PATH "adtools install prefix")
include(${CMAKE_CURRENT_LIST_DIR}/ppc-amigaos.cmake)
set(CMAKE_C_COMPILER /opt/tabor-spe/bin/ppc-amigaos-gcc)
set(CMAKE_CXX_COMPILER /opt/tabor-spe/bin/ppc-amigaos-g++)
set(XUO_SPE_FLAGS "-D__SPE__ -msoft-float -mspe -mcpu=8540 -mtune=8540 -mabi=spe -mfloat-gprs=double")
set(CMAKE_C_FLAGS_INIT "-mcrt=clib4 ${XUO_SPE_FLAGS}")
# gcc 6.4's libstdc++ has no gthreads: supply std::mutex/thread/condition_variable
set(CMAKE_CXX_FLAGS_INIT "-mcrt=clib4 ${XUO_SPE_FLAGS} -include ${CMAKE_CURRENT_LIST_DIR}/amigaos-spe-gthreads.h")
# gcc 6.4 has no -athread. amigaos-spe.ld page-aligns the data segment: with
# the stock binutils 2.23 script, globals load 4 bytes off 8-byte alignment
# and SPE double loads/stores on them fault
set(CMAKE_EXE_LINKER_FLAGS_INIT "-mcrt=clib4 ${XUO_SPE_FLAGS} -Wl,-T,${CMAKE_CURRENT_LIST_DIR}/amigaos-spe.ld")
set(CMAKE_FIND_ROOT_PATH ${AMIGA_SDK}/local/clib4-spe ${CMAKE_FIND_ROOT_PATH})
# -O3 inlining makes gcc 6.4 emit SPE evldd/evstdd with offsets past 248
# (assembler "operand out of range", SoundManager.cpp); -O2 is clean
set(CMAKE_C_FLAGS_RELEASE_INIT "-O2 -DNDEBUG")
set(CMAKE_CXX_FLAGS_RELEASE_INIT "-O2 -DNDEBUG")
