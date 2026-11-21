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

add_executable(sopwith ${SOPWITH_COMMON} ${SOPWITH_SDL})
target_include_directories(sopwith PRIVATE ${CMAKE_CURRENT_BINARY_DIR} src src/sdl ${SDL2_INCLUDE_DIRS})
target_compile_options(sopwith PRIVATE ${SDL2_CFLAGS_OTHER})
target_link_libraries(sopwith PRIVATE ${SDL2_LIBRARIES} m)
configure_file(${CMAKE_CURRENT_SOURCE_DIR}/psp-config.h.in ${CMAKE_CURRENT_BINARY_DIR}/config.h)


if(PSP)
    target_compile_definitions(sopwith PRIVATE SOPWITH_PSP=1)
    target_link_libraries(sopwith PRIVATE pspgu pspdisplay pspaudio psppower
        pspnet pspnet_adhoc pspnet_adhocctl psputility pspwlan)
    if(BUILD_PRX)
        create_pbp_file(TARGET sopwith TITLE "SDL Sopwith" VERSION 01.00 BUILD_PRX
                        ICON_PATH ${CMAKE_CURRENT_SOURCE_DIR}/icon.png)
    else()
        create_pbp_file(TARGET sopwith TITLE "SDL Sopwith" VERSION 01.00
                        ICON_PATH ${CMAKE_CURRENT_SOURCE_DIR}/icon.png)
    endif()
endif()
