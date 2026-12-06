# Host-buildable, so that the upgrade logic has unit tests
add_library(hal_st.wireless_coprocessor_upgrade STATIC)
emil_build_for(hal_st.wireless_coprocessor_upgrade
    HOST All
    TARGET_MCU_FAMILY stm32wbxx
    PREREQUISITE_BOOL HALST_STANDALONE)

target_include_directories(hal_st.wireless_coprocessor_upgrade PUBLIC
    "$<BUILD_INTERFACE:${CMAKE_CURRENT_LIST_DIR}/../../..>"
    "$<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>"
)

target_link_libraries(hal_st.wireless_coprocessor_upgrade PUBLIC
    hal.interfaces
    infra.event
    infra.timer
    infra.util
)

target_sources(hal_st.wireless_coprocessor_upgrade PRIVATE
    CoprocessorImageStagingWb.cpp
    CoprocessorImageStagingWb.hpp
    CoprocessorImageWb.cpp
    CoprocessorImageWb.hpp
    CoprocessorUpgradeJournalWb.cpp
    CoprocessorUpgradeJournalWb.hpp
    CoprocessorUpgradePlanWb.cpp
    CoprocessorUpgradePlanWb.hpp
    FirmwareUpgradeServicesWb.hpp
    WirelessCoprocessorUpgradeWb.cpp
    WirelessCoprocessorUpgradeWb.hpp
)

if (HALST_BUILD_TESTS)
    add_subdirectory(test)
endif()

add_library(hal_st.ble_middleware STATIC)
emil_build_for(hal_st.ble_middleware
    TARGET_MCU_FAMILY stm32wbxx
    TARGET_MCU_FAMILY stm32wbaxx
    PREREQUISITE_BOOL HALST_STANDALONE)

target_include_directories(hal_st.ble_middleware PUBLIC
    "$<BUILD_INTERFACE:${CMAKE_CURRENT_LIST_DIR}/../../..>"
    "$<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>"
)

target_link_libraries(hal_st.ble_middleware PUBLIC
    hal_st.stm32_wpan
    services.ble
    services.util
    services.tracer
    $<$<STREQUAL:${TARGET_MCU_FAMILY},stm32wbxx>:hal_st.wireless_coprocessor_upgrade>
    $<$<STREQUAL:${TARGET_MCU_FAMILY},stm32wbaxx>:$<LINK_GROUP:RESCAN,hal_st.ble_middleware_wba_platform,hal_st.stm32_wpan_stm32wbaxx,hal_st.stm32_wpan_stm32wbaxx.link_layer_basic,hal_st.stm32_wpan_stm32wbaxx.stack>>
)

target_sources(hal_st.ble_middleware PRIVATE
    BondStorageSt.cpp
    BondStorageSt.hpp
    DirectTestModeSt.cpp
    DirectTestModeSt.hpp
    $<$<STREQUAL:${TARGET_MCU_FAMILY},stm32wbxx>:FirmwareUpgradeServicesWb.cpp>
    GapCentralSt.cpp
    GapCentralSt.hpp
    GapPeripheralSt.cpp
    GapPeripheralSt.hpp
    GapSt.cpp
    GapSt.hpp
    GattClientSt.cpp
    GattClientSt.hpp
    GattServerSt.cpp
    GattServerSt.hpp
    HciEventObserver.hpp
    $<$<STREQUAL:${TARGET_MCU_FAMILY},stm32wbxx>:SystemTransportLayerWb.cpp>
    $<$<STREQUAL:${TARGET_MCU_FAMILY},stm32wbxx>:SystemTransportLayerWb.hpp>
    $<$<STREQUAL:${TARGET_MCU_FAMILY},stm32wbaxx>:SystemTransportLayerWba.cpp>
    $<$<STREQUAL:${TARGET_MCU_FAMILY},stm32wbaxx>:SystemTransportLayerWba.hpp>
    TracingGapCentralSt.cpp
    TracingGapCentralSt.hpp
    TracingGapPeripheralSt.cpp
    TracingGapPeripheralSt.hpp
    TracingGattClientSt.cpp
    TracingGattClientSt.hpp
    TracingGattServerSt.cpp
    TracingGattServerSt.hpp
    $<$<STREQUAL:${TARGET_MCU_FAMILY},stm32wbxx>:TracingSystemTransportLayerWb.cpp>
    $<$<STREQUAL:${TARGET_MCU_FAMILY},stm32wbxx>:TracingSystemTransportLayerWb.hpp>
    $<$<STREQUAL:${TARGET_MCU_FAMILY},stm32wbaxx>:TracingSystemTransportLayerWba.cpp>
    $<$<STREQUAL:${TARGET_MCU_FAMILY},stm32wbaxx>:TracingSystemTransportLayerWba.hpp>
)

add_library(hal_st.ble_middleware_wba_platform STATIC)
emil_build_for(hal_st.ble_middleware_wba_platform
    TARGET_MCU_FAMILY stm32wbaxx
    PREREQUISITE_BOOL HALST_STANDALONE)

target_include_directories(hal_st.ble_middleware_wba_platform PUBLIC
    "$<BUILD_INTERFACE:${CMAKE_CURRENT_LIST_DIR}/../../..>"
    "$<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>"
)

target_link_libraries(hal_st.ble_middleware_wba_platform PUBLIC
    hal_st.stm32_wpan_stm32wbaxx
    hal_st.synchronous_stm32fxxx
    infra.event
    infra.timer
    infra.util
    services.ble
    services.util
)

target_compile_definitions(hal_st.ble_middleware_wba_platform PRIVATE
    BLE_LL
)

target_sources(hal_st.ble_middleware_wba_platform PRIVATE
    BleNvmWba.cpp
    BleNvmWba.hpp
    BlePlatformWba.cpp
    BlePlatformWba.hpp
    BleStackProcessWba.cpp
    BleStackProcessWba.hpp
    BleWrapWba.c
    LinkLayerPlatformWba.cpp
    LinkLayerPlatformWba.hpp
    PowerTableWba.cpp
)
