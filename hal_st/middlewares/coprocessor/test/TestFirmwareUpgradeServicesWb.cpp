#include "hal_st/middlewares/coprocessor/FirmwareUpgradeServicesWb.hpp"
#include "gtest/gtest.h"

TEST(InstalledWirelessStackTest, version_in_the_device_info_table_is_the_installed_stack)
{
    EXPECT_EQ((hal::CoprocessorVersion{ 1, 24, 0 }), hal::InstalledWirelessStack(0x01180003));
}

TEST(InstalledWirelessStackTest, erased_or_empty_version_is_no_stack)
{
    EXPECT_EQ(std::nullopt, hal::InstalledWirelessStack(0xffffffff));
    EXPECT_EQ(std::nullopt, hal::InstalledWirelessStack(0));
}
