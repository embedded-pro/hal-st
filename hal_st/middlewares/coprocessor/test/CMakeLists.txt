add_executable(hal_st.wireless_coprocessor_upgrade_test)
emil_add_test(hal_st.wireless_coprocessor_upgrade_test)

target_sources(hal_st.wireless_coprocessor_upgrade_test PRIVATE
    CoprocessorTestImages.hpp
    TestCoprocessorImageStagingWb.cpp
    TestCoprocessorImageWb.cpp
    TestCoprocessorUpgradeJournalWb.cpp
    TestCoprocessorUpgradePlanWb.cpp
    TestFirmwareUpgradeServicesWb.cpp
    TestWirelessCoprocessorUpgradeWb.cpp
)

target_link_libraries(hal_st.wireless_coprocessor_upgrade_test PUBLIC
    gmock_main
    hal_st.wireless_coprocessor_upgrade
    hal.interfaces_test_doubles
    infra.event_test_helper
    infra.timer_test_helper
)
