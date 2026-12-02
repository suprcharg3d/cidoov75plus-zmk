if(CONFIG_USB_DC_B91 OR CONFIG_BT_HCI_B91)
  zephyr_include_directories(include)
endif()

add_subdirectory_ifdef(CONFIG_USB_DC_B91 drivers/usb)
add_subdirectory_ifdef(CONFIG_BT_HCI_B91 drivers/bluetooth)
add_subdirectory_ifdef(CONFIG_BATTERY_B91_ADC drivers/sensor)
add_subdirectory_ifdef(CONFIG_WDT_B91 drivers/watchdog)

if(CONFIG_BT_HCI_B91_CTLR_BLOB)
  zephyr_link_libraries(${CMAKE_CURRENT_SOURCE_DIR}/lib/liblt_9518_zephyr.a)
endif()

if(CONFIG_BOOT_DIAG)
  zephyr_library_named(boot_diag)
  zephyr_library_sources(src/boot_diag.c)
endif()

if(CONFIG_IMG_MANAGER AND CONFIG_WDT_B91)
  zephyr_library_named(mcuboot_confirm)
  zephyr_library_sources(src/mcuboot_confirm.c)
endif()

if(CONFIG_POWEROFF)
  zephyr_library_named(poweroff_b91)
  zephyr_library_include_directories(${CMAKE_CURRENT_SOURCE_DIR}/drivers/bluetooth)
  zephyr_library_sources(src/poweroff.c)
endif()

if(CONFIG_FLASH_MGMT)
  zephyr_library_named(flash_mgmt)
  zephyr_library_sources(src/flash_mgmt.c)
endif()

if(CONFIG_USB_DC_B91 AND CONFIG_ZMK_USB)
  zephyr_library_named(usb_cdc_recover)
  zephyr_library_sources(src/usb_cdc_recover.c)
endif()

if(CONFIG_OPENLL_MGMT)
  zephyr_library_named(openll_mgmt)
  zephyr_library_include_directories(
    ${CMAKE_CURRENT_SOURCE_DIR}/drivers/bluetooth
    ${CMAKE_CURRENT_SOURCE_DIR}/drivers/bluetooth/openll
    ${ZEPHYR_BASE}/subsys/mgmt/mcumgr/transport/include
  )
  zephyr_library_sources(src/openll_mgmt.c)
endif()

if(CONFIG_RAINY75_OS_KEY)
  zephyr_library_named(rainy75_os_key)
  zephyr_library_include_directories(
    ${APPLICATION_SOURCE_DIR}/include
    ${CMAKE_CURRENT_SOURCE_DIR}/src)
  zephyr_library_sources(
    src/os_key/os_key.c
    src/behaviors/behavior_os_key.c
  )
endif()

if(CONFIG_RAINY75_SLEEP)
  zephyr_library_named(rainy75_sleep)
  zephyr_library_include_directories(
    ${APPLICATION_SOURCE_DIR}/include
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    ${CMAKE_CURRENT_SOURCE_DIR}/src)
  zephyr_library_sources(
    src/sleep/sleep_policy.c
    src/sleep/sleep_adapter.c
  )
endif()

if(CONFIG_CIDOO_HW)
  zephyr_library_named(cidoo_hw)
  zephyr_library_include_directories(
    ${APPLICATION_SOURCE_DIR}/include
    ${CMAKE_CURRENT_SOURCE_DIR}/include)
  zephyr_library_sources(
    src/cidoo_hw.c
    src/behaviors/behavior_cidoo_os.c
  )
endif()

if(CONFIG_CIDOO_PSPI_MUX)
  zephyr_library_named(b91_pspi_mux)
  zephyr_library_include_directories(
    ${CMAKE_CURRENT_SOURCE_DIR}/include)
  zephyr_library_sources(src/b91_pspi_mux.c)
endif()

if(CONFIG_CIDOO_RTC)
  zephyr_library_named(cidoo_rtc)
  zephyr_library_include_directories(
    ${CMAKE_CURRENT_SOURCE_DIR}/include)
  zephyr_library_sources(src/cidoo_rtc.c)
endif()

if(CONFIG_CIDOO_MGMT)
  zephyr_library_named(cidoo_mgmt)
  zephyr_library_include_directories(
    ${APPLICATION_SOURCE_DIR}/include
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    ${ZEPHYR_BASE}/subsys/mgmt/mcumgr/transport/include)
  zephyr_library_sources(src/cidoo_mgmt.c)
endif()

if(CONFIG_CIDOO_LCD)
  zephyr_library_named(cidoo_lcd)
  zephyr_library_include_directories(
    ${APPLICATION_SOURCE_DIR}/include
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    ${CMAKE_CURRENT_SOURCE_DIR}/drivers/bluetooth
    ${ZEPHYR_HAL_TELINK_MODULE_DIR}/tlsr9/drivers/B91)
  zephyr_library_sources(
    src/cidoo_lcd.c
    src/behaviors/behavior_cidoo_lcd.c
  )
endif()

if(CONFIG_CIDOO_RF24G)
  zephyr_library_named(cidoo_rf24g)
  zephyr_library_include_directories(
    ${APPLICATION_SOURCE_DIR}/include
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    ${CMAKE_CURRENT_SOURCE_DIR}/drivers/bluetooth
    ${ZEPHYR_HAL_TELINK_MODULE_DIR}/tlsr9/drivers/B91)
  zephyr_library_sources(
    src/cidoo_rf24g.c
    src/behaviors/behavior_cidoo_rf24g_pair.c
  )
endif()

if(CONFIG_ZMK_BLE)
  zephyr_library_named(rainy75_ble)
  zephyr_library_include_directories(
    ${APPLICATION_SOURCE_DIR}/include
    ${CMAKE_CURRENT_SOURCE_DIR}/include)
  zephyr_library_sources(src/behaviors/behavior_bt_sel_ble.c)
  if(CONFIG_RAINY75_BLE_OPEN_PROFILE_TIMEOUT GREATER 0)
    zephyr_library_sources(
      src/ble_open_profile/open_profile.c
      src/ble_open_profile/open_profile_timeout.c
    )
  endif()
endif()

execute_process(
  COMMAND git describe --always --dirty
  WORKING_DIRECTORY ${ZEPHYR_BASE}/..
  OUTPUT_VARIABLE BUILD_GIT_VERSION
  OUTPUT_STRIP_TRAILING_WHITESPACE
  ERROR_QUIET
)
if(NOT BUILD_GIT_VERSION)
  set(BUILD_GIT_VERSION "dev")
endif()
zephyr_compile_definitions(BUILD_GIT_VERSION="${BUILD_GIT_VERSION}")
