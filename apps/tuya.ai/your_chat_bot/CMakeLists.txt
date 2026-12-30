##
# @file CMakeLists.txt
# @brief
#/

# APP_PATH
set(APP_PATH ${CMAKE_CURRENT_LIST_DIR})

# APP_NAME
get_filename_component(APP_NAME ${APP_PATH} NAME)

if (CONFIG_LVGL_PC_SIMULATOR STREQUAL "y")
########################################
# Simulator mode: display only
########################################
add_library(${EXAMPLE_LIB})

target_compile_definitions(${EXAMPLE_LIB}
    PRIVATE
        LVGL_PC_SIMULATOR
        ENABLE_CHAT_DISPLAY2=1
)

target_include_directories(${EXAMPLE_LIB}
    PRIVATE
        ${APP_PATH}/include
)

########################################
# Generate language config header
########################################
add_subdirectory(${APP_PATH}/src/display2 ${CMAKE_BINARY_DIR}/app_display2)


else()
########################################
# Embedded mode: full build (original)
########################################

# APP_SRCS
aux_source_directory(${APP_PATH}/src APP_SRCS)

set(APP_INC ${APP_PATH}/include)
if (CONFIG_BOARD_CHOICE STREQUAL "TUYA_T5AI_BOARD_JD9855")
    target_compile_definitions(tuya_cloud_service PRIVATE A100_BLE_REBIND=1)
    # KV uses LittleFS 2.8. T5AI VFS uses 2.5 with a smaller lfs_t.
    # Keep KV's on-flash format and bind each caller to its own ABI.
    foreach(api IN ITEMS
        lfs_format lfs_mount lfs_unmount lfs_remove
        lfs_rename lfs_stat lfs_getattr lfs_setattr
        lfs_removeattr lfs_file_open lfs_file_opencfg lfs_file_close
        lfs_file_sync lfs_file_read lfs_file_write lfs_file_seek
        lfs_file_truncate lfs_file_tell lfs_file_rewind lfs_file_size
        lfs_mkdir lfs_dir_open lfs_dir_close lfs_dir_read
        lfs_dir_seek lfs_dir_tell lfs_dir_rewind lfs_fs_stat
        lfs_fs_size lfs_fs_traverse lfs_fs_gc lfs_fs_mkconsistent
        lfs_fs_grow lfs_migrate lfs_crc
    )
        target_compile_definitions(tal_kv PRIVATE "${api}=a100_kv_${api}")
    endforeach()
    list(APPEND APP_INC ${APP_PATH}/../../../platform/T5AI/t5_os/ap/components/bk_vfs)
endif()

########################################
# Target Configure
########################################
add_library(${EXAMPLE_LIB})

target_sources(${EXAMPLE_LIB}
    PRIVATE
        ${APP_SRCS}
    )

target_include_directories(${EXAMPLE_LIB}
    PRIVATE
        ${APP_INC}
    )

########################################
# Add subdirectory
########################################

if (CONFIG_ENABLE_BATTERY STREQUAL "y")
    add_subdirectory(${APP_PATH}/src/battery ${CMAKE_BINARY_DIR}/app_battery)
endif()


endif()
