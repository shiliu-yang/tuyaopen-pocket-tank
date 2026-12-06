##
# @file CMakeLists.txt
# @brief
#/

# APP_PATH
set(APP_PATH ${CMAKE_CURRENT_LIST_DIR})

# APP_NAME
get_filename_component(APP_NAME ${APP_PATH} NAME)

# APP_SRC
aux_source_directory(${APP_PATH}/src APP_SRC)

# APP_INC
set(APP_INC ${APP_PATH}/include)
set(POCKET_TANK_COMMON ${APP_PATH}/vendor/pocket-tank/common)
set(POCKET_TANK_SOUND_BANK ${APP_PATH}/vendor/pocket-tank/assets/sounds.bin)
set_source_files_properties(${APP_PATH}/src/pocket_tank_audio.c PROPERTIES
    COMPILE_DEFINITIONS "POCKET_TANK_SOUND_BANK=\"${POCKET_TANK_SOUND_BANK}\""
    OBJECT_DEPENDS "${POCKET_TANK_SOUND_BANK}"
)
set(POCKET_TANK_SOURCES
    tank.c advisor.c render.c backgrounds.c icons.c icons4.c vicons.c progression.c setup.c
    audio.c notice.c sounds.c battery.c update.c wifi_nets.c advanced.c shelf.c
    boot_show.c passport.c link.c tank_link.c collection.c gift.c sdgift.c swap.c
    jelly.c octo.c octopus.c school.c piranha_spike.c lib_thumbs.c lib_pics.c xt_notice.c
    llm/q4_model.c llm/word_tok.c llm/advisor_core.c
)
list(TRANSFORM POCKET_TANK_SOURCES PREPEND "${POCKET_TANK_COMMON}/")
set_source_files_properties(${POCKET_TANK_SOURCES} PROPERTIES COMPILE_OPTIONS "-O2")

# APP_OPTIONS
set(APP_OPTIONS "")  # -W

########################################
# Target Configure
########################################
add_library(${EXAMPLE_LIB})
message(STATUS "EXAMPLE_LIB:${APP_PATH}")

target_sources(${EXAMPLE_LIB}
    PRIVATE
        ${APP_SRC}
        ${POCKET_TANK_SOURCES}
    )

target_include_directories(${EXAMPLE_LIB}
    PRIVATE
        ${APP_INC}
        ${POCKET_TANK_COMMON}
        ${POCKET_TANK_COMMON}/llm
        ${CMAKE_SOURCE_DIR}/src/system/tal_bluetooth/nimble/host
    )

target_compile_options(${EXAMPLE_LIB}
    PRIVATE
        ${APP_OPTIONS}
    )
target_compile_definitions(${EXAMPLE_LIB} PRIVATE POCKET_TANK_T5AI=1)
if(PLATFORM_BOARD STREQUAL "WAVESHARE_T5AI_TOUCH_AMOLED_1_75")
    target_compile_definitions(${EXAMPLE_LIB} PRIVATE TANK_ROUND=1)
elseif(PLATFORM_BOARD STREQUAL "NICEMCU_T5_2_8ISP")
    target_compile_definitions(${EXAMPLE_LIB} PRIVATE POCKET_TANK_NICEMCU=1)
elseif(PLATFORM_BOARD STREQUAL "ATK_T5AI_MINI_BOARD")
    target_compile_definitions(${EXAMPLE_LIB} PRIVATE POCKET_TANK_ATK=1)
elseif(PLATFORM_BOARD STREQUAL "TUYA_T5AI_BOARD")
    target_compile_definitions(${EXAMPLE_LIB} PRIVATE POCKET_TANK_TUYA_BOARD=1)
endif()
