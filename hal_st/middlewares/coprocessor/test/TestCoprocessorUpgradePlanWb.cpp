#include "hal_st/middlewares/coprocessor/CoprocessorUpgradePlanWb.hpp"
#include "gtest/gtest.h"
#include <vector>

namespace
{
    constexpr uint32_t sector = 0x1000;

    class CoprocessorUpgradePlanWbTest
        : public testing::Test
    {
    public:
        CoprocessorUpgradePlanWbTest()
        {
            information.firmwareUpgradeServices = { 1, 1, 1 };
            information.wirelessStack = hal::CoprocessorVersion{ 1, 17, 0 };
            information.secureFlashStart = 0xd0000;
        }

        void Stage(hal::CoprocessorImageType type, hal::CoprocessorVersion version, uint32_t size, bool pairingDataMigration = false)
        {
            hal::StagedCoprocessorImage image;
            image.slot = static_cast<uint8_t>(images.size());
            image.size = size;
            image.footer.type = type;
            image.footer.version = version;
            image.footer.pairingDataMigration = pairingDataMigration;
            image.footer.nvmSections = pairingDataMigration ? 4 : 0;
            images.push_back(image);
        }

        void StageBenchImages()
        {
            Stage(hal::CoprocessorImageType::firmwareUpgradeServices, { 1, 2, 0 }, 24 * 1024);
            Stage(hal::CoprocessorImageType::firmwareUpgradeServices, { 2, 2, 0 }, 24 * 1024);
            Stage(hal::CoprocessorImageType::wirelessStack, { 1, 24, 0 }, 129460, true);
        }

        hal::UpgradePlan Plan(const hal::PlanOptions& options = hal::PlanOptions()) const
        {
            return hal::MakeCoprocessorUpgradePlan(information, infra::MakeRange(images), limits, options);
        }

        hal::CoprocessorInformation information;
        std::vector<hal::StagedCoprocessorImage> images;
        hal::InstallLimits limits{ 0x40000, 0x100000, sector, 0xf0000, 0xf4000 };
    };

    using Action = hal::UpgradeAction;
}

TEST_F(CoprocessorUpgradePlanWbTest, bench_upgrade_goes_through_services_1_2_0_and_deletes_the_stack)
{
    StageBenchImages();
    information.secureFlashStart = 0x60000;

    auto plan = Plan();

    ASSERT_EQ(hal::PlanRefusal::none, plan.refusal);
    std::vector<hal::UpgradeStep> expected{
        { Action::installFirmwareUpgradeServices, 0, { 1, 2, 0 } },
        { Action::installFirmwareUpgradeServices, 1, { 2, 2, 0 } },
        { Action::deleteWirelessStack, 0, {} },
        { Action::installWirelessStack, 2, { 1, 24, 0 } },
        { Action::startWirelessStack, 0, { 1, 24, 0 } },
    };
    EXPECT_EQ(expected, std::vector<hal::UpgradeStep>(plan.steps.begin(), plan.steps.end()));
}

TEST_F(CoprocessorUpgradePlanWbTest, installed_stack_is_deleted_before_the_install_even_when_the_new_stack_fits)
{
    StageBenchImages();

    auto plan = Plan();

    ASSERT_EQ(hal::PlanRefusal::none, plan.refusal);
    ASSERT_EQ(5, plan.steps.size());
    EXPECT_EQ(Action::deleteWirelessStack, plan.steps[2].action);
    EXPECT_EQ(Action::installWirelessStack, plan.steps[3].action);
}

TEST_F(CoprocessorUpgradePlanWbTest, refuses_services_2_without_1_2_0_from_older_services)
{
    Stage(hal::CoprocessorImageType::firmwareUpgradeServices, { 2, 2, 0 }, 24 * 1024);

    auto plan = Plan();

    EXPECT_EQ(hal::PlanRefusal::intermediateMissing, plan.refusal);
    EXPECT_TRUE(plan.steps.empty());
}

TEST_F(CoprocessorUpgradePlanWbTest, services_from_1_2_0_go_to_2_directly)
{
    information.firmwareUpgradeServices = { 1, 2, 0 };
    Stage(hal::CoprocessorImageType::firmwareUpgradeServices, { 2, 2, 0 }, 24 * 1024);

    auto plan = Plan();

    ASSERT_EQ(hal::PlanRefusal::none, plan.refusal);
    ASSERT_EQ(2, plan.steps.size());
    EXPECT_EQ((hal::UpgradeStep{ Action::installFirmwareUpgradeServices, 0, { 2, 2, 0 } }), plan.steps[0]);
    EXPECT_EQ((hal::UpgradeStep{ Action::startWirelessStack, 0, { 1, 17, 0 } }), plan.steps[1]);
}

