cmake_minimum_required(VERSION 3.11)
project(SDLSopwithPSP C)

set(CMAKE_C_STANDARD 99)
set(CMAKE_C_STANDARD_REQUIRED ON)

find_package(PkgConfig REQUIRED)
pkg_check_modules(SDL2 REQUIRED sdl2)

set(SOPWITH_COMMON
    src/swasynio.c src/swauto.c src/swcollsn.c src/swconf.c src/swend.c src/swsound.c
    src/swgames.c src/swgrpha.c src/swinit.c src/swmain.c src/swmenu.c
    src/swmove.c src/swobject.c src/swsplat.c src/swstbar.c src/swsymbol.c
    src/swtext.c src/swtitle.c src/hiscore.c src/tcpcomm.c src/touch_area.c
    src/video.c src/yocton.c)
set(SOPWITH_SDL src/sdl/video.c src/sdl/psp_stats.c src/sdl/pcsound.c src/sdl/timer.c
    src/sdl/controller.c src/sdl/main.c)

if(PSP)
    # Network games use ad hoc Wi-Fi instead of TCP sockets.
    list(REMOVE_ITEM SOPWITH_COMMON src/tcpcomm.c)
    list(APPEND SOPWITH_SDL src/sdl/psp_adhoc.c)
endif()

# Every source is compiled once and shared by all outputs. The sources that include psp_stats.h
# have two variants, with and without the performance log (-DSOPWITH_NO_STATS); each is compiled once too.
set(SOPWITH_LOG_SRC src/swmain.c src/sdl/main.c src/sdl/video.c src/sdl/pcsound.c
    src/sdl/timer.c src/sdl/psp_stats.c)
set(SOPWITH_FIXED_SRC ${SOPWITH_COMMON} ${SOPWITH_SDL})
list(REMOVE_ITEM SOPWITH_FIXED_SRC ${SOPWITH_LOG_SRC})

configure_file(${CMAKE_CURRENT_SOURCE_DIR}/psp-config.h.in ${CMAKE_CURRENT_BINARY_DIR}/config.h)

function(sopwith_objects name)
    add_library(${name} OBJECT ${ARGN})
    target_include_directories(${name} PRIVATE ${CMAKE_CURRENT_BINARY_DIR} src src/sdl ${SDL2_INCLUDE_DIRS})
    target_compile_options(${name} PRIVATE ${SDL2_CFLAGS_OTHER})
    if(PSP)
        target_compile_definitions(${name} PRIVATE SOPWITH_PSP=1)
    endif()
endfunction()

sopwith_objects(sopwith_fixed ${SOPWITH_FIXED_SRC})
sopwith_objects(sopwith_log ${SOPWITH_LOG_SRC})

if(NOT PSP)
    add_executable(sopwith $<TARGET_OBJECTS:sopwith_fixed> $<TARGET_OBJECTS:sopwith_log>)
    target_link_libraries(sopwith PRIVATE ${SDL2_LIBRARIES} m)
    return()
endif()

sopwith_objects(sopwith_nolog ${SOPWITH_LOG_SRC})
target_compile_definitions(sopwith_nolog PRIVATE SOPWITH_NO_STATS=1)

# Links the shared objects into <build>/<dir>/ : the ELF and EBOOT.PBP (and sopwith.prx with BUILD_PRX).
function(sopwith_psp_exe target log_objects dir)
    add_executable(${target} $<TARGET_OBJECTS:sopwith_fixed> $<TARGET_OBJECTS:${log_objects}>)
    set_target_properties(${target} PROPERTIES OUTPUT_NAME sopwith
        RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/${dir})
    target_link_libraries(${target} PRIVATE ${SDL2_LIBRARIES} m pspgu pspdisplay pspaudio psppower
        pspnet pspnet_adhoc pspnet_adhocctl psputility pspwlan)
    create_pbp_file(TARGET ${target} TITLE "SDL Sopwith" VERSION 01.00
                    ICON_PATH ${CMAKE_CURRENT_SOURCE_DIR}/icon.png
                    OUTPUT_DIR ${CMAKE_BINARY_DIR}/${dir} ${ARGN})
endfunction()

sopwith_psp_exe(sopwith_release sopwith_nolog release)         # the release: plain EBOOT, no performance log
sopwith_psp_exe(sopwith_debug   sopwith_log   debug)           # plain EBOOT with the performance log
sopwith_psp_exe(sopwith_prx     sopwith_log   psplink BUILD_PRX)  # PRX for PSPLink only; never released
