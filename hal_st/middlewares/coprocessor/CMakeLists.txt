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
    $<$<STREQUAL:${TARGET_MCU_FAMILY},stm32wbxx>:hal_st.stm32_wpan>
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
    $<$<STREQUAL:${TARGET_MCU_FAMILY},stm32wbxx>:FirmwareUpgradeServicesWb.cpp>
    FirmwareUpgradeServicesWb.hpp
    WirelessCoprocessorUpgradeWb.cpp
    WirelessCoprocessorUpgradeWb.hpp
)

if (HALST_BUILD_TESTS)
    add_subdirectory(test)
endif()