TEST_F(CoprocessorUpgradePlanWbTest, refuses_stack_that_needs_services_2)
{
    Stage(hal::CoprocessorImageType::wirelessStack, { 1, 24, 0 }, 129460, true);

    EXPECT_EQ(hal::PlanRefusal::stackNeedsNewerServices, Plan().refusal);
}

TEST_F(CoprocessorUpgradePlanWbTest, legacy_stack_installs_over_services_1)
{
    Stage(hal::CoprocessorImageType::wirelessStack, { 1, 18, 0 }, 100000);

    auto plan = Plan();

    ASSERT_EQ(hal::PlanRefusal::none, plan.refusal);
    EXPECT_EQ(Action::deleteWirelessStack, plan.steps[0].action);
    EXPECT_EQ(Action::installWirelessStack, plan.steps[1].action);
}

TEST_F(CoprocessorUpgradePlanWbTest, skips_images_already_running)
{
    information.firmwareUpgradeServices = { 2, 2, 0 };
    information.wirelessStack = hal::CoprocessorVersion{ 1, 24, 0 };
    StageBenchImages();

    EXPECT_EQ(hal::PlanRefusal::nothingToDo, Plan().refusal);
}

TEST_F(CoprocessorUpgradePlanWbTest, older_stack_is_not_installed)
{
    information.firmwareUpgradeServices = { 2, 2, 0 };
    Stage(hal::CoprocessorImageType::wirelessStack, { 1, 16, 0 }, 100000, true);

    EXPECT_EQ(hal::PlanRefusal::nothingToDo, Plan().refusal);
}

TEST_F(CoprocessorUpgradePlanWbTest, older_stack_is_installed_when_downgrade_is_allowed)
{
    information.firmwareUpgradeServices = { 2, 2, 0 };
    information.wirelessStack = hal::CoprocessorVersion{ 1, 24, 0 };
    Stage(hal::CoprocessorImageType::wirelessStack, { 1, 23, 0 }, 130488, true);

    hal::PlanOptions options;
    options.allowWirelessStackDowngrade = true;
    auto plan = Plan(options);

    ASSERT_EQ(hal::PlanRefusal::none, plan.refusal);
    ASSERT_EQ(3, plan.steps.size());
    EXPECT_EQ(Action::deleteWirelessStack, plan.steps[0].action);
    EXPECT_EQ((hal::UpgradeStep{ Action::installWirelessStack, 0, { 1, 23, 0 } }), plan.steps[1]);
}

TEST_F(CoprocessorUpgradePlanWbTest, services_are_never_downgraded)
{
    information.firmwareUpgradeServices = { 2, 2, 0 };
    Stage(hal::CoprocessorImageType::firmwareUpgradeServices, { 1, 2, 0 }, 24 * 1024);

    hal::PlanOptions options;
    options.allowWirelessStackDowngrade = true;

    EXPECT_EQ(hal::PlanRefusal::nothingToDo, Plan(options).refusal);
}

TEST_F(CoprocessorUpgradePlanWbTest, starts_stack_left_stopped_by_the_upgrade_services)
{
    information.runningFirmware = hal::RunningFirmware::firmwareUpgradeServices;

    auto plan = Plan();

    ASSERT_EQ(1, plan.steps.size());
    EXPECT_EQ((hal::UpgradeStep{ Action::startWirelessStack, 0, { 1, 17, 0 } }), plan.steps[0]);
}

TEST_F(CoprocessorUpgradePlanWbTest, pending_services_upgrade_is_redone_before_the_delete)
{
    information.firmwareUpgradeServicesUpgradePending = true;
    information.secureFlashStart = 0x60000;
    StageBenchImages();

    auto plan = Plan();

    ASSERT_EQ(hal::PlanRefusal::none, plan.refusal);
    EXPECT_EQ(Action::installFirmwareUpgradeServices, plan.steps[0].action);
    EXPECT_EQ(Action::deleteWirelessStack, plan.steps[2].action);
}

TEST_F(CoprocessorUpgradePlanWbTest, refuses_pending_services_upgrade_without_image)
{
    information.firmwareUpgradeServicesUpgradePending = true;
    Stage(hal::CoprocessorImageType::wirelessStack, { 1, 13, 0 }, 100000);

    EXPECT_EQ(hal::PlanRefusal::pendingUpgradeWithoutImage, Plan().refusal);
}

TEST_F(CoprocessorUpgradePlanWbTest, refuses_services_image_that_does_not_fit)
{
    information.firmwareUpgradeServices = { 1, 2, 0 };
    information.secureFlashStart = 0x42000;
    Stage(hal::CoprocessorImageType::firmwareUpgradeServices, { 2, 2, 0 }, 24 * 1024);

    EXPECT_EQ(hal::PlanRefusal::doesNotFit, Plan().refusal);
}

TEST_F(CoprocessorUpgradePlanWbTest, refuses_stack_that_does_not_fit_after_the_delete)
{
    information.firmwareUpgradeServices = { 2, 2, 0 };
    Stage(hal::CoprocessorImageType::wirelessStack, { 1, 24, 0 }, 0xc0000, true);

    auto plan = Plan();

    EXPECT_EQ(hal::PlanRefusal::doesNotFit, plan.refusal);
    EXPECT_TRUE(plan.steps.empty());
}

TEST_F(CoprocessorUpgradePlanWbTest, stack_that_fits_only_after_the_delete_is_installed)
{
    information.firmwareUpgradeServices = { 2, 2, 0 };
    information.secureFlashStart = 0x60000;
    Stage(hal::CoprocessorImageType::wirelessStack, { 1, 24, 0 }, 0x80000, true);

    auto plan = Plan();

    ASSERT_EQ(hal::PlanRefusal::none, plan.refusal);
    EXPECT_EQ(Action::deleteWirelessStack, plan.steps[0].action);
}

TEST_F(CoprocessorUpgradePlanWbTest, refuses_when_secure_area_is_kept_without_stack)
{
    information.firmwareUpgradeServices = { 2, 2, 0 };
    information.wirelessStack = std::nullopt;
    limits.lowestSecureFlashStartWithoutStack = 0xf0000;
    Stage(hal::CoprocessorImageType::wirelessStack, { 1, 23, 0 }, 129460, true);

    EXPECT_EQ(hal::PlanRefusal::secureAreaNotReleased, Plan().refusal);
}

TEST_F(CoprocessorUpgradePlanWbTest, installs_when_secure_area_is_released_without_stack)
{
    information.firmwareUpgradeServices = { 2, 2, 0 };
    information.wirelessStack = std::nullopt;
    information.secureFlashStart = 0xf0000;
    limits.lowestSecureFlashStartWithoutStack = 0xf0000;
    Stage(hal::CoprocessorImageType::wirelessStack, { 1, 23, 0 }, 129460, true);

    EXPECT_EQ(hal::PlanRefusal::none, Plan().refusal);
}

TEST_F(CoprocessorUpgradePlanWbTest, nothing_staged_is_nothing_to_do)
{
    EXPECT_EQ(hal::PlanRefusal::nothingToDo, Plan().refusal);
}

TEST(CoprocessorInstallAddressTest, follows_an5185)
{
    hal::InstallLimits limits{ 0x40000, 0x100000, sector };
    hal::StagedCoprocessorImage image;
    image.size = 0x1f000 + 0x10;

    image.footer.type = hal::CoprocessorImageType::firmwareUpgradeServices;
    EXPECT_EQ(0xb0000, hal::CoprocessorInstallAddress(image, 0xd0000, { 1, 1, 1 }, limits));

    image.footer.type = hal::CoprocessorImageType::wirelessStack;
    EXPECT_EQ(0xaf000, hal::CoprocessorInstallAddress(image, 0xd0000, { 1, 1, 1 }, limits));
    EXPECT_EQ(0xb0000, hal::CoprocessorInstallAddress(image, 0xd0000, { 2, 0, 0 }, limits));

    image.footer.pairingDataMigration = true;
    image.footer.nvmSections = 4;
    EXPECT_EQ(0xac000, hal::CoprocessorInstallAddress(image, 0xd0000, { 2, 0, 0 }, limits));
    EXPECT_EQ(std::nullopt, hal::CoprocessorInstallAddress(image, 0x60000, { 2, 0, 0 }, limits));
}

TEST(CoprocessorInstallAddressTest, pairing_data_section_is_subtracted_only_when_not_yet_kept_below_the_services)
{
    hal::InstallLimits limits{ 0x40000, 0x100000, sector };
    limits.firmwareUpgradeServicesStart = 0xf4000;
    hal::StagedCoprocessorImage image;
    image.size = 130488;
    image.footer.type = hal::CoprocessorImageType::wirelessStack;
    image.footer.pairingDataMigration = true;
    image.footer.nvmSections = 4;

    EXPECT_EQ(0xd0000, hal::CoprocessorInstallAddress(image, 0xf4000, { 2, 2, 0 }, limits));
    EXPECT_EQ(0xd0000, hal::CoprocessorInstallAddress(image, 0xf0000, { 2, 2, 0 }, limits));
    EXPECT_EQ(0xb0000, hal::CoprocessorInstallAddress(image, 0xd0000, { 2, 2, 0 }, limits));
}
